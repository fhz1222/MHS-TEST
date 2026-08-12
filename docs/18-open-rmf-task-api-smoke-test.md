# Open-RMF Task API 与路线 Smoke Test

## 目标

`make rmf-real-smoke` 验证一条真实的单车生产向技术链路：PostgreSQL 中的 TransportOrder 经独立 Kernel HTTP 服务进入官方 Open-RMF dispatcher，由 traffic schedule、`EasyFullControl` fleet adapter 和 RMF `TaskPlanner` 完成竞标与车辆分配；每个 navigation callback 再通过 Kernel transactional outbox、持续运行的 worker、EMQX、ROS MQTT bridge 和 mock vehicle 执行。

V0.58 已把同一链路扩展到 order route durable pause/resume。完整
`make rmf-real-smoke` 已通过，并在成功摘要中报告
`durableRmfPauseResumeVerified=true`。冻结契约与验收结果见
[`23-durable-pause-resume-control.md`](23-durable-pause-resume-control.md)。
V0.59 active-order vehicle alias 已复用这条链路：只有 HTTP 请求入口和
`requestScope=VEHICLE` 不同，wire action、hold/resume、same-task completion 与车辆
ACK fencing 都不能分叉成第二套实现。

这项测试不使用 `InMemoryRmfTaskClient`、mock bidder、adapter 直发 VDA5050 order 或 file fixture 驱动车辆。它验证的是唯一发布所有权和真实进程边界：

- EasyFullControl adapter 只向 Kernel 提交 navigation intent，不创建 ROS order publisher。
- Kernel 是 fragment payload、VDA5050 order identity 和 `orderUpdateId` 的唯一事实源。
- outbox worker 是唯一 MQTT order publisher。
- ROS MQTT bridge 是 MQTT order 到 canonical ROS order 的唯一发布者。
- vehicle state 必须完成 `raw ROS -> MQTT -> canonical ROS -> adapter -> Kernel ACK` 往返，之后 adapter 才更新 RMF 并调用 `finished()`。

## 运行

先构建包含 ROS 2 Jazzy、Open-RMF task/fleet/traffic runtime 和项目依赖的仿真镜像：

```bash
make sim-image-build
```

执行 smoke：

```bash
make rmf-real-smoke
```

脚本创建隔离的临时 smoke 数据库，加载 schema/seed，并依次重复应用
`001-vda5050-transactional-outbox.sql`、`002-durable-control-commands.sql`、
`003-map-compiler.sql`、`004-map-runtime-activation.sql` 以及
`009-durable-pause-resume.sql`，验证相关 migration 可重入。
Kernel 以
`AMR_STORAGE_BACKEND=postgres`、`VDA5050_PUBLISH_MODE=postgres-outbox`
运行；测试结束会清理临时数据库和本轮进程。

## 验证链路

```text
Host API creates TransportOrder in isolated PostgreSQL
  -> restart standalone amr_kernel_service and recover ACCEPTED order
  -> RMF task client POST /internal/v1/rmf/transport-orders/{id}/dispatch
  -> Kernel returns requestId + dispatch_task_request / compose JSON
  -> rmf_task_msgs/ApiRequest -> official rmf_task_dispatcher
  -> queued -> bid notice -> EasyFullControl TaskPlanner bid
  -> award to sim_fleet/sim_amr_001
  -> adapter startup-loads strict manifest path + expected raw SHA + generation
  -> validate exact RMF graph / VDA mapping topology
  -> EasyFullControl navigation callback
  -> adapter POST /navigation-intents
       intentId
       navigationSequence = 1..N
       routeComplete
       fragmentRoute
       aggregateRoute
       site/version/source/manifest/generation + per-node mapId
  -> Kernel locks current order/vehicle
  -> allocate next VDA5050 orderUpdateId
  -> persist aggregate route + rmf_route_complete
  -> persist RMF_NAVIGATION_INTENT durable receipt
  -> enqueue only the fragment VDA5050 payload
  -> COMMIT
  -> continuous outbox worker -> EMQX MQTT order
  -> ROS bridge -> canonical ROS order -> mock vehicle
  -> mock vehicle ROS state_raw -> bridge -> EMQX state
  -> bridge -> canonical ROS state -> adapter
  -> adapter POST /internal/v1/vda5050/state
  -> Kernel current-dispatch fencing accepts state
  -> adapter updates EasyFullControl activity / finished()
  -> next intent, or final DROP -> Kernel and RMF COMPLETED
  -> restart Kernel and GET order + GET dispatch

second RMF task starts moving
  -> first ORDER reaches PUBLISHED
  -> stop worker, POST /cancel -> CANCEL_REQUESTED + durable cancelOrder
  -> assignment remains held
  -> restart Kernel -> exact cancel replay keeps action/message/payload identity
  -> restart worker -> EMQX v3 actions[NONE, orderId] -> ROS bridge -> mock vehicle stop
  -> instantActionStates FINISHED (actionType may be omitted) -> canonical state -> Kernel
  -> RMF cancel_task_request acknowledged + Kernel CANCELED + vehicle released
```

