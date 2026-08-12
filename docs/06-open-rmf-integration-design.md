# Open-RMF 集成边界设计

## 1. 目标

Open-RMF 在本系统中承担任务分配和交通协同能力，但不直接暴露给 WMS/MES/ERP，也不作为业务主数据系统。

系统通过 Kernel Facade 封装 RMF，使上层产品能力稳定，不被 RMF 的接口、版本、消息结构和部署形态直接影响。

## 2. 职责划分

| 能力 | 系统侧 | Open-RMF |
| --- | --- | --- |
| 搬运单接入 | 负责 | 不负责 |
| 业务任务拆解 | 负责 | 不负责 |
| 车辆业务过滤 | 负责 | 可辅助 |
| 任务分配 | 规则过滤后交给 RMF | 负责 |
| 路径交通协同 | 封装结果 | 负责 |
| 多楼层路径 | 建模和封装 | 负责规划协同 |
| 门/电梯资源 | 预留 Adapter API | 可集成 |
| VDA5050 通信 | Kernel 生成命令并事务入队，Outbox Worker/Gateway 负责 MQTT | 不负责 |
| 订单状态机 | 负责 | 不负责 |
| 异常恢复 | 负责主流程 | 提供交通/任务上下文 |
| 运维监控 | 负责 | 提供底层状态 |

## 3. 集成架构

```text
Task Orchestrator
   |
Kernel Facade
   |-- RMF Task Client
   |-- RMF Fleet Adapter Bridge
   |-- RMF Traffic Monitor
   |-- RMF Map Publisher
   |-- RMF Event Collector
   |
Open-RMF Runtime
   |-- rmf_task
   |-- rmf_traffic
   |-- rmf_fleet_adapter
   |-- rmf_building_map_tools
```

当前 C++ PoC 已落地的边界：

