# 前端架构

## 1. 技术选择

前端采用：

- React
- TypeScript
- Vite
- lucide-react

Web UI 是主要产品形态。若现场需要桌面应用，后续使用 Electron 或 Tauri 封装同一套 Web 应用，不另起一套桌面 UI。

## 2. 应用划分

第一版先建立一个 Web 应用：

```text
apps/operations-ui
```

后续在同一应用内按模块扩展：

- Operations Desk
- Map Studio
- Fleet Console
- Simulation Center
- System Console

## 3. 与后端关系

```text
React / TypeScript Web UI
   |
HTTP / WebSocket
   |
C++ API / Kernel / Gateway services
   |
Open-RMF / VDA5050 / ROS 2 / Gazebo
```

前端不直接连接 ROS 2、RMF 或 MQTT。所有业务和状态都通过 C++ 后端提供的 HTTP/WebSocket 接口进入前端。

## 4. 地图技术方向

P5A Map Studio 已完成 P5A-F2C。V0.60 在既有只读、严格本地校验、Source-first
结构化/图形化编辑、不可变 `DRAFT` 持久化/reopen、persisted compile、candidate impact/
publish 之上，补齐 durable maintenance window/admission gate，并增加 approval-referenced、
window-scoped ACTIVATE/ROLLBACK command，并增加单 Map Service live probe、durable
verification receipt 与 Close gate。进程仍由外部重启，Adapter 只有外部 evidence；不会
自动 reload 或完成 instance ACK/多实例 rollout。
C++ map service 从 PostgreSQL 解析 Site active runtime，严格加载
manifest bundle 并核对 site/version/source SHA/manifest SHA/generation 后，向前端
返回 compiler 0.2 的 `mhs.ui-map/v1` 读模型。前端再次校验 runtime
identity，然后按楼层渲染 waypoint、source lane、跨层 portal 和业务
Location，并支持选中 waypoint/lane/location 查看 compiler identity 和属性。

P5A-B 先将 ACTIVE runtime 与本地草稿明确隔离。草稿只能通过本地文件导入或
粘贴原始 `mhs.map/v1` JSON 创建；浏览器把未解析的原始字节提交给
`POST /api/v1/maps/validate`，由 C++ compiler 0.2 的同一严格 parser 返回稳定
JSON Pointer issue、canonical source 和 source SHA。这样重复 JSON key 不会因
前端先 `JSON.parse` 而丢失；草稿 Site 与 `MAP_SITE_CODE` 不一致时权威 parser
边界补充 `SITE_SCOPE_MISMATCH`。只有当前 revision 校验有效时才展示 source preview
并允许逐字节导出服务端返回的 canonical JSON；浏览器会先重算 canonical source 的
SHA-256 并与响应 identity 比较；优先使用 Web Crypto，在普通私网 HTTP 等
`crypto.subtle` 不可用的环境使用同字节语义的本地 SHA-256 实现。任何编辑都会使旧
校验结果失效。文件导入使用 fatal UTF-8 解码，不会用替换字符悄悄改写非法输入字节，
异步读取也使用 generation fence，旧文件读取结果不能覆盖更新的编辑。

P5A-C 只允许当前 revision、且由浏览器重新计算 SHA-256 与响应 identity 一致的
服务端 `canonicalSource` 打开结构化 session。前端使用 lossless token parser 构建
`mhs.map/v1` 写模型；`properties` 作为 opaque token 原文保留，不经过普通
`JSON.parse`/`JSON.stringify` 改写。Floor、Waypoint、Lane 和 Location 以内部
`editorId` 互相引用，业务 code/VDA/RMF identity 的本地修改不会让 UI selection
或未提交引用漂移。表单支持地图 metadata、Floor、Waypoint、Lane、Location CRUD，
删除被引用对象时 fail closed，并提供 50 步 undo/redo。

Source 编辑画布是与 ACTIVE `MapTopologyBrowser/MapStudioCanvas` 完全隔离的 native
SVG 组件，不使用 Konva。它按楼层源坐标支持 waypoint 选择、pointer drag、空白新增、
两点 Lane 连线和跨楼层 Lane portal，并由结构化表单精确新增跨楼层 Lane；pointer
move 只更新 transient
位置，pointer up 四位小数提交一次。画布有显式可交互对象预算，超限时停止创建 SVG
交互树，但原始 Source 和权威校验仍可使用。刚从 canonical 打开时标记
`SERVER VALIDATED`；任何结构化、图形化或 raw 修改后立即标记
`LOCAL SOURCE / UNVALIDATED`，并清除旧 validation、source SHA、preview 和 export
资格。invalid 权威校验保留当前 session 以便继续修复；valid 才用新的、重新哈希过的
canonical rebase session 并恢复 canonical 导出。

