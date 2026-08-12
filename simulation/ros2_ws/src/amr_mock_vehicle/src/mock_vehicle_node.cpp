#include <chrono>
#include <cctype>
#include <cmath>
#include <memory>
#include <string>

#include "amr/ros2_gazebo_mock_vehicle_adapter.hpp"
#include "geometry_msgs/msg/pose_stamped.hpp"
#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/string.hpp"

namespace {

using namespace std::chrono_literals;

geometry_msgs::msg::PoseStamped to_pose_stamped(
    const amr::Ros2GazeboMockVehicleTick& tick,
    const rclcpp::Time& stamp) {
  geometry_msgs::msg::PoseStamped pose;
  pose.header.stamp = stamp;
  pose.header.frame_id = tick.pose.frame_id;
  pose.pose.position.x = tick.pose.x;
  pose.pose.position.y = tick.pose.y;
  pose.pose.position.z = 0.0;
  pose.pose.orientation.x = 0.0;
  pose.pose.orientation.y = 0.0;
  pose.pose.orientation.z = std::sin(tick.pose.yaw * 0.5);
  pose.pose.orientation.w = std::cos(tick.pose.yaw * 0.5);
  return pose;
}

std::string topic_prefix_without_leading_slash(std::string value) {
  while (!value.empty() && value.front() == '/') {
    value.erase(value.begin());
  }
  while (!value.empty() && value.back() == '/') {
    value.pop_back();
  }
  return value;
}

std::string ros_topic_component(std::string value) {
  for (auto& character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (!std::isalnum(byte) && character != '_') {
      character = '_';
    }
  }
  return value;
}

std::string vehicle_topic(const std::string& prefix,
                          const std::string& manufacturer,
                          const std::string& serial_number,
                          const std::string& channel) {
  return "/" + topic_prefix_without_leading_slash(prefix) + "/" +
         ros_topic_component(manufacturer) + "/" +
         ros_topic_component(serial_number) + "/" + channel;
}

}  // namespace

class AmrMockVehicleNode final : public rclcpp::Node {
 public:
  AmrMockVehicleNode() : Node("amr_mock_vehicle") {
    const auto vehicle_id =
        declare_parameter<std::string>("vehicle_id", "sim_amr_001");
    const auto manufacturer =
        declare_parameter<std::string>("manufacturer", "demo");
    const auto serial_number =
        declare_parameter<std::string>("serial_number", "sim-001");
    const auto map_frame = declare_parameter<std::string>("map_frame", "map");
    const auto gazebo_model_name =
        declare_parameter<std::string>("gazebo_model_name", vehicle_id);
    const auto topic_prefix =
        declare_parameter<std::string>("vda_topic_prefix", "vda5050/v3");
    const auto mqtt_qos = declare_parameter<int>("mqtt_qos", 1);
    const auto tick_period_ms =
        declare_parameter<int>("tick_period_ms", 1000);

    amr::Ros2GazeboMockVehicleConfig config;
    config.vehicle_id = vehicle_id;
    config.manufacturer = manufacturer;
    config.serial_number = serial_number;
    config.ros_namespace = get_namespace();
    config.map_frame = map_frame;
    config.gazebo_model_name = gazebo_model_name;
    config.vda_topic_prefix = topic_prefix;
    config.mqtt_qos = mqtt_qos;
    adapter_ = std::make_unique<amr::Ros2GazeboMockVehicleAdapter>(config);

    const auto order_topic =
        declare_parameter<std::string>(
            "order_topic",
            vehicle_topic(topic_prefix, manufacturer, serial_number, "order"));
    const auto instant_actions_topic = declare_parameter<std::string>(
        "instant_actions_topic",
        vehicle_topic(topic_prefix, manufacturer, serial_number,
                      "instantActions"));
    const auto state_topic =
        declare_parameter<std::string>(
            "state_topic",
            vehicle_topic(topic_prefix, manufacturer, serial_number, "state"));
    const auto pose_topic =
        declare_parameter<std::string>("pose_topic", "pose");

    order_subscriber_ = create_subscription<std_msgs::msg::String>(
        order_topic, rclcpp::QoS(10),
        [this](const std_msgs::msg::String::SharedPtr message) {
          handle_order(message->data);
        });
    instant_actions_subscriber_ =
        create_subscription<std_msgs::msg::String>(
            instant_actions_topic, rclcpp::QoS(10),
            [this](const std_msgs::msg::String::SharedPtr message) {
              handle_instant_actions(message->data);
            });
    state_publisher_ =
        create_publisher<std_msgs::msg::String>(state_topic, rclcpp::QoS(10));
    pose_publisher_ =
        create_publisher<geometry_msgs::msg::PoseStamped>(pose_topic,
                                                          rclcpp::QoS(10));
    tick_timer_ = create_wall_timer(
        std::chrono::milliseconds(tick_period_ms),
        [this]() { publish_next_tick(); });

    RCLCPP_INFO(get_logger(),
                "mock vehicle ready: vehicle_id=%s order_topic=%s "
                "instant_actions_topic=%s state_topic=%s pose_topic=%s",
                vehicle_id.c_str(), order_topic.c_str(),
                instant_actions_topic.c_str(), state_topic.c_str(),
                pose_topic.c_str());
  }

 private:
  void handle_order(const std::string& payload) {
    if (!adapter_->accept_order_json(payload)) {
      RCLCPP_WARN(get_logger(), "rejected VDA5050 order payload");
      return;
    }
    active_ = true;
    RCLCPP_INFO(get_logger(), "accepted VDA5050 order payload");
  }

  void handle_instant_actions(const std::string& payload) {
    if (!adapter_->accept_instant_actions_json(payload)) {
      RCLCPP_WARN(get_logger(),
                  "rejected VDA5050 instantActions payload");
      return;
    }
    // A fragment may already be locally complete while Kernel is waiting to
    // release the next update. Reactivate the timer so every durable control
    // action still emits its FINISHED acknowledgement.
    active_ = true;
    RCLCPP_INFO(get_logger(),
                "accepted VDA5050 control instant action");
  }

  void publish_next_tick() {
    if (!active_) {
      return;
    }

    const auto tick = adapter_->tick();
    if (!tick) {
      active_ = false;
      return;
    }

    std_msgs::msg::String state_message;
    state_message.data = tick->vda_state_message.payload;
    state_publisher_->publish(state_message);
    pose_publisher_->publish(to_pose_stamped(*tick, now()));

    if (tick->completed) {
      active_ = false;
      if (tick->canceled) {
        RCLCPP_INFO(get_logger(),
                    "acknowledged VDA5050 cancelOrder with FINISHED and "
                    "stopped mock vehicle order");
      } else {
        RCLCPP_INFO(get_logger(), "completed mock vehicle order");
      }
    }
  }

  std::unique_ptr<amr::Ros2GazeboMockVehicleAdapter> adapter_;
  rclcpp::Subscription<std_msgs::msg::String>::SharedPtr order_subscriber_;
  rclcpp::Subscription<std_msgs::msg::String>::SharedPtr
      instant_actions_subscriber_;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr state_publisher_;
  rclcpp::Publisher<geometry_msgs::msg::PoseStamped>::SharedPtr pose_publisher_;
  rclcpp::TimerBase::SharedPtr tick_timer_;
  bool active_{false};
};

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<AmrMockVehicleNode>());
  rclcpp::shutdown();
  return 0;
}