- `RmfTaskClient`：提交/取消 RMF 任务的稳定接口。
- `InMemoryRmfTaskClient`：无 RMF runtime 的确定性测试实现。
- `RmfTaskRequest` / `RmfTaskSubmission`：封装任务请求、分配结果、失败原因和候选车辆过滤结果。
- `RmfRoutePlan`：表达 RMF 返回的 waypoint/lane 路线。
- `convert_rmf_plan_to_route_segment`：将 RMF route plan 转换为 VDA5050 `RouteSegment`。
- `KernelEngine::dispatch_order_via_rmf`：将订单提交到 RMF 边界，接收分配车辆和路径计划，再转换为 VDA5050 order 下发。
- `KernelEngine::begin_rmf_dispatch` / `apply_rmf_navigation_intent_result`：拆分真实 RMF 的异步 task 提交与渐进 navigation callback，校验 task、order、vehicle、sequence 和 route identity 后持久化派单结果；`apply_rmf_task_submission` 保留完整 submission/拒绝兼容边界。
- `RmfNavigationIntentReceipt`：把完整 intent 与 Kernel 分配的 update 持久化为 `order_events.RMF_NAVIGATION_INTENT`，用于 Kernel 重启后的 exact replay 和冲突判定；最终兼容结果仍可写 `RMF_SUBMISSION_RESULT`。
- `TransactionRunner`：Kernel 通过后端无关的 unit-of-work 边界提交 RMF 聚合；libpq 在同一连接执行 `BEGIN/COMMIT/ROLLBACK`，覆盖订单、车辆、steps、route 和 receipt。
- `PostgresVda5050OutboxRepository`：在上述同一 PostgreSQL 事务内保存不可变的 VDA5050 order、topic、QoS 和稳定 `messageId`；相同去重键可重放，不同 payload 会冲突失败。
- `amr_vda5050_outbox_worker`：以 lease、claim token 和 `FOR UPDATE SKIP LOCKED` 领取消息，QoS 1 发布并等待 broker 确认，成功后标记 `PUBLISHED`，失败按退避重试并最终进入 `FAILED`。
- `parse_rmf_route_plan_json` / `parse_rmf_navigation_intent_json`：把 waypoint/lane route 及 `intentId/navigationSequence/routeComplete/fragmentRoute/aggregateRoute` 恢复为稳定 C++ 模型。
- `build_rmf_dispatch_api_request_json`：将 pickup/dropoff 请求映射为 Open-RMF 官方 `dispatch_task_request`，使用 `compose` task 和两个 `go_to_place` phase。
- `amr_rmf_adapter/rmf_task_api_client_node`：通过 `rmf_task_msgs/ApiRequest` / `ApiResponse` 和官方 `task_api_requests` / `task_api_responses` topic 对接 dispatcher。
- `amr_rmf_adapter/rmf_easy_full_control_adapter_node`：加载 fleet config 和 navigation graph，通过官方 `EasyFullControl` 注册 `sim_fleet/sim_amr_001`，使用 RMF `TaskPlanner` 参与竞标并执行导航回调。
- `rmf_route_plan_to_json`：将稳定的 `RmfRoutePlan` 模型序列化，供 ROS 2 adapter 和 Kernel 边界复用。
- `/mhs/rmf/route_plans`：adapter 将同一 RMF task 的 waypoint/lane 路径、来源和完成标记发布到该 topic。
- `/vda5050/v3/demo/sim_001/order`：outbox worker 发布 MQTT order 后，由 ROS MQTT bridge 唯一投影到该 canonical ROS topic；adapter 不创建 order publisher。ROS topic 使用合法的下划线设备段，payload 内仍保留 `serialNumber=sim-001`。
- `/vda5050/v3/demo/sim_001/state`：仿真车先发布 `state_raw`，经 bridge 完成 MQTT round trip 后回到该 canonical topic；adapter 先取得 Kernel state ACK，再更新 EasyFullControl activity，并仅在 destination 最终节点到达时调用 `finished()`。
- `/mhs/rmf/execution_events`：发布 task、VDA order/update、lastNodeId/lastNodeSequenceId 和 destination 完成标记，供测试与后续 Kernel 进度接入使用。
- `rmf_task_api_client_node` 的 dispatch 监听：从 `dispatch_states` 关联 task id，读取 `DISPATCHED`、fleet name 和 expected robot name。
- `SimpleHttpClient`：task client 使用 `/dispatch` 创建请求并轮询 persisted dispatch snapshot；EasyFullControl adapter 使用 `/navigation-intents` 提交每段路线，并把 canonical VDA5050 state 交给 Kernel inbound 接口。
- `make rmf-real-smoke`：启动官方 traffic schedule、dispatcher、EasyFullControl adapter、PostgreSQL Kernel、持续 outbox worker、EMQX、ROS bridge 和 mock vehicle，验证请求、竞标、award、连续 intent `1..N`、唯一 order ownership、MQTT round trip、state fencing 与 RMF/Kernel 完成闭环。

真实 Open-RMF runtime 接入继续保持在稳定 C++ 模型边界之后，避免 Kernel Facade、VDA5050 Gateway 和 Host API 直接依赖 RMF 内部消息结构。当前 adapter 通过独立 `kernel-service` HTTP transport 应用真实 navigation intent/state，PostgreSQL 保存 task/plan/aggregate route/receipt/outbox，并通过服务重启回读验证。

### 3.1 当前真实消息边界

