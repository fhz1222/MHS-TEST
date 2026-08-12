# Durable Pause / Resume 控制闭环

本文冻结 C++ PoC V0.59 的 durable pause/resume v1 契约。V0.58 已完成 order route，
V0.59 在不复制状态机的前提下增加 active-order vehicle workflow alias。两种入口最终
都创建 order-owned `START_PAUSE` / `STOP_PAUSE`，并共享 PostgreSQL transactional
outbox、VDA5050 3.0 与车辆 state 的安全边界。实现和验收结果必须分别记录；本文描述
目标行为，不以文档本身证明真实 PostgreSQL、EMQX、Open-RMF 或 UI smoke 已通过。

## 1. 范围与非目标

公开控制面包含：

```text
POST /api/v1/transport-orders/{orderId}/pause
POST /api/v1/transport-orders/{orderId}/resume
POST /api/v1/vehicles/{vehicleId}/pause
POST /api/v1/vehicles/{vehicleId}/resume
GET  /api/v1/transport-orders/{orderId}/control-commands/{commandId}
```

- pause 只为当前 vehicle-owned order 创建 `START_PAUSE`。
- resume 只为已经由车辆确认暂停的 order 创建 `STOP_PAUSE`。
- VDA5050 actionType 固定为标准动作 `startPause` / `stopPause`，不是
  `pause` / `resume`，也不是可由调用方改写的车厂动作名。
- 同一 order 可经历多轮 pause/resume；每轮使用新的 command/action/message，exact
  replay 始终复用原身份。
- vehicle route 只面向“该车辆当前拥有的非终态订单”。它先校验 vehicle 与 order 的
  双向 ownership，再调用完全相同的 order workflow；不是第二套车辆状态机。
- 新 vehicle request 创建的 command 仍归属解析出的 order，响应中的
  `requestScope=VEHICLE` 只记录入口身份；order route 创建的 command 为
  `requestScope=ORDER`。
- idle vehicle pause、独立 vehicle pause session 及其恢复仍留待后续设计。车辆存在
  但没有当前非终态订单时必须拒绝，不能只翻转本地 vehicle status。
- Operations UI 本轮只识别并展示新状态，不提供 pause/resume/cancel mutation。

## 2. 请求、权限与幂等

pause 和 resume 都要求：

```http
Authorization: Bearer <gateway-managed-token>
Idempotency-Key: <visible-ascii-key>
Content-Type: application/json
```

```json
{
  "reason": "Operator requested a controlled pause"
}
```

请求体只允许 `reason`。reason 必须非空、不含 C0/DEL 控制字符，OpenAPI 上限为
1024 字符，Kernel 还应在数据库调用前执行 1024 UTF-8 bytes 上限。未知字段、重复
字段、无效 JSON、缺少/空 key 均不能开始数据库 mutation。

产品 Gateway 权限为：

- order 与 active-order vehicle pause/resume：`transport-order.pause`
- cancel：`transport-order.cancel`

两项权限互不隐含。当前 direct C++ Kernel listener 位于可信服务网，自己不解析
Bearer 或执行 RBAC；生产入口必须由 Gateway 完成认证和精确权限检查。actor 只能
来自认证上下文，不能由 request body 自报。V0.59 Kernel receipt 仍不持久化 actor；
Gateway 必须在转发前按 principal 隔离外部 key namespace。

order route 的 Idempotency-Key 在 Kernel 的 order scope 内绑定 endpoint 和验证后的
exact strict request。vehicle route 则在 vehicle scope 内绑定 endpoint 和 strict
reason；首次请求成功解析的 order 也永久记录在 command 上。首次 durable commit
返回 `202`。完全一致的 replay 在任何当前 active-order/新命令资格检查之前解析，返回
`200`，不分配新的 command sequence、actionId、headerId、messageId 或 payload。
因此，同一 vehicle + endpoint + key + reason 即使跨越订单切换，也必须 exact replay
原 command 和原 order，不能把旧 key 重新绑定到新 order。相同 key 绑定不同 endpoint
或 strict request 返回 `409 IDEMPOTENCY_KEY_CONFLICT`。

