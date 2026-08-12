# 核心数据模型

## 1. 设计原则

数据模型以系统自有领域模型为主，不直接使用 RMF 或 VDA5050 的结构作为数据库主模型。

系统内部模型需要能编译到：

- RMF task / traffic graph
- VDA5050 3.0 order nodes / edges / actions
- Operations Desk 可视化数据
- Gazebo 仿真场景
- Host Interface API DTO

ID 约定：

- 数据库内部主键使用 UUID，字段名为 `id`，用于外键约束和数据一致性。
- Host API、C++ 内核、VDA5050/RMF 适配层使用业务稳定 ID，数据库字段名为 `public_id`，接口字段仍使用 `orderId`、`vehicleId`、`fleetId` 等。
- C++ repository 负责在 `public_id` 和数据库内部 UUID 之间做映射，上层业务不直接感知 UUID。

## 2. 场地与地图

### Site

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 场地 ID |
| code | string | 场地编码 |
| name | string | 场地名称 |
| timezone | string | 时区 |
| status | enum | ACTIVE / DISABLED |

### Floor

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 楼层 ID |
| siteId | string | 场地 ID |
| code | string | 楼层编码 |
| name | string | 楼层名称 |
| elevation | number | 楼层高度或顺序 |
| backgroundMapId | string | SLAM 背景图 ID |

### MapVersion

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 地图版本 ID |
| siteId | string | 场地 ID |
| version | string | 版本号 |
| status | enum | DRAFT / VALIDATED / PUBLISHED / ARCHIVED |
| createdBy | string | 创建人 |
| publishedAt | datetime | 发布时间 |
| sourceSha256 | string | 规范化源地图 SHA-256，用于幂等与冲突检测 |
| sourcePayload | json | 规范化 `mhs.map/v1` 的 JSONB 语义值，不保留文本字节表示 |
| sourceCanonical | string? | compiler 生成并持久化的 exact canonical UTF-8 文本；历史版本可为空 |
| compilerVersion | string | 产出当前 artifacts 的编译器版本 |
| rmfArtifactUri | string | RMF traffic graph 编译产物 |
| vdaArtifactUri | string | VDA5050 node/edge 映射产物 |
| uiArtifactUri | string | UI 只读地图产物 |
| gazeboArtifactUri | string | Gazebo world 编译产物 |
| manifestArtifactUri | string | 产物清单与校验和 |
| manifestSha256 | string | manifest 文件内容 SHA-256，运行时 identity 的组成部分 |

### Waypoint

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 点 ID |
| mapVersionId | string | 地图版本 ID |
| floorId | string | 楼层 ID |
| code | string | 点编码 |
| x | number | X 坐标 |
| y | number | Y 坐标 |
| yaw | number | 朝向 |
| type | enum | NORMAL / LOCATION / CHARGER / PARKING / LIFT / DOOR / WAITING |
| vdaNodeId | string | VDA5050 nodeId |
| rmfWaypointName | string | RMF waypoint 名称 |

### Lane

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 边 ID |
| mapVersionId | string | 地图版本 ID |
| fromWaypointId | string | 起点 |
| toWaypointId | string | 终点 |
| direction | enum | ONE_WAY / TWO_WAY |
| length | number | 长度 |
| speedLimit | number | 限速 |
| laneType | enum | NORMAL / NARROW / INTERSECTION / LIFT / DOOR |
| vdaEdgeId | string | VDA5050 edgeId |
| rmfLaneName | string | RMF lane 名称 |
| reverseVdaEdgeId | string | TWO_WAY 反向 VDA5050 edgeId；必须显式给出 |
| reverseRmfLaneName | string | TWO_WAY 反向 RMF lane 名称；必须显式给出 |

### Location

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 业务位置 ID |
| mapVersionId | string | 地图版本 ID |
| code | string | 业务编码 |
| name | string | 名称 |
| type | enum | PICKUP / DROPOFF / WORKSTATION / STORAGE / CHARGER / PARKING |
| waypointId | string | 绑定点 |
| enabled | boolean | 是否可用 |

地图源契约固定为 `mhs.map/v1`。导入前会严格拒绝未知字段、重复 JSON key、
非法枚举、重复业务/RMF/VDA ID、悬空引用、非法跨楼层边和不可达业务位置。
数据库中只保存规范化后的有向边：`TWO_WAY` 源边展开为两条 `ONE_WAY` 记录，
因此下游不需要猜测反向 ID。

