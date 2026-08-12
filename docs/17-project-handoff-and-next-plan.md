# 项目总控与接手计划

本文面向新加入同事或准备继续开发的人，用来快速判断项目在哪、能跑什么、下一步做什么。详细需求、架构和接口仍以各专项文档为准。

## 1. 当前结论

当前项目处于 C++ PoC V0.60 阶段。P5A-F2C runtime verification audit/freshness 已完成；
order route 与 active-order vehicle alias durable pause/resume 也已完成：HTTP、持久化 command/outbox、VDA5050 ACK reducer 和只读 UI
状态形成同一契约，并已通过真实 PostgreSQL/EMQX 与完整 Open-RMF 联合验收。vehicle
alias 只解析 vehicle 当前非终态 order，不建立独立车辆 session。

已经完成的是核心链路和高风险恢复能力的技术验证：

- C++ Kernel 基础框架、HTTP service、repository 边界。
- VDA5050 3.0 order/state/connection 的基础解析和下发。
- 内存 repository、PostgreSQL repository 边界、libpq 可选执行器。
- RMF bridge 抽象、内存 RMF client、RMF route plan 到 VDA5050 nodes/edges 转换。
- 真实 Open-RMF Task API、traffic schedule 和 EasyFullControl fleet adapter：官方 TaskPlanner 已完成 queued、竞标、award 和 `DISPATCHED`，输出 `sim_fleet/sim_amr_001` 分配结果。
- 真实 RMF route plan 边界：navigation destination 经同图 planner 投影为 waypoint/lane JSON，smoke 已验证 `PARK-01 -> PICK-01 -> LIFT-F1 -> LIFT-F2 -> DROP-01`。
- RMF/VDA5050 ROS 2 执行闭环：EasyFullControl navigation 只提交 fragment/aggregate intent；Kernel 分配连续 `orderUpdateId=1..N`，outbox worker 经 EMQX 唯一发布，mock vehicle 逐节点回传 canonical state，adapter 在 Kernel 接受 state 后更新 RMF robot/activity 并在 `N-DROP-01` 完成。测试不依赖固定 callback 数量。
- Kernel 异步 RMF 闭环：ROS client 从独立服务 `/dispatch` 获取准确 request id/官方 Task API JSON；EasyFullControl adapter 对每个 navigation callback 调用 `/navigation-intents`，并把车辆 state 先经 HTTP 交给 Kernel，再完成 RMF activity。
- 独立 Kernel/RMF HTTP 边界：`POST /internal/v1/rmf/transport-orders/{orderId}/dispatch` 开始派单，`POST .../navigation-intents` 提交渐进路径，`POST .../submission` 保留完整 submission/兼容边界，`GET .../dispatch` 回读已持久化 task/plan/aggregate route。
- 独立 Kernel + PostgreSQL + EMQX 真实 RMF smoke：`make rmf-real-smoke` 已把官方 dispatcher、EasyFullControl、transactional outbox worker、EMQX、ROS MQTT bridge、mock vehicle 和独立 `amr_kernel_service` 串成真实闭环，并验证 Kernel 重启恢复。
- 跨进程唯一公共 ID 与车辆恢复：订单/step/action id 不再在服务重启后从 1 重用，RMF route segment 使用跨进程唯一的业务订单 id 而非可重复的 dispatcher plan id；Kernel 启动不会覆盖数据库中已有 demo 车辆状态。
- RMF navigation intent 原子性与幂等：PostgreSQL 在事务内锁定订单/车辆，保存 order、vehicle、steps、aggregate route、`rmf_route_complete`、fragment outbox command 和 `RMF_NAVIGATION_INTENT` receipt；exact replay 跨 Kernel 重启复用 update/message，同 `intentId` 改 payload、sequence 非连续或 aggregate route 非严格追加返回 `409`。
- PostgreSQL transactional VDA5050 outbox：Kernel 将 immutable command 与上述聚合写入同一事务，receipt 返回稳定 `messageId` 和当前 `deliveryPhase`；相同去重键重放同一行，冲突 payload 会失败。
- C++ outbox worker 与可靠性边界：lease、claim token、`SKIP LOCKED`、同车顺序/跨车并行、QoS 1/PUBACK、退避重试、`FAILED` 和 requeue 已实现；语义明确为 at-least-once，`PUBLISHED` 不代表车辆执行。
- 安全重派 outbox guard：同事务只 supersede 同订单旧车 history 完整、从未尝试、`attempt_count=0` 且无 `last_error` 的 `PENDING/FAILED` ORDER；`IN_FLIGHT`、任何曾尝试/保留错误证据的 `PENDING/FAILED` ORDER，或 assigned dispatch 缺少 ORDER history 都按交付不确定拒绝重派，requeue 不擦除错误证据。新 update ID 按 vdaOrderId 跨车辆单调，已 `PUBLISHED` 的旧车 command 不会自动取消。
- Durable cancel 控制闭环：公开请求原子保存 `CANCEL_REQUESTED`、稳定
  ControlCommand 和 `INSTANT_ACTION` outbox row；重试/Kernel 重启复用同一
  header/action/message/payload；VDA5050 v3 wire 使用 `actions`、`NONE` 和目标
  orderId 参数。ACK 以 ControlCommand 的最新已发布 ORDER snapshot 和精确
  actionId 为 fence，actionType 可省略；只有匹配 `FINISHED` 才解除订单占用，
  `FAILED` 保持占用并进入 `MANUAL_REQUIRED`。FINISHED 不证明卸载，loaded/errors
  车辆仍进入 `MANUAL_REQUIRED`。只有 history 完整且无投递尝试/错误证据的
  ORDER 可安全本地取消；本地取消也保留 loaded，载货车辆进入
  `MANUAL_REQUIRED`。assigned dispatch 缺少 ORDER history 和其他交付不确定状态
  均返回 `409`。
