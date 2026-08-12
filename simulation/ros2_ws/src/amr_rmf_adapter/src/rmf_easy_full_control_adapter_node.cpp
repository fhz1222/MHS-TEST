#include <chrono>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include <ament_index_cpp/get_package_share_directory.hpp>
#include <nlohmann/json.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rmf_fleet_adapter/agv/Adapter.hpp>
#include <rmf_task_msgs/msg/bid_notice.hpp>
#include <rmf_task_msgs/msg/dispatch_command.hpp>
#include <rmf_traffic/agv/Planner.hpp>
#include <std_msgs/msg/string.hpp>

#include "amr/http_client.hpp"
#include "amr/json.hpp"
#include "amr/rmf_bridge.hpp"
#include "amr/runtime_map.hpp"
#include "amr/vda5050.hpp"
#include "amr_rmf_adapter/control_state.hpp"

#ifndef AMR_DEFAULT_RUNTIME_MAP_MANIFEST_SHA256
#define AMR_DEFAULT_RUNTIME_MAP_MANIFEST_SHA256 ""
#endif

namespace {

using EasyFullControl = rmf_fleet_adapter::agv::EasyFullControl;

std::optional<std::string> json_string_field(const std::string& payload,
                                             const std::string& key) {
  const auto token = "\"" + key + "\":\"";
  const auto begin = payload.find(token);
  if (begin == std::string::npos) {
    return std::nullopt;
  }
  const auto value_begin = begin + token.size();
  const auto value_end = payload.find('"', value_begin);
  if (value_end == std::string::npos) {
    return std::nullopt;
  }
  return payload.substr(value_begin, value_end - value_begin);
}

std::optional<std::size_t> json_top_level_field_start(
    const std::string& payload, const std::string& key) {
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (std::size_t index = 0; index < payload.size(); ++index) {
    const auto character = payload[index];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (character == '\\') {
        escaped = true;
      } else if (character == '"') {
        in_string = false;
      }
      continue;
    }
    if (character == '"') {
      const auto text_start = index + 1;
      in_string = true;
      for (++index; index < payload.size(); ++index) {
        if (escaped) {
          escaped = false;
        } else if (payload[index] == '\\') {
          escaped = true;
        } else if (payload[index] == '"') {
          in_string = false;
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
    if (character == '{' || character == '[') {
      ++depth;
    } else if (character == '}' || character == ']') {
      --depth;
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
    const auto character = payload[index];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (character == '\\') {
        escaped = true;
      } else if (character == '"') {
        in_string = false;
      }
      continue;
    }
    if (character == '"') {
      in_string = true;
    } else if (character == '{') {
      ++depth;
    } else if (character == '}') {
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
  const auto token = "\"" + key + "\":";
  const auto begin = payload.find(token);
  if (begin == std::string::npos) {
    return std::nullopt;
  }
  auto value_begin = begin + token.size();
  while (value_begin < payload.size() &&
         std::isspace(static_cast<unsigned char>(payload[value_begin]))) {
    ++value_begin;
  }
  auto value_end = value_begin;
  if (value_end < payload.size() && payload[value_end] == '-') {
    ++value_end;
  }
  while (value_end < payload.size() &&
         std::isdigit(static_cast<unsigned char>(payload[value_end]))) {
    ++value_end;
  }
  if (value_end == value_begin) {
    return std::nullopt;
  }
  try {
    return std::stoi(payload.substr(value_begin, value_end - value_begin));
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::optional<std::string> order_status_from_response(
    const std::string& response_body) {
  const auto data = json_object_field(response_body, "data");
  if (!data) {
    return std::nullopt;
  }
  const auto nested_order = json_object_field(*data, "order");
  return json_string_field(nested_order ? *nested_order : *data, "status");
}

std::string topic_prefix_without_slashes(std::string value) {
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
  return "/" + topic_prefix_without_slashes(prefix) + "/" +
         ros_topic_component(manufacturer) + "/" +
         ros_topic_component(serial_number) + "/" + channel;
}

struct PendingNavigation {
  EasyFullControl::CommandExecution execution;
  std::size_t destination_waypoint{};
  double destination_yaw{};
  std::string task_id;
  std::string final_node_id;
  int final_node_sequence_id{};
  amr::RmfNavigationIntent intent;
  std::string route_payload;
  bool intent_handoff_in_flight{false};
  bool intent_committed{false};
  std::string vda_order_id;
  int order_update_id{};
  std::string outbox_message_id;
  bool state_handoff_in_flight{false};
  std::string last_applied_state_payload;
  std::string last_rejected_state_payload;
  std::deque<std::string> buffered_states;
};

struct TaskContext {
  std::string order_id;
  std::string final_rmf_waypoint;
};

// VDA5050 control acknowledgements are independent from an RMF navigation
// command. In particular, EasyFullControl invalidates the active navigation
// activity before invoking the stop callback, while the vehicle's durable
// cancel ACK can arrive afterwards (or between navigation fragments).
struct ControlStateContext {
  std::string task_id;
  std::string order_id;
  std::string vda_order_id;
  // Diagnostic only. Control ACK routing deliberately does not fence against
  // this value: cancel may bind published update N-1 while an unpublished N
  // was the adapter's latest committed navigation intent.
  int latest_committed_order_update_id{};
  amr::RmfRoutePlan retained_route;
  std::string action_id;
  bool rmf_stop_observed{false};
  bool cancel_probe_pending{false};
  bool cancel_replay_in_flight{false};
  std::string terminal_status;
  bool terminal_position_unresolved{false};
  std::optional<EasyFullControl::CommandExecution> stopped_execution;
  bool state_handoff_in_flight{false};
  std::string last_applied_state_payload;
  std::string last_rejected_state_payload;
  std::deque<std::string> buffered_states;
};

struct NavigationIntentReceipt {
  std::string vda_order_id;
  int order_update_id{};
  std::string message_id;
};

enum class KernelHandoffDisposition {
  Accepted,
  RetryableFailure,
  PermanentFailure,
};

// This only classifies the HTTP status. Navigation 2xx responses are accepted
// only after their durable VDA5050 delivery identity has also been parsed.
constexpr KernelHandoffDisposition classify_kernel_http_status(
    const int status) {
  if (status >= 200 && status < 300) {
    return KernelHandoffDisposition::Accepted;
  }
  if (status == 408 || status == 425 || status == 429 ||
      (status >= 500 && status < 600)) {
    return KernelHandoffDisposition::RetryableFailure;
  }
  return KernelHandoffDisposition::PermanentFailure;
}

static_assert(classify_kernel_http_status(200) ==
              KernelHandoffDisposition::Accepted);
static_assert(classify_kernel_http_status(202) ==
              KernelHandoffDisposition::Accepted);
static_assert(classify_kernel_http_status(409) ==
              KernelHandoffDisposition::PermanentFailure);
static_assert(classify_kernel_http_status(429) ==
              KernelHandoffDisposition::RetryableFailure);
static_assert(classify_kernel_http_status(503) ==
              KernelHandoffDisposition::RetryableFailure);

struct KernelHandoffResult {
  KernelHandoffDisposition disposition{
      KernelHandoffDisposition::RetryableFailure};
  std::optional<NavigationIntentReceipt> navigation_receipt;
  int http_status{};
  std::string error;
  std::string response_body;
};

struct AdapterState {
  std::mutex mutex;
  std::string fleet_name;
  std::string robot_name;
  std::string manufacturer;
  std::string serial_number;
  std::shared_ptr<const amr::RuntimeMapBundle> runtime_map;
  std::shared_ptr<const rmf_traffic::agv::Graph> graph;
  std::shared_ptr<const rmf_traffic::agv::VehicleTraits> traits;
  std::weak_ptr<EasyFullControl::EasyRobotUpdateHandle> robot_handle;
  rclcpp::Logger logger{rclcpp::get_logger("mhs_rmf_vda5050_adapter")};
  std::shared_ptr<amr::SimpleHttpClient> kernel_http;
  int kernel_http_max_attempts{3};
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr route_publisher;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr execution_publisher;
  rclcpp::Subscription<rmf_task_msgs::msg::BidNotice>::SharedPtr
      bid_notice_subscription;
  rclcpp::Subscription<rmf_task_msgs::msg::DispatchCommand>::SharedPtr
      dispatch_subscription;
  rclcpp::Subscription<std_msgs::msg::String>::SharedPtr vda_state_subscription;
  rclcpp::TimerBase::SharedPtr kernel_retry_timer;
  std::unordered_map<std::string, TaskContext> task_by_id;
  std::string active_task_id;
  std::string latest_task_id;
  std::size_t current_waypoint{};
  double current_yaw{};
  int next_navigation_sequence{};
  amr::RmfRoutePlan route_plan;
  std::optional<PendingNavigation> pending_navigation;
  std::optional<ControlStateContext> control_state;
};

std::string append_route_metadata(std::string route_json,
                                  const amr::RmfNavigationIntent& intent) {
  if (route_json.empty() || route_json.back() != '}') {
    throw std::runtime_error("invalid serialized RMF route plan");
  }
  route_json.pop_back();
  route_json += ",\"source\":\"rmf_fleet_adapter/EasyFullControl\"";
  route_json += ",\"intentId\":" + amr::quote(intent.intent_id);
  route_json += ",\"navigationSequence\":" +
                std::to_string(intent.navigation_sequence);
  route_json += ",\"complete\":" +
                amr::bool_json(intent.route_complete);
  route_json.push_back('}');
  return route_json;
}

std::string waypoint_name(const rmf_traffic::agv::Graph& graph,
                          const std::size_t index) {
  return graph.get_waypoint(index).name_or_index();
}

const amr::RuntimeMapNode* resolve_runtime_node_reference(
    const amr::RuntimeMapBundle& runtime_map,
    const std::string& reference) {
  if (reference.empty()) {
    return nullptr;
  }
  if (const auto* node = runtime_map.node_by_rmf_waypoint(reference)) {
    return node;
  }
  if (const auto* node = runtime_map.node_by_location_code(reference)) {
    return node;
  }
  return runtime_map.node_by_waypoint_code(reference);
}

TaskContext task_context_from_bid(
    const std::string& payload,
    const amr::RuntimeMapBundle& runtime_map) {
  const auto document = nlohmann::json::parse(payload);
  const nlohmann::json* request = &document;
  if (document.contains("request") && document.at("request").is_object()) {
    request = &document.at("request");
  }
  if (!request->contains("description") ||
      !request->at("description").is_object()) {
    throw std::invalid_argument("RMF bid request has no task description");
  }
  const auto& description = request->at("description");
  if (!description.contains("detail") ||
      !description.at("detail").is_string()) {
    throw std::invalid_argument(
        "RMF bid request has no Kernel order detail");
  }
  if (!description.contains("phases") ||
      !description.at("phases").is_array() ||
      description.at("phases").empty()) {
    throw std::invalid_argument("RMF bid request has no navigation phases");
  }

  std::string final_reference;
  for (auto phase = description.at("phases").rbegin();
       phase != description.at("phases").rend(); ++phase) {
    if (!phase->is_object() || !phase->contains("activity") ||
        !phase->at("activity").is_object()) {
      continue;
    }
    const auto& activity = phase->at("activity");
    if (!activity.contains("description") ||
        !activity.at("description").is_object()) {
      continue;
    }
    const auto& activity_description = activity.at("description");
    if (!activity_description.contains("one_of") ||
        !activity_description.at("one_of").is_array()) {
      continue;
    }
    for (const auto& candidate : activity_description.at("one_of")) {
      if (candidate.is_object() && candidate.contains("waypoint") &&
          candidate.at("waypoint").is_string()) {
        final_reference = candidate.at("waypoint").get<std::string>();
        break;
      }
    }
    if (!final_reference.empty()) {
      break;
    }
  }
  const auto* final_node =
      resolve_runtime_node_reference(runtime_map, final_reference);
  if (!final_node) {
    throw std::invalid_argument(
        "RMF bid request final waypoint is absent from runtime map: " +
        final_reference);
  }

  TaskContext context;
  context.order_id = description.at("detail").get<std::string>();
  context.final_rmf_waypoint = final_node->rmf_waypoint_name;
  if (context.order_id.empty()) {
    throw std::invalid_argument("RMF bid request Kernel order is empty");
  }
  return context;
}

void validate_runtime_graph(const rmf_traffic::agv::Graph& graph,
                            const amr::RuntimeMapBundle& runtime_map) {
  constexpr double coordinate_tolerance = 1e-6;
  if (graph.num_waypoints() != runtime_map.nodes().size()) {
    throw std::runtime_error(
        "RMF graph/runtime map waypoint count mismatch: graph=" +
        std::to_string(graph.num_waypoints()) + ", mapping=" +
        std::to_string(runtime_map.nodes().size()));
  }
  for (std::size_t index = 0; index < graph.num_waypoints(); ++index) {
    const auto& waypoint = graph.get_waypoint(index);
    const auto graph_name = waypoint.name_or_index();
    const auto* mapped = runtime_map.node_by_rmf_waypoint(graph_name);
    if (!mapped) {
      throw std::runtime_error(
          "RMF graph waypoint is absent from runtime mapping: " + graph_name);
    }
    const auto position = waypoint.get_location();
    if (waypoint.get_map_name() != runtime_map.projection.rmf_level_name ||
        std::abs(position.x() - mapped->projected_x) >
            coordinate_tolerance ||
        std::abs(position.y() - mapped->projected_y) >
            coordinate_tolerance) {
      throw std::runtime_error(
          "RMF graph waypoint pose/map disagrees with runtime mapping: " +
          graph_name);
    }
  }
  for (const auto& mapped : runtime_map.nodes()) {
    if (!graph.find_waypoint(mapped.rmf_waypoint_name)) {
      throw std::runtime_error(
          "runtime mapping waypoint is absent from RMF graph: " +
          mapped.rmf_waypoint_name);
    }
  }

  if (graph.num_lanes() != runtime_map.edges().size()) {
    throw std::runtime_error(
        "RMF graph/runtime map directed lane count mismatch: graph=" +
        std::to_string(graph.num_lanes()) + ", mapping=" +
        std::to_string(runtime_map.edges().size()));
  }
  for (std::size_t index = 0; index < graph.num_lanes(); ++index) {
    const auto& lane = graph.get_lane(index);
    const auto start_name =
        waypoint_name(graph, lane.entry().waypoint_index());
    const auto end_name = waypoint_name(graph, lane.exit().waypoint_index());
    const auto* mapped =
        runtime_map.edge_by_rmf_waypoints(start_name, end_name);
    const auto* start = runtime_map.node_by_rmf_waypoint(start_name);
    const auto* end = runtime_map.node_by_rmf_waypoint(end_name);
    if (!mapped || !start || !end ||
        mapped->from_waypoint_code != start->code ||
        mapped->to_waypoint_code != end->code ||
        mapped->start_node_id != start->vda_node_id ||
        mapped->end_node_id != end->vda_node_id) {
      throw std::runtime_error(
          "RMF graph lane is absent or inconsistent in runtime mapping: " +
          start_name + " -> " + end_name);
    }
    const auto graph_speed = lane.properties().speed_limit();
    if (graph_speed.has_value() != mapped->max_speed.has_value() ||
        (graph_speed &&
         std::abs(*graph_speed - *mapped->max_speed) >
             coordinate_tolerance)) {
      throw std::runtime_error(
          "RMF graph lane speed disagrees with runtime mapping: " +
          start_name + " -> " + end_name);
    }
  }
  for (const auto& mapped : runtime_map.edges()) {
    const auto* start =
        runtime_map.node_by_waypoint_code(mapped.from_waypoint_code);
    const auto* end =
        runtime_map.node_by_waypoint_code(mapped.to_waypoint_code);
    if (!start || !end) {
      throw std::runtime_error(
          "runtime mapping lane has unresolved waypoint endpoints: " +
          mapped.rmf_lane_name);
    }
    const auto* graph_start = graph.find_waypoint(start->rmf_waypoint_name);
    const auto* graph_end = graph.find_waypoint(end->rmf_waypoint_name);
    if (!graph_start || !graph_end ||
        !graph.lane_from(graph_start->index(), graph_end->index())) {
      throw std::runtime_error(
          "runtime mapping lane is absent from RMF graph: " +
          mapped.rmf_lane_name);
    }
  }
}

amr::RmfRoutePlan plan_path(const AdapterState& state,
                            const std::size_t destination,
                            const double destination_yaw) {
  rmf_traffic::agv::Planner planner(
      rmf_traffic::agv::Planner::Configuration(*state.graph, *state.traits),
      rmf_traffic::agv::Planner::Options(nullptr));
  const rmf_traffic::agv::Planner::Start start(
      rmf_traffic::Time{}, state.current_waypoint, state.current_yaw);
  const auto result = planner.quickest_path({start}, destination);
  if (!result) {
    throw std::runtime_error("RMF planner found no path from " +
                             waypoint_name(*state.graph,
                                           state.current_waypoint) +
                             " to " + waypoint_name(*state.graph, destination));
  }

  const auto& path = result->path();
  if (path.empty()) {
    throw std::runtime_error("RMF planner returned an empty graph path");
  }

  amr::RmfRoutePlan planned;
  if (!state.runtime_map) {
    throw std::runtime_error("runtime map is unavailable");
  }
  planned.site_code = state.runtime_map->site_code;
  planned.map_version = state.runtime_map->map_version;
  planned.source_sha256 = state.runtime_map->source_sha256;
  planned.manifest_sha256 = state.runtime_map->manifest_sha256;
  planned.activation_generation = static_cast<long long>(
      state.runtime_map->activation_generation);
  for (std::size_t index = 0; index < path.size(); ++index) {
    const auto graph_index = path[index];
    const auto& graph_waypoint = state.graph->get_waypoint(graph_index);
    const auto name = graph_waypoint.name_or_index();
    const auto* mapped = state.runtime_map->node_by_rmf_waypoint(name);
    if (!mapped) {
      throw std::runtime_error(
          "planned RMF waypoint is absent from runtime mapping: " + name);
    }
    const auto yaw = index + 1 == path.size()
                         ? destination_yaw
                         : mapped->projected_theta;
    planned.waypoints.push_back(amr::RmfWaypointPlan{
        mapped->rmf_waypoint_name,
        mapped->vda_node_id,
        mapped->enabled_location_code.value_or(mapped->code),
        mapped->floor_code,
        mapped->projected_x,
        mapped->projected_y,
        yaw,
        mapped->map_id,
    });
  }

  for (std::size_t index = 0; index + 1 < path.size(); ++index) {
    const auto start_index = path[index];
    const auto end_index = path[index + 1];
    const auto* lane = state.graph->lane_from(start_index, end_index);
    if (!lane) {
      throw std::runtime_error("RMF planner path contains no matching lane");
    }
    const auto start_name = waypoint_name(*state.graph, start_index);
    const auto end_name = waypoint_name(*state.graph, end_index);
    const auto* mapped =
        state.runtime_map->edge_by_rmf_waypoints(start_name, end_name);
    if (!mapped) {
      throw std::runtime_error(
          "planned RMF lane is absent from runtime mapping: " + start_name +
          " -> " + end_name);
    }
    const auto speed_limit = mapped->max_speed.value_or(
        state.traits->linear().get_nominal_velocity());
    planned.lanes.push_back(amr::RmfLanePlan{
        mapped->rmf_lane_name,
        mapped->vda_edge_id,
        mapped->start_node_id,
        mapped->end_node_id,
        speed_limit,
    });
  }
  return planned;
}

bool same_waypoint_identity(const amr::RmfWaypointPlan& first,
                            const amr::RmfWaypointPlan& second) {
  return first.waypoint_name == second.waypoint_name &&
         first.vda_node_id == second.vda_node_id &&
         first.location_code == second.location_code &&
         first.floor_code == second.floor_code &&
         first.map_id == second.map_id;
}

void normalize_fragment_boundary(const amr::RmfRoutePlan& committed,
                                 amr::RmfRoutePlan& fragment) {
  if (committed.waypoints.empty()) {
    return;
  }
  if (fragment.waypoints.empty() ||
      !same_waypoint_identity(committed.waypoints.back(),
                              fragment.waypoints.front())) {
    throw std::runtime_error(
        "RMF fragment does not start at the committed aggregate boundary");
  }

  // RMF may give the shared waypoint a role-dependent yaw when it changes
  // from a fragment destination to the next fragment's start. The durable
  // aggregate owns every field of this overlap, so preserve its exact value.
  fragment.waypoints.front() = committed.waypoints.back();
}

void merge_path(amr::RmfRoutePlan& aggregate,
                const amr::RmfRoutePlan& fragment) {
  if (aggregate.site_code != fragment.site_code ||
      aggregate.map_version != fragment.map_version ||
      aggregate.source_sha256 != fragment.source_sha256 ||
      aggregate.manifest_sha256 != fragment.manifest_sha256 ||
      aggregate.activation_generation != fragment.activation_generation) {
    throw std::runtime_error(
        "RMF fragment runtime map identity differs from aggregate route");
  }
  std::size_t waypoint_begin = 0;
  if (!aggregate.waypoints.empty() && !fragment.waypoints.empty() &&
      same_waypoint_identity(aggregate.waypoints.back(),
                             fragment.waypoints.front())) {
    waypoint_begin = 1;
  }
  aggregate.waypoints.insert(aggregate.waypoints.end(),
                             fragment.waypoints.begin() + waypoint_begin,
                             fragment.waypoints.end());
  aggregate.lanes.insert(aggregate.lanes.end(), fragment.lanes.begin(),
                         fragment.lanes.end());
}

KernelHandoffResult post_navigation_intent(
    const AdapterState& state, const amr::RmfNavigationIntent& intent) {
  if (!state.kernel_http || intent.aggregate_route.order_id.empty()) {
    return {KernelHandoffDisposition::PermanentFailure,
            std::nullopt,
            0,
            "navigation intent has no Kernel client or order identity"};
  }

  const auto path = "/internal/v1/rmf/transport-orders/" +
                    intent.aggregate_route.order_id + "/navigation-intents";
  std::string body;
  try {
    body = amr::rmf_navigation_intent_to_json(intent);
  } catch (const std::exception& error) {
    return {KernelHandoffDisposition::PermanentFailure,
            std::nullopt,
            0,
            "failed to serialize navigation intent: " +
                std::string(error.what())};
  }
  std::string last_error;
  int last_status = 0;
  for (int attempt = 1; attempt <= state.kernel_http_max_attempts; ++attempt) {
    try {
      const auto response = state.kernel_http->post_json(path, body);
      last_status = response.status;
      const auto disposition = classify_kernel_http_status(response.status);
      if (disposition == KernelHandoffDisposition::PermanentFailure) {
        return {disposition,
                std::nullopt,
                response.status,
                "navigation intent returned permanent HTTP " +
                    std::to_string(response.status) + ": " + response.body};
      }
      if (disposition == KernelHandoffDisposition::RetryableFailure) {
        last_error = "navigation intent returned retryable HTTP " +
                     std::to_string(response.status) + ": " + response.body;
        RCLCPP_WARN(state.logger,
                    "Kernel navigation intent %s attempt %d/%d failed: %s",
                    intent.intent_id.c_str(), attempt,
                    state.kernel_http_max_attempts, last_error.c_str());
        if (attempt < state.kernel_http_max_attempts) {
          std::this_thread::sleep_for(
              std::chrono::milliseconds(100 * attempt));
        }
        continue;
      }

      const auto data = json_object_field(response.body, "data");
      const auto& outcome = data ? *data : response.body;
      const auto dispatch = json_object_field(outcome, "dispatch");
      const auto vda_order =
          dispatch ? json_object_field(*dispatch, "vdaOrder") : std::nullopt;
      const auto publish = json_object_field(outcome, "publish");
      if (!vda_order || !publish) {
        last_error =
            "navigation intent 2xx response omitted durable VDA5050 "
            "delivery identity; commit outcome is unknown";
        RCLCPP_WARN(state.logger,
                    "Kernel navigation intent %s attempt %d/%d has an "
                    "uncertain durable result: %s; replaying the same intent",
                    intent.intent_id.c_str(), attempt,
                    state.kernel_http_max_attempts, last_error.c_str());
        if (attempt < state.kernel_http_max_attempts) {
          std::this_thread::sleep_for(
              std::chrono::milliseconds(100 * attempt));
        }
        continue;
      }

      NavigationIntentReceipt receipt;
      receipt.vda_order_id =
          json_string_field(*vda_order, "orderId").value_or("");
      receipt.order_update_id =
          json_int_field(*vda_order, "orderUpdateId").value_or(0);
      receipt.message_id =
          json_string_field(*publish, "messageId").value_or("");
      if (receipt.vda_order_id !=
              "vda_" + intent.aggregate_route.order_id ||
          receipt.order_update_id <= 0 || receipt.message_id.empty()) {
        last_error =
            "navigation intent 2xx response contains an invalid durable "
            "delivery identity; commit outcome is unknown";
        RCLCPP_WARN(state.logger,
                    "Kernel navigation intent %s attempt %d/%d has an "
                    "uncertain durable result: %s; replaying the same intent",
                    intent.intent_id.c_str(), attempt,
                    state.kernel_http_max_attempts, last_error.c_str());
        if (attempt < state.kernel_http_max_attempts) {
          std::this_thread::sleep_for(
              std::chrono::milliseconds(100 * attempt));
        }
        continue;
      }
      return {KernelHandoffDisposition::Accepted, receipt, response.status, ""};
    } catch (const std::exception& error) {
      last_status = 0;
      last_error = error.what();
      RCLCPP_WARN(state.logger,
                  "Kernel navigation intent %s attempt %d/%d failed: %s",
                  intent.intent_id.c_str(), attempt,
                  state.kernel_http_max_attempts, error.what());
      if (attempt < state.kernel_http_max_attempts) {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(100 * attempt));
      }
    }
  }
  return {KernelHandoffDisposition::RetryableFailure, std::nullopt,
          last_status, last_error};
}

KernelHandoffResult post_vda_state(const AdapterState& state,
                                   const std::string& payload) {
  if (!state.kernel_http) {
    return {KernelHandoffDisposition::PermanentFailure, std::nullopt, 0,
            "VDA5050 state has no Kernel client"};
  }
  std::string last_error;
  for (int attempt = 1; attempt <= state.kernel_http_max_attempts; ++attempt) {
    try {
      const auto response = state.kernel_http->post_json(
          "/internal/v1/vda5050/state", payload);
      const auto disposition = classify_kernel_http_status(response.status);
      if (disposition == KernelHandoffDisposition::Accepted) {
        return {disposition, std::nullopt, response.status, "", response.body};
      }
      last_error = "state handoff returned HTTP " +
                   std::to_string(response.status) + ": " + response.body;
      if (disposition == KernelHandoffDisposition::PermanentFailure) {
        return {disposition, std::nullopt, response.status, last_error};
      }
      RCLCPP_WARN(state.logger,
                  "Kernel VDA5050 state handoff attempt %d/%d failed: %s",
                  attempt, state.kernel_http_max_attempts, last_error.c_str());
      if (attempt < state.kernel_http_max_attempts) {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(100 * attempt));
      }
    } catch (const std::exception& error) {
      last_error = error.what();
      RCLCPP_WARN(state.logger,
                  "Kernel VDA5050 state handoff attempt %d/%d failed: %s",
                  attempt, state.kernel_http_max_attempts, error.what());
      if (attempt < state.kernel_http_max_attempts) {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(100 * attempt));
      }
    }
  }
  return {KernelHandoffDisposition::RetryableFailure, std::nullopt, 0,
          last_error};
}

std::string execution_event_json(const std::string& task_id,
                                 const amr::VdaState& state,
                                 const bool complete) {
  std::ostringstream out;
  out << "{"
      << "\"taskId\":" << amr::quote(task_id) << ","
      << "\"vdaOrderId\":" << amr::quote(state.order_id) << ","
      << "\"orderUpdateId\":" << state.order_update_id << ","
      << "\"lastNodeId\":" << amr::quote(state.last_node_id) << ","
      << "\"lastNodeSequenceId\":" << state.last_node_sequence_id << ","
      << "\"complete\":" << amr::bool_json(complete) << "}";
  return out.str();
}

void retain_control_identity_locked(AdapterState& state,
                                    const PendingNavigation& pending) {
  if (!pending.intent_committed || pending.order_update_id <= 0 ||
      pending.vda_order_id.empty()) {
    return;
  }
  const auto& order_id = pending.intent.aggregate_route.order_id;
  const bool same_identity =
      state.control_state &&
      state.control_state->order_id == order_id &&
      state.control_state->vda_order_id == pending.vda_order_id;
  if (!same_identity) {
    state.control_state.reset();
    state.control_state.emplace();
  }
  auto& control = *state.control_state;
  control.task_id = pending.task_id;
  control.order_id = order_id;
  control.vda_order_id = pending.vda_order_id;
  control.latest_committed_order_update_id = pending.order_update_id;
  control.retained_route = pending.intent.aggregate_route;
}

void mark_control_terminal_unresolved_locked(AdapterState& state,
                                             const std::string& status) {
  if (!state.control_state) {
    return;
  }
  auto& control = *state.control_state;
  control.terminal_status = status;
  control.terminal_position_unresolved = true;
  control.cancel_replay_in_flight = false;
}

void apply_control_terminal_locked(AdapterState& state,
                                   const std::string& status,
                                   const bool position_reconciled = true) {
  if (!state.control_state) {
    return;
  }
  auto& control = *state.control_state;
  control.terminal_status = status;
  control.terminal_position_unresolved = !position_reconciled;
  control.cancel_probe_pending = false;
  control.cancel_replay_in_flight = false;
  // Destruction acknowledges RMF's stop lifecycle. Deliberately do not call
  // CommandExecution::finished(): a canceled command is not a successful
  // navigation command.
  control.stopped_execution.reset();
  if (state.pending_navigation &&
      state.pending_navigation->vda_order_id == control.vda_order_id) {
    state.pending_navigation.reset();
  }
  if (state.active_task_id == control.task_id) {
    state.active_task_id.clear();
  }
}

bool decommission_robot_for_terminal(
    const std::shared_ptr<AdapterState>& state, const std::string& status,
    const std::string& order_id, const std::string& reason) {
  const auto handle = state->robot_handle.lock();
  const auto update_handle = handle ? handle->more() : nullptr;
  if (!update_handle) {
    RCLCPP_ERROR(state->logger,
                 "Cannot decommission RMF robot after Kernel terminal status "
                 "%s for order %s: %s; retaining the stopped execution",
                 status.c_str(), order_id.c_str(), reason.c_str());
    return false;
  }
  try {
    update_handle->set_commission(
        rmf_fleet_adapter::agv::RobotUpdateHandle::Commission::decommission());
  } catch (const std::exception& exception) {
    RCLCPP_ERROR(state->logger,
                 "Cannot decommission RMF robot after Kernel terminal status "
                 "%s for order %s: %s; retaining the stopped execution: %s",
                 status.c_str(), order_id.c_str(), reason.c_str(),
                 exception.what());
    return false;
  }
  RCLCPP_ERROR(state->logger,
               "Decommissioned RMF robot after Kernel terminal status %s for "
               "order %s: %s",
               status.c_str(), order_id.c_str(), reason.c_str());
  return true;
}

bool reconcile_and_apply_control_terminal(
    const std::shared_ptr<AdapterState>& state, const amr::VdaState& parsed,
    const std::string& status) {
  std::string order_id;
  std::string vda_order_id;
  std::size_t graph_waypoint_index{};
  double yaw{};
  std::optional<EasyFullControl::RobotState> robot_state;
  EasyFullControl::ConstActivityIdentifierPtr activity;
  std::string reconciliation_error;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->control_state ||
        state->control_state->vda_order_id != parsed.order_id) {
      return false;
    }
    auto& control = *state->control_state;
    order_id = control.order_id;
    vda_order_id = control.vda_order_id;
    mark_control_terminal_unresolved_locked(*state, status);

    const auto route_index =
        amr_rmf_adapter::retained_route_waypoint_index(
            control.retained_route, parsed.last_node_id,
            parsed.last_node_sequence_id);
    if (!route_index) {
      reconciliation_error =
          "terminal cancel ACK position " + parsed.last_node_id + "/" +
          std::to_string(parsed.last_node_sequence_id) +
          " is absent from the retained committed route";
    } else if (!state->runtime_map) {
      reconciliation_error = "active runtime mapping is unavailable";
    } else if (!state->graph) {
      reconciliation_error = "RMF graph is unavailable";
    } else {
      const auto& retained_waypoint =
          control.retained_route.waypoints[*route_index];
      const auto* mapped = state->runtime_map->node_by_rmf_waypoint(
          retained_waypoint.waypoint_name);
      const auto* waypoint = mapped
                                 ? state->graph->find_waypoint(
                                       mapped->rmf_waypoint_name)
                                 : nullptr;
      if (!mapped || !waypoint ||
          !amr_rmf_adapter::terminal_waypoint_matches_runtime_mapping(
              retained_waypoint, *mapped, waypoint->name_or_index(),
              waypoint->get_map_name(),
              state->runtime_map->projection.rmf_level_name)) {
        reconciliation_error =
            "retained terminal waypoint no longer matches the active "
            "runtime mapping and RMF graph";
      } else {
        graph_waypoint_index = waypoint->index();
        yaw = retained_waypoint.yaw;
        robot_state.emplace(
            state->runtime_map->projection.rmf_level_name,
            Eigen::Vector3d(mapped->projected_x, mapped->projected_y, yaw),
            1.0);
        if (state->pending_navigation &&
            state->pending_navigation->vda_order_id == vda_order_id) {
          activity = state->pending_navigation->execution.identifier();
        } else if (control.stopped_execution) {
          activity = control.stopped_execution->identifier();
        }
      }
    }
  }

  const auto decommission_and_release_unresolved =
      [&](const std::string& reason) {
        if (!decommission_robot_for_terminal(state, status, order_id, reason)) {
          return false;
        }
        std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->control_state ||
            state->control_state->order_id != order_id ||
            state->control_state->vda_order_id != vda_order_id) {
          return false;
        }
        apply_control_terminal_locked(*state, status, false);
        return true;
      };

  if (!reconciliation_error.empty()) {
    decommission_and_release_unresolved(reconciliation_error);
    return false;
  }

  const auto handle = state->robot_handle.lock();
  if (!handle) {
    decommission_and_release_unresolved("the EasyFullControl handle expired");
    return false;
  }
  try {
    // Report the exact VDA node/sequence-derived position before destroying
    // the stopped CommandExecution. Destruction is RMF's stop acknowledgement
    // and may make the robot eligible for another task immediately.
    handle->update(*robot_state, activity);
  } catch (const std::exception& exception) {
    RCLCPP_ERROR(state->logger,
                 "Keeping RMF robot unavailable after Kernel terminal status "
                 "%s for order %s because its position update failed: %s",
                 status.c_str(), order_id.c_str(), exception.what());
    decommission_and_release_unresolved(
        "the exact terminal position could not be reported to RMF");
    return false;
  }

  if (amr_rmf_adapter::terminal_control_effect(status, true) ==
          amr_rmf_adapter::TerminalControlEffect::DecommissionThenRelease &&
      !decommission_robot_for_terminal(
          state, status, order_id,
          "Kernel requires operator reconciliation after cancellation")) {
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->control_state ||
        state->control_state->order_id != order_id ||
        state->control_state->vda_order_id != vda_order_id) {
      return false;
    }
    state->current_waypoint = graph_waypoint_index;
    state->current_yaw = yaw;
    apply_control_terminal_locked(*state, status);
  }
  return true;
}

