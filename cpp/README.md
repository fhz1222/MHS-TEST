# C++ implementation

`cpp` is the only production implementation. It builds two shared cores:

- `amr_scheduler_core`: orders, vehicles, RMF, VDA5050, recovery and outbox.
- `amr_map_core`: map validation, compilation, catalog and runtime control.

Production executables are listed in the repository [README](../README.md).

```bash
make cpp-build
make cpp-test
```

Two in-memory end-to-end cases share one parameterized runner:

```bash
./build/cpp/amr_scenario_tests closed-loop
./build/cpp/amr_scenario_tests reassign
```

Real PostgreSQL, MQTT, RMF, simulation and UI validation is driven by the
top-level `*-smoke` Make targets. Small standalone demos were removed because
their behavior is already covered by CTest or those integration tests.
