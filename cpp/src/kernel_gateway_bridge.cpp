#include "amr/kernel_gateway_bridge.hpp"

#include <algorithm>
#include <sstream>

#include "amr/dispatch.hpp"
#include "amr/json.hpp"

namespace amr {

namespace {

std::string control_action_type(const ControlCommandType type) {
  switch (type) {
    case ControlCommandType::CancelOrder:
      return "cancelOrder";
    case ControlCommandType::StartPause:
      return "startPause";
    case ControlCommandType::StopPause:
      return "stopPause";
  }
  return "";
}

bool contains_matching_control_action_state(
    const VdaState& state,
    const std::optional<ControlCommand>& command) {
  return command && command->status != ControlCommandStatus::Superseded &&
         std::any_of(state.instant_action_states.begin(),
                     state.instant_action_states.end(),
                     [&](const VdaActionState& action) {
                       return action.action_id == command->action_id &&
                              (action.action_type.empty() ||
                               action.action_type ==
                                   control_action_type(command->type));
                     });
}

bool has_inconsistent_linked_pause_state(
    const VdaState& state,
    const std::optional<ControlCommand>& command) {
  if (!command ||
      (command->type != ControlCommandType::StartPause &&
       command->type != ControlCommandType::StopPause) ||
      command->status == ControlCommandStatus::Superseded) {
    return false;
  }
  const auto expected_type = control_action_type(command->type);
  const auto action = std::find_if(
      state.instant_action_states.begin(),
      state.instant_action_states.end(),
      [&](const VdaActionState& candidate) {
        return candidate.action_id == command->action_id &&
               (candidate.action_type.empty() ||
                candidate.action_type == expected_type);
      });
  if (action == state.instant_action_states.end() ||
      action->action_status != "FINISHED") {
    return false;
  }
  const bool target_paused =
      command->type == ControlCommandType::StartPause;
  return !state.paused.has_value() || *state.paused != target_paused;
}

}  // namespace

KernelInboundStateResult apply_vda5050_inbound_to_kernel(
    KernelEngine& kernel, const Vda5050InboundMessage& message) {
  KernelInboundStateResult result;
  result.channel = message.channel;
  result.topic = message.topic;

  if (message.channel == Vda5050InboundChannel::Connection) {
    const auto connection = parse_vda5050_connection_json(message.payload);
    if (!connection) {
      result.reason = "INVALID_VDA5050_CONNECTION";
      return result;
    }

    auto vehicle = kernel.get_vehicle_by_vda_identity(
        message.manufacturer, message.serial_number);
    if (!vehicle) {
      result.reason = "VEHICLE_NOT_FOUND";
      return result;
    }

    const auto previous_order_id = vehicle->current_order_id;
    if (*connection == ConnectionStatus::Offline) {
      const auto updated = kernel.report_vehicle_offline(vehicle->vehicle_id);
      if (!updated) {
        result.reason = "VEHICLE_OFFLINE_APPLY_FAILED";
        return result;
      }
      result.applied = true;
      result.reason = "CONNECTION_OFFLINE_APPLIED";
      result.vehicle = *updated;
      if (!previous_order_id.empty()) {
        result.order = kernel.get_order(previous_order_id);
      }
      return result;
    }

    if (*connection == ConnectionStatus::Unstable) {
      const auto updated = kernel.mark_vehicle_unstable(vehicle->vehicle_id);
      if (!updated) {
        result.reason = "VEHICLE_UNSTABLE_APPLY_FAILED";
        return result;
      }
      result.applied = true;
      result.reason = "CONNECTION_UNSTABLE_APPLIED";
      result.vehicle = *updated;
      if (!previous_order_id.empty()) {
        result.order = kernel.get_order(previous_order_id);
      }
      return result;
    }

    result.reason = "CONNECTION_ONLINE_WAIT_STATE_RECONCILE";
    result.vehicle = *vehicle;
    return result;
  }

  if (message.channel != Vda5050InboundChannel::State) {
    result.reason = "IGNORED_NON_STATE_CHANNEL";
    return result;
  }

  const auto state = parse_vda5050_state_json(message.payload);
  if (!state) {
    result.reason = "INVALID_VDA5050_STATE";
    return result;
  }
  result.state = *state;

  constexpr const char* kVdaPrefix = "vda_";
  const auto internal_order_id =
      state->order_id.rfind(kVdaPrefix, 0) == 0
          ? state->order_id.substr(
                std::char_traits<char>::length(kVdaPrefix))
          : state->order_id;
  const auto control_command =
      kernel.get_latest_control_command(internal_order_id);
  const bool contains_current_control_action_state =
      contains_matching_control_action_state(*state, control_command);
  if (contains_current_control_action_state) {
    if (has_inconsistent_linked_pause_state(*state, control_command)) {
      result.reason = "VDA5050_CONTROL_ACK_INCONSISTENT";
      return result;
    }
    // A control acknowledgement is itself reconnect evidence. Apply it before
    // generic recovery can overwrite a durable request state.
    const auto order = kernel.apply_vda_state(*state);
    if (!order) {
      result.reason = kernel.get_order(internal_order_id)
                          ? "VDA5050_STATE_NOT_CURRENT"
                          : "ORDER_NOT_FOUND";
      return result;
    }
    result.applied = true;
    result.reason = "APPLIED";
    result.order = *order;
    result.vehicle = kernel.get_vehicle_by_vda_identity(
        state->manufacturer, state->serial_number);
    return result;
  }

  const auto vehicle = kernel.get_vehicle_by_vda_identity(
      state->manufacturer, state->serial_number);
  if (vehicle && vehicle->connection_status != ConnectionStatus::Online) {
    const auto reconnect = kernel.reconcile_reconnected_vehicle(*state);

    // A command can commit after the optimistic read above but before
    // reconnect takes the order lock. Refresh so a one-shot exact ACK is not
    // lost in that window.
    const auto refreshed_control_command =
        kernel.get_latest_control_command(internal_order_id);
    if (contains_matching_control_action_state(
            *state, refreshed_control_command)) {
      const auto order = kernel.apply_vda_state(*state);
      if (order) {
        result.applied = true;
        result.reason = "APPLIED";
        result.order = *order;
        result.vehicle = kernel.get_vehicle_by_vda_identity(
            state->manufacturer, state->serial_number);
        return result;
      }
    }

    result.reconnect_assessment = reconnect.assessment;
    result.order = reconnect.order;
    result.vehicle = reconnect.vehicle;
    result.applied =
        reconnect.assessment.decision != ReconnectDecision::Ignored;
    result.reason = reconnect.assessment.reason;
    return result;
  }

  if (state->has_errors) {
    const auto failure = kernel.handle_task_failure_recovery(*state);
    result.task_failure_assessment = failure.assessment;
    result.reassign_outcome = failure.reassign_outcome;
    result.order = failure.order;
    result.vehicle = failure.vehicle;
    result.applied =
        failure.assessment.decision != TaskFailureDecision::Ignored;
    result.reason = failure.assessment.reason;
    if (failure.assessment.reason == "TASK_FAILURE_ORDER_NOT_FOUND") {
      result.reason = "ORDER_NOT_FOUND";
    }
    return result;
  }

  const auto order = kernel.apply_vda_state(*state);
  if (!order) {
    result.reason = kernel.get_order(internal_order_id)
                        ? "VDA5050_STATE_NOT_CURRENT"
                        : "ORDER_NOT_FOUND";
    return result;
  }

  result.applied = true;
  result.reason = "APPLIED";
  result.order = *order;
  return result;
}

std::string kernel_inbound_state_result_to_json(
    const KernelInboundStateResult& result) {
  std::ostringstream out;
  out << "{"
      << "\"channel\":" << quote(to_string(result.channel)) << ","
      << "\"topic\":" << quote(result.topic) << ","
      << "\"applied\":" << bool_json(result.applied) << ","
      << "\"reason\":" << quote(result.reason);

  if (result.state) {
    out << ",\"state\":{"
        << "\"manufacturer\":" << quote(result.state->manufacturer) << ","
        << "\"serialNumber\":" << quote(result.state->serial_number) << ","
        << "\"orderId\":" << quote(result.state->order_id) << ","
        << "\"orderUpdateId\":" << result.state->order_update_id << ","
        << "\"lastNodeId\":" << quote(result.state->last_node_id) << ","
        << "\"lastNodeSequenceId\":"
        << result.state->last_node_sequence_id << ","
        << "\"hasErrors\":" << bool_json(result.state->has_errors)
        << ",\"errorTypes\":[";
    for (std::size_t index = 0; index < result.state->error_types.size();
         ++index) {
      if (index > 0) {
        out << ",";
      }
      out << quote(result.state->error_types[index]);
    }
    out << "]}";
  }

  if (result.reconnect_assessment) {
    out << ",\"reconnect\":"
        << reconnect_assessment_to_json(*result.reconnect_assessment);
  }

  if (result.task_failure_assessment) {
    out << ",\"taskFailure\":"
        << task_failure_assessment_to_json(
               *result.task_failure_assessment);
  }

  if (result.reassign_outcome) {
    out << ",\"reassign\":"
        << kernel_dispatch_outcome_to_json(*result.reassign_outcome);
  }

  if (result.order) {
    out << ",\"order\":" << transport_order_to_json(*result.order);
  }

  if (result.vehicle) {
    out << ",\"vehicle\":{"
        << "\"vehicleId\":" << quote(result.vehicle->vehicle_id) << ","
        << "\"manufacturer\":" << quote(result.vehicle->manufacturer) << ","
        << "\"serialNumber\":" << quote(result.vehicle->serial_number) << ","
        << "\"status\":" << quote(to_string(result.vehicle->status)) << ","
        << "\"connectionStatus\":"
        << quote(to_string(result.vehicle->connection_status)) << ","
        << "\"currentOrderId\":" << quote(result.vehicle->current_order_id)
        << "}";
  }

  out << "}";
  return out.str();
}

}  // namespace amr
