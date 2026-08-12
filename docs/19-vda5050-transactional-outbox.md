# VDA5050 Transactional Outbox

## 1. 目标与当前范围

PostgreSQL 模式可以把 VDA5050 order command 与 Kernel 派单聚合放在同一个数据库事务中持久化，随后由独立 worker 通过 MQTT 发布。该边界解决“订单、车辆和路线已经提交，但进程在 MQTT publish 前退出”造成的消息丢失窗口。

当前已实现：

- `vda5050_outbox` PostgreSQL 表和可重复执行的迁移。
- Kernel 在派单、每个 RMF navigation intent、兼容 APPLIED submission 和重派事务内写入唯一 outbox message。
- 按车辆保持 enqueue 顺序，允许不同车辆由多个 worker 并行处理。
- `FOR UPDATE SKIP LOCKED` claim、lease 到期回收、worker/claim token fencing。
- QoS 1+ MQTT transport、broker acknowledgement 等待、指数退避、最大尝试次数和 `FAILED` 终态。
- 重派/取消只会原子 supersede 同订单 history 完整、从未尝试、`attempt_count=0` 且无 `last_error` 的旧车 ORDER，并按 `vdaOrderId` 跨车辆分配单调递增 update ID；有任何投递尝试/错误证据，或 assigned dispatch 缺少 ORDER history 时按交付不确定阻断。
- 完全相同的逻辑消息复用原 `messageId`；相同 delivery identity 配不同 payload 会被拒绝。
- mock vehicle 接受完全相同的重复 order，不重置已执行进度；拒绝同一 update 的冲突 payload 和当前 order 的过期 update。
- `make transactional-outbox-smoke` 真实 PostgreSQL + EMQX 验证入口。
- `make rmf-real-smoke` 真实 Open-RMF + PostgreSQL outbox worker + EMQX + ROS mock vehicle 联合验证入口。
- `RMF_NAVIGATION_INTENT` receipt、连续 `navigationSequence=1..N`、Kernel update 分配、aggregate route snapshot、fragment payload 和 `rmf_route_complete` 已落地。
- Progressive route 采用 strict shared-boundary 规范化和全字段 prefix/suffix 校验：adapter 沿用已提交 overlap waypoint 的完整值，Kernel 仍精确校验历史 aggregate 和本次 fragment，不接受宽松的位置或 node-id-only 追加。
- EasyFullControl adapter 不再发布 VDA5050 order；outbox worker 是唯一 MQTT order publisher。
- Runtime Map Activation V1 下，新订单和 aggregate/fragment route 同时钉住
  map version、manifest SHA 与 activation generation；任何跨 generation intent 在
  outbox enqueue 前即被 Kernel 拒绝，不会形成混图 command。
- VDA5050 state 的 order/dispatch/vehicle/task-steps 更新使用一个聚合事务；`make rmf-real-smoke` 在晚期 `task_steps` 写入注入 SQL 失败，验证整体回滚与 adapter 以同一 state payload 重试成功。
- durable `cancelOrder`：Kernel 在一个事务内保存 `CANCEL_REQUESTED`、稳定
  ControlCommand 和 `INSTANT_ACTION` outbox row；VDA5050 v3 payload 使用
  `actions`、`blockingType=NONE` 和目标 `orderId` parameter，headerId 按每车/topic
  持久递增。车辆 `instantActionStates.FINISHED/FAILED` 经 ControlCommand 的最新
  已发布 ORDER snapshot/action identity fencing 后形成终态。
- terminal control ACK 会 settle 同一 `INSTANT_ACTION` delivery：未决
  `PENDING/IN_FLIGHT/FAILED` 转为 `SUPERSEDED`，已 `PUBLISHED` 保持不变，从而使
  stale worker 失去 ownership 并释放同车后续 command 队列。
- V0.58 order route pause/resume 的 durable ownership 已通过专项与联合验证：
  `START_PAUSE`/`STOP_PAUSE` command 与对应 `startPause`/`stopPause` outbox row 原子
  保存，并由精确车辆 ACK 加顶层 `paused` 事实完成。
