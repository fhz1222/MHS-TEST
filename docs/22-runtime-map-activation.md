# Runtime Map Activation V1

## 1. 状态与边界

V0.48 已完成 Runtime Map Activation V1。它把离线地图编译、目录发布、运行时
选择和订单执行隔离成可审计链路：

```text
mhs.map/v1 source
  -> compiler 0.2.0 strict bundle
  -> VALIDATED -> PUBLISHED catalog version
  -> maintenance-window ACTIVATE / ROLLBACK
  -> site ACTIVE pointer + generation
  -> adapter restart or controlled rolling load
  -> order/route pinned to the same runtime identity
```

`PUBLISHED` 仍是地图目录状态，不等于进程已经加载。`site_map_runtime` 中的 active
pointer 才是站点运行时选择；adapter 在启动时加载指定 manifest、数据库记录的
manifest SHA 和 generation。

V1 是维护窗口方案，不是多实例在线热切换。当前没有配置分发、实例 ACK/quorum、
双版本并行 traffic schedule 或自动摘流，因此不得在有活动任务时把一次数据库
ACTIVATE 解释成所有 runtime 已经同步切图。

V0.55/P5A-F1 在 V1 前增加 durable maintenance window/admission gate、Bearer RBAC、
point-in-time readiness 和 activation event history。它只负责安全排空与可观测性，
没有 Activate/rollback HTTP endpoint，也不把数据库 desired ACTIVE 误报为实例已经
loaded。

V0.56/P5A-F2A 在该基础上增加 window-scoped durable activation-command HTTP POST。
独立 `map.activation.execute` principal 必须确认 exact target、ACTIVE/PUBLISHED CAS、
外部审批引用与 reason；command/event/runtime generation 在一个事务中提交。成功仍保持
window OPEN，固定要求后续 reload，且没有 instance ACK 或 online rollout。
`approvalReference` 是外部审批记录引用，不是系统内四眼审批。CLI 保留为单独限制的
break-glass 路径。

V0.57/P5A-F2B 再增加单实例受控重启验证：操作员在外部重启进程，control service
以启动时固定的 URL 在线探测一个 Map Service，并把 exact command/ACTIVE generation、
系统观察到的 loaded identity 与 Adapter 外部证据引用写成 durable receipt。执行过 HTTP
activation-command 的 window 不能绕过该 receipt 直接 Close。它仍不自动重启、不验证
Adapter、不收集 instance ACK，也不等于多实例 online rollout。

V0.60/P5A-F2C 为 immutable receipt 增加 server-owned freshness deadline、configured-Site
history/detail API 和 Close freshness gate。数据库时钟负责生成 `verifiedAt/freshUntil` 与
动态 `fresh`；只有 `FRESH` receipt 能关闭新 window，`EXPIRED` 要求新的 key/live probe。
这仍是有界的单 Map Service 证据，不是 Adapter ACK 或持续多实例健康监控。

## 2. 严格 Runtime Bundle

Compiler 固定为 `mhs-map-compiler/0.2.0`。一个 bundle 目录必须只包含：

```text
manifest.json
rmf-nav-graph.yaml
vda5050-map.json
ui-map.json
gazebo-world.sdf
```

`load_runtime_map_bundle` 在使用前 fail closed：

- manifest、VDA/UI JSON 使用严格字段和重复 key 检查；schema、compiler、Site、
  map version、source SHA、projection 与 counts 必须一致。
- manifest 必须声明四个固定 role、媒体类型和规范化相对路径；逐文件 SHA-256
  必须匹配。
- bundle 不允许额外文件、符号链接、路径穿越、非普通文件或大于 64 MiB 的产物。
- RMF graph、VDA mapping、UI map 和 Gazebo world 的点、规范化有向边、位置、
  投影、数量及身份必须互相一致。
- waypoint code、RMF waypoint、VDA node、RMF lane、VDA edge 和 Location
  lookup 必须无歧义；一个 waypoint 最多绑定一个 enabled Location。

Compiler 0.2 生成的 `vda5050-map.json` 增加 `locations`，每项显式保存
`code/waypointCode/rmfWaypointName/vdaNodeId/enabled`。因此业务 Location、RMF
waypoint 和 VDA5050 identity 不再依赖字符串前缀或名称相等。

独立校验命令：

```bash
./build/cpp/amr_map_compiler runtime-validate \
  /absolute/artifacts/SITE_DEMO/0.1.0/manifest.json \
  --generation 1
```

命令成功时输出规范化 manifest 路径、完整 identity、generation 和对象数量；任何
内容、路径或跨产物不一致都返回非零。

## 3. 数据库运行时状态

迁移 `db/migrations/004-map-runtime-activation.sql`、
`db/migrations/006-map-maintenance-window.sql` 与
`db/migrations/007-map-activation-command.sql`、
`db/migrations/008-map-runtime-verification.sql` 与
`db/migrations/011-map-runtime-verification-freshness.sql` 新增：

