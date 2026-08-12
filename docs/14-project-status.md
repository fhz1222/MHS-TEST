# 项目进度状态

## 当前阶段

C++ PoC V0.60。P5A-F2C 已在既有单 Map Service durable verification 上增加
configured-Site receipt audit、database-clock freshness 和 expired Close gate；V0.59 的
order route 与 active-order vehicle alias durable pause/resume 已通过
C++、真实 PostgreSQL/EMQX 与完整 Open-RMF 联合验收，并共用同一 order-owned
command/outbox/车辆 ACK 闭环。

同事接手和下一步优先级请先看：`docs/17-project-handoff-and-next-plan.md`。

## 已完成

- 需求 V1
- 架构 V1
- 服务拆分 V1
- VDA5050 3.0 Gateway 设计
- Open-RMF 集成边界设计
- Gazebo 仿真方案
- React + TypeScript + Vite Operations 最小监控页面
- C++ 主实现骨架
- C++ VDA5050 order builder
- C++ VDA5050 state parser：解析 manufacturer、serialNumber、orderId、orderUpdateId、lastNodeId、lastNodeSequenceId、errors、errorType
- C++ Gateway -> Kernel inbound bridge：VDA5050 state inbound 解析后直接驱动 KernelEngine 订单状态更新
- C++ Kernel HTTP service skeleton：health、订单创建/查询/列表、dry-run 派单、订单控制、车辆查询/放行，以及 V0.59 active-order vehicle pause/resume
- C++ Kernel internal VDA5050 state endpoint：`POST /internal/v1/vda5050/state`，接收 state payload 后驱动订单完成/失败
- C++ Kernel runtime config：服务启动时可通过环境变量选择 memory/postgres repository，并配置 VDA5050 outbox/topic prefix
- Runtime fail-fast 校验：未知 storage/publish mode、非整数或超出 `1..65535` 的 `SERVICE_PORT` 会拒绝启动，不再静默回退
- C++ Kernel service process smoke：`make kernel-service-smoke` 启动真实 `amr_kernel_service`，通过 HTTP 完成创建、派单、state 回传和完成查询
- C++ Kernel service PostgreSQL smoke 入口：`make kernel-service-postgres-smoke`，等待 PostgreSQL 后以 postgres repository 启动同一套 HTTP 服务闭环
- C++ Kernel/RMF 跨进程 HTTP 边界：`POST /internal/v1/rmf/transport-orders/{orderId}/dispatch` 输出领域请求及官方 RMF Task API JSON，`POST .../navigation-intents` 逐段接收真实 RMF navigation intent，`POST .../submission` 保留完整 submission/兼容边界，`GET .../dispatch` 回读 pending/applied/rejected 状态和 task/plan/route 映射
- RMF submission JSON 双向契约：支持 task/status/assigned vehicle/route plan 解析，拒绝缺字段、非法状态和无效 route，并把合法 RMF 拒绝转为 `MANUAL_REQUIRED`
- 独立 Kernel + PostgreSQL RMF smoke：`make kernel-service-postgres-smoke` 已实际验证 HTTP 创建、RMF 请求/回调、task/plan/route 持久化、VDA5050 文件 fixture、state 回传和 `COMPLETED`
- C++ Mock Vehicle Runtime：解析 VDA5050 order JSON，按节点逐步生成 VDA5050 state，用于测试和 ROS 2/Gazebo 适配复用
- C++ ROS 2/Gazebo Mock Vehicle Adapter 边界：复用 MockVehicleRuntime，输出 VDA5050 state MQTT 消息和 ROS pose 发布计划
- C++ Kernel VDA5050 进度语义：中间节点 state 只更新订单进度，最终节点 state 才完成订单
- C++ file publisher fixture（仅用于 dry-run/测试，不是生产可靠投递）
- C++ MQTT CLI publisher 边界
- C++ VDA5050 MQTT Gateway 边界：MqttSession、内存 session、topic router、order/instantAction 发布、state/connection 订阅
- C++ Paho MQTT adapter 边界：可选编译、未安装 Paho 时保留明确 unavailable stub、demo 入口
- C++ 真实 MQTT 闭环：`make mqtt-real-smoke` 在仿真镜像内使用 Paho MQTT C++ 和 EMQX 完成 order 发布、state 订阅和订单完成
- C++ Open-RMF bridge 边界：RmfTaskClient、内存 RMF client、RMF route plan、VDA5050 RouteSegment 转换
- C++ Open-RMF Task API 映射：将 pickup/dropoff 转换为官方 `dispatch_task_request` + `compose/go_to_place` JSON，并保留订单、请求和优先级 labels
- ROS 2 Open-RMF adapter 最小进程：`amr_rmf_adapter` 使用 `rmf_task_msgs/ApiRequest` / `ApiResponse` 对接 `task_api_requests` / `task_api_responses`
- ROS 2 Open-RMF 模拟 fleet bidder：保留为聚焦消息测试入口；真实 smoke 已切换到 EasyFullControl
- ROS 2 Open-RMF EasyFullControl adapter：加载 fleet config/nav graph，向 traffic schedule 注册 `sim_fleet/sim_amr_001`，使用官方 TaskPlanner 参与任务竞标
- RMF route plan 回传：将 EasyFullControl navigation destination 经同图 `rmf_traffic::agv::Planner` 投影为稳定的 `RmfRoutePlan` waypoint/lane JSON，并发布 `/mhs/rmf/route_plans`
- 真实 Open-RMF dispatcher + route smoke：`make rmf-real-smoke` 已验证 Task API 从 `queued` 进入 `DISPATCHED`，分配到 `sim_fleet/sim_amr_001`，并回传 `PARK-01 -> PICK-01 -> LIFT-F1 -> LIFT-F2 -> DROP-01` 完整路线
- Open-RMF/VDA5050 ROS 2 执行闭环：EasyFullControl navigation callback 只向 Kernel 提交 `RmfNavigationIntent`；Kernel 连续分配 `orderUpdateId=1..N`，outbox worker 经 EMQX 发布 fragment，mock vehicle 逐节点回传 VDA5050 state，adapter 在 Kernel 接受 state 后更新 RMF robot/activity 并仅在目标节点到达后完成导航
- 真实 RMF 执行 smoke：`make rmf-real-smoke` 已把真实 dispatcher、PostgreSQL transactional outbox worker、EMQX、ROS MQTT bridge 和 mock vehicle 串成单一发布闭环，验证连续 update、最终 `N-DROP-01` 和 RMF/Kernel 双完成态，不依赖固定 fragment 数量
- C++ Kernel 异步 RMF 边界：`begin_rmf_dispatch` 将订单置为 `DISPATCHING`，`apply_rmf_task_submission` 在真实 award/route 到达后校验 task/order/vehicle 身份并完成派单
- RMF route JSON 反序列化：`parse_rmf_route_plan_json` 将 ROS adapter 的 waypoint/lane JSON 恢复为稳定 C++ 模型，拒绝缺字段或身份不完整的路线
- RMF task/plan 持久化字段：`DispatchResult`、内存 repository、PostgreSQL `route_segments` 均保存 `rmf_task_id` 与 `rmf_plan_id`
- 真实 RMF + 独立 Kernel/PostgreSQL smoke：同一 `make rmf-real-smoke` 已验证 ROS client 通过 HTTP 获取 Kernel 生成的官方请求，adapter 逐段提交 fragment/aggregate route，Kernel 保存 task/plan/aggregate route、事务入队 fragment payload，并由真实 state 最终推进到 `COMPLETED`
- Kernel 重启恢复 smoke：`make rmf-real-smoke` 在 RMF 派单前和订单完成后分别重启 `amr_kernel_service`，通过 HTTP 与 SQL 复核订单、task/plan、5 个 route node 和 4 条 route edge；公共 ID 已改为跨进程唯一格式，启动时也不再覆盖 PostgreSQL 中已有车辆状态
- RMF submission 持久化幂等：APPLIED/REJECTED receipt 写入 `order_events`，等价重放返回 `200 + idempotentReplay=true`，冲突 task/plan/vehicle/fleet/waypoint/lane 返回 `409 RMF_SUBMISSION_CONFLICT`；订单完成和 Kernel 重启后仍可重放
- RMF submission PostgreSQL 原子提交与并发串行化：后端无关 `TransactionRunner` 包住锁内判定、order、vehicle、task steps、route segment/nodes/edges 和 receipt；libpq 使用同一连接执行 `BEGIN`、订单/assigned vehicle `FOR UPDATE`、`COMMIT/ROLLBACK`，防止同订单竞态和跨订单车辆双重分配
- PostgreSQL transactional VDA5050 outbox：`vda5050_outbox` 与 migration 已落地；Kernel 在同一 RMF 聚合事务中写入不可变 payload、topic、QoS、去重键和稳定 `messageId`，事务失败不泄漏 command
- Progressive RMF navigation/OpenAPI 0.5.0：新增 `RmfNavigationIntent(intentId, navigationSequence, routeComplete, fragmentRoute, aggregateRoute)`；Kernel 在单事务中保存 aggregate route、`RMF_NAVIGATION_INTENT` durable receipt 与 fragment outbox command，并把 `routeComplete` 持久化到 `route_segments.rmf_route_complete`
- Durable cancel/OpenAPI 0.6.0：公开 cancel 首次请求原子保存 `CANCEL_REQUESTED`、稳定 `ControlCommand(CANCEL_ORDER)` 和 `INSTANT_ACTION` outbox row；exact replay 跨 Kernel 重启复用 header/action/message/payload，车辆保持占用直到匹配 `instantActionStates.FINISHED`，`FAILED` 进入 `MANUAL_REQUIRED`
- Cancel identity fencing 与恢复：ACK 以持久化 ControlCommand 中的 assigned vehicle、最新 `PUBLISHED` ORDER identity/update snapshot、aggregate node 和精确 actionId 为准，不依赖后来变化的 current dispatch update；actionType 可省略，若提供必须为 `cancelOrder`。普通 final node、旧车辆/update/action、重复或冲突 action object 都不能释放车辆。只有 history 完整、从未尝试、attempt_count=0 且无 last_error 的 PENDING/FAILED ORDER 可 supersede 后安全本地取消；IN_FLIGHT、任何有尝试/错误证据的 ORDER，或 assigned dispatch 缺少 ORDER outbox history，都以 `409 VDA5050_OUTBOX_DELIVERY_UNCERTAIN` 整体拒绝
- Cancel 终态与物料安全：匹配 FINISHED 会 settle 对应 INSTANT_ACTION；未完成投递行转 `SUPERSEDED`、已发布行保持 `PUBLISHED`，从而释放同车后续队列。FINISHED 和安全本地取消都不证明/强制卸载，车辆 `loaded` 原值保留；载货或 state 有 errors 时车辆进入 `MANUAL_REQUIRED`，terminal replay 同时恢复连接状态但不放松该规则
- Cancel-wins 并发串行化：pause/resume/report-failure/RMF begin、车辆 pause/unstable/offline/manual-release、运行时 vehicle register 和 reconnect 均按 order -> vehicle 锁序在事务内重读 cancel ownership；deterministic lock-boundary race matrix 覆盖 cancel 恰在取锁前提交。任务失败的重派/人工 fallback 另有 expected-order fence，cancel 在 failure apply 提交后的窗口仍不会被覆盖
- VDA5050 v3 durable instantAction：payload 使用 `actions`、`blockingType=NONE` 和目标 `orderId` action parameter；headerId 按每车/topic 持久递增，exact replay 跨重启保持 header/action/message/payload 不变。历史 `instantActionStates` 只按 command 精确路由；durable `clearInstantActions` 与增长上限治理待完成
- RMF running-task cancel：ROS client 使用稳定 `<dispatch-request-id>:cancel` 向官方 TaskManager 发送 `cancel_task_request`；EasyFullControl stop 后 adapter 保留业务/VDA order control context，继续把车辆 ACK 交给 Kernel，cancel 路径不调用 navigation `finished()`
- Durable cancel 联合 smoke：`make transactional-outbox-smoke` 覆盖 Kernel/worker/broker 恢复、VDA5050 v3 payload、per-vehicle header、交付不确定拒绝（含 FAILED/requeue/ORDER history 缺失）、ACK settlement/队列解阻、终态 replay/连接恢复、本地及车辆 ACK 物料安全与 identity fencing；`make rmf-real-smoke` 另验证真实 running RMF task、TaskManager cancel、VDA5050 instantAction、ROS mock ACK 和 Kernel/RMF 双闭环，并确认下一任务从 cancel ACK 的精确 waypoint 续跑
- Navigation intent 幂等与顺序：完全相同的 durable intent 跨重启返回 `200/idempotentReplay` 并复用 update/message identity；同一 `intentId` 改 payload、非下一个连续 sequence 或非严格追加 aggregate route 返回 `409`
- Strict shared-boundary/route append：adapter 先确认新 fragment 首 waypoint 与已提交 aggregate 末 waypoint 的稳定身份一致，再用已提交 waypoint 的全部字段规范化共享边界，避免 RMF 对相邻 fragment 赋予不同 role-dependent yaw；Kernel 对历史 aggregate prefix 和 fragment 对应的 aggregate suffix 逐 waypoint/lane 全字段精确比较，身份不同、改写 prefix 或 suffix 不等均返回 `409`
- Fragment/aggregate 职责分离：`route_segments` nodes/edges 是当前完整 aggregate dispatch snapshot，MQTT outbox payload 只包含本次 navigation fragment；VDA5050 `orderUpdateId` 由 Kernel 按同一 order identity 分配
- Sequence-aware current-dispatch state fencing：只有 manufacturer/serial、VDA order id、当前 update id、当前分配车辆及 aggregate route `(lastNodeId, lastNodeSequenceId)` 全部精确匹配的 state 才能改变订单；stale/future update、旧车辆、未知 pair 或同 nodeId 错 sequence 不产生状态变更。重复 nodeId/edgeId 的回环与折返合法，由 sequenceId 区分 occurrence
- Reconnect ownership/sequence fencing：重连在单事务内先锁 order、再锁 reporting vehicle；order/vehicle/dispatch ownership 不一致或 dispatch 缺失时 `IGNORED` 且不绑车。可信 state 才继续检查精确 route occurrence、current sequence 单调性、errors/load 和 update 版本；future update、进度倒退以及 legacy 重复 nodeId 无法唯一推断均转人工且不能推进 current tuple
- Adapter state 队列恢复：Kernel 返回永久 4xx 时（`408/425/429` 仍属可重试），adapter 丢弃当前 payload、不产生 RMF execution event，并继续处理后续 state；5xx 或 transport failure 则把同一 payload 放回队首重试。`make rmf-real-smoke` 注入未知 node occurrence 的 `409` 后仍能由后续合法 state 完成订单
- Adapter 导航失败语义：本地确定性规划/关联错误或 Kernel 永久拒绝不会调用 `CommandExecution::finished()`；adapter 在释放 execution 前显式请求 RMF replan。Kernel 2xx 若缺少可确认的 durable delivery identity 则视为提交结果不确定，以同一 stable intent 精确重放，而不是误丢执行
- VDA5050 state 聚合原子性：order、dispatch snapshot、vehicle 和 task steps 在同一 repository transaction 内更新；真实 RMF smoke 在晚期 `task_steps` `SUCCEEDED` insert 注入 SQL 异常，确认前面已执行的 state aggregate 写入整体回滚，adapter 再以同一 state payload 重试并成功提交
- Outbox publish receipt：响应携带稳定 `messageId` 与当前 `deliveryPhase`；重放复用同一消息身份并回读最新 `PENDING/IN_FLIGHT/PUBLISHED/FAILED/SUPERSEDED` 阶段
- C++ outbox worker：`amr_vda5050_outbox_worker` 使用 `FOR UPDATE SKIP LOCKED`、lease、claim token、同车顺序和跨车并行；QoS 1 等待 broker PUBACK 后才写 `PUBLISHED`，失败退避重试并在耗尽后进入 `FAILED`，支持人工 requeue
- Worker 运行时防护：启动时强制 `lease > connect + publish timeout + margin`；常驻循环捕获 transient iteration failure，libpq 在事务外对 broken connection 执行 `PQreset`，事务内故障仍整体回滚
- Transactional outbox 真实 smoke：`make transactional-outbox-smoke` 在临时数据库重复应用 migration，并使用 PostgreSQL + EMQX 验证 durable enqueue、PUBACK、broker 中断重试、lease 回收、双 worker claim 互斥、安全重派 supersede/单调 updateId、交付不确定 guard、幂等重放、cancel ACK settlement/同车队列解阻和事务回滚无 outbox 泄漏
- At-least-once 消费边界：worker 可能在 PUBACK 后、`PUBLISHED` 落库前崩溃并重发同一 identity；mock vehicle 接受完全相同的重投、拒绝同 identity 冲突 payload 和 stale update。`PUBLISHED` 不代表车辆已执行
- 重派 command 防护：同一事务只将同订单旧车 history 完整、从未尝试、attempt_count=0 且无 last_error 的 `PENDING/FAILED` ORDER 标记为 `SUPERSEDED` 后再入队新车；`IN_FLIGHT`、任何曾尝试/保留错误证据的 `PENDING/FAILED` ORDER，或 assigned dispatch 缺少 ORDER history 都拒绝重派；`orderUpdateId` 按 vdaOrderId 跨车辆单调，覆盖 v1 -> v2 -> v1
- 已发布边界：旧车 command 若已 `PUBLISHED` 就无法由数据库撤回，重派不等同于 VDA5050 cancel，仍需显式旧车停止和 state 对账
- VDA5050 file outbox 原子物化与提交后恢复：publisher 使用同目录临时文件、flush/close 校验和原子 rename；单测验证数据库/receipt 已提交但 publisher 失败时，相同 submission 可由新 Kernel 实例重放并补出完整文件
- PostgreSQL 晚期故障回滚 smoke：`make kernel-service-postgres-smoke` 用未知 final edge 验证 RMF submission aggregate 整体回滚与修正 route 重试；`make rmf-real-smoke` 另在最终 state 的晚期 `task_steps` insert 注入 SQL 故障，验证 state aggregate 回滚后以同 payload 重试成功
- RMF receipt 跨重启 smoke：`make rmf-real-smoke` 在真实 RMF 闭环完成并重启 Kernel 后重放相同 submission，验证 `200/idempotentReplay`，再修改 plan 验证 `409` 且订单保持 `COMPLETED`
- ROS/VDA topic 合法映射：VDA5050 payload 和 MQTT topic 保留 `serialNumber=sim-001`，ROS 2 topic 使用 `/vda5050/v3/demo/sim_001/...`
- C++ KernelEngine 内存版
- C++ KernelEngine RMF dispatch mode：订单提交到 RMF 边界、获得车辆和路径、转换为 VDA5050 order、完成状态回写
- C++ repository 接口与内存实现
- C++ 调度控制面：cancel 与 order pause/resume 均形成 durable 车辆确认闭环；V0.59
  vehicle route 是当前 active order 的 workflow alias，idle vehicle pause 和人工放行
  仍不是相同的 durable 产品闭环。任务失败恢复、
  重派和车辆掉线流程已接通
