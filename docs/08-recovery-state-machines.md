# 异常恢复状态机

## 1. 目标

第一版重点保障两类秒级恢复：

- 任务失败重派
- 车辆掉线恢复

系统应优先自动恢复；无法确认安全性或状态一致性时，进入人工确认，不允许盲目恢复。

## 2. 任务失败状态机

```text
RUNNING
   |
   v
FAILED
   |
   v
RECOVERY_ANALYSIS
   |
   +--> RETRY_SAME_VEHICLE
   |          |
   |          +--> RUNNING
   |          +--> RECOVERY_ANALYSIS
   |
   +--> REPLAN_ROUTE
   |          |
   |          +--> RUNNING
   |          +--> RECOVERY_ANALYSIS
   |
   +--> REASSIGN_VEHICLE
   |          |
   |          +--> ASSIGNED
   |          +--> MANUAL_REQUIRED
   |
   +--> WAIT_DEVICE
   |          |
   |          +--> RUNNING
   |          +--> MANUAL_REQUIRED
   |
   +--> MANUAL_REQUIRED
```

## 3. 任务失败分类

| 失败类型 | 默认策略 |
| --- | --- |
| PICK_FAILED | 原车重试，超过次数转人工 |
| DROP_FAILED | 原车重试，超过次数转人工 |
| ACTION_TIMEOUT | 等待设备或重试动作 |
| PATH_BLOCKED | 重新规划路径 |
| VEHICLE_ERROR | 换车重派或转人工 |
| BATTERY_LOW | 换车重派，原车去充电 |
| RMF_PLAN_FAILED | 降低约束重试或转人工 |
| GATEWAY_TIMEOUT | 检查车辆连接，必要时重派 |

当前 C++ PoC V0.48 已落地：

- `parse_vda5050_state_json` 可提取 `errors[].errorType`。
- `TaskFailureAssessment` 将 VDA5050 错误映射为 `RETRY_SAME_VEHICLE`、`REPLAN_ROUTE`、`REASSIGN_VEHICLE`、`WAIT_DEVICE` 或 `MANUAL_REQUIRED`。
- `PICK_FAILED` 在车辆未载货时进入 `RETRY_SAME_VEHICLE`，订单状态进入 `RECOVERING`。
- `VEHICLE_ERROR`、`BATTERY_LOW`、`GATEWAY_TIMEOUT` 在未载货时进入 `REASSIGN_VEHICLE`；已载货时进入 `MANUAL_REQUIRED`。
- `KernelEngine::handle_task_failure_recovery` 已执行 `REASSIGN_VEHICLE`：优先同车队同车型备用车，其次同车队空闲车，最后任意在线空闲车。
- PostgreSQL outbox 模式只会在重派聚合事务中把同订单从未尝试、`attempt_count=0` 且无 `last_error` 的旧车 `PENDING/FAILED` ORDER 置为 `SUPERSEDED`，并使用按 VDA5050 order identity 跨车辆单调递增的新 `orderUpdateId` 入队。
- 如果旧车 ORDER 是 `IN_FLIGHT`，或是任何曾尝试/保留错误证据的 `PENDING/FAILED`，本次重派按交付不确定失败；已分配且有 dispatch、却缺少对应 ORDER outbox history 时也拒绝。requeue 保留错误证据，不能绕过该防线。
- 已经 `PUBLISHED` 的旧车 command 无法由数据库撤回，自动重派不等同于已向旧车发送 VDA5050 cancel；旧车安全停止仍需显式取消和 state 对账。
- 没有可用备用车时，订单进入 `MANUAL_REQUIRED`，原故障车保留 `ERROR`，等待人工确认。
- failure state 的第一阶段聚合提交后，自动重派以该订单的 status、assignment、step、
  `(currentNodeId,currentNodeSequenceId)` 和进度作为 expected-order fence。第二阶段重新
  `FOR UPDATE` 锁订单；并发 cancel 或其他 state 已改变聚合时，重派和 manual fallback
  都返回 superseded/cancel-pending，不覆盖新所有者的状态。
- HTTP/VDA5050 state 入口返回 `taskFailure`，自动重派成功时额外返回 `reassign` 调度结果，便于上游系统回调和审计。
- `PATH_BLOCKED` 和 `RMF_PLAN_FAILED` 进入 `REPLAN_ROUTE`。