| 对象 | 作用 |
| --- | --- |
| `map_versions.manifest_sha256` | 把数据库目录元数据绑定到 manifest 内容 |
| `site_map_runtime` | 每 Site 保存 active、previous、generation 和 active manifest SHA |
| `map_activation_events` | 追加 ACTIVATE/ROLLBACK、actor、reason、identity 和 generation 账本 |
| `map_maintenance_windows` | P5A-F1 每 Site 单 OPEN window、open/close actor/reason/reference 与 exact idempotency request identity |
| `map_activation_commands` | P5A-F2A 把 HTTP actor/window/operation/target、ACTIVE/PUBLISHED fence、外部审批引用、request identity 与成功 event/generation 绑定为 durable command |
| `map_runtime_verifications` | P5A-F2B 把 latest command/current generation、Map Service live-probe identity、authenticated verifier 与 Adapter 外部证据引用绑定为 immutable success receipt；P5A-F2C 追加 30..3600 秒 server-owned lifetime 与 database-clock `fresh_until` |
| `map_maintenance_windows.runtime_verification_id` | 关窗时绑定通过事务内重检的 current receipt；无 HTTP activation-command 的兼容 window 可以为空 |
| `transport_orders` map 字段 | 在接单时钉住 map version 与 activation generation |
| `route_segments` map 字段 | 保存 map version、manifest SHA 与 generation |

首次激活 generation 为 `1`；每次真正切换或回滚单调加一。对同一 active bundle 的
精确重放不改变 generation，也不追加 ledger event。generation 是运行实例与订单路线
的 fence，不是地图业务版本的替代品。

migration `006-map-maintenance-window.sql` 还以数据库 trigger 把 window 变成真实
admission gate：OPEN 时原子拒绝关联 Site 的新 TransportOrder，以及 simulation 新进入
`STARTING/RUNNING`；已有工作和终态推进仍可继续。Open/Close 都先锁 Site，因此不会在
“检查无 window”和新接单之间留下竞态。关闭 window 后 admission 恢复，但 Close 本身
不改变 ACTIVE、generation、catalog 或 activation ledger。

## 4. 激活、回滚与阻塞条件

`publish` 会先从数据库 artifact URI 加载严格 bundle，并核对 Site/version、source
SHA、compiler、manifest SHA 和五个规范化绝对路径；预检失败时不改变目录状态。

ACTIVATE 只接受 `PUBLISHED` 目标。首次 ROLLBACK 接受操作员显式提供的
`ARCHIVED` bundle，原子归档当前发布版本、重新发布目标并交换 runtime
active/previous；完成后的同命令 exact replay 会命中已变为 `PUBLISHED` 的 active
identity 并保持 generation/ledger 不变。发生实际切换时，两个操作都会锁定
Site/runtime 状态、写 activation ledger，并在同一事务更新 pointer。

ACTIVATE/ROLLBACK repository transaction 会先取得 admission tables 的 `SHARE` lock，
再锁目标 Site 和该 Site 的 durable `OPEN` window。没有同 Site OPEN window 时命令
fail closed；这一前置条件也适用于不写状态的 exact active replay。table-first lock order
与 admission writer 的 table -> Site trigger 顺序一致，避免在误入新订单与切图并发时
形成反向锁序。

除不写状态的 exact replay 外，以下任一项存在时，激活和回滚都拒绝且整个事务回滚：

- 目标 Site 仍有非终态 TransportOrder，包括 `MANUAL_REQUIRED` 和
  `CANCEL_REQUESTED`；
- 目标 Site 仍有 `PENDING`、`IN_FLIGHT` 或 `FAILED` VDA5050 outbox delivery；
- 目标 Site 仍有 `STARTING` 或 `RUNNING` simulation。

常用命令：

```bash
# 查询目录发布版本后，严格预检并激活
./build/cpp/amr_map_compiler activate \
  /absolute/artifacts/SITE_DEMO/0.1.0/manifest.json \
  --actor operator --reason "scheduled map rollout"

# 查询 active/previous/generation
./build/cpp/amr_map_compiler resolve-active --site SITE_DEMO

# 显式选择已归档 bundle 回滚；不会隐式猜测目标
./build/cpp/amr_map_compiler rollback \
  /absolute/artifacts/SITE_DEMO/0.0.9/manifest.json \
  --actor operator --reason "route acceptance regression"
```

这些数据库命令使用与其它 PostgreSQL CLI 相同的 `POSTGRES_*` 环境变量。

## 5. Adapter 与执行 fencing

EasyFullControl adapter 启动参数为：

```text
runtime_map_manifest=/absolute/path/to/manifest.json
map_manifest_sha256=<resolve-active 返回的 64 位 manifestSha256>
map_activation_generation=<resolve-active 返回的正整数>
```

三项必须作为同一部署锚点下发。adapter 会对 manifest 原始字节重新计算 SHA-256，
并要求它与 `map_manifest_sha256` 完全一致；只验证 manifest 内列出的四个 artifact
hash 不足以证明实例加载的是数据库 ACTIVE pointer 对应的 manifest。不要手工复制旧
generation，也不要从另一个目录计算 SHA 后混用。

仓库内默认 bundle 的 manifest SHA 在 adapter 构建时由 CMake 固定，仅用于
checked-in smoke/default。部署覆盖 `runtime_map_manifest` 时必须同时覆盖数据库返回的
`map_manifest_sha256` 和 generation，不能沿用这个编译期默认值。

adapter 从 bundle 得到 RMF graph 路径，并逐点、逐有向边核对 graph 与 mapping 的
名称、端点、投影 pose 和限速。计划路线直接查表得到 waypoint code、Location、
floor/mapId、VDA node/edge 和 RMF lane，不再生成 `N-...` / `E-...` identity；
VDA state 回程同样按 VDA node 查回 RMF waypoint。