- Durable order pause/resume：required key/reason、`START_PAUSE/STOP_PAUSE`、
  `PAUSE_REQUESTED/RESUME_REQUESTED`、三轴 receipt、multiple cycles、snapshot restore、
  exact `startPause/stopPause + paused` ACK 和 cancel-wins 已落地。真实
  `transactional-outbox-smoke` 报告 `unattemptedPauseCancelVerified=true`；完整
  `rmf-real-smoke` 报告 `durableRmfPauseResumeVerified=true`、十个 pause-hold samples、
  同 task/plan 恢复完成且未发布 RMF cancel。
- 真实 RMF running-task cancel：Task API client 向官方 TaskManager 发送稳定
  `cancel_task_request`，EasyFullControl stop 后 adapter 仍转发车辆 cancel ACK，
  mock/bridge 覆盖 MQTT `instantActions`，取消路径不调用 navigation `finished()`。
- 真实 PostgreSQL + EMQX 专项 smoke：`make transactional-outbox-smoke` 使用临时数据库验证可重复 migration、事务内 enqueue、broker 中断恢复、lease 回收、双 worker 互斥、安全重派 supersede/跨车单调 updateId、FAILED/requeue 交付不确定 guard、cancel ACK settlement/同车队列解阻、终态 replay 和回滚无 outbox 泄漏；`make rmf-real-smoke` 另验证真实 RMF fragment 与 running-task cancel 的联合投递。
- Sequence-aware current-dispatch state fencing：manufacturer/serial、assigned vehicle、VDA order、精确当前 update 和 aggregate route `(lastNodeId, lastNodeSequenceId)` 必须全部匹配；旧/未来 update、旧车、未知 pair 或同 nodeId 错 sequence 不改变状态，非最终 route fragment 末点只进入 `WAITING_RMF_NAVIGATION`。重复 nodeId/edgeId 的回环与折返合法，由 sequenceId 区分。
- 文件 outbox 原子物化和提交后补偿：临时文件 + flush/close + atomic rename 避免半文件；数据库已提交但 publisher 失败时，新 Kernel 实例可通过相同 submission receipt 重建文件。
- 真实失败回滚验证：`make kernel-service-postgres-smoke` 会在最后一条 edge 写入时触发真实 SQL 约束失败，HTTP/SQL 共同确认无部分状态和 outbox 泄漏，再用修正路线完成同一订单；新版 `rmf-real-smoke` 聚焦真实 RMF/outbox/EMQX 执行链路。
- MockVehicleRuntime 和 ROS 2/Gazebo adapter 边界。
- 车辆掉线恢复、重连对账、任务失败分类、自动重派。
- 本机无 Docker 的 MQTT 仿真闭环。
- 两车 MQTT 自动重派闭环：`sim_amr_001` 故障后重派到 `sim_amr_002` 并完成订单。
- ROS 2/Gazebo Docker profile、两车 launch；Docker smoke 已在 ROS Jazzy/Gazebo 镜像内通过。
- EMQX + Paho MQTT C++ 真实 order/state 闭环，订单最终进入 `COMPLETED`。
- Operations UI 最小监控：真实车辆/订单 API 轮询、恢复告警、离线和重试状态。
- Operations UI 联调 smoke：真实 C++ Kernel、Vite 页面及其 API 代理已通过验证。
- 地图编译与目录链路：严格 `mhs.map/v1`、compiler 0.2 显式 Location mapping、确定性 RMF/VDA5050/UI/Gazebo/manifest 五产物、PostgreSQL 事务导入和 DRAFT -> VALIDATED -> PUBLISHED -> ARCHIVED 生命周期已完成；golden 与真实数据库 smoke 已落地。
- Runtime Map Activation V1：strict bundle loader 核对 manifest SHA、固定目录和跨产物语义；PostgreSQL 保存 Site active/previous/generation 与 ACTIVATE/ROLLBACK ledger，非终态订单、`PENDING/IN_FLIGHT/FAILED` outbox 和 `STARTING/RUNNING` simulation 会阻断切换。
- Runtime 执行 mapping/fencing：订单创建时钉住 active version/generation，RMF request 使用该版本的显式 waypoint；adapter 启动时要求 manifest 路径、数据库 active manifest SHA 和 generation 三锚点，重算原始 manifest SHA 后加载 graph/mapping，逐点逐边核对并查表生成 VDA identity 和 mapId，不再拼接 `N-`/`E-`；Kernel/route repository 拒绝跨 manifest/generation 数据。
- Map Studio P5A 只读基础版：独立 C++ map service 从 PostgreSQL active
  runtime 严格加载 `ui-map` 并返回 manifest/generation identity；Web UI 完成
  identity 校验、楼层切换、跨层 portal 以及 waypoint/source lane/Location
  选中详情。
