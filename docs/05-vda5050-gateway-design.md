# VDA5050 3.0 Gateway 详细设计

## 1. 目标

VDA5050 Gateway 是系统与 AMR 之间的唯一车辆通信层。第一版只支持 VDA5050 3.0，通信方式为 MQTT + JSON。

Gateway 的职责：

- 维护 VDA5050 车辆连接状态。
- 从 PostgreSQL outbox claim Kernel 已持久化的 VDA5050 command。
- 作为唯一 MQTT wire publisher 发布已保存的准确 topic/payload，不重新生成 ID 或 payload。
- 支持分段路径释放。
- 接收车辆 state、connection、visualization、factsheet。
- 将车辆进度、错误、位置、电量、载货状态回传给 Kernel Facade。
- 承载 Kernel 已持久化的 startPause、stopPause、cancelOrder 等 instantActions；
  Gateway 不自行创建控制身份。
- 车辆掉线恢复后进行状态对账。

Gateway 不负责：

- WMS/MES 业务规则。
- 全局任务优先级。
- 车辆选择。
- 地图编辑。
- 复杂交通规划。

这些能力由 Kernel Facade、Task Orchestrator、Open-RMF 和 Map Studio 负责。

## 2. 逻辑架构

```text
Kernel Facade
   |-- aggregate transaction
PostgreSQL vda5050_outbox
   |-- claim lease + claim token
VDA5050 Outbox Worker
   |
VDA5050 Gateway
   |-- Order Builder
   |-- Segment Release Manager
   |-- Vehicle State Tracker
   |-- Connection Monitor
   |-- Recovery Reconciler
   |-- MQTT Topic Router
   |
MQTT Broker
   |
AMR / 仿真 AMR
```

## 3. MQTT Topic 规划

MQTT Broker 使用第三方组件，不自研。PoC 可使用 Mosquitto，生产向测试和正式部署优先 EMQX。

C++ Gateway 的发布能力分层：

- file publisher：无外部依赖，仅用于 memory/dry-run fixture 和测试。
- mqtt-cli publisher：通过 `mosquitto_pub` 做 EMQX/Mosquitto 冒烟测试。
- MqttSession：长期 MQTT 会话抽象，负责 connect / publish / subscribe。
- InMemoryMqttSession：无 broker 的确定性测试和 demo。
- Vda5050MqttGateway：基于 MqttSession 发布 order / instantActions，订阅 state / connection / visualization / factsheet。
- PahoMqttSession：生产向 MQTT adapter，安装 Paho MQTT C++ 时可连接 EMQX/Mosquitto；未安装时保持可编译 unavailable stub。
- production MqttSession：默认优先 Paho MQTT C++，也允许替换为项目批准的等价 SDK。
- Vda5050OutboxRepository：持久化 command、去重、同车排序、claim lease/token、重试和终态。
- Vda5050OutboxWorker：从 PostgreSQL claim command，通过 MQTT transport 发布，收到 broker acknowledgement 后保存 `PUBLISHED`。
- VDA5050 state parser：当前 C++ PoC 已解析 manufacturer、serialNumber、orderId、orderUpdateId、lastNodeId、lastNodeSequenceId 和 errors，用于驱动 Kernel 订单完成/失败判断。

生产所有权分为两层：Kernel 是 command intent、VDA5050 payload 和 `orderId/orderUpdateId` 的事实源；Gateway/outbox worker 是唯一 MQTT publisher。EasyFullControl adapter 只提交 RMF navigation intent 并消费 canonical state，不再构造或发布车辆 order。`make rmf-real-smoke` 已把该所有权边界与 PostgreSQL、outbox worker、EMQX 和 ROS mock vehicle 串联验证。

Topic 结构建议：

```text
vda5050/v3/{manufacturer}/{serialNumber}/order
vda5050/v3/{manufacturer}/{serialNumber}/instantActions
vda5050/v3/{manufacturer}/{serialNumber}/state
vda5050/v3/{manufacturer}/{serialNumber}/connection
vda5050/v3/{manufacturer}/{serialNumber}/visualization
vda5050/v3/{manufacturer}/{serialNumber}/factsheet
```

系统应允许按项目配置 topic 前缀，避免不同场地或测试环境冲突。

## 4. 车辆注册与识别

车辆唯一识别使用：

```text
manufacturer + serialNumber
```

系统内部使用 `vehicleId`。Fleet Gateway 维护映射关系：

