# 服务拆分与部署拓扑

## 1. 目标

本设计把系统拆成可独立开发、部署和压测的服务。MVP 不追求微服务数量最大化，而是优先保证 Open-RMF、VDA5050 3.0、Gazebo 仿真和业务 API 的主链路清晰。

实现语言约束：

- 核心服务正式实现优先使用 C++。
- Python 仅用于测试、脚本、mock、dry-run fixture 和原型验证。
- Open-RMF/ROS 2 集成天然偏 C++，因此 `rmf-bridge`、`vda5050-gateway`、`kernel-service` 的正式版本应优先落在 C++ 工程中。

## 2. 服务清单

| 服务 | 职责 | MVP 是否独立 |
| --- | --- | --- |
| api-gateway | 鉴权、限流、Host Interface 入口 | 可与 kernel-service 合并 |
| kernel-service | 订单状态机、调度主控、RMF 封装、异常恢复 | 是 |
| task-orchestrator | 搬运单拆解、动作序列、任务策略 | 可与 kernel-service 合并 |
| map-service | 地图版本、点线站点、地图校验、地图发布 | 是 |
| map-compiler | 编译 RMF、VDA5050、Gazebo、UI 地图产物 | 可作为 worker |
| rmf-runtime | Open-RMF 运行环境 | 是 |
| rmf-bridge | RMF task、traffic、fleet adapter 桥接 | 是 |
| vda5050-gateway / outbox-worker | durable order 出队、MQTT 通信、state、分段路径释放 | 是 |
| device-adapter-service | 电梯、门、PLC 等设备预留 API | MVP 可 mock |
| simulation-service | Gazebo 场景、仿真任务、故障注入、指标 | 是 |
| operations-ui | React + TypeScript Web 运维控制台、地图监控、人工干预 | 是 |
| event-worker | 回调、告警、异步事件处理 | 可与 kernel-service 合并 |

## 3. 推荐 MVP 部署拓扑

```text
WMS / MES / ERP -> api-gateway -> kernel-service -> PostgreSQL
                                      |                 |
                                      |                 v
                                      |          VDA5050 outbox
                                      |                 |
                                      |                 v
                                      |          outbox-worker
                                      |                 |
                                      |                 v
                                      |           MQTT Broker -> AMR / Sim
                                      |                              |
                                      |                              v
                                      +<-- vda5050-gateway <-- state/connection
                                      |
                                      +--> rmf-bridge --> rmf-runtime

map-service -> map-compiler -> artifacts
      |
      +-----------------------> kernel-service / rmf-bridge / gateway

operations-ui ----------------> kernel-service
simulation-service -----------> rmf-runtime / MQTT Broker
```

## 4. 同步调用链路

### 4.1 创建搬运单

```text
WMS/MES
  -> api-gateway
  -> kernel-service
  -> task-orchestrator
  -> rmf-bridge
  -> rmf-runtime
```

响应策略：

- 接口收到并校验成功后返回 `ACCEPTED`。
- RMF 分配车辆是异步过程。
- 车辆分配成功后通过回调通知上游。

### 4.2 运维人工操作

```text
authenticated product client / future operations-ui mutation
  -> kernel-service
  -> PostgreSQL VDA5050 outbox
  -> outbox-worker / vda5050-gateway
  -> MQTT
  -> AMR
```

V0.59 公开 durable 范围：

- 通过 orderId 暂停/恢复当前 vehicle-owned order
- 通过 vehicleId 暂停/恢复该车辆当前 active order（同一 order workflow alias）
- 取消订单

其他人工操作：

- 人工放行
- 重派订单

idle vehicle pause/session 和 Operations UI mutation 均不在本轮范围。生产
pause/resume 需要 Gateway 的 `transport-order.pause`，cancel 需要独立
`transport-order.cancel`；direct Kernel 只允许位于可信服务网。

cancel-wins 的 generation 与 MQTT delivery 仍分层：cancel 使用更大的 command
sequence，旧 REQUESTED pause/resume command 可逻辑 `SUPERSEDED`；从未尝试且无
错误证据的旧 outbox row 可随 cancel 原子 `SUPERSEDED`，其余旧 delivery 保持原
phase，worker 继续以同车 FIFO 阻止 cancelOrder 越序。