- V0.59 active-order vehicle alias 复用上述 transaction/outbox ownership；它只新增
  vehicle-scoped replay identity 和 command `request_scope=VEHICLE`，不新增 vehicle-only
  outbox 或本地暂停状态翻转。

当前尚未完成：

- `make mqtt-real-smoke` 仍是独立 direct Paho/EMQX transport smoke；生产向 ownership 由 `transactional-outbox-smoke` 和 `rmf-real-smoke` 覆盖。
- idle vehicle session、actor-aware receipt 和控制超时/人工重试仍不在已验收的
  V0.59 active-order vehicle alias 产品契约内。
- durable `clearInstantActions` 尚未实现；车辆可能保留历史
  `instantActionStates`，精确 actionId 路由可防止旧 ACK 干扰新订单，但长期数组
  增长仍需容量上限、清理策略和告警。
- Operations UI/Host API 尚无 outbox 列表、失败告警和人工重投接口；当前人工重投使用 worker CLI。
- 仍需 broker 已接收但 PUBACK 响应丢失、PUBACK 后 `PUBLISHED` 落库前 worker
  退出等精确故障注入，以及生产部署安全、多车 traffic、Map Studio 维护窗口
  Activate UI/durable publication audit/RBAC 和多实例在线地图 ACK rollout；compiler 0.2、维护窗口 Runtime Map
  Activation V1、Map Studio active runtime 只读、P5A-C source-first 结构化/图形化
  编辑、P5A-D1 immutable DRAFT Save/catalog/reopen、P5A-D2 atomic compile ->
  `VALIDATED` 与 P5A-E strict candidate/ACTIVE impact/confirmed catalog publish 已完成。

## 2. 一致性和所有权边界

```text
Kernel aggregate transaction
  -> lock order / assigned vehicle
  -> save order + vehicle + task steps
  -> save aggregate route segment + nodes + edges + rmf_route_complete
  -> save RMF_SUBMISSION_RESULT or RMF_NAVIGATION_INTENT receipt
  -> enqueue stable VDA5050 topic + fragment payload in vda5050_outbox
  -> COMMIT

Kernel cancel transaction
  -> lock order / assigned vehicle
  -> supersede only never-attempted ORDER
  -> reject IN_FLIGHT or attempted/error-bearing PENDING/FAILED as uncertain
  -> reject assigned dispatch with missing ORDER history as uncertain
  -> capture latest PUBLISHED ORDER identity in ControlCommand
  -> save CANCEL_REQUESTED + stable ControlCommand
  -> enqueue immutable VDA5050 cancelOrder in vda5050_outbox
  -> COMMIT

Kernel V0.58 order-route pause/resume transaction (accepted)
  -> lock order / assigned vehicle and serialize by order-scoped commandSequence
  -> reject terminal/canceling/conflicting state; exact idempotency replay reuses receipt
  -> capture restore order/current-step/vehicle snapshot
  -> save PAUSE_REQUESTED or RESUME_REQUESTED + stable ControlCommand
  -> enqueue immutable startPause or stopPause in vda5050_outbox
  -> COMMIT

Kernel V0.59 active-order vehicle alias
  -> exact replay lookup by vehicle / endpoint / key / strict request before active-order resolution
  -> replay original order/command even if vehicle has since changed orders
  -> otherwise resolve one current non-terminal order and verify bidirectional ownership
  -> execute the same order-first pause/resume transaction with request_scope=VEHICLE
  -> no local vehicle/order status flip without the same exact vehicle ACK

amr_vda5050_outbox_worker
  -> claim one ready message with a lease and claim token
  -> publish the stored topic/payload with MQTT QoS 1+
  -> wait for transport/broker acknowledgement
  -> mark PUBLISHED with the same claim token
  -> on failure, schedule retry or mark FAILED
```

生产目标所有权是：

