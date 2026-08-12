# Durable Cancel 控制闭环

本文定义 TransportOrder 取消在 Kernel、PostgreSQL transactional outbox、
VDA5050 3.0、Open-RMF 和模拟车辆之间的安全边界。这里的 `cancel` 不是一个
立即改数据库状态的按钮，而是一个需要车辆事实确认的持久化控制命令。

## 1. 已实现范围与 V0.59 相邻契约

本文主要记录已经验收的 `cancelOrder` 闭环。V0.58 order route durable
pause/resume 也已通过真实 PostgreSQL/EMQX 与完整 RMF 验收；其相邻契约和证据记录在
[`23-durable-pause-resume-control.md`](23-durable-pause-resume-control.md)。
V0.59 active-order vehicle alias 使用相同 order control generation、cancel-wins 和
同车 FIFO；idle vehicle pause/session 仍是后续工作。

公开入口：

```text
POST /api/v1/transport-orders/{orderId}/cancel
```

对已经下发给车辆的订单，首次请求会在同一 PostgreSQL 事务中：

1. 锁定 TransportOrder、当前车辆和已有 cancel command。
2. 将订单置为 `CANCEL_REQUESTED`，保留 assigned vehicle。
3. 查找该业务订单最新的 `PUBLISHED` ORDER，并把其 vehicle、VDA orderId/updateId
   snapshot 保存到唯一 `ControlCommand(CANCEL_ORDER)`；同时保存稳定 `actionId`
   和按该车 `instantActions` topic 单调递增的 `headerId`。
4. 写入 `messageType=INSTANT_ACTION` 的 outbox row，payload 为 VDA5050 v3
   `cancelOrder`，topic 为该车的 `instantActions` topic。

HTTP `202` 响应返回：

```json
{
  "order": {"status": "CANCEL_REQUESTED"},
  "publish": {
    "mode": "postgres-outbox",
    "messageId": "stable-outbox-id",
    "deliveryPhase": "PENDING"
  },
  "actionId": "stable-action-id",
  "idempotentReplay": false
}
```

完全相同的重试和 Kernel 重启后的重试复用同一个 `headerId`、`actionId`、
`messageId`、topic 和 immutable payload，并返回 `idempotentReplay=true`。调用方不能把
`PUBLISHED` 当作取消完成；它只表示 broker 已确认接收 MQTT publish。

VDA5050 v3 wire payload 的关键形状是：

```json
{
  "headerId": 7,
  "version": "3.0.0",
  "manufacturer": "demo",
  "serialNumber": "sim-001",
  "actions": [
    {
      "actionType": "cancelOrder",
      "actionId": "stable-action-id",
      "blockingType": "NONE",
      "actionParameters": [
        {"key": "orderId", "value": "latest-published-vda-order-id"}
      ]
    }
  ]
}
```

字段名是 `actions`，不是 `instantActions`；`cancelOrder` 的 blockingType 为
`NONE`，目标 orderId 作为 action parameter 发送。header 分配在车辆行锁内完成，
数据库唯一约束保护同一 vehicle/header；同车后续控制命令继续递增，重放则稳定
复用原 header。

## 2. 状态机与所有权

```text
ASSIGNED / active
  -> CANCEL_REQUESTED
      -> matching instantAction FINISHED -> CANCELED -> release order assignment
           -> loaded/errors -> vehicle MANUAL_REQUIRED; otherwise IDLE
      -> matching instantAction FAILED   -> MANUAL_REQUIRED (keep vehicle)
      -> WAITING / INITIALIZING / RUNNING / PAUSED -> stay CANCEL_REQUESTED
```

在 `CANCEL_REQUESTED` 期间：

- 订单继续保留 `assignedVehicleId`；车辆也继续保留 `currentOrderId`。
- 普通 node progress 或最终节点 state 不能把订单推进为 `COMPLETED`。
- cancel-wins：order route 与 V0.59 vehicle alias 对 `CANCEL_REQUESTED` 后的新
  pause/resume 请求必须
  返回 `409 ORDER_PAUSE_NOT_ALLOWED` / `ORDER_RESUME_NOT_ALLOWED`，不能用 `202`
  包装 no-op，也不能创建可执行
  command。已经 durable commit 的旧 pause/resume ACK 只能作为历史车辆事实，不能把
  订单改回 `PAUSED` 或恢复执行；failure recovery、reassign、重复 dispatch 和通用
  manual release 也不能绕过未解决的 cancel command。