`fragmentRoute` 和 `aggregateRoute` 的职责严格分离。数据库 RouteSegment/RouteNode/RouteEdge 保存截至当前 callback 的 aggregate snapshot；outbox 和 MQTT 中只发送本次 fragment。所有 update 对同一业务 VDA5050 order 连续为 `1..N`，测试不写死 N。adapter 直接使用 bundle 中的 RMF/VDA/Location/mapId mapping，不再从 waypoint 名称构造 `N-`/`E-` identity。

相邻 navigation callback 会共享一个 waypoint。RMF planner 可能因该点在前一
fragment 是 destination、在后一 fragment 是 start 而给出不同 yaw。adapter 先要求
共享点的 `waypointName/vdaNodeId/locationCode/floorCode/mapId` 身份一致，再把后一
fragment 的首 waypoint 整体替换为已提交 aggregate 末 waypoint，使 `x/y/yaw` 等
全部字段沿用 durable boundary。Kernel 不放松校验：历史 aggregate 必须是新
aggregate 的逐字段 prefix，新 fragment 必须是从共享点开始的逐字段 suffix；route
runtime identity、waypoint 的上述身份/pose 以及 lane 的
name/edge/start/end/maxSpeed 都参与精确比较。

## 核心断言

脚本检查以下不变量：

- traffic schedule、dispatcher、EasyFullControl adapter、Kernel、outbox worker、EMQX、ROS bridge 和 mock vehicle 均实际启动并就绪。
- `amr_rmf_adapter` 与 `amr_mock_vehicle` 在 ROS 2 workspace 中构建成功。
- RMF 任务由官方 TaskPlanner 从 `queued` 推进到 `dispatched`，分配给 `sim_fleet/sim_amr_001`。
- route 来源为 `rmf_fleet_adapter/EasyFullControl`，并经过 `PARK-01`、`PICK-01`、`LIFT-F1`、`LIFT-F2`、`DROP-01`。
- adapter 从 strict manifest bundle 取得 RMF graph，启动时逐点、逐有向边验证 graph
  与 mapping；route 携带完整 runtime identity 和每个 floor 的 mapId，Kernel 拒绝与
  订单 map version/generation 不一致的 intent。