## 3. 三条独立状态轴

成功响应不能只返回 TransportOrder。`data` 同时包含：

```json
{
  "order": {
    "orderId": "to_001",
    "status": "PAUSE_REQUESTED"
  },
  "command": {
    "commandId": "ctrl_001",
    "commandSequence": 2,
    "requestScope": "VEHICLE",
    "commandType": "START_PAUSE",
    "actionType": "startPause",
    "vehicleId": "sim_amr_001",
    "actionId": "pause_001",
    "headerId": 8,
    "vdaOrderId": "vda_to_001",
    "vdaOrderUpdateId": 5,
    "reason": "Operator requested a controlled pause",
    "status": "REQUESTED",
    "targetPaused": true,
    "restoreOrderStatus": "ASSIGNED",
    "restoreCurrentStep": "WAITING_RMF_NAVIGATION",
    "restoreVehicleStatus": "EXECUTING"
  },
  "publish": {
    "mode": "postgres-outbox",
    "topic": "vda5050/v3/demo/sim-001/instantActions",
    "target": "msg_001",
    "messageId": "msg_001",
    "deliveryPhase": "PENDING"
  },
  "vehicleAckPhase": "PENDING",
  "idempotentReplay": false
}
```

三个 phase 不能互相替代：

| 轴 | 值 | 能证明什么 |
| --- | --- | --- |
| command.status | REQUESTED / FINISHED / FAILED / SUPERSEDED | durable 业务控制意图当前结论 |
| publish.deliveryPhase | PENDING / IN_FLIGHT / PUBLISHED / FAILED / SUPERSEDED | outbox/MQTT transport 进度；PUBLISHED 只到 broker PUBACK |
| vehicleAckPhase | PENDING / FINISHED / FAILED / SUPERSEDED | exact VDA5050 action + linked `paused` 的车辆事实 |

`202`、`REQUESTED` 或 `PUBLISHED` 都不能显示成“车辆已暂停/恢复”。`SUPERSEDED`
只表示业务控制意图不再拥有聚合，也不证明车辆执行过对应 action。

GET receipt 仍使用 command 实际归属的 orderId，只读取 exact order/command 当前三轴
状态，不 publish、不 retry、不 supersede。它对 `ORDER` / `VEHICLE` 来源的 command
返回相同 envelope。order 或 command 不存在、或 command 不属于该 order 时返回 404。

## 4. 领域状态机与恢复快照

```text
eligible active order
  -> START_PAUSE committed
  -> PAUSE_REQUESTED (keep vehicle ownership)
       -> exact FINISHED + paused=true -> PAUSED
       -> exact FAILED                -> MANUAL_REQUIRED (keep ownership)
       -> non-terminal/no exact ACK   -> PAUSE_REQUESTED

PAUSED
  -> STOP_PAUSE committed
  -> RESUME_REQUESTED (vehicle is still physically paused)
       -> exact FINISHED + paused=false -> restore exact saved order/step/vehicle
       -> exact FAILED                 -> MANUAL_REQUIRED (keep ownership)
       -> non-terminal/no exact ACK    -> RESUME_REQUESTED
```

START_PAUSE 保存暂停前 `restoreOrderStatus`、`restoreCurrentStep` 和
`restoreVehicleStatus`。pause 不得用 `PAUSED` 文本覆盖业务进度，resume ACK 也不得
硬编码回 `ASSIGNED/EXECUTING`。STOP_PAUSE 绑定最近一轮已完成的 START_PAUSE 快照，
恢复该精确阶段。缺少、冲突或跨 cycle 的快照必须失败关闭，不能猜测。