重派在 transactional outbox 模式下还包含 command ownership guard：同事务只将
旧车从未尝试、`attempt_count=0` 且无 `last_error` 的 `PENDING/FAILED` ORDER 置为
`SUPERSEDED` 并入队新车 update；`IN_FLIGHT` 或任何曾尝试/保留错误证据的
`PENDING/FAILED` ORDER 都按交付不确定拒绝本次重派；已分配且有 dispatch、但
缺少对应 ORDER outbox history 时同样拒绝。已 `PUBLISHED` 的旧命令
不能由重派撤回，停止旧车仍需显式 cancel/state 对账。

### 4.3 RMF 渐进式导航

```text
RMF EasyFullControl navigation callback
  -> rmf-bridge POST navigation intent
  -> kernel-service locks current order/vehicle
  -> persist aggregate route + RMF_NAVIGATION_INTENT receipt
  -> enqueue current fragment payload with Kernel-allocated updateId
  -> COMMIT
  -> outbox-worker -> EMQX -> mock/real AMR
  -> canonical VDA5050 state -> Kernel sequence-aware current-dispatch fencing
  -> adapter updates RMF activity only after Kernel accepts state
```

`navigationSequence` 必须连续为 `1..N`。数据库 route snapshot 保存 aggregate route，MQTT command 只携带当前 fragment；`routeComplete=false` 的片段到达末点后等待下一 intent，只有最终 aggregate route 可以完成订单。

### 4.4 地图发布

```text
operations-ui / map-studio
  -> map-service
  -> map-compiler
  -> kernel-service
  -> rmf-bridge
  -> rmf-runtime
  -> vda5050-gateway
```

MVP 地图发布应先限制为低风险在线发布和维护窗口发布。删除正在使用的点线需要阻止发布或转维护窗口。

## 5. 异步事件链路

内部领域事件后续可通过 NATS、RabbitMQ 或 Kafka。VDA5050 outbound command 已使用专用 PostgreSQL transactional outbox 加 C++ worker：Kernel 在业务聚合事务内入队，worker 在事务外投递 MQTT。该 command outbox 不应与通用事件总线混为一层。

事件类型：

- TransportOrderCreated
- TransportOrderAssigned
- TransportOrderStatusChanged
- RouteSegmentReleased
- VehicleStateChanged
- VehicleOfflineDetected
- VehicleReconnected
- IncidentCreated
- RecoveryStarted
- RecoveryCompleted
- MapVersionPublished

## 6. 数据存储

| 存储 | 用途 |
| --- | --- |
| PostgreSQL | 主数据、订单、车辆、地图、路径、异常、仿真结果 |
| Redis | 短期状态缓存、分布式锁、掉线检测辅助 |
| Object Storage / File System | SLAM 背景、RMF 编译产物、Gazebo 场景产物 |
| MQTT Broker | VDA5050 车辆通信，使用第三方 Broker |
| Event Bus | 异步事件、回调、告警 |

MVP 可以先使用 PostgreSQL + MQTT Broker + 本地文件系统，Redis 和独立 Event Bus 后续引入。

MQTT Broker 决策：

- 不自研 MQTT Broker。
- PoC 轻量测试默认使用 Mosquitto。
- 生产向测试和正式部署优先使用 EMQX。
- 系统只实现 C++ MQTT client、topic 规则、连接状态监控、认证配置和 VDA5050 消息处理。
- Broker 的会话、QoS、持久化、集群、Web 管理台由第三方 Broker 提供。

## 7. 服务边界建议

### 7.1 kernel-service

负责：

- TransportOrder 状态机
- 订单命令幂等
- 调度主流程
- RMF task 提交
- 路径片段生命周期
- 在业务聚合事务内生成并入队不可变 VDA5050 command
- 按 VDA5050 order identity 跨车辆单调分配 orderUpdateId
- 异常恢复决策
- 状态回调触发

不负责：

- 直接操作 MQTT
- 直接发布 MQTT 或把 broker 确认解释成车辆执行
- 直接解析 VDA5050 state
- 地图图形编辑
- Gazebo 物理仿真

### 7.2 vda5050-gateway

负责：

- MQTT topic 管理
- 从 PostgreSQL outbox 领取待发布 command
- lease/claim token、重试、`FAILED` 人工处置、`SUPERSEDED` 终态和 requeue
- QoS 1 publish 并等待 broker PUBACK 后写入 `PUBLISHED`
- VDA5050 3.0 wire transport
- 分段路径释放
- state 解析
- connection 监控
- instantActions
- 重连对账