```text
TransportOrder in PostgreSQL
  -> ROS client POST Kernel /dispatch
  -> Kernel build_rmf_dispatch_api_request_json
  -> rmf_task_msgs/ApiRequest (task_api_requests)
  -> official rmf_task_dispatcher
  -> rmf_task_msgs/ApiResponse (task_api_responses)
  -> task id + queued
  -> rmf_task_msgs/BidNotice (rmf_task/bid_notice)
  -> EasyFullControl + RMF TaskPlanner
  -> fleet/robot bid proposal
  -> rmf_task_msgs/DispatchCommand (rmf_task/dispatch_request)
  -> rmf_task_msgs/DispatchStates
  -> dispatched + fleet + expected robot
  -> EasyFullControl navigation callback
  -> adapter plans fragment and appends aggregate RmfRoutePlan
  -> POST Kernel /navigation-intents, sequence 1..N
  -> one PostgreSQL transaction for order + vehicle + steps + aggregate route
     + rmf_route_complete + RMF_NAVIGATION_INTENT receipt + fragment outbox
  -> continuous worker publishes stored fragment to EMQX
  -> ROS bridge publishes canonical order -> ROS 2 mock vehicle
  -> ROS state_raw -> EMQX -> canonical state -> adapter
  -> adapter POSTs state to Kernel before EasyFullControl activity update
  -> current-dispatch fence accepts only current vehicle/order/update/node+sequence
  -> non-final fragment waits for next intent
  -> final DROP node + routeComplete -> RMF and Kernel COMPLETED
  -> Kernel restart + exact intent replay returns 200/idempotentReplay
  -> changed intent payload/sequence/route returns 409 without mutation
  -> GET order/dispatch + PostgreSQL route verification
```

`queued` 仍只是 dispatcher 完成 schema 校验并登记任务后的同步结果。client 继续等待 `dispatch_states` 中同一 task id 进入 `DISPATCHED`，并只读轮询 Kernel persisted snapshot。fleet adapter 的报价来自 RMF `TaskPlanner`；启动时 adapter 严格加载 runtime manifest，并核对 bundle 中的 RMF graph 与 VDA/Location mapping。收到 EasyFullControl 导航目标后，adapter 使用该 graph 的 `rmf_traffic::agv::Planner` 生成 fragment、按 mapping 写入 VDA node/edge、`mapId` 与完整 map identity，再追加 aggregate route 并提交 intent。Kernel 分配递增 `orderUpdateId`，outbox worker 唯一发布 fragment；adapter 不拥有 order publisher。

启用 PostgreSQL transactional outbox 时，navigation intent 的一致性边界如下：

```text
validate intent identity / next sequence / fragment + aggregate topology
  -> BEGIN
  -> SELECT transport order FOR UPDATE
  -> re-read RMF_NAVIGATION_INTENT receipt/dispatch under the order lock
  -> SELECT assigned vehicle FOR UPDATE
  -> save order + vehicle + task steps
  -> save aggregate route segment + nodes + edges + rmf_route_complete
  -> allocate orderUpdateId and save navigation receipt
  -> enqueue immutable fragment VDA5050 message in vda5050_outbox
  -> COMMIT
  -> outbox worker claims by lease/token
  -> MQTT QoS 1 publish + broker PUBACK
  -> mark PUBLISHED, or retry/FAILED
```

同一订单的并发 intent 会先争用订单行锁，后进入者在锁内看到前一个事务提交的 receipt，再执行 exact replay、next-sequence 或冲突判定；不同订单争用同一 assigned vehicle 时由车辆行锁防止双重分配。任一 PostgreSQL 写入失败都会 `ROLLBACK`，且不泄漏 outbox 消息。完全等价的 intent 依据 receipt 和去重键返回同一 update/message，冲突 identity、sequence 或 route 返回 `409`。

route 转换按业务阶段选择 action occurrence：pickup 只挂到首个 pickup occurrence，
drop 只挂到该 pickup 之后的最终 drop occurrence；渐进 fragment 从 aggregate route 按
sequence 复制 action，因此回环路线即使重复 location/nodeId，也不会在起点提前 drop、
重复 pickup，或在同一 VDA order 中生成重复 actionId。

worker 的投递语义是 at-least-once：如果进程在 broker 已确认、数据库尚未写入 `PUBLISHED` 的窗口崩溃，lease 到期后会再次发布同一消息，因此车辆/消费者必须按 VDA5050 order identity 幂等处理。`PUBLISHED` 只说明 MQTT broker 已确认 QoS 1 publish，不表示车辆已接收、更不表示车辆已执行；执行事实仍来自后续 VDA5050 `state`。`file` publisher 只保留为确定性 fixture，不是生产可靠投递方案。

