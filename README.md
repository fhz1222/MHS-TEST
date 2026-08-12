# MHS AMR scheduling system

MHS is a C++ proof of concept for an industrial AMR fleet-management system.
It accepts transport orders, delegates allocation and traffic planning to
Open-RMF, and communicates with vehicles over VDA5050 3.0/MQTT.

The project is feature-frozen while it is simplified. Start with the
[single production path](docs/production-path.md), then use the API and schema
as the executable contracts:

- [OpenAPI](openapi/openapi.yaml)
- [PostgreSQL schema](db/schema.sql)
- [Architecture references](docs/README.md)

## Supported processes

- `amr_kernel_service`: host API, order state, RMF boundary and recovery.
- `amr_vda5050_outbox_worker`: reliable MQTT command delivery.
- `amr_map_service`: active runtime map read model.
- `amr_map_authoring_service`: draft, compile and catalog publication.
- `amr_map_activation_service`: maintenance-window activation control.
- `operations-ui`: Operations Desk and Map Studio.

The three map processes remain separate only where runtime reload verification
requires an independently restartable read process. Their shared implementation
lives in `amr_map_core`; further consolidation must preserve that safety boundary.

## Build and test

```bash
make check
make cpp-test
make scenario-test
make frontend-check
```

Integration tests that require infrastructure are explicit:

```bash
docker compose up -d
make postgres-migrate
make transactional-outbox-smoke
make map-postgres-smoke
make mqtt-real-smoke
make rmf-real-smoke
make operations-ui-smoke
```

Python is retained only as integration-test orchestration. Production and mock
service prototypes have been removed.

## Change budget

Prefer deletion and reuse. A change adding 500 or more lines must explain in
its review description why the result cannot be achieved by deleting,
consolidating or reusing existing code. New product features remain frozen.
