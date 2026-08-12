# AMR Scheduling System

This workspace contains the C++ PoC V0.60 design and implementation assets for an AMR scheduling system.

The product shape follows openTCS-style engineering modules, while task allocation and traffic coordination are planned around Open-RMF. Vehicle communication is scoped to VDA5050 3.0 over MQTT. Simulation is planned with ROS 2 and Gazebo.

## Language Policy

Production implementation should be C++ first.

Python is allowed only for tests, local dry-run fixtures, prototyping scripts, and tooling. The existing Python service skeleton is now treated as a test/prototype harness, not the production implementation path.

## Current Assets

- [Design document index](./docs/README.md)
- [Project handoff and next plan](./docs/17-project-handoff-and-next-plan.md)
- [Current project status](./docs/14-project-status.md)
- [VDA5050 transactional outbox guide](./docs/19-vda5050-transactional-outbox.md)
- [Durable Cancel control loop](./docs/20-durable-cancel-control.md)
- [Durable Pause / Resume control loop](./docs/23-durable-pause-resume-control.md)
- [Deterministic map compiler and version lifecycle](./docs/21-map-compiler.md)
- [Runtime Map Activation V1](./docs/22-runtime-map-activation.md)
- [OpenAPI contract draft](./openapi/openapi.yaml)
- [PostgreSQL schema draft](./db/schema.sql)
- [PostgreSQL demo seed](./db/seed-demo.sql)
- C++ implementation skeleton under [cpp](./cpp)
- Operations monitoring UI and the P5A-F2C runtime-control Map Studio under [apps/operations-ui](./apps/operations-ui)
- ROS 2/Gazebo simulation Docker profile under [infra/simulation](./infra/simulation)
- Simulation asset placeholders under [simulation](./simulation)
- Service skeletons under [services](./services)
- Python test/prototype primitives under [packages/shared](./packages/shared)
- [MVP simple map example](./examples/maps/mvp-simple-map.json)
- [MVP compiled map golden artifacts](./examples/maps/compiled/mvp-simple)
- [Create transport order example](./examples/orders/create-transport-order.json)
- [Local infrastructure compose file](./docker-compose.yml)

## Local Infrastructure

Start PostgreSQL and MQTT Broker:

```bash
docker compose up -d
```

On a fresh PostgreSQL volume, compose initializes `db/schema.sql` and
`db/seed-demo.sql`. Existing volumes keep their current data and do not rerun
init scripts; apply the outbox migration explicitly:

```bash
make postgres-migrate
```

Start EMQX for production-oriented MQTT testing:

```bash
make emqx-up
```

EMQX dashboard defaults to:

```text
http://localhost:18083
```

Start the ROS 2/Gazebo simulation container:

```bash
make sim-image-build
make sim-up
```

Enter the container for ROS 2/Gazebo integration work:

```bash
make sim-shell
```

Build and run the ROS 2 mock vehicle package inside the simulation container:

```bash
make emqx-up
make sim-image-build
make sim-up
make sim-run-gazebo-world
make sim-build
make sim-run-mock-vehicle-mqtt-gazebo
```

Stop local infrastructure:

```bash
docker compose down
```

Validate the OpenAPI YAML syntax:

```bash
make validate-openapi
```

Run all local static checks that do not need Docker:

```bash
make check
```

Build and test the C++ skeleton:

```bash
make cpp-test
```

Validate and deterministically compile the canonical MVP map:

```bash
make map-validate
make map-compile
make map-cli-smoke
```

The CLI smoke also covers strict JSON rejection, trailing-path normalization,
exact-directory fencing and concurrent writers against the checked-in goldens.

With Docker/PostgreSQL available, verify draft import, idempotent replay,
conflict rollback, validation, publication/archival and maintenance-window
activation/rollback:

```bash
make map-postgres-smoke
```

Verify the standalone Map Authoring service, exact canonical-source persistence,
catalog/reopen flow, source-less legacy filtering, idempotent replay and
lifecycle isolation against PostgreSQL:

```bash
make map-authoring-postgres-smoke
```

Run that authoring boundary locally with the existing `POSTGRES_*` connection
settings and an explicitly scoped Site:

```bash
MAP_SITE_CODE=SITE_DEMO \
MAP_AUTHORING_ARTIFACT_ROOT=/absolute/shared/map-artifacts \
make cpp-run-map-authoring-service
```

The compiler is now `mhs-map-compiler/0.2.0`; its VDA mapping includes explicit
business locations. Validate a runtime bundle and inspect the active Site pointer
with:

```bash
./build/cpp/amr_map_compiler runtime-validate \
  examples/maps/compiled/mvp-simple/manifest.json --generation 1
./build/cpp/amr_map_compiler resolve-active --site SITE_DEMO
```

`PUBLISHED` is a catalog state; `ACTIVE + generation` is the runtime selection.
Activation is intentionally blocked while the Site has non-terminal orders,
pending/in-flight/failed outbox delivery or a starting/running simulation. V0.58 preserves the V0.57 behavior that loads the
exact manifest in the RMF adapter on restart (or a controlled, drained rolling
restart). Deployment must pass the manifest path together with the
`manifestSha256` and generation returned by `resolve-active`; the adapter
recomputes the raw manifest SHA before accepting the bundle. Orders/routes are
fenced to that identity. It is not an online
multi-instance ACK hot switch. See the
[Runtime Map Activation guide](./docs/22-runtime-map-activation.md).

V0.60 advances P5A Map Studio through P5A-F2C. The
C++ map service loads the Site's active runtime record and strict bundle, rejects
database/bundle identity drift, and serves the runtime identity together with
`mhs.ui-map/v1`. The Web UI validates that envelope before rendering, supports
floor switching and selection of waypoints, source lanes and business locations.
The draft mode separately imports or accepts pasted raw `mhs.map/v1` source,
sends the original bytes to the authoritative C++ validator, previews a valid
source through a dedicated source-topology model and exports only the returned
canonical JSON after browser-side SHA-256 verification (including a private-HTTP
fallback when Web Crypto is unavailable). Only that current browser-rehashed
server `canonicalSource` can open the structured editor. A lossless token parser
keeps opaque `properties` source text intact while internal `editorId` references
isolate UI identity from business identifiers. Metadata, Floor, Waypoint, Lane
and Location CRUD, guarded reference deletion, 50-step undo/redo, and an isolated
native SVG canvas now supports waypoint drag/add, lane connection, cross-floor
portals and exact cross-floor lane creation. Each edit clears the old validation, SHA, preview and
canonical-export authority; an invalid authoritative revalidation keeps the
editing session, while a valid result rebases it on the new canonical source.
The ACTIVE components remain read-only.

P5A-D1 adds a separate `amr_map_authoring_service` for PostgreSQL authoring. A
Save is enabled only for the current valid, browser-rehashed server canonical
revision. The service re-runs the authoritative parser, checks configured-Site
scope and `X-Map-Source-Sha256`, and atomically stores normalized topology plus
the exact canonical bytes as an immutable `DRAFT`. New saves return `201`, exact
replays return `200`, and an existing Site/version with a different identity is
never overwritten. The UI lists the configured-Site catalog and can reopen only
rows whose exact source is available; it rehashes the returned bytes against
both the response and catalog identities before rebasing and revalidation.
SHA-identified legacy rows without exact bytes remain unavailable until a
matching original source is safely replayed, while source-less pre-compiler seed
rows are omitted from the authoring catalog. Source is never reconstructed from
JSONB or the lossy `mhs.ui-map/v1` read model.

P5A-D2 adds an explicit synchronous
`POST /api/v1/maps/versions/{mapVersionId}/compile` transition. It has no body,
requires the persisted source SHA header, reads only the database's exact canonical
source, writes the deterministic five-file bundle beneath the required absolute
server-owned `MAP_AUTHORING_ARTIFACT_ROOT`, and moves `DRAFT` to `VALIDATED` only
after the atomic filesystem write succeeds. The path is derived from UUID,
compiler token and source SHA; clients cannot select it and responses never expose
absolute artifact URIs. A filesystem or final database failure safely leaves the
version `DRAFT`, so the identical request can reuse the exact bundle on retry.
Exact compiled replays preserve an already advanced lifecycle status.

P5A-E adds strict candidate review and a deliberately separate catalog publish
step to the authoring service. `GET .../{mapVersionId}/ui-map` returns a
source/manifest-fenced compiled `mhs.ui-map/v1`; `GET .../{mapVersionId}/impact`
compares that candidate with the exact ACTIVE identity/generation and also
returns the current PUBLISHED catalog identity. The deterministic
`mhs.map-impact/v1` result contains `NONE/SOFT/MEDIUM/HARD` severity, collection
summaries, at most 256 sorted changes, the untruncated total and an
`impactSha256` over the complete review. The UI must confirm that digest plus
the reviewed ACTIVE and PUBLISHED fences in the exact three-field body sent to
`POST .../{mapVersionId}/publish`; both review and publish require source and
manifest SHA headers.

