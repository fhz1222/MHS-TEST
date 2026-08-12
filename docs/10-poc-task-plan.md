# RMF + VDA5050 + Gazebo 最小 PoC 任务清单

## 1. PoC 目标

PoC 只验证最高风险链路，不做完整产品 UI。

实现语言约束：

- 正式实现优先使用 C++。
- Python 仅用于测试、脚本、dry-run fixture 和临时 PoC 辅助。
- 已有 Python 骨架不作为生产实现路径，后续核心服务应迁移/实现到 C++。

目标链路：

```text
创建搬运单
  -> kernel-service 接收并入库
  -> rmf-bridge 提交 RMF task
  -> RMF 分配仿真车辆
  -> Kernel 在聚合事务中生成并入队 VDA5050 order
  -> outbox worker 通过 MQTT 下发给 ROS 2/Gazebo 仿真车
  -> 仿真车执行 nodes/edges
  -> state 回传
  -> 订单完成
```

## 2. PoC 成功标准

- 2 台仿真车可接入。
- 1 张简单拓扑地图可编译为 RMF 和 VDA5050 映射。
- 可通过 HTTP 创建搬运单。
- RMF 可完成车辆分配。
- Gateway 可下发 VDA5050 3.0 order。
- 仿真车可执行路径并上报 state。
- 系统可识别 node reached、order completed。
- 可注入一次车辆掉线并自动恢复。
- 可注入一次任务失败并触发重派或转人工。

## 3. 任务拆分

### P0：工程骨架

| 编号 | 任务 | 验收 |
| --- | --- | --- |
| P0-01 | 创建 monorepo 或多仓库结构 | 服务目录清晰，可本地启动 |
| P0-02 | 创建 C++ 核心骨架 | CMake 可构建，C++ demo 可运行 |
| P0-03 | 定义 docker compose 开发环境 | PostgreSQL、MQTT、ROS 2/Gazebo profile、核心服务可启动 |
| P0-04 | 接入 PostgreSQL schema | `db/schema.sql` 可初始化数据库 |
| P0-05 | 接入 OpenAPI mock | 可根据 `openapi/openapi.yaml` 生成或启动 mock |
| P0-06 | 定义统一日志格式 | 所有服务输出 requestId、orderId、vehicleId |

### P1：地图最小链路

| 编号 | 任务 | 验收 |
| --- | --- | --- |
| P1-01 | 编写手工地图 JSON 格式 | 已完成：严格 `mhs.map/v1` 包含楼层、点、边、业务位置、停车点及显式双向 ID |
| P1-02 | 实现地图导入到数据库 | 已完成：事务导入 site/floors/map version/waypoints/有向 lanes/locations，源 SHA 支持幂等与冲突拒绝 |
| P1-03 | 实现 VDA5050 node/edge/Location 编译 | 已完成 compiler 0.2：输出显式业务 Location、nodeId/edgeId、RMF 名称和 mapId 映射 |
| P1-04 | 实现 RMF graph 编译与 runtime 加载 | 已完成：adapter 从严格 manifest bundle 取得 graph，并逐点/逐有向边核对 mapping |
| P1-05 | 实现 Gazebo 场景占位 | 已完成确定性 SDF world 产物与站点标记；真实导航地图仍待接入 |
| P1-06 | 地图版本发布和黄金回归 | 已完成 VALIDATED/PUBLISHED/ARCHIVED 生命周期、manifest SHA、五产物逐字节 golden，以及并发 CLI/目录污染 fencing 测试 |
| P1-07 | Runtime Map Activation V1 | 已完成：Site active/previous/generation 与 activation ledger、维护窗口 blocker、显式回滚、order/route fencing、CLI 预检/激活/解析；需要重启或清空负载后的受控滚动加载，不是在线 ACK 热切换 |
| P1-08 | P5A-F2A durable HTTP activation command | 已完成：独立 execute RBAC、window/target/ACTIVE/PUBLISHED/approval-reference/idempotency fencing、command/event/generation 原子提交与 exact replay；不 auto-close、不 reload/ACK，外部引用不是系统内四眼审批，CLI 仅为 break-glass |
| P1-09 | P5A-F2B controlled reload verification | 已完成：独立 verify RBAC、fixed single Map Service health/current live probe、command/current-generation durable receipt、exact offline replay 与 Close 防绕过；Adapter 仍是外部 evidence，不 auto-restart/ACK/online rollout |
| P1-10 | P5A-F2C runtime verification audit/freshness | 已完成：server-owned 30..3600 秒 lifetime、database-clock freshUntil/fresh、configured-Site receipt list/detail、snapshot 四态、expired Close 412 gate、expired verification replay 与新 key reverify；Adapter 仍无 system ACK/quorum/rollout |

