# Operations UI

Frontend decision: React + TypeScript + Vite.

This app is the Web implementation path for:

- Operations Desk
- Map Studio
- Fleet Console
- Simulation Center
- System Console

The current implementation includes Operations Desk and three deliberately
separate Map Studio modes. **ACTIVE Runtime** loads compiler 0.2
`mhs.ui-map/v1` from the map API, validates its runtime identity, switches
floors, and exposes selectable waypoint, lane, and location details. **Draft**
is a source-first workbench with an explicit local/persisted boundary: it accepts raw `mhs.map/v1` text or a
JSON file up to 4 MiB, sends the original bytes to the C++ compiler validation
endpoint, lists authoritative issues, previews only a valid server canonical
source, verifies its SHA-256 identity in the browser, and downloads that exact
canonical source. P5A-D1 can persist that browser-rehashed canonical snapshot
as an immutable database `DRAFT`, list the configured Site catalog, and reopen
an available source. Reopen verifies the returned bytes in the browser before
automatically running authoritative validation again. SHA verification prefers
Web Crypto and has an equivalent local fallback for non-secure private-network HTTP deployments. File import
rejects malformed UTF-8 instead of replacing bytes and fences asynchronous reads.

For V0.59, Operations Desk remains a read-only observer of order control. Its
typed status model recognizes `PAUSE_REQUESTED` and `RESUME_REQUESTED`, renders
both as acknowledgement-pending warnings, and continues to count them as active
vehicle assignments. It does not add pause/resume/cancel buttons, Bearer
sessions, reason dialogs, uncertain-request replay, or command polling. Those
mutations stay deferred until the product Gateway RBAC and receipt workflow are
available. The active-order vehicle alias therefore adds no UI button or
optimistic local vehicle state. The focused status/tone tests and normal frontend test/build suite
have passed; this verifies read-only compatibility, not a mutation workflow.

P5A-D2 adds an explicit Compile action only for catalog rows whose current
status is `DRAFT` and whose exact source is available. It sends a bodyless
`POST /api/v1/maps/versions/{id}/compile` with the selected row's
`X-Map-Source-Sha256`. The strict receipt contains version/source/compiler/
manifest identity but no server-local artifact URI. After success the catalog
refreshes to `VALIDATED`; request-generation fencing prevents an older compile
response from replacing newer catalog state. Compile never publishes or
activates the version and does not mutate the editor revision.

P5A-C opens structured editing only from the current server `canonicalSource`
after that browser-side SHA-256 check succeeds. Its lossless token parser retains
opaque `properties` text instead of parsing and rewriting it, and assigns internal
`editorId` references so unsaved business-identifier renames do not break UI
selection. The structured workbench covers metadata, Floor, Waypoint, Lane and
Location CRUD, reference-aware deletion guards, and 50-step undo/redo. A dedicated
native SVG Source canvas supports waypoint selection, drag and add, two-point Lane
connection, cross-floor Lane portals, exact cross-floor Lane creation through the
structured form, and a fail-closed interactive-object budget. This first editor does not use Konva;
Konva remains deferred until native SVG limits are demonstrated.

Draft preview uses a dedicated source-topology model and per-floor source
coordinates. It does not claim to be a compiler-generated `mhs.ui-map/v1`
artifact and does not invent projected coordinates.

Draft does not reconstruct source from the ACTIVE UI artifact. Its editor is
separate from the ACTIVE browser and cannot write through ACTIVE components.
Every structured, graphical or raw edit clears the previous validation, source
SHA, preview and canonical-export authority. The working session remains
available after an invalid authoritative revalidation; a valid response rebases
the session on the newly browser-rehashed canonical source. Persisting a DRAFT
writes only the canonical source/topology snapshot. The separate explicit
Compile operation reads that persisted exact snapshot and can move only DRAFT
to VALIDATED; neither action publishes, activates, rolls back, or modifies
ACTIVE runtime state.
Invalid and unvalidated browser sessions remain local-only and cannot be saved.