- Kernel 是 VDA5050 command intent、payload、`orderId` 和 `orderUpdateId` 的事实源。
- outbox worker / VDA5050 Gateway 是唯一 MQTT wire publisher；它不重新生成 topic、payload 或 update ID。
- RMF adapter 只输出 route/navigation intent，并在 Kernel 接受 canonical vehicle state 后更新 RMF；不直接发布 VDA5050 order。

三条所有权边界均已在 `make rmf-real-smoke` 中联合验证。file publisher 仍存在，但只作为独立 deterministic fixture，不参与真实 RMF 执行。

State acknowledgement 是另一个聚合事务，不与 MQTT `PUBLISHED` 混为一个边界：Kernel 在同一 transaction 内锁定当前 order/vehicle，并原子更新 order、dispatch snapshot、vehicle 和 task steps。任一晚期 SQL 写入失败都回滚该次 state aggregate，不会留下“订单已完成但车辆/task steps 未完成”的部分状态。

## 3. 状态机与顺序

| 状态 | 含义 |
| --- | --- |
| `PENDING` | 已持久化，等待首次发布或退避后重试 |
| `IN_FLIGHT` | 已由 worker claim；只有匹配的 worker ID 和 claim token 可以完成该次尝试 |
| `PUBLISHED` | MQTT transport 已返回 broker acknowledgement，数据库已保存结果 |
| `FAILED` | 已达到最大尝试次数，必须显式 requeue |
| `SUPERSEDED` | 从未尝试的 ORDER/控制 delivery 被事务安全失效，或终态车辆 ACK 已使未决 INSTANT_ACTION 无需再发布；worker 不再领取 |

claim 时 `attempt_count` 加一。失败后 worker 使用指数退避重新置为 `PENDING`；超过最大次数进入 `FAILED`。`IN_FLIGHT` lease 到期后可以被其他 worker 重新 claim，旧 claim token 随即失效。同车任何更早且尚非 `PUBLISHED/SUPERSEDED` 的消息都会阻塞后续消息。曾尝试的 ORDER 即使变成 `FAILED` 或人工 requeue 回 `PENDING` 也不能由重派/取消 supersede；requeue 重置 attempt budget，但保留 `last_error` 作为交付不确定证据。已分配且有 persisted dispatch、却完全找不到对应 ORDER outbox history 时也必须拒绝，缺行不是未投递证明。控制 command 收到匹配终态 ACK 时则可 settle 为 `SUPERSEDED` 并解除队列。不同车辆可以并行；`PUBLISHED` 和 `SUPERSEDED` 都不会再次被 claim。

ORDER 去重键固定为：

```text
{manufacturer}/{serialNumber}/ORDER/{vdaOrderId}/{vdaOrderUpdateId}
```

ORDER 使用 `{manufacturer}/{serialNumber}/ORDER/{vdaOrderId}/{vdaOrderUpdateId}`
去重，并由 `vehicle + vdaOrderId + vdaOrderUpdateId` 的 partial unique index
保护 identity。INSTANT_ACTION 使用 control command/action identity 去重，并由
`control_command_id` partial unique index 保证一条 command 只有一个 outbox row。
RMF submission/cancel replay、HTTP response replay或 Kernel 重启不会产生第二个
逻辑 command。

Durable cancel 的 `headerId` 由车辆行锁串行化，并取该车已有 ControlCommand 最大
header 加一；数据库唯一索引保护 `vehicle + headerId`。因此同车
`instantActions` topic 的 header 单调递增，而同一 cancel 的 exact replay 始终
复用原 header/action/message/payload。

V0.58 pause/resume 使用同一 per-vehicle header 与 immutable outbox 规则，并增加
order-scoped `commandSequence` 串行化多个控制 cycle。每次合法 `START_PAUSE` 或
`STOP_PAUSE` 都生成新的 sequence 和 action identity；同一 order-scoped
`Idempotency-Key` 加相同 reason 的 replay 复用原 command，key 相同但规范化请求不同
必须 `409`。Kernel receipt 不持久化认证 actor，生产 Gateway 必须先按 principal
隔离外部 key namespace。snapshot 记录请求前的 order、current step 和 vehicle 状态，用于
`stopPause` 的确定性恢复，不从进程内存猜测。该契约已由 C++、真实 PostgreSQL/EMQX
和完整 RMF 测试验证。

