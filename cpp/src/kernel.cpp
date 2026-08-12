#include "amr/kernel.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "amr/json.hpp"
#include "amr/sha256.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"

namespace amr {

namespace {

bool is_terminal_order(const TransportOrderStatus status) {
  return status == TransportOrderStatus::Completed ||
         status == TransportOrderStatus::Canceled;
}

std::optional<ControlCommand> find_unresolved_cancel(
    RepositorySet& repositories, const TransportOrder& order) {
  const auto command =
      repositories.control_commands->find_by_order_and_type(
          order.order_id, ControlCommandType::CancelOrder);
  if (command &&
      (command->status == ControlCommandStatus::Requested ||
       command->status == ControlCommandStatus::Failed)) {
    return command;
  }
  return std::nullopt;
}

bool has_unresolved_cancel(RepositorySet& repositories,
                           const TransportOrder& order) {
  return order.status == TransportOrderStatus::CancelRequested ||
         find_unresolved_cancel(repositories, order).has_value();
}

bool is_pause_control_type(const ControlCommandType type) {
  return type == ControlCommandType::StartPause ||
         type == ControlCommandType::StopPause;
}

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

bool pause_control_blocks_order(const ControlCommand& command) {
  if (!is_pause_control_type(command.type) ||
      command.status == ControlCommandStatus::Superseded) {
    return false;
  }
  // A successful stopPause returns ownership to the normal execution state.
  return command.type != ControlCommandType::StopPause ||
         command.status != ControlCommandStatus::Finished;
}

bool has_blocking_order_control(RepositorySet& repositories,
                                const TransportOrder& order) {
  if (has_unresolved_cancel(repositories, order) ||
      order.status == TransportOrderStatus::PauseRequested ||
      order.status == TransportOrderStatus::Paused ||
      order.status == TransportOrderStatus::ResumeRequested) {
    return true;
  }
  const auto latest =
      repositories.control_commands->find_latest_by_order(order.order_id);
  return latest && pause_control_blocks_order(*latest);
}

bool cancel_requires_explicit_paused_fact(RepositorySet& repositories,
                                          const std::string& order_id) {
  // Once an order has durable pause-control history, cancelOrder alone cannot
  // prove that the vehicle is physically unpaused. An attempted command may
  // have reached the vehicle before cancel superseded its business generation,
  // so missing telemetry must remain unknown rather than becoming false.
  return repositories.control_commands
             ->find_by_order_and_type(order_id,
                                      ControlCommandType::StartPause)
             .has_value() ||
         repositories.control_commands
             ->find_by_order_and_type(order_id,
                                      ControlCommandType::StopPause)
             .has_value();
}

bool is_pause_restorable_order_status(const TransportOrderStatus status) {
  return status == TransportOrderStatus::Assigned ||
         status == TransportOrderStatus::GoingToPickup ||
         status == TransportOrderStatus::Picking ||
         status == TransportOrderStatus::GoingToDropoff ||
         status == TransportOrderStatus::Dropping;
}

bool is_pause_restorable_vehicle_status(const VehicleStatus status) {
  return status == VehicleStatus::Executing ||
         status == VehicleStatus::GoingToPickup ||
         status == VehicleStatus::Picking ||
         status == VehicleStatus::GoingToDropoff ||
         status == VehicleStatus::Dropping;
}

bool matching_restore_pair(const TransportOrderStatus order_status,
                           const VehicleStatus vehicle_status) {
  if (order_status == TransportOrderStatus::Assigned) {
    return vehicle_status == VehicleStatus::Executing;
  }
  if (order_status == TransportOrderStatus::GoingToPickup) {
    return vehicle_status == VehicleStatus::GoingToPickup;
  }
  if (order_status == TransportOrderStatus::Picking) {
    return vehicle_status == VehicleStatus::Picking;
  }
  if (order_status == TransportOrderStatus::GoingToDropoff) {
    return vehicle_status == VehicleStatus::GoingToDropoff;
  }
  if (order_status == TransportOrderStatus::Dropping) {
    return vehicle_status == VehicleStatus::Dropping;
  }
  return false;
}

std::string order_control_request_sha256(const std::string& reason) {
  return sha256_hex("{\"reason\":" + quote(reason) + "}");
}

std::string vehicle_control_request_sha256(const ControlCommandType type,
                                           const std::string& reason) {
  return sha256_hex(
      "{\"requestScope\":\"VEHICLE\",\"commandType\":" +
      quote(to_string(type)) + ",\"reason\":" + quote(reason) + "}");
}

bool is_valid_order_control_idempotency_key(const std::string& value) {
  return !value.empty() && value.size() <= 128U &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           const auto byte = static_cast<unsigned char>(character);
           return byte >= 0x21U && byte <= 0x7eU;
         });
}

bool is_valid_order_control_reason(const std::string& value) {
  return !value.empty() && value.size() <= 1024U &&
         std::any_of(value.begin(), value.end(), [](const char character) {
           return character != ' ';
         }) &&
         std::none_of(value.begin(), value.end(), [](const char character) {
           const auto byte = static_cast<unsigned char>(character);
           return byte < 0x20U || byte == 0x7fU;
         });
}

bool is_assignable_vehicle(const Vehicle& vehicle) {
  return vehicle.connection_status == ConnectionStatus::Online &&
         vehicle.status == VehicleStatus::Idle &&
         vehicle.current_order_id.empty() && !vehicle.loaded;
}

bool equivalent_rmf_submissions(RmfTaskSubmission first,
                                RmfTaskSubmission second) {
  if (first.accepted != second.accepted) {
    return false;
  }
  if (first.accepted) {
    // Status and human-readable messages may advance between bridge retries;
    // the awarded task identity and route are the durable operation identity.
    first.status = RmfTaskStatus::Awarded;
    second.status = RmfTaskStatus::Awarded;
    first.message.clear();
    second.message.clear();
  } else {
    if (first.message.empty()) {
      first.message = "RMF_TASK_FAILED";
    }
    if (second.message.empty()) {
      second.message = "RMF_TASK_FAILED";
    }
  }
  return rmf_task_submission_to_json(first) ==
         rmf_task_submission_to_json(second);
}

bool equivalent_rmf_navigation_intents(const RmfNavigationIntent& first,
                                       const RmfNavigationIntent& second) {
  return rmf_navigation_intent_to_json(first) ==
         rmf_navigation_intent_to_json(second);
}

bool equivalent_persisted_speed(const double first, const double second) {
  // PostgreSQL stores route edge speeds as numeric(8,4). Compare legacy
  // dispatches at that durable precision so an exact retry is not rejected
  // only because the original bridge value had additional decimal places.
  return std::llround(first * 10000.0) ==
         std::llround(second * 10000.0);
}

bool equivalent_route_segments(const RouteSegment& first,
                               const RouteSegment& second) {
  if (first.order_id != second.order_id ||
      first.vehicle_id != second.vehicle_id ||
      first.manufacturer != second.manufacturer ||
      first.serial_number != second.serial_number ||
      first.vda_order_id != second.vda_order_id ||
      first.order_update_id != second.order_update_id ||
      first.completes_order != second.completes_order ||
      first.nodes.size() != second.nodes.size() ||
      first.edges.size() != second.edges.size()) {
    return false;
  }
  for (std::size_t index = 0; index < first.nodes.size(); ++index) {
    const auto& left = first.nodes[index];
    const auto& right = second.nodes[index];
    if (left.node_id != right.node_id ||
        left.sequence_id != right.sequence_id ||
        left.released != right.released || left.map_id != right.map_id ||
        left.location_code != right.location_code) {
      return false;
    }
  }
  for (std::size_t index = 0; index < first.edges.size(); ++index) {
    const auto& left = first.edges[index];
    const auto& right = second.edges[index];
    if (left.edge_id != right.edge_id ||
        left.sequence_id != right.sequence_id ||
        left.start_node_id != right.start_node_id ||
        left.end_node_id != right.end_node_id ||
        left.released != right.released ||
        !equivalent_persisted_speed(left.max_speed, right.max_speed)) {
      return false;
    }
  }
  return true;
}

bool equivalent_legacy_applied_submission(
    const std::string& order_id, const RmfTaskSubmission& submission,
    const DispatchResult& dispatch) {
  if (!submission.accepted || !submission.route_plan ||
      submission.task_id != dispatch.rmf_task_id ||
      submission.assigned_vehicle_id != dispatch.vehicle.vehicle_id) {
    return false;
  }
  const auto& plan = *submission.route_plan;
  if (plan.plan_id != dispatch.rmf_plan_id ||
      plan.task_id != dispatch.rmf_task_id || plan.order_id != order_id ||
      plan.vehicle_id != dispatch.vehicle.vehicle_id ||
      plan.fleet_id != dispatch.vehicle.fleet_id) {
    return false;
  }
  const auto candidate = convert_rmf_plan_to_route_segment(
      plan, dispatch.order, dispatch.vehicle);
  return equivalent_route_segments(candidate, dispatch.route_segment);
}

std::string task_failure_error_type(const VdaState& state) {
  if (!state.error_types.empty()) {
    return state.error_types.front();
  }
  if (state.has_errors) {
    return "UNKNOWN_VDA_ERROR";
  }
  return "";
}

void sync_dispatch_order_snapshot(RepositorySet& repositories,
                                  const TransportOrder& order) {
  auto dispatch = repositories.dispatches->find_dispatch_result(order.order_id);
  if (!dispatch) {
    return;
  }
  dispatch->order = order;
  repositories.dispatches->save_dispatch_result(*dispatch);
}

bool matches_recovery_transition_fence(const TransportOrder& current,
                                       const TransportOrder& expected) {
  return current.order_id == expected.order_id &&
         current.status == expected.status &&
         current.assigned_vehicle_id == expected.assigned_vehicle_id &&
         current.current_step == expected.current_step &&
         current.current_node_id == expected.current_node_id &&
         current.current_node_sequence_id ==
             expected.current_node_sequence_id &&
         current.completed_steps == expected.completed_steps &&
         current.total_steps == expected.total_steps;
}

struct ManualRequiredTransitionResult {
  bool applied{false};
  bool control_pending{false};
  bool cancel_pending{false};
  std::optional<TransportOrder> order;
};

ManualRequiredTransitionResult move_order_to_manual_required_if_current(
    RepositorySet& repositories, const TransportOrder& expected_order,
    const std::string& reason) {
  ManualRequiredTransitionResult result;
  repositories.transactions->run_in_transaction([&] {
    auto order =
        repositories.orders->find_by_id_for_update(expected_order.order_id);
    result.order = order;
    if (!order || is_terminal_order(order->status)) {
      return;
    }
    if (has_blocking_order_control(repositories, *order)) {
      result.control_pending = true;
      result.cancel_pending =
          order->status == TransportOrderStatus::CancelRequested ||
          repositories.control_commands
              ->find_by_order_and_type(order->order_id,
                                       ControlCommandType::CancelOrder)
              .has_value();
      return;
    }
    if (!matches_recovery_transition_fence(*order, expected_order)) {
      return;
    }

    order->status = TransportOrderStatus::ManualRequired;
    order->current_step = reason;
    repositories.orders->save(*order);
    sync_dispatch_order_snapshot(repositories, *order);
    result.applied = true;
    result.order = *order;
  });
  return result;
}

void mark_pending_steps(RepositorySet& repositories, const std::string& order_id,
                        const std::string& status) {
  auto steps = repositories.dispatches->find_task_steps(order_id);
  if (steps.empty()) {
    return;
  }
  for (auto& step : steps) {
    if (step.status != "SUCCEEDED") {
      step.status = status;
    }
  }
  repositories.dispatches->save_task_steps(order_id, steps);
}

void mark_first_active_step_failed(RepositorySet& repositories,
                                   const std::string& order_id) {
  auto steps = repositories.dispatches->find_task_steps(order_id);
  if (steps.empty()) {
    return;
  }
  for (auto& step : steps) {
    if (step.status != "SUCCEEDED") {
      step.status = "FAILED";
      break;
    }
  }
  repositories.dispatches->save_task_steps(order_id, steps);
}

std::optional<Vehicle> find_reassign_target(RepositorySet& repositories,
                                            const Vehicle& failed_vehicle) {
  std::optional<Vehicle> same_model_candidate;
  std::optional<Vehicle> same_fleet_candidate;
  std::optional<Vehicle> fallback_candidate;
  for (const auto& candidate : repositories.vehicles->list()) {
    if (candidate.vehicle_id == failed_vehicle.vehicle_id ||
        !is_assignable_vehicle(candidate)) {
      continue;
    }
    if (candidate.fleet_id == failed_vehicle.fleet_id &&
        candidate.model == failed_vehicle.model) {
      same_model_candidate = candidate;
      break;
    }
    if (!same_fleet_candidate &&
        candidate.fleet_id == failed_vehicle.fleet_id) {
      same_fleet_candidate = candidate;
    }
    if (!fallback_candidate) {
      fallback_candidate = candidate;
    }
  }

  if (same_model_candidate) {
    return same_model_candidate;
  }
  if (same_fleet_candidate) {
    return same_fleet_candidate;
  }
  return fallback_candidate;
}

bool vehicle_owns_current_order(
    const Vehicle& vehicle, const std::optional<TransportOrder>& order) {
  return order && !vehicle.current_order_id.empty() &&
         order->order_id == vehicle.current_order_id &&
         order->assigned_vehicle_id == vehicle.vehicle_id;
}

enum class LockedVehicleMutationStatus {
  Settled,
  VehicleNotFound,
  AssociationChanged,
};

struct LockedVehicleMutationResult {
  LockedVehicleMutationStatus status{LockedVehicleMutationStatus::Settled};
  std::optional<Vehicle> vehicle;
};

template <typename Mutation>
LockedVehicleMutationResult mutate_vehicle_after_locking_current_order(
    RepositorySet& repositories, const std::string& vehicle_id,
    const Mutation& mutation) {
  constexpr int kMaxAssociationAttempts = 3;
  for (int attempt = 0; attempt < kMaxAssociationAttempts; ++attempt) {
    const auto observed_vehicle = repositories.vehicles->find_by_id(vehicle_id);
    if (!observed_vehicle) {
      return {LockedVehicleMutationStatus::VehicleNotFound, std::nullopt};
    }
    const auto observed_order_id = observed_vehicle->current_order_id;
    bool vehicle_found = false;
    bool association_changed = false;
    std::optional<Vehicle> result;
    repositories.transactions->run_in_transaction([&] {
      std::optional<TransportOrder> order;
      if (!observed_order_id.empty()) {
        order = repositories.orders->find_by_id_for_update(observed_order_id);
      }
      auto vehicle = repositories.vehicles->find_by_id_for_update(vehicle_id);
      if (!vehicle) {
        return;
      }
      vehicle_found = true;
      if (vehicle->current_order_id != observed_order_id) {
        association_changed = true;
        return;
      }
      result = mutation(*vehicle, order);
    });

    if (!vehicle_found) {
      return {LockedVehicleMutationStatus::VehicleNotFound, std::nullopt};
    }
    if (!association_changed) {
      return {LockedVehicleMutationStatus::Settled, result};
    }
  }
  return {LockedVehicleMutationStatus::AssociationChanged, std::nullopt};
}

std::optional<int> route_node_sequence(const DispatchResult& dispatch,
                                       const std::string& node_id,
                                       const int sequence_id) {
  const auto found = std::find_if(
      dispatch.route_segment.nodes.begin(), dispatch.route_segment.nodes.end(),
      [&node_id, sequence_id](const RouteNode& node) {
        return node.node_id == node_id && node.sequence_id == sequence_id;
      });
  if (found == dispatch.route_segment.nodes.end()) {
    return std::nullopt;
  }
  return found->sequence_id;
}

std::optional<int> current_route_node_sequence(
    const DispatchResult& dispatch, const TransportOrder& order) {
  if (order.current_node_id.empty()) {
    return std::nullopt;
  }
  if (order.current_node_sequence_id >= 0) {
    return route_node_sequence(dispatch, order.current_node_id,
                               order.current_node_sequence_id);
  }

  // Orders created before current_node_sequence_id was introduced can still
  // be resumed when their persisted node id occurs exactly once. A repeated
  // id is ambiguous and must wait for manual reconciliation.
  std::optional<int> sequence;
  for (const auto& node : dispatch.route_segment.nodes) {
    if (node.node_id != order.current_node_id) {
      continue;
    }
    if (sequence) {
      return std::nullopt;
    }
    sequence = node.sequence_id;
  }
  return sequence;
}

bool is_final_route_node(const DispatchResult& dispatch,
                         const VdaState& state) {
  return !dispatch.route_segment.nodes.empty() &&
         dispatch.route_segment.nodes.back().node_id == state.last_node_id &&
         dispatch.route_segment.nodes.back().sequence_id ==
             state.last_node_sequence_id;
}

bool matches_current_vda_dispatch(const TransportOrder& order,
                                  const DispatchResult& dispatch,
                                  const Vehicle& vehicle,
                                  const VdaState& state) {
  const auto& route = dispatch.route_segment;
  const auto state_sequence = route_node_sequence(
      dispatch, state.last_node_id, state.last_node_sequence_id);
  const auto current_sequence = current_route_node_sequence(dispatch, order);
  const bool vehicle_order_matches =
      is_terminal_order(order.status) ? vehicle.current_order_id.empty()
                                      : vehicle.current_order_id ==
                                            order.order_id;
  return !order.assigned_vehicle_id.empty() &&
         order.assigned_vehicle_id == vehicle.vehicle_id &&
         vehicle_order_matches &&
         dispatch.order.assigned_vehicle_id == vehicle.vehicle_id &&
         dispatch.vehicle.vehicle_id == vehicle.vehicle_id &&
         route.vehicle_id == vehicle.vehicle_id &&
         vehicle.manufacturer == state.manufacturer &&
         vehicle.serial_number == state.serial_number &&
         dispatch.vehicle.manufacturer == state.manufacturer &&
         dispatch.vehicle.serial_number == state.serial_number &&
         route.manufacturer == state.manufacturer &&
         route.serial_number == state.serial_number &&
         route.order_id == order.order_id &&
         route.vda_order_id == state.order_id &&
         route.order_update_id == state.order_update_id &&
         state_sequence.has_value() &&
         (order.current_node_id.empty() || current_sequence.has_value()) &&
         (!current_sequence || *state_sequence >= *current_sequence);
}

const VdaActionState* matching_cancel_action_state(
    const VdaState& state, const ControlCommand& command) {
  const auto found = std::find_if(
      state.instant_action_states.begin(),
      state.instant_action_states.end(), [&](const VdaActionState& action) {
        return action.action_id == command.action_id &&
               (action.action_type.empty() ||
                action.action_type == "cancelOrder");
      });
  return found == state.instant_action_states.end() ? nullptr : &*found;
}

const VdaActionState* matching_control_action_state(
    const VdaState& state, const ControlCommand& command) {
  const auto expected_type = control_action_type(command.type);
  const auto found = std::find_if(
      state.instant_action_states.begin(),
      state.instant_action_states.end(), [&](const VdaActionState& action) {
        return action.action_id == command.action_id &&
               (action.action_type.empty() ||
                action.action_type == expected_type);
      });
  return found == state.instant_action_states.end() ? nullptr : &*found;
}