First publication atomically moves only an exact `VALIDATED` candidate to
`PUBLISHED` and archives the prior PUBLISHED version under repository CAS;
exact PUBLISHED replay is idempotent. The receipt fixes `runtimeChanged=false`
and returns the still-current ACTIVE identity. Publish is not Activate: it never
changes `site_map_runtime`, generation or the activation ledger, does not run
activation blockers and does not reload any process. The direct PoC listener
still has no durable publication-command ledger or built-in RBAC; production
traffic must use the authenticated/authorized gateway and trusted service
network. At the P5A-E boundary activation/rollback remained maintenance-window
operations outside Map Studio; P5A-F2A below adds their separately authorized
window-scoped command surface. SLAM backgrounds, general version-to-version
diff, online rollout ACK and richer approval/audit controls remain subsequent
stages.

P5A-F1 adds a separate `amr_map_activation_service` on port `8086` for the
durable maintenance-window foundation. Its public `/healthz` is the only
unauthenticated route; `/api/v1/map-runtime` reads require
`map.maintenance.read` and window mutations require
`map.maintenance.operate`. Tokens are compared only by configured SHA-256 and
the durable actor is taken from the authenticated principal, never from a
request body. Opening a window atomically pauses admission of new Site orders
and new starting/running simulations while existing work may drain. The
readiness snapshot reports exact database ACTIVE/PUBLISHED identities, blocker
counts, `runtimeReloadRequired=true` and `onlineRolloutPerformed=false`.
Closing requires an idempotency key, an exact nullable ACTIVE CAS fence and a
verification reference before admission resumes. This stage exposes history
and readiness only: it has no Activate or Rollback endpoint and never changes
the ACTIVE pointer, generation, catalog lifecycle or activation ledger.

P5A-F2A adds the deliberately window-scoped
`POST /api/v1/map-runtime/maintenance-windows/{windowId}/activation-commands`
boundary. A principal with the independent `map.activation.execute` permission
must submit a strict `ACTIVATE` or `ROLLBACK` command that binds the exact target,
expected ACTIVE/current-PUBLISHED fences, external approval reference, reason,
window and idempotency key. The command record, activation event, catalog change
and desired runtime generation commit atomically; an exact retry after service
restart returns the original event/generation without applying the mutation
again. `approvalReference` is only a durable reference to an external approval:
this release does not claim an in-system four-eyes workflow. Success keeps the
window OPEN and admission paused, returns `runtimeReloadRequired=true` and
`onlineRolloutPerformed=false`, and neither restarts runtime processes nor
collects instance ACKs. The CLI remains a separately restricted break-glass path
and does not create an HTTP activation-command record.

P5A-F2B adds the independent `map.runtime.verify` command. After an external
controlled restart, the activation service probes one server-configured Map
Service `/healthz` and `/api/v1/maps/current`, requires both strict loaded
identities to match the latest HTTP command and exact database ACTIVE generation,
then persists an immutable receipt after a transaction rechecks every fence.
Exact idempotent replay does not probe again. Map Studio exposes this state and
automatically binds the matching receipt when closing; a later rollback makes an
older receipt unusable. Adapter evidence remains an operator-supplied external
reference with `adapterAckCollected=false`, and
`onlineRolloutPerformed=false` remains explicit. This stage does not run process
commands, auto-close, verify Adapter state, or claim multi-instance rollout.

P5A-F2C gives each immutable verification a server-owned lifetime configured by
`MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS` (default 300, valid 30..3600). The
database persists `verifiedAt/freshUntil` from its own clock and evaluates
`fresh` dynamically. Snapshot status now distinguishes `NOT_REQUIRED`,
`RELOAD_REQUIRED`, `FRESH` and `EXPIRED`; only `FRESH` satisfies Close, while an
expired receipt requires a new idempotency key and live probe. Exact verification
replay still returns the original receipt/deadline without probing, and exact
successful Close replay is resolved before the freshness gate. Authenticated
readers can recover newest-first receipt history and exact receipt details from
configured-Site GET APIs; missing and cross-Site IDs share the same 404. Audit
responses omit idempotency keys/hashes, target URLs/paths, tokens and raw probe
data. Adapter evidence remains external only: no Adapter machine ACK, restart,
quorum, auto-close or online rollout is claimed.

Run the no-Docker simulation MQTT loops:

```bash
make cpp-demo-sim-mqtt-loop
make cpp-demo-sim-mqtt-reassign-loop
```

Run the Docker simulation and real EMQX/Paho MQTT smokes:

```bash
make sim-docker-smoke
make mqtt-real-smoke
make transactional-outbox-smoke
```

`mqtt-real-smoke` validates the direct Paho Gateway transport. The separate
`transactional-outbox-smoke` uses PostgreSQL + EMQX to validate aggregate
enqueue, stable `messageId`, QoS 1/PUBACK, retry, lease recovery, competing
workers, reassignment supersede/monotonic update IDs, and rollback without an
outbox leak. It also verifies durable `cancelOrder` replay, Kernel/worker/broker
recovery, VDA5050 v3 wire shape, action identity fencing, terminal ACK outbox
settlement, same-vehicle queue release, and safe local cancellation only when a
present ORDER outbox row proves no delivery attempt. It also proves that a
failed/requeued ORDER, or an assigned dispatch with missing ORDER outbox
history, remains delivery-uncertain and blocks cancel/reassign. The smoke uses
and removes an isolated database. V0.58 acceptance now also covers durable
`startPause`/`stopPause`, exact replay and linked `paused` fencing, snapshot
restore, Kernel restart, and atomic withdrawal of a provably never-attempted
pause before local cancel (`unattemptedPauseCancelVerified=true`).

V0.58 completes the order-route durable pause/resume contract around
`START_PAUSE`/`STOP_PAUSE`, standard VDA5050 3.0 `startPause`/`stopPause`,
required idempotency and reason, separate command/publish/vehicle-ACK phases,
`PAUSE_REQUESTED`/`RESUME_REQUESTED`, multiple cycles and exact restoration of
the saved execution snapshot. A broker `PUBLISHED` phase is never a vehicle
pause acknowledgement; FINISHED must agree with the linked top-level `paused`
boolean. Cancel wins by taking a larger command sequence: an older REQUESTED
pause/resume command can be logically `SUPERSEDED`. A provably never-attempted
delivery is withdrawn atomically; any attempted, in-flight, published, or
error-bearing delivery remains ahead of cancel under same-vehicle FIFO.
V0.59 adds `POST /api/v1/vehicles/{vehicleId}/pause|resume` as an active-order
workflow alias. It resolves the vehicle's current non-terminal order, creates
the same order-owned command/outbox, and reports `requestScope=VEHICLE`. A
vehicle-scoped exact replay is resolved before current-order eligibility, so a
replay after order turnover still returns the original command and order. Idle
vehicle pause sessions and Operations UI mutation remain outside this round. See the
[durable pause/resume contract](./docs/23-durable-pause-resume-control.md).
V0.59 is accepted end to end. The PostgreSQL + EMQX smoke reports
`vehicleScopedReplayAfterReassignmentVerified=true`. The complete
`make rmf-real-smoke` reports
`activeOrderVehicleScopedPauseResumeVerified=true`,
`durableRmfPauseResumeVerified=true`, `pauseHoldSamples=10`, the same task/plan
completing after resume, and `pauseRmfCancelPublishCount=0`.

Run the real Open-RMF task API smoke against the official dispatcher:

```bash
make rmf-real-smoke
```

This starts PostgreSQL, EMQX, a standalone Kernel service, the transactional
outbox worker, the official traffic schedule and dispatcher, and the project
EasyFullControl fleet adapter. It verifies RMF TaskPlanner bidding, a
`dispatched` assignment to `sim_fleet/sim_amr_001`, and a correlated route from
`PARK-01` through pickup/lift markers to `DROP-01`.

For every RMF navigation callback, the adapter submits a stable intent containing
the current fragment and accumulated route. Kernel allocates consecutive
VDA5050 updates `1..N`, atomically persists the aggregate route and
`RMF_NAVIGATION_INTENT` receipt, and enqueues only the fragment payload. The
worker is the sole MQTT order publisher; mock-vehicle state travels back through
EMQX and the ROS bridge, is accepted by Kernel before the RMF activity finishes,
and only the final `routeComplete=true` fragment can complete the order. The
smoke also covers Kernel restart, exact intent replay, changed-payload `409`,
repeated migration, and sequence-aware current-dispatch state fencing without assuming a
fixed number of navigation callbacks. A second live task is canceled while
running: RMF TaskManager receives a stable `cancel_task_request`, Kernel remains
the sole owner of the VDA5050 v3 `cancelOrder` (`actions`, `NONE`, target
`orderId`, durable per-vehicle header), and the post-stop vehicle ACK must close
both RMF and Kernel without calling navigation `finished()`.

