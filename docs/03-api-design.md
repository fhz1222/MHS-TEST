# 接口 API 草案

## 1. API 设计原则

Host Interface 面向 WMS、MES、ERP、PLC、立库、输送线、机械臂和呼叫终端。上游系统不直接调用 Open-RMF，也不直接感知 VDA5050。

第一版 API 采用 HTTP JSON。内部事件可通过消息队列实现，回调采用 HTTP webhook。

## 2. 认证与通用约定

### 2.1 Header

```http
Authorization: Bearer <token>
Content-Type: application/json
Idempotency-Key: <unique-request-id>
```

Bearer 是产品边缘契约，由生产 API Gateway / reverse proxy 在请求进入可信服务网络前
校验。当前 PoC 的 C++ Kernel、Map Service 和 Map Authoring Service 直连监听器尚未
内置认证或 TLS，只能绑定 loopback 或受控私网，不得直接暴露到不可信网络。OpenAPI
中的全局 `bearerAuth` 描述网关后的产品入口，不代表内部进程已经实现认证。
V0.59 产品 Gateway 对 order 和 active-order vehicle pause/resume 都要求
`transport-order.pause`，cancel 要求独立 `transport-order.cancel`；两项权限互不
隐含。direct Kernel 仍只信任服务网，不能因 OpenAPI 声明了权限就直接暴露端口。

### 2.2 通用响应

```json
{
  "success": true,
  "data": {},
  "error": null,
  "requestId": "req_001"
}
```

错误响应：

```json
{
  "success": false,
  "data": null,
  "error": {
    "code": "ORDER_NOT_FOUND",
    "message": "Transport order not found"
  },
  "requestId": "req_001"
}
```

## 3. 搬运单接口

### 3.1 创建搬运单

```http
POST /api/v1/transport-orders
```

请求：

```json
{
  "externalOrderId": "WMS-20260802-0001",
  "sourceSystem": "WMS",
  "siteCode": "SITE_DEMO",
  "pickupLocationCode": "PICK-01",
  "dropoffLocationCode": "DROP-01",
  "materialType": "raw_material",
  "carrierType": "box",
  "priority": 50,
  "expectedStartTime": "2026-08-02T10:00:00+08:00",
  "deadline": "2026-08-02T10:15:00+08:00",
  "callbackUrl": "https://wms.example.com/amr/callback",
  "actions": [
    {
      "type": "SCAN",
      "phase": "PICKUP",
      "required": true
    },
    {
      "type": "WEIGH",
      "phase": "PICKUP",
      "required": false
    }
  ],
  "customFields": {
    "batchNo": "BATCH-001"
  }
}
```

响应：

```json
{
  "success": true,
  "data": {
    "orderId": "to_001",
    "status": "ACCEPTED",
    "siteCode": "SITE_DEMO",
    "mapVersion": "0.1.0",
    "sourceSha256": "32f2a3e6ef21ec888c9638d3383332c8cdcce6e8f24d6dd6e486904e492e040b",
    "manifestSha256": "<64-lowercase-hex>",
    "mapActivationGeneration": 1
  },
  "error": null,
  "requestId": "req_001"
}
```

### 3.2 查询搬运单

```http
GET /api/v1/transport-orders/{orderId}
```

响应：

```json
{
  "success": true,
  "data": {
    "orderId": "to_001",
    "externalOrderId": "WMS-20260802-0001",
    "status": "GOING_TO_PICKUP",
    "assignedVehicleId": "amr_001",
    "siteCode": "SITE_DEMO",
    "mapVersion": "0.1.0",
    "sourceSha256": "32f2a3e6ef21ec888c9638d3383332c8cdcce6e8f24d6dd6e486904e492e040b",
    "manifestSha256": "<64-lowercase-hex>",
    "mapActivationGeneration": 1,
    "pickupLocationCode": "PICK-01",
    "dropoffLocationCode": "DROP-01",
    "progress": {
      "currentStep": "MOVE_TO_PICKUP",
      "currentNodeId": "N-1001",
      "currentNodeSequenceId": 2,
      "completedSteps": 1,
      "totalSteps": 5
    }
  },
  "error": null,
  "requestId": "req_002"
}
```

PostgreSQL runtime 模式下建议显式传 `siteCode`。repository 只从该 Site 的 active
map 解析 pickup/dropoff，并在创建时钉住 map version/manifest/generation；后续目录
发布或激活不会让既有订单漂移。查询响应回显该 runtime identity。

`progress.currentNodeId` 必须与 `progress.currentNodeSequenceId` 成对解释；尚无可信
节点进度时 sequence 为 `-1`。路线允许回环/折返并重复使用 nodeId/edgeId，具体
节点或边 occurrence 由 sequenceId 区分。

### 3.3 取消搬运单

```http
POST /api/v1/transport-orders/{orderId}/cancel
```

请求：

```json
{
  "reason": "Canceled by WMS"
}
```

已下发到车辆的订单不会在 HTTP 返回时立即变成 `CANCELED`。Kernel 以同一
PostgreSQL 事务保存 `CANCEL_REQUESTED`、稳定 `ControlCommand` 和
`messageType=INSTANT_ACTION` outbox row；成功返回 `202`：

```json
{
  "success": true,
  "data": {
    "order": {
      "orderId": "to_001",
      "status": "CANCEL_REQUESTED",
      "assignedVehicleId": "sim_amr_001"
    },
    "publish": {
      "mode": "postgres-outbox",
      "topic": "vda5050/v3/demo/sim-001/instantActions",
      "messageId": "msg_001",
      "deliveryPhase": "PENDING"
    },
    "actionId": "action_cancel_001",
    "idempotentReplay": false
  },
  "error": null,
  "requestId": "req_003"
}
```

exact retry（包括 Kernel 重启后）返回相同 `actionId` 和 `messageId`，并把
`idempotentReplay` 置为 true。匹配的车辆 `instantActionStates.FINISHED` 才把
订单置为 `CANCELED`、跳过未完成 step 并释放车辆；`FAILED` 进入
`MANUAL_REQUIRED` 且保留车辆占用。普通 node final state 在
`CANCEL_REQUESTED` 期间不能完成订单。

只有不存在 `PUBLISHED` ORDER，存在可核验的当前 ORDER outbox history，且所有可失效 ORDER 都是尚未尝试、
`attempt_count=0`、无 `last_error` 的 `PENDING/FAILED`，才可安全本地取消；此时
`publish=null`，但仍保存并返回稳定 FINISHED control receipt。本地取消也保留
车辆 `loaded`；载货车辆解除订单 assignment 后进入 `MANUAL_REQUIRED`。订单不存在返回
`404 ORDER_NOT_FOUND`；订单已完成或状态不允许取消返回
`409 ORDER_CANCEL_NOT_ALLOWED`。存在 `IN_FLIGHT`，或任何曾尝试/保留错误证据的
`PENDING/FAILED` ORDER 时返回 `409 VDA5050_OUTBOX_DELIVERY_UNCERTAIN`，且不提交
部分状态；已分配且有 persisted dispatch、但缺少对应 ORDER outbox history 时也
返回该冲突，因为缺失历史不能证明未投递。人工 requeue 保留 `last_error`，不能
绕过此限制。

`PUBLISHED` 只代表 broker acknowledgement，不代表车辆已经停止。完整状态机、
identity fencing 和 Open-RMF cancel 边界见
`docs/20-durable-cancel-control.md`。

### 3.4 暂停搬运单

```http
POST /api/v1/transport-orders/{orderId}/pause
Idempotency-Key: <required-visible-ascii-key>
```

请求：

```json
{
  "reason": "Manual pause"
}
```

order route 只接受 strict reason body。首次请求在同一事务中保存
`PAUSE_REQUESTED`、`ControlCommand(START_PAUSE)` 和不可变 VDA5050 3.0
`startPause` INSTANT_ACTION，返回 `202`。完全相同的 key/request 在新 command
eligibility 之前 exact replay，返回 `200` 并复用 command sequence、action、header、
message 和 payload。相同 key 改正文或 endpoint 返回
`409 IDEMPOTENCY_KEY_CONFLICT`。其 command 返回 `requestScope=ORDER`。

响应同时返回 `order`、`command`、`publish`、`vehicleAckPhase` 和
`idempotentReplay`。`publish.deliveryPhase=PUBLISHED` 只代表 broker PUBACK；只有
bound vehicle 的 exact actionId、合法 `startPause`、`FINISHED` 和同帧
`paused=true` 才使订单进入 `PAUSED`。FAILED 保留 assignment 并进入
`MANUAL_REQUIRED`。