P5A-D1 在独立的 `amr_map_authoring_service` 上增加持久化边界。Save 只对当前
revision 的 `valid=true`、browser-rehashed server canonical 开放，并逐字节提交
`canonicalSource` 及对应 `X-Map-Source-Sha256`。服务端再次运行权威 parser，核对
configured Site 和 canonical SHA 后，才把 exact canonical bytes、JSONB payload 与
规范化拓扑原子保存为 immutable `DRAFT`。成功新建和 exact replay 分别返回
`201`/`200`；同 Site/version 的不同 source identity 返回冲突，前端不会覆盖。

前端自动加载 configured-Site 版本目录，目录不携带最多 4 MiB 的 source body，并以
`sourceAvailable` 决定是否允许 reopen。reopen 单独读取 exact canonical source，核对
响应与目录中的 version/Site/SHA，再由浏览器按 UTF-8 exact bytes 重算 SHA；通过后
载入 source session 并重新调用权威 validation。Save 和 reopen 都绑定发起 revision/
request generation；用户已继续编辑或较新请求已开始时，旧异步完成不能把当前 Source
误标 clean 或覆盖。任何本地修改都会清除 persisted binding，直到当前新 revision
再次校验并保存。

P5A-D2 的 Compile 按 catalog DRAFT identity 发起无 body POST，并携带所选 row 的
source SHA。后端只读数据库 exact source，以服务端固定配置写五产物并返回不含绝对
URI 的 compiler/manifest receipt；成功后前端刷新 catalog，只有 status=DRAFT 且
sourceAvailable=true 的 row 显示可用 Compile。请求 generation fencing 防止旧响应
覆盖较新的目录/选择；compile 不改变当前 Source editor revision 或冒充 publish。

P5A-E 对具备完整 compiler/manifest identity 的 catalog row 打开独立 candidate
review。前端并行请求 `GET .../{id}/ui-map` 与 `GET .../{id}/impact`，两者都携带所选
row 的 `X-Map-Source-Sha256`、`X-Map-Manifest-Sha256`，并把响应 candidate identity
与 selection、strict `mhs.ui-map/v1` identity 交叉核对。review 页面复用只读 topology
browser，但与 ACTIVE browser、valid-source preview 和 Source editor 分离；未保存的
本地修改会明确提示不属于本次 compiled snapshot。

Impact 面板固定展示 candidate、ACTIVE baseline+generation、current PUBLISHED、
`NONE/SOFT/MEDIUM/HARD` overall level、五类 collection count、projection flag、最多
256 条变化以及完整 `totalChanges/changesTruncated/impactSha256`。Publish gate 只对
`publishEligible=true` 且 candidate status 为 `VALIDATED` 的同一 review 开放；操作员
必须输入 candidate version 并再次确认。请求 body 由已解析 review 构造，只含
`impactSha256/expectedActive/expectedPublished`，不从表单采集 actor、reason、时间或
activation 参数。

Publish 进行时冻结当前 review；成功后严格要求 receipt `runtimeChanged=false`、
candidate status=PUBLISHED、candidate/impact/active identity 一致，再刷新 catalog。
失败被视为结果可能不确定：清除旧 review、刷新 catalog，并要求操作员先确认是否已经
PUBLISHED，不能盲目重放旧 confirmation。selection/review/publish 都有 AbortController
与完整 candidate identity generation fence，旧异步完成不能覆盖新选择。

P5A-D1 Save 仍不写 artifact，也不执行 compile、publish、activate 或 rollback；
P5A-D2 Compile 也不 publish。P5A-E Publish 只更新 catalog，不 activate。
`mhs.ui-map/v1` 缺少 `baseVersion`、source lane 的
`rmfLaneName/reverseRmfLaneName` 等源字段，因此 UI 禁止从 ACTIVE read model
逆向构造草稿；legacy row 缺少 exact canonical 时也 fail closed，不从 JSONB 猜测。
ACTIVE browser、valid-source preview 和 Source editor 各自保持只读/预览/写入边界，
结构化编辑不能直接修改 active bundle，也不能绕过 validate 或后续
compile/publish/activation 控制面。Publish receipt 的 `runtimeChanged=false` 是强制
边界；ACTIVE 可能在新 publish 后以 ARCHIVED catalog status 继续服务原 generation。