```text
vehicleId <-> manufacturer + serialNumber <-> rmfRobotName
```

注册信息包括：

- vehicleId
- fleetId
- manufacturer
- serialNumber
- vehicleType
- mapVersionId
- mqttTopicPrefix
- rmfFleetName
- rmfRobotName
- capabilities

## 5. 路径下发模型

### 5.1 Kernel 映射输入模型

Kernel 使用 RouteSegment 生成稳定 VDA5050 command；以下模型仍是共享 builder 和 fixture 的输入，但 production worker 不接收它重新构造 order：

```json
{
  "segmentId": "seg_001",
  "orderId": "to_001",
  "vehicleId": "amr_001",
  "vdaOrderId": "vda_to_001",
  "orderUpdateId": 1,
  "mapVersion": "0.1.0",
  "mapManifestSha256": "<64-lowercase-hex>",
  "mapActivationGeneration": 1,
  "nodes": [
    {
      "nodeId": "N-001",
      "sequenceId": 0,
      "x": 1.0,
      "y": 2.0,
      "theta": 0.0,
      "mapId": "SITE_DEMO/0.1.0/F1",
      "released": true,
      "actions": []
    }
  ],
  "edges": [
    {
      "edgeId": "E-001",
      "sequenceId": 1,
      "startNodeId": "N-001",
      "endNodeId": "N-002",
      "released": true,
      "maxSpeed": 1.0
    }
  ]
}
```

### 5.2 VDA5050 order 生成与所有权

共享 C++ builder 生成：

- header
- orderId
- orderUpdateId
- nodes
- edges
- actions

其中 `orderUpdateId` 必须按 VDA5050 `orderId` 单调递增，而不是按当前车辆各自计数；同一业务 order 经 v1 -> v2 -> v1 重派时仍要产生严格更大的 update。正式 Kernel command path 在聚合事务中保存生成结果和 outbox identity；worker 只发布持久化 payload，不得在重启或重试时重新生成 `headerId`、`orderId`、`orderUpdateId`、nodes、edges 或 actions。Gateway 仍需按车辆维护已发布 update 的状态，用于顺序控制和对账。

真实 RMF 渐进式路径采用 `RmfNavigationIntent`：

- `intentId` 是本次 callback 的稳定重放身份。
- `navigationSequence` 必须从 1 开始连续递增。
- `fragmentRoute` 只描述本次导航片段，是该次 VDA5050 MQTT payload 的来源。
- `aggregateRoute` 是截至当前 sequence 的完整路线，必须是前一快照严格追加本次 fragment 后的结果，并覆盖数据库 RouteNode/RouteEdge snapshot。
- `routeComplete` 只有在 aggregate route 末点等于订单 dropoff 时为 true，并持久化为 `route_segments.rmf_route_complete`。

Kernel 在订单/车辆锁内分配下一 `orderUpdateId`，将 aggregate route、fragment payload、outbox row 和 `RMF_NAVIGATION_INTENT` receipt 原子提交。完全相同的 intent 重放复用原 update/message；同一 `intentId` 改 payload、跳号或改变历史 aggregate prefix 返回 `409`。

V0.48 中订单创建时钉住 Site active map version/generation。adapter 从同一个严格
bundle 查表生成 VDA node/edge、Location 和 `mapId`，不再用 RMF 名称拼接 `N-` 或
`E-`；route 同时携带 site/version/source/manifest/generation。Kernel、repository
和 builder 对这些 identity fail closed，VDA5050 `nodePosition.mapId` 直接使用 route
node 的 `{site}/{version}/{floor}`，不再写死 `default`。切图操作见
`docs/22-runtime-map-activation.md`。

路线 occurrence identity 是 `(nodeId, sequenceId)` / `(edgeId, sequenceId)`，而不是
单独 nodeId/edgeId。回环、折返和重复经过同一拓扑点/边均合法；builder、append
校验、state 进度和完成判定都必须保留 sequenceId，不能把重复 ID 合并或命中第一项。

### 5.3 分段路径释放

分段路径释放规则：

- 第一段路径应包含当前位置到下一个安全等待点或目标动作点。
- 后续路径只在 RMF 确认交通计划可执行后释放。
- 已释放且车辆正在执行的节点/边不能随意撤销。
- 未释放部分可根据 RMF 重规划进行替换。
- Gateway 需要支持 order update，而不是每次生成全新 order。

释放窗口建议配置：

