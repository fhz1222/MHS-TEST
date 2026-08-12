# Map Activation Service

P5A-F2C runs `amr_map_activation_service` as the configured-Site maintenance
control boundary. It requires PostgreSQL/libpq, `MAP_SITE_CODE`, and strict
`MAP_ACTIVATION_AUTH_CONFIG_JSON`; it defaults to `127.0.0.1:8086`.
The single Map Service probe target is fixed at process start by
`MAP_RUNTIME_MAP_SERVICE_BASE_URL` (default `http://127.0.0.1:8084`) and
`MAP_RUNTIME_MAP_SERVICE_INSTANCE_ID` (default `map-service-primary`). The
probe timeout is `MAP_RUNTIME_VERIFICATION_TIMEOUT_MS` (default 3000 ms).
The immutable receipt lifetime is server-owned through
`MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS` (default 300, valid 30..3600); an
invalid value rejects process startup.
The probe client uses plain HTTP without TLS or peer authentication. Keep the
fixed target on loopback or a controlled service network; never route it across
an untrusted network or to a public gateway. `MAP_RUNTIME_MAP_SERVICE_INSTANCE_ID`
is only a configured logical label, not a value self-reported or attested by
the peer. The probe never forwards the caller's Bearer token.

The auth JSON is an object containing only `principals` (1..256). Each
principal contains only a unique `subject` (1..256 characters), unique
lowercase `tokenSha256`, and a non-empty unique `permissions` array drawn from
`map.maintenance.read`, `map.maintenance.operate` and
`map.activation.execute`, or `map.runtime.verify`. These permissions do not
imply one another. Store only
token digests in configuration; the raw opaque token appears
only in the strict `Authorization: Bearer <token>` request header. Actor fields
always come from the matched subject.

```text
GET  /healthz
GET  /api/v1/map-runtime/maintenance
GET  /api/v1/map-runtime/maintenance-windows?limit=20
POST /api/v1/map-runtime/maintenance-windows
POST /api/v1/map-runtime/maintenance-windows/{windowId}/close
POST /api/v1/map-runtime/maintenance-windows/{windowId}/activation-commands
POST /api/v1/map-runtime/maintenance-windows/{windowId}/runtime-verifications
GET  /api/v1/map-runtime/runtime-verifications?limit=20
GET  /api/v1/map-runtime/runtime-verifications/{verificationId}
GET  /api/v1/map-runtime/activation-events?limit=20
```

Only health is public. GET requires `map.maintenance.read`; Open and Close require
`map.maintenance.operate`; activation commands require the independent
`map.activation.execute` permission, and runtime verification requires the
independent `map.runtime.verify` permission. Mutations accept at most 16 KiB of strict
application/json and require a visible-ASCII `Idempotency-Key` of 1..128
characters. Open accepts exactly `reason/changeReference`; Close accepts
exactly `reason/verificationReference/expectedActive/runtimeVerificationId`,
where expectedActive is explicit null or the exact database map UUID/source
SHA/manifest SHA/generation fence. `runtimeVerificationId` is explicit null
only when that window has no HTTP activation command. Principal subjects and
command audit strings have UTF-8 byte limits and
reject C0/DEL control characters before they reach libpq.

Public health returns only `service/health` liveness. It exposes no configured
Site, principal, maintenance state or artifact location, and it is not a
PostgreSQL or artifact-readiness probe.

An OPEN window atomically pauses new TransportOrder admission and simulation
transitions into STARTING/RUNNING for the Site. Existing work remains able to
finish. Close verifies the ACTIVE fence and atomically resumes admission.
Neither Open nor Close modifies `site_map_runtime`, generation, catalog lifecycle
or `map_activation_events`.

Mutation receipts report the configured Site's current admission gate while the
repository still holds the Site lock. `admissionPaused` is independent of the
returned historical window: replaying a CLOSED older window returns true when a
later window is currently OPEN.

