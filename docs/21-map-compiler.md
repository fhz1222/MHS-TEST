# Map Import 与确定性 Compiler

## 1. 当前边界

V0.54 保留 V0.48 提供的生产导向 C++ 地图数据契约、严格校验器、0.2 确定性 Compiler、
PostgreSQL 导入/发布 repository 和命令行入口。统一源文件采用
`mhs.map/v1`，参考输入为
`examples/maps/mvp-simple-map.json`，对应的 checked-in golden 位于
`examples/maps/compiled/mvp-simple/`。

当前能力可以：

- 严格解析和校验统一地图 JSON。
- 把双向源 Lane 规范化为显式的两条有向 Lane。
- 确定性生成 RMF、VDA5050、UI、Gazebo 和 manifest 五个文件。
- 在 VDA artifact 中显式生成业务 Location 到 waypoint/RMF/VDA identity 的映射。
- 将地图以 `DRAFT` 导入 PostgreSQL，成功编译后置为 `VALIDATED`。
- 严格预检 bundle 后发布一个 `VALIDATED` 版本，并原子归档同 Site 的旧发布版本。
- 对相同输入安全重放，对同 Site/版本的不同输入拒绝覆盖。
- 为 Runtime Map Activation V1 提供 strict bundle loader、active/previous/generation、
  维护窗口 blocker、显式回滚和 CLI。

真实 EasyFullControl adapter 现在在启动时加载 manifest、RMF graph 和
`vda5050-map.json`，逐点/逐有向边核对后查表生成 node/edge/Location/mapId，
不再从 RMF waypoint 名称推导 `N-`/`E-` identity。地图发布不会自动热重载进程；
V1 必须清空阻塞项后激活，并重启或受控滚动加载。多实例在线 ACK 热切换仍未开发。
V0.49 启动了 Map Studio P5A 只读基础版：C++ map service 从 active runtime
严格 bundle 返回 `ui-map.json` 与 runtime identity，Operations UI 校验后
提供楼层切换和对象选择。V0.50 P5A-B 在独立本地草稿模式中导入或粘贴原始
`mhs.map/v1`，通过同一个 C++ parser 权威校验、预览有效源并导出 canonical JSON；
V0.51 P5A-C 只从当前 browser-rehashed server canonical 建立 lossless token session，
并增加结构化 CRUD、引用保护、50 步 undo/redo 和隔离 native SVG 图编辑。P5A-C
本身仍不持久化、不写 artifact，也不 compile/import/publish/activate。V0.52 P5A-D1 新增独立 C++ Map
Authoring Service：只接受权威有效且 server-canonical SHA identity 匹配的 source，
将 immutable source version 与规范化拓扑原子保存为 `DRAFT`，并提供 Site catalog
和 exact canonical source reopen。V0.53/P5A-D2 又增加 persisted exact source 的
显式同步 compile、server-owned 五产物原子写入和 `DRAFT -> VALIDATED`；
V0.54/P5A-E 增加 strict candidate UI-map、ACTIVE-only deterministic impact 与
confirmed catalog publish。Publish 仍不等于维护窗口 Activate。
完整运行边界见 `docs/22-runtime-map-activation.md`。

## 2. `mhs.map/v1` 数据契约

根对象只允许以下字段，全部必填：

| 字段 | 内容 |
| --- | --- |
| `schemaVersion` | 固定为 `mhs.map/v1` |
| `site` | Site 身份和时区 |
| `mapVersion` | 地图版本身份 |
| `floors` | 楼层定义 |
| `waypoints` | 点和协议映射 |
| `lanes` | 源路径定义 |
| `locations` | 业务站点 |

解析器是严格模式：未知字段、重复 JSON key、错误类型和缺少必填字段都会
产生 `ERROR`。标识符区分大小写，只允许字母、数字、`.`、`:`、`_` 和
`-`。

### 2.1 Site 与版本

```json
{
  "site": {
    "code": "SITE_DEMO",
    "name": "Demo Site",
    "timezone": "Asia/Shanghai"
  },
  "mapVersion": {
    "version": "0.1.0",
    "name": "MVP simple topology",
    "baseVersion": null
  }
}
```

- `site.code` 是稳定 Site 身份。
- `site.name` 和 `site.timezone` 是必填非空字符串；当前校验器不验证时区
  是否属于 IANA timezone database。
- `mapVersion.version` 是 Site 内唯一的稳定版本标识。
- `mapVersion.name` 必填。
- `baseVersion` 可省略、为 `null`，或引用同 Site 已存在的另一个版本；
  不能引用自身。它只记录版本来源，不自动复制旧版本内容。

### 2.2 Floor

```json
{
  "code": "F1",
  "name": "Floor 1",
  "elevation": 0.0
}
```

`code`、`name` 和有限数值 `elevation` 均为必填。当前数据库中的 Floor
属于 Site 主数据，不随 MapVersion 单独版本化；同 Site 后续导入必须提供
完全相同的 Floor 集合、名称和 elevation，否则导入冲突。

### 2.3 Waypoint

```json
{
  "code": "PICK-01",
  "floorCode": "F1",
  "x": 5.0,
  "y": 0.0,
  "yaw": 0.0,
  "type": "LOCATION",
  "vdaNodeId": "N-PICK-01",
  "rmfWaypointName": "PICK-01",
  "properties": {}
}
```