| 参数 | MVP 默认值 | 说明 |
| --- | ---: | --- |
| minReleasedNodes | 2 | 至少释放节点数 |
| maxReleasedNodes | 6 | 最多释放节点数 |
| releaseLookaheadMeters | 10 | 预释放距离 |
| releaseLookaheadSeconds | 15 | 预释放时间 |

## 6. 动作映射

系统动作到 VDA5050 actions 的映射：

| 系统动作 | VDA5050 actionType | 执行位置 |
| --- | --- | --- |
| PICK | pick | node |
| DROP | drop | node |
| SCAN | scan | node |
| WEIGH | weigh | node |
| WAIT | wait | node |
| CALL_LIFT | call_lift | node |
| OPEN_DOOR | open_door | node |
| DOCK | dock | node |
| CHARGE | charge | node |
| PAUSE | instantAction: startPause | vehicle |
| RESUME | instantAction: stopPause | vehicle |
| CANCEL | instantAction: cancelOrder | vehicle |

`startPause`、`stopPause` 和 `cancelOrder` 是 VDA5050 3.0 predefined mandatory
actionType，不能由请求或车厂配置重命名。PICK/DROP 等非标准业务动作可按已验证的
车厂 capability 映射。

## 7. 状态上报处理

Gateway 订阅车辆 state 后，需要解析：

- orderId
- orderUpdateId
- lastNodeId + lastNodeSequenceId（精确 node occurrence）
- nodeStates
- edgeStates
- actionStates
- instantActionStates
- agvPosition
- velocity
- batteryState
- safetyState
- errors
- operatingMode

当前 C++ PoC 的 `parse_vda5050_state_json` 已覆盖最小闭环字段：

- manufacturer
- serialNumber
- orderId
- orderUpdateId
- lastNodeId + lastNodeSequenceId（精确 node occurrence）
- errors 是否非空
- instantActionStates 中逐 object 关联的 actionId、可选 actionType、actionStatus
- top-level `paused` optional boolean；缺字段必须与 false 区分

这些字段构成订单完成、失败、车辆身份映射、durable cancel 以及 V0.59
pause/resume ACK 的最小边界；agvPosition、batteryState、普通 actionStates、
nodeStates、edgeStates 后续按恢复和 UI 需要逐步扩展。

进度和失败更新都受 current-dispatch fencing 保护。Kernel 只接受与当前分配车辆 manufacturer/serial、当前 VDA5050 `orderId`、精确当前 `orderUpdateId` 一致，且 `(lastNodeId, lastNodeSequenceId)` 精确命中当前 aggregate route occurrence 的 state。旧 update、未来 update、旧车、未知节点 pair、同 nodeId 错 sequence 或其他订单的 state 可正常接收但不得改变订单、车辆或 route 状态。当前 fragment 最终节点 occurrence 只在 `rmfRouteComplete=true` 时完成 TransportOrder；否则订单保持 `ASSIGNED` 并等待下一 RMF navigation intent。

订单处于 `CANCEL_REQUESTED` 时，普通 node progress/final state 不得覆盖控制状态。
Cancel ACK 不依赖后来可能变化的 current dispatch update，而是匹配持久化
`ControlCommand` 捕获的 assigned vehicle、最新 `PUBLISHED` ORDER identity/update
snapshot、当前 aggregate route context 和精确 `actionId`。VDA5050 state 中
`actionType` 可省略；若提供则必须为 `cancelOrder`。重复、冲突、缺少必需字段或
未知状态的 action object 不产生领域变更。

订单为 `PAUSE_REQUESTED/RESUME_REQUESTED` 时，START_PAUSE/STOP_PAUSE 还要精确
匹配 command 捕获的 vehicle/order/update/route occurrence。START 的 FINISHED 必须
同时报告 `paused=true`，STOP 的 FINISHED 必须同时报告 `paused=false`；缺失或矛盾
linked state 不能结算。WAITING/INITIALIZING/RUNNING/PAUSED/RETRIABLE 只保持
vehicle ACK pending。详细契约见 `docs/23-durable-pause-resume-control.md`。

并转换为内部事件：

- VehicleStateChanged
- NodeReached
- EdgeCompleted
- ActionCompleted
- ActionFailed
- BatteryLow
- VehicleErrorReported
- OrderProgressChanged

## 8. 掉线检测

掉线判断来源：

- connection topic
- state 超时
- MQTT session disconnect

默认策略：

```text
state 超过 3 秒未更新 -> UNSTABLE
state 超过 10 秒未更新 -> OFFLINE
connection 上报离线 -> OFFLINE
```

