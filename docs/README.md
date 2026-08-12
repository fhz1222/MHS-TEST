# Documentation

Read only what is relevant to the change:

- [Production path and code budget](production-path.md)
- [Functional requirements](01-functional-requirements.md)
- [Domain model](02-domain-model.md)
- [VDA5050 boundary](05-vda5050-gateway-design.md)
- [Open-RMF boundary](06-open-rmf-integration-design.md)
- [Simulation](07-simulation-design.md)
- [Recovery state machines](08-recovery-state-machines.md)
- [Runtime topology](09-service-topology.md)
- [Frontend](13-frontend-architecture.md)

Reliability contracts, kept separate because changing them is high risk:

- [Transactional outbox](19-vda5050-transactional-outbox.md)
- [Durable cancel](20-durable-cancel-control.md)
- [Map compiler](21-map-compiler.md)
- [Runtime map activation](22-runtime-map-activation.md)
- [Durable pause/resume](23-durable-pause-resume-control.md)

The authoritative API and persistence contracts are
[`openapi/openapi.yaml`](../openapi/openapi.yaml) and
[`db/schema.sql`](../db/schema.sql). Historical backlogs, progress reports and
duplicated smoke-test narratives were intentionally removed; Git history is the
archive.