V0.54 保留 P5A-D1 不可覆盖的 authoring source version 身份。独立 Map
Authoring Service 只在权威 parser 判定 `valid=true`，且请求中的 lowercase
canonical SHA-256 与服务端重新生成的 canonical source identity 完全一致时，才在
一个 PostgreSQL transaction 中新建 `DRAFT`、保存规范化拓扑、`sourcePayload`、
`sourceCanonical` 与 `sourceSha256`。同一 Site/version 的 exact identity replay
幂等返回既有版本；不同 SHA、JSONB payload 或 exact canonical 文本一律冲突，不能
覆盖已有源。`sourceCanonical` 受三个数据库约束保护：UTF-8 octet length 不超过
4 MiB、转换为 JSONB 后必须等于 `sourcePayload`、其 UTF-8 SHA-256 必须等于
`sourceSha256`。

为兼容迁移前数据，历史行的 `sourceCanonical` 可以为 `NULL`；已有 source SHA 的
catalog row 以 `sourceAvailable=false` 表示其不可重新打开，而完全没有 source SHA 的
pre-compiler seed row 不进入 authoring catalog。系统不会从 JSONB 猜测原始 canonical
字节。只有原始源的 exact replay 同时匹配 Site/version、SHA 和 JSONB payload，且
该列仍为 `NULL` 时，才安全回填；已有非空文本永不改写。

完整版本状态仍按 `DRAFT -> VALIDATED -> PUBLISHED -> ARCHIVED` 流转，同一站点
同一时刻最多一个 `PUBLISHED` 目录版本。P5A-D1 创建持久化 `DRAFT`；P5A-D2 的
显式同步 compile 只按 UUID 读取同 Site 的 exact canonical source，复核
Site/version/SHA 后确定性生成五产物。产物先原子写入服务端绝对 root 下的
UUID/compiler-token/source-SHA 目录，再由短 PostgreSQL transaction 保存
compiler/manifest/artifact identity 并转为 `VALIDATED`。文件或最终事务失败保留
`DRAFT`，相同请求可 exact retry；advanced lifecycle 的 exact replay 保留当前状态。
catalog 只公开 nullable compiler/manifest identity，不公开绝对 artifact URI。
P5A-E 以 source/manifest 双 SHA 严格读取 compiled candidate；impact identity 绑定
candidate、ACTIVE+generation、current PUBLISHED 和未截断 semantic changes。confirmed
publish 在 Site transaction 中 CAS ACTIVE/current PUBLISHED，首次只执行
`VALIDATED -> PUBLISHED` 并归档旧 PUBLISHED，exact replay 幂等。它不改变
`SiteMapRuntime` 或 generation；因此 ACTIVE 与 catalog status 可跨状态共存。
`PUBLISHED` 不等于 runtime 已加载；运行选择由
`SiteMapRuntime` 独立保存。详细边界见 `docs/21-map-compiler.md` 和
`docs/22-runtime-map-activation.md`。

### SiteMapRuntime / MapActivationEvent

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| siteId | string | 每个 Site 唯一的 runtime row |
| activeMapVersionId | string | 当前运行选择 |
| previousMapVersionId | string | 上一次 active，供显式回滚与审计 |
| generation | integer | 首次为 1，每次实际切换/回滚单调递增 |
| manifestSha256 | string | active bundle 内容 fence |

`MapActivationEvent` 是追加账本，保存 `ACTIVATE/ROLLBACK`、固定
`MAINTENANCE_WINDOW` mode、目标/前一版本、generation、source/compiler/manifest
identity、actor、reason 和时间。V1 在有非终态订单、
`PENDING/IN_FLIGHT/FAILED` outbox 或 `STARTING/RUNNING` simulation 时拒绝切换；
它不提供多实例在线 ACK 热切换。

## 3. 订单与任务

### TransportOrder

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 系统订单 ID |
| externalOrderId | string | 上游订单 ID |
| sourceSystem | string | WMS / MES / ERP / CALL_TERMINAL |
| pickupLocationId | string | 取货点 |
| dropoffLocationId | string | 放货点 |
| materialType | string | 物料类型 |
| carrierType | string | 载具类型 |
| priority | integer | 优先级，数值越大越高 |
| status | enum | `CREATED/ACCEPTED/DISPATCHING/ASSIGNED/.../PAUSE_REQUESTED/PAUSED/RESUME_REQUESTED/CANCEL_REQUESTED/CANCELED/FAILED/RECOVERING/MANUAL_REQUIRED` |
| assignedVehicleId | string | 分配车辆 |
| callbackUrl | string | 回调地址 |
| createdAt | datetime | 创建时间 |
| acceptedAt | datetime | 接收时间 |
| completedAt | datetime | 完成时间 |
| failedReason | string | 失败原因 |
| mapVersionId | string | 创建时钉住的 active 地图版本；旧数据可为空 |
| mapActivationGeneration | integer | 创建时钉住的 runtime generation |