- cancel 创建本订单更大的 `commandSequence`；前一个仍为 `REQUESTED` 的
  pause/resume command 逻辑转为 `SUPERSEDED`。只有仍为 `PENDING/FAILED`、
  `attempt_count=0` 且无 `last_error` 的 INSTANT_ACTION outbox row 可在同一事务内证明
  从未发送并安全撤回；任何已尝试/在途/已发布/带错误证据的旧 delivery 仍由同车 FIFO
  先处理或对账，后入队的 cancelOrder 不能越序。command generation 失效本身不代表
  vehicle delivery 消失。
- 上述竞争入口不是先读后写的软约定：订单入口在同一事务中先锁 TransportOrder，
  车辆入口先按普通读取得锁路由、再按 TransportOrder -> Vehicle 顺序锁定并复核双向
  ownership。cancel 在取锁前或等待锁期间提交时，竞争操作必须重读到 durable command
  并 no-op；任务失败在第一阶段提交后、重派前遇到 cancel 时也由 expected-order fence
  放弃重派和 `MANUAL_REQUIRED` fallback。
- 车辆的 `currentOrderId` 若在普通读与行锁之间变化，车辆入口会退出事务并从新关联
  重新尝试，不能拿旧订单锁后继续写新关联。重试耗尽时 pause/register/manual release
  明确失败；OFFLINE/UNSTABLE 仍以只锁车辆、不再读取订单的降级路径保存安全状态，
  避免连接事件被并发派单吞掉。只有订单 assignedVehicleId 与车辆 currentOrderId 双向
  一致时才允许读取该订单的 cancel command 或修改订单。
- connection loss 只把车辆标为 `OFFLINE`，不得清空 canceling assignment；车辆重连
  且 action 仍为非终态时恢复 `ONLINE`，订单继续保持 `CANCEL_REQUESTED`。
- cancel action 尚未出现在 state、但同一可信 state 已带 errors 时，订单仍保持
  `CANCEL_REQUESTED` 和原 assignment，车辆进入 `MANUAL_REQUIRED`；该错误不能落入
  普通 failure/reassign 路径。
- 只有匹配持久化 ControlCommand/latest-published ORDER snapshot 的同一
  `actionId` 才能结束控制流程；`actionType` 可省略，若提供则必须为
  `cancelOrder`。
- `FINISHED` 才把订单置为 `CANCELED`、把未成功 step 置为 `SKIPPED` 并解除订单
  assignment。它不证明车辆已经卸载：`loaded` 原值必须保留；若 loaded=true 或
  state 含 errors，车辆进入 `MANUAL_REQUIRED`，只有未载货、无错误且不处于
  ERROR/MAINTENANCE 的车辆才可回到空闲态。若可信 cancel ACK 同帧仍报告
  `paused=true`，车辆必须进入 `MANUAL_REQUIRED`，不能误置 `IDLE`；只要订单存在
  durable pause/resume 历史，缺失顶层 `paused` 也视为未知并 fail-closed 到人工态。
- `FAILED` 将订单和车辆置为 `MANUAL_REQUIRED`，不释放占用，等待人工确认现场事实。
- `FAILED` 是控制命令终态；随后到达的同 action `FINISHED` 也返回冲突且不能自动
  释放车辆。通用 pause/recovery/manual-release API 对该聚合保持 no-op；现场确认、
  专用人工释放或重试新控制命令的 API 仍属于后续工作。

Kernel 在应用 `FINISHED/FAILED` 前先 settle 对应 control outbox delivery：若该行仍
是 `PENDING/IN_FLIGHT/FAILED`，转为 `SUPERSEDED` 并清除 claim/lease/error；若已经
是 `PUBLISHED` 则保持 `PUBLISHED`。因此车辆 ACK 先于 worker 的 publish-result
落库时，旧 worker 的 token 也不能再覆盖终态，且同一车辆的下一条消息不再被旧
控制行阻塞。

