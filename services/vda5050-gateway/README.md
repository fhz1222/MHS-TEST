# vda5050-gateway Python fixture

VDA5050 3.0 Gateway test/prototype skeleton. This Python service is not the
production publication path.

Current responsibilities:

- Build VDA5050 3.0 order JSON from an internal route segment.
- Publish generated orders through a publisher abstraction.
- Default publisher writes fixture files to `.outbox/vda5050-orders`.
- Optional `VDA5050_PUBLISHER=mqtt-cli` uses `mosquitto_pub` when available.

Run locally:

```bash
PYTHONPATH=../../packages/shared SERVICE_PORT=8082 python -m app.main
```

Dry-run endpoint:

```text
POST /internal/v1/route-segments/build-vda-order
```

Publish endpoints:

```text
POST /internal/v1/route-segments/publish-vda-order
POST /internal/v1/vda5050/orders/publish
```

Publisher modes:

```bash
VDA5050_PUBLISHER=file
VDA5050_PUBLISHER=mqtt-cli
```

Both modes are fixtures and publish outside the Kernel aggregate transaction.
The C++ durable path uses `VDA5050_PUBLISH_MODE=postgres-outbox`: Kernel stores
the immutable topic/payload with order, vehicle, route, and receipt in one
PostgreSQL transaction; `amr_vda5050_outbox_worker` claims it with a
lease/claim token and publishes MQTT QoS 1. It provides at-least-once delivery,
and `PUBLISHED` means broker acknowledgement rather than vehicle execution.
On reassignment, unpublished old-vehicle commands become `SUPERSEDED`; an
`IN_FLIGHT` command blocks reassignment, while an already `PUBLISHED` command
still requires explicit vehicle cancel/state reconciliation.

V0.58 applies this durable ownership to TransportOrder pause/resume. V0.59 adds
an active-order vehicle alias that resolves the current order and then enters
the same ownership path with `requestScope=VEHICLE`.
`START_PAUSE` and `STOP_PAUSE` are serialized by order and published as standard
VDA5050 `startPause`/`stopPause` actions with no action parameters. A broker
PUBACK never proves the vehicle paused or resumed: completion requires the
exact action ACK plus linked top-level `paused=true`/`false`. Idle-vehicle pause
sessions remain deferred. These are frozen acceptance requirements;
V0.59 focused PostgreSQL/EMQX and real RMF validation pass, including
cross-order vehicle-scope replay, linked `paused` fencing, restart replay and
same-task continuation.

Migration, worker configuration and smoke commands are documented in
[`docs/19-vda5050-transactional-outbox.md`](../../docs/19-vda5050-transactional-outbox.md);
the V0.59 control contract is in
[`docs/23-durable-pause-resume-control.md`](../../docs/23-durable-pause-resume-control.md).