### P2：kernel-service 最小链路

| 编号 | 任务 | 验收 |
| --- | --- | --- |
| P2-01 | 实现创建搬运单接口 | 返回 ACCEPTED |
| P2-02 | 实现订单状态机 | CREATED 到 COMPLETED 可流转 |
| P2-03 | 实现 task steps 生成 | MOVE、PICK、DROP 三类步骤 |
| P2-04 | 实现 RMF task 提交接口 | 创建订单后可调用 rmf-bridge |
| P2-05 | 实现订单事件记录 | order_events 可追踪状态变化 |

### P3：rmf-bridge 最小链路

| 编号 | 任务 | 验收 |
| --- | --- | --- |
| P3-00 | Open-RMF 真实 dispatcher + fleet adapter smoke | `make rmf-real-smoke` 使用官方 traffic schedule、dispatcher、EasyFullControl 和 TaskPlanner 完成 Task API、bid、award、fleet/robot 分配，回传完整 route plan，并通过 VDA5050 order/state 将逐节点进度闭合到 `N-DROP-01` |
| P3-01 | 启动 Open-RMF runtime | traffic schedule、dispatcher 和 fleet adapter 节点可运行 |
| P3-02 | 注册 2 台仿真车 | RMF 可看到 robot state |
| P3-03 | 实现 task submit bridge | kernel-service 可提交任务 |
| P3-04 | 实现 task awarded 回调 | 订单可获得 assignedVehicleId |
| P3-05 | 输出路径计划到 Gateway | 已完成：adapter 将每个 callback 作为 `RmfNavigationIntent` 提交 Kernel，携带 fragment/aggregate route、连续 sequence 和 routeComplete；Kernel 分配 update 并由 outbox worker 唯一发布 |

### P4：VDA5050 Gateway 最小链路

| 编号 | 任务 | 验收 |
| --- | --- | --- |
| P4-00 | Transactional outbox 可靠投递 | `make transactional-outbox-smoke` 验证 migration 可重复执行、聚合事务内入队、稳定 `messageId`、QoS 1/PUBACK、broker 故障重试、lease 回收、双 worker 互斥和回滚无泄漏；语义为 at-least-once |
| P4-01 | 连接 MQTT Broker | 可发布和订阅 topic |
| P4-02 | 实现车辆注册映射 | vehicleId 映射 manufacturer + serialNumber |
| P4-03 | 实现 order builder | 可生成 VDA5050 3.0 order |
| P4-04 | 实现 orderUpdateId 持久化 | 重启和 v1 -> v2 -> v1 重派后，同一 vdaOrderId 的 updateId 仍跨车辆单调递增 |
| P4-05 | 实现 state parser | 当前已解析 current-dispatch 字段（含 lastNodeId + lastNodeSequenceId）、errors 和逐 object `instantActionStates`；actionId 必需、actionType 可选，历史 action state 不会吞掉新订单进度；位置/电量等 UI 字段继续扩展 |
| P4-06 | 实现 pause/resume/cancel instantActions | 已完成：cancel 使用 VDA5050 v3 `actions`/`NONE`/orderId 参数并形成真实 RMF stop 闭环；V0.58 order route `START_PAUSE/STOP_PAUSE` 覆盖 required key/reason、exact `startPause/stopPause + paused` ACK、多 cycle snapshot restore 和 GET receipt，真实 PostgreSQL/EMQX 与完整 RMF smoke 已通过；V0.59 增加只解析车辆当前 active order 的 durable vehicle workflow alias，并以 `requestScope` 区分入口 |
| P4-07 | 统一 VDA5050 发布所有权 | 已完成：真实 RMF adapter 无 order publisher；`make rmf-real-smoke` 以 Kernel outbox + EMQX 验证连续 `1..N` update 和 fragment 执行 |
| P4-08 | 渐进路线与 state fencing | 已完成：aggregate route/`rmf_route_complete` 持久化，fragment payload 独立入队；只有当前车辆、当前 order/update 和 aggregate route `(nodeId, sequenceId)` 精确匹配的 state 可推进订单，重复 ID 的回环/折返合法 |