**Maintenance** is a separate Map Runtime Control surface. It reads the strict
`/api/v1/map-runtime` maintenance snapshot, window history, activation-event
history and the newest configured-Site runtime-verification receipts from the
control service, and distinguishes database desired ACTIVE,
current PUBLISHED and previous identities from the unknown process-loaded
state. It keeps the point-in-time `runtimeReloadRequired` and invariant
`onlineRolloutPerformed=false` visible. P5A-F2A adds the exact window-scoped
`activation-commands` POST to execute ACTIVATE/ROLLBACK against the displayed
target, ACTIVE and current-PUBLISHED fences. The readiness fields remain
point-in-time UI guidance: the service performs strict filesystem verification
before the write transaction, then transactionally rechecks the OPEN window,
blockers, database bundle identity/URIs and CAS fences. An explicit operate UI
session can open or close the durable maintenance window and expose the
activation form. P5A-F2B adds a separate verification form that probes one
server-configured Map Service and persists a generation-bound receipt; the UI
never sends a target URL. Server-side route-specific `map.maintenance.operate`,
`map.activation.execute` and `map.runtime.verify` authorization remains
authoritative. P5A-F2C adds the strict receipt audit read model and server-owned
freshness states `NOT_REQUIRED | RELOAD_REQUIRED | FRESH | EXPIRED`; browser
wall-clock time is never used to enable Close.

The raw Bearer token exists only in React memory and is never placed in browser
storage or a URL. Open/Close use typed confirmations, an exact database ACTIVE
fence for close, and stable Idempotency-Key plus raw-body replay after a
network, timeout or 5xx ambiguity. Activation additionally requires an external
`approvalReference`, reason and exact typed command confirmation. A successful
activation receipt means only that the database desired runtime changed
atomically: the window remains OPEN and admission paused. After an external
restart, verification requires Adapter evidence reference/reason, an exact
generation confirmation, and a second browser confirmation. A successful
receipt proves one configured Map Service passed the live identity probe;
Adapter evidence remains external and `adapterAckCollected=false`. Close is
enabled only when the strict snapshot says the receipt is both `FRESH` and
satisfied, then automatically binds its read-only receipt ID. An `EXPIRED`
receipt remains visible in audit history but cannot authorize Close; the form
reopens for a new server LIVE_PROBE without claiming that another reload is
required. Replaying an old idempotency key can recover its expired receipt but
cannot renew it. The UI does not provide in-system four-eyes approval,
automatic reload, Adapter ACK collection, quorum or online rollout.

An ambiguous command attempt is retained above the Map Studio page together
with its initiating principal and Site. Internal navigation does not destroy
it, page unload is guarded, logout is disabled while it is unresolved, and an
expired token can only be replaced by a token resolving to that same principal
and Site. Replay first refreshes that authenticated context and then reuses the
exact key/body; any unsuccessful replay keeps the attempt unresolved. These are
in-memory safeguards, not durable browser storage; deliberately closing or
reloading the tab can still discard the client copy, so the server ledger
remains authoritative.

If a replay reaches a definitive conflict or stale fence and cannot converge,
the operator must first inspect the corresponding server maintenance-window or
activation-command/event ledger. Only then may the explicit `ABANDON <site>`
typed-confirmation action discard the local attempt and re-enable new commands;
the UI never performs that decision automatically.

## Run

Install dependencies first:

```bash
npm install
```

Start dev server:

```bash
npm run dev
```

The dev server proxies `/api` to `http://localhost:8080`.

The supported Node.js range is `^20.19.0 || >=22.12.0`. To change the proxy target or polling interval:

```bash
VITE_API_PROXY_TARGET=http://localhost:8080 \
VITE_POLL_INTERVAL_MS=2000 \
npm run dev
```

Map Studio requests the active runtime artifact from
`/api/v1/maps/current/ui-map`. It never substitutes a static map
for online runtime state. The map API can use a target independent from the other
Kernel APIs:

```bash
VITE_MAP_API_PROXY_TARGET=http://localhost:8084 \
npm run dev
```

Persisted DRAFT authoring is deliberately routed to a separate service boundary:

```bash
VITE_MAP_AUTHORING_API_PROXY_TARGET=http://localhost:8085 \
npm run dev
```

Vite sends only `/api/v1/maps/versions` (including `/{id}/source` and
`/{id}/compile`) to that
authoring target. ACTIVE runtime reads and stateless source validation remain on
the runtime map API target. Save sends the exact server canonical JSON with its
matching `X-Map-Source-Sha256` header.

Map Runtime Control uses its own proxy target. Its rule is evaluated before the
broad `/api` Kernel proxy, and defaults to `http://localhost:8086`:

```bash
VITE_MAP_ACTIVATION_API_PROXY_TARGET=http://localhost:8086 \
npm run dev
```

Vite forwards `/api/v1/map-runtime` without rewriting the raw Bearer
`Authorization`, `Idempotency-Key`, or strict command body.
After an unchanged-revision save succeeds, the workbench rebases its local text
and reset baseline to those exact persisted canonical bytes; formatting-different
raw input is never marked clean against the canonical database identity.

The same independent map API proxy handles source validation:

```http
POST /api/v1/maps/validate
Content-Type: application/json

<original mhs.map/v1 bytes>
```

Syntax and semantic problems return a successful API envelope with
`valid=false` and stable `WARNING`/`ERROR` issues. Only a current-revision
`valid=true` response provides `canonicalSource` and enables download. Draft
validation remains available when the configured Site has no ACTIVE map. The
same current-revision result gates structured-editor entry, DRAFT save, and later valid
rebase; `valid=false` never discards the local structured session.

Build and integration checks:

```bash
npm run check
npm test
npm run build
make frontend-check
make frontend-test
make frontend-build
make operations-ui-smoke
```

`operations-ui-smoke` accepts `MHS_FRONTEND_NPM_CACHE=/absolute/path` and mounts
that cache into its temporary Node container with `--prefer-offline`.

The integration smoke requires Docker and starts a temporary Vite container plus
the real C++ Kernel service. Fixtures serve the canonical compiler artifact and
strict activation-command/runtime-verification receipts to verify the dedicated
Vite proxy, headers, exact request body, all four snapshot states, expired Close,
new-key reverification and first/replay response handling. This smoke is
proxy-only: it does not click the React form. The TypeScript component tests
render the FRESH/EXPIRED branches, while the real PostgreSQL activation smoke
owns database-clock freshness and transactional Close behavior.
`make map-postgres-smoke` separately covers the real C++ map-service against
PostgreSQL, while `make map-activation-postgres-smoke` covers the durable real
activation service and command ledger.

## Direction

- UI: React + TypeScript
- Build: Vite
- Icons: lucide-react
- Realtime now: HTTP polling; WebSocket is the next transport step
- API client now: typed vehicle/order client; OpenAPI generation remains planned
- Map rendering now: interactive SVG over the ACTIVE runtime read model or a
  compiler-validated SOURCE DRAFT preview, plus a separate native SVG Source
  editor with an explicit object budget
- Draft workflow now: raw source import/edit, browser-rehashed canonical gate,
  lossless structured CRUD, guarded references, 50-step undo/redo, graphical
  waypoint/Lane operations, authoritative revalidation, revision fencing, issue
  list, reset, canonical download, immutable DRAFT save/list, SHA-fenced reopen,
  and DRAFT-only explicit compile to VALIDATED
- Runtime control now: durable Open/Close, approval-referenced window-scoped
  ACTIVATE/ROLLBACK, generation-bound LIVE_PROBE verification, configured-Site
  receipt history and server-owned freshness Close fencing; the privileged CLI
  remains only a separately restricted break-glass path
- Map work next: Adapter machine ACK, in-system four-eyes approval, SLAM
  backgrounds, arbitrary version diff and multi-instance
  prepare/load/ACK rollout. Konva is deferred rather than required by the MVP
