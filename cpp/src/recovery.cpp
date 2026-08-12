#include "amr/recovery.hpp"

#include <algorithm>
#include <optional>
#include <sstream>
#include <stdexcept>

#include "amr/json.hpp"

namespace amr {

namespace {

std::string internal_order_id_from_vda_order_id(
    const std::string& vda_order_id) {
  const std::string prefix = "vda_";
  if (vda_order_id.rfind(prefix, 0) == 0) {
    return vda_order_id.substr(prefix.size());
  }
  return vda_order_id;
}

bool route_contains_node(const DispatchResult& dispatch,
                         const std::string& node_id,
                         const int node_sequence_id) {
  return std::any_of(
      dispatch.route_segment.nodes.begin(), dispatch.route_segment.nodes.end(),
      [&node_id, node_sequence_id](const RouteNode& node) {
        return node.node_id == node_id &&
               node.sequence_id == node_sequence_id;
      });
}

std::optional<int> unique_route_node_sequence(
    const DispatchResult& dispatch, const std::string& node_id) {
  std::optional<int> sequence;
  for (const auto& node : dispatch.route_segment.nodes) {
    if (node.node_id != node_id) {
      continue;
    }
    if (sequence) {
      return std::nullopt;
    }
    sequence = node.sequence_id;
  }
  return sequence;
}

bool is_terminal_order_status(const TransportOrderStatus status) {
  return status == TransportOrderStatus::Completed ||
         status == TransportOrderStatus::Canceled;
}

std::string primary_error_type(const VdaState& state) {
  if (!state.error_types.empty()) {
    return state.error_types.front();
  }
  if (state.has_errors) {
    return "UNKNOWN_VDA_ERROR";
  }
  return "";
}

}  // namespace

std::string to_string(const VehicleHeartbeatTransition transition) {
  switch (transition) {
    case VehicleHeartbeatTransition::None:
      return "NONE";
    case VehicleHeartbeatTransition::MarkUnstable:
      return "MARK_UNSTABLE";
    case VehicleHeartbeatTransition::MarkOffline:
      return "MARK_OFFLINE";
  }
  return "UNKNOWN";
}

std::string to_string(const ReconnectDecision decision) {
  switch (decision) {
    case ReconnectDecision::Ignored:
      return "IGNORED";
    case ReconnectDecision::AutoResume:
      return "AUTO_RESUME";
    case ReconnectDecision::ReissueOrderUpdate:
      return "REISSUE_ORDER_UPDATE";
    case ReconnectDecision::ManualRequired:
      return "MANUAL_REQUIRED";
  }
  return "UNKNOWN";
}

std::string to_string(const TaskFailureDecision decision) {
  switch (decision) {
    case TaskFailureDecision::Ignored:
      return "IGNORED";
    case TaskFailureDecision::RetrySameVehicle:
      return "RETRY_SAME_VEHICLE";
    case TaskFailureDecision::ReplanRoute:
      return "REPLAN_ROUTE";
    case TaskFailureDecision::ReassignVehicle:
      return "REASSIGN_VEHICLE";
    case TaskFailureDecision::WaitDevice:
      return "WAIT_DEVICE";
    case TaskFailureDecision::ManualRequired:
      return "MANUAL_REQUIRED";
  }
  return "UNKNOWN";
}

VehicleHeartbeatAssessment assess_vehicle_heartbeat(
    const Vehicle& vehicle, const std::chrono::milliseconds time_since_last_state,
    const VehicleHeartbeatPolicy& policy) {
  if (policy.unstable_after.count() <= 0 ||
      policy.offline_after <= policy.unstable_after) {
    throw std::invalid_argument(
        "heartbeat policy requires 0 < unstable_after < offline_after");
  }

  VehicleHeartbeatAssessment assessment;
  assessment.age = time_since_last_state;
  assessment.target_connection_status = vehicle.connection_status;

  if (time_since_last_state >= policy.offline_after) {
    if (vehicle.connection_status == ConnectionStatus::Offline) {
      assessment.reason = "ALREADY_OFFLINE";
      return assessment;
    }
    assessment.transition = VehicleHeartbeatTransition::MarkOffline;
    assessment.target_connection_status = ConnectionStatus::Offline;
    assessment.reason = "STATE_HEARTBEAT_OFFLINE";
    return assessment;
  }

  if (time_since_last_state >= policy.unstable_after) {
    if (vehicle.connection_status == ConnectionStatus::Online) {
      assessment.transition = VehicleHeartbeatTransition::MarkUnstable;
      assessment.target_connection_status = ConnectionStatus::Unstable;
      assessment.reason = "STATE_HEARTBEAT_UNSTABLE";
      return assessment;
    }
    assessment.reason = "ALREADY_NOT_ONLINE";
    return assessment;
  }

  assessment.reason = "HEALTHY";
  return assessment;
}

ReconnectAssessment assess_reconnected_vda_state(
    const Vehicle& vehicle, const TransportOrder& order,
    const DispatchResult& dispatch, const VdaState& state) {
  ReconnectAssessment assessment;
  assessment.vehicle_id = vehicle.vehicle_id;
  assessment.order_id = order.order_id;

  if (vehicle.manufacturer != state.manufacturer ||
      vehicle.serial_number != state.serial_number) {
    assessment.decision = ReconnectDecision::Ignored;
    assessment.reason = "VDA_IDENTITY_MISMATCH";
    return assessment;
  }

  if (is_terminal_order_status(order.status)) {
    assessment.decision = ReconnectDecision::Ignored;
    assessment.reason = "ORDER_ALREADY_TERMINAL";
    return assessment;
  }

  const auto state_order_id =
      internal_order_id_from_vda_order_id(state.order_id);
  if (state_order_id != order.order_id ||
      dispatch.route_segment.order_id != order.order_id) {
    assessment.decision = ReconnectDecision::Ignored;
    assessment.reason = "RECONNECT_ORDER_MISMATCH";
    return assessment;
  }

  if (!order.assigned_vehicle_id.empty() &&
      order.assigned_vehicle_id != vehicle.vehicle_id) {
    assessment.decision = ReconnectDecision::Ignored;
    assessment.reason = "RECONNECT_ASSIGNED_VEHICLE_MISMATCH";
    return assessment;
  }
  if (!vehicle.current_order_id.empty() &&
      vehicle.current_order_id != order.order_id) {
    assessment.decision = ReconnectDecision::Ignored;
    assessment.reason = "RECONNECT_VEHICLE_ORDER_MISMATCH";
    return assessment;
  }

  if (dispatch.route_segment.vehicle_id != vehicle.vehicle_id ||
      dispatch.route_segment.manufacturer != state.manufacturer ||
      dispatch.route_segment.serial_number != state.serial_number) {
    assessment.decision = ReconnectDecision::Ignored;
    assessment.reason = "RECONNECT_ROUTE_VEHICLE_MISMATCH";
    return assessment;
  }

  if (state.last_node_id.empty() ||
      !route_contains_node(dispatch, state.last_node_id,
                           state.last_node_sequence_id)) {
    assessment.decision = ReconnectDecision::ManualRequired;
    assessment.reason = "RECONNECT_NODE_NOT_IN_ROUTE";
    return assessment;
  }

  if (!order.current_node_id.empty()) {
    const auto current_sequence =
        order.current_node_sequence_id >= 0
            ? (route_contains_node(dispatch, order.current_node_id,
                                   order.current_node_sequence_id)
                   ? std::optional<int>{order.current_node_sequence_id}
                   : std::nullopt)
            : unique_route_node_sequence(dispatch, order.current_node_id);
    if (!current_sequence) {
      assessment.decision = ReconnectDecision::ManualRequired;
      assessment.reason = order.current_node_sequence_id >= 0
                              ? "RECONNECT_CURRENT_NODE_NOT_IN_ROUTE"
                              : "RECONNECT_CURRENT_NODE_AMBIGUOUS";
      return assessment;
    }
    if (state.last_node_sequence_id < *current_sequence) {
      assessment.decision = ReconnectDecision::ManualRequired;
      assessment.reason = "RECONNECT_NODE_BEHIND";
      return assessment;
    }
  }

  if (state.has_errors) {
    assessment.decision = ReconnectDecision::ManualRequired;
    assessment.reason = "RECONNECT_STATE_HAS_ERRORS";
    return assessment;
  }

  if (vehicle.loaded && order.status == TransportOrderStatus::ManualRequired) {
    assessment.decision = ReconnectDecision::ManualRequired;
    assessment.reason = "RECONNECT_LOAD_REQUIRES_MANUAL_CONFIRMATION";
    return assessment;
  }

  if (state.order_update_id < dispatch.route_segment.order_update_id) {
    assessment.decision = ReconnectDecision::ReissueOrderUpdate;
    assessment.reason = "RECONNECT_ORDER_UPDATE_BEHIND";
    return assessment;
  }
  if (state.order_update_id > dispatch.route_segment.order_update_id) {
    assessment.decision = ReconnectDecision::ManualRequired;
    assessment.reason = "RECONNECT_ORDER_UPDATE_AHEAD";
    return assessment;
  }

  assessment.decision = ReconnectDecision::AutoResume;
  assessment.reason = "RECONNECT_AUTO_RESUME";
  return assessment;
}

TaskFailureAssessment assess_task_failure_from_vda_state(
    const Vehicle& vehicle, const TransportOrder& order,
    const DispatchResult& dispatch, const VdaState& state) {
  TaskFailureAssessment assessment;
  assessment.vehicle_id = vehicle.vehicle_id;
  assessment.order_id = order.order_id;
  assessment.error_type = primary_error_type(state);

  if (!state.has_errors) {
    assessment.decision = TaskFailureDecision::Ignored;
    assessment.reason = "NO_VDA_ERRORS";
    return assessment;
  }

  if (is_terminal_order_status(order.status)) {
    assessment.decision = TaskFailureDecision::Ignored;
    assessment.reason = "ORDER_ALREADY_TERMINAL";
    return assessment;
  }

  if (vehicle.manufacturer != state.manufacturer ||
      vehicle.serial_number != state.serial_number ||
      dispatch.route_segment.vehicle_id != vehicle.vehicle_id ||
      dispatch.route_segment.order_id != order.order_id) {
    assessment.decision = TaskFailureDecision::ManualRequired;
    assessment.reason = "TASK_FAILURE_CONTEXT_MISMATCH";
    return assessment;
  }

  if (assessment.error_type == "PICK_FAILED") {
    if (vehicle.loaded) {
      assessment.decision = TaskFailureDecision::ManualRequired;
      assessment.reason = "TASK_FAILURE_PICK_FAILED_LOAD_CONFLICT";
      return assessment;
    }
    assessment.decision = TaskFailureDecision::RetrySameVehicle;
    assessment.reason = "TASK_FAILURE_PICK_FAILED_RETRY_SAME_VEHICLE";
    return assessment;
  }

  if (assessment.error_type == "DROP_FAILED") {
    if (!vehicle.loaded) {
      assessment.decision = TaskFailureDecision::ManualRequired;
      assessment.reason = "TASK_FAILURE_DROP_FAILED_LOAD_UNKNOWN";
      return assessment;
    }
    assessment.decision = TaskFailureDecision::WaitDevice;
    assessment.reason = "TASK_FAILURE_DROP_FAILED_WAIT_DEVICE";
    return assessment;
  }

  if (assessment.error_type == "ACTION_TIMEOUT") {
    assessment.decision = TaskFailureDecision::WaitDevice;
    assessment.reason = "TASK_FAILURE_ACTION_TIMEOUT_WAIT_DEVICE";
    return assessment;
  }

  if (assessment.error_type == "PATH_BLOCKED") {
    assessment.decision = TaskFailureDecision::ReplanRoute;
    assessment.reason = "TASK_FAILURE_PATH_BLOCKED_REPLAN_ROUTE";
    return assessment;
  }

  if (assessment.error_type == "RMF_PLAN_FAILED") {
    assessment.decision = TaskFailureDecision::ReplanRoute;
    assessment.reason = "TASK_FAILURE_RMF_PLAN_FAILED_REPLAN_ROUTE";
    return assessment;
  }

  if (assessment.error_type == "VEHICLE_ERROR" ||
      assessment.error_type == "BATTERY_LOW" ||
      assessment.error_type == "GATEWAY_TIMEOUT") {
    if (vehicle.loaded) {
      assessment.decision = TaskFailureDecision::ManualRequired;
      assessment.reason = "TASK_FAILURE_REASSIGN_REQUIRES_LOAD_CONFIRMATION";
      return assessment;
    }
    assessment.decision = TaskFailureDecision::ReassignVehicle;
    assessment.reason = "TASK_FAILURE_REASSIGN_VEHICLE";
    return assessment;
  }

  assessment.decision = TaskFailureDecision::ManualRequired;
  assessment.reason = "TASK_FAILURE_UNKNOWN_ERROR";
  return assessment;
}

std::string vehicle_heartbeat_assessment_to_json(
    const VehicleHeartbeatAssessment& assessment) {
  std::ostringstream out;
  out << "{"
      << "\"transition\":" << quote(to_string(assessment.transition)) << ","
      << "\"targetConnectionStatus\":"
      << quote(to_string(assessment.target_connection_status)) << ","
      << "\"ageMs\":" << assessment.age.count() << ","
      << "\"reason\":" << quote(assessment.reason)
      << "}";
  return out.str();
}

std::string reconnect_assessment_to_json(
    const ReconnectAssessment& assessment) {
  std::ostringstream out;
  out << "{"
      << "\"decision\":" << quote(to_string(assessment.decision)) << ","
      << "\"reason\":" << quote(assessment.reason) << ","
      << "\"vehicleId\":" << quote(assessment.vehicle_id) << ","
      << "\"orderId\":" << quote(assessment.order_id)
      << "}";
  return out.str();
}

std::string task_failure_assessment_to_json(
    const TaskFailureAssessment& assessment) {
  std::ostringstream out;
  out << "{"
      << "\"decision\":" << quote(to_string(assessment.decision)) << ","
      << "\"reason\":" << quote(assessment.reason) << ","
      << "\"errorType\":" << quote(assessment.error_type) << ","
      << "\"vehicleId\":" << quote(assessment.vehicle_id) << ","
      << "\"orderId\":" << quote(assessment.order_id)
      << "}";
  return out.str();
}

}  // namespace amr