创建订单时 repository 优先使用 Site 的 active map，要求 pickup/dropoff 属于同一
版本，并保存版本与 generation。RMF request 使用该版本中显式的 RMF waypoint。
route JSON 携带：

```text
siteCode + mapVersion + sourceSha256 + manifestSha256
  + activationGeneration + per-waypoint mapId
```

对 runtime map path，Kernel 分别要求 fragment/aggregate 携带完整且彼此一致的
site/version/source/manifest/generation，并与订单创建时的 pin 完全匹配；每个 node
的 `mapId` 必须为 `{siteCode}/{mapVersion}/{floorCode}`。PostgreSQL route node/edge
解析也固定到 route/order 的 map version。旧记录的空 runtime identity 仍保留
PUBLISHED fallback 兼容；该 legacy 路径不等同于 V0.48 的完整 identity fencing。

## 6. Active Runtime 只读 API

独立 C++ `amr_map_service` 提供 Map Studio 和 Operations UI 的第一组真实地图
读接口：

```text
GET /api/v1/maps/current
GET /api/v1/maps/current/ui-map
GET /api/v1/maps/current/locations?type=&floorCode=&enabled=
```

进程必须显式配置 `MAP_SITE_CODE`。启动时它通过
`PostgresMapRepository::find_active` 读取该 Site 的 `site_map_runtime`，再从数据库
记录的 manifest URI 调用 `load_runtime_map_bundle`。Site 尚无 ACTIVE pointer 是合法
空状态：进程继续监听，`/healthz` 返回 `activeMapLoaded=false`，三个 runtime 地图
接口返回 `404 MAP_RUNTIME_NOT_FOUND`。以下任一不完整或不一致状态都会 fail
closed，进程不会进入监听状态：

- ACTIVE pointer 存在但 generation 不是正整数；
- active version 不是可运行的 `PUBLISHED/ARCHIVED` catalog 状态，或 map version ID、Site、version、source SHA、
  compiler、manifest SHA 任一项缺失；
- manifest/bundle 严格校验失败；
- bundle identity 与数据库 active metadata 不一致；
- manifest、RMF、VDA5050、UI 或 Gazebo artifact 的 canonical path 与数据库记录
  不一致。

本地启动示例（数据库连接沿用 `POSTGRES_*`）：

```bash
MAP_SITE_CODE=SITE_DEMO MAP_SERVICE_PORT=8084 \
  ./build/cpp/amr_map_service
```

默认只监听 `127.0.0.1`；只有在受控服务网络中才显式设置 `MAP_SERVICE_HOST`。

`amr_map_service` 是可信服务网内的只读进程，当前不内置 TLS/Bearer 校验。生产流量
必须先经过执行 OpenAPI `bearerAuth` 的 API Gateway，并限制服务监听地址与网络策略；
不能把 `MAP_SERVICE_HOST=0.0.0.0` 的直连端口暴露到不可信网络。

`GET /api/v1/maps/current` 返回该进程已加载的 `RuntimeMapSummary`，包括
`mapVersionId/siteCode/mapVersion/status/sourceSha256/compilerVersion/
manifestSha256/activationGeneration/uiMapUrl`。这里的 current 是启动时从 ACTIVE
pointer 解析并成功加载的 runtime snapshot，不是“任意 PUBLISHED catalog version”。
响应只给出 HTTP `uiMapUrl`，不泄漏服务端 artifact 绝对路径。

`GET /api/v1/maps/current/ui-map` 在同一响应中返回 `runtime` summary 和已由 strict
loader 校验的原始 `mhs.ui-map/v1` read model。前端必须把二者作为同一个 fenced
snapshot 消费，不能把缓存 UI artifact 与另一份 manifest SHA 或 generation 组合。

`GET /api/v1/maps/current/locations` 从同一 bundle 的 Location/Waypoint 映射生成
`code/name/type/floorCode/x/y/enabled/waypointCode`，可按 type、floorCode 和 enabled
过滤。`locationId` 只是可选实现字段，业务 identity 使用稳定 Location code；未知、
重复或非法 filter 返回 `400 VALIDATION_ERROR`。

V0.50 P5A-B 还提供与 ACTIVE snapshot 隔离的无状态校验端点：

```text
POST /api/v1/maps/validate
```

请求体是导入或粘贴得到的原始 `mhs.map/v1` JSON 字节，服务直接调用 compiler 0.2
权威 parser，不能由前端先解析再序列化。校验完成后，合法和不合法领域结果都返回
HTTP `200`；`data` 固定携带 `valid/issues/canonicalSource/sourceSha256/compilerVersion`，
每个 issue 固定携带 `code/path/severity/message`，severity 只可能是 `WARNING` 或
`ERROR`。只有 `valid=true` 时 canonical source/SHA 非空；`413` 和 `415` 分别表示
请求超过 4 MiB 和媒体类型错误。草稿 `site.code` 必须与进程的 `MAP_SITE_CODE` 一致，
跨 Site 输入返回 `SITE_SCOPE_MISMATCH` 领域 issue。