void drain_pending_states(const std::shared_ptr<AdapterState>& state);
void drain_pending_control_states(
    const std::shared_ptr<AdapterState>& state);

void retry_kernel_cancel_replay(
    const std::shared_ptr<AdapterState>& state) {
  std::string order_id;
  std::string known_action_id;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->control_state ||
        !state->control_state->cancel_probe_pending ||
        state->control_state->cancel_replay_in_flight ||
        !state->control_state->rmf_stop_observed ||
        state->control_state->order_id.empty()) {
      return;
    }
    state->control_state->cancel_replay_in_flight = true;
    order_id = state->control_state->order_id;
    known_action_id = state->control_state->action_id;
  }

  bool retry = false;
  bool non_cancel_stop = false;
  std::string terminal_status;
  std::string action_id;
  std::string error;
  try {
    const auto snapshot =
        state->kernel_http->get("/api/v1/transport-orders/" + order_id);
    if (snapshot.status != 200) {
      retry = snapshot.status == 408 || snapshot.status == 425 ||
              snapshot.status == 429 ||
              (snapshot.status >= 500 && snapshot.status < 600);
      error = "cancel ownership probe returned HTTP " +
              std::to_string(snapshot.status) + ": " + snapshot.body;
    } else {
      const auto status = order_status_from_response(snapshot.body);
      if (!status) {
        retry = true;
        error = "cancel ownership probe omitted order status";
      } else if (*status != "CANCEL_REQUESTED" && *status != "CANCELED" &&
                 *status != "MANUAL_REQUIRED") {
        non_cancel_stop = true;
      } else {
        const bool snapshot_terminal =
            *status == "CANCELED" || *status == "MANUAL_REQUIRED";
        if (snapshot_terminal) {
          terminal_status = *status;
        }
        if (!known_action_id.empty()) {
          action_id = known_action_id;
        } else {
          // Replay even after a terminal snapshot when actionId is not retained:
          // a one-shot vehicle ACK may already be buffered and cannot be matched
          // safely until Kernel returns the durable command identity.
          const auto response = state->kernel_http->post_json(
              "/api/v1/transport-orders/" + order_id + "/cancel", "{}");
          if (response.status == 409 || response.status == 408 ||
              response.status == 425 || response.status == 429 ||
              (response.status >= 500 && response.status < 600)) {
            retry = true;
            error = "cancel replay returned retryable HTTP " +
                    std::to_string(response.status) + ": " + response.body;
          } else if (response.status < 200 || response.status >= 300) {
            error = "cancel replay returned permanent HTTP " +
                    std::to_string(response.status) + ": " + response.body;
          } else {
            const auto replay_status =
                order_status_from_response(response.body);
            const auto data = json_object_field(response.body, "data");
            action_id = data
                            ? json_string_field(*data, "actionId").value_or("")
                            : "";
            if (!replay_status || action_id.empty()) {
              retry = true;
              error =
                  "cancel replay omitted its durable order/action identity";
            } else if (*replay_status == "CANCELED" ||
                       *replay_status == "MANUAL_REQUIRED") {
              terminal_status = *replay_status;
            } else if (*replay_status != "CANCEL_REQUESTED") {
              error = "cancel replay returned unexpected order status " +
                      *replay_status;
            } else if (snapshot_terminal) {
              retry = true;
              error = "cancel replay regressed a terminal order snapshot";
            }
          }
        }
      }
    }
  } catch (const std::exception& exception) {
    retry = true;
    error = exception.what();
  }

  bool action_conflict = false;
  bool drain_buffered_ack = false;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->control_state ||
        state->control_state->order_id != order_id) {
      return;
    }
    auto& control = *state->control_state;
    control.cancel_replay_in_flight = false;
    if (!action_id.empty()) {
      if (!control.action_id.empty() && control.action_id != action_id) {
        action_conflict = true;
        retry = false;
      } else {
        control.action_id = action_id;
      }
    }
    control.cancel_probe_pending = retry;
    if (non_cancel_stop) {
      control.cancel_probe_pending = false;
      control.stopped_execution.reset();
    }
    if (!terminal_status.empty()) {
      // Kernel is terminal, but RMF must not release the stopped execution
      // until the terminal ACK position has been reconciled (or the robot has
      // been explicitly decommissioned).
      mark_control_terminal_unresolved_locked(*state, terminal_status);
    }
    drain_buffered_ack = !control.action_id.empty() &&
                         !control.buffered_states.empty();
  }

  if (action_conflict) {
    RCLCPP_ERROR(state->logger,
                 "Kernel changed the durable cancel action identity for order "
                 "%s; refusing to replace the retained identity",
                 order_id.c_str());
  } else if (!error.empty()) {
    if (retry) {
      RCLCPP_WARN(state->logger,
                  "Kernel cancel replay for order %s remains pending: %s",
                  order_id.c_str(), error.c_str());
    } else {
      RCLCPP_ERROR(state->logger,
                   "Kernel cancel replay for order %s was rejected: %s",
                   order_id.c_str(), error.c_str());
    }
  } else if (non_cancel_stop) {
    RCLCPP_INFO(state->logger,
                "RMF stop for order %s is not Kernel-owned cancellation; "
                "leaving vehicle control ownership unchanged",
                order_id.c_str());
  } else if (!terminal_status.empty()) {
    RCLCPP_INFO(state->logger,
                "Kernel order %s reached control terminal status %s; awaiting "
                "exact ACK position reconciliation before RMF release",
                order_id.c_str(), terminal_status.c_str());
  } else {
    RCLCPP_INFO(state->logger,
                "Replayed Kernel-owned cancel for order %s with stable action "
                "%s",
                order_id.c_str(), action_id.c_str());
  }
  if (drain_buffered_ack && !action_conflict) {
    drain_pending_control_states(state);
  }
}

