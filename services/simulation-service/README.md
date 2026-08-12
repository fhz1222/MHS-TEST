# simulation-service

Gazebo simulation orchestration boundary skeleton.

Current responsibilities:

- Create and start simulation records in memory.
- Reserve fault injection and Gazebo orchestration boundaries.

Run locally:

```bash
PYTHONPATH=../../packages/shared SERVICE_PORT=8085 python -m app.main
```