同一终态 ACK 可以在 Kernel 重启或车辆重连后重放。精确 FINISHED replay 会恢复
车辆 `connectionStatus=ONLINE`、清空 current order，并再次执行上述
loaded/errors 安全判定；精确 FAILED replay 会恢复 ONLINE，同时保持订单占用和
`MANUAL_REQUIRED`。终态 replay 不生成新 command，也不放松 identity fence。
FINISHED command 后若收到同一可信 tuple、但没有 action state 的 errored telemetry，
订单仍保持 `CANCELED` 且车辆 current order 必须保持为空；车辆可保守进入
`MANUAL_REQUIRED`，但历史错误不能重新占用已取消订单。

完全没有 `PUBLISHED` ORDER，且存在可核验的当前 ORDER outbox history、其中所有
可失效行都从未进入投递尝试时，订单可在事务内直接进入 `CANCELED`，不生成无
意义的 MQTT instantAction。该本地结果仍保存稳定的 FINISHED control receipt，
因此重复请求和服务重启不会生成新的 command identity。安全本地取消也不把
`loaded` 改成 false：有分配车辆时保留其物料事实；loaded=true 的车辆解除订单
assignment 后进入 `MANUAL_REQUIRED`，未载货且不在 ERROR/MAINTENANCE 时才可回
`IDLE`。

安全失效的精确条件是 ORDER 为 `PENDING/FAILED`、`attempt_count=0` 且
`last_error` 为空。`IN_FLIGHT`，以及任何曾尝试或保留错误证据的
`PENDING/FAILED` ORDER 都可能已经到达车辆，取消返回
`409 VDA5050_OUTBOX_DELIVERY_UNCERTAIN`，整个事务不产生部分修改。人工 requeue
虽然重置 attempt budget，却保留 `last_error`，不能绕过此防线。在 transactional
模式中，订单已经分配且存在 persisted dispatch，却完全找不到对应的当前 ORDER
outbox history，同样不是“从未投递”的证据，cancel 必须以 `409` 拒绝；reassign
也必须拒绝，不能借缺失历史把旧车所有权静默转移。满足安全条件且 history 完整的
ORDER 才先转为 `SUPERSEDED`，再根据是否存在历史 `PUBLISHED` ORDER 选择 durable
cancel 或本地取消。

## 3. VDA5050 identity fencing

Kernel 接受 cancel ACK 前必须同时满足：

- order 与唯一持久化 `ControlCommand(CANCEL_ORDER)` 属于同一聚合，且当前/终态
  assignment 满足该 command 的车辆所有权规则；
- manufacturer 和 serialNumber 对应 command 捕获的 assigned vehicle；
- state 的 orderId 和 orderUpdateId 等于 command 创建时捕获的最新
  `PUBLISHED` ORDER snapshot，而不是后来可能变化的 current dispatch update；
- `(lastNodeId, lastNodeSequenceId)` 精确存在于订单持久化 aggregate route，且
  sequence 进度不倒退；
- `instantActionStates` 中存在唯一、完整且 actionId 精确匹配 command 的 object；
- actionType 可以省略；如果 state 提供该字段，其值必须为 `cancelOrder`；
- actionStatus 是受支持的 VDA5050 状态。

旧车辆、旧/未来 snapshot、其他订单、未知 node occurrence、同 nodeId 错 sequence、
错误 actionId、错误且明确提供的 actionType、重复或冲突 action object、未知
actionStatus 都不能改变订单或释放车辆。解析器按数组中的单个 object 关联字段，
不使用跨 object 的全局字符串匹配。回环/折返及重复 nodeId/edgeId 合法，route
occurrence 必须由 sequenceId 区分。

模拟车辆按 actionId 幂等处理 at-least-once 重投：同一 command 可以重发相同
FINISHED ACK，但旧 actionId 永远不能取消后来接受的新订单。

VDA5050 允许 state 保留历史 `instantActionStates`。Gateway 会先按业务 order 查找
该订单的 durable cancel command，只有精确 actionId（以及合法的可选 actionType）
才进入控制路径；新订单 state 中携带上一单 FINISHED 记录时仍走普通进度/重连
处理。若 cancel 恰好在 Gateway 的首次预读与 reconnect 行锁之间提交，Gateway 会在
reconnect 事务后重新读取 command，并把同一帧精确 ACK 交给原子 reducer，避免一次性
MQTT ACK 丢失。当前还没有 durable `clearInstantActions`，所以历史数组长期增长、消息体
膨胀和车端实现上限仍是明确的产品化风险。

