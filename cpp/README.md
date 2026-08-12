# C++ Implementation Skeleton

This directory is the production-oriented implementation path.

Python code in the repository is limited to tests, local dry-run fixtures, and temporary tooling. Core services should be implemented here in C++ wherever practical.

## Build

```bash
make cpp-build
```

## Test

```bash
make cpp-test
```

## Unified Map Compiler

The C++ map compiler strictly validates the versioned `mhs.map/v1` source,
normalizes explicit one-way/two-way lane identities, and deterministically
generates five files: a manifest, RMF navigation graph, VDA5050 mapping, UI
map, and Gazebo SDF world.

```bash
make map-validate
make map-compile
make map-cli-smoke
```

Direct CLI usage:

```bash
./build/cpp/amr_map_compiler validate examples/maps/mvp-simple-map.json

./build/cpp/amr_map_compiler compile \
  examples/maps/mvp-simple-map.json \
  --output-dir build/maps/mvp-simple \
  --rmf-building-name mhs_demo \
  --rmf-level-name mvp_simple \
  --gazebo-world-name mvp_simple
```

PostgreSQL-enabled builds also provide `import` and `publish`. Import stores a
durable `DRAFT`, writes the exact artifacts, and advances an exact source to
`VALIDATED`; publish atomically archives the previous map and advances the
target to `PUBLISHED`. Apply `db/migrations/003-map-compiler.sql` before using
these commands, or run:

```bash
make postgres-up
make postgres-migrate
make map-postgres-smoke
```

These CLI commands remain a compiler and persistence boundary; they do not
perform live map rollout. Map Studio now supplies source editing, compile,
candidate review/publish and controlled runtime maintenance workflows, while
the real RMF adapter still consumes the compiled mapping at process startup
rather than through an online multi-instance rollout. The current multi-floor
output is a logical flattened 2D projection; it does not
model a real RMF lift resource or Gazebo elevator physics. See
[`docs/21-map-compiler.md`](../docs/21-map-compiler.md) for the full contract,
validation rules, CLI behavior, lifecycle, and limitations.

## Runtime Map Verification Audit and Freshness

The PostgreSQL/libpq build also provides `amr_map_activation_service`. P5A-F2C
keeps the existing window-scoped verification POST and adds configured-Site
receipt audit reads:

```text
POST /api/v1/map-runtime/maintenance-windows/{windowId}/runtime-verifications
GET  /api/v1/map-runtime/runtime-verifications?limit=20
GET  /api/v1/map-runtime/runtime-verifications/{verificationId}
```

The two GET routes require `map.maintenance.read`; POST retains the independent
`map.runtime.verify` permission. `MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS`
defaults to 300 and must be 30..3600. New receipts persist the server-owned
maximum and a database-clock `freshUntil`; audit reads dynamically expose
`fresh`. The maintenance snapshot distinguishes `NOT_REQUIRED`,
`RELOAD_REQUIRED`, `FRESH` and `EXPIRED`, and only `FRESH` permits a new Close.
An expired receipt must be replaced through a new key/live probe. Exact POST
replay returns the original receipt and deadline without probing, even if it is
now expired. Audit JSON omits request hashes/idempotency identity and all probe
URLs, paths, tokens and raw bodies. Adapter evidence remains an external
reference, not a system-collected ACK or online rollout.

## Closed-loop Demo

```bash
make cpp-demo
```

## VDA5050 File Publisher Demo

```bash
make cpp-demo-publish
```

The publisher demo writes a VDA5050 order to `.outbox/vda5050-orders` and prints the publish result. This is a deterministic fixture, not the production reliable-delivery path.

## MQTT CLI Publisher Demo

Print the `mosquitto_pub` command without publishing:

```bash
make cpp-demo-mqtt-cli
```

Publish to EMQX after starting the broker and installing Mosquitto clients:

```bash
make emqx-up
./build/cpp/amr_demo_mqtt_cli --publish
```

The CLI publisher is a bridge toward MQTT integration, not the final production transport. Production should use a long-lived C++ MQTT client such as Paho MQTT C++ or an equivalent project-approved client library.

## Paho MQTT Session Demo

Inspect whether this build has Paho MQTT C++ support:

```bash
make cpp-demo-paho-mqtt
```

When Paho MQTT C++ is installed and EMQX is running, publish one VDA5050 order:

```bash
make emqx-up
./build/cpp/amr_demo_paho_mqtt_session --publish
```

Environment variables:

```text
AMR_MQTT_HOST=localhost
AMR_MQTT_PORT=1884
AMR_MQTT_TOPIC_PREFIX=vda5050/v3
AMR_MQTT_CLIENT_ID=amr-demo-paho-session
AMR_MQTT_USERNAME=
AMR_MQTT_PASSWORD=
AMR_MQTT_QOS=1
```