The maintenance response distinguishes the database desired ACTIVE identity
from `runtimeVerification`. Its status is exactly `NOT_REQUIRED`,
`RELOAD_REQUIRED`, `FRESH` or `EXPIRED`. With no HTTP command in the OPEN
window, `required=false`; after a command, `runtimeReloadRequired=true` only
until a matching receipt exists. A matching expired receipt instead sets
`runtimeReverificationRequired=true`, retains its receipt/deadline evidence and
requires a new verification. Only `FRESH` sets `satisfied=true`. This
point-in-time state does not claim all instances are online.
`onlineRolloutPerformed=false` remains invariant. ACTIVATE/ROLLBACK readiness and event history remain read-only;
runtime mutation is available only through the exact window-scoped
`activation-commands` collection, never through a root `/activate`, `/rollback`
or `/execute` action.

An activation command accepts exactly `operation/target/expectedActive/
expectedPublished/approvalReference/reason`, plus a required stable
`Idempotency-Key`. ACTIVATE requires the exact current PUBLISHED target;
ROLLBACK requires the exact previous ARCHIVED target. The service checks the
durable replay ledger first; for a new command it loads target metadata and
strictly verifies the filesystem bundle before starting the write transaction.
The repository then rechecks the OPEN window, blockers, full database bundle
identity/URIs and ACTIVE/PUBLISHED CAS while atomically committing the durable
command, activation event, catalog lifecycle and desired runtime generation.
First execution returns `201`; exact replay returns
the original command/event/generation with `200` and does not mutate twice. The
durable replay lookup precedes the new-mutation OPEN-window check, so an identical
replay still returns the original receipt after that window is closed; it neither
reopens the window nor changes the current admission gate.

`approvalReference` is a durable reference supplied by the authenticated
executor. It does not prove that this service ran an in-system four-eyes approval
workflow. Success keeps the window OPEN and admission paused, and returns
`runtimeChanged=true`, `runtimeReloadRequired=true` and
`onlineRolloutPerformed=false`.

After the deployment operator restarts the Map Service and Adapter, POST
`runtime-verifications` accepts exactly `activationCommandId/expectedActive/
adapterEvidenceReference/reason`. It first checks its durable idempotency ledger,
then probes the fixed Map Service `/healthz` and `/api/v1/maps/current`. Both
strict envelopes must report healthy loaded state and the same Site, map UUID,
version, source SHA, compiler, manifest SHA and activation generation as the
database ACTIVE fence. The repository rechecks the OPEN window, exact command
and ACTIVE generation after the network probe before writing a success receipt.
Failures write no success row; exact replay does not probe again and remains
available after Close, target outage or receipt expiry, returning the original
immutable deadline.

The receipt explicitly says Map Service evidence came from `LIVE_PROBE` and
manifest-path integrity from `MAP_SERVICE_DB_BUNDLE_LOAD`. New receipts persist
the configured maximum age and database-clock `verifiedAt/freshUntil`; `fresh`
is recomputed by PostgreSQL whenever a receipt is loaded. A new Close requires a
matching receipt that is still fresh in the same transaction. Expiry returns
`MAP_RUNTIME_VERIFICATION_EXPIRED` without partially closing the window; exact
successful Close replay remains available because replay resolution precedes
the new freshness gate. Reverification needs a new idempotency key and live
probe.

Authenticated readers can list newest-first receipts through the bounded
configured-Site collection and retrieve an exact receipt by UUID. Missing and
cross-Site UUIDs both return `MAP_RUNTIME_VERIFICATION_NOT_FOUND`. Audit
responses expose the verifier/reason and expected/observed/external evidence,
but omit idempotency keys, request hashes, probe URL/path/token material and raw
probe bodies. The Adapter evidence
mode is only `EXTERNAL_REFERENCE`: it is not verified by the system and
`adapterAckCollected=false`. A later ACTIVATE or ROLLBACK generation makes an
older receipt stale. Close cannot bypass this rule: any window with an HTTP
activation command must bind the receipt for its latest command/current
generation and freshness deadline. The service still does not restart a process, auto-close, collect
an Adapter ACK, verify a quorum, or perform an online rollout. Follow the
controlled restart procedure in
[Runtime Map Activation V1](../../docs/22-runtime-map-activation.md). The
privileged CLI remains outside this HTTP command ledger as a separately
restricted break-glass path, but the repository rejects direct CLI
ACTIVATE/ROLLBACK after the same OPEN window has recorded an HTTP activation
command so it cannot drift the command/current-generation Close fence.