void handle_stop(
    const std::shared_ptr<AdapterState>& state,
    const EasyFullControl::ConstActivityIdentifierPtr& activity) {
  bool retained = false;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->pending_navigation) {
      const auto pending_activity =
          state->pending_navigation->execution.identifier();
      if (activity && pending_activity && activity != pending_activity) {
        RCLCPP_WARN(state->logger,
                    "Ignoring stale RMF stop callback for another activity");
        return;
      }
      retain_control_identity_locked(*state, *state->pending_navigation);
      if (state->control_state &&
          state->control_state->vda_order_id ==
              state->pending_navigation->vda_order_id) {
        auto& control = *state->control_state;
        control.stopped_execution.emplace(
            std::move(state->pending_navigation->execution));
        control.rmf_stop_observed = true;
        control.cancel_probe_pending = true;
        retained = true;
      }
      state->pending_navigation.reset();
    } else if (state->control_state) {
      state->control_state->rmf_stop_observed = true;
      state->control_state->cancel_probe_pending = true;
      retained = true;
    }
  }

  RCLCPP_INFO(state->logger,
              retained
                  ? "RMF requested robot stop; retained committed VDA5050 "
                    "identity for a post-stop control ACK"
                  : "RMF requested robot stop before any committed VDA5050 "
                    "navigation identity existed");
  if (retained) {
    retry_kernel_cancel_replay(state);
  }
}

