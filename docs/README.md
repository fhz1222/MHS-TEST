# AMR 调度系统设计文档索引

建议按以下顺序阅读和迭代：

1. [需求总览](./00-overview.md)
2. [功能需求规格](./01-functional-requirements.md)
3. [核心数据模型](./02-domain-model.md)
4. [接口 API 草案](./03-api-design.md)
5. [实施路线图](./04-implementation-roadmap.md)
6. [VDA5050 3.0 Gateway 详细设计](./05-vda5050-gateway-design.md)
7. [Open-RMF 集成边界设计](./06-open-rmf-integration-design.md)
8. [Gazebo 仿真方案](./07-simulation-design.md)
9. [异常恢复状态机](./08-recovery-state-machines.md)
10. [服务拆分与部署拓扑](./09-service-topology.md)
11. [RMF + VDA5050 + Gazebo 最小 PoC 任务清单](./10-poc-task-plan.md)
12. [MVP 研发 Backlog](./11-mvp-backlog.md)
13. [Dry-run 最小调度闭环](./12-dry-run-closed-loop.md)
14. [前端架构](./13-frontend-architecture.md)
15. [项目进度状态](./14-project-status.md)
16. [PostgreSQL Smoke Test](./15-postgresql-smoke-test.md)
17. [Simulation MQTT Smoke Test](./16-simulation-mqtt-smoke-test.md)
18. [项目总控与接手计划](./17-project-handoff-and-next-plan.md)
19. [Open-RMF Task API 与路线 Smoke Test](./18-open-rmf-task-api-smoke-test.md)
20. [VDA5050 Transactional Outbox](./19-vda5050-transactional-outbox.md)
21. [Durable Cancel 控制闭环](./20-durable-cancel-control.md)
22. [Map Import 与确定性 Compiler](./21-map-compiler.md)
23. [Runtime Map Activation V1](./22-runtime-map-activation.md)
24. [Durable Pause / Resume 控制闭环](./23-durable-pause-resume-control.md)

可直接用于研发的规格文件：

- [OpenAPI 3.0 草案](../openapi/openapi.yaml)
- [PostgreSQL 表结构草案](../db/schema.sql)
- [PostgreSQL demo 初始化数据](../db/seed-demo.sql)
- [PostgreSQL smoke test](./15-postgresql-smoke-test.md)
- [Simulation MQTT smoke test](./16-simulation-mqtt-smoke-test.md)
- [项目总控与接手计划](./17-project-handoff-and-next-plan.md)
- [Open-RMF Task API 与路线 smoke test](./18-open-rmf-task-api-smoke-test.md)
- [VDA5050 transactional outbox](./19-vda5050-transactional-outbox.md)
- [Durable Cancel 控制闭环](./20-durable-cancel-control.md)
- [Map Import 与确定性 Compiler](./21-map-compiler.md)
- [Runtime Map Activation V1](./22-runtime-map-activation.md)
- [Durable Pause / Resume 控制闭环](./23-durable-pause-resume-control.md)
- [程序骨架](../services)
- [C++ 主实现骨架](../cpp)
- [Operations UI 最小监控](../apps/operations-ui)
- [Python 测试/原型基础包](../packages/shared)
- [EMQX 测试 Broker 配置](../infra/emqx)
- [ROS 2/Gazebo 仿真容器配置](../infra/simulation)
- [Gazebo 仿真资产](../simulation/gazebo)

## 当前设计约束

- 车辆协议只支持 VDA5050 3.0。
- 车辆允许分段释放路径。
- 调度和交通协同基于 Open-RMF。
- 车端和仿真侧基于 ROS 2。
- 第一版必须支持 Gazebo 仿真。
- 电梯、门、PLC、立库、输送线、机械臂等设备第一版只预留 Adapter API。
- 人工接管只支持暂停、恢复、放行、取消、重派，不支持遥控驾驶。
- 秒级恢复重点关注任务失败重派和车辆掉线恢复。
- Runtime Map Activation V1 只允许维护窗口重启/受控滚动加载，不等同于多实例
  在线 ACK 热切换。