- Map Studio P5A-B 严格本地草稿工作台：只从本地文件或粘贴获取原始
  `mhs.map/v1`，把未解析字节交给 C++ compiler 0.2 权威校验，展示稳定 JSON
  Pointer issue 和有效 source preview，并只对当前有效 revision 导出服务端返回的
  canonical source；浏览器以 Web Crypto 或私网 HTTP fallback 重算 SHA-256
  identity，文件导入拒绝非法 UTF-8 并防止旧异步读取覆盖新编辑。Source preview
  使用独立逐楼层源坐标模型，不冒充 compiler `mhs.ui-map/v1` 投影产物。
  Compiler 的 JSON/集合/properties/issue/canonical 上限和 HTTP 绝对读写 deadline
  会对复杂输入及慢连接 fail closed。该工作台不持久化、不写 artifact、不执行
  compile/import/publish/activate，也不从 `mhs.ui-map/v1` 逆推源模型。
- Map Studio P5A-C 本地结构化/图形化编辑：只有当前 revision 的服务端
  `canonicalSource` 通过浏览器 SHA-256 复核后才能打开 session。lossless token
  parser 原样保留 opaque `properties`；Floor、Waypoint、Lane、Location 使用内部
  `editorId` 引用，并支持 metadata/四类实体 CRUD、引用删除保护和 50 步 undo/redo。
  完全独立于 ACTIVE browser 的 native SVG 画布支持 waypoint pointer drag/空白新增、
  两点 Lane 连线、跨楼层 portal/精确新增和对象预算；首版未使用 Konva。任何修改都
  清除旧 validation/source SHA/preview/export，invalid revalidation 保留 session，
  valid 且重新哈希一致才用新 canonical rebase。ACTIVE 组件始终只读。