## 3.1 Durable Cancel 状态机

```text
active order
  -> CANCEL_REQUESTED (keep vehicle ownership)
       -> matching cancelOrder FINISHED -> CANCELED -> release order assignment
            -> loaded/errors -> vehicle MANUAL_REQUIRED; otherwise IDLE
       -> matching cancelOrder FAILED   -> MANUAL_REQUIRED (keep vehicle)
       -> non-terminal/mismatched state -> CANCEL_REQUESTED
```

取消请求、ControlCommand 和 INSTANT_ACTION outbox row 属于同一聚合事务。
只有从未尝试、`attempt_count=0` 且无 `last_error` 的 `PENDING/FAILED` ORDER 可
supersede 后安全本地结束；`IN_FLIGHT` 或任何有投递尝试/错误证据的 ORDER 都返回
交付不确定冲突。已经发到车端的命令必须按持久化 ControlCommand 中的 assigned
vehicle、最新已发布 ORDER snapshot 和精确 actionId 匹配
`instantActionStates`；actionType 可省略，若提供必须为 `cancelOrder`。普通 final
node 不能越过 `CANCEL_REQUESTED`。详细规则见
`docs/20-durable-cancel-control.md`。

已分配且有 persisted dispatch、却完全缺少当前 ORDER outbox history 时也不能
解释为从未投递，cancel/reassign 都必须拒绝。安全本地取消保留 vehicle.loaded；
loaded=true 时订单可结束，但车辆进入 `MANUAL_REQUIRED`。

## 3.2 Durable Pause / Resume 状态机

```text
active
  -> PAUSE_REQUESTED
       -> exact startPause FINISHED + paused=true -> PAUSED
       -> FAILED -> MANUAL_REQUIRED
       -> pending/mismatched -> PAUSE_REQUESTED

PAUSED
  -> RESUME_REQUESTED
       -> exact stopPause FINISHED + paused=false -> restore saved snapshot
       -> FAILED -> MANUAL_REQUIRED
       -> pending/mismatched -> RESUME_REQUESTED
```

V0.59 允许 order route 和 active-order vehicle alias 进入同一 durable control。
vehicle alias 只解析并核验 vehicle 当前拥有的非终态 order，随后 pause/resume
command、INSTANT_ACTION outbox 和订单中间状态仍在同一个 order-first 事务中持久化；
它不直接翻转 vehicle 状态，PUBACK 也不代表车辆 ACK。START_PAUSE 保存暂停前
order/current-step/vehicle snapshot，多 cycle 用 command sequence 区分。cancel 在
PAUSE_REQUESTED/PAUSED/RESUME_REQUESTED 上仍优先，旧 pause/resume ACK 不能覆盖
CANCEL_REQUESTED。cancel 以更大 sequence 令旧 REQUESTED command 逻辑
SUPERSEDED；从未尝试且无错误证据的 delivery 可原子 `SUPERSEDED`，其余旧 action
保持原 phase 并由同车 FIFO 先处理/对账，cancelOrder 不得越序。真实
V0.59 order route 与 active-order vehicle alias 的 PostgreSQL/EMQX 与完整 RMF 验收
均已通过，后者复用同一状态机并覆盖新增 scope/跨换单 replay case。详见
`docs/23-durable-pause-resume-control.md`。

## 3.3 Runtime 地图回滚状态机

```text
drain Site workload
  -> strict validate explicit archived bundle
  -> ROLLBACK transaction
  -> swap active/previous + generation++ + ledger
  -> restart / controlled rolling load
  -> verify identity before reopening traffic
```

回滚与激活使用相同 blocker：非终态订单、`PENDING/IN_FLIGHT/FAILED` outbox 或
`STARTING/RUNNING` simulation 任一存在都拒绝。它不会迁移活动任务，也不会在线
通知并等待多个 adapter ACK；失败时保持维护窗口并人工处理，不能绕过 blocker
强制切图。详见 `docs/22-runtime-map-activation.md`。

## 4. 任务失败恢复决策

恢复决策输入：

- 当前订单状态
- 当前 TaskStep
- 车辆位置
- 车辆载货状态
- 车辆错误码
- 设备状态
- 路径是否可重规划
- 是否已经取货
- 是否允许换车
- 已重试次数
- 优先级