bool contains_control_action_id(const VdaState& state,
                                const ControlCommand& command) {
  return std::any_of(
      state.instant_action_states.begin(),
      state.instant_action_states.end(), [&](const VdaActionState& action) {
        return action.action_id == command.action_id;
      });
}

bool matches_cancel_command_state(const TransportOrder& order,
                                  const DispatchResult& dispatch,
                                  const Vehicle& vehicle,
                                  const ControlCommand& command,
                                  const VdaState& state) {
  const auto& route = dispatch.route_segment;
  const auto state_sequence = route_node_sequence(
      dispatch, state.last_node_id, state.last_node_sequence_id);
  const auto current_sequence = current_route_node_sequence(dispatch, order);
  const bool assignment_matches =
      order.status == TransportOrderStatus::Canceled
          ? order.assigned_vehicle_id.empty() &&
                vehicle.current_order_id.empty()
          : order.assigned_vehicle_id == command.vehicle_id &&
                vehicle.current_order_id == order.order_id;
  return command.order_id == order.order_id &&
         !command.vehicle_id.empty() &&
         command.vehicle_id == vehicle.vehicle_id && assignment_matches &&
         vehicle.manufacturer == state.manufacturer &&
         vehicle.serial_number == state.serial_number &&
         route.vehicle_id == command.vehicle_id &&
         route.manufacturer == state.manufacturer &&
         route.serial_number == state.serial_number &&
         route.order_id == order.order_id &&
         state.order_id == command.vda_order_id &&
         state.order_update_id == command.vda_order_update_id &&
         state_sequence.has_value() &&
         (order.current_node_id.empty() || current_sequence.has_value()) &&
         (!current_sequence || *state_sequence >= *current_sequence);
}

bool matches_order_control_command_state(
    const TransportOrder& order, const DispatchResult& dispatch,
    const Vehicle& vehicle, const ControlCommand& command,
    const VdaState& state) {
  const auto& route = dispatch.route_segment;
  const auto state_sequence = route_node_sequence(
      dispatch, state.last_node_id, state.last_node_sequence_id);
  const auto current_sequence = current_route_node_sequence(dispatch, order);
  return is_pause_control_type(command.type) &&
         command.order_id == order.order_id &&
         !command.vehicle_id.empty() &&
         command.vehicle_id == vehicle.vehicle_id &&
         order.assigned_vehicle_id == command.vehicle_id &&
         vehicle.current_order_id == order.order_id &&
         vehicle.manufacturer == state.manufacturer &&
         vehicle.serial_number == state.serial_number &&
         route.vehicle_id == command.vehicle_id &&
         route.manufacturer == state.manufacturer &&
         route.serial_number == state.serial_number &&
         route.order_id == order.order_id &&
         state.order_id == command.vda_order_id &&
         state.order_update_id == command.vda_order_update_id &&
         state_sequence.has_value() &&
         (order.current_node_id.empty() || current_sequence.has_value()) &&
         (!current_sequence || *state_sequence >= *current_sequence);
}

std::string cancel_action_id(const std::string& order_id) {
  return "cancel_" + order_id;
}

std::string cancel_command_id(const std::string& order_id) {
  return "control_cancel_" + order_id;
}

std::string control_outbox_deduplication_key(
    const std::string& manufacturer, const std::string& serial_number,
    const std::string& action_id) {
  return manufacturer + "/" + serial_number + "/INSTANT_ACTION/" +
         action_id;
}

std::string instant_actions_topic_from_order_topic(
    const DispatchResult& dispatch) {
  constexpr const char* kOrderSuffix = "/order";
  auto topic = dispatch.publish_topic;
  const auto suffix_position = topic.rfind(kOrderSuffix);
  if (suffix_position != std::string::npos &&
      suffix_position + std::char_traits<char>::length(kOrderSuffix) ==
          topic.size()) {
    topic.replace(suffix_position,
                  std::char_traits<char>::length(kOrderSuffix),
                  "/instantActions");
    return topic;
  }
  return vda_instant_actions_topic(dispatch.route_segment.manufacturer,
                                   dispatch.route_segment.serial_number);
}

PublishResult publish_result_from_outbox(
    const Vda5050OutboxMessage& message) {
  return PublishResult{"postgres-outbox", message.topic, message.message_id,
                       message.message_id, to_string(message.status)};
}

bool resolve_vehicle_control_replay(
    RepositorySet& repositories, const std::string& vehicle_id,
    const ControlCommandType type, const OrderControlRequest& request,
    const std::string& request_sha,
    KernelOrderControlRequestResult& result) {
  const auto replay =
      repositories.control_commands->find_by_vehicle_and_idempotency(
          vehicle_id, request.idempotency_key);
  if (!replay) {
    return false;
  }
  if (replay->request_scope != ControlRequestScope::Vehicle ||
      replay->type != type || replay->request_sha256 != request_sha ||
      replay->reason != request.reason) {
    result.status = KernelOrderControlRequestStatus::Conflict;
    result.reason_code = "IDEMPOTENCY_KEY_CONFLICT";
    result.reason_message =
        "Idempotency-Key is already bound to another request";
    return true;
  }

  const auto replay_order = repositories.orders->find_by_id(replay->order_id);
  if (!replay_order) {
    result.status = KernelOrderControlRequestStatus::Inconsistent;
    result.order.reset();
    result.reason_code = "VEHICLE_CONTROL_OWNERSHIP_CONFLICT";
    result.reason_message =
        "Persisted vehicle control command has no transport order";
    return true;
  }
  const auto message =
      repositories.outbox->find_by_control_command_id(replay->command_id);
  if (!message) {
    result.status = KernelOrderControlRequestStatus::Inconsistent;
    result.order = *replay_order;
    result.reason_code = "VEHICLE_CONTROL_OUTBOX_MESSAGE_NOT_FOUND";
    result.reason_message =
        "Persisted vehicle control command has no durable outbox message";
    return true;
  }
  result.status = KernelOrderControlRequestStatus::Accepted;
  result.order = *replay_order;
  result.command = *replay;
  result.publish = publish_result_from_outbox(*message);
  result.idempotent_replay = true;
  return true;
}

struct CancelRequestRollback {};

bool has_valid_rmf_route_topology(const RmfRoutePlan& plan) {
  if (plan.waypoints.size() < 2 ||
      plan.lanes.size() + 1 != plan.waypoints.size()) {
    return false;
  }

  const bool has_runtime_map_identity =
      !plan.site_code.empty() || !plan.map_version.empty() ||
      !plan.source_sha256.empty() || !plan.manifest_sha256.empty() ||
      plan.activation_generation != 0;
  const auto valid_sha256 = [](const std::string& value) {
    return value.size() == 64U &&
           std::all_of(value.begin(), value.end(), [](const char character) {
             return (character >= '0' && character <= '9') ||
                    (character >= 'a' && character <= 'f');
           });
  };
  if (has_runtime_map_identity &&
      (plan.site_code.empty() || plan.map_version.empty() ||
       !valid_sha256(plan.source_sha256) ||
       !valid_sha256(plan.manifest_sha256) ||
       plan.activation_generation <= 0)) {
    return false;
  }

  for (const auto& waypoint : plan.waypoints) {
    if (waypoint.waypoint_name.empty() || waypoint.vda_node_id.empty() ||
        waypoint.location_code.empty() || waypoint.floor_code.empty() ||
        !std::isfinite(waypoint.x) || !std::isfinite(waypoint.y) ||
        !std::isfinite(waypoint.yaw)) {
      return false;
    }
    if (has_runtime_map_identity &&
        waypoint.map_id != plan.site_code + "/" + plan.map_version + "/" +
                               waypoint.floor_code) {
      return false;
    }
  }

  for (std::size_t index = 0; index < plan.lanes.size(); ++index) {
    const auto& lane = plan.lanes[index];
    if (lane.lane_name.empty() || lane.vda_edge_id.empty() ||
        !std::isfinite(lane.max_speed) || lane.max_speed <= 0.0 ||
        lane.start_vda_node_id != plan.waypoints[index].vda_node_id ||
        lane.end_vda_node_id != plan.waypoints[index + 1].vda_node_id) {
      return false;
    }
  }
  return true;
}

bool matching_navigation_route_identity(const std::string& order_id,
                                        const RmfNavigationIntent& intent) {
  const auto& fragment = intent.fragment_route;
  const auto& aggregate = intent.aggregate_route;
  return !fragment.plan_id.empty() && !aggregate.plan_id.empty() &&
         !fragment.task_id.empty() && fragment.task_id == aggregate.task_id &&
         fragment.order_id == order_id && aggregate.order_id == order_id &&
         !fragment.fleet_id.empty() &&
         fragment.fleet_id == aggregate.fleet_id &&
         !fragment.vehicle_id.empty() &&
         fragment.vehicle_id == aggregate.vehicle_id &&
         fragment.site_code == aggregate.site_code &&
         fragment.map_version == aggregate.map_version &&
         fragment.source_sha256 == aggregate.source_sha256 &&
         fragment.manifest_sha256 == aggregate.manifest_sha256 &&
         fragment.activation_generation == aggregate.activation_generation;
}

bool route_matches_order_runtime_map(const RmfRoutePlan& plan,
                                     const TransportOrder& order) {
  const bool order_has_runtime_map =
      !order.map_version.empty() || !order.source_sha256.empty() ||
      !order.manifest_sha256.empty() || order.activation_generation != 0;
  if (!order_has_runtime_map) {
    return true;
  }
  if (order.site_code.empty() || order.map_version.empty() ||
      order.pickup_rmf_waypoint_name.empty() ||
      order.dropoff_rmf_waypoint_name.empty() ||
      plan.site_code != order.site_code ||
      plan.map_version != order.map_version ||
      plan.source_sha256 != order.source_sha256 ||
      plan.manifest_sha256 != order.manifest_sha256 ||
      plan.activation_generation != order.activation_generation) {
    return false;
  }
  for (const auto& waypoint : plan.waypoints) {
    if ((waypoint.location_code == order.pickup_location_code &&
         waypoint.waypoint_name != order.pickup_rmf_waypoint_name) ||
        (waypoint.location_code == order.dropoff_location_code &&
         waypoint.waypoint_name != order.dropoff_rmf_waypoint_name)) {
      return false;
    }
  }
  return true;
}

bool equivalent_rmf_waypoint(const RmfWaypointPlan& first,
                             const RmfWaypointPlan& second) {
  return first.waypoint_name == second.waypoint_name &&
         first.vda_node_id == second.vda_node_id &&
         first.location_code == second.location_code &&
         first.floor_code == second.floor_code && first.x == second.x &&
         first.y == second.y && first.yaw == second.yaw &&
         first.map_id == second.map_id;
}

bool equivalent_rmf_lane(const RmfLanePlan& first,
                         const RmfLanePlan& second) {
  return first.lane_name == second.lane_name &&
         first.vda_edge_id == second.vda_edge_id &&
         first.start_vda_node_id == second.start_vda_node_id &&
         first.end_vda_node_id == second.end_vda_node_id &&
         first.max_speed == second.max_speed;
}

bool equivalent_rmf_route_identity(const RmfRoutePlan& first,
                                   const RmfRoutePlan& second) {
  return first.plan_id == second.plan_id &&
         first.task_id == second.task_id &&
         first.order_id == second.order_id &&
         first.fleet_id == second.fleet_id &&
         first.vehicle_id == second.vehicle_id &&
         first.site_code == second.site_code &&
         first.map_version == second.map_version &&
         first.source_sha256 == second.source_sha256 &&
         first.manifest_sha256 == second.manifest_sha256 &&
         first.activation_generation == second.activation_generation;
}

bool equivalent_rmf_route_elements(const RmfRoutePlan& first,
                                   const RmfRoutePlan& second) {
  if (first.waypoints.size() != second.waypoints.size() ||
      first.lanes.size() != second.lanes.size()) {
    return false;
  }
  for (std::size_t index = 0; index < first.waypoints.size(); ++index) {
    if (!equivalent_rmf_waypoint(first.waypoints[index],
                                 second.waypoints[index])) {
      return false;
    }
  }
  for (std::size_t index = 0; index < first.lanes.size(); ++index) {
    if (!equivalent_rmf_lane(first.lanes[index], second.lanes[index])) {
      return false;
    }
  }
  return true;
}

bool navigation_route_extends_intent(
    const RmfNavigationIntent& latest,
    const RmfNavigationIntent& candidate) {
  const auto& previous = latest.aggregate_route;
  const auto& aggregate = candidate.aggregate_route;
  const auto& fragment = candidate.fragment_route;
  if (!equivalent_rmf_route_identity(previous, aggregate) ||
      previous.waypoints.empty() || fragment.waypoints.empty() ||
      previous.waypoints.size() > aggregate.waypoints.size() ||
      previous.lanes.size() > aggregate.lanes.size()) {
    return false;
  }

  for (std::size_t index = 0; index < previous.waypoints.size(); ++index) {
    if (!equivalent_rmf_waypoint(previous.waypoints[index],
                                 aggregate.waypoints[index])) {
      return false;
    }
  }
  for (std::size_t index = 0; index < previous.lanes.size(); ++index) {
    if (!equivalent_rmf_lane(previous.lanes[index], aggregate.lanes[index])) {
      return false;
    }
  }

  const auto waypoint_offset = previous.waypoints.size() - 1;
  const auto lane_offset = previous.lanes.size();
  if (aggregate.waypoints.size() !=
          waypoint_offset + fragment.waypoints.size() ||
      aggregate.lanes.size() != lane_offset + fragment.lanes.size()) {
    return false;
  }
  for (std::size_t index = 0; index < fragment.waypoints.size(); ++index) {
    if (!equivalent_rmf_waypoint(fragment.waypoints[index],
                                 aggregate.waypoints[waypoint_offset + index])) {
      return false;
    }
  }
  for (std::size_t index = 0; index < fragment.lanes.size(); ++index) {
    if (!equivalent_rmf_lane(fragment.lanes[index],
                             aggregate.lanes[lane_offset + index])) {
      return false;
    }
  }
  return true;
}

void align_fragment_sequence_ids(RouteSegment& fragment,
                                 const RouteSegment& aggregate,
                                 const bool continuation = false) {
  if (fragment.nodes.empty() || fragment.nodes.size() > aggregate.nodes.size() ||
      fragment.edges.size() > aggregate.edges.size()) {
    throw std::invalid_argument(
        "RMF navigation fragment cannot be aligned to aggregate route");
  }
  const auto node_offset = aggregate.nodes.size() - fragment.nodes.size();
  const auto edge_offset = aggregate.edges.size() - fragment.edges.size();
  for (std::size_t index = 0; index < fragment.nodes.size(); ++index) {
    fragment.nodes[index].sequence_id =
        aggregate.nodes[node_offset + index].sequence_id;
    fragment.nodes[index].actions =
        aggregate.nodes[node_offset + index].actions;
  }
  if (continuation) {
    // Every continuation overlaps the preceding fragment at its base node.
    // Actions on that occurrence were already delivered with the preceding
    // VDA order update and must not be issued a second time.
    fragment.nodes.front().actions.clear();
  }
  for (std::size_t index = 0; index < fragment.edges.size(); ++index) {
    fragment.edges[index].sequence_id =
        aggregate.edges[edge_offset + index].sequence_id;
  }
}

int completed_steps_for_node(const DispatchResult& dispatch,
                             const std::string& node_id,
                             const int node_sequence_id,
                             const int total_steps) {
  if (total_steps <= 0 || dispatch.route_segment.nodes.empty()) {
    return 0;
  }

  const auto found = std::find_if(
      dispatch.route_segment.nodes.begin(), dispatch.route_segment.nodes.end(),
      [&node_id, node_sequence_id](const RouteNode& node) {
        return node.node_id == node_id &&
               node.sequence_id == node_sequence_id;
      });
  if (found == dispatch.route_segment.nodes.end()) {
    return 0;
  }

  const auto node_index = static_cast<int>(
      std::distance(dispatch.route_segment.nodes.begin(), found));
  return std::min(total_steps - 1, std::max(0, node_index));
}

TransportOrder update_order_progress_from_state(
    TransportOrder order, const DispatchResult& dispatch,
    const VdaState& state) {
  order.status = TransportOrderStatus::Assigned;
  order.current_step = "MOVING";
  order.current_node_id = state.last_node_id;
  order.current_node_sequence_id = state.last_node_sequence_id;
  order.completed_steps = completed_steps_for_node(
      dispatch, state.last_node_id, state.last_node_sequence_id,
      order.total_steps);
  return order;
}

DispatchResult build_dispatch_from_rmf_plan(const TransportOrder& order,
                                            const Vehicle& vehicle,
                                            const RmfRoutePlan& route_plan) {
  DispatchResult result;
  result.order = order;
  result.vehicle = vehicle;
  result.task_steps = build_task_steps(order);
  result.rmf_task_id = route_plan.task_id;
  result.rmf_plan_id = route_plan.plan_id;
  result.route_segment =
      convert_rmf_plan_to_route_segment(route_plan, order, vehicle);
  result.vda_order_json = build_vda5050_order_json(result.route_segment);
  result.publish_topic = vda_order_topic(result.route_segment);

  result.order.status = TransportOrderStatus::Assigned;
  result.order.assigned_vehicle_id = vehicle.vehicle_id;
  result.order.current_step = "MOVE_TO_PICKUP";
  if (!result.route_segment.nodes.empty()) {
    result.order.current_node_id = result.route_segment.nodes.front().node_id;
    result.order.current_node_sequence_id =
        result.route_segment.nodes.front().sequence_id;
  }
  result.order.total_steps = static_cast<int>(result.task_steps.size());

  result.vehicle.status = VehicleStatus::Executing;
  result.vehicle.current_order_id = order.order_id;

  return result;
}

struct AtomicVdaStateApplyResult {
  bool applied{false};
  std::optional<TransportOrder> order;
  std::optional<Vehicle> vehicle;
  std::optional<TaskFailureAssessment> failure_assessment;
};

TaskFailureAssessment rejected_task_failure_assessment(
    const std::string& order_id, const VdaState& state,
    const std::optional<Vehicle>& vehicle, const std::string& reason) {
  TaskFailureAssessment assessment;
  assessment.decision = TaskFailureDecision::Ignored;
  assessment.reason = reason;
  assessment.error_type = task_failure_error_type(state);
  assessment.order_id = order_id;
  if (vehicle) {
    assessment.vehicle_id = vehicle->vehicle_id;
  }
  return assessment;
}