- C++ 车辆掉线恢复内核：心跳阈值判定、VDA5050 connection parser、Kernel UNSTABLE/OFFLINE 接入、重连对账 AUTO_RESUME / REISSUE_ORDER_UPDATE / MANUAL_REQUIRED
- C++ 恢复内部接口：VDA5050 connection handoff、heartbeat-timeout handoff、离线后 state 自动触发重连对账
- C++ 任务失败恢复分类：VDA5050 `errors[].errorType` 解析、PICK_FAILED/ACTION_TIMEOUT/PATH_BLOCKED/VEHICLE_ERROR 等映射为恢复决策
- C++ 任务失败自动重派闭环：`VEHICLE_ERROR` 等未载货车辆故障可自动选择备用车重派；无可用备用车或载货状态不可信时转 `MANUAL_REQUIRED`
- C++ PostgreSQL repository 边界：SqlExecutor、参数化 SQL、订单/车辆/任务/路径映射
- C++ libpq SqlExecutor：可选编译、真实 PostgreSQL 连接执行器、PostgreSQL demo 入口
- DB schema ID 约定：内部 UUID，业务/API/C++ 使用 public_id
- PostgreSQL demo seed：最小场地、地图、位置、车队和两台模拟车
- PostgreSQL smoke test runner：`make postgres-smoke`
- C++ 地图编译器 0.2：严格解析/校验 `mhs.map/v1`，规范化数组顺序并生成稳定源 SHA；拒绝未知字段、重复 key/ID、悬空引用、非法跨楼层边和不可达位置
- 地图五产物：从唯一示例源确定性生成 RMF graph、带显式 Location/RMF/VDA/mapId 映射的 VDA5050 artifact、UI map、Gazebo SDF 和带 SHA-256 的 manifest；C++ 测试与 `examples/maps/compiled/mvp-simple/` 逐字节比较
- PostgreSQL 地图版本仓储：事务导入 site/floors/map version/waypoints/规范化有向 lanes/locations，保存源 payload/SHA 与编译产物 URI，并实现 DRAFT -> VALIDATED -> PUBLISHED -> ARCHIVED、发布互斥和 exact replay
- 地图 CLI 与真实 smoke：`make map-validate`、`make map-compile`、`make map-cli-smoke`、`make map-postgres-smoke` 覆盖严格 JSON、并发原子目录、目录污染 fencing、确定性编译、重复 migration、幂等重放、同版本冲突、第二版本发布归档及失败事务无残留
- 严格 runtime bundle：`runtime-validate` 只接受 manifest 加四个固定产物，核对 schema/compiler/source/projection/counts、逐文件 SHA 和 RMF/VDA/UI/Gazebo 跨产物语义，拒绝额外文件、符号链接和路径穿越
- PostgreSQL Runtime Map Activation V1：`site_map_runtime` 保存 active/previous/generation，`map_activation_events` 保存 actor/reason/完整 identity；ACTIVATE/ROLLBACK（含 exact replay）强制要求同 Site durable OPEN，非终态订单、`PENDING/IN_FLIGHT/FAILED` outbox 或 `STARTING/RUNNING` simulation 阻断实际切换，显式回滚单调增加 generation
- Runtime map CLI：publish 先严格预检 artifact 与数据库元数据；`resolve-active`、`activate`、`rollback` 输出机器可读 runtime identity 和 activation ledger ID；切换 repository 使用 table -> Site lock order 并事务锁定 OPEN window
- 地图执行 fencing：TransportOrder 创建时钉住 active map version/generation；RMF fragment/aggregate、RouteSegment 和每个 node `mapId` 携带 site/version/source/manifest/generation，Kernel 与 PostgreSQL 拒绝跨版本或跨 generation 路线
- RMF adapter mapping：启动时以 manifest 路径、数据库 active manifest SHA 和 generation 三锚点加载 RMF graph 与 VDA/Location mapping，重算 manifest SHA 并逐点/逐有向边核对；规划与 state 回程均查显式映射，不再从名称推导 `N-`/`E-` identity；切换仍是维护窗口重启/受控滚动加载，不是多实例在线 ACK 热切换
- Python dry-run/test fixture
- EMQX Docker profile
- ROS 2/Gazebo Docker profile：`make sim-up` / `make sim-shell` / `make sim-logs` / `make sim-down`
- ROS 2/Gazebo simulation image：`infra/simulation/Dockerfile`，预装 colcon、rosdep、ros_gz、Open-RMF task/fleet/traffic runtime、Paho MQTT C++ 和 C++ build tools
- Gazebo simulation asset placeholders：`simulation/gazebo/worlds`、`simulation/gazebo/models`
- ROS 2 mock vehicle package skeleton：`simulation/ros2_ws/src/amr_mock_vehicle`
- ROS 2 mock vehicle node：订阅 VDA5050 order JSON，发布 VDA5050 state JSON 和 `PoseStamped`
- Gazebo minimal world/model：`mvp_simple.world.sdf`、`amr_box_model`、两台 AMR 实例和路径站点标记
- ROS 2 -> Gazebo pose bridge：`gazebo_pose_bridge_node` 调用 `/world/mvp_simple/set_pose` 更新 Gazebo model pose
- ROS 2 VDA5050 MQTT bridge：`vda5050_mqtt_bridge_node` 将 MQTT order 投影到 ROS order，将 mock vehicle 的 raw ROS state 发到 MQTT，并把 broker state 回投到独立 canonical ROS state topic。配置会拒绝相同 MQTT order/state topic，并按 namespace/remap 后的 resolved name 拒绝 ROS order/raw-state/canonical-state 任意通道重合；定时健康检查可从初始 broker 未就绪或运行中断线恢复同一组 subscription，connect/SUBACK 中途失败会先拆除部分 session 再完整重连。离线期只保留 latest raw state，重连后发送成功才清除
- C++ 仿真 MQTT 逻辑闭环：`amr_demo_sim_mqtt_closed_loop` 验证 Kernel -> VDA5050 MQTT Gateway -> Mock Vehicle Adapter -> VDA5050 state -> Kernel 完成
- C++ 两车 MQTT 自动重派闭环：`amr_demo_sim_mqtt_reassign_loop` 验证 `sim_amr_001` 上报 `VEHICLE_ERROR` 后自动重派到 `sim_amr_002` 并完成订单
- ROS 2/Gazebo 两车联调入口：`mock_fleet_mqtt_gazebo.launch.xml` 启动两套 mock vehicle、MQTT bridge 和 Gazebo pose bridge
- Docker 仿真 smoke：`make sim-docker-smoke` 已验证 EMQX 就绪、ROS 2/Gazebo 工具、ROS 2 package 构建和两车 launch 参数解析
- Operations UI 真实 API 轮询：每 2 秒读取 Kernel 车辆和订单接口，并从车辆/订单状态派生恢复告警
- Operations UI 联调 smoke：`make operations-ui-smoke` 启动真实 C++ Kernel 与 Vite，验证页面、Kernel API 代理、订单创建、车辆/订单回读及独立 Map API 代理
- Operations UI 生产构建：Vite 8 + TypeScript 7，`npm audit` 为 0 个已知漏洞
- Map Studio P5A 只读基础版：前端已接入 active runtime
  `mhs.ui-map/v1`，校验 site/version/source SHA/manifest SHA/generation，并实现
  Operations/Map Studio 切换、动态楼层切换、跨层 portal 和
  waypoint/source lane/Location 选中详情
