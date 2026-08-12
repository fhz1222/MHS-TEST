# Map Service

The production-path `amr_map_service` C++ process starts from PostgreSQL's
configured-Site ACTIVE pointer, loads and strictly validates the complete
manifest bundle once, and serves its immutable runtime identity, UI map, and
locations on port 8084. Its `/healthz` response includes the same loaded
identity and `activeMapLoaded=true`; this is the single instance probed by the
P5A-F2B runtime-verification workflow.

Run the C++ service from the repository root:

```bash
MAP_SITE_CODE=SITE_DEMO MAP_SERVICE_PORT=8084 \
  ./build/cpp/amr_map_service
```

It defaults to loopback and has no built-in TLS or client authentication. Keep
the direct port on loopback or a controlled service network and expose it to
untrusted clients only through an authenticated gateway.

The Python module in this directory is retained only as a lightweight map JSON
validation fixture for tests and local experiments:

```bash
PYTHONPATH=../../packages/shared SERVICE_PORT=8084 python -m app.main
```