AtomicVdaStateApplyResult apply_vda_state_atomically(
    RepositorySet& repositories, const std::string& order_id,
    const VdaState& state) {
  AtomicVdaStateApplyResult result;
  repositories.transactions->run_in_transaction([&] {
    auto order = repositories.orders->find_by_id_for_update(order_id);
    if (!order) {
      if (state.has_errors) {
        result.failure_assessment = rejected_task_failure_assessment(
            order_id, state, std::nullopt, "TASK_FAILURE_ORDER_NOT_FOUND");
      }
      return;
    }
    result.order = *order;

    auto dispatch = repositories.dispatches->find_dispatch_result(order_id);
    const auto vehicle_identity = repositories.vehicles->find_by_vda_identity(
        state.manufacturer, state.serial_number);
    auto vehicle = vehicle_identity
                       ? repositories.vehicles->find_by_id_for_update(
                             vehicle_identity->vehicle_id)
                       : std::optional<Vehicle>{};
    if (vehicle) {
      result.vehicle = *vehicle;
    }

    const auto latest_control =
        repositories.control_commands->find_latest_by_order(order_id);
    const bool pause_control_state_machine_active =
        latest_control && pause_control_blocks_order(*latest_control);
    if (pause_control_state_machine_active) {
      const auto& command = *latest_control;
      const bool start_pause =
          command.type == ControlCommandType::StartPause;
      const bool command_state_consistent =
          (command.status == ControlCommandStatus::Requested &&
           order->status ==
               (start_pause ? TransportOrderStatus::PauseRequested
                            : TransportOrderStatus::ResumeRequested)) ||
          (start_pause &&
           command.status == ControlCommandStatus::Finished &&
           order->status == TransportOrderStatus::Paused) ||
          (command.status == ControlCommandStatus::Failed &&
           order->status == TransportOrderStatus::ManualRequired);
      if (!command_state_consistent) {
        if (state.has_errors) {
          result.failure_assessment = rejected_task_failure_assessment(
              order_id, state, result.vehicle,
              "ORDER_CONTROL_COMMAND_STATE_INCONSISTENT");
        }
        return;
      }
      if (!dispatch || !vehicle ||
          !matches_order_control_command_state(
              *order, *dispatch, *vehicle, command, state)) {
        if (state.has_errors) {
          result.failure_assessment = rejected_task_failure_assessment(
              order_id, state, result.vehicle,
              "ORDER_CONTROL_STATE_NOT_CURRENT");
        }
        return;
      }

      const auto* action = matching_control_action_state(state, command);
      if (action == nullptr && contains_control_action_id(state, command)) {
        // The action identity exists but explicitly claims another type. It is
        // not ordinary telemetry and must not advance the aggregate.
        return;
      }

      auto updated_order = *order;
      auto updated_vehicle = *vehicle;
      updated_order.current_node_id = state.last_node_id;
      updated_order.current_node_sequence_id =
          state.last_node_sequence_id;
      if (updated_order.total_steps > 0) {
        updated_order.completed_steps = completed_steps_for_node(
            *dispatch, state.last_node_id, state.last_node_sequence_id,
            updated_order.total_steps);
      }
      updated_vehicle.connection_status = ConnectionStatus::Online;

      if (action == nullptr) {
        if (command.status == ControlCommandStatus::Requested) {
          if (state.has_errors) {
            updated_vehicle.status = VehicleStatus::ManualRequired;
          }
          repositories.orders->save(updated_order);
          dispatch->order = updated_order;
          repositories.dispatches->save_dispatch_result(*dispatch);
          repositories.vehicles->save(updated_vehicle);
          result.applied = true;
          result.order = updated_order;
          result.vehicle = updated_vehicle;
        }
        return;
      }

      if (command.status != ControlCommandStatus::Requested) {
        const bool finished_replay =
            command.status == ControlCommandStatus::Finished &&
            action->action_status == "FINISHED" && start_pause &&
            state.paused.has_value() && *state.paused;
        const bool failed_replay =
            command.status == ControlCommandStatus::Failed &&
            action->action_status == "FAILED";
        if (!finished_replay && !failed_replay) {
          return;
        }
        if (!repositories.outbox->settle_control_delivery(
                command.command_id)) {
          return;
        }
        if (finished_replay) {
          updated_order.status = TransportOrderStatus::Paused;
          updated_order.current_step = "PAUSED";
          updated_vehicle.status =
              state.has_errors ? VehicleStatus::ManualRequired
                               : VehicleStatus::Paused;
        } else {
          updated_order.status = TransportOrderStatus::ManualRequired;
          updated_vehicle.status = VehicleStatus::ManualRequired;
        }
        repositories.orders->save(updated_order);
        dispatch->order = updated_order;
        repositories.dispatches->save_dispatch_result(*dispatch);
        repositories.vehicles->save(updated_vehicle);
        result.applied = true;
        result.order = updated_order;
        result.vehicle = updated_vehicle;
        return;
      }

      const bool action_finished = action->action_status == "FINISHED";
      const bool action_failed = action->action_status == "FAILED";
      if (action_finished &&
          (!state.paused.has_value() ||
           *state.paused != start_pause)) {
        // VDA5050 defines paused as the linked fact for both standard pause
        // actions. A contradictory terminal frame is not an acknowledgement;
        // leave the durable command pending so a corrected state can settle it.
        return;
      }
      if ((action_finished || action_failed) &&
          !repositories.outbox->settle_control_delivery(
              command.command_id)) {
        return;
      }

      auto updated_command = command;
      if (action_finished) {
        updated_command.status = ControlCommandStatus::Finished;
        updated_command.failure_reason.clear();
        if (start_pause) {
          updated_order.status = TransportOrderStatus::Paused;
          updated_order.current_step = "PAUSED";
          updated_vehicle.status =
              state.has_errors ? VehicleStatus::ManualRequired
                               : VehicleStatus::Paused;
        } else if (state.has_errors ||
                   !updated_command.restore_order_status ||
                   !updated_command.restore_vehicle_status ||
                   !matching_restore_pair(
                       *updated_command.restore_order_status,
                       *updated_command.restore_vehicle_status)) {
          updated_order.status = TransportOrderStatus::ManualRequired;
          updated_order.current_step =
              state.has_errors ? "STOP_PAUSE_FINISHED_WITH_ERRORS"
                               : "STOP_PAUSE_RESTORE_STATE_INVALID";
          updated_vehicle.status = VehicleStatus::ManualRequired;
        } else {
          updated_order.status = *updated_command.restore_order_status;
          updated_order.current_step =
              updated_command.restore_current_step;
          updated_vehicle.status =
              *updated_command.restore_vehicle_status;
        }
      } else if (action_failed) {
        updated_command.status = ControlCommandStatus::Failed;
        updated_command.failure_reason =
            start_pause ? "VDA_START_PAUSE_ACTION_FAILED"
                        : "VDA_STOP_PAUSE_ACTION_FAILED";
        updated_order.status = TransportOrderStatus::ManualRequired;
        updated_order.current_step = updated_command.failure_reason;
        updated_vehicle.status = VehicleStatus::ManualRequired;
      } else {
        updated_order.status =
            start_pause ? TransportOrderStatus::PauseRequested
                        : TransportOrderStatus::ResumeRequested;
        updated_order.current_step =
            start_pause ? "PAUSE_REQUESTED" : "RESUME_REQUESTED";
        if (state.has_errors) {
          updated_vehicle.status = VehicleStatus::ManualRequired;
        }
      }

      repositories.control_commands->save(updated_command);
      repositories.orders->save(updated_order);
      dispatch->order = updated_order;
      repositories.dispatches->save_dispatch_result(*dispatch);
      repositories.vehicles->save(updated_vehicle);
      result.applied = true;
      result.order = updated_order;
      result.vehicle = updated_vehicle;
      return;
    }

    const auto cancel_command =
        repositories.control_commands->find_by_order_and_type(
            order_id, ControlCommandType::CancelOrder);
    const bool cancel_state_machine_active = cancel_command.has_value();
    if (cancel_state_machine_active) {
      const bool paused_fact_missing_after_pause_control =
          cancel_requires_explicit_paused_fact(repositories, order_id) &&
          !state.paused.has_value();
      const bool command_state_consistent =
          (cancel_command->status == ControlCommandStatus::Requested &&
           !is_terminal_order(order->status)) ||
          (cancel_command->status == ControlCommandStatus::Finished &&
           order->status == TransportOrderStatus::Canceled) ||
          (cancel_command->status == ControlCommandStatus::Failed &&
           order->status == TransportOrderStatus::ManualRequired);
      if (!command_state_consistent) {
        if (state.has_errors) {
          result.failure_assessment = rejected_task_failure_assessment(
              order_id, state, result.vehicle,
              "CANCEL_COMMAND_STATE_INCONSISTENT");
        }
        return;
      }
      if (!dispatch || !vehicle ||
          !matches_cancel_command_state(*order, *dispatch, *vehicle,
                                        *cancel_command, state)) {
        if (state.has_errors) {
          result.failure_assessment = rejected_task_failure_assessment(
              order_id, state, result.vehicle,
              "CANCEL_STATE_NOT_CURRENT");
        }
        return;
      }

      const auto* action =
          matching_cancel_action_state(state, *cancel_command);
      if (action == nullptr) {
        if (cancel_command->status == ControlCommandStatus::Finished) {
          if (!state.has_errors) {
            return;
          }
          auto assessment = rejected_task_failure_assessment(
              order_id, state, result.vehicle,
              "CANCEL_FINISHED_STATE_HAS_ERRORS");
          assessment.decision = TaskFailureDecision::ManualRequired;
          result.failure_assessment = assessment;
          auto updated_vehicle = *vehicle;
          updated_vehicle.connection_status = ConnectionStatus::Online;
          updated_vehicle.status = VehicleStatus::ManualRequired;
          updated_vehicle.current_order_id.clear();
          repositories.vehicles->save(updated_vehicle);
          result.applied = true;
          result.order = *order;
          result.vehicle = updated_vehicle;
          return;
        }
        if (cancel_command->status == ControlCommandStatus::Requested &&
            state.has_errors) {
          auto assessment = rejected_task_failure_assessment(
              order_id, state, result.vehicle,
              "CANCEL_ACKNOWLEDGEMENT_PENDING");
          assessment.decision = TaskFailureDecision::ManualRequired;
          result.failure_assessment = assessment;
          auto updated_vehicle = *vehicle;
          updated_vehicle.connection_status = ConnectionStatus::Online;
          updated_vehicle.status = VehicleStatus::ManualRequired;
          updated_vehicle.current_order_id = order_id;
          repositories.vehicles->save(updated_vehicle);
          result.applied = true;
          result.order = *order;
          result.vehicle = updated_vehicle;
        }
        return;
      }

      if (cancel_command->status != ControlCommandStatus::Requested) {
        const bool finished_replay =
            cancel_command->status == ControlCommandStatus::Finished &&
            action->action_status == "FINISHED" &&
            order->status == TransportOrderStatus::Canceled;
        const bool failed_replay =
            cancel_command->status == ControlCommandStatus::Failed &&
            action->action_status == "FAILED" &&
            order->status == TransportOrderStatus::ManualRequired;
        if (!finished_replay && !failed_replay) {
          return;
        }
        if (!repositories.outbox->settle_control_delivery(
                cancel_command->command_id)) {
          return;
        }

        auto reconnected_vehicle = *vehicle;
        reconnected_vehicle.connection_status = ConnectionStatus::Online;
        if (finished_replay) {
          if (state.has_errors || reconnected_vehicle.loaded ||
              paused_fact_missing_after_pause_control ||
              state.paused.value_or(false)) {
            reconnected_vehicle.status = VehicleStatus::ManualRequired;
          } else if (reconnected_vehicle.status != VehicleStatus::Error &&
                     reconnected_vehicle.status !=
                         VehicleStatus::Maintenance) {
            reconnected_vehicle.status = VehicleStatus::Idle;
          }
          reconnected_vehicle.current_order_id.clear();
        } else {
          reconnected_vehicle.status = VehicleStatus::ManualRequired;
          reconnected_vehicle.current_order_id = order_id;
        }
        repositories.vehicles->save(reconnected_vehicle);
        result.applied = true;
        result.vehicle = reconnected_vehicle;
        return;
      }

      if ((action->action_status == "FINISHED" ||
           action->action_status == "FAILED") &&
          !repositories.outbox->settle_control_delivery(
              cancel_command->command_id)) {
        return;
      }

      auto updated_order = *order;
      auto updated_vehicle = *vehicle;
      auto updated_command = *cancel_command;
      updated_order.current_node_id = state.last_node_id;
      updated_order.current_node_sequence_id = state.last_node_sequence_id;
      if (updated_order.total_steps > 0) {
        updated_order.completed_steps = completed_steps_for_node(
            *dispatch, state.last_node_id, state.last_node_sequence_id,
            updated_order.total_steps);
      }
      updated_vehicle.connection_status = ConnectionStatus::Online;

      bool save_steps = false;
      auto steps = repositories.dispatches->find_task_steps(order_id);
      if (action->action_status == "FINISHED") {
        updated_command.status = ControlCommandStatus::Finished;
        updated_command.failure_reason.clear();
        updated_order.status = TransportOrderStatus::Canceled;
        updated_order.current_step = "CANCELED";
        updated_order.assigned_vehicle_id.clear();
        if (state.has_errors || updated_vehicle.loaded ||
            paused_fact_missing_after_pause_control ||
            state.paused.value_or(false)) {
          updated_vehicle.status = VehicleStatus::ManualRequired;
        } else if (updated_vehicle.status != VehicleStatus::Error &&
                   updated_vehicle.status != VehicleStatus::Maintenance) {
          updated_vehicle.status = VehicleStatus::Idle;
        }
        updated_vehicle.current_order_id.clear();
        for (auto& step : steps) {
          if (step.status != "SUCCEEDED") {
            step.status = "SKIPPED";
            save_steps = true;
          }
        }
      } else if (action->action_status == "FAILED") {
        updated_command.status = ControlCommandStatus::Failed;
        updated_command.failure_reason = "VDA_CANCEL_ACTION_FAILED";
        updated_order.status = TransportOrderStatus::ManualRequired;
        updated_order.current_step = updated_command.failure_reason;
        updated_vehicle.status = VehicleStatus::ManualRequired;
        updated_vehicle.current_order_id = order_id;
      } else {
        updated_order.status = TransportOrderStatus::CancelRequested;
        updated_order.current_step = "CANCEL_REQUESTED";
        updated_vehicle.status = state.has_errors
                                     ? VehicleStatus::ManualRequired
                                     : VehicleStatus::Executing;
        updated_vehicle.current_order_id = order_id;
      }

      repositories.control_commands->save(updated_command);
      repositories.orders->save(updated_order);
      dispatch->order = updated_order;
      repositories.dispatches->save_dispatch_result(*dispatch);
      repositories.vehicles->save(updated_vehicle);
      if (save_steps) {
        repositories.dispatches->save_task_steps(order_id, steps);
      }

      result.applied = true;
      result.order = updated_order;
      result.vehicle = updated_vehicle;
      return;
    }

    // A cancel-pending aggregate without its durable command is inconsistent.
    // Never let a normal node/error update move it back into execution or to a
    // business terminal state.
    if (order->status == TransportOrderStatus::CancelRequested) {
      if (state.has_errors) {
        result.failure_assessment = rejected_task_failure_assessment(
            order_id, state, result.vehicle,
            "CANCEL_COMMAND_NOT_FOUND");
      }
      return;
    }
    if (order->status == TransportOrderStatus::PauseRequested ||
        order->status == TransportOrderStatus::Paused ||
        order->status == TransportOrderStatus::ResumeRequested) {
      if (state.has_errors) {
        result.failure_assessment = rejected_task_failure_assessment(
            order_id, state, result.vehicle,
            "ORDER_CONTROL_COMMAND_NOT_FOUND");
      }
      return;
    }
    if (!dispatch || !vehicle ||
        !matches_current_vda_dispatch(*order, *dispatch, *vehicle, state)) {
      if (state.has_errors) {
        result.failure_assessment = rejected_task_failure_assessment(
            order_id, state, result.vehicle,
            "TASK_FAILURE_STATE_NOT_CURRENT");
      }
      return;
    }

    std::optional<TaskFailureAssessment> failure_assessment;
    if (state.has_errors) {
      failure_assessment = assess_task_failure_from_vda_state(
          *vehicle, *order, *dispatch, state);
      result.failure_assessment = failure_assessment;
    }

    // A current terminal state is an exact replay. It is safe to acknowledge
    // after taking the same order/vehicle locks, but it must not rewrite any
    // durable state.
    if (is_terminal_order(order->status)) {
      result.applied = true;
      return;
    }

    TransportOrder updated;
    if (state.has_errors) {
      updated = *order;
      updated.current_node_id = state.last_node_id;
      updated.current_node_sequence_id = state.last_node_sequence_id;
      if (updated.total_steps > 0) {
        updated.completed_steps = completed_steps_for_node(
            *dispatch, state.last_node_id, state.last_node_sequence_id,
            updated.total_steps);
      }
      updated.current_step = failure_assessment->reason;
      if (failure_assessment->decision ==
          TaskFailureDecision::ManualRequired) {
        updated.status = TransportOrderStatus::ManualRequired;
      } else if (failure_assessment->decision ==
                 TaskFailureDecision::Ignored) {
        updated.status = order->status;
      } else {
        updated.status = TransportOrderStatus::Recovering;
      }
      if (updated.assigned_vehicle_id.empty()) {
        updated.assigned_vehicle_id = vehicle->vehicle_id;
      }
    } else if (!dispatch->route_segment.nodes.empty() &&
               (!dispatch->route_segment.completes_order ||
                !is_final_route_node(*dispatch, state))) {
      updated = update_order_progress_from_state(*order, *dispatch, state);
      if (!dispatch->route_segment.completes_order &&
          is_final_route_node(*dispatch, state)) {
        updated.current_step = "WAITING_RMF_NAVIGATION";
      }
    } else {
      updated = complete_order_from_state(*order, state);
    }

    auto updated_vehicle = *vehicle;
    updated_vehicle.connection_status = ConnectionStatus::Online;
    if (updated.status == TransportOrderStatus::Completed) {
      updated_vehicle.status = VehicleStatus::Idle;
      updated_vehicle.current_order_id.clear();
      updated_vehicle.loaded = false;
    } else if (updated.status == TransportOrderStatus::Failed) {
      updated_vehicle.status = VehicleStatus::Error;
      updated_vehicle.current_order_id = order_id;
    } else if (updated.status == TransportOrderStatus::ManualRequired) {
      updated_vehicle.status = VehicleStatus::ManualRequired;
      updated_vehicle.current_order_id = order_id;
    } else if (failure_assessment &&
               failure_assessment->decision ==
                   TaskFailureDecision::ReassignVehicle) {
      updated_vehicle.status = VehicleStatus::Error;
      updated_vehicle.current_order_id = order_id;
    } else {
      updated_vehicle.status = VehicleStatus::Executing;
      updated_vehicle.current_order_id = order_id;
    }

    auto steps = repositories.dispatches->find_task_steps(order_id);
    bool save_steps = false;
    if (!steps.empty() && updated.status == TransportOrderStatus::Completed) {
      for (auto& step : steps) {
        step.status = "SUCCEEDED";
      }
      save_steps = true;
    } else if (!steps.empty() && state.has_errors) {
      for (auto& step : steps) {
        if (step.status != "SUCCEEDED") {
          step.status = "FAILED";
          save_steps = true;
          break;
        }
      }
    }

    repositories.orders->save(updated);
    dispatch->order = updated;
    repositories.dispatches->save_dispatch_result(*dispatch);
    repositories.vehicles->save(updated_vehicle);
    if (save_steps) {
      repositories.dispatches->save_task_steps(order_id, steps);
    }

    result.applied = true;
    result.order = updated;
    result.vehicle = updated_vehicle;
  });
  return result;
}

}  // namespace