`commandSequence` 在同一 order 内单调递增。数据库不能用
`UNIQUE(order_id, command_type)` 限制 START/STOP，因为这会阻止第二轮 pause；应以
durable idempotency binding、sequence 和 active-command fence 串行化每一轮。

## 5. VDA5050 wire 与车辆 ACK

START_PAUSE payload 的关键形状为：

```json
{
  "headerId": 8,
  "version": "3.0.0",
  "manufacturer": "demo",
  "serialNumber": "sim-001",
  "actions": [
    {
      "actionType": "startPause",
      "actionId": "pause_001",
      "blockingType": "NONE"
    }
  ]
}
```

STOP_PAUSE 只把 actionType 换为 `stopPause` 并使用新的 action/header/message identity。
两者都没有 `orderId` action parameter；该 parameter 只属于当前 cancelOrder 契约。

`VdaState.paused` 必须表示为 optional boolean。缺字段不能被解释为 false。一个终态
ACK 只有同时满足以下条件才可改变聚合：

- reporting manufacturer/serial 精确属于 command 捕获的 vehicle；
- state orderId/updateId 匹配 command 捕获的 current VDA snapshot；
- `(lastNodeId,lastNodeSequenceId)` 是可信 aggregate route occurrence；
- `instantActionStates` 中有唯一 exact actionId；
- actionType 若存在，START 只能是 `startPause`，STOP 只能是 `stopPause`；
- START 的 FINISHED 同帧必须有 `paused=true`；STOP 的 FINISHED 必须有
  `paused=false`。

WAITING、INITIALIZING、RUNNING、PAUSED、RETRIABLE 仍属于 PENDING ACK。FINISHED
却缺失/矛盾 linked paused 时返回 `VDA5050_CONTROL_ACK_INCONSISTENT`，不结算 command，
允许后续正确 state 重试。FAILED 进入人工处置并保留 assignment。旧 vehicle、旧/未来
update、历史 actionId、错误 actionType、重复/conflicting action object 都不能改变聚合。

## 6. Cancel-wins 与并发

cancel 仍是更高优先级的终止控制。它可在 `PAUSE_REQUESTED`、`PAUSED` 或
`RESUME_REQUESTED` 期间创建更大的 `commandSequence`、取得订单所有权并进入
`CANCEL_REQUESTED`。前一个仍为 `REQUESTED` 的 START_PAUSE/STOP_PAUSE command
逻辑上转为 `SUPERSEDED`；这首先关闭业务 generation。若其 INSTANT_ACTION 仍为
`PENDING/FAILED`、`attempt_count=0` 且没有 `last_error`，cancel 可在同一事务内证明
它从未发送并安全转为 delivery `SUPERSEDED`。

任何已尝试、`IN_FLIGHT`、`PUBLISHED` 或带错误证据的旧 control outbox row 都保留
自身 delivery phase，同车 FIFO 不允许后入队的 cancelOrder 越过它。已尝试或发布的
action 不能从车辆撤回；随后到达的旧 startPause/stopPause ACK 只能作为历史车辆事实，
不能覆盖 cancel 状态、释放 assignment 或恢复执行。系统依靠顺序交付的 cancelOrder
和后续车辆 state 收敛。
cancel FINISHED 若同一可信 state 仍有 `paused=true`，订单可以结束，但车辆必须进入
`MANUAL_REQUIRED`，不能误置 `IDLE`。只要存在 durable pause/resume 历史，缺失顶层
`paused` 同样视为未知并 fail-closed 到 `MANUAL_REQUIRED`。

所有 order control mutation 遵守 TransportOrder -> Vehicle 的锁顺序，并在锁内重新
核对双向 ownership、当前 command 和 VDA snapshot。vehicle route 在解析当前 order
后也必须使用这套锁序和事务，不能先修改 vehicle 再补 command。exact replay 不因
订单后来变为 PAUSED、恢复执行、CANCEL_REQUESTED、terminal，或 vehicle 已换单而
重新执行。

## 7. HTTP 错误