Compiler 对草稿统一执行资源上限：JSON depth/event 为 `32/250000`，
Floor/Waypoint/Lane/Location 为 `256/20000/40000/20000`，单个/合计 properties 为
`64 KiB/1 MiB`，canonical source 为 `4 MiB`，响应 issue 最多 `256` 个并用
`ISSUE_LIMIT_EXCEEDED` 标记截断。共享 C++ HTTP server 还限制 header/body 为
`64 KiB/4 MiB`，整次读取与整次响应写入各使用 5 秒绝对 deadline；慢速滴字节不会
无限占住单线程服务。畸形 request-line、非法或重复 header、Transfer-Encoding 会在
进入业务 handler 前拒绝。

该端点不读取或修改 runtime pointer，不访问地图版本仓储，不写 artifact，不执行
compile/import/publish/activate/rollback，因此 Site 没有 ACTIVE map 时也可以校验本地
草稿。它不是生命周期控制面，不会返回 generation 或把 canonical source 标记为
PUBLISHED/ACTIVE。`mhs.ui-map/v1` 缺少完整 source identity，Map Studio 也禁止从
ACTIVE read model 逆推草稿。

Map Service 不监听数据库变化，也不热重载。ACTIVATE/ROLLBACK 后，旧进程仍诚实
报告它已经加载的旧 generation；维护窗口必须像处理 adapter 一样重启 Map Service，
再用 `/healthz` 和 `/api/v1/maps/current` 复核三锚点后恢复流量。草稿 validation
虽然使用 POST，但在 `amr_map_service` 内仍是无状态计算，不写 PostgreSQL 或 artifact。
V0.54 的持久化、候选 compile/review 与 catalog publish 由下面独立 authoring service
承担；两个服务不能合并理解为 runtime 写入口。compile 只生成候选 bundle并推进
VALIDATED；publish 只改变 catalog，activate/rollback 仍由维护窗口流程控制。

## 7. P5A-E Authoring/Publish 与 Runtime 隔离

P5A-D1 新增独立 C++ `amr_map_authoring_service`。它复用 PostgreSQL repository，
但不修改 `site_map_runtime`；P5A-E 仅为 impact review 读取并严格校验 ACTIVE bundle。
进程必须配置
`MAP_SITE_CODE`，数据库连接沿用 `POSTGRES_*`；默认监听 `127.0.0.1:8085`，可通过
`MAP_AUTHORING_SERVICE_HOST` / `MAP_AUTHORING_SERVICE_PORT` 调整，审计 actor 可通过
`MAP_AUTHORING_CREATED_BY` 配置。P5A-D2 还要求必填绝对
`MAP_AUTHORING_ARTIFACT_ROOT`；所有实例必须共享相同 POSIX mount 和固定 compiler
配置。进程会在监听前规范化该值，拒绝相对路径、`/`、非 canonical absolute spelling，
并从 `/` 开始逐级检查或创建目录；任一父级或 root 是 symlink、非目录、不可访问或
不可创建都会启动失败，避免经 symlink traversal 写到配置边界之外。

它只暴露以下地图 authoring 边界：

```text
GET  /healthz
GET  /api/v1/maps/versions
POST /api/v1/maps/versions
GET  /api/v1/maps/versions/{mapVersionId}/source
POST /api/v1/maps/versions/{mapVersionId}/compile
GET  /api/v1/maps/versions/{mapVersionId}/ui-map
GET  /api/v1/maps/versions/{mapVersionId}/impact
POST /api/v1/maps/versions/{mapVersionId}/publish
```

Save 的请求体是最多 4 MiB 的原始 `mhs.map/v1` JSON，并必须携带 lowercase 64 位
`X-Map-Source-Sha256`。服务端重新运行 compiler 权威 parser，补充 configured-Site
scope 校验，并以重新生成的 canonical source/SHA 为最终事实：invalid source 返回
`422 MAP_SOURCE_INVALID`，header 缺失或格式错误返回 `400 SOURCE_IDENTITY_REQUIRED`，
header 与 canonical SHA 不同返回 `412 SOURCE_IDENTITY_MISMATCH`。只有全部通过后，
才原子保存规范化 topology 和 immutable `DRAFT`。新版本返回 `201`；同
Site/version、同 SHA 和 exact source 的重放返回 `200` 及 `idempotentReplay=true`；
同 Site/version 不同 identity 返回 `409 MAP_VERSION_CONFLICT`，永不覆盖。

`GET /api/v1/maps/versions` 只列 configured Site 中具备 source SHA identity 的
lightweight summary，按 `created_at DESC, id DESC` 确定性排序，不加载 canonical
body；无 SHA 的 pre-compiler seed row 被排除，已有 SHA 但无 exact bytes 的 legacy
row 仍保留。summary 中的
`sourceAvailable` 表示能否安全 reopen。`GET .../{id}/source` 只在同一 Site 内按 UUID
回读 exact canonical bytes 和 identity；不存在返回 `404`，legacy row 没有 exact
bytes 时返回 `409 MAP_SOURCE_BYTES_UNAVAILABLE`。返回前 repository 还会复核 exact
bytes SHA 与持久化 identity，一致性破坏时 fail closed。

migration 005 为 `map_versions` 增加 nullable `source_canonical text`。新值必须同时
满足 UTF-8 bytes 不超过 4 MiB、`source_canonical::jsonb = source_payload`，以及 exact
bytes SHA-256 等于 `source_sha256`。历史行保持 NULL，不从 JSONB 重新序列化伪造
source；只有 original source exact replay 同时匹配 Site/version、SHA 和 JSONB payload
时才安全 backfill，已有非空 canonical 必须逐字节匹配且绝不覆盖。