## 4. Open-RMF 边界

RMF task cancellation 和车辆 VDA5050 cancellation 是两个不同的安全动作：

- `rmf_task_api_client_node` 观察 Kernel 的 `CANCEL_REQUESTED`，以稳定
  `<dispatch-request-id>:cancel` 发送官方 `cancel_task_request` 到
  `task_api_requests`，并按 request id 关联 response。
- TaskManager 负责终止 RMF running task，并触发 EasyFullControl stop 生命周期。
- Kernel/outbox worker 是车辆 `cancelOrder` 的唯一拥有者和 MQTT publisher；
  ROS adapter 不绕过 Kernel 直接向车辆发控制命令。
- EasyFullControl stop 后仍必须允许 canonical VDA state 回到 Kernel，不能因为
  navigation execution 已清理而丢掉匹配的 cancel FINISHED ACK。
- stop 与稳定 actionId 探测并发时，adapter 先缓存 ACK；actionId 尚未知时不得 drain
  或丢弃该 payload，探测完成后再按精确 identity 回放。Kernel 返回控制终态后，adapter
  先用保留 aggregate route 的 `(lastNodeId,lastNodeSequenceId)` 更新 RMF waypoint，
  再释放 stop execution；位置无法对齐时车辆保持不可分配并等待人工处理。

因此 RMF 已接受 cancel 不等于车辆已停，车辆 ACK 到达也不替代 RMF task 取消；
联合 smoke 必须观察两侧都完成。

## 5. 故障恢复与验证

`control_commands` 保存 command identity 和终态，`vda5050_outbox` 通过
`control_command_id` 关联 immutable instantAction。worker 延续 ORDER command
已有的 lease、claim token、同车顺序、QoS 1/PUBACK、退避和 at-least-once 语义。

主要验证入口：

```bash
make cpp-test
make transactional-outbox-smoke
make rmf-real-smoke
```

既有专项 smoke 覆盖 exact replay、Kernel/worker 重启、broker 中断、lease 回收、
数据库 payload 与 MQTT payload 一致、VDA5050 v3 wire/per-vehicle header、
IN_FLIGHT/FAILED/requeue/history 缺失的交付不确定冲突、安全 ORDER supersede、
pause/offline/reconnect/final-node 的 cancel-wins fencing、latest-published/action
identity fencing、ACK settlement/stale-worker fencing、同车队列解阻、terminal
replay 连接恢复、FAILED 人工介入、FINISHED/本地取消的 loaded 安全，以及真实 RMF
running task 取消和 stop 后 ACK 回传。C++ deterministic race matrix 还会在各控制入口
取得 order lock 前提交 cancel，覆盖 pause/resume/failure、车辆状态切换、manual
release、RMF begin、register、reconnect，以及 failure apply 提交后的重派窗口。
测试还覆盖 Gateway 预读/reconnect 竞态、车辆关联锁后变化重试、单向 stale ownership、
终态无 action 错误帧不复活订单，以及 RMF cancel ACK 的缓存与精确 waypoint 映射。

V0.58 已在这些 cancel 断言之上验证 pause/resume 未决期间的 cancel-wins、旧 action
ACK fencing、从未尝试 delivery 的安全 `SUPERSEDED` 与 paused 事实保留；真实
transactional smoke 报告 `unattemptedPauseCancelVerified=true`。
V0.59 vehicle alias 不获得新的 control 优先级：解析 active order 后仍进入相同
sequence/fence，未决控制返回 `VEHICLE_CONTROL_IN_PROGRESS`，不能越过 cancel 或旧
pause/resume delivery。

## 6. 尚未完成

- idle vehicle pause/session、actor-aware receipt 和 Operations mutation 仍 deferred；
  active-order vehicle alias 已在 V0.59 验收。
- durable `clearInstantActions`，以及历史 `instantActionStates` 的容量上限、清理和
  告警策略。
- RMF adapter 自身进程退出后的 execution 重新挂接。
- 生产级控制命令积压、FAILED、超时和人工重试告警/API。
- 多车 traffic conflict、replan 与 cancel 竞态验证。