V0.59 为 command 增加 required `request_scope=ORDER|VEHICLE`。order route 保持原
order-scoped key/hash 兼容；vehicle alias 的 durable replay binding 以 vehicle、endpoint
和 strict reason 为身份，并保存首次解析的 order。lookup 先于 active-order eligibility，
所以同 vehicle/key 跨换单仍返回原 receipt。新请求解析 order 后仍使用同一个
order-scoped `commandSequence`、per-vehicle header/FIFO 和事务，不能形成旁路队列。

cancel-wins 使用新的、更大的 command sequence 取得业务 generation。前一个
`REQUESTED` pause/resume command 可逻辑转为 `SUPERSEDED`。对应 outbox row 只有在
`PENDING/FAILED + attempt_count=0 + last_error IS NULL` 时才可由同一 cancel 事务证明
从未发送并安全转为 delivery `SUPERSEDED`；否则保留原 delivery phase，仍按同车
FIFO 在后续 cancelOrder 之前交付或对账。command `SUPERSEDED` 与 outbox
`SUPERSEDED` 是两种不同事实，绝不能借前者撤回已尝试 action 或让 cancel 越序。

渐进 RMF 路径还使用 `intentId` 和 `navigationSequence` 建立业务层 durable replay。
Kernel 将 aggregate route 保存为当前 dispatch snapshot，只把本次 fragment 变成
outbox payload；同事务保存
`RMF_NAVIGATION_INTENT {intent, vdaOrderUpdateId}`。exact replay 复用原
update/message，改变 intent payload、跳号或破坏历史 aggregate prefix 返回 `409`。
对后续 runtime intent，Kernel 精确比较 route 的
site/version/source/manifest/generation，逐 waypoint 比较
name/node/location/floor/mapId/x/y/yaw，逐 lane 比较
name/edge/start/end/maxSpeed；旧 aggregate 必须是新 aggregate 的完整 prefix，
fragment 必须与从 overlap waypoint 开始的 aggregate suffix 完全一致。adapter 仅在
overlap 稳定身份一致后，将已提交 waypoint 的全部字段复制到新 fragment 边界，用于
消除 role-dependent yaw 差异而不放松 Kernel 契约。

`orderUpdateId` 的分配范围是 `vdaOrderId`，不是车辆。重派 v1 -> v2 -> v1 时，Kernel 在事务中查找该 order 已用的最大 update 并继续递增，避免回到某台车辆的旧计数。

重派与 outbox 失效/新消息入队属于同一聚合事务：

```text
lock order and source/target vehicles
  -> find old messages for the same TransportOrder
  -> if any ORDER is IN_FLIGHT: reject as delivery-uncertain
  -> if any PENDING/FAILED ORDER was attempted or retains last_error: reject
  -> if assigned dispatch has no corresponding ORDER history: reject
  -> mark only attempt_count=0 + no-last_error PENDING/FAILED ORDER SUPERSEDED
  -> allocate next updateId across the VDA order identity
  -> enqueue the target-vehicle command
  -> COMMIT
```

该规则关闭“新车已派单，旧车待发消息随后才发布”的窗口，但它不撤回已 `PUBLISHED` 的旧消息。broker 已收到的旧车 command 仍需通过显式 VDA5050 cancel/车辆 state 对账处理，不能把 reassign receipt 当作取消确认。

## 4. Delivery 语义

该实现提供 at-least-once，而不是 exactly-once。

