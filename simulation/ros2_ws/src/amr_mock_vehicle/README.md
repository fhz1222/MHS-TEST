# AMR Mock Vehicle ROS 2 Package

This package wraps the C++ `Ros2GazeboMockVehicleAdapter` as a ROS 2 node.

Current scope:

- Bridge MQTT VDA5050 order/state topics to ROS 2 string topics.
- Subscribe to VDA5050 order JSON on a ROS 2 string topic.
- Step through the route with the shared C++ mock vehicle adapter.
- Publish VDA5050 state JSON on a ROS 2 string topic.
- Publish `geometry_msgs/msg/PoseStamped` for Gazebo/RViz integration.
- Bridge `PoseStamped` updates into Gazebo model pose updates through
  `ros_gz_interfaces/srv/SetEntityPose`.

The package is intentionally thin. The order/state semantics remain in the C++
core under `cpp/`.

## Build In Docker

```bash
make sim-image-build
make sim-up
make sim-build
```

The project simulation image preinstalls ROS dependencies such as
`ros_gz_interfaces`, `ros_gz_bridge`, and Paho MQTT C++.

## Run Mock Vehicle Only

```bash
make sim-run-mock-vehicle
```

## Run With Gazebo Pose Bridge

Start the Gazebo world in one terminal:

```bash
make sim-run-gazebo-world
```

Start the mock vehicle and pose bridge in another terminal:

```bash
make sim-run-mock-vehicle-gazebo
```

Run only the Gazebo pose bridge:

```bash
make sim-run-gazebo-pose-bridge
```

The combined launch starts:

- `ros_gz_bridge parameter_bridge` for `/world/mvp_simple/set_pose`
- `amr_mock_vehicle_node`
- `gazebo_pose_bridge_node`

## Run With MQTT And Gazebo

Start EMQX and the simulation container:

```bash
make emqx-up
make sim-image-build
make sim-up
make sim-build
```

Start Gazebo in one terminal:

```bash
make sim-run-gazebo-world
```

Start the MQTT bridge, mock vehicle, and pose bridge in another terminal:

```bash
make sim-run-mock-vehicle-mqtt-gazebo
```

Start the two-vehicle MQTT + Gazebo fleet launch:

```bash
make sim-run-mock-fleet-mqtt-gazebo
```

Run only the MQTT bridge:

```bash
make sim-run-vda-mqtt-bridge
```

The MQTT bridge maps:

| MQTT topic | ROS 2 topic |
| --- | --- |
| `vda5050/v3/demo/sim-001/order` | `/vda5050/v3/demo/sim_001/order` |
| `vda5050/v3/demo/sim-001/state` | `/vda5050/v3/demo/sim_001/state` |
| `vda5050/v3/demo/sim-002/order` | `/vda5050/v3/demo/sim_002/order` |
| `vda5050/v3/demo/sim-002/state` | `/vda5050/v3/demo/sim_002/state` |

Equivalent command inside the simulation container:

```bash
cd /workspace/simulation/ros2_ws
source /opt/ros/${ROS_DISTRO}/setup.bash
colcon build --packages-select amr_mock_vehicle
source install/setup.bash
ros2 launch amr_mock_vehicle mock_vehicle_mqtt_gazebo.launch.xml
```

## Default Topics

```text
Order JSON: /vda5050/v3/demo/sim_001/order
State JSON: /vda5050/v3/demo/sim_001/state
Pose:       /amr/sim_amr_001/pose
Gazebo set pose service: /world/mvp_simple/set_pose
MQTT order: vda5050/v3/demo/sim-001/order
MQTT state: vda5050/v3/demo/sim-001/state
```

Second vehicle defaults:

```text
Order JSON: /vda5050/v3/demo/sim_002/order
State JSON: /vda5050/v3/demo/sim_002/state
Pose:       /amr/sim_amr_002/pose
MQTT order: vda5050/v3/demo/sim-002/order
MQTT state: vda5050/v3/demo/sim-002/state
```