前端仅在当前 revision 仍为 valid、且浏览器重新哈希 server canonical 成功时开放
Save。版本目录和 source reopen 走独立的
`VITE_MAP_AUTHORING_API_PROXY_TARGET`；reopen 会交叉核对 catalog/response identity，
按 UTF-8 exact bytes 重算 SHA，然后载入 source 并再次调用无状态权威 validation。
Save/reopen 都有 revision 和 request-generation fence，旧异步响应不能覆盖新编辑。

P5A-D2 Compile 无 request body，必须携带 selected catalog row 的 lowercase
`X-Map-Source-Sha256`。前端仅对 `DRAFT + sourceAvailable` row 开放按钮；服务只按
configured Site/UUID 回读 exact canonical bytes，重新验证 Site/version/SHA 后，才以
固定默认 options 同步生成五产物。输出路径只能由服务推导为 artifact root 下的
UUID/compiler-token/source-SHA，不接受客户端路径且响应不返回绝对 URI。catalog 和
source summary 增加 nullable `compilerVersion/manifestSha256`；compile receipt 返回
版本/source/compiler/manifest identity 与 replay。

五产物通过 sibling temporary directory 原子 rename。之后 repository 才在短事务中
锁定并复核 source identity；首次 DRAFT transition 要求原 artifact metadata 为空，
一次写入完整 identity 并置 `VALIDATED`。filesystem 或最终数据库失败保持 DRAFT；
相同已落盘 bundle 可 exact retry，不同内容 fail closed。advanced lifecycle exact
replay 保留 `VALIDATED/PUBLISHED/ARCHIVED` current status。compile 不读写 ACTIVE
pointer、generation 或 activation ledger。同步单线程 listener 的 compiler CPU 不受
5 秒 socket deadline 中断，部署入口必须限制并发、速率和请求时长。

P5A-E 的两个 GET 都要求 selected candidate 的 source/manifest 双 SHA，并通过 strict
bundle loader。`ui-map` 返回 compiled candidate read model；`impact` 只把 candidate
与 ACTIVE identity+generation 比较，同时返回 independent current PUBLISHED identity。
policy 固定 `mhs.map-impact/v1`，包含 `NONE/SOFT/MEDIUM/HARD`、collection counts、
projection flag、最多 256 条 sorted change、完整 total/truncation 与绑定未截断 review
的 SHA。三方 snapshot 发生漂移会 fail closed，调用方必须重新 review。

P5A-E Publish 要求同样双 SHA 和 exact
`impactSha256/expectedActive/expectedPublished` confirmation。首次只接受 VALIDATED；
repository transaction CAS ACTIVE 与 current PUBLISHED，原子归档旧 PUBLISHED 并推进
candidate。exact current PUBLISHED replay 幂等优先返回。receipt 固定
`runtimeChanged=false` 和当前 ACTIVE identity；publish 不改变 ACTIVE pointer、
generation、activation ledger，不执行 blocker，也不 reload adapter/Map Service。
因此旧 ACTIVE 可以在 catalog status 已变 ARCHIVED 时继续运行原 generation。

authoring service 仍不暴露 activate 或 rollback。direct PoC listener 没有 durable
publication approval/event ledger 或内建 RBAC；生产 Gateway 必须终止 Bearer auth、
执行角色授权，并用网络策略保护端口。Publish receipt 不能替代 activation ledger。

## 8. P5A-F1 Durable Maintenance Control 基础

独立 `amr_map_activation_service` 默认监听 `127.0.0.1:8086`，以
`MAP_SITE_CODE` 固定 Site，数据库配置沿用 `POSTGRES_*`。除公开 `/healthz` 外，
`/api/v1/map-runtime` 全部要求 strict Bearer：F1 GET 需要
`map.maintenance.read`，Open/Close POST 需要 `map.maintenance.operate`；F2A
activation-command POST 另需 `map.activation.execute`；F2B verification POST 另需
`map.runtime.verify`，四者互不隐含。服务只按
`MAP_ACTIVATION_AUTH_CONFIG_JSON` 中 raw token SHA-256 选择 principal；审计 actor
只能是该 principal 的 subject，不能由客户端正文指定。

公开 `/healthz` 只返回 `service/health` liveness，不暴露配置 Site、principal、window
或 artifact location，也不证明 PostgreSQL 或 artifact readiness。

边界固定为：

```text
GET  /api/v1/map-runtime/maintenance
GET  /api/v1/map-runtime/maintenance-windows?limit=
POST /api/v1/map-runtime/maintenance-windows
POST /api/v1/map-runtime/maintenance-windows/{windowId}/close
POST /api/v1/map-runtime/maintenance-windows/{windowId}/activation-commands
POST /api/v1/map-runtime/maintenance-windows/{windowId}/runtime-verifications
GET  /api/v1/map-runtime/runtime-verifications?limit=
GET  /api/v1/map-runtime/runtime-verifications/{verificationId}
GET  /api/v1/map-runtime/activation-events?limit=
```

