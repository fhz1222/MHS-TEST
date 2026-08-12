#include <chrono>
#include <memory>
#include <string>

#include "geometry_msgs/msg/pose_stamped.hpp"
#include "rclcpp/rclcpp.hpp"
#include "ros_gz_interfaces/msg/entity.hpp"
#include "ros_gz_interfaces/srv/set_entity_pose.hpp"

namespace {

using SetEntityPose = ros_gz_interfaces::srv::SetEntityPose;

std::string set_pose_service_name(const std::string& world_name) {
  return "/world/" + world_name + "/set_pose";
}

}  // namespace

class GazeboPoseBridgeNode final : public rclcpp::Node {
 public:
  GazeboPoseBridgeNode() : Node("gazebo_pose_bridge") {
    model_name_ = declare_parameter<std::string>("model_name", "sim_amr_001");
    const auto world_name =
        declare_parameter<std::string>("world_name", "mvp_simple");
    const auto pose_topic =
        declare_parameter<std::string>("pose_topic", "/amr/sim_amr_001/pose");
    const auto set_pose_service = declare_parameter<std::string>(
        "set_pose_service", set_pose_service_name(world_name));
    z_offset_ = declare_parameter<double>("z_offset", 0.22);

    set_pose_client_ = create_client<SetEntityPose>(set_pose_service);
    pose_subscriber_ = create_subscription<geometry_msgs::msg::PoseStamped>(
        pose_topic, rclcpp::QoS(10),
        [this](const geometry_msgs::msg::PoseStamped::SharedPtr message) {
          handle_pose(message);
        });

    RCLCPP_INFO(get_logger(),
                "gazebo pose bridge ready: model_name=%s pose_topic=%s "
                "set_pose_service=%s",
                model_name_.c_str(), pose_topic.c_str(),
                set_pose_service.c_str());
  }

 private:
  void handle_pose(const geometry_msgs::msg::PoseStamped::SharedPtr& message) {
    if (!set_pose_client_->service_is_ready()) {
      warn_service_unavailable();
      return;
    }

    auto request = std::make_shared<SetEntityPose::Request>();
    request->entity.name = model_name_;
    request->entity.type = ros_gz_interfaces::msg::Entity::MODEL;
    request->pose = message->pose;
    request->pose.position.z += z_offset_;

    set_pose_client_->async_send_request(
        request,
        [this](rclcpp::Client<SetEntityPose>::SharedFuture future) {
          const auto response = future.get();
          if (!response->success) {
            RCLCPP_WARN(get_logger(),
                        "Gazebo set_pose returned success=false for model %s",
                        model_name_.c_str());
          }
        });
  }

  void warn_service_unavailable() {
    const auto now = std::chrono::steady_clock::now();
    if (last_service_warn_.time_since_epoch().count() != 0 &&
        now - last_service_warn_ < std::chrono::seconds(5)) {
      return;
    }
    last_service_warn_ = now;
    RCLCPP_WARN(get_logger(),
                "Gazebo set_pose service is not ready for model %s",
                model_name_.c_str());
  }

  std::string model_name_;
  double z_offset_{0.22};
  rclcpp::Client<SetEntityPose>::SharedPtr set_pose_client_;
  rclcpp::Subscription<geometry_msgs::msg::PoseStamped>::SharedPtr
      pose_subscriber_;
  std::chrono::steady_clock::time_point last_service_warn_{};
};

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<GazeboPoseBridgeNode>());
  rclcpp::shutdown();
  return 0;
}