void fail_navigation_and_request_replan(
    const std::shared_ptr<AdapterState>& state, const std::string& reason) {
  RCLCPP_ERROR(state->logger,
               "%s; requesting an explicit RMF replan and releasing "
               "CommandExecution without reporting success",
               reason.c_str());
  const auto easy_handle = state->robot_handle.lock();
  if (!easy_handle) {
    RCLCPP_ERROR(state->logger,
                 "Cannot request RMF replan because the robot handle expired");
    return;
  }
  const auto update_handle = easy_handle->more();
  if (!update_handle) {
    RCLCPP_ERROR(state->logger,
                 "Cannot request RMF replan because the update handle is "
                 "unavailable");
    return;
  }
  try {
    update_handle->replan();
  } catch (const std::exception& error) {
    RCLCPP_ERROR(state->logger, "Failed to request RMF replan: %s",
                 error.what());
  }
}

void handle_navigation(const std::shared_ptr<AdapterState>& state,
                       EasyFullControl::Destination destination,
                       EasyFullControl::CommandExecution execution) {
  const auto destination_index = destination.graph_index();
  if (!destination_index) {
    fail_navigation_and_request_replan(
        state, "RMF navigation destination " + destination.name() +
                   " has no graph index");
    return;
  }

  amr::RmfNavigationIntent intent;
  const auto destination_name = destination.name();
  std::optional<std::string> local_failure;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->control_state &&
        (state->control_state->terminal_position_unresolved ||
         state->control_state->terminal_status == "MANUAL_REQUIRED")) {
      local_failure =
          "RMF robot is unavailable pending operator reconciliation of "
          "terminal cancellation state";
    } else if (state->pending_navigation) {
      local_failure =
          "RMF issued navigation while a VDA5050 order is active";
    }

    const auto task_id = local_failure
                             ? std::string{}
                             : (state->active_task_id.empty()
                                    ? state->latest_task_id
                                    : state->active_task_id);
    if (!local_failure && task_id.empty()) {
      local_failure =
          "RMF issued navigation before a task id was observed";
    }
    if (!local_failure && state->route_plan.task_id != task_id) {
      const auto task = state->task_by_id.find(task_id);
      if (task == state->task_by_id.end() || task->second.order_id.empty() ||
          task->second.final_rmf_waypoint.empty()) {
        local_failure =
            "RMF task " + task_id +
            " has no correlated Kernel order/runtime-map destination";
      } else {
        state->route_plan = amr::RmfRoutePlan{};
        state->route_plan.plan_id = "rmf_plan_" + task_id;
        state->route_plan.task_id = task_id;
        state->route_plan.order_id = task->second.order_id;
        state->route_plan.fleet_id = state->fleet_name;
        state->route_plan.vehicle_id = state->robot_name;
        state->route_plan.site_code = state->runtime_map->site_code;
        state->route_plan.map_version = state->runtime_map->map_version;
        state->route_plan.source_sha256 = state->runtime_map->source_sha256;
        state->route_plan.manifest_sha256 =
            state->runtime_map->manifest_sha256;
        state->route_plan.activation_generation = static_cast<long long>(
            state->runtime_map->activation_generation);
        state->next_navigation_sequence = 0;
      }
    }

    try {
      if (local_failure) {
        throw std::runtime_error(*local_failure);
      }
      auto fragment = plan_path(*state, *destination_index, destination.yaw());
      const auto navigation_sequence = state->next_navigation_sequence + 1;
      fragment.plan_id = state->route_plan.plan_id + "_command_" +
                         std::to_string(navigation_sequence);
      fragment.task_id = task_id;
      fragment.order_id = state->route_plan.order_id;
      fragment.fleet_id = state->fleet_name;
      fragment.vehicle_id = state->robot_name;
      normalize_fragment_boundary(state->route_plan, fragment);
      auto aggregate_route = state->route_plan;
      merge_path(aggregate_route, fragment);

      const auto task = state->task_by_id.find(task_id);
      if (task == state->task_by_id.end()) {
        throw std::runtime_error(
            "RMF task context disappeared while planning navigation");
      }
      const bool route_complete =
          fragment.waypoints.back().waypoint_name ==
          task->second.final_rmf_waypoint;
      intent.intent_id = task_id + ":" + std::to_string(navigation_sequence);
      intent.navigation_sequence = navigation_sequence;
      intent.route_complete = route_complete;
      intent.fragment_route = std::move(fragment);
      intent.aggregate_route = std::move(aggregate_route);
      const auto route_payload = append_route_metadata(
          amr::rmf_route_plan_to_json(intent.aggregate_route), intent);
      state->pending_navigation = PendingNavigation{
          std::move(execution),
          *destination_index,
          destination.yaw(),
          task_id,
          intent.fragment_route.waypoints.back().vda_node_id,
          static_cast<int>((intent.aggregate_route.waypoints.size() - 1) * 2),
          intent,
          route_payload,
          true,
          false,
          "vda_" + intent.aggregate_route.order_id,
          0,
          "",
          false,
          "",
          "",
          {},
      };
    } catch (const std::exception& error) {
      if (!local_failure) {
        local_failure =
            "Failed to create RMF navigation intent: " +
            std::string(error.what());
      }
    }
  }
  if (local_failure) {
    fail_navigation_and_request_replan(state, *local_failure);
    return;
  }

  const auto handoff = post_navigation_intent(*state, intent);
  std::optional<PendingNavigation> permanently_rejected_navigation;
  NavigationIntentReceipt receipt;
  std::string route_payload;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->pending_navigation ||
        state->pending_navigation->intent.intent_id != intent.intent_id) {
      return;
    }
    if (handoff.disposition == KernelHandoffDisposition::RetryableFailure ||
        (handoff.disposition == KernelHandoffDisposition::Accepted &&
         !handoff.navigation_receipt)) {
      state->pending_navigation->intent_handoff_in_flight = false;
      RCLCPP_ERROR(state->logger,
                   "Kernel navigation intent %s has no confirmed durable "
                   "delivery identity; the stable intent remains pending for "
                   "exact replay: %s",
                   intent.intent_id.c_str(), handoff.error.c_str());
      return;
    }
    if (handoff.disposition == KernelHandoffDisposition::PermanentFailure) {
      permanently_rejected_navigation.emplace(
          std::move(*state->pending_navigation));
      state->pending_navigation.reset();
    } else {
      receipt = *handoff.navigation_receipt;
      state->pending_navigation->vda_order_id = receipt.vda_order_id;
      state->pending_navigation->order_update_id = receipt.order_update_id;
      state->pending_navigation->outbox_message_id = receipt.message_id;
      route_payload = state->pending_navigation->route_payload;
    }
  }

  if (permanently_rejected_navigation) {
    fail_navigation_and_request_replan(
        state, "Kernel permanently rejected RMF navigation intent " +
                   intent.intent_id + ": " + handoff.error +
                   "; discarded the uncommitted route/sequence");
    return;
  }

  std_msgs::msg::String route_message;
  route_message.data = route_payload;
  state->route_publisher->publish(route_message);
  bool drain_buffered_states = false;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->pending_navigation ||
        state->pending_navigation->intent.intent_id != intent.intent_id) {
      return;
    }
    state->route_plan = state->pending_navigation->intent.aggregate_route;
    state->next_navigation_sequence =
        state->pending_navigation->intent.navigation_sequence;
    state->pending_navigation->intent_committed = true;
    state->pending_navigation->intent_handoff_in_flight = false;
    retain_control_identity_locked(*state, *state->pending_navigation);
    drain_buffered_states =
        !state->pending_navigation->buffered_states.empty();
  }
  RCLCPP_INFO(state->logger,
              "Kernel queued RMF navigation intent %s as VDA5050 update %d "
              "(%s) for destination %s",
              intent.intent_id.c_str(), receipt.order_update_id,
              receipt.message_id.c_str(), destination_name.c_str());

  if (drain_buffered_states) {
    drain_pending_states(state);
  }
}

