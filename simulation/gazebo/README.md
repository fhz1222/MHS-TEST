# Gazebo Assets

This directory contains the minimal Gazebo assets for the scheduling simulation
PoC.

## World

```text
simulation/gazebo/worlds/mvp_simple.world.sdf
```

The world contains:

- a simple floor
- one straight route lane
- station markers for `PARK-01`, `PICK-01`, `LIFT-F1`, `LIFT-F2`, and `DROP-01`
- two AMR model instances: `sim_amr_001` and `sim_amr_002`

The station coordinates match the current C++ demo route:

| Node | X | Y |
| --- | ---: | ---: |
| N-PARK-01 | 0 | 0 |
| N-PICK-01 | 5 | 0 |
| N-LIFT-F1 | 10 | 0 |
| N-LIFT-F2 | 10 | 0 |
| N-DROP-01 | 15 | 0 |

## Model

```text
simulation/gazebo/models/amr_box_model
```

`amr_box_model` is a lightweight box-shaped AMR. It is intentionally simple so
the scheduling PoC can focus on task, route, and state integration before real
robot dynamics are introduced.

## Run

Inside the Docker simulation profile:

```bash
make sim-image-build
make sim-up
make sim-run-gazebo-world
```

Use `SIM_GAZEBO_WORLD` to point the same command at another world file.

To move `sim_amr_001` from the ROS 2 mock vehicle pose topic, start the bridge in
a second terminal after building the ROS 2 workspace:

```bash
make sim-image-build
make sim-up
make sim-build
make sim-run-mock-vehicle-gazebo
```