### 3.5 恢复搬运单

```http
POST /api/v1/transport-orders/{orderId}/resume
Idempotency-Key: <required-visible-ascii-key>
```

resume 同样要求 strict `{reason}`。只有车辆已经确认的 `PAUSED` order 可创建
`ControlCommand(STOP_PAUSE)` 和标准 `stopPause`，首次返回
`RESUME_REQUESTED + 202`。车辆 exact `FINISHED + paused=false` 后才恢复同一 pause
cycle 保存的 order status、current step 和 vehicle status，不能硬编码为
`ASSIGNED/EXECUTING`。多轮 pause/resume 由 order-scoped `commandSequence` 区分。

```http
GET /api/v1/transport-orders/{orderId}/control-commands/{commandId}
```

GET 只读取该 command 当前的 command/publish/vehicle-ACK 三轴 receipt，不 publish、
retry 或 supersede。详细状态机、错误码、cancel-wins 和验收边界见
`docs/23-durable-pause-resume-control.md`。

cancel-wins 通过更大的 command sequence 切换业务 generation：旧 REQUESTED
pause/resume command 可显示 `SUPERSEDED`。只有 `attempt_count=0`、无 `last_error`
且仍为 `PENDING/FAILED` 的 delivery 可在同一 cancel 事务内安全撤回；任何已尝试、
在途、已发布或带错误证据的 delivery 仍须遵守同车 FIFO，后入队的 cancelOrder
不能越过旧 action。因此不能把 command phase 当成 publish phase。

### 3.6 重派搬运单

```http
POST /api/v1/transport-orders/{orderId}/reassign
```

请求：

```json
{
  "vehicleId": "sim_amr_002"
}
```

当前 C++ HTTP 接口只支持显式目标车辆，不实现 `AUTO`、`SAME_FLEET` 或 `excludeVehicleIds` 请求策略；自动选择备用车属于 Kernel 内部任务失败恢复流程。缺失或空 `vehicleId` 返回 `400 VALIDATION_ERROR`。

成功返回 `202`，`data` 是 Kernel dispatch outcome：包含新的 `dispatch`、`publish.messageId`/`deliveryPhase` 和 `idempotentReplay`，不是单独的 TransportOrder envelope。

PostgreSQL outbox 模式下，重派与旧 command 失效、新 route/order update 入队处于
同一聚合事务。Kernel 只把从未尝试、`attempt_count=0` 且无 `last_error` 的
`PENDING/FAILED` ORDER 标记为 `SUPERSEDED`；`IN_FLIGHT`，以及任何曾尝试或保留
错误证据的 `PENDING/FAILED` ORDER 都按交付不确定拒绝本次重派。已分配且有
persisted dispatch、但没有对应 ORDER outbox history 时同样拒绝。新 command 的
`orderUpdateId` 按同一 VDA5050 `orderId` 跨车辆单调递增，即使车辆序列为
v1 -> v2 -> v1 也不会回退或复用 update。

`PUBLISHED` 的旧车消息已到 broker，数据库不能撤回；重派结果不能解释为旧车已取消。需要停止旧车时仍必须走明确的 VDA5050 cancel/状态对账流程。

当前 C++ HTTP 边界中，订单不存在返回 `404 ORDER_NOT_FOUND`；目标车辆不可用，
或旧 ORDER 处于上述任一交付不确定状态时返回
`409 ORDER_REASSIGN_NOT_ALLOWED`。后者只表示本次聚合未提交；必须先对账/处理
阻断条件，不能仅靠 requeue 后重试来假设旧车未收到命令。

### 3.7 修改优先级

```http
PATCH /api/v1/transport-orders/{orderId}/priority
```

请求：

```json
{
  "priority": 90,
  "reason": "Urgent order"
}
```

## 4. 状态回调

### 4.1 搬运单状态回调

系统向上游 callbackUrl 推送：

```json
{
  "eventId": "evt_001",
  "eventType": "ORDER_STATUS_CHANGED",
  "occurredAt": "2026-08-02T10:01:00+08:00",
  "orderId": "to_001",
  "externalOrderId": "WMS-20260802-0001",
  "status": "ASSIGNED",
  "assignedVehicleId": "amr_001",
  "message": "Order assigned to vehicle"
}
```

### 4.2 关键状态

必须回调：

- ACCEPTED
- ASSIGNED
- GOING_TO_PICKUP
- PICKING
- GOING_TO_DROPOFF
- DROPPING
- COMPLETED
- CANCELED
- FAILED
- MANUAL_REQUIRED

## 5. 车辆接口

### 5.1 查询车辆列表

```http
GET /api/v1/vehicles
```

响应：

```json
{
  "success": true,
  "data": {
    "items": [
      {
        "vehicleId": "amr_001",
        "fleetId": "fleet_a",
        "status": "EXECUTING",
        "connectionStatus": "ONLINE",
        "batteryLevel": 72,
        "floorCode": "F1",
        "x": 12.3,
        "y": 45.6,
        "yaw": 1.57,
        "currentOrderId": "to_001"
      }
    ]
  },
  "error": null,
  "requestId": "req_003"
}
```

### 5.2 Active-order vehicle pause/resume

```http
POST /api/v1/vehicles/{vehicleId}/pause
POST /api/v1/vehicles/{vehicleId}/resume
Idempotency-Key: <required-visible-ascii-key>
Content-Type: application/json

{"reason":"Operator requested active-order control"}
```

V0.59 将这两个路径公开为 durable active-order workflow alias。新请求只在 vehicle
存在、在线、拥有当前非终态 order，且 `vehicle.currentOrderId` 与
`order.assignedVehicleId` 双向一致时成立。pause/resume 的 order eligibility、snapshot、
command sequence、outbox、VDA5050 action 和车辆 ACK reducer 都复用 3.4/3.5；响应也
复用 `KernelOrderControlRequestEnvelope`，但 command 为 `requestScope=VEHICLE`。
首次 durable commit 返回 202，exact replay 返回 200。

vehicle key 按 vehicle + endpoint + strict reason 绑定，且 replay lookup 必须早于当前
active-order 解析。因此同一 vehicle/key 即使在原 order 结束并换单后重放，也返回原
order、command、action/header/message 和当前三轴 phase，不会在新 order 上创建控制。
key 绑定不同 endpoint/reason 返回 `IDEMPOTENCY_KEY_CONFLICT`。

稳定错误包括 `VEHICLE_NOT_FOUND`、`VEHICLE_CONTROL_NO_ACTIVE_ORDER`、
`VEHICLE_CONTROL_OWNERSHIP_CONFLICT`、`VEHICLE_CONTROL_IN_PROGRESS`、
`VEHICLE_PAUSE_NOT_ALLOWED`、`VEHICLE_RESUME_NOT_ALLOWED`、
`VEHICLE_CONTROL_VEHICLE_OFFLINE` 和
`DURABLE_VEHICLE_CONTROL_UNAVAILABLE`、
`VEHICLE_CONTROL_OUTBOX_HISTORY_NOT_FOUND`、
`VEHICLE_CONTROL_OUTBOX_MESSAGE_NOT_FOUND`。有未决 command 时
`VEHICLE_CONTROL_IN_PROGRESS` 优先于一般 resume eligibility；
`VEHICLE_RESUME_NOT_ALLOWED` 表示没有未决 control、但 active order 未确认 PAUSED 或
快照不可信。所有拒绝都不做本地 order/vehicle 状态翻转。idle vehicle pause、独立
vehicle pause session 和 Operations UI mutation 仍不在当前产品接口内。

### 5.3 人工放行

```http
POST /api/v1/vehicles/{vehicleId}/release
```

请求：

```json
{
  "incidentId": "inc_001",
  "reason": "Area confirmed clear"
}
```

### 5.4 设置维护模式

```http
POST /api/v1/vehicles/{vehicleId}/maintenance
```

请求：

```json
{
  "enabled": true,
  "reason": "Battery inspection"
}
```

## 6. 地图接口

当前 runtime 读接口与无状态草稿校验由 C++ `amr_map_service` 提供。进程通过
`MAP_SITE_CODE` 绑定一个 Site，启动时从 `site_map_runtime` 解析 ACTIVE pointer，并严格加载该
version 的 manifest bundle。这里的“当前地图”特指 ACTIVE runtime identity，
不是仅处于 `PUBLISHED` 目录状态的版本。

