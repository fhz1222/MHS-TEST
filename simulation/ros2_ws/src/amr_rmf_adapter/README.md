# AMR Open-RMF Adapter

This ROS 2 package is the real Open-RMF process boundary for the MHS Kernel. It
maps the stable C++ `RmfTaskRequest` model to the official
`dispatch_task_request` schema, publishes `rmf_task_msgs/msg/ApiRequest`, and
correlates the response, dispatch assignment, fleet, robot, and route.

`rmf_easy_full_control_adapter_node` loads `config/mhs_fleet.yaml` and
`config/mhs_nav_graph.yaml`, registers `sim_fleet/sim_amr_001` through the
official RMF `EasyFullControl` API, and participates in bidding with RMF's task
planner. Navigation destinations are projected through the same RMF graph into
the stable `RmfRoutePlan` waypoint/lane model and published on
`/mhs/rmf/route_plans`. Each navigation fragment is also serialized as a
VDA5050 order update on `/vda5050/v3/demo/sim_001/order`. Vehicle state from
`/vda5050/v3/demo/sim_001/state` updates the RMF robot/activity, and navigation
finishes only after the fragment's final node is reached. Correlated progress is
published on `/mhs/rmf/execution_events`.

`rmf_mock_fleet_bidder_node` remains available for focused deterministic tests,
but the real smoke no longer uses it.

Run the end-to-end smoke from the repository root:

```bash
make sim-image-build
make rmf-real-smoke
```

The smoke starts a standalone `amr_kernel_service` with PostgreSQL, creates the
business order through HTTP, and enables `kernel_closed_loop` in the ROS client.
The client obtains the exact request id and official Task API JSON from the
Kernel `/dispatch` endpoint, POSTs the complete award/route to `/submission`,
and forwards the same VDA5050 state stream to the Kernel HTTP boundary. The
Kernel persists the RMF task/plan/route and writes the full file outbox.

For manual inspection, start `make sim-up` and `make sim-build`, then run these
in separate terminals:

```bash
make sim-run-rmf-schedule
make sim-run-rmf-dispatcher
make sim-run-rmf-easy-adapter
make sim-run-rmf-task-api-client
```

The smoke checks the route
`PARK-01 -> PICK-01 -> LIFT-F1 -> LIFT-F2 -> DROP-01`, four VDA5050 order
updates, waypoint progress, final completion at `N-DROP-01`, and Kernel recovery
before dispatch and after completion. The current graph flattens the two lift
markers onto one RMF map for this single-robot boundary test. MQTT outbox
delivery, real lift events, traffic-timed itinerary export, idempotent retries,
cancellation, replanning, and multi-robot conflict handling remain follow-up
work.