### TaskStep

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 步骤 ID |
| orderId | string | 订单 ID |
| sequence | integer | 步骤序号 |
| type | enum | MOVE / PICK / DROP / SCAN / WEIGH / WAIT / DEVICE_ACTION / CALLBACK |
| targetLocationId | string | 目标位置 |
| actionName | string | 动作名 |
| status | enum | PENDING / RUNNING / SUCCEEDED / FAILED / SKIPPED |
| timeoutSeconds | integer | 超时时间 |
| retryPolicyId | string | 重试策略 |

### OrderEvent

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 事件 ID |
| orderId | string | 订单 ID |
| type | string | 事件类型 |
| payload | json | 事件内容 |
| createdAt | datetime | 发生时间 |

`type=RMF_SUBMISSION_RESULT` 用作完整 RMF submission 或最终兼容结果的 receipt。其 `payload` 固定包含 `phase`（`APPLIED` / `REJECTED`）、规范化的 `submission`、`reasonCode` 和 `reasonMessage`。

`type=RMF_NAVIGATION_INTENT` 是渐进式导航的 durable receipt。其 `payload` 包含完整规范化 `intent` 和 Kernel 分配的 `vdaOrderUpdateId`；intent 由 `intentId`、连续的 `navigationSequence`、`routeComplete`、本次 `fragmentRoute` 与截至当前的 `aggregateRoute` 构成。Kernel 在订单/车辆行锁、route snapshot 和 outbox command 的同一个 PostgreSQL transaction 内写入该事件。完全相同的 intent 可跨进程精确重放；同一 `intentId` 对应不同 payload、sequence 缺口或 aggregate route 非严格追加时拒绝为 `409`，不会生成新 update 或消息。

## 4. 车辆与车队

### Fleet

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 车队 ID |
| name | string | 车队名称 |
| vendor | string | 厂商 |
| protocol | enum | VDA5050_3_0 |
| mqttBrokerId | string | MQTT Broker 配置 |
| rmfFleetName | string | RMF fleet 名称 |
| enabled | boolean | 是否启用 |

### Vehicle

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 车辆 ID |
| fleetId | string | 车队 ID |
| code | string | 车辆编码 |
| manufacturer | string | VDA5050 manufacturer |
| serialNumber | string | VDA5050 serialNumber |
| model | string | 车型 |
| status | enum | 车辆状态 |
| batteryLevel | number | 电量百分比 |
| floorId | string | 当前楼层 |
| waypointId | string | 最近点 |
| x | number | 当前 X |
| y | number | 当前 Y |
| yaw | number | 当前朝向 |
| loaded | boolean | 是否载货 |
| currentOrderId | string | 当前订单 |
| connectionStatus | enum | ONLINE / OFFLINE / UNSTABLE |
| lastSeenAt | datetime | 最近心跳 |

### VehicleCapability

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| vehicleId | string | 车辆 ID |
| carrierTypes | string[] | 支持载具 |
| materialTypes | string[] | 支持物料 |
| maxLoadKg | number | 最大载重 |
| liftCompatible | boolean | 是否可乘梯 |
| chargerTypes | string[] | 支持充电类型 |

## 5. 路径与 VDA5050 映射

### RouteSegment

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 路径片段 ID |
| orderId | string | 订单 ID |
| vehicleId | string | 车辆 ID |
| sequence | integer | 片段序号 |
| status | enum | PLANNED / RELEASED / EXECUTING / COMPLETED / CANCELED |
| rmfTaskId | string | RMF dispatcher task ID |
| rmfPlanId | string | RMF plan ID |
| rmfRouteComplete | boolean | 当前 aggregate route 是否已经到达订单 dropoff；数据库字段为 `rmf_route_complete` |
| vdaOrderId | string | VDA5050 orderId |
| vdaOrderUpdateId | integer | VDA5050 orderUpdateId；对同一 vdaOrderId 跨车辆单调递增 |
| publishTopic | string | VDA5050 发布 topic |
| vdaOrderPayload | json | 当前 update 的 VDA5050 fragment payload，用于精确重放；RouteNode/RouteEdge 保存截至该 update 的 aggregate route snapshot |
| mapVersionId | string | 与订单一致的地图版本 fence |
| mapManifestSha256 | string | route 使用的 manifest SHA-256 |
| mapActivationGeneration | integer | route 使用的 activation generation |
| releasedAt | datetime | 释放时间 |