V0.54/P5A-E 的独立 C++ `amr_map_authoring_service` 负责同一配置 Site 下持久化
immutable source version、列出 catalog、读取 exact canonical source，以及显式同步
编译 persisted DRAFT、严格读取 compiled candidate、生成 ACTIVE-baseline impact review
并执行 confirmed catalog publish。
它需要 PostgreSQL/libpq，默认监听 `127.0.0.1:8085`，可用
`MAP_AUTHORING_SERVICE_HOST/PORT` 调整；`MAP_AUTHORING_CREATED_BY` 记录创建者；
`MAP_AUTHORING_ARTIFACT_ROOT` 是所有实例必须共享且配置一致的绝对 POSIX mount。
`GET /healthz` 返回服务健康和配置的 `siteCode`。该进程只在 impact review 中读取并
严格校验 ACTIVE bundle；catalog publish 不修改 ACTIVE runtime。它不暴露 activate 或
rollback，Publish 与 Activate 是两个独立动作。

V0.55/P5A-F1 另增独立 `amr_map_activation_service`，默认只监听
`127.0.0.1:8086`，前缀固定为 `/api/v1/map-runtime`。它只提供 durable maintenance
window、admission gate、point-in-time activation readiness 和既有 activation ledger
历史；当时没有 Activate/rollback HTTP action。V0.56/P5A-F2A 在同一服务增加严格的
window-scoped durable activation-command POST，但仍不 reload runtime、不收集 instance
ACK、不自动 Close。V0.57/P5A-F2B 再增加 fixed single Map Service live probe、durable
verification receipt 与 Close gate。V0.60/P5A-F2C 再增加 configured-Site receipt
history/detail、server-owned database-clock freshness 与 expired Close gate，但 Adapter 仍只有
外部 evidence。公开 `GET /healthz` 只返回
`service/health` liveness，不暴露配置 Site，也不证明 PostgreSQL 或 artifact ready。
除此以外，GET 必须具有 `map.maintenance.read`，Open/Close POST 必须具有
`map.maintenance.operate`，activation-command POST 必须具有独立
`map.activation.execute`，runtime-verification POST 必须具有独立
`map.runtime.verify`；四项权限互不隐含。服务按原始 Bearer token 的 SHA-256 从严格
配置中选择 principal，并且只把 principal `subject` 作为 actor；正文和普通转发 header
都不能指定 actor。

### 6.1 查询当前 Runtime 地图

```http
GET /api/v1/maps/current
```

响应：

```json
{
  "success": true,
  "data": {
    "mapVersionId": "map_v1",
    "siteCode": "SITE_DEMO",
    "mapVersion": "0.1.0",
    "status": "PUBLISHED",
    "sourceSha256": "32f2a3e6ef21ec888c9638d3383332c8cdcce6e8f24d6dd6e486904e492e040b",
    "compilerVersion": "mhs-map-compiler/0.2.0",
    "manifestSha256": "<64-lowercase-hex>",
    "activationGeneration": 1,
    "uiMapUrl": "/api/v1/maps/current/ui-map"
  },
  "error": null,
  "requestId": "req_map_cpp"
}
```

响应不暴露服务端 manifest/artifact 绝对路径。`manifestSha256` 和
`activationGeneration` 是当前进程加载地图的 runtime fence；`status` 只描述
catalog 状态，不替代 ACTIVE pointer。发布新候选后、执行 activation 前，旧 ACTIVE
version 合法地处于 `ARCHIVED`，读接口仍必须继续服务该 generation。

### 6.2 查询当前 UI 地图

```http
GET /api/v1/maps/current/ui-map
```

响应的 `data.runtime` 与 6.1 完全相同，`data.uiMap` 是经 strict bundle loader
校验过的 compiler 0.2 `mhs.ui-map/v1` 产物：

```json
{
  "success": true,
  "data": {
    "runtime": {
      "mapVersionId": "map_v1",
      "siteCode": "SITE_DEMO",
      "mapVersion": "0.1.0",
      "status": "PUBLISHED",
      "sourceSha256": "32f2a3e6ef21ec888c9638d3383332c8cdcce6e8f24d6dd6e486904e492e040b",
      "compilerVersion": "mhs-map-compiler/0.2.0",
      "manifestSha256": "<64-lowercase-hex>",
      "activationGeneration": 1,
      "uiMapUrl": "/api/v1/maps/current/ui-map"
    },
    "uiMap": {
      "schemaVersion": "mhs.ui-map/v1",
      "compilerVersion": "mhs-map-compiler/0.2.0",
      "site": {
        "code": "SITE_DEMO",
        "name": "Demo Site",
        "timezone": "Asia/Shanghai"
      },
      "mapVersion": "0.1.0",
      "sourceSha256": "32f2a3e6ef21ec888c9638d3383332c8cdcce6e8f24d6dd6e486904e492e040b",
      "floors": [],
      "waypoints": [],
      "sourceLanes": [],
      "directedLanes": [],
      "locations": []
    }
  },
  "error": null,
  "requestId": "req_map_cpp"
}
```

前端必须把 `runtime` 和 `uiMap` 作为同一个 fenced snapshot 消费，至少交叉核对
Site、map version、source SHA 和 compiler version，不能把缓存 artifact 与另一代
runtime metadata 混用。

若所配置 Site 尚无 ACTIVE pointer，三个 runtime 地图读接口均返回
`404 MAP_RUNTIME_NOT_FOUND`；`/healthz` 仍可用于确认 Map Service 已启动且
`activeMapLoaded=false`。数据库记录存在但 strict bundle 或 identity 不一致则启动
失败，不能把损坏状态降级成空地图。

### 6.3 查询当前 Runtime 地图站点

```http
GET /api/v1/maps/current/locations
```

查询参数：

```text
type=PICKUP
floorCode=F1
enabled=true
```

每项来自同一个 strict bundle 中的 Location 及其绑定 Waypoint，包含
`code/name/type/floorCode/x/y/enabled/waypointCode`。`locationId` 仅为可选实现
identity，客户端不得依赖它；业务映射使用稳定的 `code` 和 `waypointCode`。

三个查询参数均可省略；`enabled` 只接受 `true` 或 `false`，未知或重复参数返回
`400 VALIDATION_ERROR`。地图读路径只接受 GET。

### 6.4 校验本地 `mhs.map/v1` 草稿

```http
POST /api/v1/maps/validate
Content-Type: application/json
```

请求体是本地文件导入或粘贴得到的原始 `mhs.map/v1` JSON。客户端不能先解析再
序列化，因为 C++ compiler 的严格 parser 需要看到原始字节才能拒绝重复 key。
校验错误是正常领域结果，返回 HTTP `200`：

```json
{
  "success": true,
  "data": {
    "valid": true,
    "issues": [],
    "canonicalSource": "<compiler-canonical mhs.map/v1 JSON>",
    "sourceSha256": "<64-lowercase-hex>",
    "compilerVersion": "mhs-map-compiler/0.2.0"
  },
  "error": null,
  "requestId": "req_map_validate"
}
```

每个 issue 必须包含 `code/path/severity/message`，severity 只允许 `WARNING` 或
`ERROR`。`valid=false` 时 `canonicalSource/sourceSha256` 都为 `null`；仅有 WARNING
时仍为 valid。草稿 `site.code` 必须等于 Map Service 的 `MAP_SITE_CODE`，否则以
`SITE_SCOPE_MISMATCH` 返回 `valid=false`。正文超过 4 MiB 返回 `413`，非
`application/json` 返回 `415`。

校验资源边界为 JSON depth/event `32/250000`、Floor/Waypoint/Lane/Location
`256/20000/40000/20000`、单个/总 properties `64 KiB/1 MiB`、canonical source
`4 MiB` 和最多 `256` 个 issue；超出后 fail closed，issue 截断以
`ISSUE_LIMIT_EXCEEDED` 表示。共享 C++ HTTP listener 的 header/body 上限为
`64 KiB/4 MiB`，读写各有 5 秒绝对 deadline，并拒绝畸形 request-line、非法/重复
header 与 Transfer-Encoding。当前 listener 为单线程且 socket deadline 不终止已开始
的 compiler CPU 工作，因此部署必须使用 Release 构建并在入口配置并发/速率限制。

该接口无状态，不写 PostgreSQL/artifact，不执行 compile、import、publish、activate
或 rollback。它也不从 `mhs.ui-map/v1` 逆推源模型；本地校验不能证明
`baseVersion` 已存在或 Site Floor 主数据与数据库兼容。

### 6.5 保存 immutable 地图草稿

```http
POST /api/v1/maps/versions
Content-Type: application/json
X-Map-Source-Sha256: <64-lowercase-hex canonical SHA-256>
```