P5A-F1 maintenance surface 独立读取 database desired ACTIVE、current PUBLISHED、previous、
OPEN window、六类 blocker/readiness 与 activation history，并以 durable Open/Close 暂停或
恢复 Site admission。P5A-F2A 只在 OPEN window 下展示 activation-command 表单：operation、
target 与 ACTIVE/PUBLISHED fence 来自当前 strict snapshot，操作员另填外部
`approvalReference`、reason 和精确文本确认。UI session mode 只控制控件可见性，真正的
`map.maintenance.read/operate` 与 `map.activation.execute` 仍由服务端逐 route 判断。
成功 receipt 继续显示 window OPEN、`runtimeReloadRequired=true` 与
`onlineRolloutPerformed=false`；UI 不把外部引用冒充系统内四眼审批，也不把 desired
generation 冒充 instance-loaded identity。

P5A-F2B 在同一 OPEN window 内增加独立 runtime verification 面板。F2C snapshot 以
服务端 `runtimeVerification.status` 及 `required/satisfied/fresh` 驱动
`RELOAD_REQUIRED -> FRESH`，不是浏览器本地猜测。操作员只能填写 Adapter 外部 evidence
reference、reason 和 exact
`VERIFY <site> <generation>` confirmation；页面没有 Restart 按钮。POST body 绑定 current
activation command 与 ACTIVE fence，服务端对 fixed Map Service 做 LIVE_PROBE。成功 receipt
明确 `adapterVerifiedBySystem=false/adapterAckCollected=false/onlineRolloutPerformed=false`。
Close 自动带不可编辑的 current `runtimeVerificationId`，required 未满足时 hook 和 UI 都
拒绝提交；后端仍是不可绕过的最终 gate。

P5A-F2C 把 snapshot 收紧为 `NOT_REQUIRED/RELOAD_REQUIRED/FRESH/EXPIRED`。UI 只在
`FRESH` 时允许 Close；`EXPIRED` 保留旧 receipt 的 verifier、`verifiedAt/freshUntil` 和
evidence 展示，同时设置 `runtimeReverificationRequired`，重新打开 Verify 引导并要求新
idempotency key。浏览器时间不决定 freshness。当前 UI 只消费 configured-Site
newest-first receipt list history，并明确标记 `FRESH/EXPIRED`；exact detail route 与严格
parser 是已有的服务/API/parser 能力，尚未接入独立 detail UI。GET 模型没有 POST
专用 `idempotentReplay`，也没有 key/hash/probe URL/path/token。历史 receipt 不自动成为
当前 Close fence。

后续渲染候选：

- Konva：当 native SVG 编辑在图层、锚点或对象规模上出现经验证的瓶颈时再评估。
- PixiJS：适合大规模实时渲染和大量车辆/轨迹动画。

P5A-C MVP 不引入 Konva 重依赖；如果百车实时轨迹渲染压力较大，再独立评估 PixiJS。

## 5. API 策略

- 以 `openapi/openapi.yaml` 为接口契约。
- 当前 TypeScript client 手工覆盖车辆与订单列表，后续从 OpenAPI 自动生成。
- Map Studio 只读版消费 `GET /api/v1/maps/current/ui-map`；map-service 进程在
  启动时由 `MAP_SITE_CODE` 钉住 Site，响应中的 runtime identity 是前端事实依据。
- Map Studio 草稿版把原始 `mhs.map/v1` 字节提交到
  `POST /api/v1/maps/validate`；HTTP `200` 同时承载 valid/invalid 领域结果，
  `413/415` 才是请求大小或媒体类型协议错误。该端点无持久化副作用。
- P5A-D2 把 `GET/POST /api/v1/maps/versions`、
  `GET /api/v1/maps/versions/{mapVersionId}/source` 交给独立 authoring service；Vite
  使用 `VITE_MAP_AUTHORING_API_PROXY_TARGET`，默认 `http://localhost:8085`，且该
  精确 route 必须先于较宽的 `/api/v1/maps` runtime/validation proxy 匹配。
- 目录只返回 version summary；Save 请求体是 exact server canonical bytes，必带
  lowercase 64 位 `X-Map-Source-Sha256`。source reopen 只接受 UUID path，并对缺少
  exact canonical 的 legacy row 返回 `409 MAP_SOURCE_BYTES_UNAVAILABLE`。