KernelEngine::KernelEngine(FileVdaOrderPublisher publisher,
                           const bool transactional_outbox_enabled)
    : KernelEngine(make_in_memory_repositories(), std::move(publisher),
                   transactional_outbox_enabled) {}

KernelEngine::KernelEngine(RepositorySet repositories,
                           FileVdaOrderPublisher publisher,
                           const bool transactional_outbox_enabled)
    : publisher_(std::move(publisher)),
      repositories_(std::move(repositories)),
      transactional_outbox_enabled_(transactional_outbox_enabled) {
  if (!repositories_.orders || !repositories_.vehicles ||
      !repositories_.dispatches || !repositories_.outbox ||
      !repositories_.control_commands || !repositories_.transactions) {
    throw std::invalid_argument(
        "orders, vehicles, dispatches, outbox, control commands and transactions repositories are required");
  }
  const auto demo_vehicle = make_demo_vehicle();
  if (!repositories_.vehicles->find_by_id(demo_vehicle.vehicle_id)) {
    register_vehicle(demo_vehicle);
  }
}

std::optional<Vda5050OutboxMessage> KernelEngine::enqueue_vda5050_order(
    DispatchResult& dispatch) {
  dispatch.publish_topic = publisher_.topic_for(dispatch.route_segment);
  if (!transactional_outbox_enabled_) {
    return std::nullopt;
  }

  const auto& segment = dispatch.route_segment;
  Vda5050OutboxMessage message;
  message.deduplication_key =
      vda5050_outbox_deduplication_key(segment);
  message.order_id = segment.order_id;
  message.vehicle_id = segment.vehicle_id;
  message.route_segment_id = segment.segment_id;
  message.manufacturer = segment.manufacturer;
  message.serial_number = segment.serial_number;
  message.vda_order_id = segment.vda_order_id;
  message.vda_order_update_id = segment.order_update_id;
  message.topic = dispatch.publish_topic;
  message.payload = dispatch.vda_order_json;
  message.qos = 1;
  message.retain = false;
  return repositories_.outbox->enqueue_order(message);
}

PublishResult KernelEngine::publish_or_queue(
    const DispatchResult& dispatch,
    const std::optional<Vda5050OutboxMessage>& outbox_message) const {
  if (outbox_message) {
    return PublishResult{
        "postgres-outbox",
        outbox_message->topic,
        outbox_message->message_id,
        outbox_message->message_id,
        to_string(outbox_message->status),
    };
  }
  return publisher_.publish_order(dispatch.route_segment,
                                  dispatch.vda_order_json);
}

void KernelEngine::register_vehicle(const Vehicle& vehicle) {
  const auto observed_vehicle =
      repositories_.vehicles->find_by_id(vehicle.vehicle_id);
  if (!observed_vehicle) {
    repositories_.vehicles->save(vehicle);
    return;
  }
  mutate_vehicle_after_locking_current_order(
      repositories_, vehicle.vehicle_id,
      [&](Vehicle& locked_vehicle,
          std::optional<TransportOrder>& order) -> std::optional<Vehicle> {
        if (vehicle.current_order_id != locked_vehicle.current_order_id) {
          return std::nullopt;
        }
        const bool owns_order =
            vehicle_owns_current_order(locked_vehicle, order);
        if ((!locked_vehicle.current_order_id.empty() && !owns_order) ||
            (owns_order && has_blocking_order_control(repositories_, *order))) {
          return std::nullopt;
        }
        repositories_.vehicles->save(vehicle);
        return vehicle;
      });
}

std::optional<Vehicle> KernelEngine::get_vehicle(
    const std::string& vehicle_id) const {
  return repositories_.vehicles->find_by_id(vehicle_id);
}

std::optional<Vehicle> KernelEngine::get_vehicle_by_vda_identity(
    const std::string& manufacturer, const std::string& serial_number) const {
  return repositories_.vehicles->find_by_vda_identity(manufacturer,
                                                      serial_number);
}

std::vector<Vehicle> KernelEngine::list_vehicles() const {
  return repositories_.vehicles->list();
}

TransportOrder KernelEngine::create_order(
    const CreateTransportOrderRequest& request) {
  if (request.external_order_id.empty()) {
    throw std::invalid_argument("external_order_id is required");
  }
  if (request.pickup_location_code.empty()) {
    throw std::invalid_argument("pickup_location_code is required");
  }
  if (request.dropoff_location_code.empty()) {
    throw std::invalid_argument("dropoff_location_code is required");
  }

  TransportOrder order;
  order.order_id = make_id("to");
  order.external_order_id = request.external_order_id;
  order.source_system = request.source_system;
  order.pickup_location_code = request.pickup_location_code;
  order.dropoff_location_code = request.dropoff_location_code;
  order.priority = request.priority;
  order.status = TransportOrderStatus::Accepted;
  order.site_code = request.site_code;

  repositories_.orders->save(order);
  return repositories_.orders->find_by_id(order.order_id).value_or(order);
}

std::optional<TransportOrder> KernelEngine::get_order(
    const std::string& order_id) const {
  return repositories_.orders->find_by_id(order_id);
}

std::optional<ControlCommand> KernelEngine::get_cancel_command(
    const std::string& order_id) const {
  return repositories_.control_commands->find_by_order_and_type(
      order_id, ControlCommandType::CancelOrder);
}

std::optional<ControlCommand> KernelEngine::get_latest_control_command(
    const std::string& order_id) const {
  return repositories_.control_commands->find_latest_by_order(order_id);
}

KernelOrderControlRequestResult KernelEngine::get_order_control_command(
    const std::string& order_id, const std::string& command_id) const {
  KernelOrderControlRequestResult result;
  const auto order = repositories_.orders->find_by_id(order_id);
  if (!order) {
    result.status = KernelOrderControlRequestStatus::NotFound;
    result.reason_code = "ORDER_NOT_FOUND";
    result.reason_message = "Transport order not found";
    return result;
  }
  result.order = *order;
  const auto command = repositories_.control_commands->find_by_id(command_id);
  if (!command || command->order_id != order_id ||
      !is_pause_control_type(command->type)) {
    result.status = KernelOrderControlRequestStatus::NotFound;
    result.reason_code = "ORDER_CONTROL_COMMAND_NOT_FOUND";
    result.reason_message = "Order control command not found";
    return result;
  }
  result.command = *command;
  const auto message =
      repositories_.outbox->find_by_control_command_id(command_id);
  if (!message) {
    result.status = KernelOrderControlRequestStatus::Inconsistent;
    result.reason_code = "ORDER_CONTROL_OUTBOX_MESSAGE_NOT_FOUND";
    result.reason_message =
        "Order control command has no durable outbox message";
    return result;
  }
  result.publish = publish_result_from_outbox(*message);
  result.status = KernelOrderControlRequestStatus::Accepted;
  return result;
}

std::vector<TransportOrder> KernelEngine::list_orders() const {
  return repositories_.orders->list();
}

std::optional<KernelDispatchOutcome> KernelEngine::dispatch_order(
    const std::string& order_id, const std::string& vehicle_id) {
  std::optional<DispatchResult> persisted_dispatch;
  std::optional<Vda5050OutboxMessage> outbox_message;
  repositories_.transactions->run_in_transaction([&] {
    const auto order = repositories_.orders->find_by_id_for_update(order_id);
    const auto vehicle =
        repositories_.vehicles->find_by_id_for_update(vehicle_id);
    if (!order || !vehicle || is_terminal_order(order->status) ||
        has_blocking_order_control(repositories_, *order) ||
        !is_assignable_vehicle(*vehicle)) {
      return;
    }

    auto dispatching = *order;
    dispatching.status = TransportOrderStatus::Dispatching;
    auto dispatch = dispatch_dry_run(dispatching, *vehicle);
    dispatch.publish_topic = publisher_.topic_for(dispatch.route_segment);
    repositories_.orders->save(dispatch.order);
    repositories_.vehicles->save(dispatch.vehicle);
    repositories_.dispatches->save_task_steps(order_id, dispatch.task_steps);
    repositories_.dispatches->save_dispatch_result(dispatch);
    outbox_message = enqueue_vda5050_order(dispatch);
    persisted_dispatch = dispatch;
  });

  if (!persisted_dispatch) {
    return std::nullopt;
  }
  const auto publish = publish_or_queue(*persisted_dispatch, outbox_message);
  return KernelDispatchOutcome{*persisted_dispatch, publish};
}

std::optional<KernelDispatchOutcome> KernelEngine::dispatch_order_via_rmf(
    const std::string& order_id, RmfTaskClient& rmf_client) {
  const auto request = begin_rmf_dispatch(order_id);
  if (!request) {
    return std::nullopt;
  }

  const auto submission =
      rmf_client.submit_task(*request,
                             repositories_.vehicles->list());
  return apply_rmf_task_submission(order_id, submission);
}

std::optional<RmfTaskRequest> KernelEngine::begin_rmf_dispatch(
    const std::string& order_id) {
  std::optional<RmfTaskRequest> result;
  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order || is_terminal_order(order->status) ||
        has_blocking_order_control(repositories_, *order)) {
      return;
    }

    order->status = TransportOrderStatus::Dispatching;
    order->current_step = "RMF_TASK_SUBMITTING";
    repositories_.orders->save(*order);
    sync_dispatch_order_snapshot(repositories_, *order);
    result = build_rmf_task_request(*order);
  });
  return result;
}

std::optional<KernelDispatchOutcome> KernelEngine::apply_rmf_task_submission(
    const std::string& order_id, const RmfTaskSubmission& submission) {
  return apply_rmf_task_submission_result(order_id, submission).outcome;
}

RmfSubmissionApplyResult KernelEngine::apply_rmf_task_submission_result(
    const std::string& order_id, const RmfTaskSubmission& submission) {
  RmfSubmissionApplyResult result;
  std::optional<DispatchResult> dispatch_to_publish;
  std::optional<Vda5050OutboxMessage> outbox_message;

  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order) {
      result = {RmfSubmissionApplyStatus::NotFound, false, std::nullopt,
                std::nullopt, "ORDER_NOT_FOUND", "Transport order not found"};
      return;
    }

    const auto receipt =
        repositories_.dispatches->find_rmf_submission_receipt(order_id);
    if (receipt) {
      if (!equivalent_rmf_submissions(receipt->submission, submission)) {
        result = {
            RmfSubmissionApplyStatus::Conflict,
            false,
            std::nullopt,
            order,
            "RMF_SUBMISSION_CONFLICT",
            "RMF task or route conflicts with the persisted submission",
        };
        return;
      }
      const auto existing =
          repositories_.dispatches->find_dispatch_result(order_id);
      if (receipt->phase == RmfSubmissionReceiptPhase::Applied) {
        if (!existing) {
          result = {RmfSubmissionApplyStatus::Inconsistent,
                    false,
                    std::nullopt,
                    order,
                    "RMF_SUBMISSION_STATE_INCONSISTENT",
                    "Applied RMF receipt has no dispatch result"};
          return;
        }
        dispatch_to_publish = *existing;
        outbox_message = enqueue_vda5050_order(*dispatch_to_publish);
        result = {RmfSubmissionApplyStatus::Applied, true, std::nullopt, order,
                  "", ""};
        return;
      }
      if (existing) {
        result = {RmfSubmissionApplyStatus::Inconsistent,
                  false,
                  std::nullopt,
                  order,
                  "RMF_SUBMISSION_STATE_INCONSISTENT",
                  "Rejected RMF receipt unexpectedly has a dispatch result"};
        return;
      }
      result = {RmfSubmissionApplyStatus::Rejected, true, std::nullopt, order,
                receipt->reason_code, receipt->reason_message};
      return;
    }

    const auto legacy_dispatch =
        repositories_.dispatches->find_dispatch_result(order_id);
    if (legacy_dispatch) {
      if (!equivalent_legacy_applied_submission(order_id, submission,
                                                 *legacy_dispatch)) {
        result = {
            RmfSubmissionApplyStatus::Conflict,
            false,
            std::nullopt,
            order,
            "RMF_SUBMISSION_CONFLICT",
            "RMF task or route conflicts with the persisted dispatch",
        };
        return;
      }
      repositories_.dispatches->save_rmf_submission_receipt(
          order_id, RmfSubmissionReceipt{RmfSubmissionReceiptPhase::Applied,
                                         submission, "", ""});
      dispatch_to_publish = *legacy_dispatch;
      outbox_message = enqueue_vda5050_order(*dispatch_to_publish);
      result = {RmfSubmissionApplyStatus::Applied, true, std::nullopt, order,
                "", ""};
      return;
    }

    if (is_terminal_order(order->status) ||
        has_blocking_order_control(repositories_, *order) ||
        order->status != TransportOrderStatus::Dispatching) {
      result = {RmfSubmissionApplyStatus::NotAllowed,
                false,
                std::nullopt,
                order,
                "RMF_SUBMISSION_NOT_ALLOWED",
                "Transport order cannot accept RMF submission"};
      return;
    }

    const auto reject = [&](const std::string& reason_code,
                            const std::string& current_step,
                            const std::string& reason_message) {
      order->status = TransportOrderStatus::ManualRequired;
      order->current_step = current_step;
      repositories_.orders->save(*order);
      sync_dispatch_order_snapshot(repositories_, *order);
      repositories_.dispatches->save_rmf_submission_receipt(
          order_id,
          RmfSubmissionReceipt{RmfSubmissionReceiptPhase::Rejected,
                               submission, reason_code, reason_message});
      result = {RmfSubmissionApplyStatus::Rejected, false, std::nullopt, order,
                reason_code, reason_message};
    };

    if (!submission.accepted || !submission.route_plan) {
      const auto reason =
          submission.message.empty() ? "RMF_TASK_FAILED" : submission.message;
      reject("RMF_TASK_REJECTED", reason, reason);
      return;
    }

    const auto& route_plan = *submission.route_plan;
    if (submission.task_id.empty() ||
        route_plan.task_id != submission.task_id ||
        route_plan.order_id != order_id || route_plan.vehicle_id.empty() ||
        route_plan.fleet_id.empty()) {
      reject("RMF_ROUTE_IDENTITY_MISMATCH", "RMF_ROUTE_IDENTITY_MISMATCH",
             "RMF route identity does not match the transport order");
      return;
    }

    if (!has_valid_rmf_route_topology(route_plan) ||
        !route_matches_order_runtime_map(route_plan, *order)) {
      reject("RMF_ROUTE_TOPOLOGY_INVALID", "RMF_ROUTE_TOPOLOGY_INVALID",
             "RMF route topology or runtime map identity is invalid");
      return;
    }

    auto vehicle = repositories_.vehicles->find_by_id_for_update(
        submission.assigned_vehicle_id);
    if (!vehicle || !is_assignable_vehicle(*vehicle) ||
        route_plan.vehicle_id != vehicle->vehicle_id ||
        route_plan.fleet_id != vehicle->fleet_id) {
      reject("RMF_ASSIGNED_VEHICLE_NOT_AVAILABLE",
             "RMF_ASSIGNED_VEHICLE_NOT_AVAILABLE",
             "RMF assigned vehicle is not available");
      return;
    }

    auto dispatch = build_dispatch_from_rmf_plan(*order, *vehicle, route_plan);
    dispatch.publish_topic = publisher_.topic_for(dispatch.route_segment);
    repositories_.orders->save(dispatch.order);
    repositories_.vehicles->save(dispatch.vehicle);
    repositories_.dispatches->save_task_steps(order_id, dispatch.task_steps);
    repositories_.dispatches->save_dispatch_result(dispatch);
    repositories_.dispatches->save_rmf_submission_receipt(
        order_id, RmfSubmissionReceipt{RmfSubmissionReceiptPhase::Applied,
                                       submission, "", ""});
    outbox_message = enqueue_vda5050_order(dispatch);
    dispatch_to_publish = dispatch;
    result = {RmfSubmissionApplyStatus::Applied, false, std::nullopt,
              dispatch.order, "", ""};
  });

  if (dispatch_to_publish) {
    const auto publish = publish_or_queue(*dispatch_to_publish, outbox_message);
    result.outcome =
        KernelDispatchOutcome{*dispatch_to_publish, publish, result.replayed};
  }
  return result;
}