请求体是当前权威校验结果对应的 `mhs.map/v1` source。Map Studio 发送
`canonicalSource` exact bytes；服务端不会信任浏览器凭据，而是再次使用同一个严格
parser 校验正文、生成 server canonical source 并计算 SHA-256。只有领域校验有效、
`site.code` 等于服务配置的 `MAP_SITE_CODE`，且 header 与 server canonical SHA
完全一致时才进入 PostgreSQL transaction。新建版本总是 `DRAFT`。成功响应示例：

```json
{
  "success": true,
  "data": {
    "mapVersionId": "11111111-2222-4333-8444-555555555555",
    "siteCode": "SITE_DEMO",
    "mapVersion": "0.2.0",
    "mapName": "layout update",
    "status": "DRAFT",
    "sourceSha256": "<64-lowercase-hex>",
    "idempotentReplay": false,
    "sourceUrl": "/api/v1/maps/versions/11111111-2222-4333-8444-555555555555/source"
  },
  "error": null,
  "requestId": "req_map_authoring_cpp"
}
```

首次保存返回 `201`；同一 Site/version、SHA、JSONB payload 和 exact canonical 文本的
重放返回原 `mapVersionId`、HTTP `200` 和 `idempotentReplay=true`，不改变既有状态。
同一 Site/version 的任何不同 source identity 返回 `409 MAP_VERSION_CONFLICT`，绝不
覆盖。缺失或非法 SHA header 返回 `400 SOURCE_IDENTITY_REQUIRED`；header 与服务端
canonical SHA 不同返回 `412 SOURCE_IDENTITY_MISMATCH`；权威校验无效（包括 Site
不匹配）返回 `422 MAP_SOURCE_INVALID` 及稳定 issues。正文超过 4 MiB 返回 `413`，
非 `application/json`（仅允许可选 UTF-8 charset）返回 `415`。

### 6.6 查询 Site 地图版本 catalog

```http
GET /api/v1/maps/versions
```

响应 `data.items` 列出配置 Site 中已有 source SHA identity 的
`DRAFT/VALIDATED/PUBLISHED/ARCHIVED` 版本，按 `createdAt DESC, mapVersionId DESC`
稳定排序。没有 `sourceSha256` 的 pre-compiler seed row 不属于 authoring catalog；已有
SHA 但缺 exact canonical bytes 的 legacy row 仍会列出。每项包含 `mapVersionId`、
`siteCode`、`mapVersion`、`mapName`、`status`、`sourceSha256`、`sourceAvailable`、
`sourceUrl`、`createdBy`、`createdAt`、nullable `compilerVersion` 和 nullable
`manifestSha256`，不在 catalog 正文中内嵌 canonical source，也不暴露 artifact URI。

`sourceAvailable` 只表示数据库保存了可核验的 exact canonical bytes；它不表示已经
compile、publish 或 ACTIVE。迁移前版本可因缺少 exact source 而为 `false`。

### 6.7 重新读取 persisted canonical source

```http
GET /api/v1/maps/versions/{mapVersionId}/source
```

成功响应包含 6.6 的版本摘要以及 `canonicalSource`。repository 以配置 Site 和 UUID
共同查找，服务在返回前重新计算 exact UTF-8 文本的 SHA-256 并与
`sourceSha256` 核对；数据库 identity 不一致时 fail closed 为 `500 INTERNAL_ERROR`。
目标不属于配置 Site 或不存在时返回 `404 MAP_VERSION_NOT_FOUND`。

`sourceCanonical` 是 V0.52 新增的 exact bytes 载体，数据库同时约束其 octet length
不超过 4 MiB、`source_canonical::jsonb = source_payload`，以及
`encode(digest(convert_to(source_canonical, 'UTF8'), 'sha256'), 'hex') =
source_sha256::text`。历史行允许该列为
`NULL`；此时返回 `409 MAP_SOURCE_BYTES_UNAVAILABLE`，调用方必须用原始 source 做
exact replay，不能从 JSONB 重新序列化来伪造 canonical bytes。只有 replay 的
Site/version、SHA、JSONB payload 全部匹配且现有列为 `NULL` 时，repository 才安全
回填；已有非空 canonical 文本从不覆盖。

### 6.8 编译 persisted DRAFT

```http
POST /api/v1/maps/versions/{mapVersionId}/compile
X-Map-Source-Sha256: <64-lowercase-hex persisted source SHA-256>
```

请求没有 body，也不接受 artifact output path 或 compile options。服务只按配置 Site
和 UUID 读取数据库 exact `sourceCanonical`，重新运行严格 parser，并复核
Site/version/source SHA。legacy row 没有 exact bytes、header identity 不匹配、状态或
既有 artifact identity 冲突均 fail closed。

Compiler 0.2 使用固定默认 options 同步生成 RMF、VDA5050、UI、Gazebo 和 manifest。
服务要求 `MAP_AUTHORING_ARTIFACT_ROOT` 是绝对路径；所有实例必须使用同一个绝对
POSIX mount 和相同 compiler 配置。输出目录只能由服务推导为 root 下的
UUID/compiler-token/source-SHA 路径。客户端不能选择或覆盖路径，响应也不返回绝对
URI。五产物通过临时 sibling 目录和原子 rename 发布；只有成功后，repository 才在
短 transaction 中复核 DRAFT 的 source identity、要求原 artifact 字段为空、保存
compiler/manifest/五 URI 并转为 `VALIDATED`。

成功新转换和 exact replay 都返回 HTTP `200`：

```json
{
  "success": true,
  "data": {
    "mapVersionId": "11111111-2222-4333-8444-555555555555",
    "siteCode": "SITE_DEMO",
    "mapVersion": "0.2.0",
    "mapName": "layout update",
    "status": "VALIDATED",
    "sourceSha256": "<64-lowercase-hex>",
    "compilerVersion": "mhs-map-compiler/0.2.0",
    "manifestSha256": "<64-lowercase-hex>",
    "idempotentReplay": false
  },
  "error": null,
  "requestId": "req_map_authoring_cpp"
}
```

exact metadata replay 可返回已经前进到 `VALIDATED/PUBLISHED/ARCHIVED` 的 current
status 且 `idempotentReplay=true`，绝不倒退。artifact 写入或最终数据库事务失败时，
版本保持 `DRAFT`；已原子落盘的相同 bundle 保留供 exact retry，内容不同的既有目录
返回冲突且不覆盖。该 synchronous PoC listener 单线程，5 秒 socket deadline 不中断
已开始的 compiler CPU 工作；生产入口必须做并发、速率和请求 deadline 治理。

### 6.9 读取 strict compiled candidate UI map

```http
GET /api/v1/maps/versions/{mapVersionId}/ui-map
X-Map-Source-Sha256: <64-lowercase-hex>
X-Map-Manifest-Sha256: <64-lowercase-hex>
```

服务从配置 Site 的 catalog 读取完整 compiled identity，只接受具备完整五产物的
`VALIDATED/PUBLISHED/ARCHIVED` version。它要求 artifact URI 精确等于 server-owned
UUID/compiler-token/source-SHA 目录的五个规范路径，再由 strict bundle loader 验证
manifest raw SHA、逐产物 digest、跨产物 topology 和 catalog identity。返回值不含
绝对路径：

```json
{
  "success": true,
  "data": {
    "candidate": {
      "mapVersionId": "11111111-2222-4333-8444-555555555555",
      "siteCode": "SITE_DEMO",
      "mapVersion": "0.2.0",
      "mapName": "layout update",
      "status": "VALIDATED",
      "sourceSha256": "<64-lowercase-hex>",
      "compilerVersion": "mhs-map-compiler/0.2.0",
      "manifestSha256": "<64-lowercase-hex>"
    },
    "uiMap": {
      "schemaVersion": "mhs.ui-map/v1",
      "compilerVersion": "mhs-map-compiler/0.2.0",
      "site": {
        "code": "SITE_DEMO",
        "name": "Demo Site",
        "timezone": "Asia/Shanghai"
      },
      "mapVersion": "0.2.0",
      "sourceSha256": "<64-lowercase-hex>",
      "floors": [],
      "waypoints": [],
      "sourceLanes": [],
      "directedLanes": [],
      "locations": []
    }
  },
  "error": null,
  "requestId": "req_map_authoring_cpp"
}
```