- `POST /api/v1/maps/versions/{mapVersionId}/compile` 无 body，必带 catalog
  `sourceSha256`；只允许 DRAFT row 的前端按钮调用。成功 receipt 只返回版本、source、
  compiler、manifest identity 和 replay，不返回 artifact URI。
- `GET /api/v1/maps/versions/{mapVersionId}/ui-map` 与 `/impact` 均必带 catalog 的
  source/manifest SHA，且使用 `cache: no-store`。impact 不接受自选 baseline，只能
  对比服务端同一 snapshot 的 ACTIVE。
- `POST /api/v1/maps/versions/{mapVersionId}/publish` 必带相同双 SHA 和 JSON content
  type；body 恰好确认 impact digest、nullable ACTIVE fence 和 nullable current
  PUBLISHED fence。成功只代表 catalog PUBLISHED，不能更新前端 ACTIVE runtime 视图。
- `/api/v1/map-runtime` 通过独立 activation-service proxy；raw Bearer token 只保存在
  React memory。GET、Open/Close、activation-command 与 runtime-verification 分别依赖
  read、operate、execute、verify 权限，四者互不隐含。
- `POST .../maintenance-windows/{windowId}/activation-commands` 发送 strict six-field body
  和稳定 `Idempotency-Key`。网络/timeout/5xx 结果不确定时只能原 body/key 重放；成功仅
  更新 desired runtime，必须在 reload/verification 后再 Close。
- `POST .../maintenance-windows/{windowId}/runtime-verifications` 发送 strict
  command/ACTIVE/evidence/reason body；URL/instance 不来自浏览器。结果未知同样保留原
  body/key 重放，success 后刷新 durable snapshot，Close 自动绑定 receipt ID。
- `GET /api/v1/map-runtime/runtime-verifications?limit=20` 是当前 UI 消费的 read
  permission immutable audit history；exact detail route 及严格 parser 已实现，但尚无独立
  detail UI 接线。`freshUntil/fresh` 是服务端数据库时钟事实；expired exact POST replay
  只恢复旧 receipt，不续期；UI 要重新验证时必须生成新 key。
- 结果未知的 raw body/key、发起 principal 和 Site 保存在 App 级 React memory，与短期 Bearer
  会话解耦：Map Studio 内部导航不会卸载该 attempt，页面 unload 有保护，未确认前不能
  logout；token 过期后只接受解析为同一 principal/Site 的新 token。重放前再次读取并核对
  上下文；只要重放未成功，任何 HTTP 错误都继续保留原 attempt，而不生成新 key/body。
- 若服务端已确定拒绝但原始 attempt 仍无法收敛，operator 必须先外部核对对应的
  maintenance-window 或 activation-command/event ledger，再通过 `ABANDON <site>` typed
  confirmation 显式放弃；UI 不会因 404/409/412 自动删除结果未知的 key/body。
- activation success receipt 必须把 `executedBy` 交叉匹配到发起快照 principal；该字段
  只来自服务端 Bearer 身份，不进入六字段 request body。
- 当前最小监控每 2 秒通过 HTTP 拉取；后续用 WebSocket 推送替代高频轮询。
- 前端只维护 UI 状态，不持有调度事实状态。

## 6. 当前骨架

当前已创建可连接真实 Kernel API 的 Operations Desk 最小监控，并完成
P5A-F2C Map Studio 持久化、编译、候选审阅/发布、verification history/freshness 与 runtime control 工作台：

```text
apps/operations-ui
```

当前界面包含：