### RouteNode

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 路径节点 ID |
| segmentId | string | 路径片段 ID |
| sequence | integer | VDA5050 sequenceId；与 vdaNodeId 共同组成 route occurrence identity |
| waypointId | string | 对应地图点 |
| vdaNodeId | string | VDA5050 nodeId |
| mapId | string | runtime route 固定为 `{siteCode}/{mapVersion}/{floorCode}` |
| released | boolean | 是否释放 |
| actionPayload | json | 节点动作 |

### RouteEdge

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 路径边 ID |
| segmentId | string | 路径片段 ID |
| sequence | integer | VDA5050 sequenceId；与 vdaEdgeId 共同组成 route occurrence identity |
| laneId | string | 对应地图边 |
| vdaEdgeId | string | VDA5050 edgeId |
| released | boolean | 是否释放 |
| maxSpeed | number | 最大速度 |

`vdaNodeId` / `vdaEdgeId` 是拓扑对象 ID，不是一次 route occurrence 的唯一键。
合法路线可以回环、折返或再次经过同一点/边，因此 aggregate route 中允许重复
nodeId/edgeId；必须分别以 `(vdaNodeId, sequence)` 和 `(vdaEdgeId, sequence)`
区分，进度也必须用 `(lastNodeId, lastNodeSequenceId)` 精确定位，不能选择同 ID 的
第一次出现。

### Vda5050OutboxMessage

`vda5050_outbox` 是面向车辆 command 的 PostgreSQL transactional outbox，不等同于文件 fixture，也不等同于通用业务 Event Bus。普通派单以及每个 RMF navigation intent 都由 Kernel 在保存订单、车辆、task steps、aggregate RouteSegment 和 RMF receipt 的同一事务内 enqueue；worker 在事务提交后只发布已保存的 fragment topic/payload。

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | uuid | durable `messageId` |
| enqueueSequence | int64 | 全局入队顺序；同车严格按该顺序 claim |
| deduplicationKey | string | manufacturer/serial/messageType/orderId/updateId 稳定去重键 |
| orderId | uuid | TransportOrder 内部 ID |
| vehicleId | uuid | 目标车辆内部 ID |
| routeSegmentId | uuid | ORDER 对应 RouteSegment，可在 segment 删除后为空 |
| controlCommandId | uuid | INSTANT_ACTION 对应的 durable ControlCommand；ORDER 为空 |
| messageType | enum | `ORDER` / `INSTANT_ACTION` |
| vdaOrderId | string | VDA5050 orderId |
| vdaOrderUpdateId | integer | VDA5050 orderUpdateId；同一 vdaOrderId 跨车辆单调递增 |
| topic | string | Kernel 入队时确定的完整 MQTT topic |
| payload | json | 不可在 worker 中重新生成的 VDA5050 order 或 instantAction payload |
| qos | integer | 1 或 2；当前 Kernel 固定入队 QoS 1 |
| retain | boolean | 当前 Kernel 固定为 false |
| status | enum | PENDING / IN_FLIGHT / PUBLISHED / FAILED / SUPERSEDED |
| attemptCount | integer | claim 次数 |
| availableAt | datetime | 下一次允许 claim 的时间 |
| claimToken | uuid | 本次 claim 的 fencing token |
| claimedBy | string | worker ID |
| claimedAt | datetime | claim 时间 |
| leaseExpiresAt | datetime | lease 到期后可被其他 worker reclaim |
| publishedAt | datetime | broker acknowledgement 后保存 PUBLISHED 的时间 |
| lastError | string | 最近一次 publish 错误，最多持久化 2000 字符 |
| createdAt | datetime | 创建时间 |
| updatedAt | datetime | 更新时间 |

