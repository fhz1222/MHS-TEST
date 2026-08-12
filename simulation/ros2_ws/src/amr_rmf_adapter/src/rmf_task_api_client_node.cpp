#include <chrono>
#include <cctype>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <rclcpp/rclcpp.hpp>
#include <rmf_task_msgs/msg/api_request.hpp>
#include <rmf_task_msgs/msg/api_response.hpp>
#include <rmf_task_msgs/msg/dispatch_state.hpp>
#include <rmf_task_msgs/msg/dispatch_states.hpp>
#include <std_msgs/msg/string.hpp>

#include "amr/http_client.hpp"
#include "amr/json.hpp"
#include "amr/rmf_bridge.hpp"

namespace {

std::optional<std::size_t> json_field_start(const std::string& payload,
                                            const std::string& key) {
  const auto token = amr::quote(key);
  const auto key_start = payload.find(token);
  if (key_start == std::string::npos) {
    return std::nullopt;
  }
  const auto colon = payload.find(':', key_start + token.size());
  if (colon == std::string::npos) {
    return std::nullopt;
  }
  auto value_start = colon + 1;
  while (value_start < payload.size() &&
         std::isspace(static_cast<unsigned char>(payload[value_start]))) {
    ++value_start;
  }
  return value_start;
}

std::optional<std::size_t> json_top_level_field_start(
    const std::string& payload, const std::string& key) {
  int depth = 0;
  for (std::size_t index = 0; index < payload.size(); ++index) {
    const char ch = payload[index];
    if (ch == '{' || ch == '[') {
      ++depth;
      continue;
    }
    if (ch == '}' || ch == ']') {
      --depth;
      continue;
    }
    if (ch != '"') {
      continue;
    }

    const auto text_start = index + 1;
    bool escaped = false;
    for (++index; index < payload.size(); ++index) {
      if (escaped) {
        escaped = false;
      } else if (payload[index] == '\\') {
        escaped = true;
      } else if (payload[index] == '"') {
        break;
      }
    }
    if (index >= payload.size() || depth != 1 ||
        payload.substr(text_start, index - text_start) != key) {
      continue;
    }

    auto colon = index + 1;
    while (colon < payload.size() &&
           std::isspace(static_cast<unsigned char>(payload[colon]))) {
      ++colon;
    }
    if (colon >= payload.size() || payload[colon] != ':') {
      continue;
    }
    auto value_start = colon + 1;
    while (value_start < payload.size() &&
           std::isspace(static_cast<unsigned char>(payload[value_start]))) {
      ++value_start;
    }
    return value_start;
  }
  return std::nullopt;
}

std::optional<std::string> json_string_field(const std::string& payload,
                                             const std::string& key) {
  const auto start = json_field_start(payload, key);
  if (!start || *start >= payload.size() || payload[*start] != '"') {
    return std::nullopt;
  }
  std::string value;
  bool escaped = false;
  for (auto index = *start + 1; index < payload.size(); ++index) {
    const char ch = payload[index];
    if (escaped) {
      switch (ch) {
        case 'n':
          value.push_back('\n');
          break;
        case 'r':
          value.push_back('\r');
          break;
        case 't':
          value.push_back('\t');
          break;
        default:
          value.push_back(ch);
          break;
      }
      escaped = false;
    } else if (ch == '\\') {
      escaped = true;
    } else if (ch == '"') {
      return value;
    } else {
      value.push_back(ch);
    }
  }
  return std::nullopt;
}

std::optional<std::string> json_object_field(const std::string& payload,
                                             const std::string& key) {
  const auto start = json_top_level_field_start(payload, key);
  if (!start || *start >= payload.size() || payload[*start] != '{') {
    return std::nullopt;
  }
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (auto index = *start; index < payload.size(); ++index) {
    const char ch = payload[index];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }
    if (ch == '"') {
      in_string = true;
    } else if (ch == '{') {
      ++depth;
    } else if (ch == '}') {
      --depth;
      if (depth == 0) {
        return payload.substr(*start, index - *start + 1);
      }
    }
  }
  return std::nullopt;
}

