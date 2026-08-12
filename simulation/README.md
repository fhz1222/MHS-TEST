# Simulation Assets

This directory holds ROS 2/Gazebo simulation assets for the AMR scheduling PoC.

Planned layout:

```text
simulation/
  gazebo/
    worlds/     Gazebo world files
    models/     Gazebo model assets
  ros2_ws/      ROS 2 workspace for simulated vehicle nodes
```

The Docker Compose simulation profile mounts the repository at `/workspace` and
uses these paths as Gazebo resource directories.

Current ROS 2 packages:

```text
simulation/ros2_ws/src/amr_mock_vehicle
simulation/ros2_ws/src/amr_rmf_adapter
```

Build and run inside the simulation container:

```bash
make sim-image-build
make sim-docker-smoke
make sim-up
make sim-run-gazebo-world
make sim-build
make sim-run-mock-vehicle-mqtt-gazebo
make rmf-real-smoke
```

Run the two-vehicle MQTT + Gazebo launch:

```bash
make sim-run-mock-fleet-mqtt-gazebo
```

Run the no-Docker C++ MQTT simulation loop:

```bash
make cpp-demo-sim-mqtt-loop
```

Current Gazebo world:

```text
simulation/gazebo/worlds/mvp_simple.world.sdf
```

Current Gazebo model:

```text
simulation/gazebo/models/amr_box_model
```