- C++ active runtime map 读服务：`amr_map_service` 启动时从 PostgreSQL 解析
  Site active pointer，严格加载 bundle 并拒绝数据库/产物 identity 偏移，对外提供
  current runtime metadata、`ui-map` envelope 和 Location 读接口；真实 PostgreSQL
  `make map-postgres-smoke` 已验证 active/rollback generation 下的读模型
- Map Studio P5A-B 严格本地草稿工作台：导入或粘贴原始 `mhs.map/v1`，经
  `POST /api/v1/maps/validate` 调用 C++ compiler 0.2 权威 parser，展示稳定
  `code/path/severity/message`、有效 source preview，并只导出当前 revision 的
  canonical source；文件导入拒绝非法 UTF-8 并以 generation fence 防旧读取覆盖，
  浏览器用 Web Crypto 或私网 HTTP fallback 重算 SHA-256 后才允许预览/导出；预览是
  独立 Source topology，不伪造 `mhs.ui-map/v1` 或 compiler 投影
- Map Studio P5A-C 本地结构化/图形化编辑：只从当前 browser-rehashed server
  `canonicalSource` 建立 session；lossless token parser 原样保留 opaque
  `properties`，内部 `editorId` 稳定 Floor/Waypoint/Lane/Location 引用。已实现
  metadata 和四类实体 CRUD、引用删除保护、50 步 undo/redo，以及完全隔离 ACTIVE
  组件的 native SVG waypoint 拖拽/新增、两点 Lane 连线、跨楼层 portal/精确新增和对象预算