当前 route plan 是单车 PoC 的空间路径投影，不包含 RMF itinerary 时间戳、冲突依赖和 negotiation 结果，因此不能直接当作百车交通时序。ROS adapter HTTP、独立 Kernel、PostgreSQL navigation receipt、durable outbox worker、EMQX round trip、跨重启幂等、state fencing，以及 running-task durable cancel/车辆 ACK 双闭环均已接通并有联合 smoke。Compiler 0.2、目录发布和维护窗口 Runtime Map Activation V1 已完成：adapter 在启动时消费严格 mapping，订单/route 按 manifest generation fencing。Map Studio 已完成 active runtime 只读、P5A-C source-first 结构化/native SVG 编辑、P5A-D1 immutable DRAFT Save/catalog/reopen、P5A-D2 persisted exact-source compile -> `VALIDATED` 和 P5A-E strict candidate/ACTIVE impact/confirmed catalog publish。V0.59 order-route 与 active-order vehicle alias 已通过完整真实 RMF smoke：START_PAUSE/STOP_PAUSE 由 Kernel outbox 唯一下发，exact `startPause/stopPause + paused` ACK 完成状态转换，十个 pause-hold samples 未推进 execution，恢复后沿用同一 task/plan 并完成，且没有发布 RMF cancel；alias 只改变请求解析和 `requestScope`。仍待完成的是 durable publication audit/RBAC、SLAM/通用版本 diff、多实例在线地图 ACK rollout、idle vehicle pause/session、actor-aware receipt、控制命令超时和人工处置、精确故障注入/监控、生产部署安全、多车 traffic negotiation、超时/重规划和真实多楼层设备。

## 4. RMF Task 映射

系统 TransportOrder 映射为 RMF task。第一版至少支持：

- pickup + dropoff
- move to location
- charge
- wait

系统动作映射：

| 系统动作 | RMF 处理 |
| --- | --- |
| MOVE | RMF route / task |
| PICK | task phase 或车端 action |
| DROP | task phase 或车端 action |
| WAIT | wait phase |
| SCAN | 业务动作，由系统或设备 Adapter 处理 |
| WEIGH | 业务动作，由系统或设备 Adapter 处理 |
| CALL_LIFT | RMF lift integration 或预留设备 Adapter |
| OPEN_DOOR | RMF door integration 或预留设备 Adapter |

第一版可以先将扫码、称重、设备对接作为系统侧动作，不要求 RMF 理解业务语义。

## 5. Fleet Adapter 设计

由于车辆通信使用 VDA5050 3.0，建议自研 RMF Fleet Adapter Bridge：

```text
RMF Fleet Adapter
   |
Fleet Adapter Bridge
   |
VDA5050 Gateway
   |
AMR
```

Fleet Adapter Bridge 职责：

- 向 RMF 注册车队和车辆。
- 上报车辆位置、电量、状态。
- 接收 RMF 分配任务和路径计划。
- 将路径计划交给 VDA5050 Gateway。
- 接收 Gateway 的节点进度并回写 RMF。

## 6. 车辆状态同步

状态同步链路：

```text
AMR -> VDA5050 state -> Gateway -> Fleet Adapter Bridge -> RMF
                                         |
                                         -> Kernel Facade -> Operations Desk
```

需要保证 RMF 和业务系统看到的车辆状态一致。若不一致，以 Gateway 最近可信 VDA5050 state 为车辆事实来源，以 Kernel Facade 做状态仲裁。

## 7. 地图发布链路

```text
Unified Map Model (严格 JSON；Map Studio 已完成只读 runtime、P5A-C 编辑、D1 持久化和 D2 compile)
   |
Map Compiler
   |-- RMF map artifact
   |-- VDA5050 node/edge artifact
   |-- UI map artifact
   |-- Gazebo artifact
   |
VALIDATED -> PUBLISHED catalog
   |
maintenance ACTIVATE / ROLLBACK -> active + previous + generation
   |
drained adapter restart / controlled rolling load
```