void drain_pending_states(const std::shared_ptr<AdapterState>& state) {
  std::string intent_id;
  std::string payload;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->pending_navigation ||
        !state->pending_navigation->intent_committed ||
        state->pending_navigation->state_handoff_in_flight ||
        state->pending_navigation->buffered_states.empty()) {
      return;
    }
    auto& pending = *state->pending_navigation;
    pending.state_handoff_in_flight = true;
    intent_id = pending.intent.intent_id;
    payload = std::move(pending.buffered_states.front());
    pending.buffered_states.pop_front();
  }

  while (true) {
    const auto parsed = amr::parse_vda5050_state_json(payload);
    bool matches_pending_identity = false;
    if (parsed) {
      std::lock_guard<std::mutex> lock(state->mutex);
      matches_pending_identity =
          state->pending_navigation &&
          state->pending_navigation->intent.intent_id == intent_id &&
          parsed->manufacturer == state->manufacturer &&
          parsed->serial_number == state->serial_number &&
          parsed->order_id == state->pending_navigation->vda_order_id &&
          parsed->order_update_id ==
              state->pending_navigation->order_update_id;
    }
    if (!parsed) {
      RCLCPP_WARN(state->logger,
                  "Dropping an invalid buffered VDA5050 state payload");
    } else if (!matches_pending_identity) {
      RCLCPP_WARN(state->logger,
                  "Dropping a buffered VDA5050 state that no longer matches "
                  "navigation intent %s",
                  intent_id.c_str());
    } else {
      const auto handoff = post_vda_state(*state, payload);
      const auto kernel_order_status =
          handoff.disposition == KernelHandoffDisposition::Accepted
              ? order_status_from_response(handoff.response_body)
              : std::nullopt;
      if (handoff.disposition == KernelHandoffDisposition::RetryableFailure) {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->pending_navigation &&
            state->pending_navigation->intent.intent_id == intent_id) {
          auto& pending = *state->pending_navigation;
          pending.buffered_states.push_front(std::move(payload));
          pending.state_handoff_in_flight = false;
        }
        RCLCPP_ERROR(state->logger,
                     "Kernel did not acknowledge VDA5050 state; RMF "
                     "navigation intent %s remains pending for retry: %s",
                     intent_id.c_str(), handoff.error.c_str());
        return;
      }
      if (handoff.disposition == KernelHandoffDisposition::PermanentFailure) {
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          if (state->pending_navigation &&
              state->pending_navigation->intent.intent_id == intent_id) {
            state->pending_navigation->last_rejected_state_payload = payload;
          }
        }
        RCLCPP_ERROR(state->logger,
                     "Dropping VDA5050 state permanently rejected by Kernel "
                     "for navigation intent %s without emitting an RMF "
                     "execution event: %s",
                     intent_id.c_str(), handoff.error.c_str());
      } else {
        const bool kernel_cancel_requested =
            kernel_order_status &&
            *kernel_order_status == "CANCEL_REQUESTED";
        const bool kernel_control_terminal =
            kernel_order_status &&
            (*kernel_order_status == "CANCELED" ||
             *kernel_order_status == "MANUAL_REQUIRED");
        if (kernel_control_terminal) {
          {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->pending_navigation ||
                state->pending_navigation->intent.intent_id != intent_id) {
              return;
            }
            retain_control_identity_locked(*state,
                                           *state->pending_navigation);
            if (state->control_state) {
              state->control_state->last_applied_state_payload = payload;
            }
          }
          const bool reconciled = reconcile_and_apply_control_terminal(
              state, *parsed, *kernel_order_status);
          RCLCPP_INFO(
              state->logger,
              reconciled
                  ? "Kernel returned control terminal status %s while applying "
                    "navigation state; updated the exact terminal waypoint "
                    "before releasing RMF execution"
                  : "Kernel returned control terminal status %s while applying "
                    "navigation state; robot remains unavailable or was "
                    "decommissioned because its terminal waypoint was not "
                    "reconciled",
              kernel_order_status->c_str());
          return;
        }

        std::optional<EasyFullControl::RobotState> robot_state;
        EasyFullControl::ConstActivityIdentifierPtr activity;
        std::optional<EasyFullControl::CommandExecution> completed_execution;
        std::string event_payload;
        bool fragment_complete = false;
        bool route_complete = false;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          if (!state->pending_navigation ||
              state->pending_navigation->intent.intent_id != intent_id ||
              parsed->manufacturer != state->manufacturer ||
              parsed->serial_number != state->serial_number ||
              parsed->order_id != state->pending_navigation->vda_order_id ||
              parsed->order_update_id !=
                  state->pending_navigation->order_update_id) {
            return;
          }

          const auto* mapped =
              state->runtime_map->node_by_vda_node_id(parsed->last_node_id);
          const auto* waypoint =
              mapped ? state->graph->find_waypoint(mapped->rmf_waypoint_name)
                     : nullptr;
          if (!mapped || !waypoint) {
            state->pending_navigation->state_handoff_in_flight = false;
            RCLCPP_WARN(state->logger,
                        "VDA5050 state references node %s that is absent "
                        "from the active runtime map/RMF graph",
                        parsed->last_node_id.c_str());
            return;
          }

          fragment_complete =
              !kernel_cancel_requested && !parsed->has_errors &&
              parsed->last_node_id ==
                  state->pending_navigation->final_node_id &&
              parsed->last_node_sequence_id ==
                  state->pending_navigation->final_node_sequence_id;
          route_complete = fragment_complete &&
                           state->pending_navigation->intent.route_complete;
          const auto yaw = fragment_complete
                               ? state->pending_navigation->destination_yaw
                               : mapped->projected_theta;
          robot_state.emplace(
              state->runtime_map->projection.rmf_level_name,
              Eigen::Vector3d(mapped->projected_x, mapped->projected_y, yaw),
              1.0);
          activity = state->pending_navigation->execution.identifier();
          event_payload = execution_event_json(
              state->pending_navigation->task_id, *parsed, route_complete);
          state->pending_navigation->last_applied_state_payload = payload;

          if (fragment_complete) {
            const auto completed_task_id =
                state->pending_navigation->task_id;
            state->current_waypoint =
                state->pending_navigation->destination_waypoint;
            state->current_yaw = state->pending_navigation->destination_yaw;
            completed_execution.emplace(
                std::move(state->pending_navigation->execution));
            state->pending_navigation.reset();
            // Dispatch and navigation callbacks arrive on independent ROS
            // topics. Clear only the task that completed so a newer dispatch
            // observed before this final state cannot be erased.
            if (route_complete &&
                state->active_task_id == completed_task_id) {
              state->active_task_id.clear();
            }
          }
        }

        if (const auto handle = state->robot_handle.lock()) {
          handle->update(*robot_state, activity);
        }

        std_msgs::msg::String event_message;
        event_message.data = event_payload;
        state->execution_publisher->publish(event_message);
        RCLCPP_INFO(state->logger,
                    "Kernel acknowledged VDA5050 progress %s%s%s",
                    parsed->last_node_id.c_str(),
                    fragment_complete ? " (RMF navigation fragment complete)"
                                      : "",
                    kernel_cancel_requested
                        ? " (completion fenced by CANCEL_REQUESTED)"
                        : "");

        if (completed_execution) {
          completed_execution->finished();
          return;
        }
      }
    }

    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (!state->pending_navigation ||
          state->pending_navigation->intent.intent_id != intent_id) {
        return;
      }
      auto& pending = *state->pending_navigation;
      if (pending.buffered_states.empty()) {
        pending.state_handoff_in_flight = false;
        return;
      }
      payload = std::move(pending.buffered_states.front());
      pending.buffered_states.pop_front();
    }
  }
}