必填字段为 `code/floorCode/x/y/yaw/type/vdaNodeId/rmfWaypointName`。
`properties` 可省略，但存在时必须是没有重复 key 的严格 JSON object；Compiler
只透传，不解释其中的业务语义。

Waypoint type 只允许：

```text
NORMAL LOCATION CHARGER PARKING LIFT DOOR WAITING
```

`code`、`vdaNodeId` 和 `rmfWaypointName` 分别全图唯一。契约允许它们完全不同；
Runtime Map Activation V1 的 adapter 通过 mapping artifact 解析，不要求名称相等。

### 2.4 Lane

```json
{
  "from": "PARK-01",
  "to": "PICK-01",
  "direction": "TWO_WAY",
  "length": 5.0,
  "speedLimit": 1.2,
  "type": "NORMAL",
  "vdaEdgeId": "E-PARK-01-PICK-01",
  "reverseVdaEdgeId": "E-PICK-01-PARK-01",
  "rmfLaneName": "PARK-01_to_PICK-01",
  "reverseRmfLaneName": "PICK-01_to_PARK-01",
  "properties": {}
}
```

必填字段为 `from/to/direction/length/type/vdaEdgeId/rmfLaneName`。
`speedLimit` 可省略或为 `null`；若存在必须大于零。`length` 必须大于零。

Direction 只允许 `ONE_WAY` 和 `TWO_WAY`。`TWO_WAY` 必须显式提供非空的
`reverseVdaEdgeId` 和 `reverseRmfLaneName`，Compiler 会生成两条
`ONE_WAY` 有向 Lane，并以相同方式写入 PostgreSQL。`ONE_WAY` 不允许携带
反向 ID/name。所有正反向 VDA edge ID 和 RMF lane name 都必须全图唯一。

Lane type 只允许：

```text
NORMAL NARROW INTERSECTION LIFT DOOR
```

### 2.5 Location

```json
{
  "code": "PICK-01",
  "name": "Pickup station 01",
  "type": "PICKUP",
  "waypointCode": "PICK-01",
  "enabled": true,
  "properties": {}
}
```

`code/name/type/waypointCode/enabled` 必填，`properties` 可选 object。
Location type 只允许：

```text
PICKUP DROPOFF WORKSTATION STORAGE CHARGER PARKING
```

Location code 全图唯一。CHARGER Location 必须绑定 CHARGER Waypoint，
PARKING Location 必须绑定 PARKING Waypoint。
同一 Waypoint 最多绑定一个 enabled Location，以保证 RMF waypoint 回到业务站点时
无歧义；disabled Location 不参与 runtime destination lookup。

### 2.6 单位

| 字段 | 单位/约定 |
| --- | --- |
| `x`、`y`、`elevation`、`length` | 米；最多 4 位小数，绝对值小于 `100000000` |
| `yaw` | 弧度；最多 6 位小数，绝对值小于 `1000000` |
| `speedLimit` | 米/秒；大于 0、最多 4 位小数且小于 `10000` |
| 坐标 | 每个 Floor 的局部二维右手坐标 |

所有数字必须是有限值。上述范围和 scale 与 PostgreSQL `numeric` 契约一致；
Compiler 会拒绝会被数据库或六位小数 RMF/SDF 表示静默舍入的源数值，并在
canonical source 中归一化合法的十进制值。Compiler 不执行单位猜测或角度自动换算。

## 3. 严格校验

`validate` 和所有编译/导入操作共享同一解析及语义校验：

- JSON 必须是 object，不能有重复 key 或契约外字段。
- Floor、Waypoint 和 Lane 集合不能为空，并且至少有一个 PARKING Waypoint。
- Floor code、Waypoint code、VDA node/edge ID、RMF waypoint/lane name 和
  Location code 必须在各自命名空间唯一。
- Waypoint 必须引用已声明 Floor；Lane 两端和 Location 必须引用已声明
  Waypoint。
- Lane 不能自环；`length > 0`；存在的 `speedLimit > 0`。
- 规范化后同一 `from -> to` 最多一条有向 Lane，避免 runtime 按端点查边时歧义。
- 跨楼层 Lane 必须为 `LIFT`，且两端都必须是 LIFT Waypoint。
- 所有 Waypoint 必须位于一个无向连通分量。
- 按 Lane direction 计算时，每个 enabled Location 必须能从至少一个
  PARKING Waypoint 到达。
- 同楼层非 LIFT Lane 的声明长度与几何长度相差超过
  `max(0.25m, 几何长度的 10%)` 时产生 `WARNING`。

校验结果按 JSON Pointer path 稳定排序并去重：

```json
{
  "valid": false,
  "issues": [
    {
      "code": "UNKNOWN_WAYPOINT",
      "path": "/lanes/0/to",
      "severity": "ERROR",
      "message": "lane end references an unknown waypoint"
    }
  ]
}
```

`ERROR` 阻止编译；仅有 `WARNING` 时 `valid=true`，允许继续编译。

### 3.1 Map Studio 本地草稿校验 API

P5A-B 用一个无状态 HTTP 边界复用上述权威 parser：