RMF 使用 bundle 内的 traffic graph，adapter/Gateway 使用同一 bundle 的
node/edge/Location/mapId 映射，确保 RMF 路径和 VDA5050 order 可互相追踪。
`PUBLISHED` 与 runtime `ACTIVE` 是独立状态；V1 切换必须在维护窗口清空阻塞项后
把 `runtime_map_manifest`、数据库 active `manifestSha256` 和 generation 一起下发并
重启加载；adapter 会重算 manifest 原始 SHA，不提供无停机多实例 ACK 热切换。详见
`docs/22-runtime-map-activation.md`。

## 8. 任务生命周期同步

```text
TransportOrder CREATED
   -> Kernel Facade ACCEPTED
   -> RMF Task Submitted
   -> RMF Task Awarded
   -> Vehicle Assigned
   -> Gateway Route Segment Released
   -> Vehicle Progress Updated
   -> RMF Task Phase Updated
   -> TransportOrder COMPLETED / FAILED
```

关键同步点：

- RMF taskId 与 TransportOrder.id 映射。
- RMF assigned robot 与 Vehicle.id 映射。
- RMF route plan 与 RouteSegment 映射。
- RMF task phase 与 TaskStep 映射。

## 9. 交通状态监控

Kernel Facade 应从 RMF 收集：

- 当前 active itineraries
- 路径冲突
- negotiation 状态
- 车辆计划轨迹
- 交通延误
- 被阻塞的车辆
- 共享资源使用情况

Operations Desk 应展示：

- 每台车计划路径
- 当前释放路径
- 交通占用
- 等待原因
- 冲突区域
- 预计到达时间

## 10. RMF 失败处理

需要处理：

- RMF task submit 失败
- RMF 无车辆竞标
- RMF 分配超时
- RMF route plan 失败
- RMF negotiation 长时间不收敛
- Fleet Adapter 与 RMF 断连

处理策略：

- 重试提交。
- 降低任务约束后重试。
- 标记订单 DISPATCHING 超时。
- 转为 MANUAL_REQUIRED。
- 触发系统告警。

## 11. 高密度增强边界

第一版使用 RMF 默认交通协同。未来高密度增强不建议直接修改 RMF 核心，而是在系统侧增加：

- Zone Controller
- Congestion Manager
- Intersection Reservation
- Narrow Lane Reservation
- Parking Allocator
- Charging Scheduler
- Deadlock Detector

这些模块作为 RMF 前置约束或旁路监督器工作。

## 12. MVP 验收

- TransportOrder 可成功提交到 RMF。
- RMF 可完成任务分配。
- RMF 路径可转换为 VDA5050 RouteSegment。
- 仿真车进度可回写 RMF。
- Operations Desk 可显示 RMF 计划路径和车辆实际位置。
- RMF 任务失败可同步为 TransportOrder FAILED 或 MANUAL_REQUIRED。

当前完成度：任务提交、真实 dispatcher、EasyFullControl/TaskPlanner 竞标分配、assigned robot、fragment/aggregate route intent、Kernel 连续 update 分配、PostgreSQL route/receipt/outbox 原子持久化、worker QoS 1/PUBACK、EMQX/ROS round trip、current-dispatch state fencing、幂等重放/冲突、Kernel 重启恢复、RMF/Kernel 双完成、durable `cancelOrder` + RMF TaskManager cancel + 车辆终态 ACK，以及 V0.59 order/active-order-vehicle durable pause/resume 的 same-task/same-plan hold/resume/complete 均已有联合验证。Compiler 0.2、PostgreSQL 地图生命周期、维护窗口 runtime mapping 激活/回滚，以及 Map Studio active runtime 只读、P5A-C 结构化/native SVG 编辑、P5A-D1 immutable DRAFT、P5A-D2 compile -> `VALIDATED`、P5A-E strict candidate/impact/catalog publish 也已完成。详细证据见 `docs/23-durable-pause-resume-control.md`。仍待完成的是 durable publication audit/RBAC、SLAM/通用版本 diff、多实例在线地图 ACK rollout、idle vehicle pause/session、actor-aware receipt、control timeout/人工处置、精确故障注入与监控、生产部署安全、多车交通时序、超时/重规划和真实电梯资源事件。