Run the C++ closed-loop demo:

```bash
make cpp-demo
```

Run the C++ VDA5050 file publisher demo:

```bash
make cpp-demo-publish
```

Print the C++ MQTT CLI publish command:

```bash
make cpp-demo-mqtt-cli
```

Check the optional C++ Paho MQTT adapter status:

```bash
make cpp-demo-paho-mqtt
```

Run the no-broker VDA5050 MQTT gateway boundary demo:

```bash
make cpp-demo-vda-mqtt
```

Run the C++ RMF bridge boundary demo:

```bash
make cpp-demo-rmf-bridge
```

Run the C++ KernelEngine demo:

```bash
make cpp-demo-kernel
```

Run the C++ Kernel HTTP route-handler demo:

```bash
make cpp-demo-kernel-http
```

Start the foreground C++ Kernel HTTP service:

```bash
SERVICE_HOST=0.0.0.0 SERVICE_PORT=8080 make cpp-run-kernel-service
```

The C++ Kernel service defaults to in-memory storage. To use PostgreSQL:

```bash
AMR_STORAGE_BACKEND=postgres make cpp-run-kernel-service
```

Run the C++ Kernel service process-level HTTP smoke:

```bash
make kernel-service-smoke
```

Run the same process-level smoke against PostgreSQL-backed storage:

```bash
make postgres-up
make kernel-service-postgres-smoke
```

Run the PostgreSQL transactional outbox smoke against EMQX:

```bash
make postgres-migrate
make transactional-outbox-smoke
```

For manual operation, start Kernel in durable mode and run the C++ worker in a
separate terminal (the worker is built only when libpq is available):

```bash
AMR_STORAGE_BACKEND=postgres \
VDA5050_PUBLISH_MODE=postgres-outbox \
make cpp-run-kernel-service

VDA5050_OUTBOX_TRANSPORT=mqtt-cli \
./build/cpp/amr_vda5050_outbox_worker
```

The worker provides at-least-once delivery. `PUBLISHED` means the QoS 1 publish
was acknowledged by the MQTT broker; vehicle receipt and execution must still
be established from VDA5050 state. Reassignment may mark an old ORDER
`SUPERSEDED` only when it is `PENDING/FAILED`, has `attempt_count=0`, and has no
`last_error`. `IN_FLIGHT` and every previously attempted or error-bearing
`PENDING/FAILED` row are delivery-uncertain and block cancel/reassign; requeue
does not erase that evidence. An assigned order with a persisted dispatch but no
corresponding ORDER outbox history is also rejected, because absence is not
proof of non-delivery. A previously `PUBLISHED` command is not cancelled by
reassignment. Durable cancel uses the same outbox for an immutable VDA5050 v3
`INSTANT_ACTION`, keeps the vehicle assigned in `CANCEL_REQUESTED`, and closes
only after a matching `instantActionStates.FINISHED/FAILED`. The file publisher
remains a fixture.

Pause/resume uses the same transport boundary, but keeps three
separate facts: durable command status, MQTT delivery phase and exact vehicle
ACK phase. Its public POST/GET contract and dedicated transactional/RMF
execution checks are operationally verified for both the order routes and the
V0.59 active-order vehicle aliases.

The C++ service also exposes internal RMF, VDA5050, and recovery handoff endpoints:

```text
POST /internal/v1/vda5050/state
POST /internal/v1/vda5050/connection
POST /internal/v1/recovery/vehicles/{vehicleId}/heartbeat-timeout
POST /internal/v1/rmf/transport-orders/{orderId}/dispatch
GET  /internal/v1/rmf/transport-orders/{orderId}/dispatch
POST /internal/v1/rmf/transport-orders/{orderId}/submission
POST /internal/v1/rmf/transport-orders/{orderId}/navigation-intents
```

Run the C++ KernelEngine demo through the RMF dispatch boundary:

```bash
make cpp-demo-kernel-rmf
```

Run the C++ KernelEngine demo with VDA5050 Gateway inbound state handoff:

```bash
make cpp-demo-kernel-gateway
```

Run the C++ Mock Vehicle Runtime demo:

```bash
make cpp-demo-mock-vehicle
```

Run the C++ ROS 2/Gazebo mock adapter boundary demo:

```bash
make cpp-demo-ros2-gazebo-mock
```