void drain_pending_control_states(
    const std::shared_ptr<AdapterState>& state) {
  std::string order_id;
  std::string vda_order_id;
  std::string action_id;
  std::string payload;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->control_state ||
        state->control_state->state_handoff_in_flight) {
      return;
    }
    auto& control = *state->control_state;
    auto next_payload = amr_rmf_adapter::take_buffered_control_ack(
        control.buffered_states, control.action_id);
    if (!next_payload) {
      // actionId discovery may still be in flight. The exact one-shot ACK must
      // remain at the front of the queue until it can be fenced safely.
      return;
    }
    control.state_handoff_in_flight = true;
    order_id = control.order_id;
    vda_order_id = control.vda_order_id;
    action_id = control.action_id;
    payload = std::move(*next_payload);
  }

  while (true) {
    const auto parsed = amr::parse_vda5050_state_json(payload);
    bool matches_control_identity = false;
    if (parsed) {
      std::lock_guard<std::mutex> lock(state->mutex);
      matches_control_identity =
          state->control_state &&
          state->control_state->action_id == action_id &&
          state->control_state->order_id == order_id &&
          state->control_state->vda_order_id == vda_order_id &&
          parsed->manufacturer == state->manufacturer &&
          parsed->serial_number == state->serial_number &&
          parsed->order_id == vda_order_id &&
          amr_rmf_adapter::classify_control_ack_identity(*parsed, action_id) ==
              amr_rmf_adapter::ControlAckIdentityMatch::Match;
    }

    bool retry_payload = false;
    if (!parsed) {
      RCLCPP_WARN(state->logger,
                  "Dropping an invalid buffered VDA5050 control state");
    } else if (!matches_control_identity) {
      RCLCPP_WARN(state->logger,
                  "Dropping a VDA5050 control state that no longer matches "
                  "the retained order identity %s/%d",
                  vda_order_id.c_str(), parsed->order_update_id);
    } else {
      auto handoff = post_vda_state(*state, payload);
      std::optional<std::string> order_status;
      if (handoff.disposition == KernelHandoffDisposition::Accepted) {
        order_status = order_status_from_response(handoff.response_body);
      } else if (handoff.http_status == 409) {
        // A lost HTTP response can leave Kernel terminal while an exact ACK
        // replay is now fenced as non-current. Resolve that uncertainty from
        // the authoritative order snapshot before dropping anything.
        try {
          const auto snapshot = state->kernel_http->get(
              "/api/v1/transport-orders/" + order_id);
          if (snapshot.status == 200) {
            const auto observed = order_status_from_response(snapshot.body);
            if (observed && (*observed == "CANCELED" ||
                             *observed == "MANUAL_REQUIRED")) {
              order_status = observed;
              handoff.disposition = KernelHandoffDisposition::Accepted;
            } else if (!observed) {
              handoff.disposition =
                  KernelHandoffDisposition::RetryableFailure;
              handoff.error += "; terminal snapshot omitted order status";
            }
          } else if (snapshot.status == 408 || snapshot.status == 425 ||
                     snapshot.status == 429 ||
                     (snapshot.status >= 500 && snapshot.status < 600)) {
            handoff.disposition = KernelHandoffDisposition::RetryableFailure;
            handoff.error += "; terminal snapshot returned retryable HTTP ";
            handoff.error += std::to_string(snapshot.status);
          }
        } catch (const std::exception& exception) {
          handoff.disposition = KernelHandoffDisposition::RetryableFailure;
          handoff.error += "; terminal snapshot failed: ";
          handoff.error += exception.what();
        }
      }

      if (handoff.disposition == KernelHandoffDisposition::RetryableFailure) {
        retry_payload = true;
        RCLCPP_WARN(state->logger,
                    "Kernel did not acknowledge VDA5050 control state for "
                    "order %s; retaining the exact payload: %s",
                    order_id.c_str(), handoff.error.c_str());
      } else if (handoff.disposition ==
                 KernelHandoffDisposition::PermanentFailure) {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->control_state &&
            state->control_state->order_id == order_id &&
            state->control_state->vda_order_id == vda_order_id) {
          state->control_state->last_rejected_state_payload = payload;
        }
        RCLCPP_ERROR(state->logger,
                     "Dropping VDA5050 control state permanently rejected by "
                     "Kernel for order %s: %s",
                     order_id.c_str(), handoff.error.c_str());
      } else if (!order_status) {
        retry_payload = true;
        RCLCPP_WARN(state->logger,
                    "Kernel accepted VDA5050 control state for order %s but "
                    "omitted the resulting order status; replaying exactly",
                    order_id.c_str());
      } else {
        const bool terminal = *order_status == "CANCELED" ||
                              *order_status == "MANUAL_REQUIRED";
        std::string expected_action_id;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          if (state->control_state &&
              state->control_state->order_id == order_id &&
              state->control_state->vda_order_id == vda_order_id) {
            expected_action_id = state->control_state->action_id;
          }
        }
        bool has_matching_terminal_cancel_state = false;
        for (const auto& action_state : parsed->instant_action_states) {
          has_matching_terminal_cancel_state =
              has_matching_terminal_cancel_state ||
              (!expected_action_id.empty() &&
               action_state.action_id == expected_action_id &&
               (action_state.action_type.empty() ||
                action_state.action_type == "cancelOrder") &&
               (action_state.action_status == "FINISHED" ||
                action_state.action_status == "FAILED"));
        }
        // If the stable action identity is not known locally yet, Kernel is
        // the authority. Never let an unrelated action's terminal state cause
        // an exact cancel payload to be replayed forever.
        if (has_matching_terminal_cancel_state && !terminal) {
          retry_payload = true;
          RCLCPP_WARN(state->logger,
                      "Kernel did not reach a terminal order state after a "
                      "terminal cancel ACK for order %s; replaying exactly",
                      order_id.c_str());
        } else {
          bool reconciled = true;
          {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->control_state ||
                state->control_state->order_id != order_id ||
                state->control_state->vda_order_id != vda_order_id) {
              return;
            }
            state->control_state->last_applied_state_payload = payload;
          }
          if (terminal) {
            reconciled = reconcile_and_apply_control_terminal(
                state, *parsed, *order_status);
          }
          RCLCPP_INFO(
              state->logger,
              reconciled
                  ? "Kernel acknowledged VDA5050 control state for order %s "
                    "(%s)"
                  : "Kernel acknowledged VDA5050 control state for order %s "
                    "(%s), but RMF terminal position required "
                    "decommissioning or remains unresolved",
              order_id.c_str(), order_status->c_str());
        }
      }
    }

    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (!state->control_state ||
          state->control_state->order_id != order_id ||
          state->control_state->vda_order_id != vda_order_id) {
        return;
      }
      auto& control = *state->control_state;
      if (retry_payload) {
        control.buffered_states.push_front(std::move(payload));
        control.state_handoff_in_flight = false;
        return;
      }
      auto next_payload = amr_rmf_adapter::take_buffered_control_ack(
          control.buffered_states, control.action_id);
      if (!next_payload) {
        control.state_handoff_in_flight = false;
        return;
      }
      action_id = control.action_id;
      payload = std::move(*next_payload);
    }
  }
}

