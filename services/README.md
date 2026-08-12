# Services

This directory primarily contains Python prototype/test harness services. The
Map Service, `map-authoring-service`, and `map-activation-service` also have
standalone production-path C++ processes whose implementations live under
`../cpp`.

Production-oriented core implementation now lives under [../cpp](../cpp). Python here is kept for local dry-run fixtures, tests, and temporary API experiments only.

## Service Boundaries

| Service | Current state | Next implementation step |
| --- | --- | --- |
| [kernel-service](./kernel-service) | Production-path C++ Kernel with memory/PostgreSQL repositories, RMF/VDA handoffs and accepted V0.59 order/active-order-vehicle durable pause/resume; Python package remains a fixture | Add actor-aware Gateway receipts, control timeout/manual retry and production deployment controls |
| [vda5050-gateway](./vda5050-gateway) | C++ MQTT/state boundary plus PostgreSQL transactional outbox worker; order and active-order vehicle routes share `startPause`/`stopPause` outbox/ACK ownership; Python package remains a non-transactional fixture | Add backlog/FAILED observability and later idle-vehicle sessions |
| rmf-bridge | Python stub task award endpoint | Implement production RMF bridge in C++ |
| [map-service](./map-service) | C++ strict PostgreSQL ACTIVE-bundle read process on port 8084; Python validation fixture remains for local tests | Add authenticated gateway exposure and multi-instance rollout/health policy later |
| [map-authoring-service](./map-authoring-service) | C++ P5A-E PostgreSQL source/compile/review/catalog-publish process on port 8085; strict candidate impact is fenced to ACTIVE/current-PUBLISHED identities | Keep maintenance-window Activate/rollback separate; add durable approval/audit, RBAC, SLAM and general diff later |
| [map-activation-service](./map-activation-service) | C++ P5A-F2C durable maintenance, HTTP activation, single-Map-Service verification audit and database-clock freshness gate on port 8086 with independent opaque-Bearer permissions | Add in-system four-eyes approval, Adapter machine ACK and multi-instance online rollout later |
| simulation-service | Python fixture simulation create/start | Implement ROS 2/Gazebo integration in C++ |
| mock-vehicle | stdin/stdout VDA5050 state generator | Keep as fixture; production sim adapter should be ROS 2/C++ |

## Local Runs

Run from the repository root:

```bash
make run-kernel
make run-gateway
MAP_SITE_CODE=SITE_DEMO \
MAP_AUTHORING_ARTIFACT_ROOT=/absolute/shared/map-artifacts \
make cpp-run-map-authoring-service
```

Each service can also be run directly from its directory with `PYTHONPATH=../../packages/shared`. Do not treat these Python services as production code.

V0.59 exposes durable pause/resume through both TransportOrder routes and
`/api/v1/vehicles/{vehicleId}/pause|resume`. The latter is only an active-order
workflow alias: it resolves the current non-terminal order and returns the same
order-control envelope with `requestScope=VEHICLE`; idle vehicle sessions stay
deferred. The raw C++ Kernel
listener trusts its service network and has no built-in Bearer/RBAC layer;
production exposure must put it behind a Gateway that enforces
`transport-order.pause` and `transport-order.cancel` independently. The
Operations UI is read-only for the new requested states and does not send these
mutations.

The authoring process is the exception: it is built as
`build/cpp/amr_map_authoring_service`, requires PostgreSQL/libpq, defaults to
`127.0.0.1:8085`, and is intentionally separate from the read/validation Map
Service on port 8084. P5A-D2 and P5A-E additionally require every authoring instance to
share the same absolute `MAP_AUTHORING_ARTIFACT_ROOT` mount and fixed compiler
configuration. Catalog Publish never changes the runtime ACTIVE pointer or
generation; the listener must remain behind an authenticated/authorized Gateway
on a trusted service network.

The activation-control process is a second exception. It is built as
`build/cpp/amr_map_activation_service`, defaults to `127.0.0.1:8086`, and
performs its own raw opaque Bearer-token SHA-256 principal lookup. Window-scoped
activation commands mutate desired ACTIVE/generation atomically, while the
separate verification command probes one fixed Map Service and persists a
receipt before Close can resume admission. It never starts/restarts processes,
collects an Adapter machine ACK, or performs multi-instance online rollout.