`maintenance` 把 nullable OPEN window、数据库 desired ACTIVE/previous/current
PUBLISHED、六类 blocker count 和 strict artifact readiness 放在同一 observed snapshot
中。F2C 将当前 OPEN window 的 point-in-time verification 冻结为四态：无 HTTP command
为 `NOT_REQUIRED`；有 command 未验证为 `RELOAD_REQUIRED`；matching receipt 在 deadline
前为 `FRESH`；deadline 后为 `EXPIRED`。只有第二态设置
`runtimeReloadRequired=true`，只有第四态设置 `runtimeReverificationRequired=true`，且只有
`FRESH` 设置 `satisfied=true`。`onlineRolloutPerformed=false` 始终不变；只读
`actions.activate/rollback.eligible` 不能解释为授权或执行结果。list limit 默认 20，
范围 `1..100`，未知或重复 query fail closed。

两个 action target 分别 strict verify。任一 bundle 损坏不会让另一个 action 或整个
readiness 查询失败：该 action 返回
`artifactReady=false/eligible=false/reasons=[...,ARTIFACT_INTEGRITY_FAILED]`，另一项继续
独立计算，且响应不含异常文本或 artifact path。只有无法形成 snapshot 的未分类内部
错误才返回 500；这条隔离规则不适用于 authoring candidate review/publish 的写前 strict
gate。

Open/Close command 都要求 `1..128` visible-ASCII `Idempotency-Key` 和 strict JSON，
principal subject、reason 与 change/verification reference 均以 UTF-8 byte 上限校验并
拒绝 C0/DEL 控制字符；repository 在进入 libpq 前重复执行该安全边界。server
保存 request SHA；exact replay 返回同一 window，不同 payload 的 key reuse 返回
冲突。Open body 只有 `reason/changeReference`。F2B Close body 只有
`reason/verificationReference/expectedActive/runtimeVerificationId`，其中 expectedActive 是 nullable exact
map UUID/source SHA/manifest SHA/generation database fence；漂移时 window 保持 OPEN。
首次 Open 与 admission pause 原子提交；Close、ACTIVE CAS 和 admission resume 也原子
提交。window 从 `OPEN` 单向进入 `CLOSED`，不会超时自动关闭。

Open/Close receipt 的 `admissionPaused` 是 repository 在持有 Site mutation lock 时观察到
的当前 Site gate，而不是由返回 window 的 status 推导。历史 key 会重放原 window 的当前
durable state；若 W1 已 CLOSED、随后 W2 已 OPEN，再重放 W1 的 open 或 close，receipt
应为 W1/CLOSED、`idempotentReplay=true`、`admissionPaused=true`。

F1 阶段没有 HTTP Activate/rollback/execute。Open/Close 对
`site_map_runtime`、generation、catalog lifecycle 和 `map_activation_events` 都是零
副作用；activation-events 只是既有成功 ledger 的只读历史。Close 的
`verificationReference` 是外部 runbook/工单引用，不是 runtime instance ACK，也不能
证明在线 rollout。

## 9. P5A-F2A Approval-referenced Durable HTTP Execution

V0.56 在同一个 `amr_map_activation_service` 上增加：

```text
POST /api/v1/map-runtime/maintenance-windows/{windowId}/activation-commands
```

该 route 需要独立 `map.activation.execute`，不接受 `map.maintenance.operate` 代替；read、
operate、execute 三项权限互不隐含。body 最大 16 KiB，只接受 strict JSON 和 required
visible-ASCII `Idempotency-Key`：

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

两个 expected fence 都允许显式 `null`。ACTIVATE 的 target 必须是 exact current
PUBLISHED；ROLLBACK 的 target 必须是 exact previous/ARCHIVED。服务先查 durable replay；
新命令在写事务前读取 metadata 并严格校验 filesystem bundle。repository 再在既有
admission tables -> Site -> exact OPEN window 锁序内，事务性核对 blockers、完整数据库
bundle identity/URI、target、ACTIVE 与 current-PUBLISHED，并把 command、activation
event、catalog/runtime mutation 原子提交。readiness 只提供 UI 预览，不是这些写前与
事务内检查的替代品。

request hash 绑定 configured Site、window、operation、target、两个 expected fence、外部
approval reference、reason 和 authenticated actor。首次成功返回 `201`；exact durable
replay 返回 `200`、原 command/event/generation 与 `idempotentReplay=true`，不追加 event
或增加 generation；durable replay 查询先于新 mutation 的 OPEN-window 检查，所以原命令
成功后即使窗口已关闭，完全相同的重放仍返回原 receipt，但不会重新打开窗口或改变当前
admission gate；同 key 不同 command identity 返回 `409`。receipt 固定明示
`runtimeChanged=true/runtimeReloadRequired=true/onlineRolloutPerformed=false`。

这里的 approved 只表示 executor 提交了 durable `approvalReference`。服务没有审批申请、
独立 approver、禁止自批或双主体状态机，不能把该字符串解释为系统验证过的四眼审批。
CLI 继续作为受二进制/数据库/网络权限单独限制的 break-glass 路径；它仍写 activation
event，却不创建 HTTP activation-command record。

HTTP 成功只改变数据库 desired runtime。服务不会 auto-close window，不会重启/reload
adapter 或 Map Service，不会收集 instance ACK，也不会在线切流。执行后必须继续保持
admission paused，完成三锚点 reload verification，再以新 ACTIVE fence Close。

## 10. P5A-F2B Single-instance Controlled Reload Verification

V0.57 在同一 control service 增加：

```text
POST /api/v1/map-runtime/maintenance-windows/{windowId}/runtime-verifications
```