RmfNavigationIntentApplyResult
KernelEngine::apply_rmf_navigation_intent_result(
    const std::string& order_id, const RmfNavigationIntent& intent) {
  RmfNavigationIntentApplyResult result;
  std::optional<DispatchResult> dispatch_to_publish;
  std::optional<Vda5050OutboxMessage> outbox_message;

  if (!transactional_outbox_enabled_) {
    return {RmfSubmissionApplyStatus::NotAllowed,
            false,
            std::nullopt,
            repositories_.orders->find_by_id(order_id),
            "RMF_NAVIGATION_REQUIRES_TRANSACTIONAL_OUTBOX",
            "Progressive RMF navigation requires postgres-outbox mode"};
  }

  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order) {
      result = {RmfSubmissionApplyStatus::NotFound, false, std::nullopt,
                std::nullopt, "ORDER_NOT_FOUND", "Transport order not found"};
      return;
    }

    const auto persisted_intent =
        repositories_.dispatches->find_rmf_navigation_intent_receipt(
            order_id, intent.intent_id);
    if (persisted_intent) {
      if (!equivalent_rmf_navigation_intents(persisted_intent->intent,
                                             intent)) {
        result = {RmfSubmissionApplyStatus::Conflict,
                  false,
                  std::nullopt,
                  order,
                  "RMF_NAVIGATION_INTENT_CONFLICT",
                  "intentId conflicts with the persisted navigation intent"};
        return;
      }
      const auto vehicle = repositories_.vehicles->find_by_id(
          intent.aggregate_route.vehicle_id);
      if (!vehicle) {
        result = {RmfSubmissionApplyStatus::Inconsistent,
                  false,
                  std::nullopt,
                  order,
                  "RMF_NAVIGATION_STATE_INCONSISTENT",
                  "Persisted navigation intent vehicle no longer exists"};
        return;
      }
      auto replay = build_dispatch_from_rmf_plan(
          *order, *vehicle, persisted_intent->intent.aggregate_route);
      replay.order = *order;
      replay.vehicle = *vehicle;
      replay.task_steps =
          repositories_.dispatches->find_task_steps(order_id);
      replay.route_segment.order_update_id =
          persisted_intent->vda_order_update_id;
      replay.route_segment.completes_order =
          persisted_intent->intent.route_complete;
      auto fragment = convert_rmf_plan_to_route_segment(
          persisted_intent->intent.fragment_route, *order, *vehicle);
      align_fragment_sequence_ids(
          fragment, replay.route_segment,
          persisted_intent->intent.navigation_sequence > 1);
      fragment.order_update_id = persisted_intent->vda_order_update_id;
      fragment.completes_order = persisted_intent->intent.route_complete;
      replay.vda_order_json = build_vda5050_order_json(fragment);
      replay.publish_topic = publisher_.topic_for(fragment);
      outbox_message = repositories_.outbox->find_by_deduplication_key(
          vda5050_outbox_deduplication_key(fragment));
      if (!outbox_message) {
        result = {RmfSubmissionApplyStatus::Inconsistent,
                  false,
                  std::nullopt,
                  order,
                  "RMF_NAVIGATION_STATE_INCONSISTENT",
                  "Persisted navigation intent has no outbox command"};
        return;
      }
      dispatch_to_publish = replay;
      result = {RmfSubmissionApplyStatus::Applied, true, std::nullopt, order,
                "", ""};
      return;
    }

    if (intent.intent_id.empty() || intent.navigation_sequence <= 0 ||
        !matching_navigation_route_identity(order_id, intent) ||
        !has_valid_rmf_route_topology(intent.fragment_route) ||
        !has_valid_rmf_route_topology(intent.aggregate_route) ||
        !route_matches_order_runtime_map(intent.fragment_route, *order) ||
        !route_matches_order_runtime_map(intent.aggregate_route, *order)) {
      result = {RmfSubmissionApplyStatus::Conflict,
                false,
                std::nullopt,
                order,
                "RMF_NAVIGATION_INTENT_INVALID",
                "Navigation intent identity or route topology is invalid"};
      return;
    }

    const auto reaches_dropoff =
        !intent.aggregate_route.waypoints.empty() &&
        intent.aggregate_route.waypoints.back().location_code ==
            order->dropoff_location_code;
    if (intent.route_complete != reaches_dropoff) {
      result = {RmfSubmissionApplyStatus::Conflict,
                false,
                std::nullopt,
                order,
                "RMF_NAVIGATION_COMPLETION_MISMATCH",
                "routeComplete must match the aggregate route destination"};
      return;
    }

    const auto latest =
        repositories_.dispatches->find_latest_rmf_navigation_intent_receipt(
            order_id);
    if (latest && latest->intent.route_complete) {
      result = {RmfSubmissionApplyStatus::NotAllowed,
                false,
                std::nullopt,
                order,
                "RMF_NAVIGATION_ALREADY_COMPLETE",
                "Final RMF navigation intent is already durable"};
      return;
    }
    const auto expected_sequence =
        latest ? latest->intent.navigation_sequence + 1 : 1;
    if (intent.navigation_sequence != expected_sequence) {
      result = {RmfSubmissionApplyStatus::Conflict,
                false,
                std::nullopt,
                order,
                "RMF_NAVIGATION_SEQUENCE_CONFLICT",
                "Navigation sequence must be the next durable sequence"};
      return;
    }

    const auto existing =
        repositories_.dispatches->find_dispatch_result(order_id);
    if ((!latest && existing) || (latest && !existing)) {
      result = {RmfSubmissionApplyStatus::Inconsistent,
                false,
                std::nullopt,
                order,
                "RMF_NAVIGATION_STATE_INCONSISTENT",
                "Navigation receipts and dispatch state disagree"};
      return;
    }
    if (has_blocking_order_control(repositories_, *order) ||
        (!latest && order->status != TransportOrderStatus::Dispatching) ||
        (latest && order->status != TransportOrderStatus::Assigned)) {
      result = {RmfSubmissionApplyStatus::NotAllowed,
                false,
                std::nullopt,
                order,
                "RMF_NAVIGATION_NOT_ALLOWED",
                "Transport order cannot accept a navigation intent"};
      return;
    }

    auto vehicle = repositories_.vehicles->find_by_id_for_update(
        intent.aggregate_route.vehicle_id);
    const auto first_intent = !latest;
    const auto vehicle_matches =
        vehicle &&
        ((first_intent && is_assignable_vehicle(*vehicle)) ||
         (!first_intent && order->assigned_vehicle_id == vehicle->vehicle_id &&
          vehicle->current_order_id == order_id &&
          vehicle->connection_status == ConnectionStatus::Online &&
          vehicle->status == VehicleStatus::Executing));
    if (!vehicle_matches ||
        intent.aggregate_route.fleet_id != vehicle->fleet_id) {
      result = {RmfSubmissionApplyStatus::Conflict,
                false,
                std::nullopt,
                order,
                "RMF_ASSIGNED_VEHICLE_NOT_AVAILABLE",
                "RMF navigation vehicle is not available for this order"};
      return;
    }

    auto fragment_segment = convert_rmf_plan_to_route_segment(
        intent.fragment_route, *order, *vehicle);
    if ((first_intent &&
         !equivalent_rmf_route_elements(intent.fragment_route,
                                        intent.aggregate_route)) ||
        (!first_intent &&
         !navigation_route_extends_intent(latest->intent, intent))) {
      result = {RmfSubmissionApplyStatus::Conflict,
                false,
                std::nullopt,
                order,
                "RMF_NAVIGATION_ROUTE_CONFLICT",
                "Aggregate route is not an exact append of the fragment"};
      return;
    }

    auto dispatch = build_dispatch_from_rmf_plan(
        *order, *vehicle, intent.aggregate_route);
    if (!first_intent) {
      dispatch.order = *order;
      dispatch.vehicle = *vehicle;
      dispatch.task_steps =
          repositories_.dispatches->find_task_steps(order_id);
    }
    dispatch.route_segment.order_update_id =
        repositories_.outbox->next_order_update_id(
            dispatch.route_segment.vda_order_id);
    dispatch.route_segment.completes_order = intent.route_complete;
    fragment_segment.order_update_id = dispatch.route_segment.order_update_id;
    fragment_segment.completes_order = intent.route_complete;
    align_fragment_sequence_ids(fragment_segment, dispatch.route_segment,
                                !first_intent);
    dispatch.vda_order_json = build_vda5050_order_json(fragment_segment);
    dispatch.publish_topic = publisher_.topic_for(fragment_segment);

    repositories_.orders->save(dispatch.order);
    repositories_.vehicles->save(dispatch.vehicle);
    if (first_intent) {
      repositories_.dispatches->save_task_steps(order_id,
                                                dispatch.task_steps);
    }
    repositories_.dispatches->save_dispatch_result(dispatch);
    outbox_message = enqueue_vda5050_order(dispatch);
    if (!outbox_message) {
      throw std::runtime_error(
          "transactional navigation intent did not create an outbox command");
    }
    repositories_.dispatches->save_rmf_navigation_intent_receipt(
        order_id, RmfNavigationIntentReceipt{
                      intent, dispatch.route_segment.order_update_id});
    if (intent.route_complete) {
      repositories_.dispatches->save_rmf_submission_receipt(
          order_id,
          RmfSubmissionReceipt{
              RmfSubmissionReceiptPhase::Applied,
              RmfTaskSubmission{true,
                                intent.aggregate_route.task_id,
                                RmfTaskStatus::Executing,
                                intent.aggregate_route.vehicle_id,
                                "",
                                intent.aggregate_route},
              "",
              ""});
    }
    dispatch_to_publish = dispatch;
    result = {RmfSubmissionApplyStatus::Applied, false, std::nullopt,
              dispatch.order, "", ""};
  });

  if (dispatch_to_publish) {
    const auto publish = publish_or_queue(*dispatch_to_publish, outbox_message);
    result.outcome = KernelDispatchOutcome{
        *dispatch_to_publish, publish, result.replayed};
  }
  return result;
}

std::optional<TransportOrder> KernelEngine::pause_order(
    const std::string& order_id) {
  std::optional<TransportOrder> result;
  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order || is_terminal_order(order->status)) {
      return;
    }
    result = *order;
    if (has_unresolved_cancel(repositories_, *order) ||
        order->status == TransportOrderStatus::Paused) {
      return;
    }

    std::optional<Vehicle> vehicle;
    if (!order->assigned_vehicle_id.empty()) {
      vehicle = repositories_.vehicles->find_by_id_for_update(
          order->assigned_vehicle_id);
      if (vehicle && vehicle->current_order_id != order_id) {
        vehicle.reset();
      }
    }
    order->status = TransportOrderStatus::Paused;
    order->current_step = "PAUSED";
    repositories_.orders->save(*order);
    sync_dispatch_order_snapshot(repositories_, *order);

    if (vehicle && vehicle->status != VehicleStatus::Offline &&
        vehicle->status != VehicleStatus::Error &&
        vehicle->status != VehicleStatus::Maintenance) {
      vehicle->status = VehicleStatus::Paused;
      repositories_.vehicles->save(*vehicle);
    }
    result = *order;
  });
  return result;
}

std::optional<TransportOrder> KernelEngine::resume_order(
    const std::string& order_id) {
  std::optional<TransportOrder> result;
  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order || order->status != TransportOrderStatus::Paused) {
      return;
    }
    result = *order;
    if (has_unresolved_cancel(repositories_, *order)) {
      return;
    }

    std::optional<Vehicle> vehicle;
    if (!order->assigned_vehicle_id.empty()) {
      vehicle = repositories_.vehicles->find_by_id_for_update(
          order->assigned_vehicle_id);
      if (vehicle && vehicle->current_order_id != order_id) {
        vehicle.reset();
      }
    }
    if (!vehicle) {
      order->status = TransportOrderStatus::ManualRequired;
      order->current_step = "RESUME_REQUIRES_ASSIGNED_VEHICLE";
      repositories_.orders->save(*order);
      sync_dispatch_order_snapshot(repositories_, *order);
      result = *order;
      return;
    }
    if (vehicle->connection_status != ConnectionStatus::Online) {
      order->status = TransportOrderStatus::ManualRequired;
      order->current_step = "RESUME_REQUIRES_ONLINE_VEHICLE";
      repositories_.orders->save(*order);
      sync_dispatch_order_snapshot(repositories_, *order);
      result = *order;
      return;
    }

    order->status = TransportOrderStatus::Assigned;
    order->current_step = "RESUMED";
    repositories_.orders->save(*order);
    sync_dispatch_order_snapshot(repositories_, *order);
    vehicle->status = VehicleStatus::Executing;
    repositories_.vehicles->save(*vehicle);
    result = *order;
  });
  return result;
}

KernelOrderControlRequestResult KernelEngine::request_order_pause(
    const std::string& order_id, const OrderControlRequest& request) {
  return request_order_pause_change(
      order_id, ControlCommandType::StartPause, request);
}

KernelOrderControlRequestResult KernelEngine::request_order_resume(
    const std::string& order_id, const OrderControlRequest& request) {
  return request_order_pause_change(
      order_id, ControlCommandType::StopPause, request);
}

KernelOrderControlRequestResult KernelEngine::request_vehicle_pause(
    const std::string& vehicle_id, const OrderControlRequest& request) {
  return request_vehicle_pause_change(
      vehicle_id, ControlCommandType::StartPause, request);
}

KernelOrderControlRequestResult KernelEngine::request_vehicle_resume(
    const std::string& vehicle_id, const OrderControlRequest& request) {
  return request_vehicle_pause_change(
      vehicle_id, ControlCommandType::StopPause, request);
}

KernelOrderControlRequestResult KernelEngine::request_vehicle_pause_change(
    const std::string& vehicle_id, const ControlCommandType type,
    const OrderControlRequest& request) {
  KernelOrderControlRequestResult result;
  if (!is_pause_control_type(type)) {
    result.status = KernelOrderControlRequestStatus::NotAllowed;
    result.reason_code = "VEHICLE_CONTROL_TYPE_NOT_SUPPORTED";
    result.reason_message = "Unsupported vehicle control command";
    return result;
  }
  if (!transactional_outbox_enabled_) {
    result.status = KernelOrderControlRequestStatus::NotAllowed;
    result.reason_code = "DURABLE_VEHICLE_CONTROL_UNAVAILABLE";
    result.reason_message =
        "Durable vehicle control requires the transactional outbox";
    return result;
  }
  if (!is_valid_order_control_idempotency_key(request.idempotency_key) ||
      !is_valid_order_control_reason(request.reason)) {
    result.status = KernelOrderControlRequestStatus::NotAllowed;
    result.reason_code = "VALIDATION_ERROR";
    result.reason_message =
        "Idempotency-Key and a non-empty reason are required";
    return result;
  }

  const auto request_sha =
      vehicle_control_request_sha256(type, request.reason);
  std::string observed_order_id;
  repositories_.transactions->run_in_transaction([&] {
    // Vehicle aliases own an idempotency namespace that survives assignment
    // changes. Resolve it before looking at current_order_id so a delayed
    // retry can never be retargeted to a newer order.
    if (resolve_vehicle_control_replay(
            repositories_, vehicle_id, type, request, request_sha,
            result)) {
      return;
    }

    // Deliberately observe without taking the vehicle lock. The mutation path
    // below obtains locks in the global order -> vehicle order, then fences
    // this observation by checking both sides of ownership again.
    const auto vehicle = repositories_.vehicles->find_by_id(vehicle_id);
    if (!vehicle) {
      result.status = KernelOrderControlRequestStatus::NotFound;
      result.reason_code = "VEHICLE_NOT_FOUND";
      result.reason_message = "Vehicle not found";
      return;
    }
    if (vehicle->current_order_id.empty()) {
      result.status = KernelOrderControlRequestStatus::NotAllowed;
      result.reason_code = "VEHICLE_CONTROL_NO_ACTIVE_ORDER";
      result.reason_message = "Vehicle has no active transport order";
      return;
    }
    observed_order_id = vehicle->current_order_id;
  });

  if (!observed_order_id.empty() &&
      result.status != KernelOrderControlRequestStatus::Accepted) {
    auto scoped_request = request;
    scoped_request.expected_vehicle_id = vehicle_id;
    return request_order_pause_change(observed_order_id, type,
                                      scoped_request,
                                      ControlRequestScope::Vehicle);
  }
  return result;
}