阈值应按项目可配置。

## 9. 重连对账

车辆从 OFFLINE 恢复 ONLINE 后，Gateway 进入对账流程：

```text
OFFLINE -> RECONNECTING -> RECONCILING -> ONLINE / MANUAL_REQUIRED
```

对账字段：

- orderId 是否一致
- orderUpdateId 是否落后或超前
- `(lastNodeId, lastNodeSequenceId)` 是否精确存在于已下发路径中
- 当前 agvPosition 是否接近可信路径
- 当前载货状态是否符合订单阶段
- actionStates 是否存在失败动作
- errors 是否清空

对账结果：

- 可自动恢复：继续释放后续路径。
- 需要重发 order update：Gateway 重新下发未完成片段。
- 需要重派：通知 Kernel Facade 执行任务失败重派。
- 需要人工：进入 MANUAL_REQUIRED。

## 10. instantActions

当前产品化范围包含 durable `cancelOrder`，以及由 order route 或 V0.59 active-order
vehicle alias 创建的 `ControlCommand(START_PAUSE/STOP_PAUSE)`、transactional outbox、
multiple cycle、snapshot restore 和车辆 linked-state ACK。两种入口产生相同的
VDA5050 wire 与 order-owned command；`requestScope=ORDER|VEHICLE` 只区分请求来源。
V0.58 order route 的真实 PostgreSQL/EMQX 与完整 RMF smoke 已通过。idle vehicle
pause 和独立 vehicle pause session 不在本轮范围。
stateRequest、factsheetRequest 等协议动作仍按具体车厂能力后续接入。

Durable cancel 的 VDA5050 v3 wire payload 使用 `actions` 数组，而不是旧版/误写的
`instantActions` 字段；`cancelOrder` 的 `blockingType` 固定为 `NONE`，并携带
`actionParameters=[{"key":"orderId","value":"<latest-published-order-id>"}]`。
`headerId` 在车辆行锁内按每辆车的 `instantActions` topic 从持久化
`ControlCommand` 最大值递增；exact replay 和 Kernel 重启始终复用同一 header、
action、message 和 payload identity。

START_PAUSE/STOP_PAUSE 同样使用 `actions`、`blockingType=NONE` 和 per-vehicle
durable header，但 actionType 固定为 `startPause/stopPause`，且不携带 cancel 专用的
orderId parameter。每个 pause/resume cycle 有新的 command sequence/action/message；
required Idempotency-Key 的 exact replay 只复用该轮身份。

cancel 在未决 pause/resume 后创建更大的 order-scoped command sequence。旧 command
可逻辑 `SUPERSEDED`；只有从未尝试、无错误证据的旧 INSTANT_ACTION delivery 可在
同一事务安全 `SUPERSEDED`。已尝试、`IN_FLIGHT/PUBLISHED` 或保留错误证据的 delivery
仍保留原 phase，同车 FIFO 禁止后入队的 cancelOrder 越过该 action。业务 generation
和 transport delivery 必须分别观测。

VDA5050 state 可以保留历史 `instantActionStates`。Gateway 只有在 actionId 精确
命中该订单的持久化 cancel command，且可选 actionType 合法时才进入控制 ACK
路径；其他历史 FINISHED state 不得吞掉新订单的普通进度/重连 state。当前尚未把
`clearInstantActions` 做成 durable command，因此长期运行的车端历史数组存在增长
上限和消息体膨胀风险，生产接入前需定义清理策略与容量告警。

是否支持 startCharging、stopCharging、clearError、initPosition 等动作，应根据车厂 VDA5050 3.0 实现能力决定。

## 11. 幂等与可靠性

PostgreSQL transactional outbox 持久化：

- durable message ID 和稳定 deduplication key
- order、vehicle、RouteSegment、VDA5050 order/update identity
- 准确 topic、payload、QoS 和 retain
- PENDING / IN_FLIGHT / PUBLISHED / FAILED / SUPERSEDED
- attempt、下一次可用时间、lease、worker/claim token 和最近错误
- ORDER 或 INSTANT_ACTION message type，以及 instantAction 对应的 control command identity

车辆和 Gateway 仍需持久化当前 order/update、已发布路径片段、最近
state/connection 和未完成 instantActions；历史状态清理由上述后续
`clearInstantActions` 策略负责。

重复收到同一命令时：