```http
POST /api/v1/maps/validate
Content-Type: application/json

<原始 mhs.map/v1 JSON 字节>
```

前端必须提交导入或粘贴得到的原始字节，不能先 `JSON.parse` 再序列化，否则重复
JSON key 会在进入 compiler 前丢失。语法或领域规则不合法不是 HTTP 协议失败；服务
完成校验后统一返回 `200`，并用 `data.valid=false` 与稳定 issue 表达：

```json
{
  "success": true,
  "data": {
    "valid": false,
    "issues": [
      {
        "code": "UNKNOWN_WAYPOINT",
        "path": "/lanes/0/to",
        "severity": "ERROR",
        "message": "lane end references an unknown waypoint"
      }
    ],
    "canonicalSource": null,
    "sourceSha256": null,
    "compilerVersion": "mhs-map-compiler/0.2.0"
  },
  "error": null,
  "requestId": "req-map-validate"
}
```

只有 `valid=true` 时 `canonicalSource` 和 `sourceSha256` 非空。Map Studio 只允许
当前编辑 revision 使用该 canonical source 做 preview 和逐字节下载；源码再次变化就
立即使旧校验凭据和导出资格失效，并在开放预览/下载前重算 SHA-256 核对响应 identity。
重算优先使用 Web Crypto，在普通私网 HTTP 下使用等价的本地 SHA-256 fallback。
文件导入对 UTF-8 使用 fatal 解码，不会静默替换非法字节，并用 generation fence
拒绝过期异步读取结果。预览只从 canonical source 构建独立 Source topology，以每层
源坐标展示，不声明为 `mhs.ui-map/v1` 或伪造 compiler 投影。`WARNING` 不阻止导出，
`ERROR` 阻止。请求超过
4 MiB 返回 `413`，非 `application/json` 返回 `415`。草稿 `site.code` 必须与
Map Service 配置的 `MAP_SITE_CODE` 一致；跨 Site 输入返回
`SITE_SCOPE_MISMATCH`，不生成 canonical source/SHA。

校验还采用 fail-closed 资源上限：JSON 最大深度 `32`、最多 `250000` 个 parse
event；Floor/Waypoint/Lane/Location 分别最多 `256/20000/40000/20000` 个；单个
`properties` canonical JSON 最多 `64 KiB`、全图合计最多 `1 MiB`；canonical source
最多 `4 MiB`。响应最多返回 `256` 个 issue，诊断被截断时最后一项固定为
`ISSUE_LIMIT_EXCEEDED`。这些上限同时适用，集合未到各自上限也可能先触发全局 event
上限。

当前 `SimpleHttpServer` 仍是单线程，5 秒 socket deadline 只约束收发，不中断已经开始
的 compiler CPU 工作。对外部署必须使用 Release 构建并在入口设置并发/速率限制；
多 worker 或独立 CPU deadline 属于生产化后续项。

该 API 不访问 PostgreSQL，不写 artifact 目录，也不执行 compile、import、publish、
activate 或 rollback。它只能证明 compiler-level source 合法：不会验证 timezone
是否存在于 IANA database，也不能证明 `baseVersion` 已存在或同 Site Floor 主数据与
数据库兼容。后两项仍由后续持久化/import 工作流检查。

### 3.2 P5A-C 本地结构化/图形化编辑边界

P5A-C 不增加新的后端 API。结构化 session 只能从当前 revision 的 valid 响应打开，
并且浏览器必须先重新计算响应 `canonicalSource` 的 SHA-256，与 `sourceSha256`
逐字节 identity 一致。未经该 gate 的 raw JSON、过期响应、ACTIVE `ui-map` 或本地
猜测对象都不能成为结构化写模型。

前端 lossless token parser 在服务端 canonical 上建立严格 `mhs.map/v1` 写模型。
地图 metadata、Floor、Waypoint、Lane 和 Location 可结构化增删改；任意嵌套的
`properties` 作为 opaque canonical token 原文保留，不经过普通对象序列化而改变
数值或 key 表示。Floor、Waypoint、Lane、Location 之间使用只存在于编辑 session 的
`editorId` 引用；这些 ID 不写入 `mhs.map/v1`，业务 code/VDA/RMF identity 的本地
修改也不会让 selection 或引用在提交前漂移。删除仍被引用的 Floor/Waypoint 会被
前端保护性拒绝，所有修改保存 50 步 undo/redo 历史。

图形画布是 Source-only native SVG 组件，与 ACTIVE `MapTopologyBrowser` 和
`MapStudioCanvas` 无写通路。它按楼层源坐标提供 waypoint pointer drag、空白新增和
两点 Lane 连线；pointer move 只更新 transient，pointer up 才以四位小数提交一次。
跨楼层 Lane 在两端楼层显示 portal，也可由结构化端点表单精确新增。画布设有显式交互对象预算，超限时停止构建
SVG 交互对象，但 raw Source 与权威校验仍可使用。首版未使用 Konva；只有 native
SVG 出现经验证的瓶颈时才重新评估。

