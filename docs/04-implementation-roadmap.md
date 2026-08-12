# 实施路线图

## 1. 第一阶段：技术验证

目标：验证 Open-RMF、VDA5050 3.0、ROS 2/Gazebo 和统一地图模型是否能打通。

范围：

- 搭建 ROS 2 + Open-RMF 最小运行环境
- 搭建 Gazebo 仿真场景
- 实现 2 到 3 台仿真车
- 实现最小 VDA5050 3.0 Gateway
- 支持简单点到点搬运
- 验证 RMF 任务分配
- 验证 RMF traffic schedule
- 验证分段路径释放

验收：

- 可创建搬运单
- RMF 可分配车辆
- Gateway 可生成 VDA5050 order
- 仿真车可执行路径
- Operations Desk 可看到车辆和任务状态

## 2. 第二阶段：MVP 产品骨架

目标：形成可演示、可测试、可接入上游系统的调度产品骨架。

范围：

- Host Interface API
- TransportOrder 状态机
- Task Orchestrator
- Kernel Facade
- Map Studio 基础版（P5A-F2C 已完成 active runtime 只读视图、严格 source-first
  权威校验、canonical-gated 结构化/native SVG 编辑，以及独立 authoring service
  驱动的不可变 `DRAFT` Save、Site 目录、exact-source reopen，以及从 persisted
  source 到 server-owned 五产物和 `VALIDATED` 的显式同步 compile；新增 strict
  candidate UI map、ACTIVE-baseline impact review 与 confirmed catalog publish，
  明确保持 runtime ACTIVE/generation 不变；另有 Bearer RBAC 保护的 durable
  maintenance window/admission gate、readiness/history，以及 approval-referenced、
  exact-fenced 的 durable HTTP ACTIVATE/ROLLBACK command，以及单一 fixed Map Service
  live probe、durable generation-bound receipt、configured-Site audit list/detail、
  database-clock freshness 与 expired receipt 不可绕过的 Close gate；Adapter evidence
  仍为外部引用，不是 machine ACK，也不执行自动 restart/online rollout）
- Map Compiler 与 Runtime Map Activation 基础版（V0.48 已完成）
- VDA5050 3.0 Gateway
- V0.58 order-route durable pause/resume：START_PAUSE/STOP_PAUSE、required
  idempotency/reason、transactional outbox、exact action + linked paused ACK、
  multi-cycle snapshot restore 和 cancel-wins；真实 PostgreSQL/EMQX 与完整 RMF
  smoke 已通过；V0.59 增加 vehicle 当前 active-order workflow alias
- Operations Desk 基础版
- Gazebo Simulation Center 基础版
- 车辆掉线恢复
- 任务失败重派

验收：

- 支持 20 台仿真车
- 支持 300 单/小时仿真压测
- 支持多楼层地图
- 支持 SLAM 背景导入
- 支持经车辆 ACK 确认的 durable order pause/resume、取消和重派；不能把 PUBACK
  当作车辆已执行
- 支持任务状态回调
- 支持车辆掉线自动恢复
- 支持任务失败自动重派

## 3. 第三阶段：现场试点

目标：接入真实 AMR 和真实上游系统，在现场稳定运行。

范围：

- 真实 MQTT Broker
- 真实 VDA5050 3.0 车辆
- WMS/MES 搬运单接口
- 真实地图标定
- 真实站点映射
- 真实任务回调
- 现场异常处理
- 运维日志和审计

验收：

- 真实车辆完成点到点搬运
- 支持多车型任务匹配
- 支持掉线恢复
- 支持任务失败重派
- 支持现场人员暂停、恢复、放行
- 连续稳定运行不少于 7 天

## 4. 第四阶段：高密度能力增强

目标：为未来 100 台车规模做调度增强。

范围：

- 拥堵感知
- 交叉口预约
- 窄通道互斥
- 巷道会车控制
- 单向环线策略
- 停车位管理
- 空车 reposition
- 充电调度
- 分区调度
- 死锁检测与恢复
- 50 到 100 台仿真压测

验收：

- 50 台仿真车稳定运行
- 100 台仿真车压力测试可完成
- 调度系统能识别拥堵点
- 调度系统能自动处理可恢复死锁
- 高优先级插单不导致整体系统阻塞

## 5. 建议技术栈

这是建议，不是强约束。

| 层级 | 建议 |
| --- | --- |
| 调度服务 | C++ 优先 |
| RMF 集成 | ROS 2 / C++ |
| VDA5050 Gateway | C++ 优先 |
| 实时状态 | MQTT + WebSocket |
| API | HTTP JSON，内部可选 gRPC |
| 数据库 | PostgreSQL |
| 缓存 | Redis |
| 事件总线 | Kafka / RabbitMQ / NATS |
| 仿真 | ROS 2 + Gazebo |
| 前端 | Web 优先，桌面壳可后续封装 |

Python 仅用于测试、脚本、dry-run fixture 和临时原型，不作为核心服务正式实现语言。

## 6. 技术风险

### 6.1 Open-RMF 与 VDA5050 语义差异

RMF 偏任务和交通计划，VDA5050 偏 FMS 到车辆的 order/state 协议。两者之间需要 Gateway 做语义转换，尤其是：

- 路径分段释放
- orderId / orderUpdateId 管理
- node/edge released 字段
- instantActions
- 车辆状态对账
- 失败恢复

### 6.2 高密度场景吞吐风险

Open-RMF 能提供交通协同，但未来 100 台高密度窄通道场景仍需要自研增强策略。不能把百车吞吐目标完全押给默认 RMF。

### 6.3 地图模型复杂度

统一地图模型需要同时服务 RMF、VDA5050、前端和 Gazebo。早期必须控制模型边界，避免为了支持所有场景把第一版做得过重。

