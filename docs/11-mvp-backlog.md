# MVP 研发 Backlog

## 1. Epic 列表

| Epic | 目标 |
| --- | --- |
| E1 Host Interface | 上游系统可以创建、查询、取消搬运单 |
| E2 Kernel | 订单状态机、任务编排、异常恢复主流程 |
| E3 Map | 地图版本、拓扑建模、编译产物 |
| E4 RMF Integration | Open-RMF task、traffic、fleet adapter 集成 |
| E5 VDA5050 Gateway | VDA5050 3.0 order/state/connection/instantActions |
| E6 Simulation | ROS 2/Gazebo 仿真和故障注入 |
| E7 Operations | 最小运维台和人工干预 |
| E8 Observability | 日志、指标、事件、回调 |

## 2. Sprint 1：工程底座

- 初始化服务目录。
- 建立本地 docker compose。
- 启动 PostgreSQL。
- 启动 MQTT Broker。
- 初始化 `db/schema.sql`。
- 引入 OpenAPI mock 或代码生成。
- 实现统一错误响应。
- 实现 requestId 和 idempotency key 处理。

## 3. Sprint 2：订单和地图

- 实现创建搬运单。
- 实现查询搬运单。
- 实现订单状态机。
- 实现 task steps 生成。
- 已实现地图版本表及源 SHA、编译器/产物元数据。
- 已实现点、边、站点事务导入；双向源边规范化为两条有向边。
- 已实现 CLI 查询 Site runtime active/previous/generation；产品 HTTP 查询仍待接入。
- 已实现严格地图解析、拓扑/引用/连通性校验和确定性五产物编译。
- 已实现 DRAFT、VALIDATED、PUBLISHED、ARCHIVED 发布生命周期和 PostgreSQL smoke。
- 已实现 compiler 0.2 严格 runtime bundle 与显式 VDA Location mapping。
- 已实现维护窗口 activation/rollback、blocker、审计 ledger 和 order/route generation
  fencing；在线多实例 ACK rollout 待后续阶段。

## 4. Sprint 3：Gateway 和仿真车

- 实现 MQTT topic router。
- 实现 VDA5050 3.0 order builder。
- 实现 orderUpdateId 持久化。
- 保证同一 vdaOrderId 在跨车辆重派及返回原车辆时仍单调递增。
- 在订单/车辆/route/receipt 聚合事务内写入 PostgreSQL VDA5050 outbox。
- 实现 worker lease、claim token、QoS 1/PUBACK、退避重试、`FAILED` 和人工 requeue。
- 保证同车有序、跨车并行，并记录稳定 `messageId` 与 delivery phase。
- 实现 state parser。
- 实现车辆注册映射。
- 实现 ROS 2 仿真车 MQTT client。
- 实现节点顺序移动 mock。
- 实现 PICK/DROP/WAIT action mock。

## 5. Sprint 4：RMF 集成

- 启动 RMF runtime。
- 实现 rmf-bridge task submit。
- 实现 fleet adapter bridge 最小状态同步。
- 将 RMF 分配结果写回订单。
- 将 RMF 路径计划转换为 RouteSegment。
- Gateway 下发路径片段。
- 已完成 EasyFullControl navigation intent 到 Kernel transactional outbox 的迁移，形成唯一 VDA5050 order 发布所有权。
- 仿真车回传 state。
- 订单完成闭环。

## 6. Sprint 5：异常恢复

- 实现车辆掉线检测。
- 实现 UNSTABLE/OFFLINE 状态流转。
- 实现重连对账。
- 实现 AUTO_RESUME。
- 实现任务失败事件。
- 实现未取货任务自动重派。
- 重派事务只原子 supersede history 完整、从未尝试、`attempt_count=0` 且无 `last_error` 的旧车 PENDING/FAILED ORDER；IN_FLIGHT、有尝试/错误证据或 assigned dispatch 缺少 ORDER history 时按交付不确定拒绝重派。
- 对已经 PUBLISHED 的旧车 command 使用显式 cancel/state 对账，不把重派结果当作车辆取消。
- 实现 MANUAL_REQUIRED。
- 实现 incident 和 recovery_attempts 记录。