任何 raw、结构化或图形修改都会增加 revision，并立即清除旧 validation、source
SHA、preview 和 canonical export 资格。再次权威校验返回 invalid 时保留当前
lossless session 和历史供继续修复；只有 valid 响应再次通过浏览器 SHA-256 gate，
前端才用新的 canonical rebase session 并恢复 preview/export。结构化 UI 的即时
字段检查只是可用性保护，不能替代 compiler 的语法、拓扑和 Site scope 判定。

P5A-C session 本身只存在于浏览器内存；V0.52 的 P5A-D1 通过独立 authoring API
增加持久化 `DRAFT`，且 Save 本身仍不写 artifact。V0.53/P5A-D2 以独立显式动作从
persisted exact source compile 并推进 `VALIDATED`；V0.54/P5A-E 再以独立 review 和
confirmation 推进 catalog `PUBLISHED`。Save、Compile、Publish 与 runtime Activate
始终是不同动作。

### 3.3 P5A-D1 immutable DRAFT authoring API

`amr_map_authoring_service` 是独立于 runtime `amr_map_service` 的 PostgreSQL/libpq
进程。它通过 `MAP_SITE_CODE` 固定一个 Site，默认监听 `127.0.0.1:8085`，可由
`MAP_AUTHORING_SERVICE_HOST/PORT` 调整；`MAP_AUTHORING_CREATED_BY` 默认记录为
`map-authoring-service`。它只暴露：

```http
GET  /healthz
GET  /api/v1/maps/versions
POST /api/v1/maps/versions
GET  /api/v1/maps/versions/{mapVersionId}/source
```

POST 正文上限 4 MiB，要求 `application/json` 和 lowercase
`X-Map-Source-Sha256`。服务重跑权威 parser、Site scope 校验和 canonicalization；
invalid 返回 `422 MAP_SOURCE_INVALID`，header 缺失/格式错误返回
`400 SOURCE_IDENTITY_REQUIRED`，header 与 server canonical SHA 不一致返回
`412 SOURCE_IDENTITY_MISMATCH`。通过 gate 后，repository 在一个 transaction 中
保存新 `DRAFT`、规范化有向拓扑、canonical JSONB payload、exact server-canonical
文本和 SHA。首次创建返回 `201`；同一 Site/version 的 exact SHA、JSONB payload 与
canonical text replay 返回 `200`、原 UUID 和 `idempotentReplay=true`；任一 identity
不同返回 `409 MAP_VERSION_CONFLICT`，不会覆盖。

GET collection 以配置 Site 过滤所有已有 source SHA identity 的状态，按
`created_at DESC, id DESC` 稳定排序，只返回摘要和 `sourceAvailable`，不内嵌
source；无 SHA 的 pre-compiler seed row 被排除，已有 SHA 但无 exact bytes 的 legacy
row 仍以 `sourceAvailable=false` 列出。GET source 同时用 Site/UUID 查找，
返回 persisted exact `canonicalSource`，并在响应前重新核对其 SHA；不属于该 Site 或
不存在返回 404。迁移前行允许 `source_canonical IS NULL`，此时
`sourceAvailable=false`，source GET 返回 `409 MAP_SOURCE_BYTES_UNAVAILABLE`。系统
不会从 JSONB 猜测 exact 文本；只有原 source exact replay 同时匹配 Site/version、
SHA 与 JSONB payload，且该列仍为 NULL，才安全回填。已有非空 canonical 文本永不
改写。

`db/migrations/005-map-authoring-source.sql` 对 `source_canonical` 设置三重约束：
UTF-8 octet length 不超过 4 MiB、转换为 JSONB 后等于 `source_payload`、对其 UTF-8
bytes 计算的 SHA-256 等于 `source_sha256`。该列为 nullable 只是兼容 legacy row，
不是新写入路径的降级模式。

collection 只支持 GET/POST，source resource 只支持 GET。P5A-D1 Save 新版本只创建
`DRAFT`，exact replay 不改变既有状态；它仍不等于 compile、publish 或 activation。

### 3.4 P5A-D2 persisted DRAFT compile API

V0.53 在同一 configured-Site authoring service 增加唯一 compile route：

```http
POST /api/v1/maps/versions/{mapVersionId}/compile
X-Map-Source-Sha256: <selected catalog source SHA-256>
```

请求无 body，不接受 `output-dir` 或 compile options。服务只用 Site/UUID 读取
PostgreSQL exact `source_canonical`，要求 `sourceAvailable=true`，并重新 parse、
validate、canonicalize 和计算 SHA；UUID 对应的 Site/version/source SHA 与 header
任一不一致都 fail closed。persisted source 在当前 compiler 下不合法时返回 `422`
及稳定 issues，不会生成或登记部分 artifact。

`MAP_AUTHORING_ARTIFACT_ROOT` 是必填绝对 POSIX path。所有 authoring 实例必须看到
同一个绝对 mount 并使用相同固定默认 compile options。输出目录只能由服务推导为：

```text
<root>/<map-version-uuid>/<compiler-token>/<source-sha256>/
```

客户端不能指定目录，catalog 和 receipt 也不返回绝对 artifact URI。Compiler
确定性生成 RMF、VDA5050、UI、Gazebo 和 manifest；服务通过 sibling 临时目录、完整
写入和 atomic rename 发布。已存在且逐字节完全相同的目录是 exact replay；缺文件、
多文件、非 regular entry 或任意内容不同均冲突，绝不覆盖。