- P5A-C 权威 revalidation fencing：每次 raw、结构化或图形修改都清除旧
  validation/source SHA/preview/export；invalid 结果保留 session 供修复，valid 结果
  经浏览器重新哈希后才用新 canonical rebase 并重新开放导出。ACTIVE browser 没有
  写入口，首版未引入 Konva
- Map Studio P5A-D1 独立 authoring service：新增 `amr_map_authoring_service`，以
  `MAP_SITE_CODE` 固定 Site；P5A-D1 阶段只暴露健康检查、版本目录、immutable
  `DRAFT` Save 和
  exact canonical source reopen。Save 会重跑 compiler 权威 parser，核对 Site 与
  `X-Map-Source-Sha256`；新建返回 `201`、exact replay 返回 `200`，同 Site/version
  不同 source identity 返回 `409`；该阶段不暴露
  compile/publish/activate/rollback route
- P5A-D1 exact-source persistence：migration 005 新增 nullable
  `map_versions.source_canonical`，数据库约束 exact bytes 不超过 4 MiB、与
  `source_payload` JSONB 语义一致且 SHA-256 等于 `source_sha256`。新 `DRAFT` 在同一
  事务保存 canonical bytes、payload 和规范化 topology；legacy NULL 不从 JSONB
  自动重建，只在同 Site/version、SHA、payload 全部匹配的 original exact replay 时
  安全回填，已有非空 canonical 永不覆盖
- P5A-D1 前端 Save/catalog/reopen：只有当前 valid、browser-rehashed server
  canonical revision 可 Save；目录按 configured Site 确定性列出、正文延迟加载，
  `sourceAvailable=false` 禁止 reopen。回读 exact bytes 后核对 catalog/response identity
  并在浏览器重算 SHA，再载入并重新权威校验；Save/reopen 使用 revision/request fence，
  旧异步完成不能覆盖新编辑或误标 clean
- P5A-D1 PostgreSQL 联调：`make map-authoring-postgres-smoke` 覆盖 migration 重放、
  canonical save/exact replay、conflict、Site scope、catalog/source reopen、无 SHA legacy
  过滤、服务重启回读和 runtime lifecycle 零副作用；安全 backfill 由 repository 单测覆盖
- Map Studio P5A-D2 persisted compile：新增 bodyless
  `POST /api/v1/maps/versions/{mapVersionId}/compile`，必带 selected catalog source
  SHA。服务按 Site/UUID 只读 exact canonical bytes，重跑 parser 并复核 identity，
  使用固定默认 options 在必填绝对 `MAP_AUTHORING_ARTIFACT_ROOT` 下按
  UUID/compiler-token/SHA 原子生成五产物，再以短数据库 transaction 保存
  compiler/manifest/URI identity 并将 DRAFT 转为 VALIDATED
- P5A-D2 retry/隔离：filesystem 或最终数据库失败保持 DRAFT；相同目录 exact retry
  幂等，不同内容 fail closed。VALIDATED/PUBLISHED/ARCHIVED exact replay 保留当前
  status；catalog 增加 nullable compiler/manifest identity，receipt 不暴露绝对 URI。
  前端 Compile 只对 DRAFT/sourceAvailable 开放并做 request fence；compile 不触发
  publish、activate、rollback、runtime generation 或 ledger
- Map Studio P5A-E strict candidate review：authoring service 新增
  `GET /api/v1/maps/versions/{mapVersionId}/ui-map` 与 `/impact`，两者要求 catalog
  source/manifest 双 SHA。服务严格校验 server-owned candidate 五产物；impact 只比较
  ACTIVE identity+generation，同时返回 current PUBLISHED identity，不允许客户端选择
  baseline，也不泄漏 artifact 绝对 URI
- P5A-E deterministic impact：固定 `mhs.map-impact/v1` 和
  `NONE/SOFT/MEDIUM/HARD`，五类 collection summary 均返回
  `before/after/added/removed/modified`，projection 返回 `changed`；change 确定性排序且
  最多外显 256 条，`totalChanges/changesTruncated` 保留完整规模，`impactSha256` 绑定
  未截断 review、candidate、ACTIVE generation、current PUBLISHED 与 eligibility
- P5A-E confirmed publish：`POST .../{mapVersionId}/publish` 要求双 SHA header，严格
  body 只允许 `impactSha256/expectedActive/expectedPublished`。首次只允许 exact
  `VALIDATED -> PUBLISHED`，repository 在 Site lock/transaction 内 CAS ACTIVE 与旧
  PUBLISHED 并原子归档后者；exact PUBLISHED replay 幂等，失败无部分 lifecycle 更新