Run the C++ recovery monitor demo:

```bash
make cpp-demo-recovery
```

Run the C++ PostgreSQL repository demo after PostgreSQL is up:

```bash
make cpp-demo-postgres
```

Run the full PostgreSQL smoke test:

```bash
make postgres-up
make postgres-smoke
```

Check and build the Operations UI:

```bash
make frontend-check
make frontend-test
make frontend-build
```

Run the real C++ Kernel + Vite proxy integration smoke (Docker required):

```bash
make operations-ui-smoke
```

Generate a demo VDA5050 3.0 order payload:

```bash
make demo-vda-order
```

Run the current dry-run dispatch loop:

```bash
make demo-dispatch
```

The dry-run loop uses a file publisher by default and writes generated VDA5050 orders under `.outbox/vda5050-orders`.

Run the full no-dependency dry-run loop from order creation to mock vehicle completion:

```bash
make demo-closed-loop
```

Run the current stdlib skeleton services:

```bash
make run-kernel
make run-gateway
```

## Program Skeleton

```text
cpp/
  include/amr/          C++ domain, dispatch, VDA5050, mock vehicle, ROS2/Gazebo adapter interfaces
  src/                  C++ core implementation
  apps/                 C++ demo executables
  tests/                C++ tests
apps/
  operations-ui/        React + TypeScript + Vite Web UI
services/
  */                    Python prototype/test harness only
packages/
  shared/               Python test/prototype primitives
simulation/
  ros2_ws/              ROS 2 mock vehicle package skeleton
  gazebo/               Gazebo world/model placeholders
```

## MVP Scope

- VDA5050 3.0 only
- ROS 2/Gazebo simulation from the first version
- 20 vehicles for MVP
- Future target of 100 vehicles
- Segmented path release
- Open-RMF for task allocation and traffic coordination
- Device integration APIs reserved for lift, door, PLC, ASRS, conveyor, robot arm, scanner, scale, and call terminal
- Manual intervention limited to pause, resume, release, cancel, and reassign

## Frontend Stack

- React + TypeScript + Vite
- Web UI first; optional Electron/Tauri wrapper only if a desktop shell is required later
- Typed vehicle/order API client; OpenAPI generation remains the next client step
- 2-second HTTP monitoring now; WebSocket is planned for vehicle, task, and incident events
- Isolated native SVG rendering for ACTIVE runtime, validated previews, the persisted/compiled Source editor, P5A-E candidate review and P5A-F2C maintenance/activation/fresh verification audit workflow; Konva is deferred until native SVG limits are demonstrated, and PixiJS remains an option for high-density realtime rendering

## Recommended Next Step

The Docker simulation, direct real MQTT loop, Operations minimum monitor, standalone PostgreSQL Kernel, PostgreSQL transactional outbox worker, and deterministic map compiler all have validation paths. Runtime Map Activation V1 now strictly loads the same manifest/RMF/VDA5050/UI/Gazebo bundle, persists a Site active/previous/generation ledger, maps RMF and VDA identities without `N-`/`E-` derivation, and fences each new order and route to the active generation. The combined real Open-RMF smoke exercises that startup-loaded mapping. P5A-E Map Studio spans immutable DRAFT save/reopen, exact-source compile to `VALIDATED`, strict candidate UI-map review, deterministic ACTIVE impact and confirmed CAS publication to `PUBLISHED`, while keeping runtime ACTIVE/generation unchanged. P5A-F1 supplies authenticated durable maintenance admission and readiness/history; P5A-F2A adds approval-referenced, CAS-fenced durable HTTP ACTIVATE/ROLLBACK execution; P5A-F2B adds one fixed Map Service live probe and generation-bound Close gate; P5A-F2C adds durable receipt history/detail, database-clock freshness and an expired-receipt Close gate. V0.58 closed the order-route durable pause/resume contract and V0.59 added the active-order vehicle alias. In-system four-eyes approval, Adapter machine ACK, online multi-instance rollout, SLAM backgrounds and general version diff remain later. Other priorities are Operations mutation/actor-aware receipts, control timeout and manual retry, precise failure injection and monitoring, production deployment security, and multi-vehicle traffic. See the [PoC task plan](./docs/10-poc-task-plan.md):

```text
Host Interface
  -> kernel-service
  -> rmf-bridge
  -> Open-RMF
  -> Kernel PostgreSQL outbox
  -> outbox-worker / vda5050-gateway
  -> MQTT
  -> ROS 2/Gazebo simulated vehicle
```
