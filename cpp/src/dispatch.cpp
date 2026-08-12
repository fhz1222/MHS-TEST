#include "amr/dispatch.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <utility>

#include <unistd.h>

#include "amr/json.hpp"
#include "amr/vda5050.hpp"

namespace amr {

namespace {

std::atomic<std::uint64_t> next_id{1};

std::tuple<double, double, double> waypoint_pose(const std::string& code) {
  if (code == "PARK-01") {
    return {0.0, 0.0, 0.0};
  }
  if (code == "PICK-01") {
    return {5.0, 0.0, 0.0};
  }
  if (code == "LIFT-F1") {
    return {10.0, 0.0, 0.0};
  }
  if (code == "LIFT-F2") {
    return {10.0, 0.0, 0.0};
  }
  if (code == "DROP-01") {
    return {15.0, 0.0, 0.0};
  }
  return {0.0, 0.0, 0.0};
}

std::pair<std::string, double> lane_info(const std::string& start,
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

std::vector<std::string> demo_path_codes(const TransportOrder& order) {
  if (order.pickup_location_code == "PICK-01" &&
      order.dropoff_location_code == "DROP-01") {
    return {"PARK-01", "PICK-01", "LIFT-F1", "LIFT-F2", "DROP-01"};
  }
  return {order.pickup_location_code, order.dropoff_location_code};
}

}  // namespace

std::string make_id(const std::string& prefix) {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  const auto epoch_micros =
      std::chrono::duration_cast<std::chrono::microseconds>(now).count();
  return prefix + "_" + std::to_string(epoch_micros) + "_" +
         std::to_string(static_cast<unsigned long>(::getpid())) + "_" +
         std::to_string(next_id.fetch_add(1, std::memory_order_relaxed));
}

std::string to_string(const TransportOrderStatus status) {
  switch (status) {
    case TransportOrderStatus::Created:
      return "CREATED";
    case TransportOrderStatus::Accepted:
      return "ACCEPTED";
    case TransportOrderStatus::Dispatching:
      return "DISPATCHING";
    case TransportOrderStatus::Assigned:
      return "ASSIGNED";
    case TransportOrderStatus::GoingToPickup:
      return "GOING_TO_PICKUP";
    case TransportOrderStatus::Picking:
      return "PICKING";
    case TransportOrderStatus::GoingToDropoff:
      return "GOING_TO_DROPOFF";
    case TransportOrderStatus::Dropping:
      return "DROPPING";
    case TransportOrderStatus::Completed:
      return "COMPLETED";
    case TransportOrderStatus::PauseRequested:
      return "PAUSE_REQUESTED";
    case TransportOrderStatus::Paused:
      return "PAUSED";
    case TransportOrderStatus::ResumeRequested:
      return "RESUME_REQUESTED";
    case TransportOrderStatus::CancelRequested:
      return "CANCEL_REQUESTED";
    case TransportOrderStatus::Canceled:
      return "CANCELED";
    case TransportOrderStatus::Failed:
      return "FAILED";
    case TransportOrderStatus::Recovering:
      return "RECOVERING";
    case TransportOrderStatus::ManualRequired:
      return "MANUAL_REQUIRED";
  }
  return "UNKNOWN";
}

std::string to_string(const VehicleStatus status) {
  switch (status) {
    case VehicleStatus::Idle:
      return "IDLE";
    case VehicleStatus::Executing:
      return "EXECUTING";
    case VehicleStatus::GoingToPickup:
      return "GOING_TO_PICKUP";
    case VehicleStatus::Picking:
      return "PICKING";
    case VehicleStatus::GoingToDropoff:
      return "GOING_TO_DROPOFF";
    case VehicleStatus::Dropping:
      return "DROPPING";
    case VehicleStatus::Charging:
      return "CHARGING";
    case VehicleStatus::Paused:
      return "PAUSED";
    case VehicleStatus::Offline:
      return "OFFLINE";
    case VehicleStatus::Error:
      return "ERROR";
    case VehicleStatus::Maintenance:
      return "MAINTENANCE";
    case VehicleStatus::ManualRequired:
      return "MANUAL_REQUIRED";
  }
  return "UNKNOWN";
}

std::string to_string(const ConnectionStatus status) {
  switch (status) {
    case ConnectionStatus::Online:
      return "ONLINE";
    case ConnectionStatus::Unstable:
      return "UNSTABLE";
    case ConnectionStatus::Offline:
      return "OFFLINE";
  }
  return "UNKNOWN";
}

std::string to_string(const ControlCommandType type) {
  switch (type) {
    case ControlCommandType::CancelOrder:
      return "CANCEL_ORDER";
    case ControlCommandType::StartPause:
      return "START_PAUSE";
    case ControlCommandType::StopPause:
      return "STOP_PAUSE";
  }
  return "UNKNOWN";
}

std::string to_string(const ControlRequestScope scope) {
  switch (scope) {
    case ControlRequestScope::Order:
      return "ORDER";
    case ControlRequestScope::Vehicle:
      return "VEHICLE";
  }
  return "UNKNOWN";
}

std::string to_string(const ControlCommandStatus status) {
  switch (status) {
    case ControlCommandStatus::Requested:
      return "REQUESTED";
    case ControlCommandStatus::Finished:
      return "FINISHED";
    case ControlCommandStatus::Failed:
      return "FAILED";
    case ControlCommandStatus::Superseded:
      return "SUPERSEDED";
  }
  return "UNKNOWN";
}

TransportOrder make_demo_transport_order() {
  TransportOrder order;
  order.order_id = make_id("to");
  order.external_order_id = "WMS-20260802-0001";
  order.source_system = "WMS";
  order.pickup_location_code = "PICK-01";
  order.dropoff_location_code = "DROP-01";
  order.priority = 50;
  order.status = TransportOrderStatus::Accepted;
  return order;
}

Vehicle make_demo_vehicle() {
  Vehicle vehicle;
  vehicle.vehicle_id = "sim_amr_001";
  vehicle.fleet_id = "sim_fleet";
  vehicle.code = "SIM-AMR-001";
  vehicle.manufacturer = "demo";
  vehicle.serial_number = "sim-001";
  vehicle.model = "sim-amr";
  vehicle.status = VehicleStatus::Idle;
  vehicle.connection_status = ConnectionStatus::Online;
  return vehicle;
}

std::vector<TaskStep> build_task_steps(const TransportOrder& order) {
  return {
      {make_id("step"), order.order_id, 1, "MOVE", "PENDING",
       order.pickup_location_code, "MOVE_TO_PICKUP"},
      {make_id("step"), order.order_id, 2, "PICK", "PENDING",
       order.pickup_location_code, "PICK"},
      {make_id("step"), order.order_id, 3, "MOVE", "PENDING",
       order.dropoff_location_code, "MOVE_TO_DROPOFF"},
      {make_id("step"), order.order_id, 4, "DROP", "PENDING",
       order.dropoff_location_code, "DROP"},
  };
}

RouteSegment build_demo_route_segment(const TransportOrder& order,
                                      const Vehicle& vehicle) {
  RouteSegment segment;
  segment.segment_id = make_id("seg");
  segment.order_id = order.order_id;
  segment.vehicle_id = vehicle.vehicle_id;
  segment.manufacturer = vehicle.manufacturer;
  segment.serial_number = vehicle.serial_number;
  segment.vda_order_id = "vda_" + order.order_id;
  segment.order_update_id = 1;

  const auto codes = demo_path_codes(order);
  for (std::size_t index = 0; index < codes.size(); ++index) {
    const auto& code = codes[index];
    const auto [x, y, theta] = waypoint_pose(code);
    RouteNode node;
    node.node_id = "N-" + code;
    node.sequence_id = static_cast<int>(index * 2);
    node.x = x;
    node.y = y;
    node.theta = theta;
    if (code == order.pickup_location_code) {
      node.actions.push_back({"pick", make_id("act_pick"), "HARD"});
    }
    if (code == order.dropoff_location_code) {
      node.actions.push_back({"drop", make_id("act_drop"), "HARD"});
    }
    segment.nodes.push_back(node);
  }

  for (std::size_t index = 0; index + 1 < codes.size(); ++index) {
    const auto [edge_id, max_speed] = lane_info(codes[index], codes[index + 1]);
    RouteEdge edge;
    edge.edge_id = edge_id;
    edge.sequence_id = static_cast<int>(index * 2 + 1);
    edge.start_node_id = "N-" + codes[index];
    edge.end_node_id = "N-" + codes[index + 1];
    edge.max_speed = max_speed;
    segment.edges.push_back(edge);
  }

  return segment;
}

DispatchResult dispatch_dry_run(const TransportOrder& order,
                                const Vehicle& vehicle) {
  DispatchResult result;
  result.order = order;
  result.vehicle = vehicle;
  result.task_steps = build_task_steps(order);
  result.route_segment = build_demo_route_segment(order, vehicle);
  result.vda_order_json = build_vda5050_order_json(result.route_segment);
  result.publish_topic = vda_order_topic(result.route_segment);

  result.order.status = TransportOrderStatus::Assigned;
  result.order.assigned_vehicle_id = vehicle.vehicle_id;
  result.order.current_step = "MOVE_TO_PICKUP";
  result.order.current_node_id = result.route_segment.nodes.front().node_id;
  result.order.current_node_sequence_id =
      result.route_segment.nodes.front().sequence_id;
  result.order.total_steps = static_cast<int>(result.task_steps.size());
  result.vehicle.status = VehicleStatus::Executing;
  result.vehicle.current_order_id = order.order_id;

  return result;
}

TransportOrder complete_order_from_state(TransportOrder order,
                                         const VdaState& state) {
  if (state.has_errors) {
    order.status = TransportOrderStatus::Failed;
    order.current_step = "VDA_STATE_ERROR";
    return order;
  }

  order.status = TransportOrderStatus::Completed;
  order.current_step = "COMPLETED";
  order.current_node_id = state.last_node_id;
  order.current_node_sequence_id = state.last_node_sequence_id;
  order.completed_steps = order.total_steps;
  return order;
}

std::string transport_order_to_json(const TransportOrder& order) {
  std::ostringstream out;
  out << "{"
      << "\"orderId\":" << quote(order.order_id) << ","
      << "\"externalOrderId\":" << quote(order.external_order_id) << ","
      << "\"sourceSystem\":" << quote(order.source_system) << ","
      << "\"pickupLocationCode\":" << quote(order.pickup_location_code) << ","
      << "\"dropoffLocationCode\":" << quote(order.dropoff_location_code) << ","
      << "\"siteCode\":" << quote(order.site_code) << ",";
  if (!order.map_version.empty() && !order.source_sha256.empty() &&
      !order.manifest_sha256.empty() && order.activation_generation > 0) {
    out << "\"mapVersion\":" << quote(order.map_version) << ","
        << "\"sourceSha256\":" << quote(order.source_sha256) << ","
        << "\"manifestSha256\":" << quote(order.manifest_sha256) << ","
        << "\"mapActivationGeneration\":" << order.activation_generation
        << ",";
  }
  out
      << "\"status\":" << quote(to_string(order.status)) << ","
      << "\"assignedVehicleId\":" << quote(order.assigned_vehicle_id) << ","
      << "\"priority\":" << order.priority << ","
      << "\"progress\":{"
      << "\"currentStep\":" << quote(order.current_step) << ","
      << "\"currentNodeId\":" << quote(order.current_node_id) << ","
      << "\"currentNodeSequenceId\":"
      << order.current_node_sequence_id << ","
      << "\"completedSteps\":" << order.completed_steps << ","
      << "\"totalSteps\":" << order.total_steps << "}"
      << "}";
  return out.str();
}

std::string dispatch_result_to_json(const DispatchResult& result) {
  std::ostringstream out;
  out << "{"
      << "\"order\":" << transport_order_to_json(result.order) << ","
      << "\"rmfTaskId\":" << quote(result.rmf_task_id) << ","
      << "\"rmfPlanId\":" << quote(result.rmf_plan_id) << ","
      << "\"routeComplete\":"
      << bool_json(result.route_segment.completes_order) << ","
      << "\"publishTopic\":" << quote(result.publish_topic) << ","
      << "\"vdaOrder\":" << result.vda_order_json
      << "}";
  return out.str();
}

}  // namespace amr