### P5：ROS 2/Gazebo 仿真车

| 编号 | 任务 | 验收 |
| --- | --- | --- |
| P5-00 | C++ 仿真车适配边界 | 无 ROS 2/Gazebo 依赖也可编译，能从 VDA5050 order 生成 state 与 pose tick |
| P5-00A | ROS 2/Gazebo Docker profile | 可像 EMQX 一样通过 `make sim-up` 启动仿真容器 |
| P5-00A-1 | ROS 2/Gazebo 仿真镜像 | `make sim-image-build` 可构建包含 ros_gz、colcon、Paho MQTT C++ 的本地镜像 |
| P5-00B | ROS 2 mock vehicle package skeleton | `make sim-build` 可在仿真容器内构建 `amr_mock_vehicle` |
| P5-00C | Gazebo 最小 world/model | `make sim-run-gazebo-world` 可加载简单场景和两台 AMR 模型 |
| P5-00D | ROS 2 pose 到 Gazebo model pose 桥接 | `make sim-run-mock-vehicle-gazebo` 可启动 mock vehicle、ros_gz bridge 和 set-pose 节点 |
| P5-00E | ROS 2 VDA5050 MQTT bridge | `make sim-run-mock-vehicle-mqtt-gazebo` 可桥接 EMQX order/state topic 与 ROS 2 mock vehicle |
| P5-00F | 两车仿真 MQTT smoke 入口 | `make cpp-demo-sim-mqtt-loop` 验证内存闭环；`make mqtt-real-smoke` 验证 EMQX + Paho 真实收发；`make sim-docker-smoke` 验证 ROS 2 package build 和两车 launch |
| P5-01 | 创建简单 Gazebo 机器人模型 | 机器人可在场景中移动 |
| P5-02 | 实现 VDA5050 MQTT client | 可接收 order，发布 state |
| P5-03 | 实现 node/edge 执行器 | 按节点顺序移动 |
| P5-04 | 实现 actionStates mock | PICK、DROP、WAIT 可模拟完成 |
| P5-05 | 实现电量模拟 | state 中可看到电量变化 |

### P6：异常恢复验证

| 编号 | 任务 | 验收 |
| --- | --- | --- |
| P6-01 | 实现车辆掉线检测 | `VehicleHeartbeatPolicy` 3 秒 UNSTABLE，10 秒 OFFLINE；VDA5050 connection offline 和 heartbeat-timeout 内部接口可触发 Kernel 离线流程 |
| P6-02 | 实现重连对账 | `ReconnectAssessment` 校验 orderId、orderUpdateId、lastNodeId + lastNodeSequenceId、route 车辆身份和 errors |
| P6-03 | 实现 AUTO_RESUME | 离线/不稳定车辆收到可信 VDA5050 state 后自动恢复为 ASSIGNED/EXECUTING |
| P6-04 | 实现任务失败注入 | VDA5050 state `errors[].errorType=PICK_FAILED` 可触发 `RETRY_SAME_VEHICLE`，订单进入 `RECOVERING` |
| P6-05 | 实现重派或人工流程 | 未载货时可自动选择备用车；事务只 `SUPERSEDED` history 完整、从未尝试、attempt_count=0 且无 last_error 的旧车 PENDING/FAILED ORDER，IN_FLIGHT、有尝试/错误证据或 assigned dispatch 缺少 ORDER history 时按交付不确定拒绝；已 PUBLISHED 命令另走 cancel/state 对账。无备用车、已载货或状态不可信时转 `MANUAL_REQUIRED` |
| P6-06 | 验证 MQTT 自动重派闭环 | `make cpp-demo-sim-mqtt-reassign-loop` 可模拟主车 `VEHICLE_ERROR`，Gateway 发布重派 order 到 `sim_amr_002`，二号车完成订单 |