缺失/非法 header 分别返回 `400 SOURCE_IDENTITY_REQUIRED` 或
`400 MANIFEST_IDENTITY_REQUIRED`；与 catalog 不同返回
`412 SOURCE_IDENTITY_MISMATCH` / `412 MANIFEST_IDENTITY_MISMATCH`。DRAFT 或不完整
compiled metadata 返回 `409 MAP_VERSION_NOT_COMPILED`，并发 snapshot 漂移返回
`409 MAP_SNAPSHOT_CHANGED`，strict artifact 损坏返回
`500 MAP_ARTIFACT_INTEGRITY_ERROR`。

### 6.10 审阅相对 ACTIVE 的确定性影响

```http
GET /api/v1/maps/versions/{mapVersionId}/impact
X-Map-Source-Sha256: <64-lowercase-hex>
X-Map-Manifest-Sha256: <64-lowercase-hex>
```

该端点不接受 query；P5A-E 只能比较 candidate 与当前 ACTIVE，不能由客户端指定任意
baseline。服务在同一稳定 snapshot 内严格加载 candidate、ACTIVE（若存在）和与二者
不同的 current PUBLISHED bundle。`baseline` 是 ACTIVE catalog identity 加正整数
`activationGeneration`；它可以因为另一版本刚被 publish 而具有 `ARCHIVED` catalog
status。`currentPublished` 独立表示当前目录 PUBLISHED version，两者均可为 `null`。

响应 `policyVersion=mhs.map-impact/v1`，`level` 为
`NONE/SOFT/MEDIUM/HARD`。`summary` 对 `floors/waypoints/sourceLanes/
directedLanes/locations` 固定返回 `before/after/added/removed/modified`，对
`projection` 返回 `changed`。`changes` 按 entity type、id、change type 和 fields
确定性排序，每项包含 `entityType/entityId/changeType/level/fields`；最多返回 256 项，
完整数量由 `totalChanges` 给出，超限时 `changesTruncated=true`。

`impactSha256` 是服务对完整、未截断 review 的 canonical JSON 计算的 SHA-256，绑定
policy、candidate、ACTIVE generation、current PUBLISHED、`publishEligible`、summary
和全部 changes。`publishEligible` 只在 candidate 当前为 `VALIDATED` 时为 true；
PUBLISHED candidate 仍可被读取，但仅能走 exact replay。读取前后 candidate、ACTIVE
或 current PUBLISHED 任一漂移都会返回 `409 MAP_SNAPSHOT_CHANGED`，调用方必须重取。
该接口只读，不发布，也不修改 runtime。

### 6.11 Confirmed catalog publish

```http
POST /api/v1/maps/versions/{mapVersionId}/publish
Content-Type: application/json
X-Map-Source-Sha256: <candidate source SHA>
X-Map-Manifest-Sha256: <candidate manifest SHA>
```

请求体必须恰好包含三个字段；缺字段、未知字段、重复 JSON key、非法 UUID/SHA 或非正
generation 均以 `400 PUBLISH_CONFIRMATION_REQUIRED` 拒绝。没有 operator reason、actor
或 client timestamp 字段：

```json
{
  "impactSha256": "<GET impact returned digest>",
  "expectedActive": {
    "mapVersionId": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
    "sourceSha256": "<64-lowercase-hex>",
    "manifestSha256": "<64-lowercase-hex>",
    "activationGeneration": 7
  },
  "expectedPublished": {
    "mapVersionId": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
    "sourceSha256": "<64-lowercase-hex>",
    "manifestSha256": "<64-lowercase-hex>"
  }
}
```

如果 review 的对应值为 `null`，confirmation 也必须显式传 `null`。首次 publish 只接受
exact `VALIDATED` candidate。服务重新执行 strict candidate/impact review，复核
`impactSha256`、ACTIVE identity+generation 与 current PUBLISHED identity；repository
随后在 Site 级 transaction/lock 下再次 CAS 两个 expected identity，原子归档旧
PUBLISHED 并把 target 改为 PUBLISHED。任何 fence 过期都不产生部分状态：impact、
ACTIVE、PUBLISHED 分别返回 `412 MAP_IMPACT_STALE`、
`412 MAP_RUNTIME_PRECONDITION_FAILED`、`412 MAP_CATALOG_PRECONDITION_FAILED`。
非 VALIDATED 返回 `409 MAP_VERSION_NOT_VALIDATED`，lifecycle/CAS 冲突返回
`409 MAP_PUBLICATION_CONFLICT`。

target 已经以 exact source/manifest identity 处于当前 PUBLISHED 时，repository 先
返回 `idempotentReplay=true`，不要求旧 impact/CAS fence 仍新鲜。成功 receipt 固定为：

```json
{
  "success": true,
  "data": {
    "candidate": {
      "mapVersionId": "11111111-2222-4333-8444-555555555555",
      "siteCode": "SITE_DEMO",
      "mapVersion": "0.2.0",
      "mapName": "layout update",
      "status": "PUBLISHED",
      "sourceSha256": "<64-lowercase-hex>",
      "compilerVersion": "mhs-map-compiler/0.2.0",
      "manifestSha256": "<64-lowercase-hex>"
    },
    "impactSha256": "<confirmed-or-recomputed-digest>",
    "idempotentReplay": false,
    "runtimeChanged": false,
    "active": null
  },
  "error": null,
  "requestId": "req_map_authoring_cpp"
}
```

实际 `candidate` 和非空 `active` 都返回 6.9 的完整 identity；`active` 另含
`activationGeneration`。首次 publish 返回服务重新计算的 digest，exact replay 回显
confirmation digest。正文上限 16 KiB，媒体类型只接受 application/json（可带 UTF-8
charset）。

### 6.12 Publish 与 Runtime Activation 边界

Map Authoring Service 的 collection 只接受 GET/POST，source/ui-map/impact resource
只接受 GET，compile/publish resource 只接受 POST；`/validate`、`/{id}/activate`、
`/{id}/rollback` 不在该 listener 上。P5A-E publish 只改变 catalog，不写
`site_map_runtime`、generation 或 activation ledger，不执行订单/outbox/simulation
activation blockers，也不触发 adapter/Map Service reload。旧 ACTIVE 因新 PUBLISHED
出现而处于 ARCHIVED 是合法 cross-state；runtime 继续使用原 generation。因此
Publish 绝不等同于 Activate。

当前 direct PoC listener 不内置 Bearer/RBAC，也没有 durable publication command/
approval ledger；生产请求必须先经过实现 OpenAPI `bearerAuth` 与角色授权的 Gateway，
并把 8085 限制在可信服务网络。P5A-E receipt 不是可替代审计账本的 publication event。

既有 V0.48 Compiler CLI 能把 source import 为 `DRAFT`、确定性编译并推进到
`VALIDATED`，也提供 `amr_map_compiler publish --site ... --version ...`。publish 只
改变目录状态，不表示 runtime 已加载；CLI 会先严格加载 manifest bundle 并与
PostgreSQL 元数据核对。runtime 操作仍采用维护窗口 CLI：
`activate <manifest> --actor ...`、
`resolve-active --site ...` 和显式 `rollback <manifest> --actor ...`。`activate` 与
`rollback` 的 repository transaction 都先锁定 admission tables 和目标 Site，再强制要求
同一 Site 仍有 durable `OPEN` window；没有 window 时连 exact active replay 也拒绝且不写
runtime/ledger。Site 有非终态订单、`PENDING/IN_FLIGHT/FAILED` outbox 或
`STARTING/RUNNING` simulation 时同样拒绝；
成功后 operator 按返回 generation
重启/受控滚动加载 adapter。它不是在线多实例 ACK 热切换，详细契约见
`docs/22-runtime-map-activation.md`。

### 6.13 P5A-F1 Maintenance Snapshot 与认证边界

```http
GET /api/v1/map-runtime/maintenance
Authorization: Bearer <token>
```

`MAP_ACTIVATION_AUTH_CONFIG_JSON` 必须是 strict JSON object，且只含
`principals`。数组数量为 `1..256`；每项只含
`subject/tokenSha256/permissions`。`subject` 为 `1..256` UTF-8 bytes、不含 C0/DEL
控制字符且唯一，token SHA 必须是
唯一 lowercase 64 hex；permission 必须非空、无重复，并且只能是
`map.maintenance.read`、`map.maintenance.operate`、`map.activation.execute` 或
`map.runtime.verify`。四项权限互不隐含；服务按 exact route 而不是只按 HTTP method 授权。
Authorization 必须是唯一且严格的 `Bearer <nonempty-token>`；缺失、重复、格式错误或
digest 未知返回 `401 AUTHENTICATION_REQUIRED`，权限不足返回
`403 PERMISSION_DENIED`。服务不保存或回显 token。