KernelOrderControlRequestResult KernelEngine::request_order_pause_change(
    const std::string& order_id, const ControlCommandType type,
    const OrderControlRequest& request,
    const ControlRequestScope request_scope) {
  KernelOrderControlRequestResult result;
  const bool vehicle_scoped =
      request_scope == ControlRequestScope::Vehicle;
  if (!is_pause_control_type(type)) {
    result.status = KernelOrderControlRequestStatus::NotAllowed;
    result.reason_code = vehicle_scoped
                             ? "VEHICLE_CONTROL_TYPE_NOT_SUPPORTED"
                             : "ORDER_CONTROL_TYPE_NOT_SUPPORTED";
    result.reason_message = vehicle_scoped
                                ? "Unsupported vehicle control command"
                                : "Unsupported order control command";
    return result;
  }
  if (!transactional_outbox_enabled_) {
    result.status = KernelOrderControlRequestStatus::NotAllowed;
    result.reason_code = vehicle_scoped
                             ? "DURABLE_VEHICLE_CONTROL_UNAVAILABLE"
                             : "DURABLE_ORDER_CONTROL_UNAVAILABLE";
    result.reason_message =
        vehicle_scoped
            ? "Durable vehicle control requires the transactional outbox"
            : "Durable order control requires the transactional outbox";
    return result;
  }
  if (!is_valid_order_control_idempotency_key(request.idempotency_key) ||
      !is_valid_order_control_reason(request.reason)) {
    result.status = KernelOrderControlRequestStatus::NotAllowed;
    result.reason_code = "VALIDATION_ERROR";
    result.reason_message =
        "Idempotency-Key and a non-empty reason are required";
    return result;
  }

  const auto request_sha =
      vehicle_scoped
          ? vehicle_control_request_sha256(type, request.reason)
          : order_control_request_sha256(request.reason);
  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order) {
      result.status = vehicle_scoped
                          ? KernelOrderControlRequestStatus::Inconsistent
                          : KernelOrderControlRequestStatus::NotFound;
      result.reason_code = vehicle_scoped
                               ? "VEHICLE_CONTROL_OWNERSHIP_CONFLICT"
                               : "ORDER_NOT_FOUND";
      result.reason_message = vehicle_scoped
                                  ? "Observed vehicle ownership changed"
                                  : "Transport order not found";
      return;
    }
    result.order = *order;

    // Recheck the vehicle-wide namespace after taking the observed order
    // lock. Another request may have completed against a newer assignment
    // between the vehicle observation and this transaction. Its receipt wins;
    // never retarget the same key to the stale observed order.
    if (vehicle_scoped &&
        resolve_vehicle_control_replay(
            repositories_, request.expected_vehicle_id, type, request,
            request_sha, result)) {
      return;
    }

    const auto replay =
        repositories_.control_commands->find_by_order_and_idempotency(
            order_id, request.idempotency_key);
    if (replay) {
      if (replay->request_scope != request_scope || replay->type != type ||
          replay->request_sha256 != request_sha ||
          replay->reason != request.reason) {
        result.status = KernelOrderControlRequestStatus::Conflict;
        result.reason_code = "IDEMPOTENCY_KEY_CONFLICT";
        result.reason_message =
            "Idempotency-Key is already bound to another request";
        return;
      }
      const auto message =
          repositories_.outbox->find_by_control_command_id(
              replay->command_id);
      if (!message) {
        result.status = KernelOrderControlRequestStatus::Inconsistent;
        result.reason_code =
            vehicle_scoped
                ? "VEHICLE_CONTROL_OUTBOX_MESSAGE_NOT_FOUND"
                : "ORDER_CONTROL_OUTBOX_MESSAGE_NOT_FOUND";
        result.reason_message =
            vehicle_scoped
                ? "Persisted vehicle control command has no durable outbox message"
                : "Persisted order control command has no durable outbox message";
        return;
      }
      result.status = KernelOrderControlRequestStatus::Accepted;
      result.command = *replay;
      result.publish = publish_result_from_outbox(*message);
      result.idempotent_replay = true;
      return;
    }

    const auto cancel_command =
        repositories_.control_commands->find_by_order_and_type(
            order_id, ControlCommandType::CancelOrder);
    if (cancel_command || is_terminal_order(order->status) ||
        order->status == TransportOrderStatus::CancelRequested ||
        order->status == TransportOrderStatus::ManualRequired) {
      result.status = KernelOrderControlRequestStatus::NotAllowed;
      const bool cancel_in_progress =
          order->status == TransportOrderStatus::CancelRequested ||
          (cancel_command && cancel_command->status ==
                                 ControlCommandStatus::Requested);
      result.reason_code =
          cancel_in_progress
              ? (vehicle_scoped ? "VEHICLE_CONTROL_IN_PROGRESS"
                                : "ORDER_CONTROL_IN_PROGRESS")
              : (type == ControlCommandType::StartPause
                     ? (vehicle_scoped ? "VEHICLE_PAUSE_NOT_ALLOWED"
                                       : "ORDER_PAUSE_NOT_ALLOWED")
                     : (vehicle_scoped ? "VEHICLE_RESUME_NOT_ALLOWED"
                                       : "ORDER_RESUME_NOT_ALLOWED"));
      result.reason_message =
          "Transport order is not eligible for this control command";
      return;
    }

    const auto latest =
        repositories_.control_commands->find_latest_by_order(order_id);
    if (vehicle_scoped && latest &&
        latest->status == ControlCommandStatus::Requested) {
      result.status = KernelOrderControlRequestStatus::NotAllowed;
      result.reason_code = "VEHICLE_CONTROL_IN_PROGRESS";
      result.reason_message =
          "Vehicle already has an active order control command";
      return;
    }
    if (type == ControlCommandType::StartPause) {
      if (!is_pause_restorable_order_status(order->status) ||
          (latest && pause_control_blocks_order(*latest))) {
        result.status = KernelOrderControlRequestStatus::NotAllowed;
        result.reason_code =
            latest && pause_control_blocks_order(*latest)
                ? (vehicle_scoped ? "VEHICLE_CONTROL_IN_PROGRESS"
                                  : "ORDER_CONTROL_IN_PROGRESS")
                : (vehicle_scoped ? "VEHICLE_PAUSE_NOT_ALLOWED"
                                  : "ORDER_PAUSE_NOT_ALLOWED");
        result.reason_message =
            "Transport order cannot start another pause cycle";
        return;
      }
    } else {
      if (order->status != TransportOrderStatus::Paused || !latest ||
          latest->type != ControlCommandType::StartPause ||
          latest->status != ControlCommandStatus::Finished ||
          !latest->restore_order_status ||
          !latest->restore_vehicle_status) {
        result.status = KernelOrderControlRequestStatus::NotAllowed;
        result.reason_code = vehicle_scoped
                                 ? "VEHICLE_RESUME_NOT_ALLOWED"
                                 : "ORDER_RESUME_NOT_ALLOWED";
        result.reason_message =
            "Transport order has no completed pause cycle to resume";
        return;
      }
    }

    auto dispatch =
        repositories_.dispatches->find_dispatch_result(order_id);
    if (!dispatch || order->assigned_vehicle_id.empty()) {
      result.status = KernelOrderControlRequestStatus::Inconsistent;
      result.reason_code = vehicle_scoped
                               ? "VEHICLE_CONTROL_OWNERSHIP_CONFLICT"
                               : "ORDER_CONTROL_OWNERSHIP_CONFLICT";
      result.reason_message =
          "Transport order has no current vehicle dispatch";
      return;
    }
    auto vehicle = repositories_.vehicles->find_by_id_for_update(
        order->assigned_vehicle_id);
    if (vehicle_scoped && vehicle &&
        resolve_vehicle_control_replay(
            repositories_, request.expected_vehicle_id, type, request,
            request_sha, result)) {
      return;
    }
    if (!vehicle || vehicle->current_order_id != order_id ||
        dispatch->vehicle.vehicle_id != vehicle->vehicle_id ||
        dispatch->route_segment.vehicle_id != vehicle->vehicle_id ||
        dispatch->route_segment.order_id != order_id ||
        (!request.expected_vehicle_id.empty() &&
         request.expected_vehicle_id != vehicle->vehicle_id)) {
      result.status = KernelOrderControlRequestStatus::Inconsistent;
      result.reason_code = vehicle_scoped
                               ? "VEHICLE_CONTROL_OWNERSHIP_CONFLICT"
                               : "ORDER_CONTROL_OWNERSHIP_CONFLICT";
      result.reason_message =
          "Transport order and vehicle ownership do not match";
      return;
    }
    if (vehicle->connection_status != ConnectionStatus::Online) {
      result.status = KernelOrderControlRequestStatus::NotAllowed;
      result.reason_code = vehicle_scoped
                               ? "VEHICLE_CONTROL_VEHICLE_OFFLINE"
                               : "ORDER_CONTROL_VEHICLE_OFFLINE";
      result.reason_message =
          "Assigned vehicle must be online for pause or resume";
      return;
    }
    if (type == ControlCommandType::StartPause &&
        (!is_pause_restorable_vehicle_status(vehicle->status) ||
         !matching_restore_pair(order->status, vehicle->status))) {
      result.status = KernelOrderControlRequestStatus::NotAllowed;
      result.reason_code = vehicle_scoped
                               ? "VEHICLE_PAUSE_NOT_ALLOWED"
                               : "ORDER_PAUSE_NOT_ALLOWED";
      result.reason_message =
          "Assigned vehicle is not in a restorable execution state";
      return;
    }
    if (type == ControlCommandType::StopPause &&
        vehicle->status != VehicleStatus::Paused) {
      result.status = KernelOrderControlRequestStatus::NotAllowed;
      result.reason_code = vehicle_scoped
                               ? "VEHICLE_RESUME_NOT_ALLOWED"
                               : "ORDER_RESUME_NOT_ALLOWED";
      result.reason_message =
          "Assigned vehicle is not confirmed paused";
      return;
    }

    const auto current_order_delivery =
        repositories_.outbox->find_by_deduplication_key(
            vda5050_outbox_deduplication_key(
                dispatch->route_segment));
    if (!current_order_delivery ||
        current_order_delivery->message_type != "ORDER" ||
        current_order_delivery->order_id != order_id ||
        current_order_delivery->vehicle_id != vehicle->vehicle_id ||
        current_order_delivery->route_segment_id !=
            dispatch->route_segment.segment_id ||
        current_order_delivery->vda_order_id !=
            dispatch->route_segment.vda_order_id ||
        current_order_delivery->vda_order_update_id !=
            dispatch->route_segment.order_update_id ||
        current_order_delivery->status == Vda5050OutboxStatus::Failed ||
        current_order_delivery->status ==
            Vda5050OutboxStatus::Superseded) {
      result.status = KernelOrderControlRequestStatus::Inconsistent;
      result.reason_code = vehicle_scoped
                               ? "VEHICLE_CONTROL_OUTBOX_HISTORY_NOT_FOUND"
                               : "VDA5050_OUTBOX_HISTORY_NOT_FOUND";
      result.reason_message =
          "Current dispatch has no deliverable durable ORDER history";
      return;
    }

    ControlCommand command;
    command.command_id = make_id(type == ControlCommandType::StartPause
                                     ? "control_start_pause"
                                     : "control_stop_pause");
    command.order_id = order_id;
    command.vehicle_id = vehicle->vehicle_id;
    command.type = type;
    command.command_sequence =
        repositories_.control_commands->next_sequence_for_order(order_id);
    command.action_id = make_id(type == ControlCommandType::StartPause
                                    ? "start_pause"
                                    : "stop_pause");
    command.header_id =
        repositories_.control_commands->next_header_id_for_vehicle(
            vehicle->vehicle_id);
    command.vda_order_id = dispatch->route_segment.vda_order_id;
    command.vda_order_update_id =
        dispatch->route_segment.order_update_id;
    command.idempotency_key = request.idempotency_key;
    command.request_sha256 = request_sha;
    command.reason = request.reason;
    command.request_scope = request_scope;
    command.status = ControlCommandStatus::Requested;
    if (type == ControlCommandType::StartPause) {
      command.restore_order_status = order->status;
      command.restore_current_step = order->current_step;
      command.restore_vehicle_status = vehicle->status;
    } else {
      command.restore_order_status = latest->restore_order_status;
      command.restore_current_step = latest->restore_current_step;
      command.restore_vehicle_status = latest->restore_vehicle_status;
    }
    repositories_.control_commands->save(command);

    order->status = type == ControlCommandType::StartPause
                        ? TransportOrderStatus::PauseRequested
                        : TransportOrderStatus::ResumeRequested;
    order->current_step = type == ControlCommandType::StartPause
                              ? "PAUSE_REQUESTED"
                              : "RESUME_REQUESTED";
    repositories_.orders->save(*order);
    dispatch->order = *order;
    repositories_.dispatches->save_dispatch_result(*dispatch);

    Vda5050OutboxMessage message;
    message.deduplication_key = control_outbox_deduplication_key(
        vehicle->manufacturer, vehicle->serial_number,
        command.action_id);
    message.order_id = order_id;
    message.vehicle_id = vehicle->vehicle_id;
    message.control_command_id = command.command_id;
    message.message_type = "INSTANT_ACTION";
    message.manufacturer = vehicle->manufacturer;
    message.serial_number = vehicle->serial_number;
    message.vda_order_id = command.vda_order_id;
    message.vda_order_update_id = command.vda_order_update_id;
    message.topic = instant_actions_topic_from_order_topic(*dispatch);
    message.payload = build_vda5050_instant_action_json(
        vehicle->manufacturer, vehicle->serial_number,
        control_action_type(type), command.action_id, command.header_id);
    message.qos = 1;
    message.retain = false;
    const auto queued =
        repositories_.outbox->enqueue_control_command(message);

    result.status = KernelOrderControlRequestStatus::Accepted;
    result.order = *order;
    result.command = command;
    result.publish = publish_result_from_outbox(queued);
  });
  return result;
}

std::optional<TransportOrder> KernelEngine::cancel_order(
    const std::string& order_id) {
  const auto result = request_order_cancel(order_id);
  return result.status == KernelCancelRequestStatus::Accepted
             ? result.order
             : std::optional<TransportOrder>{};
}

KernelCancelRequestResult KernelEngine::request_order_cancel(
    const std::string& order_id) {
  KernelCancelRequestResult result;
  std::optional<Vda5050OutboxMessage> queued_message;

  try {
    repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order) {
      result.status = KernelCancelRequestStatus::NotFound;
      result.reason_code = "ORDER_NOT_FOUND";
      result.reason_message = "Transport order not found";
      return;
    }
    result.order = *order;

    if (order->status == TransportOrderStatus::Completed) {
      result.status = KernelCancelRequestStatus::NotAllowed;
      result.reason_code = "ORDER_CANCEL_NOT_ALLOWED";
      result.reason_message = "Completed transport order cannot be canceled";
      return;
    }

    const auto persisted_command =
        repositories_.control_commands->find_by_order_and_type(
            order_id, ControlCommandType::CancelOrder);
    if (persisted_command) {
      result.action_id = persisted_command->action_id;
      result.idempotent_replay = true;
      const bool consistent =
          (persisted_command->status == ControlCommandStatus::Requested &&
           order->status == TransportOrderStatus::CancelRequested) ||
          (persisted_command->status == ControlCommandStatus::Finished &&
           order->status == TransportOrderStatus::Canceled) ||
          (persisted_command->status == ControlCommandStatus::Failed &&
           order->status == TransportOrderStatus::ManualRequired);
      if (!consistent) {
        result.status = KernelCancelRequestStatus::Inconsistent;
        result.reason_code = "CANCEL_COMMAND_STATE_INCONSISTENT";
        result.reason_message =
            "Persisted cancel command does not match transport order state";
        return;
      }
      const auto message =
          repositories_.outbox->find_by_control_command_id(
              persisted_command->command_id);
      if (persisted_command->status == ControlCommandStatus::Requested &&
          !message) {
        result.status = KernelCancelRequestStatus::Inconsistent;
        result.reason_code = "CANCEL_OUTBOX_MESSAGE_NOT_FOUND";
        result.reason_message =
            "Requested cancel command has no durable outbox message";
        return;
      }
      if (message) {
        result.publish = publish_result_from_outbox(*message);
      }
      result.status = KernelCancelRequestStatus::Accepted;
      result.reason_code.clear();
      result.reason_message.clear();
      return;
    }

    std::optional<ControlCommand> pause_control_to_supersede;
    const auto latest_control =
        repositories_.control_commands->find_latest_by_order(order_id);
    if (latest_control && is_pause_control_type(latest_control->type) &&
        latest_control->status == ControlCommandStatus::Requested) {
      const auto control_delivery =
          repositories_.outbox->find_by_control_command_id(
              latest_control->command_id);
      if (!control_delivery) {
        result.status = KernelCancelRequestStatus::Inconsistent;
        result.reason_code = "ORDER_CONTROL_OUTBOX_MESSAGE_NOT_FOUND";
        result.reason_message =
            "Requested order control command has no durable outbox message";
        return;
      }
      pause_control_to_supersede = *latest_control;
    }

    auto dispatch = repositories_.dispatches->find_dispatch_result(order_id);
    ControlCommand command;
    command.command_id = cancel_command_id(order_id);
    command.order_id = order_id;
    command.vehicle_id = order->assigned_vehicle_id;
    command.type = ControlCommandType::CancelOrder;
    command.command_sequence =
        repositories_.control_commands->next_sequence_for_order(order_id);
    // Public order-control keys cannot contain spaces, keeping this internal
    // compatibility identity disjoint from every pause/resume client key.
    command.idempotency_key =
        "internal cancel:" + sha256_hex(order_id);
    command.request_sha256 = sha256_hex("{}");
    command.action_id = cancel_action_id(order_id);
    command.vda_order_id = dispatch ? dispatch->route_segment.vda_order_id
                                    : "vda_" + order_id;
    command.vda_order_update_id =
        dispatch ? dispatch->route_segment.order_update_id : 1;
    command.header_id = 1;
    result.action_id = command.action_id;

    std::optional<Vehicle> locked_vehicle;
    if (!order->assigned_vehicle_id.empty()) {
      locked_vehicle = repositories_.vehicles->find_by_id_for_update(
          order->assigned_vehicle_id);
      if (!locked_vehicle ||
          locked_vehicle->current_order_id != order_id) {
        result.status = KernelCancelRequestStatus::Inconsistent;
        result.reason_code = "CANCEL_ASSIGNMENT_INCONSISTENT";
        result.reason_message =
            "Assigned vehicle does not hold the transport order";
        return;
      }
      // The vehicle row is locked above, serializing durable header
      // allocation for this vehicle's instantActions topic.
      command.header_id =
          repositories_.control_commands->next_header_id_for_vehicle(
              locked_vehicle->vehicle_id);
    }

    if (transactional_outbox_enabled_ && locked_vehicle &&
        (!dispatch || dispatch->route_segment.vehicle_id !=
                          locked_vehicle->vehicle_id ||
         dispatch->route_segment.manufacturer !=
             locked_vehicle->manufacturer ||
         dispatch->route_segment.serial_number !=
             locked_vehicle->serial_number ||
         dispatch->route_segment.order_id != order_id)) {
      result.status = KernelCancelRequestStatus::Inconsistent;
      result.reason_code = "CANCEL_DISPATCH_INCONSISTENT";
      result.reason_message =
          "Current dispatch does not match the assigned vehicle";
      return;
    }

    std::optional<Vda5050OutboxMessage> latest_published_order;
    std::optional<Vda5050OutboxMessage> current_order_delivery;
    if (transactional_outbox_enabled_) {
      latest_published_order =
          repositories_.outbox->find_latest_published_order_for_order(
              order_id);
      if (latest_published_order && !locked_vehicle) {
        result.status = KernelCancelRequestStatus::Inconsistent;
        result.reason_code = "CANCEL_ASSIGNMENT_REQUIRED";
        result.reason_message =
            "A published vehicle order exists without a current assignment";
        return;
      }
      if (latest_published_order && locked_vehicle &&
          (latest_published_order->vehicle_id !=
               locked_vehicle->vehicle_id ||
           latest_published_order->manufacturer !=
               locked_vehicle->manufacturer ||
           latest_published_order->serial_number !=
               locked_vehicle->serial_number)) {
        result.status = KernelCancelRequestStatus::Inconsistent;
        result.reason_code = "CANCEL_PUBLISHED_ORDER_INCONSISTENT";
        result.reason_message =
            "Latest published order belongs to a different vehicle";
        return;
      }
      if (!latest_published_order && locked_vehicle) {
        current_order_delivery =
            repositories_.outbox->find_by_deduplication_key(
                vda5050_outbox_deduplication_key(
                    dispatch->route_segment));
        if (!current_order_delivery ||
            current_order_delivery->order_id != order_id ||
            current_order_delivery->vehicle_id !=
                locked_vehicle->vehicle_id ||
            current_order_delivery->route_segment_id !=
                dispatch->route_segment.segment_id ||
            current_order_delivery->message_type != "ORDER" ||
            current_order_delivery->vda_order_id !=
                dispatch->route_segment.vda_order_id ||
            current_order_delivery->vda_order_update_id !=
                dispatch->route_segment.order_update_id ||
            current_order_delivery->status ==
                Vda5050OutboxStatus::Superseded) {
          result.status = KernelCancelRequestStatus::Inconsistent;
          result.reason_code = "VDA5050_OUTBOX_HISTORY_NOT_FOUND";
          result.reason_message =
              "Assigned transport order has no current durable ORDER history";
          return;
        }
      }
      if (!repositories_.outbox->supersede_unpublished_for_order(order_id)) {
        result.status = KernelCancelRequestStatus::Conflict;
        result.reason_code = "VDA5050_OUTBOX_DELIVERY_UNCERTAIN";
        result.reason_message =
            "Current VDA5050 command may already have reached the vehicle";
        return;
      }
      // Re-read after superseding while the unpublished ORDER rows remain
      // locked. This closes the race where a worker publishes the current
      // update between the first lookup and the supersede lock acquisition.
      latest_published_order =
          repositories_.outbox->find_latest_published_order_for_order(
              order_id);
      if (latest_published_order &&
          (!locked_vehicle ||
           latest_published_order->vehicle_id !=
               locked_vehicle->vehicle_id ||
           latest_published_order->manufacturer !=
               locked_vehicle->manufacturer ||
           latest_published_order->serial_number !=
               locked_vehicle->serial_number)) {
        result.status = KernelCancelRequestStatus::Inconsistent;
        result.reason_code = "CANCEL_PUBLISHED_ORDER_INCONSISTENT";
        result.reason_message =
            "Latest published order does not match the current assignment";
        throw CancelRequestRollback{};
      }
      if (!latest_published_order && locked_vehicle) {
        current_order_delivery =
            repositories_.outbox->find_by_deduplication_key(
                vda5050_outbox_deduplication_key(
                    dispatch->route_segment));
        if (!current_order_delivery ||
            current_order_delivery->status !=
                Vda5050OutboxStatus::Superseded ||
            current_order_delivery->attempt_count != 0 ||
            !current_order_delivery->last_error.empty()) {
          result.status = KernelCancelRequestStatus::Inconsistent;
          result.reason_code = "VDA5050_OUTBOX_HISTORY_NOT_FOUND";
          result.reason_message =
              "Current durable ORDER was not proven safe to supersede";
          throw CancelRequestRollback{};
        }
      }
    }

    bool pause_control_delivery_withdrawn = false;
    if (pause_control_to_supersede) {
      // Withdrawing a never-attempted pause/resume delivery is safe. Once a
      // worker has attempted it, the message remains in the per-vehicle FIFO
      // ahead of cancel even though the older business generation is no
      // longer allowed to update the aggregate.
      pause_control_delivery_withdrawn =
          repositories_.outbox->supersede_unattempted_control_delivery(
              pause_control_to_supersede->command_id);
    }

    const bool cancel_finishes_without_vehicle_delivery =
        !locked_vehicle || !transactional_outbox_enabled_ ||
        !latest_published_order;
    if (pause_control_to_supersede &&
        cancel_finishes_without_vehicle_delivery &&
        !pause_control_delivery_withdrawn) {
      const auto control_delivery =
          repositories_.outbox->find_by_control_command_id(
              pause_control_to_supersede->command_id);
      if (!control_delivery || control_delivery->status !=
                                   Vda5050OutboxStatus::Superseded) {
        result.status = KernelCancelRequestStatus::Conflict;
        result.reason_code = "VDA5050_OUTBOX_DELIVERY_UNCERTAIN";
        result.reason_message =
            "Pending order control may already have reached the vehicle";
        throw CancelRequestRollback{};
      }
    }

    if (pause_control_to_supersede) {
      pause_control_to_supersede->status =
          ControlCommandStatus::Superseded;
      pause_control_to_supersede->failure_reason =
          "SUPERSEDED_BY_CANCEL";
      repositories_.control_commands->save(
          *pause_control_to_supersede);
    }

    if (cancel_finishes_without_vehicle_delivery) {
      command.status = ControlCommandStatus::Finished;
      repositories_.control_commands->save(command);

      order->status = TransportOrderStatus::Canceled;
      order->current_step = "CANCELED";
      order->assigned_vehicle_id.clear();
      repositories_.orders->save(*order);
      if (dispatch) {
        dispatch->order = *order;
        repositories_.dispatches->save_dispatch_result(*dispatch);
      }
      mark_pending_steps(repositories_, order_id, "SKIPPED");
      if (locked_vehicle) {
        if (locked_vehicle->loaded) {
          locked_vehicle->status = VehicleStatus::ManualRequired;
        } else if (locked_vehicle->status != VehicleStatus::Offline &&
                   locked_vehicle->status != VehicleStatus::Error &&
                   locked_vehicle->status != VehicleStatus::Maintenance) {
          locked_vehicle->status = VehicleStatus::Idle;
        }
        locked_vehicle->current_order_id.clear();
        repositories_.vehicles->save(*locked_vehicle);
      }

      result.status = KernelCancelRequestStatus::Accepted;
      result.order = *order;
      return;
    }

    command.vehicle_id = latest_published_order->vehicle_id;
    command.vda_order_id = latest_published_order->vda_order_id;
    command.vda_order_update_id =
        latest_published_order->vda_order_update_id;
    command.status = ControlCommandStatus::Requested;
    repositories_.control_commands->save(command);

    order->status = TransportOrderStatus::CancelRequested;
    order->current_step = "CANCEL_REQUESTED";
    repositories_.orders->save(*order);
    dispatch->order = *order;
    repositories_.dispatches->save_dispatch_result(*dispatch);

    Vda5050OutboxMessage message;
    message.deduplication_key = control_outbox_deduplication_key(
        locked_vehicle->manufacturer, locked_vehicle->serial_number,
        command.action_id);
    message.order_id = order_id;
    message.vehicle_id = locked_vehicle->vehicle_id;
    message.control_command_id = command.command_id;
    message.message_type = "INSTANT_ACTION";
    message.manufacturer = locked_vehicle->manufacturer;
    message.serial_number = locked_vehicle->serial_number;
    message.vda_order_id = command.vda_order_id;
    message.vda_order_update_id = command.vda_order_update_id;
    message.topic = instant_actions_topic_from_order_topic(*dispatch);
    message.payload = build_vda5050_instant_action_json(
        locked_vehicle->manufacturer, locked_vehicle->serial_number,
        "cancelOrder", command.action_id, command.header_id,
        command.vda_order_id);
    message.qos = 1;
    message.retain = false;
    queued_message =
        repositories_.outbox->enqueue_control_command(message);

    result.status = KernelCancelRequestStatus::Accepted;
    result.order = *order;
    result.publish = publish_result_from_outbox(*queued_message);
    });
  } catch (const CancelRequestRollback&) {
    // The result is already populated; the exception exists only to make a
    // transactional repository roll back mutations performed while fencing.
  }

  return result;
}