| HTTP | error.code | 含义 |
| ---: | --- | --- |
| 400 | IDEMPOTENCY_KEY_REQUIRED | required key 缺失 |
| 400 | VALIDATION_ERROR | key 非 visible ASCII/超长，或 strict reason body 非法 |
| 401 | AUTHENTICATION_REQUIRED | 产品 Gateway 未认证；direct listener 不实现该检查 |
| 403 | PERMISSION_DENIED | 缺少 exact pause/cancel 权限 |
| 404 | ORDER_NOT_FOUND | order 不存在 |
| 404 | VEHICLE_NOT_FOUND | vehicle route 的 vehicle 不存在 |
| 404 | ORDER_CONTROL_COMMAND_NOT_FOUND | GET command 不存在、不属于该 order 或不是 pause/resume command |
| 409 | IDEMPOTENCY_KEY_CONFLICT | key 已绑定其他 request |
| 409 | ORDER_CONTROL_IN_PROGRESS | 非 replay 的另一控制正在拥有订单 |
| 409 | ORDER_PAUSE_NOT_ALLOWED | 当前状态不允许创建 START_PAUSE |
| 409 | ORDER_RESUME_NOT_ALLOWED | 未确认 PAUSED 或无可信快照 |
| 409 | ORDER_CONTROL_OWNERSHIP_CONFLICT | order/vehicle 双向 ownership 不一致 |
| 409 | ORDER_CONTROL_VEHICLE_OFFLINE | 当前 assigned vehicle 不在线 |
| 409 | DURABLE_ORDER_CONTROL_UNAVAILABLE | Kernel 未启用 PostgreSQL transactional outbox |
| 409 | VDA5050_OUTBOX_HISTORY_NOT_FOUND | current dispatch 没有可绑定的 durable ORDER history |
| 409 | ORDER_CONTROL_OUTBOX_MESSAGE_NOT_FOUND | 已有 command 缺失 durable delivery；replay/GET 都必须失败关闭 |
| 409 | VEHICLE_CONTROL_NO_ACTIVE_ORDER | vehicle 没有当前非终态 order；idle session 不受支持 |
| 409 | VEHICLE_CONTROL_OWNERSHIP_CONFLICT | vehicle.currentOrderId 与 order.assignedVehicleId 不双向一致 |
| 409 | VEHICLE_CONTROL_IN_PROGRESS | 非 replay 的另一控制正在拥有当前 order |
| 409 | VEHICLE_PAUSE_NOT_ALLOWED | 当前 active order 状态不允许 START_PAUSE |
| 409 | VEHICLE_RESUME_NOT_ALLOWED | 当前 active order 未确认 PAUSED 或无可信快照 |
| 409 | VEHICLE_CONTROL_VEHICLE_OFFLINE | vehicle route 的目标车辆不在线 |
| 409 | DURABLE_VEHICLE_CONTROL_UNAVAILABLE | vehicle route 未启用 PostgreSQL transactional outbox |
| 409 | VEHICLE_CONTROL_OUTBOX_HISTORY_NOT_FOUND | current active dispatch 没有可绑定的 durable ORDER history |
| 409 | VEHICLE_CONTROL_OUTBOX_MESSAGE_NOT_FOUND | vehicle-scope replay 的已有 command 缺少 durable delivery |
| 409 | VDA5050_CONTROL_ACK_INCONSISTENT | state reducer 收到的终态 action 与 linked paused 矛盾 |

vehicle route 先应用 active-command fence：例如 START_PAUSE 仍为 REQUESTED 时发起
resume，返回 `VEHICLE_CONTROL_IN_PROGRESS`；只有不存在未决 control、但订单未确认
PAUSED 或快照不可信时，才返回 `VEHICLE_RESUME_NOT_ALLOWED`。

不允许把“订单存在但状态不允许”误报为 404，也不能用 HTTP 202 包装一个被 cancel
吞掉的新 pause/resume command。