只有原子 filesystem 阶段成功后，repository 才开启短 transaction：锁定目标
MapVersion，再次核对 source identity；首次从 DRAFT 转换还要求原有 compiler、
manifest 和全部 artifact URI 字段为空，然后一次写入 compiler version、manifest
SHA、五 URI 和 `VALIDATED`。filesystem 与 PostgreSQL 不伪装成一个分布式事务：
任一步失败时数据库保持 DRAFT；如果 exact bundle 已成功落盘则保留供同一请求重试。
VALIDATED/PUBLISHED/ARCHIVED 的全部 metadata 和 bundle identity exact replay 返回
当前状态且 `idempotentReplay=true`，不倒退生命周期。

首次转换和 replay 都返回 HTTP `200` receipt：
`mapVersionId/siteCode/mapVersion/mapName/status/sourceSha256/compilerVersion/
manifestSha256/idempotentReplay`。receipt 不含 URI。catalog 对所有 row 增加 nullable
`compilerVersion/manifestSha256`，用于兼容 DRAFT 和历史数据；是否完成编译仍以状态和
完整 identity 为准。

compile 是同步、单线程 PoC 操作；共享 HTTP server 的 5 秒 socket deadline 不会
中断已经开始的 compiler CPU 工作。生产部署必须使用 Release build，并在入口限制
并发、速率和请求时长。该 Compile route 不 publish、不 activate、不 rollback，也不
读取或修改 `site_map_runtime`、generation 或 activation ledger；P5A-E Publish 使用
下面的独立资源，activate/rollback 仍不在 authoring service 上。

### 3.5 P5A-E compiled candidate、impact 与 catalog publish

V0.54 在同一 configured-Site authoring service 增加三个精确资源：

```http
GET  /api/v1/maps/versions/{mapVersionId}/ui-map
GET  /api/v1/maps/versions/{mapVersionId}/impact
POST /api/v1/maps/versions/{mapVersionId}/publish
```

三者均要求 lowercase `X-Map-Source-Sha256` 和
`X-Map-Manifest-Sha256`。`ui-map` 与 `impact` 只接受 GET，`publish` 只接受 POST；
没有合并的 `/review` route。candidate 必须属于配置 Site，status 为
`VALIDATED/PUBLISHED/ARCHIVED`，并具有 compiler/source/manifest 与五个 artifact
URI 的完整 identity。候选 URI 还必须精确落在 server-owned
UUID/compiler-token/source-SHA 目录；strict bundle loader 核对 manifest raw SHA、
固定五文件、每个 digest、cross-artifact topology 与 catalog metadata。响应只返回
完整逻辑 identity，不返回 URI。

`GET .../ui-map` 返回 `{candidate, uiMap}`；`uiMap` 是 strict loader 已验证的原始
`mhs.ui-map/v1`。读取 bundle 前后再次查询 candidate，identity/status/artifact 任一
漂移即 `MAP_SNAPSHOT_CHANGED`，避免拼接不同 snapshot。

`GET .../impact` 不接受 query，policy 固定为 `mhs.map-impact/v1`。baseline 只能是
`site_map_runtime` 当前 ACTIVE identity 加 `activationGeneration`；没有 ACTIVE 时以
空 topology 比较。它还单独 snapshot 当前 PUBLISHED catalog identity，两者不是同一
概念：发布新版本后，旧 ACTIVE 可以具有 ARCHIVED status，并继续服务原 generation。
candidate、ACTIVE 与 distinct current PUBLISHED bundle 都必须通过 strict integrity
校验。计算后再次读取三者，任一变化都拒绝本次 review。

语义比较移除 UI-map 中只属于 version envelope 的 `mapId/mapVersion/source/
sourceSha256`；projection 比较还忽略由 candidate version 默认派生的
`gazeboWorldName`。五个 collection 分别以 floor/waypoint/location `code`、source
lane `vdaEdgeId` 和 directed lane `edgeId` 建索引，返回
`before/after/added/removed/modified`。严重度规则为：

- name-only 修改是 `SOFT`；新增实体是 `MEDIUM`，删除实体是 `HARD`；
- Floor code，Waypoint 的 code/floor/node/RMF identity，Lane 的端点、方向及
  RMF/VDA identity，Location 的 code/waypoint binding，或 enabled 从 true 变 false
  都是 `HARD`，其余修改为 `MEDIUM`；
- 无 ACTIVE 时新增 projection 是 `MEDIUM`，已有 projection 发生变化是 `HARD`；
- overall `level` 是全部 change 的最大值，无变化为 `NONE`。

changes 按 `entityType/entityId/changeType/fields` 排序，每项固定返回
`entityType/entityId/changeType/level/fields`。外部最多返回 256 项；
`totalChanges` 是未截断数量，`changesTruncated` 标记是否截断。`impactSha256` 对
包含 policy、完整 candidate、ACTIVE identity+generation、current PUBLISHED、
`publishEligible`、summary 和全部未截断 changes 的 canonical review 计算。它不是
客户端自行计算的任意 diff hash。`publishEligible` 仅对 VALIDATED 为 true。

Publish JSON body 必须恰好包含：

