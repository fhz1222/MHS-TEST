#pragma once

#include <optional>
#include <string>

#include "amr/domain.hpp"
#include "amr/mock_vehicle_runtime.hpp"
#include "amr/mqtt_session.hpp"

namespace amr {

struct SimulatedVehiclePose {
  std::string frame_id{"map"};
  double x{};
  double y{};
  double yaw{};
};

struct Ros2GazeboMockVehicleConfig {
  std::string vehicle_id{"sim_amr_001"};
  std::string manufacturer{"demo"};
  std::string serial_number{"sim-001"};
  std::string ros_namespace{"/amr/sim_amr_001"};
  std::string map_frame{"map"};
  std::string gazebo_model_name{"sim_amr_001"};
  std::string vda_topic_prefix{"vda5050/v3"};
  int mqtt_qos{1};
};

struct Ros2GazeboMockVehicleTick {
  VdaState state;
  SimulatedVehiclePose pose;
  MqttMessage vda_state_message;
  std::string ros_pose_topic;
  std::string ros_pose_payload;
  std::string gazebo_model_name;
  bool completed{false};
  bool canceled{false};
};

std::string build_ros2_pose_json(
    const Ros2GazeboMockVehicleConfig& config,
    const SimulatedVehiclePose& pose,
    const std::string& node_id);

class Ros2GazeboMockVehicleAdapter {
 public:
  explicit Ros2GazeboMockVehicleAdapter(Ros2GazeboMockVehicleConfig config);

  bool accept_order_json(const std::string& payload);

  bool accept_instant_actions_json(const std::string& payload);

  std::optional<Ros2GazeboMockVehicleTick> tick();

  const Ros2GazeboMockVehicleConfig& config() const;

 private:
  std::optional<MockVehicleNode> node_for_state(const VdaState& state) const;

  Ros2GazeboMockVehicleConfig config_;
  MockVehicleRuntime runtime_;
  std::optional<MockVehicleOrder> active_order_;
};

}  // namespace amr
