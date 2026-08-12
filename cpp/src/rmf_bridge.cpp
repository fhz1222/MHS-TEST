#include "amr/rmf_bridge.hpp"

#include <cctype>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "amr/json.hpp"

namespace amr {

namespace {

bool is_available_for_rmf(const Vehicle& vehicle) {
  return vehicle.connection_status == ConnectionStatus::Online &&
         vehicle.status == VehicleStatus::Idle &&
         vehicle.current_order_id.empty();
}

std::tuple<double, double, double, std::string> rmf_pose(
    const std::string& location_code) {
  if (location_code == "PARK-01") {
    return {0.0, 0.0, 0.0, "F1"};
  }
  if (location_code == "PICK-01") {
    return {5.0, 0.0, 0.0, "F1"};
  }
  if (location_code == "LIFT-F1") {
    return {10.0, 0.0, 0.0, "F1"};
  }
  if (location_code == "LIFT-F2") {
    return {10.0, 0.0, 0.0, "F2"};
  }
  if (location_code == "DROP-01") {
    return {15.0, 0.0, 0.0, "F2"};
  }
  return {0.0, 0.0, 0.0, "F1"};
}

std::string rmf_waypoint_name(const std::string& location_code) {
  std::string result;
  result.reserve(location_code.size());
  for (const char ch : location_code) {
    if (ch == '-') {
      result.push_back('_');
    } else {
      result.push_back(static_cast<char>(std::tolower(ch)));
    }
  }
  return result;
}

RmfWaypointPlan waypoint_for(const std::string& location_code) {
  const auto [x, y, yaw, floor] = rmf_pose(location_code);
  return RmfWaypointPlan{
      rmf_waypoint_name(location_code),
      "N-" + location_code,
      location_code,
      floor,
      x,
      y,
      yaw,
  };
}

std::pair<std::string, double> lane_for(const std::string& start,
                                        const std::string& end) {
  if (start == "PARK-01" && end == "PICK-01") {
    return {"E-PARK-01-PICK-01", 1.2};
  }
  if (start == "PICK-01" && end == "LIFT-F1") {
    return {"E-PICK-01-LIFT-F1", 1.0};
  }
  if (start == "LIFT-F1" && end == "LIFT-F2") {
    return {"E-LIFT-F1-LIFT-F2", 0.5};
  }
  if (start == "LIFT-F2" && end == "DROP-01") {
    return {"E-LIFT-F2-DROP-01", 1.0};
  }
  return {"E-" + start + "-" + end, 1.0};
}

std::vector<std::string> path_codes_for_order(const RmfTaskRequest& request) {
  if (request.pickup_location_code == "PICK-01" &&
      request.dropoff_location_code == "DROP-01") {
    return {"PARK-01", "PICK-01", "LIFT-F1", "LIFT-F2", "DROP-01"};
  }
  return {request.pickup_location_code, request.dropoff_location_code};
}

RmfRoutePlan build_demo_rmf_plan(const RmfTaskRequest& request,
                                 const Vehicle& vehicle,
                                 const std::string& task_id) {
  RmfRoutePlan plan;
  plan.plan_id = "rmf_plan_" + request.order_id;
  plan.task_id = task_id;
  plan.order_id = request.order_id;
  plan.fleet_id = vehicle.fleet_id;
  plan.vehicle_id = vehicle.vehicle_id;

  const auto path_codes = path_codes_for_order(request);
  for (const auto& code : path_codes) {
    plan.waypoints.push_back(waypoint_for(code));
  }

  for (std::size_t index = 0; index + 1 < path_codes.size(); ++index) {
    const auto [edge_id, max_speed] =
        lane_for(path_codes[index], path_codes[index + 1]);
    plan.lanes.push_back(RmfLanePlan{
        rmf_waypoint_name(path_codes[index]) + "_to_" +
            rmf_waypoint_name(path_codes[index + 1]),
        edge_id,
        "N-" + path_codes[index],
        "N-" + path_codes[index + 1],
        max_speed,
    });
  }

  return plan;
}

std::string route_plan_to_json_impl(const RmfRoutePlan& plan) {
  std::ostringstream out;
  out << "{"
      << "\"planId\":" << quote(plan.plan_id) << ","
      << "\"taskId\":" << quote(plan.task_id) << ","
      << "\"orderId\":" << quote(plan.order_id) << ","
      << "\"fleetId\":" << quote(plan.fleet_id) << ","
      << "\"vehicleId\":" << quote(plan.vehicle_id);
  const bool has_runtime_map_identity =
      !plan.site_code.empty() || !plan.map_version.empty() ||
      !plan.source_sha256.empty() || !plan.manifest_sha256.empty() ||
      plan.activation_generation != 0;
  if (has_runtime_map_identity) {
    out << ",\"siteCode\":" << quote(plan.site_code)
        << ",\"mapVersion\":" << quote(plan.map_version)
        << ",\"sourceSha256\":" << quote(plan.source_sha256)
        << ",\"manifestSha256\":" << quote(plan.manifest_sha256)
        << ",\"activationGeneration\":" << plan.activation_generation;
  }
  out << ",\"waypoints\":[";
  for (std::size_t index = 0; index < plan.waypoints.size(); ++index) {
    if (index > 0) {
      out << ",";
    }
    const auto& waypoint = plan.waypoints[index];
    out << "{"
        << "\"waypointName\":" << quote(waypoint.waypoint_name) << ","
        << "\"vdaNodeId\":" << quote(waypoint.vda_node_id) << ","
        << "\"locationCode\":" << quote(waypoint.location_code) << ","
        << "\"floorCode\":" << quote(waypoint.floor_code) << ","
        << "\"x\":" << waypoint.x << ","
        << "\"y\":" << waypoint.y << ","
        << "\"yaw\":" << waypoint.yaw << ","
        << "\"mapId\":" << quote(waypoint.map_id)
        << "}";
  }
  out << "],\"lanes\":[";
  for (std::size_t index = 0; index < plan.lanes.size(); ++index) {
    if (index > 0) {
      out << ",";
    }
    const auto& lane = plan.lanes[index];
    out << "{"
        << "\"laneName\":" << quote(lane.lane_name) << ","
        << "\"vdaEdgeId\":" << quote(lane.vda_edge_id) << ","
        << "\"startVdaNodeId\":" << quote(lane.start_vda_node_id) << ","
        << "\"endVdaNodeId\":" << quote(lane.end_vda_node_id) << ","
        << "\"maxSpeed\":" << lane.max_speed
        << "}";
  }
  out << "]}";
  return out.str();
}

std::optional<std::size_t> json_value_start(const std::string& payload,
                                            const std::string& key,
                                            const std::size_t from = 0) {
  const auto token = quote(key);
  const auto key_position = payload.find(token, from);
  if (key_position == std::string::npos) {
    return std::nullopt;
  }
  const auto colon = payload.find(':', key_position + token.size());
  if (colon == std::string::npos) {
    return std::nullopt;
  }
  for (auto index = colon + 1; index < payload.size(); ++index) {
    if (!std::isspace(static_cast<unsigned char>(payload[index]))) {
      return index;
    }
  }
  return std::nullopt;
}

std::optional<std::string> json_string_at(const std::string& payload,
                                          std::size_t index) {
  if (index >= payload.size() || payload[index] != '"') {
    return std::nullopt;
  }
  std::ostringstream out;
  for (++index; index < payload.size(); ++index) {
    const auto character = payload[index];
    if (character == '"') {
      return out.str();
    }
    if (character == '\\' && index + 1 < payload.size()) {
      out << payload[++index];
      continue;
    }
    out << character;
  }
  return std::nullopt;
}

std::optional<std::string> json_string_value(const std::string& payload,
                                             const std::string& key) {
  const auto start = json_value_start(payload, key);
  if (!start) {
    return std::nullopt;
  }
  return json_string_at(payload, *start);
}

std::optional<double> json_double_value(const std::string& payload,
                                        const std::string& key) {
  const auto start = json_value_start(payload, key);
  if (!start) {
    return std::nullopt;
  }
  auto end = *start;
  while (end < payload.size()) {
    const auto character = payload[end];
    if (!std::isdigit(static_cast<unsigned char>(character)) &&
        character != '-' && character != '+' && character != '.' &&
        character != 'e' && character != 'E') {
      break;
    }
    ++end;
  }
  if (end == *start) {
    return std::nullopt;
  }
  try {
    return std::stod(payload.substr(*start, end - *start));
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::optional<bool> json_bool_value(const std::string& payload,
                                    const std::string& key) {
  const auto start = json_value_start(payload, key);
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

std::optional<int> json_int_value(const std::string& payload,
                                  const std::string& key) {
  const auto value = json_double_value(payload, key);
  if (!value || !std::isfinite(*value) || std::floor(*value) != *value ||
      *value < static_cast<double>(std::numeric_limits<int>::min()) ||
      *value > static_cast<double>(std::numeric_limits<int>::max())) {
    return std::nullopt;
  }
  return static_cast<int>(*value);
}

std::optional<std::string> json_object_value(const std::string& payload,
                                             const std::string& key) {
  const auto start = json_value_start(payload, key);
  if (!start || payload[*start] != '{') {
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
      continue;
    }
    if (character == '{') {
      ++depth;
      continue;
    }
    if (character == '}') {
      --depth;
      if (depth == 0) {
        return payload.substr(*start, index - *start + 1);
      }
    }
  }
  return std::nullopt;
}

std::optional<std::vector<std::string>> json_object_array(
    const std::string& payload, const std::string& key) {
  const auto array_start = json_value_start(payload, key);
  if (!array_start || payload[*array_start] != '[') {
    return std::nullopt;
  }

  std::vector<std::string> objects;
  std::optional<std::size_t> object_start;
  int object_depth = 0;
  int array_depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (auto index = *array_start; index < payload.size(); ++index) {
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
      continue;
    }
    if (character == '[') {
      ++array_depth;
      continue;
    }
    if (character == ']') {
      --array_depth;
      if (array_depth == 0) {
        return objects;
      }
      continue;
    }
    if (array_depth != 1) {
      continue;
    }
    if (character == '{') {
      if (object_depth == 0) {
        object_start = index;
      }
      ++object_depth;
      continue;
    }
    if (character == '}') {
      if (object_depth <= 0 || !object_start) {
        return std::nullopt;
      }
      --object_depth;
      if (object_depth == 0) {
        objects.push_back(
            payload.substr(*object_start, index - *object_start + 1));
        object_start.reset();
      }
    }
  }
  return std::nullopt;
}

}  // namespace

std::string to_string(const RmfTaskKind kind) {
  switch (kind) {
    case RmfTaskKind::PickupDropoff:
      return "PICKUP_DROPOFF";
    case RmfTaskKind::Move:
      return "MOVE";
    case RmfTaskKind::Charge:
      return "CHARGE";
    case RmfTaskKind::Wait:
      return "WAIT";
  }
  return "UNKNOWN";
}

std::string to_string(const RmfTaskStatus status) {
  switch (status) {
    case RmfTaskStatus::Submitted:
      return "SUBMITTED";
    case RmfTaskStatus::Awarded:
      return "AWARDED";
    case RmfTaskStatus::Executing:
      return "EXECUTING";
    case RmfTaskStatus::Completed:
      return "COMPLETED";
    case RmfTaskStatus::Failed:
      return "FAILED";
    case RmfTaskStatus::Canceled:
      return "CANCELED";
  }
  return "UNKNOWN";
}

RmfTaskRequest build_rmf_task_request(const TransportOrder& order) {
  const auto& pickup = order.pickup_rmf_waypoint_name.empty()
                           ? order.pickup_location_code
                           : order.pickup_rmf_waypoint_name;
  const auto& dropoff = order.dropoff_rmf_waypoint_name.empty()
                            ? order.dropoff_location_code
                            : order.dropoff_rmf_waypoint_name;
  return RmfTaskRequest{
      "rmf_req_" + order.order_id,
      order.order_id,
      RmfTaskKind::PickupDropoff,
      pickup,
      dropoff,
      order.priority,
  };
}

std::string rmf_route_plan_to_json(const RmfRoutePlan& plan) {
  return route_plan_to_json_impl(plan);
}

std::optional<RmfRoutePlan> parse_rmf_route_plan_json(
    const std::string& payload) {
  RmfRoutePlan plan;
  plan.plan_id = json_string_value(payload, "planId").value_or("");
  plan.task_id = json_string_value(payload, "taskId").value_or("");
  plan.order_id = json_string_value(payload, "orderId").value_or("");
  plan.fleet_id = json_string_value(payload, "fleetId").value_or("");
  plan.vehicle_id = json_string_value(payload, "vehicleId").value_or("");
  const auto site_code = json_string_value(payload, "siteCode");
  const auto map_version = json_string_value(payload, "mapVersion");
  const auto source_sha256 = json_string_value(payload, "sourceSha256");
  const auto manifest_sha256 = json_string_value(payload, "manifestSha256");
  const auto activation_generation =
      json_int_value(payload, "activationGeneration");
  const bool has_runtime_map_identity =
      site_code || map_version || source_sha256 || manifest_sha256 ||
      activation_generation;
  if (has_runtime_map_identity &&
      (!site_code || site_code->empty() || !map_version ||
       map_version->empty() || !source_sha256 || source_sha256->empty() ||
       !manifest_sha256 || manifest_sha256->empty() ||
       !activation_generation || *activation_generation <= 0)) {
    return std::nullopt;
  }
  if (has_runtime_map_identity) {
    plan.site_code = *site_code;
    plan.map_version = *map_version;
    plan.source_sha256 = *source_sha256;
    plan.manifest_sha256 = *manifest_sha256;
    plan.activation_generation = *activation_generation;
  }
  const auto waypoint_objects = json_object_array(payload, "waypoints");
  const auto lane_objects = json_object_array(payload, "lanes");
  if (plan.plan_id.empty() || plan.task_id.empty() || plan.order_id.empty() ||
      plan.fleet_id.empty() || plan.vehicle_id.empty() || !waypoint_objects ||
      waypoint_objects->empty() || !lane_objects) {
    return std::nullopt;
  }

  for (const auto& object : *waypoint_objects) {
    const auto waypoint_name = json_string_value(object, "waypointName");
    const auto vda_node_id = json_string_value(object, "vdaNodeId");
    const auto location_code = json_string_value(object, "locationCode");
    const auto floor_code = json_string_value(object, "floorCode");
    const auto x = json_double_value(object, "x");
    const auto y = json_double_value(object, "y");
    const auto yaw = json_double_value(object, "yaw");
    const auto map_id = json_string_value(object, "mapId");
    if (!waypoint_name || !vda_node_id || !location_code || !floor_code ||
        !x || !y || !yaw || (has_runtime_map_identity && !map_id)) {
      return std::nullopt;
    }
    plan.waypoints.push_back(RmfWaypointPlan{
        *waypoint_name,
        *vda_node_id,
        *location_code,
        *floor_code,
        *x,
        *y,
        *yaw,
        map_id.value_or("default"),
    });
  }

  for (const auto& object : *lane_objects) {
    const auto lane_name = json_string_value(object, "laneName");
    const auto edge_id = json_string_value(object, "vdaEdgeId");
    const auto start_node = json_string_value(object, "startVdaNodeId");
    const auto end_node = json_string_value(object, "endVdaNodeId");
    const auto max_speed = json_double_value(object, "maxSpeed");
    if (!lane_name || !edge_id || !start_node || !end_node || !max_speed) {
      return std::nullopt;
    }
    plan.lanes.push_back(RmfLanePlan{
        *lane_name,
        *edge_id,
        *start_node,
        *end_node,
        *max_speed,
    });
  }
  return plan;
}

std::string build_rmf_dispatch_api_request_json(
    const RmfTaskRequest& request,
    const std::int64_t unix_millis_request_time,
    const std::string& requester,
    const std::string& fleet_name) {
  if (request.kind != RmfTaskKind::PickupDropoff) {
    throw std::invalid_argument(
        "real RMF API mapping currently supports pickup/dropoff only");
  }
  if (request.request_id.empty() || request.order_id.empty() ||
      request.pickup_location_code.empty() ||
      request.dropoff_location_code.empty()) {
    throw std::invalid_argument(
        "RMF request id, order id, pickup and dropoff are required");
  }

  const auto go_to_phase = [](const std::string& waypoint) {
    return "{\"activity\":{\"category\":\"go_to_place\","
           "\"description\":{\"one_of\":[{\"waypoint\":" +
           quote(waypoint) + "}]}}}";
  };

  std::ostringstream out;
  out << "{\"type\":\"dispatch_task_request\",\"request\":{"
      << "\"category\":\"compose\","
      << "\"description\":{"
      << "\"category\":\"mhs_pickup_dropoff\","
      << "\"detail\":" << quote(request.order_id) << ","
      << "\"phases\":["
      << go_to_phase(request.pickup_location_code) << ","
      << go_to_phase(request.dropoff_location_code) << "]},"
      << "\"unix_millis_request_time\":" << unix_millis_request_time << ","
      << "\"unix_millis_earliest_start_time\":"
      << unix_millis_request_time << ","
      << "\"requester\":" << quote(requester) << ","
      << "\"labels\":["
      << quote("mhs_order_id=" + request.order_id) << ","
      << quote("mhs_request_id=" + request.request_id) << ","
      << quote("mhs_priority=" + std::to_string(request.priority)) << "]";
  if (!fleet_name.empty()) {
    out << ",\"fleet_name\":" << quote(fleet_name);
  }
  out << "}}";
  return out.str();
}

std::string rmf_task_request_to_json(const RmfTaskRequest& request) {
  std::ostringstream out;
  out << "{"
      << "\"requestId\":" << quote(request.request_id) << ","
      << "\"orderId\":" << quote(request.order_id) << ","
      << "\"kind\":" << quote(to_string(request.kind)) << ","
      << "\"pickupLocationCode\":"
      << quote(request.pickup_location_code) << ","
      << "\"dropoffLocationCode\":"
      << quote(request.dropoff_location_code) << ","
      << "\"priority\":" << request.priority << "}";
  return out.str();
}

std::optional<RmfTaskSubmission> parse_rmf_task_submission_json(
    const std::string& payload) {
  const auto accepted = json_bool_value(payload, "accepted");
  const auto status_text = json_string_value(payload, "status");
  if (!accepted || !status_text) {
    return std::nullopt;
  }

  RmfTaskStatus status;
  if (*status_text == "SUBMITTED") {
    status = RmfTaskStatus::Submitted;
  } else if (*status_text == "AWARDED") {
    status = RmfTaskStatus::Awarded;
  } else if (*status_text == "EXECUTING") {
    status = RmfTaskStatus::Executing;
  } else if (*status_text == "COMPLETED") {
    status = RmfTaskStatus::Completed;
  } else if (*status_text == "FAILED") {
    status = RmfTaskStatus::Failed;
  } else if (*status_text == "CANCELED") {
    status = RmfTaskStatus::Canceled;
  } else {
    return std::nullopt;
  }

  RmfTaskSubmission submission;
  submission.accepted = *accepted;
  submission.task_id = json_string_value(payload, "taskId").value_or("");
  submission.status = status;
  submission.assigned_vehicle_id =
      json_string_value(payload, "assignedVehicleId").value_or("");
  submission.message = json_string_value(payload, "message").value_or("");

  if (!submission.accepted) {
    if (submission.status != RmfTaskStatus::Failed &&
        submission.status != RmfTaskStatus::Canceled) {
      return std::nullopt;
    }
    return submission;
  }
  if (submission.status != RmfTaskStatus::Awarded &&
      submission.status != RmfTaskStatus::Executing) {
    return std::nullopt;
  }
  if (submission.task_id.empty() || submission.assigned_vehicle_id.empty()) {
    return std::nullopt;
  }

  const auto route_payload = json_object_value(payload, "routePlan");
  if (!route_payload) {
    return std::nullopt;
  }
  submission.route_plan = parse_rmf_route_plan_json(*route_payload);
  if (!submission.route_plan) {
    return std::nullopt;
  }
  return submission;
}

std::optional<RmfNavigationIntent> parse_rmf_navigation_intent_json(
    const std::string& payload) {
  const auto intent_id = json_string_value(payload, "intentId");
  const auto navigation_sequence =
      json_int_value(payload, "navigationSequence");
  const auto route_complete = json_bool_value(payload, "routeComplete");
  const auto fragment_payload = json_object_value(payload, "fragmentRoute");
  const auto aggregate_payload = json_object_value(payload, "aggregateRoute");
  if (!intent_id || intent_id->empty() || !navigation_sequence ||
      *navigation_sequence <= 0 || !route_complete || !fragment_payload ||
      !aggregate_payload) {
    return std::nullopt;
  }

  const auto fragment = parse_rmf_route_plan_json(*fragment_payload);
  const auto aggregate = parse_rmf_route_plan_json(*aggregate_payload);
  if (!fragment || !aggregate) {
    return std::nullopt;
  }
  return RmfNavigationIntent{
      *intent_id,
      *navigation_sequence,
      *route_complete,
      *fragment,
      *aggregate,
  };
}

RmfTaskSubmission InMemoryRmfTaskClient::submit_task(
    const RmfTaskRequest& request,
    const std::vector<Vehicle>& candidate_vehicles) {
  for (const auto& vehicle : candidate_vehicles) {
    if (!is_available_for_rmf(vehicle)) {
      continue;
    }

    const auto task_id = "rmf_task_" + request.order_id;
    return RmfTaskSubmission{
        true,
        task_id,
        RmfTaskStatus::Awarded,
        vehicle.vehicle_id,
        "task awarded by in-memory RMF client",
        build_demo_rmf_plan(request, vehicle, task_id),
    };
  }

  return RmfTaskSubmission{
      false,
      "",
      RmfTaskStatus::Failed,
      "",
      "no online idle candidate vehicle",
      std::nullopt,
  };
}

bool InMemoryRmfTaskClient::cancel_task(const std::string& task_id) {
  if (task_id.empty()) {
    return false;
  }
  canceled_task_ids_.push_back(task_id);
  return true;
}

const std::vector<std::string>& InMemoryRmfTaskClient::canceled_task_ids()
    const {
  return canceled_task_ids_;
}

RouteSegment convert_rmf_plan_to_route_segment(
  const RmfRoutePlan& plan, const TransportOrder& order,
    const Vehicle& vehicle) {
  RouteSegment segment;
  // RMF task/plan ids may restart from zero when the dispatcher process is
  // recreated. The business order id is cross-process unique and remains
  // stable across replans of the same order.
  segment.segment_id = "seg_" + order.order_id;
  segment.order_id = order.order_id;
  segment.vehicle_id = vehicle.vehicle_id;
  segment.manufacturer = vehicle.manufacturer;
  segment.serial_number = vehicle.serial_number;
  segment.vda_order_id = "vda_" + order.order_id;
  segment.order_update_id = 1;
  segment.site_code = plan.site_code;
  segment.map_version = plan.map_version;
  segment.source_sha256 = plan.source_sha256;
  segment.manifest_sha256 = plan.manifest_sha256;
  segment.activation_generation = plan.activation_generation;

  std::optional<std::size_t> pickup_index;
  std::optional<std::size_t> dropoff_index;
  for (std::size_t index = 0; index < plan.waypoints.size(); ++index) {
    if (!pickup_index &&
        plan.waypoints[index].location_code == order.pickup_location_code) {
      pickup_index = index;
    }
  }
  if (pickup_index) {
    for (std::size_t index = *pickup_index; index < plan.waypoints.size();
         ++index) {
      if (plan.waypoints[index].location_code ==
          order.dropoff_location_code) {
        dropoff_index = index;
      }
    }
  }

  for (std::size_t index = 0; index < plan.waypoints.size(); ++index) {
    const auto& waypoint = plan.waypoints[index];
    RouteNode node;
    node.node_id = waypoint.vda_node_id;
    node.sequence_id = static_cast<int>(index * 2);
    node.x = waypoint.x;
    node.y = waypoint.y;
    node.theta = waypoint.yaw;
    node.released = true;
    node.map_id = waypoint.map_id;
    node.location_code = waypoint.location_code;
    if (pickup_index && index == *pickup_index) {
      node.actions.push_back({"pick", "act_pick_" + order.order_id, "HARD"});
    }
    if (dropoff_index && index == *dropoff_index) {
      node.actions.push_back({"drop", "act_drop_" + order.order_id, "HARD"});
    }
    segment.nodes.push_back(std::move(node));
  }

  for (std::size_t index = 0; index < plan.lanes.size(); ++index) {
    const auto& lane = plan.lanes[index];
    RouteEdge edge;
    edge.edge_id = lane.vda_edge_id;
    edge.sequence_id = static_cast<int>(index * 2 + 1);
    edge.start_node_id = lane.start_vda_node_id;
    edge.end_node_id = lane.end_vda_node_id;
    edge.released = true;
    edge.max_speed = lane.max_speed;
    segment.edges.push_back(std::move(edge));
  }

  return segment;
}

std::string rmf_task_submission_to_json(
    const RmfTaskSubmission& submission) {
  std::ostringstream out;
  out << "{"
      << "\"accepted\":" << bool_json(submission.accepted) << ","
      << "\"taskId\":" << quote(submission.task_id) << ","
      << "\"status\":" << quote(to_string(submission.status)) << ","
      << "\"assignedVehicleId\":" << quote(submission.assigned_vehicle_id)
      << ","
      << "\"message\":" << quote(submission.message) << ","
      << "\"routePlan\":";
  if (submission.route_plan) {
    out << rmf_route_plan_to_json(*submission.route_plan);
  } else {
    out << "null";
  }
  out << "}";
  return out.str();
}

std::string rmf_navigation_intent_to_json(
    const RmfNavigationIntent& intent) {
  std::ostringstream out;
  out << "{"
      << "\"intentId\":" << quote(intent.intent_id) << ","
      << "\"navigationSequence\":" << intent.navigation_sequence << ","
      << "\"routeComplete\":" << bool_json(intent.route_complete) << ","
      << "\"fragmentRoute\":"
      << rmf_route_plan_to_json(intent.fragment_route) << ","
      << "\"aggregateRoute\":"
      << rmf_route_plan_to_json(intent.aggregate_route)
      << "}";
  return out.str();
}

}  // namespace amr