`SUPERSEDED` 表示该 outbox row 已不应再发布，worker 不再领取。重派/取消只能失效
从未进入投递尝试、`attemptCount=0` 且 `lastError` 为空的 `PENDING/FAILED` ORDER；
`IN_FLIGHT`，以及任何曾尝试或保留错误证据的 `PENDING/FAILED` ORDER 都存在“可能
已经到车”的歧义，必须阻止重派/取消。人工 requeue 虽会把 attempt budget 重置为
0，但保留 `lastError`，因此不能绕过该防线。已分配且已有 persisted dispatch、
却缺少对应 ORDER outbox history 时也必须拒绝：缺行不是未投递证明。另一种
`SUPERSEDED` 来源是车辆已经
回传匹配的控制终态：尚未完成 transport publish 落库的同一 `INSTANT_ACTION` 会被
settle 为该终态，释放同车后续消息；已经 `PUBLISHED` 的控制行仍保持 `PUBLISHED`。
`PUBLISHED` ORDER 已到 broker，不能用数据库状态撤回，也不等价于向旧车辆发送
VDA5050 cancel。

`PUBLISHED` 只代表 MQTT transport/broker 已确认 publish，不代表 AMR 已接收或执行。车辆侧执行事实仍来自当前 dispatch：manufacturer/serial、assigned vehicle、`vdaOrderId`、精确的当前 `vdaOrderUpdateId` 和 aggregate route 中的 `(lastNodeId, lastNodeSequenceId)` 必须同时匹配；旧/未来 update、旧车辆、未知节点 occurrence 或 ID 相同但 sequence 不同的 state 不改变领域状态。非最终 fragment 到达末节点后订单保持 `ASSIGNED/WAITING_RMF_NAVIGATION`，只有 `rmfRouteComplete=true` 的当前 aggregate route 最终节点 occurrence 才能完成订单并释放车辆。回环/折返及重复 nodeId/edgeId 合法，均由 sequenceId 消除歧义。

该模型提供 at-least-once；worker 在 broker acknowledgement 后、保存 `PUBLISHED` 前退出时允许安全重复投递。`vdaOrderUpdateId` 按 `vdaOrderId` 跨车辆保持单调，因此 v1 -> v2 -> v1 的重派不会复用旧 update。

### ControlCommand

`control_commands` 保存一次业务控制意图的稳定身份和车辆确认终态。V0.59 contract
包含 `CANCEL_ORDER`、`START_PAUSE` 和 `STOP_PAUSE`；后两者可由 order route 或
active-order vehicle alias 创建，但 command 始终归属一个 order。cancel 仍为每单
唯一终止意图；pause/resume 允许多 cycle，不能再用
`UNIQUE(order_id, command_type)` 把同一 order 限制为一轮。

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | uuid | 数据库内部 ID |
| publicId | string | 对外/领域 command ID |
| orderId | uuid | 目标 TransportOrder |
| vehicleId | uuid | command 创建时的 assigned vehicle；安全本地取消时可为空 |
| commandType | enum | `CANCEL_ORDER` / `START_PAUSE` / `STOP_PAUSE` |
| commandSequence | int64 | 同一 order 内单调递增的 control sequence |
| requestScope | enum | `ORDER` / `VEHICLE`；记录公开请求入口，不改变 command 的 order ownership |
| actionId | string | VDA5050 instantAction 的稳定唯一 actionId |
| headerId | integer | 按车辆 `instantActions` topic 持久化单调递增；重试不重新分配 |
| vdaOrderId | string | command 创建时的 VDA identity snapshot；cancel 绑定 latest PUBLISHED，pause/resume 绑定 current deliverable dispatch |
| vdaOrderUpdateId | integer | 与上述 VDA snapshot 对应的精确 update |
| idempotencyKey | string | required key；order route 按 order scope、vehicle alias 按 vehicle scope exact replay |
| requestSha256 | string | endpoint + strict request 的内部 replay/conflict fence，不对外暴露 |
| reason | string | 持久化 operator reason |
| restoreOrderStatus | enum/null | START_PAUSE 保存的暂停前订单阶段 |
| restoreCurrentStep | string | START_PAUSE 保存且 pause 不得覆盖的业务进度文本 |
| restoreVehicleStatus | enum/null | START_PAUSE 保存的暂停前车辆阶段 |
| status | enum | `REQUESTED` / `FINISHED` / `FAILED` / `SUPERSEDED` |
| failureReason | string | FAILED 原因 |