成功 `data` 固定包含：

- `siteCode/principal/window/active/previous/currentPublished`；`window` 只返回当前
  durable `OPEN` window 或 `null`；
- blocker counts：`nonTerminalOrders/pendingOutbox/inFlightOutbox/failedOutbox/
  startingSimulations/runningSimulations` 以及仅在全部为零时为 true 的 `clear`；
- 只读 `actions.activate/actions.rollback`，各含 nullable exact target、
  `artifactReady/eligible/reasons`；这些字段只表示当前 snapshot，不授权也不执行动作；
- `runtimeVerification` 四态 `NOT_REQUIRED/RELOAD_REQUIRED/FRESH/EXPIRED`、nullable
  `freshnessMaxAgeSeconds/freshUntil`、boolean `fresh`、`observedAt`、派生的
  `runtimeReloadRequired/runtimeReverificationRequired` 和 literal
  `onlineRolloutPerformed=false`。

`active` 是数据库 `site_map_runtime` desired identity 加 generation，绝不表示 adapter
或 Map Service 已加载；`previous/currentPublished/action target` 也是不含 artifact URI
的完整 catalog identity。服务对 Activate 与 Rollback target 分别执行 strict bundle
校验：单个 target 损坏时整个 snapshot 仍返回 `200`，只把对应 action 固定为
`artifactReady=false/eligible=false` 并加入稳定 reason
`ARTIFACT_INTEGRITY_FAILED`；另一个 action 独立计算且不受影响。响应绝不泄漏 verifier
exception 或 artifact path。只有无法形成 snapshot 的未分类内部失败才返回
`500 INTERNAL_ERROR`。这不改变 6.9--6.11 authoring candidate/impact/publish 对 artifact
integrity failure 的既有 fail-closed `500 MAP_ARTIFACT_INTEGRITY_ERROR` 行为。

### 6.14 Durable Maintenance Window 与 Admission Gate

```http
GET  /api/v1/map-runtime/maintenance-windows?limit=20
POST /api/v1/map-runtime/maintenance-windows
POST /api/v1/map-runtime/maintenance-windows/{windowId}/close
```

两个 list endpoint 的 `limit` 默认 20，只允许十进制 `1..100`；未知、重复或非法 query
返回 `400 VALIDATION_ERROR`。window exact object 为
`windowId/siteCode/status/openedBy/openReason/changeReference/openedAt/closedBy/
closeReason/verificationReference/runtimeVerificationId/closedAt`；`OPEN` 时 close fields 固定为 `null`，状态只可能
是 `OPEN/CLOSED`。同一 Site 最多一个 OPEN window。

Open 必须带 `Idempotency-Key`，正文必须恰好为：

```json
{
  "reason": "drain the Site before the scheduled map rollout",
  "changeReference": "CHG-2026-0812"
}
```

Close 同样要求 key，正文必须恰好为：

```json
{
  "reason": "three-anchor restart checks recorded",
  "verificationReference": "RUNBOOK-2026-0812-07",
  "runtimeVerificationId": "77777777-8888-4999-aaaa-bbbbbbbbbbbb",
  "expectedActive": {
    "mapVersionId": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
    "sourceSha256": "<64-lowercase-hex>",
    "manifestSha256": "<64-lowercase-hex>",
    "activationGeneration": 8
  }
}
```

若 window 没有 HTTP activation command，`runtimeVerificationId` 必须显式传 null；否则
必须是 current command/generation 的 receipt UUID。若 Site 预期没有 ACTIVE，必须显式传
`expectedActive:null`。reason 为 `1..1024` UTF-8
bytes，两个 reference 为 `1..256` UTF-8 bytes；这些审计字段均拒绝 C0/DEL
控制字符，防止 HTTP identity 与 libpq text parameter 出现截断或偏差。body 最大
16 KiB，只接受 application/json（可选
UTF-8 charset），重复/未知/缺失字段均 fail closed。key 必须是 `1..128` 个 visible
ASCII；缺失或非法返回 `400 IDEMPOTENCY_KEY_REQUIRED`。同 endpoint+Site 的相同 key
和 exact request hash 返回原 window、`idempotentReplay=true`；不同 request 返回
`409 IDEMPOTENCY_KEY_CONFLICT`。

首次 Open 返回 `201`，原子创建 durable window 并暂停新 TransportOrder 和新
`STARTING/RUNNING` simulation admission；既有任务、outbox 和 simulation 仍可完成，
供 blocker count 排空。存在另一 OPEN window 返回
`409 MAP_MAINTENANCE_WINDOW_CONFLICT`。Close 只接受配置 Site 的 exact OPEN UUID；
不存在返回 `404 MAP_MAINTENANCE_WINDOW_NOT_FOUND`，状态冲突返回
`409 MAP_MAINTENANCE_WINDOW_CONFLICT`，ACTIVE CAS 过期返回
`412 MAP_RUNTIME_PRECONDITION_FAILED`；matching receipt deadline 已过返回
`412 MAP_RUNTIME_VERIFICATION_EXPIRED`。成功 close/resume 与 exact replay 均返回
`200`；receipt 固定为 `{window,idempotentReplay,admissionPaused}`。其中
`admissionPaused` 是 repository 在持有 Site mutation lock 时观察到的当前 Site gate，
不是由 receipt 中的历史 window status 推导。因此旧 CLOSED window 的 open/close replay
若发生在后续 window 已 OPEN 时，会返回该旧 window、`idempotentReplay=true` 和
`admissionPaused=true`。

### 6.15 P5A-F1 Activation Event History 与历史边界

```http
GET /api/v1/map-runtime/activation-events?limit=20
```

该 read endpoint 只列出现有 `map_activation_events` 中成功的 ACTIVATE/ROLLBACK，按
新到旧返回，包含 event/Site/operation/mode、target logical identity、nullable previous
version ID、generation、actor、reason 和 server timestamp，不返回 artifact URI。它不是
maintenance approval ledger，也不增加 event。

P5A-F1 当时明确没有 `/activate`、`/rollback`、`/execute` 或自动 close route。Open/Close
只改变 durable window/admission gate；它们不修改 `site_map_runtime`、generation、
map catalog 或 `map_activation_events`，不 reload adapter/Map Service，也不执行在线
rollout。`verificationReference` 是操作员外部记录引用，不是实例 ACK。维护窗口内真正
的 CLI ACTIVATE/ROLLBACK 和重启三锚点步骤按
`docs/22-runtime-map-activation.md` 执行。P5A-F2A 已把带外部审批引用的 HTTP execute
产品化；P5A-F2B 又把单 Map Service live probe、durable receipt 与 Close gate 产品化，
P5A-F2C 补齐 receipt audit/freshness。
CLI 仍是独立限制的 break-glass
工具；它不创建 HTTP activation-command 记录，但 repository 同样把同一 Site 的 durable
`OPEN` window 作为 ACTIVATE/ROLLBACK（包括 exact active replay）的强制事务前置条件。

### 6.16 P5A-F2A Approval-referenced Activation Command

```http
POST /api/v1/map-runtime/maintenance-windows/{windowId}/activation-commands
Authorization: Bearer <token-with-map.activation.execute>
Idempotency-Key: <stable-visible-ascii-key>
Content-Type: application/json
```

请求必须是严格六字段对象：

```json
{
  "operation": "ACTIVATE",
  "target": {
    "mapVersionId": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
    "sourceSha256": "<64-lowercase-hex>",
    "manifestSha256": "<64-lowercase-hex>"
  },
  "expectedActive": {
    "mapVersionId": "11111111-2222-4333-8444-555555555555",
    "sourceSha256": "<64-lowercase-hex>",
    "manifestSha256": "<64-lowercase-hex>",
    "activationGeneration": 7
  },
  "expectedPublished": {
    "mapVersionId": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
    "sourceSha256": "<64-lowercase-hex>",
    "manifestSha256": "<64-lowercase-hex>"
  },
  "approvalReference": "CAB-2026-0812-04",
  "reason": "execute the approved Site map change"
}
```

`expectedActive/expectedPublished` 均允许显式 `null`，分别表示调用方确认当前应不存在
ACTIVE/PUBLISHED。`target`、两个 CAS fence、operation、configured Site、path window、
authenticated actor、approval reference 与 reason 一起进入规范化 request SHA。
`approvalReference` 只是一条 durable 外部审批/变更引用；服务不信任客户端提供 approver
或 approval timestamp，本阶段也没有内建 request/approve 双主体与禁止自批的四眼流程。