- Map Studio P5A-D1 immutable DRAFT：独立 `amr_map_authoring_service` 以
  configured Site 运行，只接受重新经过权威 parser 且 header 与 server canonical
  SHA 一致的 source。它原子保存 exact `source_canonical`、JSONB payload、规范化
  topology 和 `DRAFT`，同 Site/version exact replay 幂等，不同 source identity
  永不覆盖。legacy NULL source 只允许 original exact replay 安全回填，不从 JSONB
  或 `ui-map` 重建。前端已提供 Save、Site-scoped catalog 和 exact-source reopen；
  reopen 会核对 catalog/response identity、浏览器重算 UTF-8 bytes SHA，并重新权威
  校验。Save/reopen 的 revision/request fencing 可阻止旧响应覆盖后续编辑。
- Map Studio P5A-D2 persisted compile：前端只对 `DRAFT + sourceAvailable` row
  开放显式 Compile，并发送无 body、SHA-fenced POST。服务只读数据库 exact canonical
  source，以固定默认 compiler options 在所有实例共享的绝对 artifact root 下按
  UUID/compiler-token/source-SHA 原子生成五产物；随后短事务保存 identity 并转换为
  `VALIDATED`。失败保持可重试 DRAFT，exact advanced replay 不降级状态，catalog 和
  receipt 只暴露 compiler/manifest identity，不泄露绝对 URI。
- Map Studio P5A-E candidate review/publish：authoring service 以 source/manifest
  双 SHA 暴露 strict candidate `ui-map` 与 ACTIVE-only deterministic impact；review
  同时返回 current PUBLISHED identity、完整 summary/total、最多 256 条变化和绑定未
  截断内容的 `impactSha256`。前端显示 compiled topology 与三方 identity，只对同一
  VALIDATED review 提供 version+dialog 双确认。Publish body 只携带 impact、nullable
  ACTIVE+generation、nullable PUBLISHED 三个 fence；repository CAS 原子归档旧
  PUBLISHED 并推进 candidate，exact PUBLISHED replay 幂等。
- P5A-E 与 runtime 隔离：publish receipt 固定 `runtimeChanged=false` 并回显当前
  ACTIVE；不修改 pointer/generation/activation ledger、不执行 activation blockers、
  不 reload runtime。Publish 后旧 ACTIVE 即使 catalog status=ARCHIVED 仍服务原
  generation。direct listener 尚无 durable publication ledger 或内建 RBAC。
- P5A-F1 maintenance foundation：独立 port-8086 control service 以 strict opaque
  Bearer SHA-256 principal 执行 `map.maintenance.read/operate`；durable OPEN window
  原子暂停新订单和 simulation admission，Close 以 exact nullable ACTIVE generation
  fence 恢复。maintenance/readiness 与 activation event history 不泄露 artifact URI，
  固定声明需要 runtime reload 且未做 online rollout；F1 的 Open/Close 本身没有
  Activate/rollback/execute 副作用，ACTIVE pointer/generation/catalog/ledger 均不改变。
  独立 CLI 的
  ACTIVATE/ROLLBACK repository transaction（含 exact replay）强制锁定同 Site OPEN
  window，并以 table -> Site lock order 避免 admission trigger 反向锁序。
- P5A-F2A approval-referenced durable HTTP execution：新增 window-scoped
  `activation-commands` POST 与独立 `map.activation.execute` permission。strict command
  绑定 exact target、ACTIVE/PUBLISHED CAS、authenticated actor、外部审批引用、reason、
  window 和 idempotency identity；command/event/catalog/runtime generation 原子提交，
  exact replay 不重复切换。成功仍保持 window OPEN/admission paused，并明确要求 reload、
  未做 online rollout。外部 reference 不是系统内四眼审批；CLI 仍为另行限制的 break-glass。