它需要独立 `map.runtime.verify` permission、strict JSON、16 KiB body 上限和 stable
`Idempotency-Key`。请求不得包含 URL 或 instance ID；单一目标由进程启动配置
`MAP_RUNTIME_MAP_SERVICE_BASE_URL`、`MAP_RUNTIME_MAP_SERVICE_INSTANCE_ID` 固定，timeout
由 `MAP_RUNTIME_VERIFICATION_TIMEOUT_MS` 固定。HTTP client 不跟随 redirect，verification
response 使用更小的 size cap，且不会把 caller Bearer token 转发给 Map Service。
probe client 只支持 plain HTTP，当前没有 TLS/peer authentication；固定目标必须留在
loopback 或受控服务网络，禁止跨不可信网络或指向公网 Gateway。

```json
{
  "activationCommandId": "66666666-7777-4888-9999-aaaaaaaaaaaa",
  "expectedActive": {
    "mapVersionId": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee",
    "sourceSha256": "<64-lowercase-hex>",
    "manifestSha256": "<64-lowercase-hex>",
    "activationGeneration": 8
  },
  "adapterEvidenceReference": "RUNBOOK-2026-0812-ADAPTER-04",
  "reason": "controlled restart completed"
}
```

服务首先按 configured Site/key/request SHA 查询 durable receipt；exact replay 直接返回
`200/idempotentReplay=true`，不会再次访问网络，因此在 window 已关闭、服务重启或 Map
Service 离线后仍可恢复原结果。同 key 改 actor、window、command、ACTIVE fence、evidence
或 reason 返回 `409`。

新请求在数据库事务外读取 expected fence，然后依次 GET fixed Map Service `/healthz` 和
`/api/v1/maps/current`。两份 response 都必须是 strict success envelope 和 HTTP 200；health
必须 `health=ok/activeMapLoaded=true`。两者的 Site、map UUID、version、source SHA、compiler、
manifest SHA 与 generation 必须互相相同，并精确匹配 requested fence 和数据库 current
ACTIVE。Map Service 只在启动时从数据库加载并 strict validate manifest/bundle，因此成功
probe 同时表示该实例以 `MAP_SERVICE_DB_BUNDLE_LOAD` 验证了 catalog path 与 bundle 内容；
control service 不返回内部 URL、path 或 raw response。

网络 probe 通过后，repository 才开始写事务并重新锁定 exact OPEN window、指定 command
和 current ACTIVE。command 必须属于同一 Site/window，且其 activation generation/target
三锚点等于 current ACTIVE、expected 与 observed identity。任何 probe 失败或前后漂移都
返回失败且不写 success row；成功才写 immutable `map_runtime_verifications` receipt，首次
返回 201。receipt 明示：

```text
mapServiceVerifiedBySystem=true
manifestPathVerifiedBy=MAP_SERVICE_DB_BUNDLE_LOAD
adapterEvidenceKind=EXTERNAL_REFERENCE
adapterVerifiedBySystem=false
adapterAckCollected=false
runtimeReloadRequired=false
onlineRolloutPerformed=false
```

`adapterEvidenceReference` 只是 authenticated operator 提交的外部 runbook/log 引用，系统
没有访问 Adapter，也没有确认其 loaded identity。snapshot 的 `runtimeVerification` 只描述
当前 OPEN window 最新 HTTP command：无 command 时 `required=false/satisfied=false`；有
command 未验证时 `required=true/satisfied=false`；只有仍为 `FRESH` 的 matching receipt 才是
`required=true/satisfied=true`。matching receipt 过期后为 `EXPIRED`，且
`required=true/satisfied=false`。该状态是关窗工作流 fence，不是持续健康监控。

### 10.1 P5A-F2C Receipt Audit 与 Freshness Gate

`MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS` 是 server-only 配置，默认 300，启动时严格限制
为 `30..3600`。client request 和 idempotency hash 都不能提供或覆盖 TTL。写 receipt 时
PostgreSQL 在同一语句持久化 `verified_at`、`freshness_max_age_seconds` 与
`fresh_until=verified_at+max_age`；读取时以数据库当前时钟动态派生 `fresh`，应用进程时钟
不参与 gate。migration 011 回填既有 receipt 的 deadline；早于 deadline 的证据仍是
immutable audit record，过期后不会被静默延长。

configured-Site 只读 API 为：

```text
GET /api/v1/map-runtime/runtime-verifications?limit=20
GET /api/v1/map-runtime/runtime-verifications/{verificationId}
```

两者只接受 `map.maintenance.read`。list newest-first，`limit` 默认 20、严格唯一且范围
`1..100`；detail 只接受 lowercase UUID 且不接受 query/body。repository 始终把 Site 放进
查询条件，因此不存在和 cross-Site receipt 都返回同一
`404/MAP_RUNTIME_VERIFICATION_NOT_FOUND`。响应包含 immutable command/window/ACTIVE、
observed Map Service、verifier、reason、Adapter 外部 evidence、`verifiedAt/freshUntil/fresh`，
但不返回 idempotency key、request SHA、probe URL/path/token/raw body 或 transport failure。
audit GET 不返回 POST 专用的 `idempotentReplay`。