- Kernel 返回 `messageId` 和 `deliveryPhase=PENDING`，只表示 command 已随业务事务持久化。
- Paho QoS 1 publish token 完成或 `mosquitto_pub -q 1` 成功，表示 broker 已确认 publish；worker 随后把记录置为 `PUBLISHED`。
- Paho 等待 PUBACK 超时时，`wait_for` 本身不会取消异步 publish；实现会先销毁该 MQTT client、隔离未决 token，再把本次 attempt 交给 retry。下一次 attempt 会新建 client，避免旧连接在后续同车命令之后迟到发布。消息若已在超时前到达 broker，重试仍可能形成符合 at-least-once 语义的重复。
- worker 可能在 broker acknowledgement 后、数据库 `PUBLISHED` 前退出。lease 到期后的重投会产生重复 MQTT delivery，这是 at-least-once 的正常情况。
- `PUBLISHED` 不表示车辆已经接收、接受或执行 order。只有匹配 `orderId`、`orderUpdateId` 和进度的 VDA5050 state 才是车辆侧事实。
- RMF progressive dispatch 还要求 state 的 manufacturer/serial、assigned vehicle、精确当前 update 和 `(lastNodeId, lastNodeSequenceId)` 全部匹配当前 aggregate route occurrence；stale/future update、旧车辆、未知 pair 或同 nodeId 错 sequence 不产生领域变更。`rmf_route_complete=false` 的 fragment 末点 occurrence 不能提前完成订单。重复 nodeId/edgeId 的回环与折返合法，必须用 sequenceId 区分。
- Adapter 把 `408/425/429`、5xx 和 transport failure 视为可重试，同一 state payload 保留在队首；其他永久 4xx（联合 smoke 使用未知 node occurrence `409`）只丢弃当前 payload、记录去重值并继续后续队列，不产生 RMF 进度事件。
- ROS MQTT bridge 的 broker reconnect 与 outbox worker delivery 是不同边界。bridge 在初始 broker 未就绪或运行中断线后复用原 subscription 配置恢复；connect 后若 subscription/SUBACK 中途失败，会拆除部分 session 后再完整连接/重订阅。它仅保留 latest raw state 并在重连后成功 publish 才清除；这不能证明 PUBACK 响应丢失窗口已解决。
- 对 ORDER，`SUPERSEDED` 只适用于没有任何投递尝试/错误证据的旧 command，不表示旧车辆取消成功；`PUBLISHED` 也不会被 retroactively supersede。对 INSTANT_ACTION，车辆匹配终态 ACK 是比 transport 落库更强的事实，因此可把尚未 `PUBLISHED` 的同一控制 delivery settle 为 `SUPERSEDED`。
- 消费端必须把相同 `orderId + orderUpdateId`、相同 payload 视为安全重投，并拒绝相同 identity 的冲突 payload。

## 5. 数据库迁移

新数据库由 `db/schema.sql` 直接创建 `vda5050_outbox`。已有 PostgreSQL volume 需要在启动 outbox 模式前应用：

```text
db/migrations/001-vda5050-transactional-outbox.sql
db/migrations/002-durable-control-commands.sql
db/migrations/009-durable-pause-resume.sql
db/migrations/010-active-order-vehicle-control.sql
```

迁移使用 `CREATE TABLE/INDEX IF NOT EXISTS`，可由现有部署使用的 psql 或 migration runner 执行。例如本地默认 Docker 数据库可执行：

```bash
docker compose exec -T postgres psql -U amr -d amr_scheduler -f /migrations/001-vda5050-transactional-outbox.sql
docker compose exec -T postgres psql -U amr -d amr_scheduler -f /migrations/002-durable-control-commands.sql
docker compose exec -T postgres psql -U amr -d amr_scheduler -f /migrations/009-durable-pause-resume.sql
docker compose exec -T postgres psql -U amr -d amr_scheduler -f /migrations/010-active-order-vehicle-control.sql
```

仓库已提供等价的可重复 migration 入口：

```bash
make postgres-migrate
```

不要只重启已有 PostgreSQL volume 并假设 Docker entrypoint 会重新执行 schema。

## 6. 启动 Kernel 和 worker