## 8. Operations UI 边界

V0.59 仍只要求 Operations Desk：

- 接受 `PAUSE_REQUESTED` / `RESUME_REQUESTED`；
- 用 warning tone 展示两种 acknowledgement-pending 状态；
- 将两者计入仍占用车辆的 active assignments；
- 不乐观显示 PAUSED/恢复完成。

本轮不增加控制按钮、Bearer session、reason dialog、stable-key uncertain retry 或
command polling UI。未来 mutation UI 必须在 Gateway RBAC、GET receipt 和结果未知
重试策略同时可用后再开放。

## 9. 验收结果

V0.58 完成声明已经满足：

1. C++ 状态机/HTTP 测试覆盖 strict request、exact replay/冲突、GET receipt、
   linked `paused` fencing、FAILED、旧 ACK 和两个完整 pause/resume cycle。
2. migration 与 PostgreSQL repository 覆盖 order-scoped sequence/key、snapshot、
   active-command fencing 和事务回滚。
3. `make transactional-outbox-smoke` 真实 PostgreSQL + EMQX 通过，区分 durable
   commit、PUBACK 与 vehicle ACK，并覆盖 Kernel restart、wire identity、snapshot
   restore 和 cancel-wins；摘要包含 `unattemptedPauseCancelVerified=true`。
4. 完整 `make rmf-real-smoke` 返回 0，真实 dispatcher、EasyFullControl、Kernel、
   outbox worker、EMQX、ROS bridge 和 mock vehicle 形成闭环；摘要包含
   `durableRmfPauseResumeVerified=true`、`pauseHoldSamples=10` 和
   `pauseRmfCancelPublishCount=0`。
5. running task 在十次 hold 采样中保持同一 task/plan 和 execution occurrence；
   stopPause 恢复 snapshot 后沿用同一 task/plan 完成。retained floor 到 RMF projection
   修正后，携带历史 cancel ACK 的下一单也从精确 waypoint 继续并完成。
6. OpenAPI 0.12.0、workspace checker、前端 test/build 与 diff check 已通过。

V0.59 active-order vehicle alias 的完成门槛也已满足：

1. 四个公开 POST 路由返回同一 `KernelOrderControlRequestEnvelope`，command 明确
   `requestScope=ORDER|VEHICLE`，首次 commit 为 202，exact replay 为 200。
2. vehicle route 覆盖 strict key/reason、vehicle not found、无 active order、ownership
   conflict、in-progress、pause/resume 状态不允许、offline 和 durable outbox 缺失；任一
   失败都不产生局部订单/车辆状态翻转。
3. 同 vehicle + key 在订单切换后 exact replay 原 order/command；不能对新 order 生成
   第二个 action/outbox message。order route 的既有 replay identity 保持兼容。
4. PostgreSQL migration/repository、HTTP/Kernel 测试和 transactional smoke 证明
   `request_scope` 可重启恢复、两种入口共享 order sequence/FIFO/cancel-wins 与 exact
   vehicle ACK reducer；真实 PostgreSQL + EMQX 摘要报告
   `vehicleScopedReplayAfterReassignmentVerified=true`。
5. 完整真实 RMF smoke 报告
   `activeOrderVehicleScopedPauseResumeVerified=true`、
   `durableRmfPauseResumeVerified=true`、`pauseHoldSamples=10` 和
   `pauseRmfCancelPublishCount=0`；同一 task/plan 在暂停期间保持，恢复后继续并完成。
6. OpenAPI 0.13.0、workspace checker、文档引用和既有 UI test/build 均通过。

仍不在本轮范围：idle-vehicle pause、独立 vehicle pause session、control timeout/人工
retry API、durable clearInstantActions、actor-aware receipt、Operations mutation、
Adapter 进程重启后的 RMF execution 重新挂接、生产 Kernel 内建 TLS/RBAC，以及多车
traffic negotiation。