- bridge 防环使用 ROS 实际 resolved topic：smoke 将两个不同的原始 state topic 参数 remap 到同一 topic，bridge 必须在连接车辆链路前 fail fast。
- bridge 已连接后真实停止 EMQX，在 broker 离线期发送 raw-state probe，然后重启 EMQX；bridge 必须用原 subscription 配置重连，并发送离线期覆盖保留的 latest raw state。
- adapter 的 ROS VDA5050 order publisher 数量为 0；bridge 提供唯一 canonical ROS order publisher。
- bridge 也是 canonical ROS `instantActions` 的唯一 publisher，mock vehicle 是其唯一订阅者；RMF/ROS 侧不绕过 Kernel/outbox 生成车辆取消命令。
- 每个 navigation intent 有稳定 `intentId` 和连续 `navigationSequence=1..N`；Kernel 而非 adapter 分配相同序列的 VDA5050 update。
- PostgreSQL 对该业务单存在 N 条 outbox command，update ID 连续、最终均为 `PUBLISHED`；每条持久化 payload 与 EMQX 实际捕获的 payload 一致。
- `RMF_NAVIGATION_INTENT` receipt、aggregate route 和 `rmf_route_complete` 与各 update 对应；exact replay 复用原 update/message identity，同一 intent 改 payload、跳号或破坏 aggregate prefix 返回 `409`。
- file outbox 目录保持为空，证明车辆执行没有回退到 file fixture。
- 非最终 intent 的 fragment 末节点 occurrence state 不会提前把订单置为 `COMPLETED`；Kernel 保持 `ASSIGNED/WAITING_RMF_NAVIGATION`，等待下一 intent。
- 最终 intent 必须 `routeComplete=true` 且 aggregate route 末点为订单 dropoff；只有 `lastNodeId=N-DROP-01` 且 `lastNodeSequenceId` 等于末节点 sequence 的精确 occurrence state 才完成订单并释放车辆。
- 真实 smoke 明确验证非最终 fragment 的完成 state 被 `routeComplete` fence 挡住，不会提前完成订单；manufacturer/serial、旧车辆、其他 order、stale/future update、未知 `(lastNodeId, lastNodeSequenceId)` 和同 nodeId 错 sequence 的完整 current-dispatch fencing 由 Kernel 代码级/HTTP 测试覆盖。
- smoke 通过 MQTT 注入未知 node occurrence state 获得 Kernel 永久 `409`；adapter 丢弃该 poison payload、不更新 RMF，随后继续处理队列中的合法 state 并完成任务。`408/425/429`、5xx 和 transport failure 仍是可重试类别。
- smoke 在最终 state 事务的晚期 `task_steps` insert 注入第一次 SQL 故障；该次 order、dispatch snapshot、vehicle 和 task-step 写入整体回滚，adapter 保留并重试同一 state payload，第二次成功提交完整终态。
- canonical state 先得到 Kernel HTTP 接受，再产生对应 RMF progress/finished 结果；task client 只轮询 Kernel dispatch snapshot，不再代替 adapter 提交 route 或 state。
- Kernel 重启后仍能读回同一 task/plan/aggregate route、outbox identity、`routeComplete` 和完成状态。
- 最终标准 submission receipt 仍可用于兼容回读：完全相同的 submission 精确重放，changed plan 返回 `409`；navigation intent 自身的 replay/conflict 以 `RMF_NAVIGATION_INTENT` receipt 为准。
- 真实 running task 创建 durable `startPause` 后，exact replay 复用 command/action/
  message identity；车辆 `FINISHED + paused=true` 后进入 `PAUSED`。连续十个
  `pauseHoldSamples` 保持同一 task/plan 和 execution occurrence，没有误完成或取消。
- durable `stopPause` 复用 START_PAUSE 保存的 order/current-step/vehicle snapshot，
  以 `FINISHED + paused=false` 恢复；任务沿用原 task/plan 最终到达 `N-DROP-01`，
  `pauseRmfCancelPublishCount=0`。
- 第二个真实任务在首条 ORDER 已经 `PUBLISHED` 且车辆仍占用订单时发起取消；订单先保持 `CANCEL_REQUESTED` 和 assignment，Kernel 重启后重放仍复用同一 action/control/outbox identity 和 payload。
- 第二个任务从上一单的 `DROP-01` 反向驶向 `PICK-01`；数据库 demo seed 与 RMF graph 同时包含反向 lane，验证连续任务不会因地图方向数据不一致而在 route 持久化阶段失败。
- 重启 worker 后，数据库 `INSTANT_ACTION` payload 与 EMQX 捕获 payload 完全一致，并校验 VDA5050 v3 `actions`、`blockingType=NONE` 和目标 `orderId` parameter；mock vehicle 回传同 actionId 的 `FINISHED`（actionType 可省略），Kernel 才进入 `CANCELED`、跳过未完成 step 并解除订单占用。
- RMF `cancel_task_request` 使用稳定 request id，TaskManager 返回成功并触发 stop；Jazzy dispatcher 的历史 dispatch 状态仍是 `dispatched`，因此联合终态以 `rmfCancelAcknowledged=true`、`kernelCanceled=true`、`kernelStatus=CANCELED` 和 `executionComplete=false` 判定，而不是误要求 `canceled_in_flight`。
- smoke 等第二个任务实际推进到非零 sequence 后才取消，并把 cancel ACK 的精确 `(lastNodeId, lastNodeSequenceId)` 及 retained floor 投影回 RMF waypoint；修复 floor-to-RMF projection 后，第三个任务从该 waypoint 而不是被取消路线的起点/终点规划，并最终 `COMPLETED`。历史 cancel ACK 仍保留在 mock state 中也不能吞掉该任务的正常进度。

