# ROS 2 / Gazebo Simulation Container

The simulation runtime is provided through a Docker Compose profile, similar to
the EMQX profile. It is not started by the default `docker compose up -d`.

Default project image:

```text
amr-scheduler-ros2-gazebo:latest
```

Default base image:

```text
osrf/ros:jazzy-simulation
```

Use `SIM_ROS_GAZEBO_BASE_IMAGE=osrf/ros:jazzy-desktop-full` when a
desktop-oriented base image is required for GUI tools.

## Build Image

```bash
make sim-image-build
```

The image is built from `infra/simulation/Dockerfile` and preinstalls:

- ROS 2 colcon and rosdep tooling
- ROS/Gazebo bridge packages
- Gazebo ROS integration packages
- Open-RMF API/task messages and task dispatcher runtime
- Paho MQTT C++ development/runtime packages
- C++ build tools for the simulation package

## Start

```bash
make sim-up
```

## Stop

```bash
make sim-down
```

## Logs

```bash
make sim-logs
```

## Shell

```bash
make sim-shell
```

## Build ROS 2 Workspace

```bash
make sim-image-build
make sim-up
make sim-build
```

This builds the current ROS 2 packages:

```text
simulation/ros2_ws/src/amr_mock_vehicle
simulation/ros2_ws/src/amr_rmf_adapter
```

## Run Open-RMF Task API Smoke

```bash
make rmf-real-smoke
```

The smoke starts the official `rmf_task_dispatcher`, builds
`amr_rmf_adapter`, publishes a schema-valid `dispatch_task_request`, and runs a
deterministic mock fleet bidder through bid, award, and acknowledgment. It
requires `dispatch_states` to report `DISPATCHED` with the expected fleet and
robot. The mock bidder does not provide route planning or vehicle execution.

## Run Mock Vehicle Node

```bash
make sim-run-mock-vehicle
```

The node subscribes to VDA5050 order JSON and publishes state JSON plus
`geometry_msgs/msg/PoseStamped` pose updates.

## Run Mock Vehicle With Gazebo Pose Bridge

Run the Gazebo world in one terminal:

```bash
make sim-run-gazebo-world
```

Run the ROS 2 mock vehicle and pose bridge in another terminal:

```bash
make sim-run-mock-vehicle-gazebo
```

For bridge-only debugging:

```bash
make sim-run-gazebo-pose-bridge
```

This launches `ros_gz_bridge` for `/world/mvp_simple/set_pose` and the C++
`gazebo_pose_bridge_node`, which maps `/amr/sim_amr_001/pose` into Gazebo model
pose updates for `sim_amr_001`.

## Run Mock Vehicle With MQTT And Gazebo

Start EMQX and the simulation image first:

```bash
make emqx-up
make sim-image-build
make sim-up
```

Then start the Gazebo world and the combined ROS 2 launch:

```bash
make sim-run-gazebo-world
make sim-run-mock-vehicle-mqtt-gazebo
```

The combined launch maps MQTT VDA5050 order/state topics to ROS 2 string topics
for the mock vehicle:

```text
MQTT vda5050/v3/demo/sim-001/order -> ROS /vda5050/v3/demo/sim_001/order
ROS /vda5050/v3/demo/sim_001/state -> MQTT vda5050/v3/demo/sim-001/state
```

The underscore on the ROS side is intentional: VDA5050 serial numbers and MQTT
topics may contain hyphens, while ROS 2 topic names may not.

The project simulation image includes the C++ Paho MQTT runtime. If a custom
image is selected through `SIM_ROS_GAZEBO_IMAGE` and it does not include Paho
MQTT C++ development/runtime packages, the node starts with a clear
unavailable-runtime error.

## Run Gazebo World

```bash
make sim-run-gazebo-world
```

Default world:

```text
/workspace/simulation/gazebo/worlds/mvp_simple.world.sdf
```

## Environment

Defaults are declared in `.env.example`:

```text
SIM_ROS_GAZEBO_BASE_IMAGE=osrf/ros:jazzy-simulation
SIM_ROS_GAZEBO_IMAGE=amr-scheduler-ros2-gazebo:latest
SIM_ROS_DISTRO=jazzy
ROS_DOMAIN_ID=42
RMW_IMPLEMENTATION=rmw_fastrtps_cpp
SIM_GAZEBO_WORLD=/workspace/simulation/gazebo/worlds/mvp_simple.world.sdf
AMR_MQTT_HOST=127.0.0.1
AMR_MQTT_PORT=1884
AMR_MQTT_TOPIC_PREFIX=vda5050/v3
```

The container mounts the repository at `/workspace` and exposes these simulation
resource paths:

```text
GAZEBO_MODEL_PATH=/workspace/simulation/gazebo/models
GZ_SIM_RESOURCE_PATH=/workspace/simulation/gazebo/worlds:/workspace/simulation/gazebo/models
```

## Network

The compose service uses host networking for the first Linux-based PoC. This is
intentional for ROS 2 DDS discovery and Gazebo transport during local
integration. If Docker Desktop support becomes a requirement, add a bridge-mode
override once the real ROS 2 node communication pattern is known.

## Current Scope

This profile currently starts a ROS 2/Gazebo-ready container and keeps it
running for interactive development. The first ROS 2 package skeleton wraps
`Ros2GazeboMockVehicleAdapter`, and the minimal Gazebo world/model are available
under `simulation/gazebo`. The mock vehicle can now drive Gazebo model pose
through the ROS 2/Gazebo set-pose bridge and exchange VDA5050 order/state
payloads through MQTT. The same image now carries the Open-RMF task runtime and
the real dispatcher Task API and bid/award smoke. The next implementation step
is replacing the deterministic bidder with a fleet adapter/task planner that
produces an executable route.