决策规则：

1. 如果车辆安全状态异常，进入 MANUAL_REQUIRED。
2. 如果车辆掉线，转入车辆掉线恢复流程。
3. 如果未取货，可直接换车重派。
4. 如果已取货，必须确认物料仍在车上。
5. 如果物料状态无法确认，进入 MANUAL_REQUIRED。
6. 如果设备动作超时，先等待设备恢复或重试。
7. 如果路径阻塞，优先请求 RMF 重规划。
8. 如果同一订单恢复超过最大次数，进入 MANUAL_REQUIRED。

## 5. 车辆掉线状态机

```text
ONLINE
   |
   v
UNSTABLE
   |
   +--> ONLINE
   |
   v
OFFLINE
   |
   v
WAIT_RECONNECT
   |
   +--> RECONNECTED
             |
             v
        RECONCILING
             |
             +--> AUTO_RESUME
             +--> REISSUE_ORDER_UPDATE
             +--> REASSIGN_ORDER
             +--> MANUAL_REQUIRED
```

## 6. 掉线检测规则

默认规则：

- 3 秒未收到 state，标记 UNSTABLE。
- 10 秒未收到 state，标记 OFFLINE。
- 收到 connection offline，立即标记 OFFLINE。
- 车辆恢复 state 且 connection online，进入 RECONCILING。

所有阈值应支持配置。

当前 C++ 已落地：

- `VehicleHeartbeatPolicy` 默认 3 秒进入 `UNSTABLE`，10 秒进入 `OFFLINE`。
- `parse_vda5050_connection_json` 可解析 VDA5050 `connectionState`。
- `apply_vda5050_inbound_to_kernel` 对 `CONNECTIONBROKEN` / `OFFLINE` 立即触发车辆离线流程。
- `KernelEngine::mark_vehicle_unstable` 标记车辆连接不稳定，并保留当前任务。
- `POST /internal/v1/vda5050/connection` 接收 Gateway 转发的 connection payload。
- `POST /internal/v1/recovery/vehicles/{vehicleId}/heartbeat-timeout` 接收监控器计算出的 state 超时年龄。

## 7. 车辆重连对账

对账检查项：

| 检查项 | 自动恢复要求 |
| --- | --- |
| orderId | 与系统当前订单一致 |
| orderUpdateId | 不低于系统最近下发版本，或可重发修正 |
| lastNodeId + lastNodeSequenceId | 精确 occurrence 属于已下发路径 |
| agvPosition | 接近路径或可信 waypoint |
| loaded | 与订单阶段一致 |
| actionStates | 无阻断性失败 |
| errors | 无 CRITICAL 错误 |
| safetyState | 可继续运行 |

当前 C++ 已落地的对账项：

- `orderId`、当前 assigned vehicle、车辆 `currentOrderId` 和 dispatch route 车辆身份
  必须共同证明 reporting vehicle 对该聚合的 ownership；不匹配或缺少 dispatch 时
  返回 `IGNORED` 且订单/车辆都不落库，errors 不能绕过该检查。
- `(lastNodeId, lastNodeSequenceId)` 必须精确属于已下发 `RouteSegment`；同 nodeId
  不同 sequence 是不同进度位置，并且 sequence 不得落后于已持久化 current node。
- ownership、route occurrence 和 current progress 全部可信后，errors/载货人工确认
  优先于版本恢复；`orderUpdateId` 落后才进入 `REISSUE_ORDER_UPDATE`，未来版本进入
  `MANUAL_REQUIRED`，不能把未来 tuple 保存成当前进度。
- migration 前 `currentNodeSequenceId=-1` 的订单仅在 current nodeId 在 aggregate route
  中唯一出现时推断 occurrence；重复 nodeId 无法唯一推断时进入
  `RECONNECT_CURRENT_NODE_AMBIGUOUS`，不得自动恢复。