先构建 C++。只有 CMake 找到 PostgreSQL/libpq 时才会生成 worker：

```bash
make cpp-build
```

以 transactional outbox 模式启动 Kernel：

```bash
AMR_STORAGE_BACKEND=postgres \
VDA5050_PUBLISH_MODE=postgres-outbox \
make cpp-run-kernel-service
```

另一个终端运行 worker：

```bash
./build/cpp/amr_vda5050_outbox_worker
```

worker 还支持：

```bash
./build/cpp/amr_vda5050_outbox_worker --once
./build/cpp/amr_vda5050_outbox_worker --drain
./build/cpp/amr_vda5050_outbox_worker --claim-only
./build/cpp/amr_vda5050_outbox_worker --requeue <message-id>
```

`--claim-only` 是 lease/fencing 诊断入口，会把消息保留为 `IN_FLIGHT` 直到 lease 到期；它不是无副作用的查询命令。仓库提供 migration 和 smoke Make target，但当前没有常驻 worker 的 Makefile 启动目标或 systemd/container 部署定义。

## 7. 配置

Kernel 配置：

| 环境变量 | 默认值 | 说明 |
| --- | --- | --- |
| `AMR_STORAGE_BACKEND` | `memory` | transactional outbox 必须使用 `postgres` |
| `VDA5050_PUBLISH_MODE` | `file` | `postgres-outbox` 或等价别名 `transactional-outbox` 启用数据库 outbox |
| `VDA5050_TOPIC_PREFIX` | `vda5050/v3` | Kernel enqueue 时生成并持久化 topic |
| `VDA5050_OUTBOX_DIR` | `.outbox/vda5050-orders` | 仅 file fixture 使用 |

worker 与 MQTT 配置：

| 环境变量 | 默认值 | 说明 |
| --- | --- | --- |
| `POSTGRES_HOST` / `POSTGRES_PORT` | `localhost` / `5432` | worker 领取和更新 outbox 使用的数据库 |
| `POSTGRES_DB` / `POSTGRES_USER` | `amr_scheduler` / `amr` | 数据库和用户 |
| `POSTGRES_PASSWORD` | `amr_password` | 数据库密码 |
| `POSTGRES_CONNECT_TIMEOUT_SECONDS` | `5` | libpq 连接超时 |
| `VDA5050_OUTBOX_TRANSPORT` | 有 Paho 时 `paho`，否则 `mqtt-cli` | MQTT transport |
| `VDA5050_OUTBOX_WORKER_ID` | hostname + PID | claim owner |
| `VDA5050_OUTBOX_LEASE_SECONDS` | `30` | claim lease |
| `VDA5050_OUTBOX_LEASE_MARGIN_MS` | `1000` | lease 超出最坏 publish 阻塞时间的最小余量 |
| `VDA5050_OUTBOX_RETRY_BASE_SECONDS` | `1` | 首次退避 |
| `VDA5050_OUTBOX_RETRY_MAX_SECONDS` | `60` | 最大退避 |
| `VDA5050_OUTBOX_MAX_ATTEMPTS` | `8` | 达到后进入 `FAILED` |
| `VDA5050_OUTBOX_POLL_MS` | `250` | 常驻 worker 空闲轮询间隔，最小 10ms |
| `VDA5050_OUTBOX_DRAIN_LIMIT` | `100` | `--drain` 最大处理数 |
| `AMR_MQTT_HOST` / `AMR_MQTT_PORT` | `127.0.0.1` / `1883` | broker 地址 |
| `AMR_MQTT_CLIENT_ID` | worker 默认 ID | MQTT client ID |
| `AMR_MQTT_USERNAME` / `AMR_MQTT_PASSWORD` | 空 | broker 凭据 |
| `AMR_MQTT_QOS` | `1` | transport 配置；outbox order 本身固定以 QoS 1 入队 |
| `AMR_MQTT_RETAIN` | `0` | transport 配置；outbox order 当前固定 `retain=false` |
| `AMR_MQTT_CONNECT_TIMEOUT_SECONDS` | `5` | Paho connect 超时；mqtt-cli 不使用 |
| `AMR_MQTT_PUBLISH_TIMEOUT_MS` | `5000` | Paho PUBACK 等待上限；mqtt-cli 会向上取整为命令超时秒数 |
| `MQTT_PUBLISH_EXECUTABLE` | `mosquitto_pub` | mqtt-cli transport executable |