- P5A-E Publish/Activate 隔离：publish receipt 固定返回完整 candidate、impact SHA、
  replay、`runtimeChanged=false` 和当前 ACTIVE。它不写 `site_map_runtime`、generation
  或 activation ledger，不执行订单/outbox/simulation blocker，也不 reload runtime；
  旧 ACTIVE 可在 catalog 已 ARCHIVED 时继续服务原 generation
- P5A-E 前端 candidate control：compiled row 可打开 strict topology/impact review，
  展示 ACTIVE/current PUBLISHED/level/summary/change，并以 version 文本加 dialog 双确认
  gate 发布。request body 仅从当前 review 构造三重 fence；selection/review/publish 有
  abort/generation fencing，publish 失败先刷新 catalog 并按不确定结果处理，禁止盲重试
- P5A-F1 durable maintenance window：migration 006 新增每 Site 最多一个 `OPEN`
  window，持久化 authenticated open/close actor、reason、change/verification reference 与
  request SHA/idempotency key；Open/Close exact replay 幂等，冲突 key fail closed；mutation
  receipt 的 `admissionPaused` 独立反映 Site 当前 gate，历史 CLOSED replay 不会遮蔽后续 OPEN
- P5A-F1 admission gate：OPEN 与新 TransportOrder、新进入 `STARTING/RUNNING` 的
  simulation 在数据库 Site lock 下原子互斥；既有工作可继续排空，Close 经 nullable exact
  ACTIVE identity+generation CAS 后恢复准入，且不改 runtime/catalog/activation ledger
- P5A-F1 runtime control API：独立 `amr_map_activation_service` 默认 port 8086；public
  health 外全部按 opaque Bearer raw-token SHA-256 principal 执行 exact
  `map.maintenance.read/operate` 权限。提供 maintenance/window/history，snapshot 明示
  `runtimeReloadRequired=true/onlineRolloutPerformed=false`，没有 Activate、Rollback 或
  execute endpoint；独立 CLI 仍由 repository 强制要求同 Site OPEN window
- P5A-F2A approval-referenced durable HTTP execution：migration 007 新增
  `map_activation_commands`；window-scoped POST 以独立 `map.activation.execute` 权限绑定
  configured Site、exact OPEN window、ACTIVATE/ROLLBACK target、ACTIVE/PUBLISHED CAS、
  authenticated actor、外部审批引用、reason 与 idempotency identity
- P5A-F2A atomic mutation/replay：command、activation event、catalog lifecycle 和 desired
  runtime generation 在同一事务提交；首次返回 `201`，exact durable replay 返回原
  command/event/generation 且不重复切换。成功保持 window OPEN/admission paused，固定
  `runtimeChanged=true/runtimeReloadRequired=true/onlineRolloutPerformed=false`
- P5A-F2A 边界：`approvalReference` 只是外部审批记录引用，不是系统验证过的四眼审批；
  service 不 auto-close、不 reload、不收集 instance ACK。CLI 仍为单独限制的 break-glass
  路径，并不创建 HTTP command record
- P5A-F2B single-instance controlled reload verification：migration 008 新增 durable
  `map_runtime_verifications` 与 window receipt FK；独立 `map.runtime.verify` command 对
  server-configured 单一 Map Service 做 strict health/current live probe，精确匹配 Site、
  map UUID/version、source/compiler/manifest/generation，并在 probe 后事务性重检 OPEN
  window、command 与 current ACTIVE 才写 success receipt
- P5A-F2B replay/Close gate：exact verification replay 先于网络与 OPEN-window check，故
  目标离线或 window 关闭后仍可恢复；HTTP activation window Close 必须绑定 latest
  command/current generation 的 receipt，后续 ROLLBACK 使旧 receipt 失效。Adapter 仍仅
  保存外部 evidence reference，明确不是 system ACK，且不 auto-restart/online rollout
- P5A-F2C server-owned freshness：migration 011 给 immutable receipt 增加
  `freshness_max_age_seconds/fresh_until`；进程配置默认 300 秒、严格范围 `30..3600`，写入和
  freshness 判断都用 PostgreSQL 时钟，client 不能选择或延长 deadline
- P5A-F2C audit read model：新增 configured-Site
  `GET /api/v1/map-runtime/runtime-verifications?limit=20` 与 exact detail；只允许
  `map.maintenance.read`，严格 query/body/UUID，missing/cross-Site 共用
  `MAP_RUNTIME_VERIFICATION_NOT_FOUND`，且不泄漏 key/hash/URL/path/token/raw probe
- P5A-F2C snapshot/Close：runtimeVerification 明确
  `NOT_REQUIRED/RELOAD_REQUIRED/FRESH/EXPIRED`；只有 FRESH satisfied，EXPIRED 设置
  `runtimeReverificationRequired=true`。新 Close 在同一事务用 DB clock 拒绝过期 receipt，
  返回 `MAP_RUNTIME_VERIFICATION_EXPIRED` 且 window 保持 OPEN
- P5A-F2C replay 边界：expired verification exact replay 仍以 200 返回旧 ID/deadline、不
  probe/续期；重新验证必须使用新 key。exact successful Close replay 仍优先于 freshness gate
- 地图校验可用性硬化：compiler 对 JSON/集合/properties/issue/canonical source 设定
  fail-closed 上限；共享 HTTP server 严格拒绝畸形/重复 header，并用绝对读写 deadline
  防止慢速连接无限占用单线程服务
- authoring/runtime 隔离：无状态 validation 仍不访问 PostgreSQL；P5A-D1 Save 只写
  immutable `DRAFT` source/topology，P5A-D2 Compile 只生成候选五产物并推进
  VALIDATED；P5A-E Publish 只推进 catalog。三者都不执行 activate/rollback，且不会
  从缺少完整源 identity 的 `mhs.ui-map/v1` 或 legacy JSONB 逆推写模型；编辑后旧校验
  和 persisted binding 立即失效
- 项目总控与接手计划：`docs/17-project-handoff-and-next-plan.md` 汇总当前状态、阅读顺序、验证命令、下一步优先级和分工建议

## V0.58 已完成能力

V0.58 已实现并验收：

- OpenAPI 0.12.0 order-only `POST .../{orderId}/pause|resume` 和
  `GET .../{orderId}/control-commands/{commandId}`；pause/resume 要求 required
  Idempotency-Key + strict reason，产品 Gateway 权限为 `transport-order.pause`，
  cancel 使用独立 `transport-order.cancel`。direct Kernel 不内建 RBAC。
- `PAUSE_REQUESTED/RESUME_REQUESTED`、`START_PAUSE/STOP_PAUSE`、multiple
  command sequence/idempotency identity、暂停前 order/current-step/vehicle snapshot，
  以及 command/publish/vehicle-ACK 三轴 receipt。
- 标准 VDA5050 3.0 `startPause/stopPause`；只有 exact action identity 与 linked
  `paused=true/false` 才完成业务转换，PUBACK 不能冒充车辆 ACK。
- cancel-wins、旧 ACK fencing 和 mock vehicle 暂停事实保留；
  cancel 使用更大 command sequence，旧 REQUESTED pause/resume 仅逻辑
  `SUPERSEDED`；从未尝试且无错误证据的 delivery 可原子 `SUPERSEDED`，已尝试或
  有不确定证据的 delivery 不撤回且同车 FIFO 不允许 cancelOrder 越序。
- Operations UI 仅增加新中间状态的 warning/read-only 兼容，前端 test/build 已通过。
- `make transactional-outbox-smoke` 真实 PostgreSQL + EMQX 验收通过，覆盖 durable
  START/STOP、exact replay、linked `paused` fencing、snapshot restore、Kernel 重启，
  并报告 `unattemptedPauseCancelVerified=true`。
- 完整 `make rmf-real-smoke` 返回 0，报告
  `durableRmfPauseResumeVerified=true`、`pauseHoldSamples=10` 和
  `pauseRmfCancelPublishCount=0`；暂停/恢复沿用同一 task/plan 并最终完成。修复 retained
  floor 到 RMF projection 后，cancel 后下一单也完成。