- 车辆指标
- 车辆位置示意
- 车辆列表
- 任务表格
- 从车辆连接状态和任务恢复状态派生的告警面板
- API 连接状态、失败重试和最近更新时间
- Operations Desk / Map Studio 页面切换
- active runtime identity 和 `mhs.ui-map/v1` 严格校验
- 加载、无 active map、失败和重试状态
- 动态楼层切换、拓扑缩放映射和跨层 portal
- waypoint、source lane 和 Location 选中详情
- ACTIVE runtime / 本地草稿模式隔离
- 原始 `mhs.map/v1` 文件导入、粘贴和编辑
- C++ 权威校验、稳定 issue 列表和 valid-source preview
- browser-rehashed canonical gate、lossless token 和 opaque properties
- metadata/Floor/Waypoint/Lane/Location CRUD 与内部 editor identity
- 引用删除保护、50 步 undo/redo 和 invalid-session 保留
- 隔离 native SVG waypoint 拖拽/新增、Lane 连线、跨层新增和对象预算
- 仅对当前有效 revision 开放 canonical source 导出
- 仅对当前 valid、browser-rehashed canonical revision 开放 Save DRAFT
- configured-Site persisted version catalog、手动刷新和 `sourceAvailable` 状态
- exact canonical source reopen、catalog/response/browser SHA 三方 identity fencing
- Save/reopen revision 与 request generation fencing，以及编辑后 dirty binding
- DRAFT-only Compile 操作、compiler/manifest receipt 和完成后的 catalog refresh
- compiled candidate strict `ui-map` topology review，与本地 dirty Source 明确隔离
- ACTIVE/current-PUBLISHED identity、impact level/summary/change details 展示
- version 文本 + dialog 双确认的 VALIDATED-only Publish gate
- publish success/uncertain handling、catalog refresh 与 `runtimeChanged=false` 提示
- database desired ACTIVE/PUBLISHED/previous、OPEN window、blocker/readiness/history
- durable Open/Close、当前 admission gate 与历史 replay 状态分离
- approvalReference/reason/精确文本 gate 的 window-scoped ACTIVATE/ROLLBACK command
- activation exact retry、strict receipt，以及 reload/ACK/online-rollout 边界提示

当前验证入口：

```bash
make frontend-check
make frontend-test
make frontend-build
make operations-ui-smoke
make map-authoring-postgres-smoke
```

`frontend-test` 覆盖楼层 scene、跨层 portal、坐标边界，runtime API 的严格
envelope、无 active、网络失败和 identity drift，以及草稿校验 envelope、revision
失效、issue 解析、canonical 导出、lossless structured parse/serialize、CRUD/引用、
undo/redo、SVG viewport/四位坐标和对象预算边界；P5A-D1 还覆盖 exact canonical
body/header、`200` replay/`201` create、严格响应解析、目录/source URL/UUID、exact
UTF-8 SHA 复核和 Save/catalog/reopen 异步 fencing；P5A-D2 覆盖无 body compile、
selected UUID/SHA identity、DRAFT-only gate、严格 receipt、replay 和请求 fencing；
P5A-E 覆盖双 SHA candidate/impact GET、selection/UI-map/impact identity 交叉核对、
summary/total/change 严格解析、ACTIVE/PUBLISHED nullable fence 的 exact publish body、
禁止 activation/reason 字段、VALIDATED-only confirmation gate、publish receipt 与
abort/generation stale-response fencing；P5A-F1/F2A 覆盖 strict maintenance/command
envelope、route/body/key、ACTIVATE/ROLLBACK target fence、raw-body exact retry、stale
snapshot fencing 与成功后不 reload/不 auto-close flag。
`operations-ui-smoke` 会启动真实 C++ Kernel 和 Vite，通过前端代理创建订单、
回读车辆/订单列表，并校验 Map Studio `ui-map` 与保留原始 source bytes 的 draft
validation 代理契约。`map-authoring-postgres-smoke` 另以真实 PostgreSQL 和独立
authoring service 覆盖 exact canonical Save/replay、catalog/reopen、无 SHA legacy 过滤、
persisted-source compile、atomic artifact retry、`DRAFT -> VALIDATED`、重启回读和
runtime lifecycle 零副作用；安全 backfill 由 repository 单测覆盖。

## 7. 下一步

- 接入 OpenAPI 生成 TypeScript client。
- 设计 WebSocket 事件模型。
- 增加 incident API 和暂停、恢复、取消、重派操作。
- 已有 window-scoped desired-runtime execution/verification 不与 Save/Compile/Publish
  合并；下一步补 Adapter machine ACK 与多实例 prepare/load/ACK。
- 增加 durable publication approval/audit、Gateway RBAC、SLAM 背景和通用版本 diff。

P5A-F2C 的 runtime control 与 authoring proxy 继续分离。maintenance snapshot 的 readiness
仍是 point-in-time 建议；只有当前 OPEN window 与 ready target 才显示 command form，服务端
仍会重新验证权限、artifact、blocker 与 CAS。Open/Close 只表达“暂停/恢复准入”；
activation success 只表达“desired runtime committed”。窗口继续 OPEN；`FRESH` receipt
只表达“一个 configured Map Service 在有界时间内通过 point-in-time live probe，且 Adapter
外部证据已记录”，过期后必须重新验证；它不能显示为 Adapter ACK 或已完成 online
rollout。`approvalReference` 只能标作
外部记录引用，不能显示为系统内已完成四眼审批。