worker 始终发布 outbox 已持久化的准确 topic，不会用 `AMR_MQTT_TOPIC_PREFIX` 重写历史消息。
`mqtt-cli` transport 还要求 PATH 中存在 coreutils `timeout`；worker 用它强制终止超过配置上限的 `mosquitto_pub` 进程。

worker 启动时强制校验 lease 覆盖完整 publish 阻塞窗口，避免第一台 worker 尚在 connect/PUBACK 等待时 lease 已过期、第二台 worker 又领取同一行：

```text
Paho: lease_ms > connect_timeout_seconds * 1000 + publish_timeout_ms + lease_margin_ms
mqtt-cli: lease_ms > ceil(publish_timeout_ms / 1000) * 1000 + lease_margin_ms
```

不满足时进程拒绝启动。默认 `30s > 5s + 5s + 1s` 满足约束；修改任一 timeout 时必须同时核对 lease。当前实现通过上界约束而不是运行中续租来保护 claim ownership；Paho publish 超时时还会销毁旧 client，防止未决异步 attempt 在数据库 requeue 后继续运行。

常驻模式会捕获单次数据库/transport iteration 异常、按 poll interval 继续运行；libpq 在事务外发现 broken connection 时尝试 `PQreset`。事务内不会偷偷重连并继续半个事务，失败仍按原子事务回滚。`--once`、`--drain` 等一次性运维模式遇到未处理的数据库异常会以失败退出，交给调用方重试和告警。

## 8. 当前验证

`make cpp-test` 的代码级覆盖包括：

- enqueue 去重和冲突 payload 拒绝。
- lease 到期 reclaim、claim token fencing 和旧 owner 不能标记成功。
- 第一次 broker failure 后重试并进入 `PUBLISHED`。
- 同车消息顺序以及不同车辆并行 claim。
- 重派只 supersede history 完整、从未尝试/无错误证据的 `PENDING/FAILED`，拒绝 `IN_FLIGHT`、曾尝试/保留错误证据的行和 assigned dispatch 缺少 ORDER history，以及 v1 -> v2 -> v1 的跨车辆单调 update ID。
- Durable cancel 的 per-vehicle header 分配、VDA5050 v3 wire、latest-published snapshot fencing、terminal ACK settlement/stale-worker fencing、队列解阻、loaded/errors 安全和 terminal replay 连接恢复。
- mock vehicle 对完全相同重投、冲突 payload 和过期 update 的处理。

真实 PostgreSQL + EMQX worker smoke：

```bash
make transactional-outbox-smoke
```

该入口会构建 C++，启动/复用 PostgreSQL 与 EMQX，在临时 smoke 数据库中加载 schema/seed、重复执行 migration，结束时删除该数据库，并验证：

1. Kernel 返回 durable `PENDING` receipt 和稳定 `messageId`。
2. worker 发布真实 MQTT payload，获得 broker 确认后保存 `PUBLISHED`。
3. submission replay 返回原 `messageId`，正常 poll 不再领取已发布消息。
4. broker 离线不回滚已提交订单/outbox；恢复后使用同一 identity 重试成功。
5. lease 到期可恢复，两个 worker 竞争同一消息时只有一个发布。
6. `IN_FLIGHT`、曾尝试/保留错误证据的 ORDER，或 assigned dispatch 缺少 ORDER history 时返回交付不确定冲突；只有 history 完整且从未尝试的旧消息可 `SUPERSEDED`。v1 -> v2 -> v1 重派依次使用 update 1/2/3，安全失效的旧消息不会泄漏到 MQTT。
7. 业务聚合事务失败时没有 outbox row，且 transactional 模式不写 file fixture。
8. durable cancel exact replay、Kernel/worker/broker 恢复、VDA5050 v3 payload、
   per-vehicle header、ORDER 投递不确定拒绝（含 FAILED/requeue/history 缺失）、
   安全本地取消的 loaded 保留、
   latest-published/action identity fencing、pause/offline/reconnect/final-node 的
   cancel-wins fencing、ACK settlement/同车队列解阻、terminal replay 连接恢复、
   `FAILED -> MANUAL_REQUIRED`，以及 `FINISHED -> CANCELED` 时的 loaded/errors
   物料安全。