`ACTIVATE` 只接受 exact current `PUBLISHED` target；`ROLLBACK` 只接受
`site_map_runtime.previous` 指向的 exact `ARCHIVED` target。服务先查询 durable replay；
新命令在写事务前读取 target metadata 并严格验证 filesystem bundle。repository 随后继续
使用 admission tables -> Site -> exact OPEN window 的锁顺序，在一个事务里重新核对六类
blocker、target 的完整数据库 bundle identity/URI、ACTIVE CAS 和 current-PUBLISHED CAS，
然后原子写入 `map_activation_commands`、`map_activation_events`、catalog lifecycle 与
`site_map_runtime` generation。HTTP 层读取 readiness 不能替代这些写前/事务内检查。

首次成功返回 `201`；同 Site/endpoint/idempotency key 与同一规范化 command identity 的
exact replay 返回 `200` 和原 command/event/generation，不再次切换。相同 key 配不同 actor、
window、operation、target、fence、reference 或 reason 返回
`409 IDEMPOTENCY_KEY_CONFLICT`。durable replay 查询先于新 mutation 的 OPEN-window 检查，
因此原命令成功后即使窗口已关闭，完全相同的重放仍返回原 receipt；这不重新打开窗口，
也不改变当前 admission gate。成功 receipt 严格包含：

```json
{
  "commandId": "22222222-3333-4444-8555-666666666666",
  "windowId": "33333333-4444-4555-8666-777777777777",
  "siteCode": "SITE_DEMO",
  "operation": "ACTIVATE",
  "target": {
    "mapVersionId": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
    "sourceSha256": "<64-lowercase-hex>",
    "manifestSha256": "<64-lowercase-hex>"
  },
  "previousMapVersionId": "11111111-2222-4333-8444-555555555555",
  "activationEventId": "44444444-5555-4666-8777-888888888888",
  "activationGeneration": 8,
  "executedBy": "map-activation-executor",
  "reason": "execute the approved Site map change",
  "approvalReference": "CAB-2026-0812-04",
  "executedAt": "2026-08-12T03:04:05.000000Z",
  "idempotentReplay": false,
  "runtimeChanged": true,
  "runtimeReloadRequired": true,
  "onlineRolloutPerformed": false
}
```

`201` 只表示数据库 desired runtime mutation 已原子完成。window 保持 `OPEN`，Site admission
保持暂停；服务不 auto-close、不启动或重启 adapter/Map Service、不收集 instance ACK，也
不把 desired generation 误报为 loaded。操作员必须完成三锚点 reload verification 后，才用
新 ACTIVE fence 完成 6.17 verification，再调用 6.14 Close。

稳定失败边界为：缺失/非法 key 或 strict body 返回 `400`；认证/权限返回 `401/403`；无法
找到 configured Site 下 exact OPEN window（包括已关闭或属于其他 Site 的 UUID），或 target
不存在返回 `404`；blocker、already-active 或 operation/status 冲突返回 `409`；
target/ACTIVE/PUBLISHED identity 漂移返回 `412`；body/content-type/header 限制返回
`413/415/431`。所有 artifact/internal 错误都不得回显 server path、token、request SHA 或
verifier exception。

### 6.17 P5A-F2B Runtime Verification

```http
POST /api/v1/map-runtime/maintenance-windows/{windowId}/runtime-verifications
Authorization: Bearer <token-with-map.runtime.verify>
Idempotency-Key: <stable-visible-ascii-key>
Content-Type: application/json
```

strict body 只有 `activationCommandId/expectedActive/adapterEvidenceReference/reason`。
Map Service URL、instance ID、timeout 和 `MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS`
只能由 activation service 启动配置提供，浏览器不能选择或覆盖。max age 默认 300 秒，
启动范围为 `30..3600`。exact durable replay 在任何网络访问前返回；新请求先核对 current command
与 ACTIVE fence，再探测 fixed Map Service `/healthz` 和 `/api/v1/maps/current`。两份 strict
success response 必须互相一致并精确匹配 Site、map UUID/version、source/compiler/manifest
与 generation，且 health 必须为 loaded/ok。

probe 通过后，repository 在事务内重新检查 exact OPEN window、command 和 current ACTIVE，
漂移或 probe 失败不写 success row。receipt 绑定 observed Map Service identity、server
instance label、authenticated verifier、Adapter external evidence、reason、request SHA、
database-clock `verifiedAt/freshUntil` 和 configured max age，并固定声明 Map Service 是 system live probe、Adapter 不是 system verified、
`adapterAckCollected=false/runtimeReloadRequired=false/onlineRolloutPerformed=false`。exact
replay 返回 200，首次成功返回 201。

Snapshot 只对当前 OPEN window 最新 HTTP command 计算状态：无 command 为
`NOT_REQUIRED`；未验证为 `RELOAD_REQUIRED`；matching receipt deadline 前为 `FRESH`，
deadline 后为 `EXPIRED`。只有 `FRESH` 才是 `required=true/satisfied=true`。
后续 ACTIVATE/ROLLBACK generation 立即使旧 receipt stale。Close 对有 HTTP command 的
window 强制绑定 matching `runtimeVerificationId`；没有 command 的兼容路径允许 null。该
闭环不执行 process restart，不访问 Adapter，也不表示 instance quorum 或 online rollout。

### 6.18 P5A-F2C Runtime Verification Audit 与 Freshness

```http
GET /api/v1/map-runtime/runtime-verifications?limit=20
GET /api/v1/map-runtime/runtime-verifications/{verificationId}
Authorization: Bearer <token-with-map.maintenance.read>
```

collection 只接受唯一 `limit`，默认 20、范围 `1..100`，newest-first；detail 只接受
lowercase UUID 且不接受 query/body。两者始终按进程 configured Site 查询。不存在与
cross-Site UUID 都返回 `404 MAP_RUNTIME_VERIFICATION_NOT_FOUND`，防止探测其他 Site。

GET receipt 返回 immutable command/window/expected/observed identity、Map Service instance
label、verifier、reason、Adapter external evidence、`verifiedAt`、
`freshnessMaxAgeSeconds/freshUntil` 和动态 `fresh`。它不返回 POST 专用
`idempotentReplay`，也不返回 idempotency key、request SHA、probe URL/path/token/raw body。
`fresh` 使用 PostgreSQL 当前时钟判断，不信任 client/browser clock。

新 Close 在同一 transaction 锁定 window/latest command/current ACTIVE/receipt，并要求
`fresh_until` 尚未到达；过期保持 OPEN 且无 partial admission resume。verification exact
replay 即使过期仍返回原 deadline、不 probe、不续期。重新验证必须使用新 idempotency key，
重新执行 live probe 并新增 immutable receipt。Close exact successful replay 则先于
freshness gate 返回原关闭结果。

## 7. 设备 Adapter API

第一版只定义接口，具体协议后续实现。

### 7.1 查询设备状态

```http
GET /api/v1/devices/{deviceId}
```

### 7.2 执行设备动作

```http
POST /api/v1/devices/{deviceId}/actions
```

请求：

```json
{
  "action": "OPEN",
  "orderId": "to_001",
  "vehicleId": "amr_001",
  "timeoutSeconds": 30,
  "params": {
    "floorCode": "F1"
  }
}
```

响应：

```json
{
  "success": true,
  "data": {
    "deviceActionId": "da_001",
    "status": "RUNNING"
  },
  "error": null,
  "requestId": "req_004"
}
```

## 8. 仿真接口

### 8.1 创建仿真场景

```http
POST /api/v1/simulations
```

请求：

```json
{
  "mapVersionId": "map_v1",
  "vehicleCount": 20,
  "engine": "GAZEBO",
  "scenarioName": "mvp-20-vehicles"
}
```

### 8.2 启动仿真

```http
POST /api/v1/simulations/{simulationId}/start
```

### 8.3 注入车辆掉线

```http
POST /api/v1/simulations/{simulationId}/faults/vehicle-offline
```

请求：

```json
{
  "vehicleId": "sim_amr_001",
  "durationSeconds": 30
}
```

### 8.4 注入任务失败

```http
POST /api/v1/simulations/{simulationId}/faults/task-failure
```

请求：

```json
{
  "orderId": "to_001",
  "failureType": "PICK_FAILED"
}
```

## 9. 内部事件

建议内部事件包括：

- TransportOrderCreated
- TransportOrderAssigned
- TransportOrderStatusChanged
- VehicleStateUpdated
- VehicleOfflineDetected
- VehicleReconnected
- RouteSegmentReleased
- RouteSegmentCompleted
- DeviceActionRequested
- DeviceActionCompleted
- IncidentCreated
- RecoveryStarted
- RecoveryCompleted
- MapVersionPublished