- P5A-F2B single-instance controlled reload verification：新增独立
  `map.runtime.verify` command，对 server-configured 单一 Map Service 做 strict
  health/current live probe，成功后以事务重检 OPEN window、exact command 和 current
  ACTIVE generation，再持久化 immutable receipt。verification exact replay 跳过网络；
  Close 对有 HTTP command 的 window 强制绑定 latest/current receipt。Adapter 仍只有外部
  evidence reference，不是 machine ACK；没有 auto-restart 或 online rollout。
- P5A-F2C runtime verification audit/freshness：receipt 保存 server-owned
  `freshness_max_age_seconds/fresh_until`，PostgreSQL clock 动态计算 fresh；新增
  configured-Site newest-first list/exact detail，missing/cross-Site 统一 404 且不泄漏
  key/hash/probe secrets。snapshot 明确 `NOT_REQUIRED/RELOAD_REQUIRED/FRESH/EXPIRED`，只有
  FRESH 可 Close；EXPIRED 以 412 保持 window OPEN，并要求新 key/live probe。verification
  exact replay 返回旧 deadline 且不续期，successful Close replay 仍优先恢复原结果。

还没有完成的是产品化闭环：

- idle vehicle pause/session、actor-aware receipt、control timeout/人工 retry 和
  Operations UI mutation 仍未产品化；跨车辆重派场景中已发布旧车 order 的独立停止
  策略也仍需产品化。active-order vehicle alias 已在 V0.59 验收。
- durable `clearInstantActions`、车端历史 action state 容量上限、清理和告警策略。
- 精确 worker crash window 故障注入；Outbox `FAILED`/积压/重试/lease 指标、告警和受控 requeue API。
- 两车 traffic conflict、negotiation、重规划和取消/超时验证。
- Map Studio 已完成只读 artifact 消费、P5A-C source-first 编辑、P5A-D1 immutable
  DRAFT Save/catalog/exact-source reopen、P5A-D2 compile 到 `VALIDATED`，以及 P5A-E
  strict candidate/ACTIVE impact/confirmed catalog publish、P5A-F1 durable
  window/admission/readiness/history、P5A-F2A approval-referenced durable HTTP execute，
  以及 P5A-F2B 单 Map Service live probe/durable verification 与 P5A-F2C audit/fresh
  Close gate。durable
  publication approval、系统内四眼 activation approval/audit、Adapter machine ACK、
  SLAM 背景、任意版本 diff 和在线协同尚未完成。
- 多实例地图 prepare/load/ACK/commit 与无停机 rollout；V1 只支持清空负载后的
  ACTIVATE/ROLLBACK 加 adapter 重启/受控滚动加载。
- 生产部署安全：TLS、凭据/RBAC、网络隔离、多副本、备份恢复和升级回滚。
- Operations UI WebSocket 实时推送、incident API 和控制操作。
- 电梯、门、PLC、输送线、立库、机械臂等设备 Adapter。
- 100 台车高密度调度增强和压测。

## 2. 文档阅读顺序

新同事建议按这个顺序读：

| 顺序 | 文档 | 用途 |
| --- | --- | --- |
| 1 | `docs/17-project-handoff-and-next-plan.md` | 当前总控、接手入口、下一步 |
| 2 | `docs/14-project-status.md` | 已完成清单、当前阶段、验证命令 |
| 3 | `docs/10-poc-task-plan.md` | PoC 任务拆分和验收口径 |
| 4 | `docs/01-functional-requirements.md` | 业务需求边界 |
| 5 | `docs/04-implementation-roadmap.md` | 技术验证、MVP、试点、百车增强路线 |
| 6 | `docs/05-vda5050-gateway-design.md` | VDA5050 Gateway 设计 |
| 7 | `docs/06-open-rmf-integration-design.md` | Open-RMF 集成边界 |
| 8 | `docs/07-simulation-design.md` | ROS 2/Gazebo 仿真方案 |
| 9 | `docs/08-recovery-state-machines.md` | 掉线恢复和任务失败恢复状态机 |
| 10 | `docs/16-simulation-mqtt-smoke-test.md` | 仿真 MQTT smoke 运行说明 |
| 11 | `docs/19-vda5050-transactional-outbox.md` | durable enqueue、worker、migration 和 delivery 语义 |
| 12 | `docs/18-open-rmf-task-api-smoke-test.md` | 真实 Open-RMF Task API smoke 运行说明 |
| 13 | `docs/21-map-compiler.md` | 地图源契约、编译产物、版本生命周期和运行边界 |
| 14 | `docs/22-runtime-map-activation.md` | 严格 bundle、维护窗口激活/回滚、generation fencing 与操作步骤 |
| 15 | `docs/23-durable-pause-resume-control.md` | V0.59 order + active-order vehicle alias 契约、ACK、replay、恢复和 deferred 边界 |