### P7：最小监控

| 编号 | 任务 | 验收 |
| --- | --- | --- |
| P7-00 | Operations 最小监控 | `make operations-ui-smoke` 验证页面、Kernel 代理、车辆和订单真实 API |
| P7-01 | 实现车辆列表接口 | 可查看车辆位置和状态 |
| P7-02 | 实现订单查询接口 | 可查看订单进度 |
| P7-03 | 实现简单 WebSocket 状态推送 | 车辆状态可实时刷新 |
| P7-04 | 实现告警列表 | 可查看 incident |

## 3.1 当前未完成范围

- V0.59 order route 与 active-order vehicle alias 已通过真实 PostgreSQL/EMQX/RMF
  验收；idle vehicle session、actor-aware receipt、
  控制超时和人工 retry API 继续后移。
  跨车辆重派前已发布旧车命令的独立停止策略仍待产品化。
- durable `clearInstantActions`、车端历史 `instantActionStates` 容量上限与清理/告警策略。
- PUBACK/落库窗口等精确故障注入，以及 outbox backlog、retry、lease、`FAILED` 的监控告警和运维入口。
- 生产部署的 TLS、凭据、RBAC、网络隔离、多副本和升级回滚安全。
- 多车交通冲突、真实多楼层 lift/door 集成、多实例地图 prepare/load/ACK 在线
  rollout，以及 Map Studio 系统内四眼
  activation approval 和 durable publication approval/audit。P5A-E strict candidate/ACTIVE
  impact/confirmed catalog publish、维护窗口 Runtime Map Activation V1、P5A-C source-first
  结构化/图形化编辑、P5A-D1 immutable DRAFT Save/catalog/reopen、P5A-D2 atomic compile
  -> `VALIDATED`、P5A-F2A approval-referenced durable HTTP execution、P5A-F2B 单
  Map Service durable verification 与 P5A-F2C audit/fresh Close gate 已完成；F2C 不 auto-restart、不验证
  Adapter/ACK/online rollout，CLI 仍为 break-glass。

## 4. 建议时间盒

| 周期 | 目标 |
| --- | --- |
| 第 1 周 | P0、P1 |
| 第 2 周 | P2、P4 |
| 第 3 周 | P3、P5 |
| 第 4 周 | P6、P7、PoC 总验收 |

如果 RMF 与 Gateway 语义转换遇到阻塞，应优先缩小为固定路径执行，先打通 VDA5050 order/state 闭环，再恢复 RMF task 分配。

## 5. PoC 风险清单

| 风险 | 处理 |
| --- | --- |
| RMF task 到 VDA5050 order 语义不一致 | 先只支持 MOVE/PICK/DROP，复杂动作系统侧处理 |
| Gazebo 仿真车运动控制耗时过长 | 先做 kinematic mock，不追求真实导航 |
| VDA5050 3.0 车端实现差异 | Gateway action 名称和字段映射配置化 |
| 分段路径释放复杂 | MVP 使用固定 lookahead 节点数 |
| 掉线恢复状态不可信 | 自动恢复失败立即转 MANUAL_REQUIRED |
| broker ACK 被误当成车辆执行 | `PUBLISHED` 只表示 PUBACK；车辆进度和完成必须由 VDA5050 state 确认 |
| worker 在 PUBACK 后、状态落库前崩溃导致重发 | 保持 at-least-once，并要求车辆按 order identity 幂等处理 |