当前已落地严格 `mhs.map/v1`、PostgreSQL 版本导入/发布、compiler 0.2
RMF/VDA5050/UI/Gazebo 确定性产物，以及维护窗口 Runtime Map Activation V1。
adapter 按 manifest 加载并使用显式 RMF/VDA/Location 映射，订单和 route 由
map version/manifest/generation fencing。它采用逻辑二维投影验证多楼层拓扑，且
切换仍需清空任务后重启/受控滚动加载，不等同于真实 building map、lift supervisor、
多实例在线 ACK 热切换。P5A-C 已完成 active runtime
`ui-map` 只读视图、楼层切换和对象选择，以及与 runtime 隔离的原始
`mhs.map/v1` 本地草稿权威校验、有效预览和 canonical 导出。当前服务端 canonical
经浏览器重新计算 SHA 后才能建立 lossless token 写模型；内部 `editorId`、opaque
properties、地图元数据/Floor/Waypoint/Lane/Location CRUD、引用删除保护、50 步
undo/redo，以及隔离 native SVG 的 waypoint 拖拽/新增、Lane 连线和跨楼层精确新增
均已落地。每次修改都会清除旧 validation/SHA/preview/export 并要求重新权威校验；
invalid 保留 session，valid 才以新 canonical rebase。V0.52 的 P5A-D1 又新增独立
`amr_map_authoring_service`：只把当前 valid、browser-rehashed canonical revision
按 configured Site 和 SHA identity 原子保存为不可变 `DRAFT`，数据库同时保留
exact canonical bytes 和规范化拓扑；前端已提供 Save、版本目录和 exact-source
reopen。旧版本没有 exact bytes 时 fail closed，只允许 original source exact replay
安全回填，不从 JSONB 或 `ui-map` 逆推。V0.53/P5A-D2 增加无 body、SHA-fenced 的
显式 compile：只读数据库 exact source，按固定配置在共享绝对 artifact root 下
原子生成五产物，再以短事务推进 `VALIDATED`；失败保持 DRAFT 并允许 exact retry，
catalog/receipt 不泄露绝对 URI。V0.54/P5A-E 以 source/manifest 双 SHA 读取 strict
candidate `ui-map`，按 `mhs.map-impact/v1` 对 ACTIVE identity+generation 计算完整
impact digest，并用客户端确认的 impact/ACTIVE/current-PUBLISHED 三重 fence 做
repository CAS publication。首次只允许 `VALIDATED -> PUBLISHED`，exact PUBLISHED
replay 幂等；旧 PUBLISHED 原子归档。该动作始终 `runtimeChanged=false`，不会写
ACTIVE pointer/generation/activation ledger，也不会执行 activation blockers。
V0.55/P5A-F1 再增加独立 port-8086 runtime control service：opaque Bearer SHA-256
principal 只授予 read/operate，durable OPEN window 原子暂停新订单和 simulation admission，
Close 以 exact ACTIVE CAS 恢复；snapshot 明示需要 reload 且没有 online rollout。它没有
Activate/rollback/execute endpoint，真正切换仍走独立的维护窗口 CLI；CLI repository
transaction 对 ACTIVATE/ROLLBACK（含 exact replay）强制要求同 Site durable OPEN，并与
admission writer 统一采用 table -> Site lock order。V0.56/P5A-F2A 增加独立
`map.activation.execute` 权限和 window-scoped durable activation-command：target、
ACTIVE/PUBLISHED CAS、外部审批引用、actor 与 idempotency identity 被绑定，command/event/
runtime generation 原子提交。V0.57/P5A-F2B 增加独立 `map.runtime.verify`、单一固定 Map
Service health/current live probe、durable receipt 和 current-generation Close gate；它不
auto-restart、不验证 Adapter、不 ACK/online rollout，外部 reference 也不等于系统内四眼
审批；CLI 仅作为另行限制的 break-glass 路径。之后再做 durable publication
approval、内建四眼 activation approval、Adapter machine ACK、SLAM/通用版本 diff、真实
多楼层设备联动和在线 rollout。

### 6.4 Durable control 的 transport/vehicle 事实分离

V0.58 冻结 order-route durable pause/resume：HTTP accepted、outbox PUBLISHED 和
vehicle ACK 是三条独立状态轴。startPause 只有 exact `FINISHED + paused=true` 才
完成，stopPause 只有 exact `FINISHED + paused=false` 才恢复暂停前 snapshot；多轮
command 必须有独立 sequence/idempotency identity。V0.59 vehicle route 只解析并
核验当前 active order，再复用同一 command/outbox/ACK workflow；`requestScope` 只
标记入口，同 vehicle/key 跨换单 replay 原 order。专项 PostgreSQL/EMQX 与完整 RMF
smoke 已验证 paused hold、same-task/same-plan 恢复完成和 cancel-wins；V0.59 alias
也已通过 PostgreSQL/EMQX 与真实 RMF 验收。idle vehicle session 和 UI mutation
继续后移。

### 6.5 车辆掉线后的状态可信度

VDA5050 state 恢复后，系统需要判断车辆位置、路径进度和载货状态是否可信。无法确认时必须进入人工确认，不能盲目恢复。

## 7. 下一批详细设计

建议继续补充：

- VDA5050 3.0 Gateway 详细设计
- Map Studio 页面和交互设计
- Map Studio 系统内 publication/activation 四眼审批、Adapter machine ACK 与通用版本 diff
- 多实例 runtime prepare/load/ACK/commit 与自动 rollout 设计
- RMF 集成边界设计
- Gazebo 仿真方案
- 异常恢复状态机
- 数据库表结构
- OpenAPI 规范