std::optional<TransportOrder> KernelEngine::report_order_failure(
    const std::string& order_id, const std::string& reason) {
  std::optional<TransportOrder> result;
  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order || is_terminal_order(order->status)) {
      return;
    }
    result = *order;
    if (has_blocking_order_control(repositories_, *order)) {
      return;
    }

    order->status = TransportOrderStatus::Recovering;
    order->current_step = reason.empty() ? "FAILURE_REPORTED" : reason;
    repositories_.orders->save(*order);
    sync_dispatch_order_snapshot(repositories_, *order);
    mark_first_active_step_failed(repositories_, order_id);
    result = *order;
  });
  return result;
}

std::optional<KernelDispatchOutcome> KernelEngine::reassign_order(
    const std::string& order_id, const std::string& vehicle_id) {
  return reassign_order_if_current(order_id, vehicle_id, std::nullopt);
}

std::optional<KernelDispatchOutcome> KernelEngine::reassign_order_if_current(
    const std::string& order_id, const std::string& vehicle_id,
    const std::optional<TransportOrder>& expected_order) {
  std::optional<DispatchResult> persisted_dispatch;
  std::optional<Vda5050OutboxMessage> outbox_message;
  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order || is_terminal_order(order->status) ||
        has_blocking_order_control(repositories_, *order)) {
      return;
    }
    if (expected_order &&
        !matches_recovery_transition_fence(*order, *expected_order)) {
      return;
    }

    const auto previous_vehicle_id = order->assigned_vehicle_id;
    std::vector<std::string> vehicle_ids{vehicle_id};
    if (!previous_vehicle_id.empty() && previous_vehicle_id != vehicle_id) {
      vehicle_ids.push_back(previous_vehicle_id);
    }
    std::sort(vehicle_ids.begin(), vehicle_ids.end());
    vehicle_ids.erase(std::unique(vehicle_ids.begin(), vehicle_ids.end()),
                      vehicle_ids.end());

    std::map<std::string, Vehicle> locked_vehicles;
    for (const auto& locked_vehicle_id : vehicle_ids) {
      const auto locked = repositories_.vehicles->find_by_id_for_update(
          locked_vehicle_id);
      if (locked) {
        locked_vehicles.emplace(locked_vehicle_id, *locked);
      }
    }
    const auto target_found = locked_vehicles.find(vehicle_id);
    if (target_found == locked_vehicles.end() ||
        !is_assignable_vehicle(target_found->second)) {
      return;
    }

    if (transactional_outbox_enabled_) {
      if (!previous_vehicle_id.empty()) {
        const auto current_dispatch =
            repositories_.dispatches->find_dispatch_result(order_id);
        const auto latest_published_order =
            repositories_.outbox->find_latest_published_order_for_order(
                order_id);
        if (!current_dispatch ||
            current_dispatch->route_segment.order_id != order_id ||
            current_dispatch->route_segment.vehicle_id !=
                previous_vehicle_id) {
          return;
        }
        if (!latest_published_order) {
          const auto current_order_delivery =
              repositories_.outbox->find_by_deduplication_key(
                  vda5050_outbox_deduplication_key(
                      current_dispatch->route_segment));
          if (!current_order_delivery ||
              current_order_delivery->order_id != order_id ||
              current_order_delivery->vehicle_id != previous_vehicle_id ||
              current_order_delivery->route_segment_id !=
                  current_dispatch->route_segment.segment_id ||
              current_order_delivery->message_type != "ORDER" ||
              current_order_delivery->manufacturer !=
                  current_dispatch->route_segment.manufacturer ||
              current_order_delivery->serial_number !=
                  current_dispatch->route_segment.serial_number ||
              current_order_delivery->vda_order_id !=
                  current_dispatch->route_segment.vda_order_id ||
              current_order_delivery->vda_order_update_id !=
                  current_dispatch->route_segment.order_update_id ||
              current_order_delivery->status ==
                  Vda5050OutboxStatus::Superseded) {
            // An assigned transactional dispatch without current durable
            // delivery history cannot be proven absent from the vehicle.
            return;
          }
        }
      }
      if (!repositories_.outbox->supersede_unpublished_for_order(order_id)) {
        // An already claimed command may be in the broker PUBACK window. Leave
        // the aggregate unchanged and let the caller retry after it is fenced.
        return;
      }
    }

    if (!previous_vehicle_id.empty() && previous_vehicle_id != vehicle_id) {
      const auto previous_found = locked_vehicles.find(previous_vehicle_id);
      if (previous_found != locked_vehicles.end() &&
          previous_found->second.loaded) {
        order->status = TransportOrderStatus::ManualRequired;
        order->current_step = "REASSIGN_REQUIRES_MATERIAL_CONFIRMATION";
        repositories_.orders->save(*order);
        sync_dispatch_order_snapshot(repositories_, *order);
        return;
      }
      if (previous_found != locked_vehicles.end()) {
        auto previous_vehicle = previous_found->second;
        previous_vehicle.current_order_id.clear();
        if (previous_vehicle.status != VehicleStatus::Offline &&
            previous_vehicle.status != VehicleStatus::Error &&
            previous_vehicle.status != VehicleStatus::Maintenance) {
          previous_vehicle.status = VehicleStatus::Idle;
        }
        repositories_.vehicles->save(previous_vehicle);
      }
    }

    order->status = TransportOrderStatus::Recovering;
    order->assigned_vehicle_id.clear();
    auto dispatch = dispatch_dry_run(*order, target_found->second);
    if (transactional_outbox_enabled_) {
      dispatch.route_segment.order_update_id =
          repositories_.outbox->next_order_update_id(
              dispatch.route_segment.vda_order_id);
      dispatch.vda_order_json =
          build_vda5050_order_json(dispatch.route_segment);
    }
    dispatch.publish_topic = publisher_.topic_for(dispatch.route_segment);
    repositories_.orders->save(dispatch.order);
    repositories_.vehicles->save(dispatch.vehicle);
    repositories_.dispatches->save_task_steps(order_id, dispatch.task_steps);
    repositories_.dispatches->save_dispatch_result(dispatch);
    outbox_message = enqueue_vda5050_order(dispatch);
    persisted_dispatch = dispatch;
  });

  if (!persisted_dispatch) {
    return std::nullopt;
  }
  const auto publish = publish_or_queue(*persisted_dispatch, outbox_message);
  return KernelDispatchOutcome{*persisted_dispatch, publish};
}

std::optional<Vehicle> KernelEngine::pause_vehicle(
    const std::string& vehicle_id) {
  const auto mutation = mutate_vehicle_after_locking_current_order(
      repositories_, vehicle_id,
      [&](Vehicle& vehicle,
          std::optional<TransportOrder>& order) -> std::optional<Vehicle> {
        if (vehicle.status == VehicleStatus::Offline ||
            vehicle.status == VehicleStatus::Maintenance) {
          return std::nullopt;
        }
        const bool owns_order = vehicle_owns_current_order(vehicle, order);
        if (!vehicle.current_order_id.empty() && !owns_order) {
          return std::nullopt;
        }
        if (owns_order &&
            has_blocking_order_control(repositories_, *order)) {
          return vehicle;
        }
        if (owns_order && !is_terminal_order(order->status)) {
          order->status = TransportOrderStatus::Paused;
          order->current_step = "VEHICLE_PAUSED";
          repositories_.orders->save(*order);
          sync_dispatch_order_snapshot(repositories_, *order);
        }
        vehicle.status = VehicleStatus::Paused;
        repositories_.vehicles->save(vehicle);
        return vehicle;
      });
  return mutation.vehicle;
}

std::optional<Vehicle> KernelEngine::mark_vehicle_unstable(
    const std::string& vehicle_id) {
  const auto mutation = mutate_vehicle_after_locking_current_order(
      repositories_, vehicle_id,
      [&](Vehicle& vehicle,
          std::optional<TransportOrder>& order) -> std::optional<Vehicle> {
        if (vehicle.connection_status == ConnectionStatus::Offline) {
          return std::nullopt;
        }
        if (vehicle_owns_current_order(vehicle, order) &&
            !is_terminal_order(order->status) &&
            !has_blocking_order_control(repositories_, *order)) {
          order->current_step = "VEHICLE_UNSTABLE";
          repositories_.orders->save(*order);
          sync_dispatch_order_snapshot(repositories_, *order);
        }
        vehicle.connection_status = ConnectionStatus::Unstable;
        repositories_.vehicles->save(vehicle);
        return vehicle;
      });
  if (mutation.status != LockedVehicleMutationStatus::AssociationChanged) {
    return mutation.vehicle;
  }

  // A continuously changing assignment must not swallow a safety signal.
  // The fallback only locks and updates the vehicle; it never reads an order
  // after taking the vehicle lock, so the global order-before-vehicle lock
  // order remains intact.
  std::optional<Vehicle> result;
  repositories_.transactions->run_in_transaction([&] {
    auto vehicle = repositories_.vehicles->find_by_id_for_update(vehicle_id);
    if (!vehicle ||
        vehicle->connection_status == ConnectionStatus::Offline) {
      return;
    }
    vehicle->connection_status = ConnectionStatus::Unstable;
    repositories_.vehicles->save(*vehicle);
    result = *vehicle;
  });
  return result;
}

KernelHeartbeatOutcome KernelEngine::handle_vehicle_heartbeat_timeout(
    const std::string& vehicle_id,
    const std::chrono::milliseconds time_since_last_state,
    const VehicleHeartbeatPolicy& policy) {
  KernelHeartbeatOutcome outcome;
  auto vehicle = repositories_.vehicles->find_by_id(vehicle_id);
  if (!vehicle) {
    outcome.assessment.reason = "VEHICLE_NOT_FOUND";
    return outcome;
  }

  const auto previous_order_id = vehicle->current_order_id;
  outcome.assessment =
      assess_vehicle_heartbeat(*vehicle, time_since_last_state, policy);
  outcome.vehicle = *vehicle;
  if (!previous_order_id.empty()) {
    outcome.order = repositories_.orders->find_by_id(previous_order_id);
  }

  if (outcome.assessment.transition ==
      VehicleHeartbeatTransition::MarkUnstable) {
    const auto updated = mark_vehicle_unstable(vehicle_id);
    if (updated) {
      outcome.vehicle = *updated;
    }
  } else if (outcome.assessment.transition ==
             VehicleHeartbeatTransition::MarkOffline) {
    const auto updated = report_vehicle_offline(vehicle_id);
    if (updated) {
      outcome.vehicle = *updated;
    }
  }

  if (!previous_order_id.empty()) {
    outcome.order = repositories_.orders->find_by_id(previous_order_id);
  }

  return outcome;
}

std::optional<Vehicle> KernelEngine::report_vehicle_offline(
    const std::string& vehicle_id) {
  const auto mutation = mutate_vehicle_after_locking_current_order(
      repositories_, vehicle_id,
      [&](Vehicle& vehicle,
          std::optional<TransportOrder>& order) -> std::optional<Vehicle> {
        if (vehicle_owns_current_order(vehicle, order) &&
            !is_terminal_order(order->status)) {
          if (has_blocking_order_control(repositories_, *order)) {
            // Losing telemetry never proves that a control action completed.
            // Keep the assignment fenced until its exact vehicle fact is
            // reconciled after reconnect.
          } else if (vehicle.loaded) {
            order->status = TransportOrderStatus::ManualRequired;
            order->current_step = "VEHICLE_OFFLINE_WITH_LOAD";
          } else {
            order->status = TransportOrderStatus::Recovering;
            order->current_step = "VEHICLE_OFFLINE";
            order->assigned_vehicle_id.clear();
            vehicle.current_order_id.clear();
          }
          repositories_.orders->save(*order);
          sync_dispatch_order_snapshot(repositories_, *order);
        }
        vehicle.status = VehicleStatus::Offline;
        vehicle.connection_status = ConnectionStatus::Offline;
        repositories_.vehicles->save(vehicle);
        return vehicle;
      });
  if (mutation.status != LockedVehicleMutationStatus::AssociationChanged) {
    return mutation.vehicle;
  }

  std::optional<Vehicle> result;
  repositories_.transactions->run_in_transaction([&] {
    auto vehicle = repositories_.vehicles->find_by_id_for_update(vehicle_id);
    if (!vehicle) {
      return;
    }
    vehicle->status = VehicleStatus::Offline;
    vehicle->connection_status = ConnectionStatus::Offline;
    repositories_.vehicles->save(*vehicle);
    result = *vehicle;
  });
  return result;
}