## 3. 当前可运行命令

不需要 Docker 的本机验证：

```bash
make check
make cpp-test
make kernel-service-smoke
make cpp-demo-sim-mqtt-loop
make cpp-demo-sim-mqtt-reassign-loop
make frontend-check
make map-validate
make map-compile
make map-cli-smoke
```

需要 Docker 的验证：

```bash
make emqx-up
make sim-image-build
make sim-docker-smoke
make mqtt-real-smoke
make rmf-real-smoke
make operations-ui-smoke
make postgres-up
make postgres-migrate
make kernel-service-postgres-smoke
make transactional-outbox-smoke
make map-postgres-smoke
make frontend-test
make frontend-build
```

`make frontend-test` 和 `make frontend-build` 固定在 Node 22 容器内执行；直接进入 `apps/operations-ui` 运行 npm 命令时，宿主机 Node.js 需为 `^20.19.0` 或 `>=22.12.0`。Docker smoke 会为 EMQX 选择未占用的宿主机端口，不会停止已有同名之外的业务容器。

## 4. 下一步优先级

建议按下面顺序推进，避免 UI、RMF、仿真、数据库同时发散。

| 优先级 | 状态 | 工作项 | 目标 | 验收 |
| --- | --- | --- | --- | --- |
| P1 | 已完成 | 真实 Docker 仿真 smoke | 确认 EMQX、ROS 2/Gazebo 容器和两车 launch 能跑 | `make sim-image-build`、`make sim-docker-smoke` 已通过 |
| P2 | 已完成 | 真实 MQTT smoke | 用 EMQX + Paho MQTT C++ 做端到端收发 | order 发布、state 接收、订单完成已通过 |
| P3 | 已完成（最小版） | Operations 最小监控 | 展示车辆、订单和恢复状态 | 生产构建和 `make operations-ui-smoke` 已通过 |
| P4 | 已完成（单车最小版） | 真实 Open-RMF adapter | EasyFullControl/TaskPlanner 完成竞标分配并输出路线 | `make rmf-real-smoke` 返回 fleet/robot 和五个 waypoint、四条 lane |
| P5 | 已完成（维护窗口 V1） | 地图编译与 runtime 激活 | 严格拓扑编译，并让 RMF/VDA5050/Kernel 使用同一 manifest generation | `make map-postgres-smoke` 覆盖发布、激活、blocker、回滚；`make rmf-real-smoke` 覆盖 adapter mapping/order-route fencing；不包含在线实例 ACK |
| P5A | 进行中（P5A-F2C 已完成） | Map Studio / runtime control | 已完成 active runtime 只读、source-first editing、immutable DRAFT、compile、candidate impact/publish、durable maintenance、approval-referenced HTTP ACTIVATE/ROLLBACK，以及单 Map Service durable reload verification/audit/fresh Close gate | `make cpp-test`、地图 PostgreSQL smokes、frontend checks 和 Operations UI smoke；F2C 仅给一个 fixed Map Service receipt 配置有界 freshness，并保存 Adapter 外部 evidence，不代表系统内四眼 approval、Adapter ACK 或多实例 rollout |
| P6 | 已完成（单车执行与取消技术闭环） | RMF 执行闭环 | 将异步 Kernel/RMF/VDA5050 链路产品化 | navigation intent、Kernel update 分配、aggregate/fragment 分离、唯一 outbox publisher、EMQX state fencing 和 durable running-task cancel 已验证；产品化仍需精确故障注入、监控、超时/重规划 |
| P6A | 已完成（V0.58） | order-only durable pause/resume | 持久化控制 intent，以精确 VDA5050 ACK 和 `paused` 事实完成暂停/恢复，并支持多 cycle、snapshot 恢复和 cancel-wins | C++ 覆盖 multiple cycle；`make transactional-outbox-smoke` 与完整 `make rmf-real-smoke` 已通过，后者保持同 task/plan、十个 pause-hold samples 且恢复后完成 |
| P6B | 已完成（V0.59） | active-order vehicle pause/resume alias | vehicleId 只解析当前双向 owned 非终态 order，复用 P6A command/outbox/ACK；`requestScope=VEHICLE`，跨换单 replay 原 order | C++/HTTP/PG replay 与真实 transactional/RMF smoke 已通过；PG/EMQX 报告 `vehicleScopedReplayAfterReassignmentVerified=true`，真实 RMF 报告 `activeOrderVehicleScopedPauseResumeVerified=true`，保持同 task/plan 暂停十个 sample、恢复并完成；idle vehicle session 不在范围 |
| P7 | 待开始 | 设备 Adapter 预留实现 | 电梯、门、PLC 等先接入统一设备动作接口 | WAIT/OPEN_DOOR/CALL_LIFT 等动作有 mock adapter |