## 10. VDA5050 Gateway 内部接口

Kernel Facade 到 VDA5050 Gateway 的内部接口可以采用 gRPC 或消息队列。

核心命令：

- SubmitOrderSegment
- AppendOrderSegment
- CancelOrder
- PauseVehicle
- ResumeVehicle
- SendInstantAction
- QueryVehicleState

核心上报：

- VehicleStateChanged
- OrderProgressChanged
- NodeReached
- EdgeCompleted
- ErrorReported
- ConnectionChanged

## 11. Open-RMF Bridge 内部 HTTP 接口

独立 Kernel 与 ROS 2/Open-RMF bridge 之间使用稳定的 RMF 领域 JSON，Kernel 不直接依赖 ROS 消息类型。

开始派单：

```http
POST /internal/v1/rmf/transport-orders/{orderId}/dispatch
```

可选请求体包含 `requester` 和 `fleetName`。Kernel 将订单置为 `DISPATCHING`，响应同时包含 `RmfTaskRequest` 和可以直接发布到 Open-RMF `task_api_requests` 的官方 `dispatch_task_request` JSON；ROS client 必须原样使用响应中的 request id 和 API JSON，避免两侧重复生成时间戳或 labels。

回读派单阶段和持久化映射：

```http
GET /internal/v1/rmf/transport-orders/{orderId}/dispatch
```

route 尚未应用时返回 `phase=PENDING` 和当前订单；成功应用后返回 `phase=APPLIED` 以及持久化的 `rmfTaskId`、`rmfPlanId`、VDA5050 order 和 publish topic。启用 PostgreSQL outbox 时还返回 `delivery`，包含 durable `messageId`、`PENDING/IN_FLIGHT/PUBLISHED/FAILED/SUPERSEDED` 状态、尝试次数和最近错误。RMF 拒绝或路线校验失败后返回 `phase=REJECTED`，并从 receipt 返回原 submission、reason code/message 和 `MANUAL_REQUIRED` 订单。该接口用于响应丢失诊断和服务重启后的恢复查询。

回传竞标和路线：

```http
POST /internal/v1/rmf/transport-orders/{orderId}/submission
```

请求示例：

```json
{
  "accepted": true,
  "taskId": "compose.dispatch-001",
  "status": "AWARDED",
  "assignedVehicleId": "sim_amr_001",
  "message": "task awarded by RMF",
  "routePlan": {
    "planId": "rmf_plan_to_001",
    "taskId": "compose.dispatch-001",
    "orderId": "to_001",
    "fleetId": "sim_fleet",
    "vehicleId": "sim_amr_001",
    "siteCode": "SITE_DEMO",
    "mapVersion": "0.1.0",
    "sourceSha256": "32f2a3e6ef21ec888c9638d3383332c8cdcce6e8f24d6dd6e486904e492e040b",
    "manifestSha256": "<64-lowercase-hex>",
    "activationGeneration": 1,
    "waypoints": [
      {
        "waypointName": "pick_01",
        "vdaNodeId": "N-PICK-01",
        "locationCode": "PICK-01",
        "floorCode": "F1",
        "mapId": "SITE_DEMO/0.1.0/F1",
        "x": 5.0,
        "y": 0.0,
        "yaw": 0.0
      },
      {
        "waypointName": "drop_01",
        "vdaNodeId": "N-DROP-01",
        "locationCode": "DROP-01",
        "floorCode": "F1",
        "mapId": "SITE_DEMO/0.1.0/F1",
        "x": 15.0,
        "y": 0.0,
        "yaw": 0.0
      }
    ],
    "lanes": [
      {
        "laneName": "pick_01_to_drop_01",
        "vdaEdgeId": "E-PICK-01-DROP-01",
        "startVdaNodeId": "N-PICK-01",
        "endVdaNodeId": "N-DROP-01",
        "maxSpeed": 1.0
      }
    ]
  }
}
```

正式 payload 中至少需要两个 waypoint，且 `lanes.size + 1 == waypoints.size`。启用
runtime map 时，五项 route identity 必须成组出现，每个 waypoint 的 `mapId` 必须
与 Site/version/floor 完全一致，且 fragment/aggregate 必须匹配订单创建时钉住的
map version/generation；不一致时 fail closed。Kernel 校验 task、order、fleet、vehicle
和路线拓扑后，在同一 repository transaction 中保存订单、车辆、task steps、route
segment/nodes/edges 和不可变的 `RMF_SUBMISSION_RESULT` receipt。`VDA5050_PUBLISH_MODE=postgres-outbox` 时，同一事务还保存稳定的 VDA5050 topic/payload 和 durable outbox `messageId`；合法的 `accepted=false` 回调会被正常接收，同时把订单转为 `MANUAL_REQUIRED` 并保存拒绝 receipt，但不会 enqueue order command。

submission 使用持久化 receipt 提供跨进程幂等语义：

- 首次 APPLIED 或 REJECTED 返回 `202`。PostgreSQL outbox 模式下，APPLIED 响应的 `publish.messageId` 指向 durable message，初始 `deliveryPhase=PENDING`；这只表示业务聚合和消息已提交，不表示 broker 或车辆已经处理。
- 完全等价的重复 submission 返回 `200` 和 `idempotentReplay=true`；即使订单已经完成或 Kernel 已重启，也返回原 task/plan/route 或拒绝结果。APPLIED 等价性由 task、assigned vehicle 和完整 route 决定，允许 bridge 的状态和描述消息继续推进。重复回调复用同一 deduplication key 和 `messageId`，不会生成新的 VDA5050 update。
- task、plan、vehicle、fleet、waypoint 或 lane 内容与已保存 receipt 冲突时返回 `409 RMF_SUBMISSION_CONFLICT`，不改写已派路线。
- 格式错误返回 `400`；订单状态不允许首次应用时返回 `409 RMF_SUBMISSION_NOT_ALLOWED`。
- PostgreSQL/内部一致性错误返回 `500`，不会伪装成客户端参数错误。

PostgreSQL 模式在事务内以 `SELECT ... FOR UPDATE` 锁定订单、重新读取 receipt，并在首次 APPLIED 前锁定 assigned vehicle，通过 `BEGIN/COMMIT/ROLLBACK` 覆盖全部判定、派单写入和 `vda5050_outbox` enqueue。因此多个 Kernel 实例对同一订单的 submission 会串行处理，不同订单也不能并发占用同一车辆；任一聚合 SQL 失败也不会留下孤立 outbox message。

独立 worker 以 lease、worker ID 和 claim token claim `PENDING` message，按车辆保持 enqueue 顺序，用 QoS 1+ 发布已持久化的准确 topic/payload。Paho transport 等待 broker acknowledgement 后才保存 `PUBLISHED`；失败按指数退避回到 `PENDING`，达到最大次数进入 `FAILED`，可由 worker CLI 显式 requeue。重派事务只把从未尝试、`attempt_count=0` 且无 `last_error` 的旧车 `PENDING/FAILED` ORDER 置为终态 `SUPERSEDED`；`IN_FLIGHT` 或任何曾尝试/保留错误证据的 `PENDING/FAILED` ORDER 都按交付不确定拒绝重派，避免旧车命令在新车派单提交后才发布。新消息的 update ID 按 VDA5050 order identity 跨车辆单调分配。

该链路是 at-least-once：broker 已确认但 `PUBLISHED` 尚未落库时的进程退出会导致安全重复，因此消费者必须按不变的 `orderId + orderUpdateId` 幂等处理。`PUBLISHED` 不代表车辆执行，也不能被 `SUPERSEDED` 撤回；重派本身不具备旧车辆 cancel 语义，车辆事实仍以 VDA5050 state 为准。

`VDA5050_PUBLISH_MODE=file` 保留为 memory/dry-run fixture，使用临时文件、flush/close 检查和原子 rename；它不是生产 transactional outbox。真实 EasyFullControl adapter 使用 `POST /internal/v1/rmf/transport-orders/{orderId}/navigation-intents` 提交 `intentId/navigationSequence/routeComplete/fragmentRoute/aggregateRoute`，不发布 VDA5050 order。Kernel 原子保存 aggregate route、`RMF_NAVIGATION_INTENT` receipt 和 fragment outbox command，由 worker 唯一发布 MQTT；exact replay 返回 `200`，冲突 payload、sequence 或 route 返回 `409`。详见 `docs/19-vda5050-transactional-outbox.md`。