`REQUESTED -> FINISHED/FAILED/SUPERSEDED` 是单向收敛。SUPERSEDED 只说明该业务
控制意图不再拥有聚合，不证明车辆执行过 action，也不自动把其 outbox row 置为
`SUPERSEDED`。cancel 以更大的 order-scoped command sequence 取得 generation 时，
旧 REQUESTED pause/resume 可逻辑失效，但旧 INSTANT_ACTION 仍保持 delivery phase 并
受同车 FIFO 约束，cancelOrder 不能越过它。车辆执行中的取消先把订单置为
`CANCEL_REQUESTED` 并保留车辆占用；ACK 以持久化 command 中的车辆、最新已发布
ORDER snapshot 和 `actionId` 为 fence，而不是以后可能变化的 current dispatch
update。`actionType` 在 VDA5050 state 中可以省略；若提供则必须为 `cancelOrder`。
匹配的 `FINISHED` 把订单置为 `CANCELED` 并解除订单占用，但它不证明车辆已经
卸载：`loaded` 原值必须保留，载货或 state 含 errors 时车辆进入
`MANUAL_REQUIRED`；`FAILED` 同样进入 `MANUAL_REQUIRED` 并保持占用。详细 fencing
和恢复规则见 `docs/20-durable-cancel-control.md`。

START_PAUSE 原子写入 `PAUSE_REQUESTED`、command 和 startPause INSTANT_ACTION；
只有 exact `FINISHED + paused=true` 才进入 `PAUSED`。STOP_PAUSE 从确认后的 PAUSED
开始并写入 `RESUME_REQUESTED`；只有 exact `FINISHED + paused=false` 才恢复该
pause cycle 保存的 order/current-step/vehicle snapshot。中间 action status 不等同于
ACK 完成，FAILED 保留 assignment 并转人工。command、outbox delivery 与车辆 ACK
是三条独立状态轴，详见 `docs/23-durable-pause-resume-control.md`。

vehicle alias 只解析 vehicle 当前拥有的非终态 order，并在同一 order-first 事务中调用
上述状态机。它不创建 vehicle-only command，也不通过本地字段把 idle vehicle 置为
暂停。`requestScope=VEHICLE` 的 exact replay 在重新解析当前 order 之前命中，因此
车辆后来换单时仍返回原 order/command，不能把旧 key 绑定给新 order。

安全本地取消同样不改写 `loaded`。若仍有 assigned vehicle 且 loaded=true，订单
可以在已证明 ORDER 从未尝试投递后结束，但车辆必须进入 `MANUAL_REQUIRED`，等待
现场确认物料事实。

## 6. 设备与资源

### Device

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 设备 ID |
| siteId | string | 场地 ID |
| code | string | 设备编码 |
| name | string | 设备名称 |
| type | enum | LIFT / DOOR / PLC / ASRS / CONVEYOR / ROBOT_ARM / SCANNER / SCALE / CALL_TERMINAL |
| status | enum | ONLINE / OFFLINE / ERROR / MAINTENANCE |
| adapterType | string | 适配器类型 |
| config | json | 设备配置 |

### ResourceReservation

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 预约 ID |
| resourceType | enum | LANE / ZONE / LIFT / DOOR / DEVICE |
| resourceId | string | 资源 ID |
| orderId | string | 订单 ID |
| vehicleId | string | 车辆 ID |
| status | enum | REQUESTED / RESERVED / OCCUPIED / RELEASED / FAILED |
| startTime | datetime | 开始时间 |
| endTime | datetime | 结束时间 |

## 7. 异常与恢复

### Incident

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 异常 ID |
| severity | enum | INFO / WARN / ERROR / CRITICAL |
| sourceType | enum | ORDER / VEHICLE / DEVICE / MAP / RMF / VDA5050 |
| sourceId | string | 来源 ID |
| status | enum | OPEN / RECOVERING / RESOLVED / MANUAL_REQUIRED |
| message | string | 异常描述 |
| createdAt | datetime | 创建时间 |
| resolvedAt | datetime | 解决时间 |

### RecoveryAttempt

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| id | string | 恢复尝试 ID |
| incidentId | string | 异常 ID |
| strategy | enum | RETRY_SAME_VEHICLE / REASSIGN_VEHICLE / REPLAN_ROUTE / WAIT_DEVICE / MANUAL |
| status | enum | RUNNING / SUCCEEDED / FAILED |
| startedAt | datetime | 开始时间 |
| completedAt | datetime | 完成时间 |
| result | json | 恢复结果 |