```json
{
  "impactSha256": "<review digest>",
  "expectedActive": null,
  "expectedPublished": null
}
```

非空 `expectedActive` 恰好包含
`mapVersionId/sourceSha256/manifestSha256/activationGeneration`；非空
`expectedPublished` 恰好包含前三个 identity 字段。没有 reason、actor、publishedAt
或 activation 字段，body 最大 16 KiB，重复 key 与未知/缺失字段 fail closed。

首次 publish 先重新执行 strict candidate 和 impact review，再复核 impact、ACTIVE、
current PUBLISHED 三个 confirmation fence；repository transaction 在 Site lock 下
再次 CAS expected ACTIVE/PUBLISHED，原子执行 target `VALIDATED -> PUBLISHED` 与旧
PUBLISHED `-> ARCHIVED`。target 已经是 exact current PUBLISHED 时，strict candidate
review 后由 repository 优先返回 idempotent replay，不要求旧 impact/ACTIVE/PUBLISHED
confirmation 仍新鲜；它不会重复归档或写 event。DRAFT/ARCHIVED 不可发布或复活。

receipt 固定返回完整 PUBLISHED `candidate`、`impactSha256`、
`idempotentReplay`、literal `runtimeChanged=false` 与 nullable 当前 `active` identity+
generation。Publish 不修改 `site_map_runtime`、generation 或 activation ledger，不
运行订单/outbox/simulation activation blocker，也不通知进程 reload。当前 PoC 没有
durable publication command/approval ledger，direct listener 也不内建 RBAC；生产入口
必须由 Gateway 认证授权并限制在可信网络。Activate/rollback 继续使用维护窗口流程。

## 4. 二维投影和多楼层限制

当前 RMF graph 和 Gazebo world 是逻辑二维投影，不是真实多楼层建筑模型。
设最低 Floor elevation 为 `minElevation`，投影公式为：

```text
projectedX = sourceX
projectedY = sourceY + (floorElevation - minElevation)
                          * floorElevationYScale
```

`floorElevationYScale` 默认 `1.0`，必须是有限且非负数。所有 Floor 被投影到
同一个 RMF level 和同一个 Gazebo 平面。VDA5050/UI artifact 同时保存源坐标
和投影坐标；每个 VDA node 还带有
`{siteCode}/{mapVersion}/{floorCode}` 形式的 mapId。统一地图 identifier 不允许
`/`，因此三个组成部分可无歧义拆分；组成部分内部仍可使用 `:`。
投影结果会统一到 6 位小数，并且绝对值必须保持小于 `100000000`；极端 scale
会在写数据库或文件前被拒绝。

跨楼层 LIFT Lane 当前只提供逻辑连通性。Compiler 尚未生成真实 RMF lift
resource、cabin/door event、设备 reservation、三维升降运动或 Gazebo 电梯
物理模型。因此该投影适用于 PoC 路径闭环和可视化，不能作为真实电梯联动
验收。

## 5. 确定性编译产物

Compiler 固定输出五个文件：

| 文件 | 内容 |
| --- | --- |
| `manifest.json` | schema/compiler/source identity、投影参数、数量和四个下游产物的 SHA-256 |
| `rmf-nav-graph.yaml` | 单 building、单 logical level 的 RMF navigation graph |
| `vda5050-map.json` | node、规范化有向 edge、业务 Location、source/projected pose 和 RMF/VDA/mapId 映射 |
| `ui-map.json` | Floor、Waypoint、源 Lane、有向 Lane 和 Location 的 UI DTO |
| `gazebo-world.sdf` | 逻辑地面、Lane 和 Waypoint marker；不内嵌车辆 |

Compiler 会对模型按稳定业务 ID 排序。源 JSON 的空白和数组顺序不影响
canonical source JSON、source SHA-256 或产物；相同 source、compiler version
和 compile options 必须逐字节生成相同结果。

V0.51 的 Map Studio ACTIVE 视图不会直接打开任意 `ui-map.json`。
`amr_map_service` 先从 PostgreSQL 读取 Site active pointer，加载对应 strict bundle，
并要求数据库的 site/version/source SHA/compiler/manifest SHA/artifact path 全部
与 bundle 一致。`GET /api/v1/maps/current/ui-map` 才会返回 runtime identity 和
`mhs.ui-map/v1` 产物。前端对两者做第二次 identity 校验后，才渲染楼层、
waypoint、source lane、跨层 portal 和 Location。

本地草稿模式也不会把 ACTIVE `mhs.ui-map/v1` 反向转换为 `mhs.map/v1`。
compiled read model 不包含 `baseVersion`，其 source lane 也没有完整的
`rmfLaneName/reverseRmfLaneName`，逆推会制造不可审计 identity。草稿只能来自原始
`mhs.map/v1` 文件或粘贴内容，并与 ACTIVE runtime snapshot 分开显示。

输出目录不存在时，CLI 先写临时目录再原子 rename。目录已存在且五个文件
逐字节相同则作为幂等重放；目录已存在但内容不同会拒绝覆盖。参考 golden：

```text
examples/maps/compiled/mvp-simple/
```

## 6. CLI

先构建：

```bash
make cpp-build
```

### 6.1 validate

```bash
./build/cpp/amr_map_compiler validate examples/maps/mvp-simple-map.json
```

