# Map Authoring Service

This is the runbook for the standalone C++ P5A-E authoring process. The code
lives in `cpp/apps/map_authoring_service_main.cpp` and
`cpp/src/map_authoring_http_service.cpp`; this directory does not contain a
Python service.

The service accepts only authoritative-valid, Site-matched canonical
`mhs.map/v1` source and persists an immutable PostgreSQL `DRAFT`. It exposes:

- `GET /healthz`
- `GET /api/v1/maps/versions` for the configured Site catalog
- `POST /api/v1/maps/versions` with the exact canonical JSON body and required
  `X-Map-Source-Sha256`
- `GET /api/v1/maps/versions/{mapVersionId}/source` for byte-exact reopen
- `POST /api/v1/maps/versions/{mapVersionId}/compile` with no body and the
  persisted `X-Map-Source-Sha256`, for synchronous DRAFT-to-VALIDATED compile
- `GET /api/v1/maps/versions/{mapVersionId}/ui-map` with source/manifest SHA
  headers, for strict compiled-candidate topology review
- `GET /api/v1/maps/versions/{mapVersionId}/impact` with the same headers, for
  deterministic `mhs.map-impact/v1` comparison against ACTIVE
- `POST /api/v1/maps/versions/{mapVersionId}/publish` with the same headers and
  exact impact/ACTIVE/current-PUBLISHED confirmation fences

Compile reads only the database's exact canonical bytes and writes the
deterministic RMF/VDA5050/UI/Gazebo/manifest bundle under a server-owned path.
It does not publish a version, activate runtime state, or roll back an
activation. P5A-E Publish is a separate catalog-only operation: it can advance
an exact VALIDATED candidate and archive the former PUBLISHED version, but it
never changes ACTIVE/generation or rolls back an activation.

## Local Run

Apply the database migrations, build, and start from the repository root:

```bash
make postgres-up
make postgres-migrate
make cpp-build
MAP_SITE_CODE=SITE_DEMO \
MAP_AUTHORING_ARTIFACT_ROOT=/absolute/shared/map-artifacts \
make cpp-run-map-authoring-service
```

The listener defaults to `127.0.0.1:8085`. Relevant environment variables are:

| Variable | Required/default | Purpose |
| --- | --- | --- |
| `MAP_SITE_CODE` | required | Site fence for every catalog, save, and source read |
| `MAP_AUTHORING_SERVICE_HOST` | `127.0.0.1` | HTTP listen host |
| `MAP_AUTHORING_SERVICE_PORT` | `8085` | HTTP listen port |
| `MAP_AUTHORING_CREATED_BY` | `map-authoring-service` | Audit actor stored with new DRAFTs |
| `MAP_AUTHORING_ARTIFACT_ROOT` | required absolute POSIX path | Shared server-owned root for deterministic UUID/compiler-token/source-SHA bundles |
| `POSTGRES_HOST`, `POSTGRES_PORT`, `POSTGRES_DB`, `POSTGRES_USER`, `POSTGRES_PASSWORD` | PostgreSQL connection settings | Database used by the libpq repository |

For the Operations UI development server, set
`VITE_MAP_AUTHORING_API_PROXY_TARGET=http://localhost:8085`. Keep
`VITE_MAP_API_PROXY_TARGET=http://localhost:8084` pointed at the read/validation
Map Service.

All authoring instances for a deployment must see the same absolute POSIX mount
at `MAP_AUTHORING_ARTIFACT_ROOT` and use the same fixed compiler configuration.
At startup, the service lexically normalizes this value and rejects a relative
path, filesystem root (`/`), or a non-canonical absolute spelling. It walks the
path from `/`, creating missing directories one level at a time and requiring
every existing or newly created component to be a real directory rather than a
symbolic link. Startup fails before the listener begins serving if a component
is a symlink, a non-directory, inaccessible, or cannot be created. Provision
and mount the shared directory with the service user's ownership and access in
place before rollout; do not use a symlink as either the configured root or one
of its parents.

The compile endpoint never accepts a client output directory or compiler
options. It first atomically publishes the five files through a sibling
temporary directory, then uses a short PostgreSQL transaction to record their
identity and advance `DRAFT` to `VALIDATED`. If the filesystem or database step
fails, the database version remains `DRAFT`; an identical retry may reuse the
exact already-published directory. A directory with different content fails
closed. Catalog and source summaries keep compiler/manifest identity nullable
for DRAFT and compatible legacy rows; every successful compile receipt contains
both identities. None of these responses exposes absolute artifact URIs.

Candidate review and Publish require both `X-Map-Source-Sha256` and
`X-Map-Manifest-Sha256`. Impact always compares with the current ACTIVE
identity/generation; `currentPublished` is returned separately. It reports
`NONE/SOFT/MEDIUM/HARD`, collection counts, projection change, up to 256 sorted
change details, the untruncated total and `impactSha256` over the full review.
Publish JSON must contain only `impactSha256`, nullable `expectedActive` and
nullable `expectedPublished`. The repository rechecks these fences under its
Site transaction before `VALIDATED -> PUBLISHED`; exact current-PUBLISHED replay
is idempotent.

Every Publish receipt has `runtimeChanged=false` and returns the unchanged
ACTIVE identity. Publish does not write `site_map_runtime`, activation
generation or the activation ledger, does not run activation blockers and does
not reload processes. `PUBLISHED` is not `ACTIVE`; an older ACTIVE version may
legitimately have ARCHIVED catalog status after a newer publication. Activate
and rollback remain maintenance-window operations outside this service.

The direct listener implements neither Bearer/RBAC nor a durable publication
command/approval ledger. Bind it to the trusted service network and require an
API Gateway to authenticate and authorize production traffic. A Publish receipt
is not a durable audit event.

P5A-F1 does not add runtime mutations here. The separate port-8086
`amr_map_activation_service` provides opaque-Bearer-protected durable
maintenance windows, admission readiness and activation-event history, but no
Activate/rollback/execute endpoint. Save, Compile and Publish remain isolated
from that gate and from `site_map_runtime`.

The current C++ listener is synchronous and single-threaded. Its five-second
socket deadline does not interrupt compiler CPU work, so deployments must put
concurrency, rate and request-deadline controls in front of it.

## Verification

Run the focused end-to-end PostgreSQL check:

```bash
make map-authoring-postgres-smoke
```

It verifies migration replay, new DRAFT persistence, exact replay, Site-scoped
catalog, exact source reopen, deterministic compile, atomic artifact retry,
`DRAFT -> VALIDATED`, strict candidate review, deterministic ACTIVE impact,
confirmed catalog publication and service restart behavior, while confirming
runtime ACTIVE/generation and the activation ledger remain untouched.