完整契约、验收证据与后续边界见 `docs/23-durable-pause-resume-control.md`。

## V0.59 已完成能力

- OpenAPI 0.13.0 新增 `POST /api/v1/vehicles/{vehicleId}/pause|resume`。它们只解析
  vehicle 当前拥有的非终态 order，复用现有 `KernelOrderControlRequestEnvelope`，
  command 以 required `requestScope=ORDER|VEHICLE` 记录入口。
- 两个 vehicle 路由同样要求 required Idempotency-Key 和 strict `{reason}`；首次
  durable commit 返回 202，exact replay 返回 200。同 vehicle/key 跨订单切换必须
  replay 原 command/order，不能把旧 key 用于新 order。
- 新请求必须核验 vehicle 在线、当前 order 与 vehicle 双向 ownership、active command
  fence 和 pause/resume eligibility。不存在 vehicle、没有 active order、ownership
  conflict、in-progress、offline 或状态不允许均返回稳定错误，不做本地 DB 状态翻转。
- 该 alias 仍创建 order-owned START_PAUSE/STOP_PAUSE、同车 FIFO outbox 和标准
  `startPause`/`stopPause`；只有 exact vehicle ACK + linked `paused` 完成状态转换。
- PostgreSQL/EMQX transactional smoke 通过，并报告
  `vehicleScopedReplayAfterReassignmentVerified=true`，证明车辆换单后仍 replay 原
  order/command。
- 真实 RMF smoke 通过，并报告
  `activeOrderVehicleScopedPauseResumeVerified=true`、
  `durableRmfPauseResumeVerified=true`、`pauseHoldSamples=10` 和
  `pauseRmfCancelPublishCount=0`；暂停/恢复沿用同一 task/plan 并最终完成。

`KernelEngine` 已切到 repository 边界。当前默认使用内存 repository，同时已经具备 PostgreSQL repository 适配层和 RMF dispatch mode：