void handle_vda_state(const std::shared_ptr<AdapterState>& state,
                      const std::string& payload) {
  constexpr std::size_t kMaxBufferedStates = 64;
  const auto parsed = amr::parse_vda5050_state_json(payload);
  if (!parsed) {
    RCLCPP_WARN(state->logger, "Ignoring invalid VDA5050 state payload");
    return;
  }

  if (!parsed->instant_action_states.empty()) {
    bool queued = false;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (state->control_state &&
          (!state->control_state->action_id.empty() ||
           state->control_state->rmf_stop_observed ||
           state->control_state->cancel_probe_pending ||
           state->control_state->cancel_replay_in_flight) &&
          parsed->manufacturer == state->manufacturer &&
          parsed->serial_number == state->serial_number &&
          parsed->order_id == state->control_state->vda_order_id &&
          payload != state->control_state->last_applied_state_payload &&
          payload != state->control_state->last_rejected_state_payload) {
        bool action_matches = false;
        for (const auto& action_state : parsed->instant_action_states) {
          action_matches =
              action_matches ||
              ((state->control_state->action_id.empty() ||
                action_state.action_id == state->control_state->action_id) &&
               (action_state.action_type.empty() ||
                action_state.action_type == "cancelOrder"));
        }
        if (action_matches) {
          auto& queue = state->control_state->buffered_states;
          if (queue.size() >= kMaxBufferedStates) {
            queue.pop_front();
            RCLCPP_WARN(state->logger,
                        "VDA5050 control state buffer is full; dropping its "
                        "oldest entry");
          }
          if (queue.empty() || queue.back() != payload) {
            queue.push_back(payload);
          }
          queued = true;
        }
      }
    }
    if (queued) {
      drain_pending_control_states(state);
      return;
    }
  }

  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->pending_navigation ||
        parsed->manufacturer != state->manufacturer ||
        parsed->serial_number != state->serial_number ||
        parsed->order_id != state->pending_navigation->vda_order_id) {
      return;
    }
    auto& pending = *state->pending_navigation;
    if (payload == pending.last_applied_state_payload ||
        payload == pending.last_rejected_state_payload) {
      return;
    }
    if (pending.intent_committed &&
        parsed->order_update_id != pending.order_update_id) {
      return;
    }
    if (pending.buffered_states.size() >= kMaxBufferedStates) {
      pending.buffered_states.pop_front();
      RCLCPP_WARN(state->logger,
                  "VDA5050 state buffer is full; dropping its oldest entry");
    }
    if (pending.buffered_states.empty() ||
        pending.buffered_states.back() != payload) {
      pending.buffered_states.push_back(payload);
    }
  }

  drain_pending_states(state);
}