## 5. 工作分工建议

| 方向 | 推荐负责人背景 | 起步文件 |
| --- | --- | --- |
| C++ Kernel / 恢复 | C++ 服务端、状态机经验 | `cpp/include/amr/kernel.hpp`、`cpp/src/kernel.cpp`、`cpp/src/recovery.cpp` |
| VDA5050 / MQTT | C++、MQTT、车端协议经验 | `cpp/include/amr/vda5050_outbox.hpp`、`cpp/src/vda5050_outbox.cpp`、`cpp/src/vda5050_mqtt_gateway.cpp` |
| ROS 2/Gazebo | ROS 2、Gazebo、仿真经验 | `simulation/ros2_ws/src/amr_mock_vehicle`、`cpp/src/ros2_gazebo_mock_vehicle_adapter.cpp` |
| RMF 集成 | ROS 2、Open-RMF、调度算法经验 | `cpp/include/amr/rmf_bridge.hpp`、`cpp/src/rmf_bridge.cpp` |
| 数据库 | PostgreSQL、业务建模经验 | `db/schema.sql`、`cpp/src/postgres_repository.cpp` |
| Operations UI | Web 前端、实时看板经验 | `apps/operations-ui`、`docs/13-frontend-architecture.md`；V0.59 仍只读识别 requested 状态，不提供 pause/resume mutation |
| 地图编辑/运行时 | 前端图编辑、地图模型与运维经验 | `docs/21-map-compiler.md`、`docs/22-runtime-map-activation.md`、`cpp/include/amr/map_compiler.hpp` |

## 6. 当前阻塞和注意事项

- 宿主机当前 C++ build 没有安装 Paho MQTT C++，因此仍编译 unavailable stub；`make mqtt-real-smoke` 已在带 Paho 的仿真镜像内验证真实 MQTT。
- Docker 用户组权限可能需要重新登录生效；当前会话可用 `sg docker -c 'make <target>'` 执行 Docker smoke。
- 项目镜像已包含 Jazzy Open-RMF task/fleet/traffic runtime；真实链路已证明 EasyFullControl/TaskPlanner 竞标、fleet/robot 分配、渐进 route intent、Kernel transactional outbox 唯一发布、EMQX order/state、ROS HTTP handoff、PostgreSQL 持久化与重启回读。file publisher 仅保留为独立 fixture。
- Outbox worker 提供 at-least-once；PUBACK 后、`PUBLISHED` 落库前的进程故障会导致相同 identity 重发。消费者必须幂等，车辆执行以 state 为准。
- 调整 worker timeout 时必须保持 lease 严格大于 connect + publish timeout + margin；不满足时 worker 会拒绝启动。常驻进程会重试 transient iteration/数据库断连，但一次性 `--once/--drain` 的失败仍应由调用方处理。
- VDA5050 serialNumber 可包含连字符，ROS 2 topic 不允许连字符；当前 MQTT/payload 保留 `sim-001`，ROS topic 映射为 `/vda5050/v3/demo/sim_001/...`。
- 当前 RMF smoke graph 为单个 `mvp_simple` map，用限速虚拟 lane 表示 `LIFT-F1 -> LIFT-F2`；真实 lift session、多楼层 building map 和 lift supervisor 尚未接入。
- 当前 route plan 是空间路径，不含 RMF itinerary 时间、traffic dependency 和 negotiation 结果；两车时序不能以该 JSON 单独判断。
- Python 只用于测试、脚本、dry-run fixture 和临时辅助，不作为核心服务正式实现语言。
- V0.59 Operations UI 仍只提供 `PAUSE_REQUESTED`/`RESUME_REQUESTED` 的只读可观测性；
  在权限、冲突恢复和 command receipt 操作流产品化前不增加 pause/resume 按钮。