```text
create order
  -> direct demo dispatch
  -> publish VDA5050 order
  -> accept VDA5050 state
  -> complete order

create order
  -> dispatch via RmfTaskClient
  -> RMF task awarded with route plan
  -> route plan converted to VDA5050 nodes/edges
  -> publish VDA5050 order
  -> accept VDA5050 state
  -> complete order

order pause -> PAUSE_REQUESTED + START_PAUSE + INSTANT_ACTION outbox
            -> exact startPause FINISHED + paused=true -> PAUSED
order resume -> RESUME_REQUESTED + STOP_PAUSE + INSTANT_ACTION outbox
             -> exact stopPause FINISHED + paused=false -> restore snapshot
cancel -> CANCEL_REQUESTED + ControlCommand + INSTANT_ACTION outbox
       -> instantActionStates FINISHED / FAILED
task failure -> RECOVERY_ANALYSIS -> retry / replan / wait / reassign / manual
VDA5050 errorType -> TaskFailureAssessment -> RECOVERING / ASSIGNED / MANUAL_REQUIRED
vehicle offline -> RECOVERING or MANUAL_REQUIRED -> manual release / reassign
vehicle state timeout -> UNSTABLE at 3s -> OFFLINE at 10s
vehicle reconnect state -> reconcile -> AUTO_RESUME / REISSUE_ORDER_UPDATE / MANUAL_REQUIRED

OrderRepository / VehicleRepository / DispatchRepository
  -> InMemory implementation
  -> PostgreSQL implementation through SqlExecutor
  -> optional libpq executor for real PostgreSQL
  -> TransactionRunner unit of work
  -> libpq BEGIN / COMMIT / best-effort ROLLBACK
  -> RMF_SUBMISSION_RESULT and RMF_NAVIGATION_INTENT receipts in order_events

MqttSession
  -> InMemory implementation for deterministic tests
  -> optional Paho MQTT C++ implementation for EMQX/MQTT runtime
  -> unavailable stub when Paho MQTT C++ is not installed
  -> Vda5050MqttGateway for order/state/connection/instantActions topics
  -> VDA5050 state payload parsed into VdaState for Kernel consumption
  -> VDA5050 connection payload parsed into ConnectionStatus for recovery
  -> apply_vda5050_inbound_to_kernel for application-layer state and connection handoff

RmfTaskClient
  -> InMemory implementation for deterministic tests
  -> RMF task submission / award / cancel boundary
  -> RMF route plan -> VDA5050 RouteSegment conversion
  -> KernelEngine dispatch_order_via_rmf

Open-RMF Task API adapter
  -> build_rmf_dispatch_api_request_json maps pickup/dropoff to dispatch_task_request
  -> ROS 2 package: simulation/ros2_ws/src/amr_rmf_adapter
  -> publishes rmf_task_msgs/ApiRequest on task_api_requests
  -> correlates rmf_task_msgs/ApiResponse on task_api_responses by request_id
  -> EasyFullControl fleet adapter registers sim_fleet/sim_amr_001 with RMF traffic schedule
  -> official RMF TaskPlanner evaluates compose/go_to_place tasks and submits fleet bids
  -> client correlates dispatch_states and extracts DISPATCHED fleet/robot assignment
  -> navigation callbacks project the RMF graph path into fragment and aggregate RmfRoutePlan JSON
  -> /mhs/rmf/route_plans correlates task id, route source and completion
  -> adapter POSTs each stable navigation intent to Kernel and never publishes a VDA5050 order directly
  -> ROS 2 mock vehicle publishes waypoint VDA5050 states
  -> adapter updates EasyFullControl robot state/activity and finishes only at the destination
  -> /mhs/rmf/execution_events correlates task, VDA order/update and lastNodeId/lastNodeSequenceId
  -> rmf_task_api_client_node uses SimpleHttpClient to call standalone kernel-service
  -> Kernel POST /dispatch returns the exact request id and official Task API JSON
  -> POST /navigation-intents carries intentId, consecutive navigationSequence, routeComplete, fragmentRoute and aggregateRoute
  -> Kernel allocates orderUpdateId, persists the aggregate route and enqueues the fragment payload in one PostgreSQL transaction
  -> identical intents replay from RMF_NAVIGATION_INTENT receipts; changed payload, sequence gaps and non-append routes return 409
  -> shared fragment boundary is normalized from the committed aggregate waypoint; Kernel checks full-field aggregate prefix and fragment suffix equality
  -> adapter buffers state until the intent commit, then POSTs each canonical VDA5050 state to /internal/v1/vda5050/state before finishing the RMF activity
  -> permanent state 4xx drops only that payload and drains the remaining queue; retryable HTTP/transport failure preserves the same payload for retry
  -> order, dispatch, vehicle and task-step state changes commit as one transaction
  -> Kernel returns stable messageId + current deliveryPhase
  -> outbox worker leases the command, publishes MQTT QoS 1, waits for PUBACK
  -> worker marks PUBLISHED or schedules retry/FAILED with claim-token fencing
  -> make rmf-real-smoke verifies queued -> bid -> award -> navigation intents 1..N -> outbox/EMQX -> fenced states -> RMF + Kernel complete
  -> PostgreSQL order/route survives Kernel restarts before dispatch and after completion
  -> late edge failure rollback is covered by make kernel-service-postgres-smoke
  -> rmf-real-smoke injects a late task_steps state fault and verifies rollback plus exact-payload retry
  -> exact completed intent replays after restart; conflicting intent payload returns 409
  -> observes Kernel CANCEL_REQUESTED and sends stable RMF cancel_task_request
  -> stop retains VDA order context; post-stop cancel ACK is still handed to Kernel
  -> cancellation never reports CommandExecution::finished()

KernelHttpService
  -> pure route handler for unit tests and service reuse
  -> SimpleHttpServer foreground runtime
  -> amr_kernel_service executable
  -> internal VDA5050 state handoff endpoint
  -> internal VDA5050 connection handoff endpoint
  -> internal heartbeat-timeout recovery handoff endpoint
  -> internal RMF dispatch request endpoint
  -> internal RMF persisted dispatch query endpoint
  -> internal RMF award/route submission endpoint
  -> internal RMF progressive navigation intent endpoint

KernelRuntimeConfig
  -> AMR_STORAGE_BACKEND=memory/postgres
  -> VDA5050_PUBLISH_MODE=file/postgres-outbox
  -> VDA5050_OUTBOX_DIR
  -> VDA5050_TOPIC_PREFIX / MQTT_TOPIC_PREFIX

VDA5050 transactional outbox
  -> migration command: make postgres-migrate
  -> worker executable: build/cpp/amr_vda5050_outbox_worker
  -> real PostgreSQL + EMQX smoke: make transactional-outbox-smoke
  -> claim state: PENDING -> IN_FLIGHT -> PUBLISHED, or retry -> FAILED
  -> reassign may supersede only never-attempted PENDING/FAILED ORDER rows
  -> attempted/error-bearing or IN_FLIGHT ORDER rows block as delivery-uncertain
  -> terminal control ACK settles an unresolved INSTANT_ACTION to SUPERSEDED
  -> lease expiry permits recovery; claim token fences stale owners
  -> delivery is at-least-once; PUBLISHED means broker acknowledgement only
  -> file publisher remains a deterministic fixture

Recovery core
  -> VehicleHeartbeatPolicy defaults: 3s UNSTABLE, 10s OFFLINE
  -> assess_vehicle_heartbeat decides timeout transition without external deps
  -> assess_task_failure_from_vda_state maps VDA5050 errorType into retry/replan/reassign/wait/manual decisions
  -> handle_task_failure_recovery executes REASSIGN_VEHICLE through KernelEngine::reassign_order
  -> automatic task-failure reassign prefers same fleet + same model, then same fleet, then any idle online vehicle
  -> no available spare vehicle becomes MANUAL_REQUIRED with TASK_FAILURE_REASSIGN_NO_AVAILABLE_VEHICLE
  -> KernelEngine::mark_vehicle_unstable preserves the active task
  -> KernelEngine::report_vehicle_offline drives RECOVERING or MANUAL_REQUIRED
  -> KernelEngine::reconcile_reconnected_vehicle validates orderId, orderUpdateId, lastNodeId/lastNodeSequenceId, route identity and errors
  -> offline/unstable vehicles reconcile automatically when VDA5050 state arrives
  -> make cpp-demo-recovery shows UNSTABLE, OFFLINE, AUTO_RESUME and VEHICLE_ERROR reassign

Kernel service smoke
  -> starts amr_kernel_service process
  -> waits for /healthz
  -> creates an order and begins RMF dispatch by HTTP
  -> verifies the official dispatch_task_request payload
  -> applies an external RMF award/route callback
  -> replays the same callback and rejects a conflicting plan
  -> verifies rmf_task_id/rmf_plan_id and route persistence
  -> posts VDA5050 state handoff
  -> verifies completed order
  -> posts VDA5050 connection handoff
  -> posts heartbeat-timeout recovery handoff
  -> verifies reconnect AUTO_RESUME
  -> injects PICK_FAILED and verifies RETRY_SAME_VEHICLE recovery decision
  -> C++ unit/HTTP handler tests verify VEHICLE_ERROR automatic reassign to sim_amr_002
  -> postgres mode waits for POSTGRES_HOST:POSTGRES_PORT before startup
  -> postgres mode injects a late edge failure and verifies rollback + corrected retry
  -> memory and PostgreSQL modes both pass the same RMF cross-process contract

MockVehicleRuntime
  -> parse VDA5050 3.0 order JSON generated by the C++ Kernel path
  -> emit VDA5050 state one route node at a time
  -> keep KernelEngine assigned/executing on intermediate nodes
  -> complete TransportOrder only after the final route node
  -> serve as the reusable core for ROS 2/Gazebo simulated vehicles

Ros2GazeboMockVehicleAdapter
  -> accept the same VDA5050 order JSON as MockVehicleRuntime
  -> emit VDA5050 state MqttMessage for vda5050/v3/{manufacturer}/{serial}/state
  -> emit ROS pose topic and JSON payload for the simulated vehicle namespace
  -> map VDA5050 nodePosition x/y/theta into simulated pose
  -> compile and test without requiring ROS 2/Gazebo on the development host

Simulation Docker profile
  -> docker compose profile: simulation
  -> service: ros2-gazebo
  -> project image: amr-scheduler-ros2-gazebo:latest
  -> base image: osrf/ros:jazzy-simulation
  -> build command: make sim-image-build
  -> Dockerfile: infra/simulation/Dockerfile
  -> preinstalls colcon, rosdep, ros_gz, Open-RMF task/fleet/traffic runtime, Paho MQTT C++, and C++ build tools
  -> host network for Linux ROS 2 DDS / Gazebo transport PoC
  -> repository mounted at /workspace
  -> Gazebo resources reserved under simulation/gazebo

ROS 2 mock vehicle package
  -> package: simulation/ros2_ws/src/amr_mock_vehicle
  -> executable: amr_mock_vehicle_node
  -> build command: make sim-build
  -> run command: make sim-run-mock-vehicle
  -> wraps Ros2GazeboMockVehicleAdapter
  -> subscribes to /vda5050/v3/demo/sim_001/order as std_msgs/String
  -> publishes /vda5050/v3/demo/sim_001/state as std_msgs/String
  -> publishes /amr/sim_amr_001/pose as geometry_msgs/PoseStamped
  -> includes gazebo_pose_bridge_node for ros_gz_interfaces/srv/SetEntityPose
  -> combined launch: mock_vehicle_gazebo.launch.xml
  -> includes vda5050_mqtt_bridge_node for MQTT order/state transport
  -> MQTT + Gazebo launch: mock_vehicle_mqtt_gazebo.launch.xml

Gazebo minimal scene
  -> world: simulation/gazebo/worlds/mvp_simple.world.sdf
  -> model: simulation/gazebo/models/amr_box_model
  -> vehicles: sim_amr_001, sim_amr_002
  -> route markers: PARK-01, PICK-01, LIFT-F1, LIFT-F2, DROP-01
  -> run command: make sim-run-gazebo-world

Gazebo pose bridge
  -> ros_gz_bridge parameter_bridge exposes /world/mvp_simple/set_pose
  -> gazebo_pose_bridge_node subscribes /amr/sim_amr_001/pose
  -> maps PoseStamped into SetEntityPose request for model sim_amr_001
  -> run command: make sim-run-mock-vehicle-gazebo

VDA5050 MQTT bridge
  -> uses optional Paho MQTT C++ runtime through existing MqttSession boundary
  -> subscribes MQTT vda5050/v3/demo/sim-001/order
  -> publishes ROS /vda5050/v3/demo/sim_001/order
  -> subscribes MQTT instantActions and publishes ROS /vda5050/v3/demo/sim_001/instantActions
  -> subscribes raw ROS /vda5050/v3/demo/sim_001/state_raw
  -> publishes MQTT vda5050/v3/demo/sim-001/state
  -> subscribes the MQTT state and publishes canonical ROS /vda5050/v3/demo/sim_001/state
  -> rejects equal resolved input/output topics after namespace and remap resolution
  -> reconnects after initial broker unavailability or connection loss using the same registered subscriptions
  -> buffers only the latest raw state while offline and clears it only after a successful publish
  -> run command: make sim-run-vda-mqtt-bridge
  -> full sim command: make sim-run-mock-vehicle-mqtt-gazebo
  -> two-vehicle command: make sim-run-mock-fleet-mqtt-gazebo

Simulation smoke
  -> no-Docker logic loop: make cpp-demo-sim-mqtt-loop
  -> no-Docker reassign loop: make cpp-demo-sim-mqtt-reassign-loop
  -> Docker smoke: make sim-docker-smoke
  -> real MQTT smoke: make mqtt-real-smoke
  -> PostgreSQL transactional outbox + durable cancel + EMQX smoke: make transactional-outbox-smoke
  -> real Open-RMF task allocation, execution and running-task cancel smoke: make rmf-real-smoke
  -> keep containers after smoke: make sim-docker-smoke-keep
  -> validates EMQX readiness, ROS2/Gazebo tools, colcon package build and two-vehicle launch args

Operations UI
  -> GET /api/v1/vehicles and GET /api/v1/transport-orders
  -> 2-second HTTP polling with loading, offline, retry and last-update states
  -> derives recovery alerts from vehicle connection and order recovery status
  -> make frontend-check validates the source boundary
  -> make frontend-test validates runtime, draft and structured-editor state/math
  -> make frontend-build creates the production bundle
  -> make operations-ui-smoke validates Vite -> Kernel + Map API proxy integration

Map compiler + Runtime Map Activation V1
  -> canonical source: examples/maps/mvp-simple-map.json (mhs.map/v1)
  -> validate/compile: make map-validate / make map-compile
  -> strict/concurrent filesystem regression: make map-cli-smoke
  -> five checked-in goldens: examples/maps/compiled/mvp-simple
  -> PostgreSQL import/publish/activate/rollback lifecycle: make map-postgres-smoke
  -> runtime-validate / resolve-active / activate / rollback CLI
  -> adapter startup-loads exact manifest + expected raw SHA + generation
  -> validates graph/mapping before joining RMF
  -> maintenance-window restart/controlled rolling load; no online instance ACK yet

Map Studio P5A-E candidate review and catalog publication workbench
  -> amr_map_service serves the strict active-runtime ui-map envelope
  -> frontend revalidates schema and runtime identity
  -> dynamic floor switching and cross-floor portal rendering
  -> selectable waypoint, source lane and Location details
  -> imports or pastes raw mhs.map/v1 without reconstructing it from ui-map
  -> POST /api/v1/maps/validate uses the authoritative compiler parser
  -> browser-rehashed current canonical opens a lossless token session
  -> opaque properties + internal editorId preserve source and references
  -> metadata/Floor/Waypoint/Lane/Location CRUD + guarded delete + 50-step history
  -> isolated native SVG drag/add/connect + exact cross-floor add + object budget
  -> every mutation invalidates validation/SHA/preview/export; invalid keeps session
  -> valid revalidation rebases and re-enables exact canonical export
  -> standalone amr_map_authoring_service persists only valid canonical DRAFT
  -> exact source_canonical + SHA + normalized topology; safe legacy backfill
  -> frontend Save + Site catalog + exact-source reopen with revision/SHA fencing
  -> DRAFT-only bodyless Compile uses selected UUID/SHA and fixed server config
  -> atomic UUID/compiler/SHA bundle, then short DRAFT -> VALIDATED transaction
  -> catalog/receipt expose compiler + manifest identity, never absolute URI
  -> failures remain exact-retryable DRAFT; advanced exact replay preserves status
  -> compiled row review uses source/manifest-fenced GET ui-map + impact
  -> impact is deterministic against ACTIVE and also fences current PUBLISHED
  -> at most 256 sorted change details; digest binds the untruncated review
  -> VALIDATED-only confirmed POST publish sends exact impact/ACTIVE/PUBLISHED fences
  -> repository CAS archives old PUBLISHED; exact target replay is idempotent
  -> receipt is runtimeChanged=false; ACTIVE pointer/generation/ledger stay unchanged
  -> frontend treats publish failure as uncertain, refreshes catalog before retry
  -> make map-authoring-postgres-smoke validates the real PostgreSQL boundary
  -> no authoring-service activate/rollback, durable publication ledger/RBAC,
     SLAM background, arbitrary version-to-version diff or online instance ACK

P5A-F1 durable maintenance foundation
  -> authenticated port-8086 runtime control service; public health only
  -> durable OPEN/CLOSED window with exact open/close idempotency
  -> OPEN atomically pauses new order and starting/running simulation admission
  -> maintenance snapshot exposes desired ACTIVE/PUBLISHED, blockers and read-only actions
  -> activation-events exposes existing successful ledger history without artifact URI
  -> close uses nullable exact ACTIVE generation fence before admission resumes
  -> mutation admissionPaused reports the current Site gate, independent of historical replayed window state
  -> privileged CLI ACTIVATE/ROLLBACK requires and locks the same-Site OPEN window
  -> runtimeReloadRequired=true and onlineRolloutPerformed=false remain explicit
  -> no HTTP Activate/rollback/execute; pointer/generation/catalog/ledger remain unchanged

P5A-F2A approval-referenced durable HTTP execution
  -> POST /api/v1/map-runtime/maintenance-windows/{windowId}/activation-commands
  -> independent map.activation.execute permission; actor comes only from Bearer principal
  -> exact target + ACTIVE/PUBLISHED CAS + external approval reference + idempotency identity
  -> command/event/catalog/runtime generation commit atomically; exact replay does not mutate twice
  -> success leaves the window OPEN and admission paused
  -> runtimeChanged=true, runtimeReloadRequired=true, onlineRolloutPerformed=false
  -> no in-system four-eyes approval, auto-close, process reload or instance ACK
  -> CLI remains separately restricted break-glass and does not create an HTTP command record;
     once this OPEN window has an HTTP command, later direct CLI mutation is rejected

P5A-F2B single-instance controlled reload verification
  -> POST /api/v1/map-runtime/maintenance-windows/{windowId}/runtime-verifications
  -> independent map.runtime.verify; caller cannot supply Map Service URL/instance
  -> strict fixed-target health/current probe matches command + current ACTIVE three anchors
  -> success receipt commits only after OPEN window/command/generation transaction recheck
  -> exact replay skips network; stale ACTIVATE receipt cannot close after ROLLBACK
  -> snapshot exposes required/satisfied receipt state; Close binds runtimeVerificationId
  -> adapter evidence is EXTERNAL_REFERENCE, adapterAckCollected=false
  -> receipt remains point-in-time; Close does not re-probe
  -> no process supervisor, Adapter probe, multi-instance quorum or online rollout

P5A-F2C receipt audit and freshness gate
  -> MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS default 300, startup range 30..3600
  -> PostgreSQL persists verifiedAt/freshUntil and dynamically computes fresh
  -> GET configured-Site receipt list/detail under map.maintenance.read; no key/hash/probe secret leakage
  -> snapshot status is NOT_REQUIRED/RELOAD_REQUIRED/FRESH/EXPIRED
  -> only FRESH can close; EXPIRED returns 412 and requires a new verification key/probe
  -> verification replay returns the original expired receipt; successful Close replay remains recoverable
  -> adapter evidence remains EXTERNAL_REFERENCE, adapterAckCollected=false, onlineRolloutPerformed=false
```