不负责：

- 业务订单选择
- 全局路径规划
- WMS/MES 对接
- 修改已入队的 immutable payload
- 重新生成或重写 orderId/orderUpdateId
- 把 `PUBLISHED` 当作车辆收到或执行完成

### 7.3 rmf-bridge

负责：

- RMF task client
- RMF fleet adapter bridge
- RMF traffic monitor
- RMF 车辆状态同步
- RMF task 与 TransportOrder 映射
- 将 RMF award/route 意图提交给 Kernel
- 以稳定 `intentId` 和连续 sequence 提交 fragment/aggregate navigation intent
- 在 Kernel durable commit 之后消费 canonical vehicle state 并更新 RMF activity

不负责：

- 上游业务 API
- VDA5050 MQTT 细节
- 绕过 Kernel outbox 直接发布 VDA5050 order
- 数据库主状态仲裁

### 7.4 map-service

负责：

- 统一地图模型
- 地图版本
- 点、边、站点、楼层
- SLAM 背景绑定
- 地图校验
- 发布和回滚

不负责：

- RMF runtime 启停
- 车辆实时状态

## 8. 高可用要求

MVP 优先保障：

- kernel-service 可快速重启并恢复订单状态。
- vda5050-gateway/outbox-worker 重启后从 PostgreSQL 恢复待发消息，不丢失 orderUpdateId。
- 过期 `IN_FLIGHT` lease 可被其他 worker 回收，claim token 阻止旧 worker 覆盖新 owner 的结果。
- 同一车辆严格按 enqueue 顺序投递，不同车辆可并行。
- MQTT Broker 可配置持久会话。
- PostgreSQL 定期备份。
- 车辆掉线恢复不依赖内存状态。

远期增强：

- kernel-service 主备或多副本。
- vda5050-gateway 按 fleet 分片。
- rmf-runtime 高可用方案评估。
- PostgreSQL 主从。
- 独立 Event Bus。

worker 提供 at-least-once，而不是 exactly-once。broker 已确认但数据库尚未标记 `PUBLISHED` 时崩溃，会以同一 VDA5050 identity 重发；车辆/消费者必须幂等。`PUBLISHED` 只到 PUBACK 边界，车辆执行完成仍由 VDA5050 state 推进。

真实 EasyFullControl adapter 已移除 VDA5050 order publisher。Kernel 通过 `POST .../navigation-intents` 成为唯一 payload/update 事实源，outbox worker 是唯一 MQTT wire publisher；`make rmf-real-smoke` 联合覆盖 PostgreSQL、EMQX、ROS bridge、连续 intent、exact replay/`409` conflict 和 `(lastNodeId, lastNodeSequenceId)` current-dispatch fencing。文件 publisher 只用于独立 fixture。

Durable `cancelOrder` 的下发、RMF stop、车辆终态 ACK、重启重放和 outbox
settlement 已闭环。V0.58 order route START_PAUSE/STOP_PAUSE、required
idempotency/reason、multiple cycle snapshot restore 和 exact
`startPause/stopPause + paused` ACK 也已通过真实 transactional/RMF smoke。
V0.59 增加 vehicleId -> current active order 的 durable alias，并以
`requestScope=VEHICLE` 保留请求身份；真实 transactional/RMF smoke 已通过，它不增加
idle session。剩余产品化工作还包括
actor-aware receipt、control timeout/人工处置、精确故障
注入和 backlog/retry/`FAILED` 监控、生产部署安全，以及多车 traffic negotiation。

## 9. 环境划分

| 环境 | 用途 |
| --- | --- |
| local | 单机开发，mock RMF 或 mock Gateway |
| sim | Gazebo 仿真，完整链路测试 |
| staging | 接近现场部署，接真实 MQTT 和测试车 |
| production | 现场生产 |

MVP 至少需要 local 和 sim 两套环境。

本地基础设施通过 Docker Compose profile 分层：

| Profile | 服务 | 启动方式 |
| --- | --- | --- |
| 默认 | PostgreSQL、Mosquitto | `docker compose up -d` |
| emqx | EMQX MQTT Broker | `make emqx-up` |
| simulation | ROS 2/Gazebo 仿真容器 | `make sim-up` |