Close 仍是独立操作，不会由 verification 自动触发。只要 window 中执行过 HTTP command，
Close 就必须携带 `runtimeVerificationId`；repository 在同一事务锁定并确认 latest command、
current ACTIVE generation 与 receipt，然后用数据库时钟要求 `fresh_until > now`。过期返回
`412/MAP_RUNTIME_VERIFICATION_EXPIRED` 且 window 保持 OPEN，不产生部分 close/admission
resume。ACTIVATE receipt 不能在后续 ROLLBACK 后复用。没有 HTTP command 的兼容 window
仍可显式传 null。Close 的 exact successful replay 继续优先于 freshness gate，保证原结果
可恢复。

verification POST 的 exact replay 同样优先：即使 receipt 已过期也返回原 ID、
`verifiedAt/freshUntil`，不重新 probe、不延长 deadline。要重新验证，caller 必须生成新的
idempotency key；服务重新运行 live probe 并写新 immutable receipt。TTL 只缩短一次 Close
可使用的证据窗口，不把 point-in-time probe 变成持续健康证明，更不代表 Adapter ACK。

## 11. 维护窗口操作顺序

1. 在 Map Studio 读取 strict candidate/ACTIVE impact，确认三方 fence 后执行 catalog
   Publish；复核 receipt `runtimeChanged=false`。此步不要求 runtime 已 drain。
2. 由具有 `map.maintenance.operate` 的 principal 幂等 Open window；确认
   `admissionPaused=true`。数据库 gate 从此拒绝新订单和新 STARTING/RUNNING simulation。
3. 轮询 authenticated `GET .../maintenance`，让已有订单、outbox 和 simulation 清空；
   blocker `clear=true` 只是当前 readiness，不能自动触发动作。
4. 对已 PUBLISHED manifest 执行 `runtime-validate`，并核对其 identity 未变化。
5. 在仍为 OPEN 的窗口内，以 `map.activation.execute` principal 调用 window-scoped
   `activation-commands`，提交 readiness 返回的 exact target/ACTIVE/PUBLISHED fence、
   外部审批引用、reason 与稳定 idempotency key；记录 command/event ID 和 generation。
   正常产品路径不使用 CLI；CLI 仅保留为受额外权限限制的 break-glass 手段。同一 OPEN
   window 一旦已有 HTTP activation command，repository 会拒绝后续 CLI ACTIVATE/ROLLBACK，
   防止 durable command 与 current generation 漂移并把 Verify/Close 卡死。
6. 用 `resolve-active` 复核结果；把 exact manifest 路径、返回的 manifest SHA 和
   generation 三项一起配给 adapter。
7. 在外部重启 adapter 和该 Site 的单一 Map Service。记录 Adapter 外部 evidence；本阶段
   不提供 Restart 按钮、supervisor 命令或多实例滚动切流。
8. 以 command ID、exact database ACTIVE fence、Adapter evidence reference、reason 与稳定
   key 调用 `runtime-verifications`。确认系统返回 Map Service live probe receipt，且明确
   `fresh=true/status=FRESH`、`adapterAckCollected=false/onlineRolloutPerformed=false`。
9. 以 exact database ACTIVE fence、reason、verification reference 和 receipt ID 幂等 Close
   window；只有仍为 `FRESH` 且成功 close 后新订单/simulation admission 才恢复。若状态已
   `EXPIRED`，用新 key 重新 Verify，不要重放旧 verification key。
10. 若验收失败，保持 window OPEN，重新读取 readiness，并以新的稳定 key 对 exact
   previous/ARCHIVED target 提交 `ROLLBACK` activation-command；按新的 generation 重启
   并复核，确认成功后再 Close。只有产品控制面不可用的 break-glass 情况才改用 CLI。

## 12. V1 尚未包含

- 多实例在线 prepare/load/ACK/quorum/commit 与自动流量切换；
- 有活动订单时的双 generation 共存、任务迁移或无停机切图；
- runtime 自动监听数据库并热重载 graph；
- artifact 对象存储、签名、远程分发和不可变保留策略；
- 真实多楼层 lift/door resource 和三维 Gazebo 设备联动；
- 系统内四眼 activation approval、durable publication approval/audit、自动进程重启、
  Adapter system probe/ACK、Map Studio
  SLAM 背景、通用版本 diff 和在线协同；P5A-F1 已提供
  独立 runtime control listener 的 Bearer RBAC、durable window/admission gate、readiness
  与 activation history，P5A-F2A 已提供 approval-referenced durable HTTP runtime
  mutation；P5A-F2B 已提供单 Map Service live probe 与 durable verification，P5A-F2C 已
  提供 receipt GET/list、freshness policy 与 Close expiry gate，
  但不把 Adapter 外部 reference 误报为 system ACK，也不 auto-restart/online rollout。当前还已
  提供 ACTIVE runtime UI/Location 读模型、source-first 结构化/native SVG 编辑，
  P5A-D1 immutable DRAFT Save/catalog/exact-source reopen、P5A-D2 atomic compile
  -> `VALIDATED`，以及 P5A-E strict review/impact/catalog publish。

Active runtime 读 API、无状态 source validation 和独立 authoring 是三条隔离边界。
下一地图产品化阶段补系统内四眼审批、Adapter machine ACK 和多实例 online rollout；
自动 supervisor/reload 仍须部署层设计。已完成的 Save、Compile、Publish、
Open/Close window 都不能直接改写运行中 bundle；F2A execute 也只改变数据库 desired
identity，进程加载状态必须单独验证。