- `errors` 非空时进入 `MANUAL_REQUIRED`。
- 车辆已有载货标记且订单已进入 `MANUAL_REQUIRED` 时，不自动恢复，等待人工确认。
- route 绑定的车辆身份必须匹配 VDA5050 `manufacturer` / `serialNumber`。
- 离线或不稳定车辆收到可信 VDA5050 state 时，`apply_vda5050_inbound_to_kernel` 会先触发 `KernelEngine::reconcile_reconnected_vehicle`。
- 整个 reconnect 聚合变更在一个事务中按 TransportOrder -> Vehicle 顺序加锁；锁后
  再复核 manufacturer/serial 和 ownership，避免与 cancel 竞争时把
  `CANCEL_REQUESTED` 改回 `ASSIGNED/RECOVERING`。
- 重连也不得把 `PAUSE_REQUESTED/RESUME_REQUESTED/PAUSED` 当作普通 AUTO_RESUME：
  必须先按当前 START_PAUSE/STOP_PAUSE actionId 和 optional linked `paused` 对账。
- 普通车辆控制同样按观察到的 current order 先锁订单、再锁车辆；锁后关联变化会从
  新关联重试。只有双向 ownership 成立才修改订单，OFFLINE/UNSTABLE 在持续竞争下也
  至少保存车辆安全状态，不能因为锁路由过期而被吞掉。

重连对账允许合法的回环/折返路线以及重复 nodeId/edgeId；节点和边 occurrence 必须
分别由 sequenceId 区分，不能用 ID 的第一次出现推断车辆位置或完成进度。

## 8. 自动恢复策略

### 8.1 AUTO_RESUME

适用条件：

- 车辆位置可信。
- 订单一致。
- 载货状态一致。
- 无严重错误。
- 未释放路径仍有效。

动作：

- 恢复车辆 ONLINE。
- 继续释放后续路径。
- 订单状态回到掉线前状态。
- 记录恢复事件。

### 8.2 REISSUE_ORDER_UPDATE

适用条件：

- 车辆订单一致。
- 位置可信。
- orderUpdateId 落后。
- 未完成路径可重新下发。

动作：

- Gateway 重发最新 order update。
- 等待车辆确认。
- 成功后恢复执行。

### 8.3 REASSIGN_ORDER

适用条件：

- 车辆无法继续执行。
- 订单未取货，或物料可由其他车辆接续。
- RMF 可重新分配。

动作：

- 原车辆进入故障或维护状态。
- 当前订单进入 RECOVERING。
- 释放可释放资源。
- 重新提交任务分配。

### 8.4 MANUAL_REQUIRED

适用条件：

- 车辆位置不可信。
- 载货状态不可信。
- 路径占用无法确认。
- 存在严重错误。
- 多次自动恢复失败。

动作：

- 停止路径释放。
- 锁定相关订单。
- 告警 Operations Desk。
- 等待人工确认暂停、放行、取消或重派。

## 9. 人工干预操作

V0.59 产品控制范围：

- 按 order 暂停/恢复当前 vehicle-owned order（durable contract；V0.58 真实验收已通过）
- 按 vehicle 暂停/恢复其当前 active order（durable workflow alias；不是 idle session）
- 人工放行
- 取消订单
- 重派订单
- 标记车辆维护
- 标记异常已处理

idle vehicle pause/resume 与独立 vehicle pause session 仍为后续工作，不属于当前
公开产品接口。

不支持：

- 远程遥控驾驶
- 手柄接管
- 直接控制底盘

## 10. 资源释放规则

异常恢复中必须谨慎释放资源：

- 车辆位置不可信时，不释放其可能占用的当前 lane / zone。
- 车辆已取货但载货状态不可信时，不自动重派订单。
- RMF plan 已失效时，先撤销未执行计划，再申请新计划。
- 电梯、门等设备 mock 预约必须有超时释放机制。

## 11. 告警等级

| 等级 | 示例 | 处理 |
| --- | --- | --- |
| INFO | 车辆短暂 UNSTABLE 后恢复 | 记录 |
| WARN | 任务重试一次成功 | 记录并展示 |
| ERROR | 任务失败进入恢复 | 告警 |
| CRITICAL | 车辆位置不可信、需要人工确认 | 强告警 |

## 12. MVP 验收

- 任务失败后 5 秒内进入恢复流程。
- 未取货任务可自动换车重派。
- 车辆掉线 3 秒内进入 UNSTABLE。
- 车辆掉线 10 秒内进入 OFFLINE。
- 车辆重连后 5 秒内完成对账。
- 对账成功自动恢复。
- 对账失败进入 MANUAL_REQUIRED。