`PahoMqttSession` is compiled as a clear unavailable stub when the Paho
development package is not installed, so the rest of the C++ PoC still builds.

## VDA5050 MQTT Gateway Demo

Run the no-broker gateway boundary demo:

```bash
make cpp-demo-vda-mqtt
```

Current C++ MQTT gateway boundary:

```text
MqttSession
  -> InMemoryMqttSession for tests and deterministic demos
  -> PahoMqttSession for real MQTT when Paho MQTT C++ is installed
Vda5050MqttGateway
  -> publish order
  -> publish instantActions
  -> subscribe state / connection / visualization / factsheet
  -> parse state payloads into VdaState for KernelEngine
```

The direct Gateway transport is exercised by `make mqtt-real-smoke`. Durable
Kernel publication uses the transactional outbox worker below.

## VDA5050 Transactional Outbox Worker

The worker is built when CMake finds PostgreSQL/libpq. Existing PostgreSQL
volumes must receive the repeatable migration before durable mode starts:

```bash
make postgres-up
make postgres-migrate
make cpp-build
```

Start Kernel with enqueue inside the order/vehicle/route/receipt transaction:

```bash
AMR_STORAGE_BACKEND=postgres \
VDA5050_PUBLISH_MODE=postgres-outbox \
make cpp-run-kernel-service
```

Run a long-lived worker in another terminal:

```bash
VDA5050_OUTBOX_TRANSPORT=mqtt-cli \
AMR_MQTT_HOST=127.0.0.1 \
AMR_MQTT_PORT=1883 \
./build/cpp/amr_vda5050_outbox_worker
```

Operational modes:

```bash
./build/cpp/amr_vda5050_outbox_worker --once
./build/cpp/amr_vda5050_outbox_worker --drain
./build/cpp/amr_vda5050_outbox_worker --claim-only
./build/cpp/amr_vda5050_outbox_worker --requeue <message-id>
```

`--claim-only` changes database state to `IN_FLIGHT` and leaves the message
there until its lease expires; it is a fencing diagnostic, not a read-only
inspection command. `--requeue` accepts only a `FAILED` message.

Worker configuration:

```text
VDA5050_OUTBOX_TRANSPORT=paho|mqtt-cli
VDA5050_OUTBOX_WORKER_ID=<hostname-and-pid by default>
VDA5050_OUTBOX_LEASE_SECONDS=30
VDA5050_OUTBOX_LEASE_MARGIN_MS=1000
VDA5050_OUTBOX_RETRY_BASE_SECONDS=1
VDA5050_OUTBOX_RETRY_MAX_SECONDS=60
VDA5050_OUTBOX_MAX_ATTEMPTS=8
VDA5050_OUTBOX_POLL_MS=250
VDA5050_OUTBOX_DRAIN_LIMIT=100
AMR_MQTT_HOST=127.0.0.1
AMR_MQTT_PORT=1883
AMR_MQTT_CLIENT_ID=<worker-id by default>
AMR_MQTT_USERNAME=
AMR_MQTT_PASSWORD=
AMR_MQTT_QOS=1
AMR_MQTT_RETAIN=0
AMR_MQTT_CONNECT_TIMEOUT_SECONDS=5
AMR_MQTT_PUBLISH_TIMEOUT_MS=5000
MQTT_PUBLISH_EXECUTABLE=mosquitto_pub
```

The worker refuses to start unless its lease is strictly longer than the
maximum connect plus publish wait plus `VDA5050_OUTBOX_LEASE_MARGIN_MS` (for
`mqtt-cli`, only the rounded-up publish command timeout plus margin). The
defaults satisfy this invariant. Long-lived mode catches transient iteration
failures and retries polling; libpq resets a broken connection outside an
active transaction, while transaction failures still roll back atomically.

The worker claims with a lease and claim token, keeps one vehicle in enqueue
order while allowing different vehicles to progress in parallel, waits for a
QoS 1 broker acknowledgement, and then records `PUBLISHED`. Failures use
exponential backoff and eventually become `FAILED`. Delivery is at-least-once:
a crash after PUBACK but before the database update can redeliver the same
identity. `PUBLISHED` does not mean the vehicle executed the order.

Reassignment uses a fifth terminal state, `SUPERSEDED`. In the same aggregate
transaction, old `PENDING/FAILED` messages for the order are superseded before
the target-vehicle command is enqueued. An old `IN_FLIGHT` message rejects the
reassignment so its publish outcome can settle first. Update IDs are monotonic
per VDA5050 order across vehicles, including v1 -> v2 -> v1. An already
`PUBLISHED` old command cannot be withdrawn and reassignment is not a vehicle
cancel acknowledgement.