void retry_pending_kernel_handoffs(
    const std::shared_ptr<AdapterState>& state) {
  retry_kernel_cancel_replay(state);
  drain_pending_control_states(state);

  std::optional<amr::RmfNavigationIntent> intent_to_retry;
  bool retry_states = false;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->pending_navigation) {
      return;
    }
    auto& pending = *state->pending_navigation;
    if (!pending.intent_committed && !pending.intent_handoff_in_flight) {
      pending.intent_handoff_in_flight = true;
      intent_to_retry = pending.intent;
    } else if (pending.intent_committed &&
               !pending.state_handoff_in_flight &&
               !pending.buffered_states.empty()) {
      retry_states = true;
    }
  }

  if (intent_to_retry) {
    const auto handoff = post_navigation_intent(*state, *intent_to_retry);
    std::optional<PendingNavigation> permanently_rejected_navigation;
    NavigationIntentReceipt receipt;
    std::string route_payload;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (!state->pending_navigation ||
          state->pending_navigation->intent.intent_id !=
              intent_to_retry->intent_id) {
        return;
      }
      auto& pending = *state->pending_navigation;
      if (handoff.disposition == KernelHandoffDisposition::RetryableFailure ||
          (handoff.disposition == KernelHandoffDisposition::Accepted &&
           !handoff.navigation_receipt)) {
        pending.intent_handoff_in_flight = false;
        return;
      }
      if (handoff.disposition == KernelHandoffDisposition::PermanentFailure) {
        permanently_rejected_navigation.emplace(std::move(pending));
        state->pending_navigation.reset();
      } else {
        receipt = *handoff.navigation_receipt;
        pending.vda_order_id = receipt.vda_order_id;
        pending.order_update_id = receipt.order_update_id;
        pending.outbox_message_id = receipt.message_id;
        route_payload = pending.route_payload;
      }
    }

    if (permanently_rejected_navigation) {
      fail_navigation_and_request_replan(
          state,
          "Kernel permanently rejected retried RMF navigation intent " +
              intent_to_retry->intent_id + ": " + handoff.error +
              "; discarded the uncommitted route/sequence");
      return;
    }

    std_msgs::msg::String route_message;
    route_message.data = route_payload;
    state->route_publisher->publish(route_message);
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (!state->pending_navigation ||
          state->pending_navigation->intent.intent_id !=
              intent_to_retry->intent_id) {
        return;
      }
      state->route_plan = state->pending_navigation->intent.aggregate_route;
      state->next_navigation_sequence =
          state->pending_navigation->intent.navigation_sequence;
      state->pending_navigation->intent_committed = true;
      state->pending_navigation->intent_handoff_in_flight = false;
      retain_control_identity_locked(*state, *state->pending_navigation);
      retry_states = !state->pending_navigation->buffered_states.empty();
    }
    RCLCPP_INFO(state->logger,
                "Retry recovered Kernel navigation intent %s as update %d",
                intent_to_retry->intent_id.c_str(),
                receipt.order_update_id);
  }

  if (retry_states) {
    drain_pending_states(state);
  }
}

}  // namespace

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  try {
    const auto adapter = rmf_fleet_adapter::agv::Adapter::make(
        "mhs_rmf_easy_full_control_adapter", rclcpp::NodeOptions(),
        rmf_traffic::time::from_seconds(10.0));
    if (!adapter) {
      throw std::runtime_error("RMF schedule node was not discovered");
    }

    const auto node = adapter->node();
    const auto package_share =
        ament_index_cpp::get_package_share_directory("amr_rmf_adapter");
    const auto config_file = node->declare_parameter<std::string>(
        "config_file", package_share + "/config/mhs_fleet.yaml");
    const auto runtime_map_manifest = node->declare_parameter<std::string>(
        "runtime_map_manifest",
        package_share + "/maps/mvp-simple/manifest.json");
    const auto expected_manifest_sha256 =
        node->declare_parameter<std::string>(
            "map_manifest_sha256",
            AMR_DEFAULT_RUNTIME_MAP_MANIFEST_SHA256);
    const auto nav_graph_override = node->declare_parameter<std::string>(
        "nav_graph_file", "");
    const auto map_activation_generation =
        node->declare_parameter<std::int64_t>("map_activation_generation", 1);
    const auto robot_name =
        node->declare_parameter<std::string>("robot_name", "sim_amr_001");
    const auto initial_waypoint =
        node->declare_parameter<std::string>("initial_waypoint", "PARK-01");
    const auto pickup_waypoint =
        node->declare_parameter<std::string>("pickup_waypoint", "");
    const auto final_waypoint =
        node->declare_parameter<std::string>("final_waypoint", "");
    const auto manufacturer =
        node->declare_parameter<std::string>("manufacturer", "demo");
    const auto serial_number =
        node->declare_parameter<std::string>("serial_number", "sim-001");
    const auto vda_topic_prefix = node->declare_parameter<std::string>(
        "vda_topic_prefix", "vda5050/v3");
    const auto kernel_base_url = node->declare_parameter<std::string>(
        "kernel_base_url", "http://127.0.0.1:8080");
    const auto kernel_http_timeout_ms =
        node->declare_parameter<int>("kernel_http_timeout_ms", 5000);
    const auto kernel_http_max_attempts =
        node->declare_parameter<int>("kernel_http_max_attempts", 3);
    const auto kernel_retry_period_ms =
        node->declare_parameter<int>("kernel_retry_period_ms", 500);
    if (kernel_http_max_attempts < 1 || kernel_http_max_attempts > 10) {
      throw std::invalid_argument(
          "kernel_http_max_attempts must be between 1 and 10");
    }
    if (kernel_retry_period_ms < 50 || kernel_retry_period_ms > 60000) {
      throw std::invalid_argument(
          "kernel_retry_period_ms must be between 50 and 60000");
    }
    if (map_activation_generation <= 0) {
      throw std::invalid_argument(
          "map_activation_generation must be greater than zero");
    }

    auto runtime_map = std::make_shared<amr::RuntimeMapBundle>(
        amr::load_runtime_map_bundle(runtime_map_manifest));
    if (expected_manifest_sha256.empty() ||
        runtime_map->manifest_sha256 != expected_manifest_sha256) {
      throw std::invalid_argument(
          "runtime map manifest SHA-256 does not match the deployment "
          "anchor");
    }
    runtime_map->activation_generation =
        static_cast<std::uint64_t>(map_activation_generation);
    const auto nav_graph_file = runtime_map->artifacts.rmf_nav_graph.string();
    if (!nav_graph_override.empty() &&
        std::filesystem::weakly_canonical(nav_graph_override) !=
            std::filesystem::weakly_canonical(
                runtime_map->artifacts.rmf_nav_graph)) {
      throw std::invalid_argument(
          "nav_graph_file override must identify the RMF graph declared by "
          "runtime_map_manifest");
    }

    auto config = EasyFullControl::FleetConfiguration::from_config_files(
        config_file, nav_graph_file);
    if (!config) {
      throw std::runtime_error("failed to load RMF fleet configuration");
    }
    const auto robot_config = config->get_known_robot_configuration(robot_name);
    if (!robot_config) {
      throw std::runtime_error("robot is missing from RMF fleet configuration");
    }
    validate_runtime_graph(*config->graph(), *runtime_map);
    const auto* initial_mapping =
        resolve_runtime_node_reference(*runtime_map, initial_waypoint);
    const auto* initial = initial_mapping
                              ? config->graph()->find_waypoint(
                                    initial_mapping->rmf_waypoint_name)
                              : nullptr;
    if (!initial_mapping || !initial) {
      throw std::runtime_error(
          "initial waypoint is missing from runtime map/RMF graph: " +
          initial_waypoint);
    }
    for (const auto& legacy_reference : {pickup_waypoint, final_waypoint}) {
      if (!legacy_reference.empty() &&
          !resolve_runtime_node_reference(*runtime_map, legacy_reference)) {
        throw std::runtime_error(
            "legacy pickup/final waypoint parameter is absent from runtime "
            "map: " +
            legacy_reference);
      }
    }
    if (!pickup_waypoint.empty() || !final_waypoint.empty()) {
      RCLCPP_WARN(node->get_logger(),
                  "pickup_waypoint/final_waypoint parameters are deprecated; "
                  "task destinations are resolved from each RMF BidNotice "
                  "through the active runtime map");
    }

    const auto state = std::make_shared<AdapterState>();
    state->fleet_name = config->fleet_name();
    state->robot_name = robot_name;
    state->manufacturer = manufacturer;
    state->serial_number = serial_number;
    state->runtime_map = runtime_map;
    state->graph = config->graph();
    state->traits = config->vehicle_traits();
    state->logger = node->get_logger();
    state->kernel_http = std::make_shared<amr::SimpleHttpClient>(
        kernel_base_url, kernel_http_timeout_ms);
    state->kernel_http_max_attempts = kernel_http_max_attempts;
    state->current_waypoint = initial->index();
    state->current_yaw = initial_mapping->projected_theta;
    state->route_publisher = node->create_publisher<std_msgs::msg::String>(
        "mhs/rmf/route_plans",
        rclcpp::QoS(rclcpp::KeepLast(10)).reliable().transient_local());
    state->execution_publisher = node->create_publisher<std_msgs::msg::String>(
        "mhs/rmf/execution_events",
        rclcpp::QoS(rclcpp::KeepLast(20)).reliable().transient_local());
    state->vda_state_subscription =
        node->create_subscription<std_msgs::msg::String>(
            vehicle_topic(vda_topic_prefix, manufacturer, serial_number,
                          "state"),
            rclcpp::QoS(10).reliable(),
            [state](const std_msgs::msg::String::SharedPtr message) {
              handle_vda_state(state, message->data);
            });
    state->kernel_retry_timer = node->create_wall_timer(
        std::chrono::milliseconds(kernel_retry_period_ms),
        [state]() { retry_pending_kernel_handoffs(state); });

    const auto task_qos = rclcpp::ServicesQoS().reliable();
    state->bid_notice_subscription =
        node->create_subscription<rmf_task_msgs::msg::BidNotice>(
            "rmf_task/bid_notice", task_qos,
            [state](const rmf_task_msgs::msg::BidNotice::SharedPtr notice) {
              TaskContext context;
              try {
                context = task_context_from_bid(notice->request,
                                                *state->runtime_map);
              } catch (const std::exception& error) {
                RCLCPP_ERROR(state->logger,
                             "Rejecting RMF BidNotice context for task %s: %s",
                             notice->task_id.c_str(), error.what());
                return;
              }
              std::lock_guard<std::mutex> lock(state->mutex);
              state->latest_task_id = notice->task_id;
              state->task_by_id[notice->task_id] = std::move(context);
            });
    state->dispatch_subscription =
        node->create_subscription<rmf_task_msgs::msg::DispatchCommand>(
            "rmf_task/dispatch_request",
            rclcpp::ServicesQoS()
                .keep_last(20)
                .reliable()
                .transient_local(),
            [state](
                const rmf_task_msgs::msg::DispatchCommand::SharedPtr command) {
              if (command->fleet_name != state->fleet_name) {
                return;
              }
              std::lock_guard<std::mutex> lock(state->mutex);
              state->active_task_id = command->task_id;
            });

    const auto fleet = adapter->add_easy_fleet(*config);
    if (!fleet) {
      throw std::runtime_error("failed to add RMF EasyFullControl fleet");
    }
    const auto handle = fleet->add_robot(
        robot_name,
        EasyFullControl::RobotState(
            runtime_map->projection.rmf_level_name,
            Eigen::Vector3d(initial_mapping->projected_x,
                            initial_mapping->projected_y,
                            initial_mapping->projected_theta),
            1.0),
        *robot_config,
        EasyFullControl::RobotCallbacks(
            [state](EasyFullControl::Destination destination,
                    EasyFullControl::CommandExecution execution) {
              handle_navigation(state, std::move(destination),
                                std::move(execution));
            },
            [state](EasyFullControl::ConstActivityIdentifierPtr activity) {
              handle_stop(state, activity);
            },
            [state](const std::string& category, const nlohmann::json&,
                    rmf_fleet_adapter::agv::RobotUpdateHandle::ActionExecution
                        execution) {
              RCLCPP_INFO(state->logger, "Completing simulated RMF action %s",
                          category.c_str());
              execution.finished();
            }));
    if (!handle) {
      throw std::runtime_error("failed to add robot to RMF fleet");
    }
    state->robot_handle = handle;

    RCLCPP_INFO(node->get_logger(),
                "RMF/VDA5050 adapter ready for %s/%s (%s/%s), Kernel=%s, "
                "runtimeMap=%s/%s manifest=%s generation=%lld",
                state->fleet_name.c_str(), state->robot_name.c_str(),
                state->manufacturer.c_str(), state->serial_number.c_str(),
                kernel_base_url.c_str(), runtime_map->site_code.c_str(),
                runtime_map->map_version.c_str(),
                runtime_map->manifest_sha256.c_str(),
                static_cast<long long>(runtime_map->activation_generation));
    adapter->start().wait();
  } catch (const std::exception& error) {
    std::cerr << "RMF EasyFullControl adapter failed: " << error.what()
              << std::endl;
    rclcpp::shutdown();
    return 1;
  }

  rclcpp::shutdown();
  return 0;
}
