#include "amr/ros2_gazebo_mock_vehicle_adapter.hpp"

#include <sstream>
#include <stdexcept>
#include <utility>

#include "amr/json.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"

namespace amr {

namespace {

std::string normalize_ros_namespace(std::string value) {
  if (value.empty()) {
    return "/";
  }
  if (value.front() != '/') {
    value.insert(value.begin(), '/');
  }
  while (value.size() > 1 && value.back() == '/') {
    value.pop_back();
  }
  return value;
}

std::string pose_topic(const std::string& ros_namespace) {
  const auto normalized = normalize_ros_namespace(ros_namespace);
  if (normalized == "/") {
    return "/pose";
  }
  return normalized + "/pose";
}

}  // namespace

std::string build_ros2_pose_json(
    const Ros2GazeboMockVehicleConfig& config,
    const SimulatedVehiclePose& pose,
    const std::string& node_id) {
  std::ostringstream out;
  out << "{"
      << "\"vehicleId\":" << quote(config.vehicle_id) << ","
      << "\"gazeboModel\":" << quote(config.gazebo_model_name) << ","
      << "\"frameId\":" << quote(pose.frame_id) << ","
      << "\"nodeId\":" << quote(node_id) << ","
      << "\"pose\":{"
      << "\"x\":" << pose.x << ","
      << "\"y\":" << pose.y << ","
      << "\"yaw\":" << pose.yaw
      << "}"
      << "}";
  return out.str();
}

Ros2GazeboMockVehicleAdapter::Ros2GazeboMockVehicleAdapter(
    Ros2GazeboMockVehicleConfig config)
    : config_(std::move(config)),
      runtime_(config_.manufacturer, config_.serial_number) {
  if (config_.manufacturer.empty()) {
    throw std::invalid_argument("manufacturer is required");
  }
  if (config_.serial_number.empty()) {
    throw std::invalid_argument("serial_number is required");
  }
  if (config_.vehicle_id.empty()) {
    throw std::invalid_argument("vehicle_id is required");
  }
  if (config_.gazebo_model_name.empty()) {
    config_.gazebo_model_name = config_.vehicle_id;
  }
  if (config_.map_frame.empty()) {
    config_.map_frame = "map";
  }
  config_.ros_namespace = normalize_ros_namespace(config_.ros_namespace);
}

bool Ros2GazeboMockVehicleAdapter::accept_order_json(
    const std::string& payload) {
  const auto parsed = parse_mock_vehicle_order_json(payload);
  if (!parsed || parsed->manufacturer != config_.manufacturer ||
      parsed->serial_number != config_.serial_number) {
    return false;
  }
  if (!runtime_.accept_order_json(payload)) {
    return false;
  }

  active_order_ = *parsed;
  return true;
}

bool Ros2GazeboMockVehicleAdapter::accept_instant_actions_json(
    const std::string& payload) {
  return runtime_.accept_instant_actions_json(payload);
}

std::optional<Ros2GazeboMockVehicleTick> Ros2GazeboMockVehicleAdapter::tick() {
  const auto state = runtime_.advance();
  if (!state) {
    return std::nullopt;
  }

  SimulatedVehiclePose pose;
  pose.frame_id = config_.map_frame;
  if (const auto node = node_for_state(*state)) {
    pose.x = node->x;
    pose.y = node->y;
    pose.yaw = node->theta;
  }

  Ros2GazeboMockVehicleTick output;
  output.state = *state;
  output.pose = pose;
  output.vda_state_message = MqttMessage{
      vda_state_topic(config_.manufacturer, config_.serial_number,
                      config_.vda_topic_prefix),
      build_vda5050_state_json(*state),
      config_.mqtt_qos,
      false,
  };
  output.ros_pose_topic = pose_topic(config_.ros_namespace);
  output.ros_pose_payload = build_ros2_pose_json(config_, pose,
                                                 state->last_node_id);
  output.gazebo_model_name = config_.gazebo_model_name;
  output.completed = runtime_.is_completed();
  output.canceled = runtime_.is_canceled();
  return output;
}

const Ros2GazeboMockVehicleConfig& Ros2GazeboMockVehicleAdapter::config()
    const {
  return config_;
}

std::optional<MockVehicleNode> Ros2GazeboMockVehicleAdapter::node_for_state(
    const VdaState& state) const {
  if (!active_order_) {
    return std::nullopt;
  }

  for (const auto& node : active_order_->nodes) {
    if (node.node_id == state.last_node_id &&
        node.sequence_id == state.last_node_sequence_id) {
      return node;
    }
  }
  return std::nullopt;
}

}  // namespace amr