- Runtime 已消费严格 manifest 并支持维护窗口激活/显式回滚；这不等于数据库指针
  变化后进程自动热加载。Map Studio 已消费 active `ui-map`，并提供与 runtime
  隔离的 P5A-C source-first lossless 结构化/native SVG 图编辑、P5A-D1 immutable
  DRAFT persistence、P5A-D2 exact-source compile -> `VALIDATED` 和 P5A-E strict
  candidate/impact/catalog publish；只允许当前
  browser-rehashed server canonical 保存，reopen exact bytes 后仍须重算 SHA 并重新
  权威校验。Compile 使用共享绝对 mount 和固定配置；Publish 只改 catalog 且明确
  `runtimeChanged=false`；P5A-F1 已补 durable window/admission/readiness/history，
  P5A-F2A 已补 exact-fenced durable HTTP execute；P5A-F2B 已补单 Map Service live
  probe 与 durable receipt，P5A-F2C 已补 configured-Site GET list/detail、database-clock
  freshness 和 expired Close gate，但仍不 auto-restart/auto-close/验证 Adapter/online
  rollout；receipt 仍是有界 point-in-time 证据，Close 不重探测。CLI 仅为
  另行限制的 break-glass，同一窗口已有 HTTP command 后不能再直接漂移 runtime。系统内
  四眼 approval、Adapter machine ACK 与多实例 rollout 仍是后续阶段。当前逻辑
  二维投影仍不能替代真实 lift/building map。
- Open-RMF 不应被视为百车高密度调度的全部答案；窄通道、交叉口、单向环线和死锁恢复需要后续增强策略。

## 7. 接手检查清单

新同事开始前先完成：

- 阅读 `docs/README.md`、`docs/14-project-status.md`、
  `docs/22-runtime-map-activation.md`、`docs/23-durable-pause-resume-control.md` 和本文。
- 运行 `make check`。
- 运行 `make cpp-test`。
- 运行 `make kernel-service-smoke`。
- 运行 `make map-validate`、`make map-compile` 和 `make map-cli-smoke`；有 Docker 时再运行 `make map-postgres-smoke`、`make map-authoring-postgres-smoke` 和 `make map-activation-postgres-smoke`。
- 如果有 Docker，运行 `make frontend-test`、`make frontend-build`、`make sim-docker-smoke`、`make mqtt-real-smoke`、`make transactional-outbox-smoke`、`make rmf-real-smoke` 和 `make operations-ui-smoke`。
- 选择一个方向后，把对应设计文档和起步文件读完，再开分支开发。

## 8. 状态维护规则

- 每完成一个阶段，更新 `docs/14-project-status.md`。
- 如果新增 smoke 或验证入口，更新本文和 `docs/README.md`。
- 如果改变 PoC 验收口径，更新 `docs/10-poc-task-plan.md`。
- 如果改变接口，更新 `openapi/openapi.yaml` 和 `docs/03-api-design.md`。
- 如果改变数据库模型，更新 `db/schema.sql`、`db/seed-demo.sql` 和 `docs/02-domain-model.md`。