成功摘要保留 order/task/fleet/robot/route/Kernel 状态等既有字段，并通过 `publishMode=postgres-outbox`、`mqttBridgeSolePublisher=true`、`adapterOrderPublisher=false`、`canonicalStateOnly=true`、`mqttBrokerRestartVerified=true`、`permanentStateRejectionRecovered=true`、`stateTransactionRollbackVerified=true`、`outboxUpdateIds/outboxMessageIds/outboxStatuses`、`navigationSequences`、`fileOutboxEmpty=true`、`firstSegmentCompletionFenced=true`、`activeOrderVehicleScopedPauseResumeVerified=true`、`durableRmfPauseResumeVerified=true`、`pauseHoldSamples=10`、`pauseRmfCancelPublishCount=0`、`durableRmfCancelVerified=true`、`cancelKernelRestartReplayVerified=true`、`historicalCancelAckNextTaskVerified=true` 和 `rmfCancelAcknowledged=true` 报告关键不变量。`lastOrderUpdateId`、event count 和 message count 由本次 RMF callback 数量决定，不是固定常量。

## 幂等、冲突和 state fencing

首次合法 navigation intent 返回 `202`。完全相同的 durable intent 重放返回 `200` 和 `idempotentReplay=true`，不会分配新 update 或插入第二条 outbox row。同一 `intentId` 修改任何字段、提交非下一个 sequence、改变既有 aggregate route 的任一 waypoint/lane prefix 字段、让 fragment 不再精确对应 aggregate suffix，或让 `routeComplete` 与 dropoff 不一致，均返回 `409`。

车辆 state 不是仅凭 `lastNodeId` 就能推进订单。Kernel 以当前 persisted dispatch 为
fence，同时校验 manufacturer/serial 映射、assigned vehicle、VDA5050 order ID、
精确当前 update ID，以及 aggregate route 中的
`(lastNodeId, lastNodeSequenceId)` occurrence。失败 state 也必须通过同一身份 fence，
防止旧 fragment、旧车辆或同 nodeId 的另一 occurrence 把当前订单错误地置为
恢复/失败状态。路线允许回环/折返和重复 nodeId/edgeId；node/edge occurrence 均由
各自 sequenceId 区分，不能要求拓扑 ID 在整个 order 内唯一。

## 实现边界与未完成项

fleet adapter 使用官方 `EasyFullControl` 和任务规划器参与竞标。导航回调通过同一 navigation graph 的 `rmf_traffic::agv::Planner` 生成空间 fragment，对共享 boundary waypoint 做上述全字段规范化，并由 Kernel 严格校验 prefix/suffix 后追加到 aggregate route。adapter 在 intent durable commit 前缓存早到 state；可重试 HTTP/transport 失败时以同一 intent/state payload 重试，不创建新的 VDA5050 update，永久 state 4xx 则丢弃当前 payload 并让队列继续。导航本地确定性失败或 Kernel 永久拒绝不会误报 `finished()`，而是在锁外显式请求 RMF replan；2xx 回包缺少 durable delivery identity 时按提交结果不确定处理，以同一 intent 重放确认。

RMF submission 路线写入的晚期 edge 约束回滚仍由独立的 `make kernel-service-postgres-smoke` 验证。本 smoke 另外覆盖运行期 VDA5050 state aggregate：在晚期 `task_steps` 写入触发 SQL 故障，确认整个 state 事务回滚并以同 payload 重试成功。这两类故障不等同于 MQTT PUBACK 歧义窗口。