KernelReconnectOutcome KernelEngine::reconcile_reconnected_vehicle(
    const VdaState& state) {
  KernelReconnectOutcome outcome;
  const auto vehicle_identity =
      repositories_.vehicles->find_by_vda_identity(state.manufacturer,
                                                   state.serial_number);
  const auto order_id = internal_order_id_from_vda_order_id(state.order_id);
  if (!vehicle_identity) {
    outcome.assessment.decision = ReconnectDecision::Ignored;
    outcome.assessment.reason = "RECONNECT_VEHICLE_NOT_FOUND";
    outcome.assessment.order_id = order_id;
    return outcome;
  }

  repositories_.transactions->run_in_transaction([&] {
    auto order = repositories_.orders->find_by_id_for_update(order_id);
    if (!order) {
      outcome.assessment.decision = ReconnectDecision::Ignored;
      outcome.assessment.reason = "RECONNECT_ORDER_NOT_FOUND";
      outcome.assessment.vehicle_id = vehicle_identity->vehicle_id;
      outcome.assessment.order_id = order_id;
      outcome.vehicle = *vehicle_identity;
      return;
    }

    auto vehicle = repositories_.vehicles->find_by_id_for_update(
        vehicle_identity->vehicle_id);
    if (!vehicle || vehicle->manufacturer != state.manufacturer ||
        vehicle->serial_number != state.serial_number) {
      outcome.assessment.decision = ReconnectDecision::Ignored;
      outcome.assessment.reason = "RECONNECT_VEHICLE_NOT_FOUND";
      outcome.assessment.vehicle_id = vehicle_identity->vehicle_id;
      outcome.assessment.order_id = order_id;
      outcome.order = *order;
      return;
    }

    if (is_terminal_order(order->status)) {
      outcome.assessment.decision = ReconnectDecision::Ignored;
      outcome.assessment.reason = "ORDER_ALREADY_TERMINAL";
      outcome.assessment.vehicle_id = vehicle->vehicle_id;
      outcome.assessment.order_id = order_id;
      outcome.order = *order;
      outcome.vehicle = *vehicle;
      return;
    }

    const auto latest_control =
        repositories_.control_commands->find_latest_by_order(order_id);
    if (latest_control && pause_control_blocks_order(*latest_control)) {
      outcome.assessment.vehicle_id = vehicle->vehicle_id;
      outcome.assessment.order_id = order_id;
      outcome.order = *order;
      outcome.vehicle = *vehicle;

      const auto dispatch =
          repositories_.dispatches->find_dispatch_result(order_id);
      if (!dispatch || !matches_order_control_command_state(
                           *order, *dispatch, *vehicle, *latest_control,
                           state)) {
        outcome.assessment.decision = ReconnectDecision::Ignored;
        outcome.assessment.reason =
            "RECONNECT_ORDER_CONTROL_STATE_NOT_CURRENT";
        return;
      }

      auto updated_order = *order;
      auto updated_vehicle = *vehicle;
      updated_order.current_node_id = state.last_node_id;
      updated_order.current_node_sequence_id =
          state.last_node_sequence_id;
      if (updated_order.total_steps > 0) {
        updated_order.completed_steps = completed_steps_for_node(
            *dispatch, state.last_node_id, state.last_node_sequence_id,
            updated_order.total_steps);
      }
      updated_vehicle.connection_status = ConnectionStatus::Online;
      updated_vehicle.current_order_id = order_id;

      if (latest_control->status == ControlCommandStatus::Failed) {
        outcome.assessment.decision = ReconnectDecision::ManualRequired;
        outcome.assessment.reason =
            "RECONNECT_ORDER_CONTROL_FAILED_MANUAL_REQUIRED";
        updated_order.status = TransportOrderStatus::ManualRequired;
        updated_vehicle.status = VehicleStatus::ManualRequired;
      } else if (latest_control->type ==
                     ControlCommandType::StartPause &&
                 latest_control->status ==
                     ControlCommandStatus::Finished) {
        if (!state.paused.value_or(false) || state.has_errors) {
          outcome.assessment.decision = ReconnectDecision::ManualRequired;
          outcome.assessment.reason =
              "RECONNECT_PAUSED_STATE_REQUIRES_MANUAL_RECONCILIATION";
          updated_vehicle.status = VehicleStatus::ManualRequired;
        } else {
          outcome.assessment.decision = ReconnectDecision::AutoResume;
          outcome.assessment.reason = "RECONNECT_CONFIRMED_PAUSED";
          updated_vehicle.status = VehicleStatus::Paused;
        }
        updated_order.status = TransportOrderStatus::Paused;
        updated_order.current_step = "PAUSED";
      } else {
        outcome.assessment.decision = state.has_errors
                                          ? ReconnectDecision::ManualRequired
                                          : ReconnectDecision::AutoResume;
        outcome.assessment.reason =
            latest_control->type == ControlCommandType::StartPause
                ? "RECONNECT_START_PAUSE_ACKNOWLEDGEMENT_PENDING"
                : "RECONNECT_STOP_PAUSE_ACKNOWLEDGEMENT_PENDING";
        if (state.has_errors) {
          updated_vehicle.status = VehicleStatus::ManualRequired;
        } else if (latest_control->type ==
                   ControlCommandType::StopPause) {
          updated_vehicle.status = VehicleStatus::Paused;
        } else if (state.paused.value_or(false)) {
          updated_vehicle.status = VehicleStatus::Paused;
        } else if (latest_control->restore_vehicle_status) {
          updated_vehicle.status =
              *latest_control->restore_vehicle_status;
        } else {
          updated_vehicle.status = VehicleStatus::ManualRequired;
        }
      }

      repositories_.orders->save(updated_order);
      sync_dispatch_order_snapshot(repositories_, updated_order);
      repositories_.vehicles->save(updated_vehicle);
      outcome.order = updated_order;
      outcome.vehicle = updated_vehicle;
      return;
    }

    const auto cancel_command =
        repositories_.control_commands->find_by_order_and_type(
            order_id, ControlCommandType::CancelOrder);
    const bool cancel_reconcile_active =
        order->status == TransportOrderStatus::CancelRequested ||
        cancel_command.has_value();
    if (cancel_reconcile_active) {
      outcome.assessment.vehicle_id = vehicle->vehicle_id;
      outcome.assessment.order_id = order_id;
      outcome.order = *order;
      outcome.vehicle = *vehicle;

      if (!cancel_command ||
          (cancel_command->status != ControlCommandStatus::Requested &&
           cancel_command->status != ControlCommandStatus::Failed)) {
        outcome.assessment.decision = ReconnectDecision::Ignored;
        outcome.assessment.reason = "RECONNECT_CANCEL_COMMAND_INCONSISTENT";
        return;
      }

      const auto dispatch =
          repositories_.dispatches->find_dispatch_result(order_id);
      if (!dispatch ||
          !matches_cancel_command_state(*order, *dispatch, *vehicle,
                                        *cancel_command, state)) {
        outcome.assessment.decision = ReconnectDecision::Ignored;
        outcome.assessment.reason = "RECONNECT_CANCEL_STATE_NOT_CURRENT";
        return;
      }

      const bool cancel_failed =
          cancel_command->status == ControlCommandStatus::Failed;
      const bool cancel_state_has_errors = state.has_errors && !cancel_failed;
      outcome.assessment.decision =
          (cancel_failed || cancel_state_has_errors)
              ? ReconnectDecision::ManualRequired
              : ReconnectDecision::AutoResume;
      outcome.assessment.reason =
          cancel_failed
              ? "RECONNECT_CANCEL_FAILED_MANUAL_REQUIRED"
              : (cancel_state_has_errors
                     ? "RECONNECT_CANCEL_STATE_HAS_ERRORS"
                     : "RECONNECT_CANCEL_ACKNOWLEDGEMENT_PENDING");

      auto updated_vehicle = *vehicle;
      updated_vehicle.connection_status = ConnectionStatus::Online;
      updated_vehicle.status =
          (cancel_failed || cancel_state_has_errors)
              ? VehicleStatus::ManualRequired
              : VehicleStatus::Executing;
      updated_vehicle.current_order_id = order_id;
      repositories_.vehicles->save(updated_vehicle);

      order->status = cancel_failed ? TransportOrderStatus::ManualRequired
                                    : TransportOrderStatus::CancelRequested;
      if (!cancel_failed) {
        order->current_step = "CANCEL_REQUESTED";
      }
      repositories_.orders->save(*order);
      sync_dispatch_order_snapshot(repositories_, *order);

      outcome.order = *order;
      outcome.vehicle = updated_vehicle;
      return;
    }

    auto dispatch = repositories_.dispatches->find_dispatch_result(order_id);
    if (!dispatch) {
      outcome.assessment.decision = ReconnectDecision::Ignored;
      outcome.assessment.reason = "RECONNECT_DISPATCH_NOT_FOUND";
      outcome.assessment.vehicle_id = vehicle->vehicle_id;
      outcome.assessment.order_id = order_id;
      outcome.order = *order;
      outcome.vehicle = *vehicle;
      return;
    }

    outcome.assessment =
        assess_reconnected_vda_state(*vehicle, *order, *dispatch, state);
    if (outcome.assessment.decision == ReconnectDecision::Ignored) {
      outcome.order = *order;
      outcome.vehicle = *vehicle;
      return;
    }

    auto updated_order = *order;
    auto updated_vehicle = *vehicle;
    updated_order.current_step = outcome.assessment.reason;
    updated_vehicle.connection_status = ConnectionStatus::Online;
    updated_vehicle.current_order_id = order_id;

    if (outcome.assessment.decision == ReconnectDecision::AutoResume) {
      updated_order.status = TransportOrderStatus::Assigned;
      updated_order.assigned_vehicle_id = updated_vehicle.vehicle_id;
      updated_order.current_node_id = state.last_node_id;
      updated_order.current_node_sequence_id = state.last_node_sequence_id;
      if (updated_order.total_steps <= 0) {
        updated_order.total_steps = dispatch->order.total_steps;
      }
      if (updated_order.total_steps <= 0) {
        updated_order.total_steps =
            static_cast<int>(repositories_.dispatches
                                 ->find_task_steps(order_id)
                                 .size());
      }
      updated_order.completed_steps =
          completed_steps_for_node(*dispatch, state.last_node_id,
                                   state.last_node_sequence_id,
                                   updated_order.total_steps);
      updated_vehicle.status = VehicleStatus::Executing;
    } else if (outcome.assessment.decision ==
               ReconnectDecision::ReissueOrderUpdate) {
      updated_order.status = TransportOrderStatus::Recovering;
      if (updated_order.assigned_vehicle_id.empty()) {
        updated_order.assigned_vehicle_id = updated_vehicle.vehicle_id;
      }
      updated_vehicle.status = VehicleStatus::Executing;
    } else {
      updated_order.status = TransportOrderStatus::ManualRequired;
      if (updated_order.assigned_vehicle_id.empty()) {
        updated_order.assigned_vehicle_id = updated_vehicle.vehicle_id;
      }
      updated_vehicle.status = VehicleStatus::ManualRequired;
    }

    repositories_.orders->save(updated_order);
    sync_dispatch_order_snapshot(repositories_, updated_order);
    repositories_.vehicles->save(updated_vehicle);

    outcome.order = updated_order;
    outcome.vehicle = updated_vehicle;
  });
  return outcome;
}

KernelTaskFailureRecoveryOutcome KernelEngine::handle_task_failure_recovery(
    const VdaState& state) {
  KernelTaskFailureRecoveryOutcome outcome;
  const auto order_id = internal_order_id_from_vda_order_id(state.order_id);
  outcome.assessment.order_id = order_id;
  outcome.assessment.error_type = task_failure_error_type(state);

  if (!state.has_errors) {
    const auto order = repositories_.orders->find_by_id(order_id);
    if (!order) {
      outcome.assessment.decision = TaskFailureDecision::Ignored;
      outcome.assessment.reason = "TASK_FAILURE_ORDER_NOT_FOUND";
      return outcome;
    }
    const auto vehicle =
        repositories_.vehicles->find_by_vda_identity(state.manufacturer,
                                                     state.serial_number);
    outcome.assessment.decision = TaskFailureDecision::Ignored;
    outcome.assessment.reason = "NO_VDA_ERRORS";
    outcome.order = *order;
    if (vehicle) {
      outcome.vehicle = *vehicle;
    }
    return outcome;
  }

  const auto applied = apply_vda_state_atomically(repositories_, order_id,
                                                  state);
  if (applied.failure_assessment) {
    outcome.assessment = *applied.failure_assessment;
  } else {
    outcome.assessment = rejected_task_failure_assessment(
        order_id, state, applied.vehicle, "TASK_FAILURE_STATE_NOT_CURRENT");
  }
  outcome.order = applied.order;
  outcome.vehicle = applied.vehicle;

  // All recovery decisions are derived from the locked state. A failed
  // current-dispatch check must stop here rather than using a stale decision
  // to reassign or move the order into manual handling.
  if (!applied.applied ||
      outcome.assessment.decision == TaskFailureDecision::Ignored) {
    return outcome;
  }

  if (outcome.assessment.decision != TaskFailureDecision::ReassignVehicle) {
    return outcome;
  }

  if (!applied.order || !applied.vehicle) {
    outcome.assessment = rejected_task_failure_assessment(
        order_id, state, std::nullopt, "TASK_FAILURE_STATE_NOT_CURRENT");
    return outcome;
  }
  const auto recovery_fence = *applied.order;
  const auto failed_vehicle = *applied.vehicle;
  const auto settle_manual_if_current = [&](const std::string& reason) {
    const auto transition = move_order_to_manual_required_if_current(
        repositories_, recovery_fence, reason);
    outcome.order = transition.order;
    outcome.vehicle =
        repositories_.vehicles->find_by_id(failed_vehicle.vehicle_id);
    if (transition.applied) {
      outcome.assessment.decision = TaskFailureDecision::ManualRequired;
      outcome.assessment.reason = reason;
      return;
    }
    outcome.assessment.decision = TaskFailureDecision::Ignored;
    outcome.assessment.reason =
        transition.cancel_pending
            ? "TASK_FAILURE_CANCEL_PENDING"
            : (transition.control_pending
                   ? "TASK_FAILURE_CONTROL_PENDING"
                   : "TASK_FAILURE_RECOVERY_SUPERSEDED");
  };

  const auto target = find_reassign_target(repositories_, failed_vehicle);
  if (!target) {
    settle_manual_if_current("TASK_FAILURE_REASSIGN_NO_AVAILABLE_VEHICLE");
    return outcome;
  }

  const auto reassign = reassign_order_if_current(
      order_id, target->vehicle_id, recovery_fence);
  if (!reassign) {
    settle_manual_if_current("TASK_FAILURE_REASSIGN_FAILED");
    return outcome;
  }

  outcome.reassign_outcome = *reassign;
  outcome.order = reassign->dispatch.order;
  outcome.vehicle = reassign->dispatch.vehicle;
  return outcome;
}

std::optional<Vehicle> KernelEngine::manual_release_vehicle(
    const std::string& vehicle_id) {
  const auto mutation = mutate_vehicle_after_locking_current_order(
      repositories_, vehicle_id,
      [&](Vehicle& vehicle,
          std::optional<TransportOrder>& order) -> std::optional<Vehicle> {
        if (vehicle.current_order_id.empty()) {
          vehicle.connection_status = ConnectionStatus::Online;
          vehicle.status = VehicleStatus::Idle;
          repositories_.vehicles->save(vehicle);
          return vehicle;
        }
        if (!vehicle_owns_current_order(vehicle, order)) {
          return std::nullopt;
        }
        if (is_terminal_order(order->status)) {
          vehicle.connection_status = ConnectionStatus::Online;
          vehicle.status = VehicleStatus::Idle;
          vehicle.current_order_id.clear();
          repositories_.vehicles->save(vehicle);
          return vehicle;
        }
        if (has_blocking_order_control(repositories_, *order)) {
          return vehicle;
        }

        vehicle.connection_status = ConnectionStatus::Online;
        order->status = TransportOrderStatus::Assigned;
        order->current_step = "MANUAL_RELEASED";
        repositories_.orders->save(*order);
        sync_dispatch_order_snapshot(repositories_, *order);
        vehicle.status = VehicleStatus::Executing;
        repositories_.vehicles->save(vehicle);
        return vehicle;
      });
  return mutation.vehicle;
}

std::optional<TransportOrder> KernelEngine::apply_vda_state(
    const VdaState& state) {
  const auto order_id = internal_order_id_from_vda_order_id(state.order_id);
  const auto result = apply_vda_state_atomically(repositories_, order_id,
                                                 state);
  return result.applied ? result.order : std::nullopt;
}

std::optional<DispatchResult> KernelEngine::get_dispatch_result(
    const std::string& order_id) const {
  return repositories_.dispatches->find_dispatch_result(order_id);
}

std::optional<RmfSubmissionReceipt>
KernelEngine::get_rmf_submission_receipt(const std::string& order_id) const {
  return repositories_.dispatches->find_rmf_submission_receipt(order_id);
}

KernelRmfDispatchSnapshot KernelEngine::get_rmf_dispatch_snapshot(
    const std::string& order_id) {
  KernelRmfDispatchSnapshot snapshot;
  repositories_.transactions->run_in_transaction([&] {
    snapshot.order = repositories_.orders->find_by_id_for_update(order_id);
    if (!snapshot.order) {
      return;
    }
    snapshot.dispatch =
        repositories_.dispatches->find_dispatch_result(order_id);
    snapshot.receipt =
        repositories_.dispatches->find_rmf_submission_receipt(order_id);
    if (snapshot.dispatch && transactional_outbox_enabled_) {
      snapshot.outbox = repositories_.outbox->find_by_deduplication_key(
          vda5050_outbox_deduplication_key(
              snapshot.dispatch->route_segment));
    }
  });
  return snapshot;
}

bool KernelEngine::transactional_outbox_enabled() const {
  return transactional_outbox_enabled_;
}

std::string KernelEngine::internal_order_id_from_vda_order_id(
    const std::string& vda_order_id) {
  const std::string prefix = "vda_";
  if (vda_order_id.rfind(prefix, 0) == 0) {
    return vda_order_id.substr(prefix.size());
  }
  return vda_order_id;
}

std::string kernel_dispatch_outcome_to_json(
    const KernelDispatchOutcome& outcome) {
  std::ostringstream out;
  out << "{"
      << "\"dispatch\":" << dispatch_result_to_json(outcome.dispatch) << ","
      << "\"publish\":{"
      << "\"mode\":" << quote(outcome.publish.mode) << ","
      << "\"topic\":" << quote(outcome.publish.topic) << ","
      << "\"target\":" << quote(outcome.publish.target) << ","
      << "\"messageId\":" << quote(outcome.publish.message_id) << ","
      << "\"deliveryPhase\":" << quote(outcome.publish.delivery_phase)
      << "},"
      << "\"idempotentReplay\":" << bool_json(outcome.idempotent_replay)
      << "}";
  return out.str();
}

std::string kernel_cancel_request_result_to_json(
    const KernelCancelRequestResult& result) {
  std::ostringstream out;
  out << "{\"order\":";
  if (result.order) {
    out << transport_order_to_json(*result.order);
  } else {
    out << "null";
  }
  out << ",\"publish\":";
  if (result.publish) {
    out << "{"
        << "\"mode\":" << quote(result.publish->mode) << ","
        << "\"topic\":" << quote(result.publish->topic) << ","
        << "\"target\":" << quote(result.publish->target) << ","
        << "\"messageId\":" << quote(result.publish->message_id) << ","
        << "\"deliveryPhase\":"
        << quote(result.publish->delivery_phase) << "}";
  } else {
    out << "null";
  }
  out << ",\"actionId\":" << quote(result.action_id)
      << ",\"idempotentReplay\":"
      << bool_json(result.idempotent_replay) << "}";
  return out.str();
}

std::string kernel_order_control_request_result_to_json(
    const KernelOrderControlRequestResult& result,
    const bool include_idempotent_replay) {
  std::ostringstream out;
  out << "{\"order\":";
  if (result.order) {
    out << transport_order_to_json(*result.order);
  } else {
    out << "null";
  }
  out << ",\"command\":";
  if (result.command) {
    const auto& command = *result.command;
    out << "{"
        << "\"commandId\":" << quote(command.command_id) << ","
        << "\"commandSequence\":" << command.command_sequence << ","
        << "\"commandType\":" << quote(to_string(command.type)) << ","
        << "\"requestScope\":" << quote(to_string(command.request_scope))
        << ","
        << "\"actionType\":" << quote(control_action_type(command.type))
        << ","
        << "\"vehicleId\":" << quote(command.vehicle_id) << ","
        << "\"actionId\":" << quote(command.action_id) << ","
        << "\"headerId\":" << command.header_id << ","
        << "\"vdaOrderId\":" << quote(command.vda_order_id) << ","
        << "\"vdaOrderUpdateId\":" << command.vda_order_update_id << ","
        << "\"reason\":" << quote(command.reason) << ","
        << "\"status\":" << quote(to_string(command.status)) << ","
        << "\"targetPaused\":"
        << bool_json(command.type == ControlCommandType::StartPause) << ","
        << "\"restoreOrderStatus\":";
    if (command.restore_order_status) {
      out << quote(to_string(*command.restore_order_status));
    } else {
      out << "null";
    }
    out << ",\"restoreCurrentStep\":";
    if (command.restore_order_status) {
      out << quote(command.restore_current_step);
    } else {
      out << "null";
    }
    out << ",\"restoreVehicleStatus\":";
    if (command.restore_vehicle_status) {
      out << quote(to_string(*command.restore_vehicle_status));
    } else {
      out << "null";
    }
    out << "}";
  } else {
    out << "null";
  }
  out << ",\"publish\":";
  if (result.publish) {
    out << "{"
        << "\"mode\":" << quote(result.publish->mode) << ","
        << "\"topic\":" << quote(result.publish->topic) << ","
        << "\"target\":" << quote(result.publish->target) << ","
        << "\"messageId\":" << quote(result.publish->message_id) << ","
        << "\"deliveryPhase\":"
        << quote(result.publish->delivery_phase) << "}";
  } else {
    out << "null";
  }
  out << ",\"vehicleAckPhase\":";
  if (!result.command ||
      result.command->status == ControlCommandStatus::Requested) {
    out << quote("PENDING");
  } else {
    out << quote(to_string(result.command->status));
  }
  if (include_idempotent_replay) {
    out << ",\"idempotentReplay\":"
        << bool_json(result.idempotent_replay);
  }
  out << "}";
  return out.str();
}

}  // namespace amr