## 7. Sprint 6：最小运维台

- 车辆列表。
- 订单列表。
- 订单详情。
- 当前地图站点列表。
- 订单暂停/恢复控制（必须消费 durable command receipt，不能在 202/PUBACK 时乐观完成）。
- 人工放行。
- 订单取消。
- 订单重派。
- 告警列表。

## 8. MVP 退出标准

- 20 台 Gazebo 仿真车可运行。
- 300 单/小时仿真场景可执行。
- 订单完成率大于 98%。
- 普通任务分配 P95 小于 3 秒。
- 车辆状态刷新延迟小于 1 秒。
- 车辆掉线可进入 UNSTABLE/OFFLINE。
- 可信重连可在 5 秒内自动恢复。
- 任务失败可在 5 秒内进入恢复流程。
- 状态不可信时进入 MANUAL_REQUIRED。
- 真实 PostgreSQL + EMQX smoke 覆盖 migration、PUBACK、重试、lease 回收、双 worker 互斥和回滚无 outbox 泄漏。
- 对 at-least-once 重投使用同一 VDA5050 identity 幂等处理；`PUBLISHED` 不作为车辆执行完成依据。
- order route pause/resume 已覆盖 required idempotency/reason、多 cycle、暂停前
  snapshot restore、exact action + linked paused ACK 和 cancel-wins；V0.59 再增加
  active-order vehicle alias，沿用同一 order command/outbox/ACK workflow。

当前状态：transactional outbox 数据库、Kernel navigation intent 入队、worker、
专项 smoke 和真实 RMF + PostgreSQL + EMQX 联合 smoke 已实现；adapter 无 order
publisher，文件 publisher 仅作为 fixture 保留。Durable `cancelOrder` 已完成
ControlCommand、VDA5050 v3 wire、RMF stop、车辆 ACK、重启重放和 outbox settlement
闭环。Compiler 0.2、PostgreSQL 版本生命周期、五产物 golden 和维护窗口 Runtime
Map Activation V1 已实现；adapter 启动时严格消费 mapping，不再推导 `N-`/`E-`
identity。Map Studio 的 active runtime 只读基础版、P5A-C source-first 本地编辑和
P5A-D2 已实现：原始 `mhs.map/v1` 由 C++ 权威校验，当前
browser-rehashed server canonical 可建立 lossless token/opaque-properties 写模型；
元数据、Floor、Waypoint、Lane、Location CRUD、内部 `editorId` 引用、删除保护、
50 步 undo/redo 和隔离 native SVG 图编辑均已落地。每次修改都会撤销旧
validation/SHA/preview/export 及已保存 binding，invalid 重校验保留 session，valid
才 rebase。独立 authoring service 只接受 configured Site 下 valid 且 SHA 一致的
canonical source，原子保存 exact bytes、规范化拓扑和 immutable `DRAFT`；前端支持
Save、版本目录及 exact-source reopen，并对响应、目录和浏览器重算 SHA 做 identity
fencing。legacy row 不会从 JSONB/`ui-map` 猜 source，只能由 original exact replay
安全回填。显式 compile 只读 persisted exact source，以 server-owned 固定配置和
UUID/compiler/SHA 路径原子生成五产物，再把 `DRAFT` 转为 `VALIDATED`；失败可 exact
retry，catalog 只给 compiler/manifest identity。P5A-E 已增加 source/manifest-fenced
strict candidate、ACTIVE-only deterministic impact 和 confirmed catalog publish；
repository CAS 归档旧 PUBLISHED，receipt 固定 `runtimeChanged=false`。维护窗口
runtime control UI 已到 P5A-F2C，包含 configured-Site receipt audit、database-clock
freshness 和 expired Close gate；durable publication approval/RBAC、在线多实例 ACK
热切换和真实多楼层 lift 尚未实现。V0.58 order route durable pause/resume 已通过真实
PostgreSQL/EMQX 与完整 RMF 验收，V0.59 active-order vehicle alias 也已通过同一边界；
Operations UI mutation 明确后移。
后续重点还包括 idle vehicle pause/session、actor-aware receipt、控制超时/人工处置、精确故障注入/监控、
生产部署安全和多车交通。