std::optional<int> json_int_field(const std::string& payload,
                                  const std::string& key) {
  const auto start = json_field_start(payload, key);
  if (!start) {
    return std::nullopt;
  }
  auto end = *start;
  while (end < payload.size() &&
         (std::isdigit(static_cast<unsigned char>(payload[end])) ||
          payload[end] == '-')) {
    ++end;
  }
  if (end == *start) {
    return std::nullopt;
  }
  try {
    return std::stoi(payload.substr(*start, end - *start));
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::optional<bool> json_bool_field(const std::string& payload,
                                    const std::string& key) {
  const auto start = json_field_start(payload, key);
  if (!start) {
    return std::nullopt;
  }
  if (payload.compare(*start, 4, "true") == 0) {
    return true;
  }
  if (payload.compare(*start, 5, "false") == 0) {
    return false;
  }
  return std::nullopt;
}

std::string dispatch_status_name(const std::optional<std::int8_t> status) {
  if (!status) {
    return "uninitialized";
  }
  using DispatchState = rmf_task_msgs::msg::DispatchState;
  switch (*status) {
    case DispatchState::STATUS_QUEUED:
      return "queued";
    case DispatchState::STATUS_SELECTED:
      return "selected";
    case DispatchState::STATUS_DISPATCHED:
      return "dispatched";
    case DispatchState::STATUS_FAILED_TO_ASSIGN:
      return "failed_to_assign";
    case DispatchState::STATUS_CANCELED_IN_FLIGHT:
      return "canceled_in_flight";
    default:
      return "uninitialized";
  }
}

class RmfTaskApiClientNode final : public rclcpp::Node {
 public:
  RmfTaskApiClientNode() : rclcpp::Node("mhs_rmf_task_api_client") {
    request_id_ = declare_parameter<std::string>("request_id", "rmf_req_smoke");
    order_id_ = declare_parameter<std::string>("order_id", "to_rmf_smoke");
    pickup_ = declare_parameter<std::string>("pickup", "PICK-01");
    dropoff_ = declare_parameter<std::string>("dropoff", "DROP-01");
    requester_ = declare_parameter<std::string>("requester", "mhs-kernel");
    fleet_name_ = declare_parameter<std::string>("fleet_name", "");
    priority_ = declare_parameter<int>("priority", 80);
    wait_for_dispatch_ = declare_parameter<bool>("wait_for_dispatch", false);
    wait_for_route_ = declare_parameter<bool>("wait_for_route", false);
    wait_for_execution_ =
        declare_parameter<bool>("wait_for_execution", false);
    kernel_closed_loop_ =
        declare_parameter<bool>("kernel_closed_loop", false);
    wait_for_kernel_ = declare_parameter<bool>("wait_for_kernel", false);
    const auto kernel_base_url = declare_parameter<std::string>(
        "kernel_base_url", "http://127.0.0.1:8080");
    const auto kernel_http_timeout_ms =
        declare_parameter<int>("kernel_http_timeout_ms", 3000);
    cancel_retry_period_ms_ =
        declare_parameter<int>("cancel_retry_period_ms", 1000);
    if (cancel_retry_period_ms_ < 100 || cancel_retry_period_ms_ > 60000) {
      throw std::invalid_argument(
          "cancel_retry_period_ms must be between 100 and 60000");
    }

    if (kernel_closed_loop_) {
      kernel_http_.emplace(kernel_base_url, kernel_http_timeout_ms);
      begin_kernel_dispatch();
    }
    cancel_request_id_ = request_id_ + ":cancel";

    auto qos = rclcpp::QoS(rclcpp::KeepLast(10));
    qos.reliable().transient_local();
    publisher_ = create_publisher<rmf_task_msgs::msg::ApiRequest>(
        "task_api_requests", qos);
    subscription_ = create_subscription<rmf_task_msgs::msg::ApiResponse>(
        "task_api_responses", qos,
        [this](const rmf_task_msgs::msg::ApiResponse::SharedPtr response) {
          if (response->type !=
              rmf_task_msgs::msg::ApiResponse::TYPE_RESPONDING) {
            return;
          }
          if (response->request_id == cancel_request_id_) {
            const auto success =
                json_bool_field(response->json_msg, "success");
            if (!success) {
              RCLCPP_WARN(get_logger(),
                          "Ignoring malformed RMF cancel response %s: %s",
                          cancel_request_id_.c_str(),
                          response->json_msg.c_str());
              return;
            }
            rmf_cancel_response_received_ = true;
            rmf_cancel_acknowledged_ = *success;
            rmf_cancel_failed_ = !rmf_cancel_acknowledged_;
            if (rmf_cancel_acknowledged_) {
              RCLCPP_INFO(get_logger(),
                          "RMF acknowledged stable cancel request %s for task "
                          "%s",
                          cancel_request_id_.c_str(), task_id_.c_str());
            } else {
              RCLCPP_ERROR(get_logger(),
                           "RMF rejected stable cancel request %s for task %s: "
                           "%s",
                           cancel_request_id_.c_str(), task_id_.c_str(),
                           response->json_msg.c_str());
            }
            return;
          }
          if (response->request_id != request_id_) {
            return;
          }
          response_json_ = response->json_msg;
          task_id_ = json_string_field(*response_json_, "id").value_or("");
          api_status_ =
              json_string_field(*response_json_, "status").value_or("");
          for (const auto& state : pending_dispatch_states_) {
            update_dispatch_state(state);
          }
          pending_dispatch_states_.clear();
          refresh_kernel_snapshot();
        });

    auto dispatch_qos = rclcpp::ServicesQoS().reliable();
    dispatch_states_subscription_ =
        create_subscription<rmf_task_msgs::msg::DispatchStates>(
            "dispatch_states", dispatch_qos,
            [this](
                const rmf_task_msgs::msg::DispatchStates::SharedPtr states) {
              for (const auto& state : states->active) {
                receive_dispatch_state(state);
              }
              for (const auto& state : states->finished) {
                receive_dispatch_state(state);
              }
            });

    route_subscription_ = create_subscription<std_msgs::msg::String>(
        "mhs/rmf/route_plans",
        rclcpp::QoS(rclcpp::KeepLast(10)).reliable().transient_local(),
        [this](const std_msgs::msg::String::SharedPtr route) {
          const auto route_task_id = json_string_field(route->data, "taskId");
          if (!route_task_id || route_task_id != task_id_) {
            return;
          }
          route_json_ = route->data;
          route_complete_ =
              json_bool_field(route->data, "complete").value_or(false);
          refresh_kernel_snapshot();
        });

    execution_subscription_ = create_subscription<std_msgs::msg::String>(
        "mhs/rmf/execution_events",
        rclcpp::QoS(rclcpp::KeepLast(20)).reliable().transient_local(),
        [this](const std_msgs::msg::String::SharedPtr event) {
          const auto event_task_id = json_string_field(event->data, "taskId");
          if (!event_task_id || event_task_id != task_id_) {
            return;
          }
          ++execution_event_count_;
          // The adapter only emits this event after Kernel has acknowledged
          // the canonical VDA5050 state, so this remains a read-only count of
          // confirmed Kernel state handoffs.
          ++kernel_state_event_count_;
          vda_order_id_ =
              json_string_field(event->data, "vdaOrderId").value_or("");
          last_node_id_ =
              json_string_field(event->data, "lastNodeId").value_or("");
          last_node_sequence_id_ =
              json_int_field(event->data, "lastNodeSequenceId").value_or(-1);
          last_order_update_id_ =
              json_int_field(event->data, "orderUpdateId").value_or(0);
          execution_complete_ =
              json_bool_field(event->data, "complete").value_or(false);
          refresh_kernel_snapshot();
        });

    if (kernel_http_) {
      kernel_poll_timer_ = create_wall_timer(
          std::chrono::milliseconds(100),
          [this]() { refresh_kernel_snapshot(); });
    }
  }

  void publish_request() {
    if (request_json_.empty()) {
      const auto now = std::chrono::system_clock::now().time_since_epoch();
      const auto unix_millis =
          std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
      const auto request = amr::RmfTaskRequest{
          request_id_, order_id_, amr::RmfTaskKind::PickupDropoff,
          pickup_,     dropoff_, priority_,
      };
      request_json_ = amr::build_rmf_dispatch_api_request_json(
          request, unix_millis, requester_, fleet_name_);
    }

    rmf_task_msgs::msg::ApiRequest message;
    message.request_id = request_id_;
    message.json_msg = request_json_;
    publisher_->publish(message);
    RCLCPP_INFO(get_logger(), "Published RMF task request %s",
                request_id_.c_str());
  }

  bool complete() const {
    if (!response_json_) {
      return false;
    }
    if (cancel_flow_started()) {
      if (rmf_cancel_failed_) {
        return true;
      }
      return rmf_cancel_acknowledged_ &&
             (!wait_for_kernel_ || kernel_canceled_);
    }
    if (wait_for_dispatch_) {
      if (!dispatch_status_) {
        return false;
      }
      using DispatchState = rmf_task_msgs::msg::DispatchState;
      if (*dispatch_status_ == DispatchState::STATUS_FAILED_TO_ASSIGN ||
          *dispatch_status_ == DispatchState::STATUS_CANCELED_IN_FLIGHT) {
        return true;
      }
      if (*dispatch_status_ != DispatchState::STATUS_DISPATCHED) {
        return false;
      }
    }
    if (wait_for_route_ && (!route_json_ || !route_complete_)) {
      return false;
    }
    if (wait_for_execution_ && !execution_complete_) {
      return false;
    }
    if (kernel_route_failed_) {
      return true;
    }
    return !wait_for_kernel_ || kernel_complete_;
  }

  bool print_result() const {
    if (!response_json_) {
      return false;
    }
    const bool success =
        json_bool_field(*response_json_, "success").value_or(false);
    const bool awarded = was_awarded_;
    const bool overall_success =
        cancel_flow_started()
            ? success && !task_id_.empty() && api_status_ == "queued" &&
                  (!wait_for_dispatch_ || awarded) &&
                  rmf_cancel_acknowledged_ &&
                  (!wait_for_kernel_ || kernel_canceled_) &&
                  !execution_complete_ && !kernel_route_failed_
            : success && !task_id_.empty() && api_status_ == "queued" &&
                  (!wait_for_dispatch_ || awarded) &&
                  (!wait_for_route_ ||
                   (route_json_.has_value() && route_complete_)) &&
                  (!wait_for_execution_ || execution_complete_) &&
                  (!wait_for_kernel_ || kernel_complete_) &&
                  !kernel_route_failed_;
    std::cout << "{"
              << "\"success\":" << amr::bool_json(overall_success) << ","
              << "\"transport\":\"rmf_task_msgs/ApiRequest\","
              << "\"requestId\":" << amr::quote(request_id_) << ","
              << "\"orderId\":" << amr::quote(order_id_) << ","
              << "\"taskId\":" << amr::quote(task_id_) << ","
              << "\"rmfStatus\":" << amr::quote(api_status_) << ","
              << "\"dispatchStatus\":"
              << amr::quote(dispatch_status_name(dispatch_status_)) << ","
              << "\"awarded\":" << amr::bool_json(awarded) << ","
              << "\"routeComplete\":" << amr::bool_json(route_complete_)
              << ","
              << "\"executionComplete\":"
              << amr::bool_json(execution_complete_) << ","
              << "\"executionEventCount\":" << execution_event_count_
              << ","
              << "\"vdaOrderId\":" << amr::quote(vda_order_id_) << ","
              << "\"lastOrderUpdateId\":" << last_order_update_id_ << ","
              << "\"lastNodeId\":" << amr::quote(last_node_id_) << ","
              << "\"lastNodeSequenceId\":" << last_node_sequence_id_ << ","
              << "\"kernelClosedLoop\":"
              << amr::bool_json(kernel_closed_loop_) << ","
              << "\"kernelTransport\":"
              << amr::quote(kernel_http_ ? "http" : "") << ","
              << "\"kernelDispatchHttpStatus\":"
              << kernel_dispatch_http_status_ << ","
              << "\"kernelSnapshotHttpStatus\":"
              << kernel_snapshot_http_status_ << ","
              << "\"kernelSubmissionHttpStatus\":0,"
              << "\"kernelRoutePersisted\":"
              << amr::bool_json(kernel_route_applied_) << ","
              << "\"kernelRouteFailed\":"
              << amr::bool_json(kernel_route_failed_) << ","
              << "\"kernelComplete\":" << amr::bool_json(kernel_complete_)
              << ","
              << "\"cancelRequested\":"
              << amr::bool_json(kernel_cancel_requested_) << ","
              << "\"cancelRequestId\":" << amr::quote(cancel_request_id_)
              << ","
              << "\"cancelRequestPublishCount\":"
              << cancel_request_publish_count_ << ","
              << "\"rmfCancelResponseReceived\":"
              << amr::bool_json(rmf_cancel_response_received_) << ","
              << "\"rmfCancelAcknowledged\":"
              << amr::bool_json(rmf_cancel_acknowledged_) << ","
              << "\"kernelCanceled\":" << amr::bool_json(kernel_canceled_)
              << ","
              << "\"kernelStatus\":" << amr::quote(kernel_status_) << ","
              << "\"kernelStateEventCount\":" << kernel_state_event_count_
              << ","
              << "\"kernelRmfTaskId\":" << amr::quote(kernel_rmf_task_id_)
              << ","
              << "\"kernelRmfPlanId\":" << amr::quote(kernel_rmf_plan_id_)
              << ","
              << "\"kernelVdaOrderId\":"
              << amr::quote(kernel_vda_order_id_) << ","
              << "\"kernelOutboxTarget\":"
              << amr::quote(kernel_outbox_target_) << ","
              << "\"kernelOutboxMessageId\":"
              << amr::quote(kernel_outbox_message_id_) << ","
              << "\"kernelDeliveryPhase\":"
              << amr::quote(kernel_delivery_phase_) << ","
              << "\"kernelOutboxExists\":"
              << amr::bool_json(kernel_outbox_exists_) << ","
              << "\"fleetId\":" << amr::quote(assigned_fleet_) << ","
              << "\"robotId\":" << amr::quote(assigned_robot_) << ","
              << "\"routePlan\":"
              << (route_json_.has_value() ? *route_json_ : "null") << ","
              << "\"request\":" << request_json_ << ","
              << "\"response\":" << *response_json_ << "}" << std::endl;
    return overall_success;
  }

 private:
  void begin_kernel_dispatch() {
    const auto response = kernel_http_->post_json(
        "/internal/v1/rmf/transport-orders/" + order_id_ + "/dispatch",
        "{\"requester\":" + amr::quote(requester_) +
            ",\"fleetName\":" + amr::quote(fleet_name_) + "}");
    kernel_dispatch_http_status_ = response.status;
    if (response.status != 202) {
      throw std::runtime_error("Kernel RMF dispatch returned HTTP " +
                               std::to_string(response.status) + ": " +
                               response.body);
    }
    const auto data = json_object_field(response.body, "data");
    const auto request = data ? json_object_field(*data, "request")
                              : std::nullopt;
    const auto api_request = data ? json_object_field(*data, "apiRequest")
                                  : std::nullopt;
    const auto kernel_request_id =
        request ? json_string_field(*request, "requestId") : std::nullopt;
    const auto kernel_order_id =
        request ? json_string_field(*request, "orderId") : std::nullopt;
    if (!kernel_request_id || !kernel_order_id ||
        *kernel_order_id != order_id_ || !api_request) {
      throw std::runtime_error("Kernel returned an invalid RMF dispatch body");
    }
    request_id_ = *kernel_request_id;
    request_json_ = *api_request;
  }

  void receive_dispatch_state(const rmf_task_msgs::msg::DispatchState& state) {
    if (task_id_.empty()) {
      pending_dispatch_states_.push_back(state);
      return;
    }
    update_dispatch_state(state);
  }

  void update_dispatch_state(const rmf_task_msgs::msg::DispatchState& state) {
    if (state.task_id != task_id_) {
      return;
    }
    dispatch_status_ = state.status;
    if (state.assignment.is_assigned) {
      assigned_fleet_ = state.assignment.fleet_name;
      assigned_robot_ = state.assignment.expected_robot_name;
    }
    if (state.status ==
            rmf_task_msgs::msg::DispatchState::STATUS_DISPATCHED &&
        !assigned_fleet_.empty() && !assigned_robot_.empty()) {
      // Dispatch state may later advance to CANCELED_IN_FLIGHT. Keep the
      // historical award as a sticky fact for cancel-flow verification.
      was_awarded_ = true;
    }
    refresh_kernel_snapshot();
  }

  bool cancel_flow_started() const {
    return kernel_cancel_requested_ || kernel_canceled_ ||
           cancel_request_publish_count_ > 0 ||
           rmf_cancel_response_received_;
  }

  void maybe_publish_cancel_request() {
    if ((!kernel_cancel_requested_ && !kernel_canceled_) || task_id_.empty() ||
        rmf_cancel_acknowledged_ || rmf_cancel_failed_ || !publisher_) {
      return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (cancel_request_publish_count_ > 0 && now < next_cancel_publish_) {
      return;
    }

    rmf_task_msgs::msg::ApiRequest message;
    message.request_id = cancel_request_id_;
    message.json_msg =
        "{\"type\":\"cancel_task_request\",\"task_id\":" +
        amr::quote(task_id_) +
        ",\"labels\":[\"MHS_KERNEL_CANCEL_REQUESTED\"]}";
    publisher_->publish(message);
    ++cancel_request_publish_count_;
    next_cancel_publish_ =
        now + std::chrono::milliseconds(cancel_retry_period_ms_);
    RCLCPP_INFO(get_logger(),
                "Published stable RMF cancel request %s for task %s "
                "(attempt %d)",
                cancel_request_id_.c_str(), task_id_.c_str(),
                cancel_request_publish_count_);
  }

  void refresh_kernel_snapshot() {
    if (!kernel_http_ || kernel_snapshot_in_flight_) {
      return;
    }
    kernel_snapshot_in_flight_ = true;
    try {
      const auto response = kernel_http_->get(
          "/internal/v1/rmf/transport-orders/" + order_id_ + "/dispatch");
      kernel_snapshot_http_status_ = response.status;
      if (response.status != 200) {
        throw std::runtime_error("snapshot returned HTTP " +
                                 std::to_string(response.status) + ": " +
                                 response.body);
      }

      const auto data = json_object_field(response.body, "data");
      if (!data) {
        throw std::runtime_error("snapshot response omitted data");
      }
      const auto phase = json_string_field(*data, "phase").value_or("");
      if (phase == "REJECTED") {
        kernel_route_failed_ = true;
        throw std::runtime_error("Kernel rejected the RMF navigation route");
      }
      if (phase == "PENDING") {
        const auto order = json_object_field(*data, "order");
        if (order) {
          kernel_status_ =
              json_string_field(*order, "status").value_or(kernel_status_);
        }
        kernel_cancel_requested_ = kernel_cancel_requested_ ||
                                   kernel_status_ == "CANCEL_REQUESTED";
        kernel_canceled_ =
            kernel_canceled_ || kernel_status_ == "CANCELED";
        maybe_publish_cancel_request();
        kernel_snapshot_error_logged_ = false;
        kernel_snapshot_in_flight_ = false;
        return;
      }
      if (phase != "APPLIED") {
        throw std::runtime_error("snapshot returned unknown phase " + phase);
      }

      const auto dispatch = json_object_field(*data, "dispatch");
      const auto order =
          dispatch ? json_object_field(*dispatch, "order") : std::nullopt;
      const auto vda_order =
          dispatch ? json_object_field(*dispatch, "vdaOrder") : std::nullopt;
      if (!dispatch || !order || !vda_order) {
        kernel_route_failed_ = true;
        throw std::runtime_error(
            "applied snapshot omitted dispatch, order, or VDA5050 identity");
      }

      kernel_status_ = json_string_field(*order, "status").value_or("");
      kernel_cancel_requested_ = kernel_cancel_requested_ ||
                                 kernel_status_ == "CANCEL_REQUESTED";
      kernel_canceled_ = kernel_canceled_ || kernel_status_ == "CANCELED";
      kernel_rmf_task_id_ =
          json_string_field(*dispatch, "rmfTaskId").value_or("");
      kernel_rmf_plan_id_ =
          json_string_field(*dispatch, "rmfPlanId").value_or("");
      kernel_vda_order_id_ =
          json_string_field(*vda_order, "orderId").value_or("");
      kernel_route_applied_ = !kernel_rmf_task_id_.empty() &&
                              !kernel_rmf_plan_id_.empty() &&
                              kernel_vda_order_id_ == "vda_" + order_id_;
      kernel_complete_ = kernel_status_ == "COMPLETED";

      const auto delivery = json_object_field(*data, "delivery");
      if (delivery) {
        kernel_outbox_message_id_ =
            json_string_field(*delivery, "messageId").value_or("");
        kernel_outbox_target_ =
            json_string_field(*delivery, "topic").value_or("");
        kernel_delivery_phase_ =
            json_string_field(*delivery, "status").value_or("");
        kernel_outbox_exists_ = !kernel_outbox_message_id_.empty();
      }
      maybe_publish_cancel_request();
      kernel_snapshot_error_logged_ = false;
    } catch (const std::exception& error) {
      if (!kernel_snapshot_error_logged_) {
        RCLCPP_WARN(get_logger(), "Kernel snapshot observation failed: %s",
                    error.what());
        kernel_snapshot_error_logged_ = true;
      }
    }
    kernel_snapshot_in_flight_ = false;
  }

  std::string request_id_;
  std::string order_id_;
  std::string pickup_;
  std::string dropoff_;
  std::string requester_;
  std::string fleet_name_;
  int priority_{};
  bool wait_for_dispatch_{};
  bool wait_for_route_{};
  bool wait_for_execution_{};
  bool kernel_closed_loop_{};
  bool wait_for_kernel_{};
  int cancel_retry_period_ms_{1000};
  std::string request_json_;
  std::optional<std::string> response_json_;
  std::string task_id_;
  std::string api_status_;
  std::optional<std::int8_t> dispatch_status_;
  bool was_awarded_{};
  std::vector<rmf_task_msgs::msg::DispatchState> pending_dispatch_states_;
  std::string assigned_fleet_;
  std::string assigned_robot_;
  std::optional<std::string> route_json_;
  bool route_complete_{};
  std::string vda_order_id_;
  std::string last_node_id_;
  int last_node_sequence_id_{-1};
  int last_order_update_id_{};
  int execution_event_count_{};
  bool execution_complete_{};
  std::optional<amr::SimpleHttpClient> kernel_http_;
  int kernel_dispatch_http_status_{};
  int kernel_snapshot_http_status_{};
  int kernel_state_event_count_{};
  bool kernel_snapshot_in_flight_{};
  bool kernel_snapshot_error_logged_{};
  bool kernel_route_applied_{};
  bool kernel_route_failed_{};
  bool kernel_complete_{};
  bool kernel_cancel_requested_{};
  bool kernel_canceled_{};
  std::string kernel_status_;
  std::string kernel_rmf_task_id_;
  std::string kernel_rmf_plan_id_;
  std::string kernel_vda_order_id_;
  std::string kernel_outbox_target_;
  std::string kernel_outbox_message_id_;
  std::string kernel_delivery_phase_;
  bool kernel_outbox_exists_{};
  std::string cancel_request_id_;
  int cancel_request_publish_count_{};
  bool rmf_cancel_response_received_{};
  bool rmf_cancel_acknowledged_{};
  bool rmf_cancel_failed_{};
  std::chrono::steady_clock::time_point next_cancel_publish_{};
  rclcpp::Publisher<rmf_task_msgs::msg::ApiRequest>::SharedPtr publisher_;
  rclcpp::Subscription<rmf_task_msgs::msg::ApiResponse>::SharedPtr subscription_;
  rclcpp::Subscription<rmf_task_msgs::msg::DispatchStates>::SharedPtr
      dispatch_states_subscription_;
  rclcpp::Subscription<std_msgs::msg::String>::SharedPtr route_subscription_;
  rclcpp::Subscription<std_msgs::msg::String>::SharedPtr
      execution_subscription_;
  rclcpp::TimerBase::SharedPtr kernel_poll_timer_;
};

}  // namespace

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  auto node = std::make_shared<RmfTaskApiClientNode>();
  const auto timeout_seconds =
      node->declare_parameter<double>("timeout_seconds", 10.0);

  node->publish_request();
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::duration<double>(timeout_seconds);
  while (rclcpp::ok() && !node->complete() &&
         std::chrono::steady_clock::now() < deadline) {
    rclcpp::spin_some(node);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  const bool success = node->print_result();
  if (!success) {
    RCLCPP_ERROR(node->get_logger(),
                 "RMF dispatcher did not return the expected task result");
  }
  rclcpp::shutdown();
  return success ? 0 : 1;
}