Run the real PostgreSQL + EMQX validation:

```bash
make transactional-outbox-smoke
```

The real RMF smoke now runs Kernel in PostgreSQL outbox mode: EasyFullControl
submits stable navigation intents, Kernel allocates updates and persists each
fragment, and this worker is the sole MQTT order/instant-action publisher.
The file publisher remains only a deterministic fixture. See
[`docs/19-vda5050-transactional-outbox.md`](../docs/19-vda5050-transactional-outbox.md).

V0.58 extends the same ownership model with order-route durable pause/resume.
`POST .../{orderId}/pause|resume` requires a stable `Idempotency-Key` and a
strict `{ "reason": ... }` body, persists `START_PAUSE`/`STOP_PAUSE` plus one
immutable outbox command, and exposes the current receipt through
`GET .../{orderId}/control-commands/{commandId}`. The wire action types are
exactly `startPause` and `stopPause`. `PUBLISHED` is still only the broker
boundary; only an exact terminal action acknowledgement with linked
`paused=true`/`false` may complete pause/resume. Multiple cycles use an
order-scoped command sequence and restore snapshot, while cancel wins. This is
the V0.58 contract. Cancel's newer sequence may logically supersede an
older REQUESTED control, but it does not settle that control's outbox row or
bypass same-vehicle FIFO. The PostgreSQL/EMQX acceptance and complete real RMF
smoke now pass, including exact linked-paused fencing, snapshot restore,
Kernel restart and same-task completion. See
[`docs/23-durable-pause-resume-control.md`](../docs/23-durable-pause-resume-control.md).

V0.59 adds `POST /api/v1/vehicles/{vehicleId}/pause|resume` as a durable
active-order workflow alias. A new request resolves one current non-terminal
order with bidirectional ownership, then executes the same order-first command,
outbox and ACK transaction with `requestScope=VEHICLE`. It requires the same
strict key/reason and returns 202 on first commit or 200 on exact replay. Replay
lookup precedes current-order resolution, so the same vehicle/key still returns
the original order/command after order turnover. This is not an idle-vehicle
pause session and never performs a local status-only pause/resume.
The PostgreSQL/EMQX smoke proves cross-order replay with
`vehicleScopedReplayAfterReassignmentVerified=true`; the real RMF smoke reports
`activeOrderVehicleScopedPauseResumeVerified=true`, keeps ten pause-hold samples
on the same task/plan, resumes it to completion, and publishes no RMF cancel.

## KernelEngine Demo

```bash
make cpp-demo-kernel
```

## Kernel HTTP Service Skeleton

Run a non-blocking route-handler demo:

```bash
make cpp-demo-kernel-http
```

Start the foreground C++ kernel service:

```bash
SERVICE_HOST=0.0.0.0 SERVICE_PORT=8080 make cpp-run-kernel-service
```

Run the process-level HTTP smoke. The script starts `amr_kernel_service`,
waits for `/healthz`, creates an order, begins RMF dispatch, applies an external
award/route callback, sends VDA5050 state, and verifies the order is completed:

```bash
make kernel-service-smoke
```

Run the same smoke with PostgreSQL-backed storage:

```bash
make postgres-up
make kernel-service-postgres-smoke
```

Runtime configuration:

```text
AMR_STORAGE_BACKEND=memory
AMR_STORAGE_BACKEND=postgres
VDA5050_PUBLISH_MODE=file
VDA5050_PUBLISH_MODE=postgres-outbox
POSTGRES_HOST=localhost
POSTGRES_PORT=5432
POSTGRES_DB=amr_scheduler
POSTGRES_USER=amr
POSTGRES_PASSWORD=amr_password
POSTGRES_CONNECT_TIMEOUT_SECONDS=5
VDA5050_OUTBOX_DIR=.outbox/vda5050-orders
VDA5050_TOPIC_PREFIX=vda5050/v3
KERNEL_SERVICE_SMOKE_HOST=127.0.0.1
KERNEL_SERVICE_SMOKE_PORT=0
KERNEL_SERVICE_SMOKE_WAIT_SECONDS=10
KERNEL_SERVICE_POSTGRES_WAIT_SECONDS=20
```

`AMR_STORAGE_BACKEND` accepts only `memory` or `postgres`, and
`VDA5050_PUBLISH_MODE` accepts only `file`, `postgres-outbox`, or
`transactional-outbox`. Unknown values fail startup instead of silently
falling back. `SERVICE_PORT` must be a complete integer in `1..65535`.