V0.58 联合 smoke 已在真实活动任务上覆盖一个完整 startPause/stopPause cycle：
durable command/outbox 经 EMQX 和 ROS mock vehicle 交付，exact linked ACK 完成暂停和
恢复，十次 hold 采样不推进 task，随后同 task/plan 完成。多 cycle、FAILED、旧 ACK
和 cancel-wins 的确定性矩阵由 C++ 测试覆盖；真实 PostgreSQL/EMQX 专项还覆盖 Kernel
重启 replay、GET receipt、snapshot 恢复，以及从未尝试 pause delivery 在 local cancel
中原子 `SUPERSEDED`（`unattemptedPauseCancelVerified=true`）。

V0.59 已在同一 active task 上经 `/api/v1/vehicles/{vehicleId}/pause|resume` 完成
控制：首次 202、exact replay 200、返回原 order/command、标准 startPause/stopPause
wire 和相同 linked `paused` fencing。PostgreSQL/EMQX 专项报告
`vehicleScopedReplayAfterReassignmentVerified=true`，证明车辆换单后同 key 仍 replay
原 order，而不是向新 task 发布 action。完整真实 RMF smoke 报告
`activeOrderVehicleScopedPauseResumeVerified=true`、
`durableRmfPauseResumeVerified=true`、`pauseHoldSamples=10` 和
`pauseRmfCancelPublishCount=0`；同一 task/plan 在暂停期间保持，恢复后继续并完成。

当前 compiler bundle 的 `rmf-nav-graph.yaml` 为单车边界 smoke 把 `LIFT-F1` 和
`LIFT-F2` 投影在同一个 RMF logical level 上，用一条限速 lane 表示楼层过渡。
因此本测试不证明以下能力已经完成：

- idle vehicle pause/session、actor-aware receipt、控制命令超时、FAILED 人工处置
  API、指标告警和真实 AMR 对账仍未产品化；已验收的 active-order vehicle alias
  不扩展为独立车辆 pause session。
- durable `clearInstantActions` 未实现；车端可保留历史 `instantActionStates`，当前精确 actionId 路由可防止旧终态吞掉后续订单 state，但长期数组增长仍需要容量上限、清理策略和告警。
- adapter 在 navigation/state pending 期间自身重启后的 durable route/sequence 恢复、intent 重放和 RMF execution 重新挂接；当前 smoke 只覆盖 Kernel 与 EMQX/bridge 重启。
- adapter 消费 Kernel state response 中的 task-failure/reassign 决策并驱动对应 EasyFullControl retry/replan/cancel 生命周期；当前 error state 不会调用 `finished()`，但 RMF command 可能保持 pending，等待后续恢复链路。
- broker 已接收 publish 但 PUBACK 响应丢失、PUBACK 后 `PUBLISHED` 落库前 worker 退出等精确故障窗口，以及 backlog/retry/lease/`FAILED` 的完整监控告警。
- 生产 TLS、凭据/RBAC、网络隔离、多副本和升级回滚安全。
- 两车 traffic conflict/negotiation、真实多楼层 lift/door session，以及多实例在线
  prepare/load/ACK 地图热切换；compiler 0.2 和维护窗口 activation/rollback 由
  `make map-postgres-smoke` 单独验证。

当前 route plan 仍是空间路径，不携带 RMF itinerary 时间戳、traffic dependency 或 negotiation 结果，不能单独用于判断多车时序安全。

## 故障排查

测试日志位于容器内：

```text
/tmp/mhs-rmf-schedule.log
/tmp/mhs-rmf-dispatcher.log
/tmp/mhs-rmf-easy-adapter.log
/tmp/mhs-rmf-mock-vehicle.log
```

测试会停止本轮启动的 Kernel、worker、ROS/Open-RMF 进程和临时基础设施。为避免覆盖或终止已有 ROS/Open-RMF 会话，脚本发现 `ros2-gazebo` 启动前已在运行时会 fail fast；已有 PostgreSQL/EMQX 容器则按脚本启动前状态保留。
