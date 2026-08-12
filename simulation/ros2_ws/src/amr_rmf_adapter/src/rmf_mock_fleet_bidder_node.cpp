#include <chrono>
#include <memory>
#include <string>

#include <rclcpp/rclcpp.hpp>
#include <rmf_task_msgs/msg/bid_notice.hpp>
#include <rmf_task_msgs/msg/bid_response.hpp>
#include <rmf_task_msgs/msg/dispatch_ack.hpp>
#include <rmf_task_msgs/msg/dispatch_command.hpp>

namespace {

class RmfMockFleetBidderNode final : public rclcpp::Node {
 public:
  RmfMockFleetBidderNode()
      : rclcpp::Node("mhs_rmf_mock_fleet_bidder") {
    fleet_name_ = declare_parameter<std::string>("fleet_name", "sim_fleet");
    robot_name_ =
        declare_parameter<std::string>("robot_name", "sim_amr_001");
    bid_cost_ = declare_parameter<double>("bid_cost", 10.0);
    finish_after_seconds_ =
        declare_parameter<double>("finish_after_seconds", 60.0);

    auto bid_qos = rclcpp::ServicesQoS().reliable();
    bid_response_publisher_ =
        create_publisher<rmf_task_msgs::msg::BidResponse>(
            "rmf_task/bid_response", bid_qos);
    bid_notice_subscription_ =
        create_subscription<rmf_task_msgs::msg::BidNotice>(
            "rmf_task/bid_notice", bid_qos,
            [this](const rmf_task_msgs::msg::BidNotice::SharedPtr notice) {
              handle_bid_notice(*notice);
            });

    auto dispatch_qos =
        rclcpp::ServicesQoS().keep_last(20).reliable().transient_local();
    dispatch_ack_publisher_ =
        create_publisher<rmf_task_msgs::msg::DispatchAck>(
            "rmf_task/dispatch_ack", dispatch_qos);
    dispatch_command_subscription_ =
        create_subscription<rmf_task_msgs::msg::DispatchCommand>(
            "rmf_task/dispatch_request", dispatch_qos,
            [this](
                const rmf_task_msgs::msg::DispatchCommand::SharedPtr command) {
              handle_dispatch_command(*command);
            });
  }

 private:
  void handle_bid_notice(const rmf_task_msgs::msg::BidNotice& notice) {
    if (notice.request.find("\"category\":\"compose\"") ==
            std::string::npos ||
        notice.request.find("\"category\":\"mhs_pickup_dropoff\"") ==
            std::string::npos) {
      RCLCPP_INFO(get_logger(), "Ignoring unsupported RMF task %s",
                  notice.task_id.c_str());
      return;
    }

    const auto fleet_filter =
        "\"fleet_name\":\"" + fleet_name_ + "\"";
    if (notice.request.find("\"fleet_name\":") != std::string::npos &&
        notice.request.find(fleet_filter) == std::string::npos) {
      RCLCPP_INFO(get_logger(), "Ignoring RMF task %s for another fleet",
                  notice.task_id.c_str());
      return;
    }

    rmf_task_msgs::msg::BidResponse response;
    response.task_id = notice.task_id;
    response.has_proposal = true;
    response.proposal.fleet_name = fleet_name_;
    response.proposal.expected_robot_name = robot_name_;
    response.proposal.prev_cost = 0.0;
    response.proposal.new_cost = bid_cost_;
    const auto finish_time =
        now() + rclcpp::Duration::from_seconds(finish_after_seconds_);
    response.proposal.finish_time = finish_time;
    bid_response_publisher_->publish(response);
    RCLCPP_INFO(get_logger(), "Bid for RMF task %s as %s/%s",
                notice.task_id.c_str(), fleet_name_.c_str(),
                robot_name_.c_str());
  }

  void handle_dispatch_command(
      const rmf_task_msgs::msg::DispatchCommand& command) {
    if (command.fleet_name != fleet_name_) {
      return;
    }

    rmf_task_msgs::msg::DispatchAck ack;
    ack.dispatch_id = command.dispatch_id;
    ack.success = true;
    dispatch_ack_publisher_->publish(ack);
    RCLCPP_INFO(get_logger(), "Acknowledged RMF dispatch %lu for task %s",
                command.dispatch_id, command.task_id.c_str());
  }

  std::string fleet_name_;
  std::string robot_name_;
  double bid_cost_{};
  double finish_after_seconds_{};
  rclcpp::Publisher<rmf_task_msgs::msg::BidResponse>::SharedPtr
      bid_response_publisher_;
  rclcpp::Subscription<rmf_task_msgs::msg::BidNotice>::SharedPtr
      bid_notice_subscription_;
  rclcpp::Publisher<rmf_task_msgs::msg::DispatchAck>::SharedPtr
      dispatch_ack_publisher_;
  rclcpp::Subscription<rmf_task_msgs::msg::DispatchCommand>::SharedPtr
      dispatch_command_subscription_;
};

}  // namespace

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<RmfMockFleetBidderNode>());
  rclcpp::shutdown();
  return 0;
}
