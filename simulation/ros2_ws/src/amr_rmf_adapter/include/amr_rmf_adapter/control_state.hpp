#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <utility>

#include "amr/domain.hpp"
#include "amr/rmf_bridge.hpp"
#include "amr/runtime_map.hpp"

namespace amr_rmf_adapter {

enum class ControlAckIdentityMatch {
  AwaitingActionIdentity,
  Match,
  Mismatch,
};

enum class TerminalControlEffect {
  UpdatePositionThenRelease,
  DecommissionThenRelease,
};

inline TerminalControlEffect terminal_control_effect(
    const std::string& kernel_status, const bool position_reconciled) {
  if (!position_reconciled || kernel_status == "MANUAL_REQUIRED") {
    return TerminalControlEffect::DecommissionThenRelease;
  }
  return TerminalControlEffect::UpdatePositionThenRelease;
}

inline ControlAckIdentityMatch classify_control_ack_identity(
    const amr::VdaState& state, const std::string& action_id) {
  if (action_id.empty()) {
    return ControlAckIdentityMatch::AwaitingActionIdentity;
  }
  for (const auto& action_state : state.instant_action_states) {
    if (action_state.action_id == action_id &&
        (action_state.action_type.empty() ||
         action_state.action_type == "cancelOrder")) {
      return ControlAckIdentityMatch::Match;
    }
  }
  return ControlAckIdentityMatch::Mismatch;
}

// A cancel ACK may race RMF's stop callback while the adapter is still
// replaying Kernel's durable command to discover its stable actionId. Leaving
// the payload in the queue is essential because the vehicle may publish the
// terminal ACK only once.
inline std::optional<std::string> take_buffered_control_ack(
    std::deque<std::string>& buffered_states, const std::string& action_id) {
  if (buffered_states.empty() || action_id.empty()) {
    return std::nullopt;
  }
  auto payload = std::move(buffered_states.front());
  buffered_states.pop_front();
  return payload;
}

// RMF routes may revisit the same VDA node. The VDA sequence is therefore part
// of the position identity and must select the exact waypoint occurrence.
inline std::optional<std::size_t> retained_route_waypoint_index(
    const amr::RmfRoutePlan& route, const std::string& node_id,
    const int node_sequence_id) {
  if (node_sequence_id < 0 || node_sequence_id % 2 != 0) {
    return std::nullopt;
  }
  const auto index = static_cast<std::size_t>(node_sequence_id / 2);
  if (index >= route.waypoints.size() ||
      route.waypoints[index].vda_node_id != node_id) {
    return std::nullopt;
  }
  return index;
}

// Business floor codes and RMF graph level names are separate namespaces.
// Resolve the retained route waypoint through the active runtime bundle, then
// compare the graph level with the bundle projection instead of comparing it
// directly with floor_code.
inline bool terminal_waypoint_matches_runtime_mapping(
    const amr::RmfWaypointPlan& retained,
    const amr::RuntimeMapNode& mapped,
    const std::string& graph_waypoint_name,
    const std::string& graph_map_name,
    const std::string& runtime_rmf_level_name) {
  return retained.waypoint_name == mapped.rmf_waypoint_name &&
         retained.vda_node_id == mapped.vda_node_id &&
         retained.location_code ==
             mapped.enabled_location_code.value_or(mapped.code) &&
         retained.floor_code == mapped.floor_code &&
         retained.map_id == mapped.map_id &&
         graph_waypoint_name == mapped.rmf_waypoint_name &&
         graph_map_name == runtime_rmf_level_name;
}

}  // namespace amr_rmf_adapter