## 下一步

详细优先级和接手步骤见 `docs/17-project-handoff-and-next-plan.md`。

- 在已验收的 V0.59 active-order vehicle alias 上补 idle vehicle pause/session、
  actor-aware receipt、control timeout/人工 retry API 和 Operations UI mutation。
  跨车辆重派前已发布旧车 command 的独立停止仍需产品化策略
- 补 adapter 在 navigation intent/state pending 期间进程重启后的 route/sequence 恢复、同一 intent 重放和 RMF execution 重新挂接 smoke；当前只验证 Kernel 与 broker/bridge 重启
- 把 Kernel 对 VDA5050 `errors[]` 返回的 retry/replan/reassign/manual 决策接回 EasyFullControl execution 生命周期；当前 adapter 不会把 error state 误报为完成，但 RMF command 仍可能等待后续恢复动作
- 在已实现的车辆 node 进度与 durable cancel fencing 基础上增加 edge、超时、重规划和两车冲突 smoke；继续补 broker 已接收但 PUBACK 响应丢失、PUBACK 后 `PUBLISHED` 落库前进程退出等精确 worker 故障窗口
- 将单层虚拟 lift lane 替换为真实多楼层 graph、lift supervisor 和 lift state
- 在已完成的 P5A-F2C 单 Map Service durable verification/audit/fresh Close gate 基础上，增加
  durable publication approval、系统内四眼 activation approval、Adapter machine ACK，
  再推进 SLAM 背景、任意版本 diff 及多实例地图 prepare/load/ACK/commit rollout；
  Konva 仅在 native SVG 出现经验证的瓶颈时再评估
- 启动长时间 Gazebo 两车运行，验证真实 pose 更新、故障注入和自动重派
- 增加 outbox `FAILED` 告警、积压/重试指标和受控 requeue 运维入口
- 为 Operations UI 增加 WebSocket 事件流和真实 incident API
- 补生产部署拓扑、凭据/TLS/RBAC、安全加固和多副本运行验证