`AMR_STORAGE_BACKEND=postgres` requires a build with libpq support and a
database initialized with `db/schema.sql` and `db/seed-demo.sql`. Existing
volumes also need `make postgres-migrate` before selecting
`VDA5050_PUBLISH_MODE=postgres-outbox`.

Current C++ HTTP routes:

```text
GET  /healthz
POST /internal/v1/vda5050/state
POST /internal/v1/vda5050/connection
POST /internal/v1/recovery/vehicles/{vehicleId}/heartbeat-timeout
GET  /internal/v1/rmf/transport-orders/{orderId}/dispatch
POST /internal/v1/rmf/transport-orders/{orderId}/dispatch
POST /internal/v1/rmf/transport-orders/{orderId}/submission
GET  /api/v1/transport-orders
POST /api/v1/transport-orders
GET  /api/v1/transport-orders/{orderId}
POST /api/v1/transport-orders/{orderId}/dispatch-dry-run
POST /api/v1/transport-orders/{orderId}/cancel
POST /api/v1/transport-orders/{orderId}/pause
POST /api/v1/transport-orders/{orderId}/resume
GET  /api/v1/transport-orders/{orderId}/control-commands/{commandId}
POST /api/v1/transport-orders/{orderId}/reassign
GET  /api/v1/vehicles
GET  /api/v1/vehicles/{vehicleId}
POST /api/v1/vehicles/{vehicleId}/pause
POST /api/v1/vehicles/{vehicleId}/resume
POST /api/v1/vehicles/{vehicleId}/release
```

The raw C++ listener is intended for a trusted service network and does not
implement Bearer authentication or RBAC. A product Gateway must enforce
`transport-order.pause` for pause/resume and receipt reads, and
`transport-order.cancel` for cancel. The V0.59 vehicle pause/resume routes are
active-order aliases in OpenAPI 0.13.0; they do not authorize idle vehicle
control or replace the product Gateway's authentication boundary.

## KernelEngine RMF Dispatch Demo

Run the no-RMF-runtime dispatch loop through the RMF boundary:

```bash
make cpp-demo-kernel-rmf
```

This demo creates a transport order, submits it through `RmfTaskClient`,
converts the awarded route plan into VDA5050 nodes/edges, publishes the order,
and applies a mock VDA5050 completed state.

## KernelEngine Gateway Inbound Demo

Run the no-broker inbound state handoff loop:

```bash
make cpp-demo-kernel-gateway
```

This demo dispatches an order, receives a VDA5050 state payload through
`Vda5050MqttGateway`, parses it, and applies it to `KernelEngine`.

## Mock Vehicle Runtime Demo

Run the no-ROS2/no-Gazebo mock vehicle runtime loop:

```bash
make cpp-demo-mock-vehicle
```

This demo dispatches an order, feeds the generated VDA5050 3.0 order JSON into
`MockVehicleRuntime`, emits one VDA5050 state per route node, and verifies that
`KernelEngine` only completes the transport order after the final node. The
runtime core is intended to be reused by the future ROS 2/Gazebo simulated
vehicle adapter.

## ROS 2/Gazebo Mock Adapter Demo

Run the compile-time ROS 2/Gazebo adapter boundary demo:

```bash
make cpp-demo-ros2-gazebo-mock
```

This demo does not require ROS 2 or Gazebo on the host. It accepts the same
VDA5050 order JSON, emits VDA5050 state `MqttMessage` objects, maps
`nodePosition.x/y/theta` into a simulated pose, and produces the ROS pose topic
and payload that a later real ROS 2 node can publish.

Run the no-Docker MQTT simulation closed loop:

```bash
make cpp-demo-sim-mqtt-loop
```

This demo uses `InMemoryMqttSession` to connect `KernelEngine`,
`Vda5050MqttGateway`, and `Ros2GazeboMockVehicleAdapter`. It verifies that a
VDA5050 order published on `vda5050/v3/demo/sim-001/order` is accepted by the
mock vehicle and that emitted VDA5050 states drive the kernel order to
`COMPLETED`.

Run the no-Docker MQTT reassign loop:

```bash
make cpp-demo-sim-mqtt-reassign-loop
```

This variant injects `VEHICLE_ERROR` from `sim_amr_001`, lets
`KernelEngine::handle_task_failure_recovery` reassign the order to
`sim_amr_002`, republishes the reassigned VDA5050 order through the gateway,
and verifies that the second mock vehicle completes the transport order.

## Recovery Monitor Demo

Run the C++ recovery monitor demo:

```bash
make cpp-demo-recovery
```

Current recovery boundary:

```text
VehicleHeartbeatPolicy
  -> 3s state timeout marks UNSTABLE
  -> 10s state timeout marks OFFLINE
VDA5050 connection payload
  -> OFFLINE / CONNECTIONBROKEN applies KernelEngine::report_vehicle_offline
  -> UNSTABLE applies KernelEngine::mark_vehicle_unstable
ReconnectAssessment
  -> checks orderId, orderUpdateId, (lastNodeId, lastNodeSequenceId), route identity and errors
  -> AUTO_RESUME or REISSUE_ORDER_UPDATE or MANUAL_REQUIRED
TaskFailureAssessment
  -> maps VDA5050 errors[].errorType into recovery decisions
  -> PICK_FAILED becomes RETRY_SAME_VEHICLE and puts the order into RECOVERING
  -> VEHICLE_ERROR / BATTERY_LOW / GATEWAY_TIMEOUT can become REASSIGN_VEHICLE
KernelEngine::handle_task_failure_recovery
  -> executes REASSIGN_VEHICLE through KernelEngine::reassign_order
  -> prefers same fleet + same model, then same fleet, then any idle online vehicle
  -> sends the order to MANUAL_REQUIRED when no safe spare vehicle exists
```

## RMF Bridge Demo

Run the no-RMF-runtime bridge boundary demo:

```bash
make cpp-demo-rmf-bridge
```

Current C++ RMF bridge boundary:

```text
RmfTaskClient
  -> submit task
  -> cancel task
  -> report task awarded / failed
InMemoryRmfTaskClient
  -> deterministic assignment and route plan for tests
Route conversion
  -> RMF route plan
  -> VDA5050 RouteSegment
  -> VDA5050 3.0 order JSON
```

The next RMF step is adding a real Open-RMF runtime adapter behind
`RmfTaskClient`.

## PostgreSQL Repository Demo

This target is built only when CMake can find PostgreSQL/libpq development
files. It expects a running PostgreSQL initialized with `db/schema.sql` and
`db/seed-demo.sql`.

```bash
docker compose up -d postgres
make cpp-demo-postgres
```

Connection environment variables:

```text
POSTGRES_HOST=localhost
POSTGRES_PORT=5432
POSTGRES_DB=amr_scheduler
POSTGRES_USER=amr
POSTGRES_PASSWORD=amr_password
POSTGRES_CONNECT_TIMEOUT_SECONDS=5
```

Current `KernelEngine` behavior:

```text
create TransportOrder
  -> dispatch to demo vehicle, or dispatch through RmfTaskClient
  -> generate RouteSegment
  -> publish VDA5050 order through file fixture, or enqueue it transactionally in PostgreSQL
  -> apply VDA5050 state from final node, or step through MockVehicleRuntime
  -> emit ROS2/Gazebo adapter pose ticks from VDA nodePosition
  -> keep order assigned on intermediate nodes
  -> complete TransportOrder on final node
```

Current control operations:

```text
durable pause/resume by order (V0.58 accepted)
durable pause/resume of a vehicle's active order (V0.59 alias)
durable cancel order
manual release vehicle
report task failure -> RECOVERING
reassign order to another online idle vehicle
VDA5050 task failure recovery -> retry / replan / wait / automatic reassign / manual required
report vehicle offline -> RECOVERING when unloaded, MANUAL_REQUIRED when loaded
```

## Repository Boundary

Production code should depend on repository interfaces, not concrete storage.

Current implementations:

```text
InMemoryOrderRepository / InMemoryVehicleRepository / InMemoryDispatchRepository
PostgresOrderRepository / PostgresVehicleRepository / PostgresDispatchRepository
```

The PostgreSQL repositories generate parameterized SQL through `SqlExecutor`.
The current test suite uses a fake executor for mapping checks. When libpq is
available, CMake also builds `LibpqSqlExecutor` and `amr_demo_postgres`.

Current C++ dry-run loop:

```text
TransportOrder
  -> TaskStep generation
  -> demo vehicle assignment
  -> RouteSegment generation
  -> VDA5050 3.0 order JSON
  -> mock VDA5050 state
  -> completed TransportOrder
```

## Next C++ Milestones

- Add actor-aware durable control receipts at the authenticated Gateway and a
  permissioned Operations mutation workflow; keep direct Kernel on the trusted
  service network.
- Add idle vehicle pause sessions and control timeout/manual-retry product
  flows on top of the accepted V0.59 active-order alias.
- Add outbox backlog/retry/`FAILED` metrics, alerts, and a controlled requeue
  operation.
- Extend RMF execution with cancel, timeout, replan, and multi-vehicle traffic
  conflict tests.