- 如果 idempotencyKey 一致，返回同一结果。
- 如果 delivery identity 一致且 payload 完全相同，返回同一 `messageId`，不重复生成新的 updateId。
- 如果相同 identity 对应不同 payload，拒绝冲突而不是覆盖已持久化 command。
- 如果车辆已完成该片段，返回 completed。

worker 使用 `FOR UPDATE SKIP LOCKED`、lease 和 claim token fencing。claim 时 attempt 加一；publish 失败按指数退避重试，达到上限进入 `FAILED`，人工 requeue 后重新从 `PENDING` 开始且保留 `last_error`。同一车辆的后一条消息不能越过任何更早且尚非 `PUBLISHED/SUPERSEDED` 的消息。曾尝试的 ORDER 必须 requeue/对账，不能由重派 supersede；INSTANT_ACTION 若已收到匹配车辆终态 ACK，可 settle 为 `SUPERSEDED` 并解除队列。不同车辆可以并行，`PUBLISHED` 和 `SUPERSEDED` 都不会再次被 claim。

重派事务必须先处理同订单的旧车 command：仅将从未尝试、
`attempt_count=0` 且无 `last_error` 的 `PENDING/FAILED` ORDER 置为
`SUPERSEDED`，再以同一 `vdaOrderId` 的下一个严格递增 `orderUpdateId` 入队新车
command。`IN_FLIGHT` 或任何曾尝试/保留错误证据的 `PENDING/FAILED` ORDER 都按
交付不确定拒绝重派；已分配且有 persisted dispatch、但缺少对应 ORDER outbox
history 时也拒绝。人工 requeue 会保留错误证据，不能把该行重新解释为从未
投递。已经 `PUBLISHED` 的旧命令无法撤回；停止车辆必须进入 durable cancel：
保存稳定 ControlCommand、入队 `cancelOrder`，并等待匹配的
`instantActionStates` 终态。

可靠性语义是 at-least-once：

- Kernel 成功提交只代表业务聚合与 outbox command 同时持久化。
- Paho QoS 1 token 完成代表 broker acknowledgement，随后 worker 保存 `PUBLISHED`。
- broker acknowledgement 后、数据库标记前的 worker 故障可能触发重复 MQTT delivery。
- `PUBLISHED` 不表示 AMR 已收到或执行；只有相关 VDA5050 state 能证明车辆进度。

详细运行、migration 和配置见 `docs/19-vda5050-transactional-outbox.md`。

## 12. MVP 验收

- 支持至少 20 台仿真车连接。
- 支持 VDA5050 3.0 order 下发。
- 支持分段路径释放。
- durable `cancelOrder` 与 pause/resume 已支持；V0.59 增加 active-order vehicle alias，
  仍复用 durable 下发、PUBACK/车辆 ACK 分离、多 cycle 和 snapshot restore。
- 支持 state 解析和进度上报。
- 支持车辆掉线检测。
- 支持车辆重连对账。
- 支持任务失败上报给 Kernel Facade。
- 业务聚合和 VDA5050 order command 在同一 PostgreSQL 事务中提交。
- broker 暂时不可用时消息可重试，达到上限进入可观测的 `FAILED`。
- worker 重启和 lease reclaim 不会生成新 orderUpdateId；重复 delivery 可由车辆幂等处理。
- 重派时只有 outbox history 完整且从未尝试、无错误证据的旧车 ORDER 被原子 `SUPERSEDED`；`IN_FLIGHT`、曾尝试/保留错误证据，或已分配 dispatch 缺少 ORDER history 都会阻止重派，同一 order 的 updateId 跨车辆单调递增。
- 已 `PUBLISHED` 的旧车命令不因重派自动取消；需要停止时必须显式调用 durable cancel 并等待车辆状态对账。
- 只有 Gateway/outbox worker 可以向生产 MQTT order topic 发布；真实 RMF adapter 已通过 navigation intent + transactional outbox 联合 smoke 满足该项。

当前 durable `cancelOrder`、compiler 0.2 与维护窗口 Runtime Map Activation V1 已
完成；RMF 路线通过严格 mapping 产生动态 node/edge/mapId，并由订单/route generation
fencing。V0.59 order route 与 active-order vehicle alias 已通过真实 PostgreSQL/EMQX
和完整 RMF 验收。仍未完成的是 idle
vehicle session、actor-aware receipt、控制超时/人工处置、精确 worker
故障注入与完整监控告警、生产 TLS/RBAC/部署安全、多实例在线地图 ACK 热切换和
多车交通冲突。
