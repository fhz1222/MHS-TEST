# kernel-service

The production-path PoC is the C++ service under `cpp/`. It provides the Host
Interface, memory/PostgreSQL repositories, VDA5050 and recovery handoffs, and
the internal RMF request/submission HTTP boundary. Start it with:

```bash
make cpp-run-kernel-service
```

V0.59 exposes durable pause/resume on:

```text
POST /api/v1/transport-orders/{orderId}/pause
POST /api/v1/transport-orders/{orderId}/resume
POST /api/v1/vehicles/{vehicleId}/pause
POST /api/v1/vehicles/{vehicleId}/resume
GET  /api/v1/transport-orders/{orderId}/control-commands/{commandId}
```

Both mutations require `Idempotency-Key` and a strict non-empty `reason` body.
Receipts keep command, outbox publish and exact vehicle-ACK phases separate;
the VDA5050 actions are exactly `startPause` and `stopPause`. The direct C++
listener does not authenticate or authorize callers: it belongs on a trusted
service network, with a product Gateway enforcing `transport-order.pause` and
`transport-order.cancel`. Vehicle routes are durable aliases for the vehicle's
current non-terminal order and return `requestScope=VEHICLE`; they do not create
an idle-vehicle pause session or flip local state without vehicle ACK. V0.58
order routes and V0.59 aliases are accepted by the real PostgreSQL/EMQX
transactional smoke and complete RMF execution smoke. Exact evidence and
deferred boundaries are tracked in
[`docs/23-durable-pause-resume-control.md`](../../docs/23-durable-pause-resume-control.md).

The Python package in this directory is an early fixture retained for tests and
reference. Run that fixture locally with:

```bash
PYTHONPATH=../../packages/shared SERVICE_PORT=8080 python -m app.main
```

See `cpp/README.md` for the current C++ routes, runtime configuration, and smoke
commands.