9. durable pause/resume 的 strict request、exact replay/冲突、GET receipt、
   `startPause`/`stopPause` wire、linked `paused` fencing、snapshot restore、Kernel
   restart 和完成后继续订单；从未尝试 pause 在 local cancel 中与 ORDER 一起原子
   `SUPERSEDED`，摘要报告 `unattemptedPauseCancelVerified=true`。
10. V0.59 active-order vehicle alias 的 required key/reason、scope、稳定错误、首次
    202/replay 200、跨换单返回原 order/command，以及拒绝路径不产生 outbox/局部状态；
    摘要报告 `vehicleScopedReplayAfterReassignmentVerified=true`。

该专项 smoke 通过订阅者核对 MQTT payload，再直接向 Kernel state endpoint 提交完成 state；它不是车端执行验证。真实 RMF adapter、worker、EMQX、ROS bridge、mock vehicle 和 state fencing 的联合覆盖由 `make rmf-real-smoke` 提供。

`make rmf-real-smoke` 在上述唯一 publisher 和 progressive outbox 主链路上还增加了四类故障/契约验证：

1. 将两个原始 ROS state topic 参数 remap 到同一 resolved topic，bridge 防环必须 fail fast。
2. bridge 已连接时停止 EMQX，离线期发布 raw state，重启 broker 后必须自动重连并 flush latest buffered state。
3. 永久 state `409` 被丢弃后队列恢复，后续合法 state 仍完成 RMF/Kernel；晚期 `task_steps` SQL 故障则使整个 state aggregate 回滚，同 payload 重试后成功。
4. shared boundary 沿用 durable waypoint 的完整字段，Kernel 的全字段 aggregate prefix/fragment suffix 校验仍保持严格。

第 2 项是 bridge reconnect 验证，不是 worker 在 MQTT acknowledgement 歧义下的精确故障注入。

仍待补充的专项故障注入和产品化验收包括：

1. 分别注入“broker 已接收 publish 但 PUBACK 响应丢失”和“PUBACK 后、`PUBLISHED` 保存前终止 worker”，端到端证明重试使用同一 identity/可能安全重复，而不是新 `orderUpdateId`。
2. 增加 outbox backlog、retry、lease 和 `FAILED` 的指标、告警与运维控制面。
3. 在已验收的 V0.59 active-order vehicle alias 上补 actor-aware receipt、控制命令
   超时/人工重试 API、指标告警和独立 idle vehicle control/session。
4. 将 `clearInstantActions` 纳入 durable 控制，定义历史 action state 容量上限、
   清理和告警策略。
5. 补 adapter 在 navigation/state pending 期间进程重启后的 durable intent/sequence 恢复与 RMF execution 重新挂接。
6. 补生产 TLS/RBAC/部署安全、多车 traffic、Map Studio 维护窗口 Activate UI、
   durable publication audit、SLAM/通用版本 diff 和多实例在线地图 prepare/load/ACK
   验收；Map Studio 只读基础版、P5A-C 结构化/native SVG 编辑、P5A-D1 immutable
   DRAFT、P5A-D2 compile -> `VALIDATED`、P5A-E strict review/impact/catalog publish 与
   维护窗口 Runtime Map Activation V1 已由独立 smoke 覆盖。