命令向 stdout 输出 validation JSON。有效返回 `0`，存在 validation error 或
命令错误返回 `2`。

### 6.2 compile

```bash
./build/cpp/amr_map_compiler compile \
  examples/maps/mvp-simple-map.json \
  --output-dir build/maps/mvp-simple \
  --rmf-building-name mhs_demo \
  --rmf-level-name mvp_simple \
  --gazebo-world-name mvp_simple \
  --floor-elevation-y-scale 1.0
```

后三个 name option 可省略，默认从 Site/version 生成。`--output-dir` 必填。
仓库快捷入口为 `make map-validate`、`make map-compile` 和
`make map-cli-smoke`；最后一个还验证严格 JSON、尾斜杠目录、额外文件拒绝和
多个 compiler 进程竞争同一目标目录时的原子重放。

### 6.3 import

`import` 需要带 PostgreSQL/libpq 的构建，以及按顺序应用
`db/migrations/003-map-compiler.sql`、
`db/migrations/004-map-runtime-activation.sql` 和
`db/migrations/005-map-authoring-source.sql` 的数据库；仓库环境可直接运行
`make postgres-migrate`，不要跳过中间 migration：

```bash
POSTGRES_HOST=127.0.0.1 \
POSTGRES_PORT=5432 \
POSTGRES_DB=amr_scheduler \
POSTGRES_USER=amr \
POSTGRES_PASSWORD=amr_password \
./build/cpp/amr_map_compiler import \
  examples/maps/mvp-simple-map.json \
  --output-dir /absolute/artifacts/SITE_DEMO/0.1.0 \
  --created-by operator \
  --rmf-building-name mhs_demo \
  --rmf-level-name mvp_simple \
  --gazebo-world-name mvp_simple
```

执行顺序为：

```text
strict validate + deterministic compile in memory
  -> PostgreSQL transaction: import DRAFT topology, canonical JSONB,
     exact source_canonical bytes and source SHA
  -> atomic artifact directory write
  -> PostgreSQL transaction: verify source identity, save artifact URI,
     mark VALIDATED
```

数据库事务不会跨越文件系统写入。若产物写入或最后的状态事务失败，数据库
可能安全地保留一个 `DRAFT`；修复原因后可用相同输入重放。Artifact URI
当前是 CLI 解析出的绝对本地路径，移动文件不会自动更新数据库。

### 6.4 publish

```bash
POSTGRES_HOST=127.0.0.1 \
POSTGRES_DB=amr_scheduler \
POSTGRES_USER=amr \
POSTGRES_PASSWORD=amr_password \
./build/cpp/amr_map_compiler publish \
  --site SITE_DEMO \
  --version 0.1.0
```

只有 `VALIDATED` 可首次发布。CLI 会先从数据库 artifact URI 严格加载 bundle，
重新计算 manifest/四产物 SHA，并核对 Site/version/source/compiler/manifest identity
与规范化绝对路径；预检失败不进入 publish transaction。重复发布同一 `PUBLISHED`
版本返回 `idempotentReplay=true`。Site row 和目标版本在事务内加锁；同 Site 的旧
`PUBLISHED` 版本先置为 `ARCHIVED`，目标版本再置为 `PUBLISHED`，二者在同一
PostgreSQL transaction 中提交。

### 6.5 runtime validate / resolve / activate / rollback

```bash
./build/cpp/amr_map_compiler runtime-validate \
  /absolute/artifacts/SITE_DEMO/0.1.0/manifest.json --generation 1

./build/cpp/amr_map_compiler resolve-active --site SITE_DEMO

./build/cpp/amr_map_compiler activate \
  /absolute/artifacts/SITE_DEMO/0.1.0/manifest.json \
  --actor operator --reason "maintenance rollout"

./build/cpp/amr_map_compiler rollback \
  /absolute/artifacts/SITE_DEMO/0.0.9/manifest.json \
  --actor operator --reason "explicit rollback"
```

`runtime-validate` 不访问数据库；其余三个命令使用 `POSTGRES_*` 配置。
ACTIVATE 只接受 `PUBLISHED` bundle，首次 ROLLBACK 要求显式提供 `ARCHIVED`
bundle；完成后的 exact replay 接受已经 active 的同一 identity，且不增加 generation
或 ledger。两个操作在实际切换前都检查维护窗口 blocker，并返回机器可读
active/previous/generation 和 activation event ID。数据库切换后必须按 exact
manifest/generation 重启 adapter 或
在人工摘流后受控滚动加载。详见 `docs/22-runtime-map-activation.md`。

## 7. PostgreSQL 生命周期、幂等和冲突

```text
DRAFT -> VALIDATED -> PUBLISHED
                         |
                         +-- 新版本发布时，旧版本 -> ARCHIVED
```

- 首次 import 原子保存 Site、Floor、MapVersion、Waypoint、规范化有向 Lane、
  Location、canonical JSONB、exact `source_canonical` 和 source SHA；状态为
  `DRAFT`。P5A-D1 authoring POST 只执行这一 DRAFT persistence 阶段，不编译 artifact。
- Site code 已存在时，name/timezone 必须完全相同。
- 同 Site 的 Floor 集合和元数据必须完全相同，避免草稿改写已发布版本共享的
  Floor 主数据。