- V0.58 已验收 order route durable pause/resume v1：公开 START_PAUSE/STOP_PAUSE
  command、required idempotency/reason、独立 command/publish/vehicle-ACK phase、
  exact `startPause/stopPause + paused` fencing、多 cycle snapshot restore 和
  cancel-wins。旧 REQUESTED control 的逻辑 `SUPERSEDED` 不撤回 outbox delivery，
  同车 FIFO 仍禁止 cancelOrder 越序。V0.59 增加只面向车辆当前非终态订单的 durable
  vehicle workflow alias，以 `requestScope=VEHICLE` 标记来源并在跨换单 replay 原
  order/command；真实 PostgreSQL/EMQX 与完整 RMF smoke 已通过。idle vehicle
  session 与 Operations UI mutation 仍不在本轮范围。
- V0.60 Map Studio/runtime control 已完成 P5A-F2C。P5A-C 只从当前经浏览器 SHA-256 复核的
  server `canonicalSource` 建立 lossless token/opaque-properties 写模型，并提供
  metadata/Floor/Waypoint/Lane/Location CRUD、引用删除保护、50 步 undo/redo 和
  独立 native SVG 图编辑。P5A-D1 又通过独立 authoring service，把当前 valid 且
  SHA identity 一致的 canonical source 原子保存为 immutable `DRAFT`；数据库保留
  exact `source_canonical` 和规范化 topology，前端支持 Save、configured-Site catalog
  和 exact-source reopen。legacy source 缺失时不从 JSONB 或 ACTIVE
  `mhs.ui-map/v1` 逆推，只允许 original exact replay 安全 backfill。P5A-D2 只读
  persisted exact source，在共享绝对 artifact root 下原子生成固定配置五产物并推进
  `VALIDATED`；失败保持可重试 DRAFT，客户端只见 compiler/manifest identity。
  P5A-E 再以 source/manifest 双 SHA fence 提供 compiled candidate `ui-map`、仅相对
  ACTIVE 的确定性 `mhs.map-impact/v1`（同时返回 current PUBLISHED identity）和显式
  confirmed catalog publish。Publish body 只确认 impact/ACTIVE/PUBLISHED 三个 fence，
  repository CAS 原子执行 `VALIDATED -> PUBLISHED` 及旧 PUBLISHED 归档，exact replay
  幂等；它始终返回 `runtimeChanged=false`，不修改 ACTIVE pointer/generation/activation
  ledger，也不等同于 Activate。P5A-F1 增加 server-side opaque Bearer RBAC、durable
  maintenance window/admission gate、readiness 与 activation history。P5A-F2A 又以独立
  `map.activation.execute` 权限增加 window-scoped durable activation-command：严格绑定
  ACTIVATE/ROLLBACK target、ACTIVE/PUBLISHED CAS、外部审批引用、actor 与幂等 identity，
  并将 command/event/runtime generation 原子提交。P5A-F2B 再由独立
  `map.runtime.verify` principal 对 server-configured 单一 Map Service 做 health/current
  live probe，持久化 command/generation-bound receipt，并禁止 HTTP activation window
  绕过 current receipt Close。P5A-F2C 进一步持久化 server-owned database-clock
  freshness，提供 configured-Site receipt history/detail，将 snapshot 区分为
  `NOT_REQUIRED/RELOAD_REQUIRED/FRESH/EXPIRED`，并让 expired Close 保持 window OPEN、要求
  新 key/live probe。Adapter 仍只有外部 evidence reference，明确
  `adapterAckCollected=false/onlineRolloutPerformed=false`；不自动 restart。durable
  publication approval、内建四眼 activation approval、Adapter machine ACK、SLAM 和通用
  版本 diff 仍未包含。

## 当前接手入口

同事接手时优先阅读：

- [项目总控与接手计划](./17-project-handoff-and-next-plan.md)
- [项目进度状态](./14-project-status.md)
- [RMF + VDA5050 + Gazebo 最小 PoC 任务清单](./10-poc-task-plan.md)

当前下一步优先级以 [项目总控与接手计划](./17-project-handoff-and-next-plan.md) 为准。
