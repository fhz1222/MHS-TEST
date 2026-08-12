# rmf-bridge

Open-RMF integration boundary skeleton.

Current responsibilities:

- Expose a stub task submission endpoint.
- Reserve the boundary where RMF task, traffic, and fleet adapter integration will live.

Run locally:

```bash
PYTHONPATH=../../packages/shared SERVICE_PORT=8083 python -m app.main
```