- 相同 Site/version 只有 SHA-256、JSONB payload 和 exact canonical 文本全部一致才是
  幂等重放；任一 source identity 不同都是冲突，绝不覆盖旧内容。
- `source_canonical` 的 4 MiB、JSONB equality 和 UTF-8 SHA-256 数据库约束防止
  exact source 与语义 payload/identity 漂移。legacy NULL 只允许在 exact replay 下
  安全回填；不能从 JSONB 自动重建。
- `baseVersion` 必须已存在于同 Site。
- `VALIDATED` 保存 compiler version，以及 manifest/RMF/VDA/UI/Gazebo 的
  artifact URI。重复 validation 只有在所有 identity/URI 完全相同时才是
  幂等，否则冲突。
- publish 首次只接受 `VALIDATED`，并通过 Site 级锁、ACTIVE/current-PUBLISHED CAS
  和数据库唯一索引保证一个 Site 最多一个 `PUBLISHED` 版本；exact current
  PUBLISHED replay 优先幂等返回。
- `PUBLISHED` 是目录选择，不等于 runtime `ACTIVE`。`site_map_runtime` 独立保存
  active/previous/generation；`map_activation_events` 记录维护窗口操作账本。
- 激活/回滚会阻断非终态订单、`PENDING/IN_FLIGHT/FAILED` outbox 和
  `STARTING/RUNNING` simulation；
  真正切换单调增加 generation，exact active replay 不增加。
- 旧 MapVersion/Waypoint/Lane 不会因归档而删除，已有订单/route 继续保留精确
  外键与 manifest/generation fence。

P5A-E authoring service 已执行 strict candidate 校验和
`NONE/SOFT/MEDIUM/HARD` ACTIVE impact，但这不是任意两个版本的通用 diff。当前仍无
不可变远程对象存储、签名、durable publication approval ledger 或跨实例 runtime ACK
协调。

## 8. 验证入口和后续工作

```bash
make cpp-test
make map-cli-smoke
make map-postgres-smoke
make map-authoring-postgres-smoke
make frontend-check
make frontend-test
make frontend-build
make operations-ui-smoke
```

当前测试覆盖严格 schema、引用和拓扑错误、显式反向 identity、重复有向端点、
Location 映射歧义、canonical 顺序无关性、SHA-256、五产物确定性、strict bundle
篡改/路径/跨产物拒绝，以及 PostgreSQL 导入/重放/冲突、状态流转、旧版本归档、
activation blocker、generation、显式 rollback 和事务回滚。V0.51 另覆盖 map
service 的 runtime identity/空 active/fail-closed 读契约、真实 PostgreSQL active runtime
`ui-map` 服务，以及原始草稿的 HTTP `200` 领域校验结果、重复 key/未知字段/
拓扑 issue、canonical source/SHA、请求协议边界、前端 revision fencing 和导出门禁，
以及 lossless token/opaque properties、内部 editor identity、完整 CRUD/引用删除保护、
50 步 undo/redo、invalid-session 保留、valid canonical rebase、SVG viewport/四位坐标、
拖拽/新增/连线和对象预算。V0.52 新增 authoring HTTP/Repository 覆盖：valid-only 与
Site scope gate、canonical SHA header、首次 DRAFT/幂等 replay/冲突、Site catalog
稳定排序、exact source reopen、legacy unavailable、安全 backfill、非空 canonical
不覆盖，以及 lifecycle route 404 边界。V0.53 新增 compile workflow、HTTP 与真实
PostgreSQL 覆盖：只读 persisted exact source、bodyless SHA-fenced route、固定默认
options、artifact root/UUID/compiler-token/SHA 路径、逐级 symlink 拒绝、五产物严格
预检、原子落盘及 exact retry、不同内容冲突、`DRAFT -> VALIDATED`、advanced status
replay、失败保持 DRAFT、前端 DRAFT-only gate/request fence，以及 publish/runtime
零副作用。V0.54 新增 candidate review/impact/publish workflow 与前端契约覆盖：双
SHA strict bundle gate、ACTIVE/PUBLISHED snapshot drift、severity/summary/full digest、
256 change truncation、exact three-field confirmation、ACTIVE/PUBLISHED CAS、
VALIDATED-only first publish、exact PUBLISHED replay、旧 PUBLISHED 原子归档，以及
receipt `runtimeChanged=false`/runtime state 零副作用。

当前 P5A ACTIVE artifact 消费、P5A-C source-first 本地草稿编辑、P5A-D1 immutable
DRAFT 保存/catalog/reopen、P5A-D2 persisted source 确定性 compile，以及 P5A-E
strict candidate/ACTIVE impact/confirmed catalog publish 已实现。仍待完成：

- Map Studio 维护窗口 Activate/rollback 产品控制面；它继续与 Publish 分离。
- Durable publication approval/audit、Gateway RBAC、SLAM 背景和通用版本 diff。
- 真实 RMF 多楼层 lift/door resource 与 Gazebo 设备仿真。
- Artifact 对象存储、签名和跨实例 prepare/load/ACK/commit 在线 rollout；V1 只
  支持维护窗口重启/受控滚动加载。
