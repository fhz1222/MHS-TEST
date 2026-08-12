#pragma once

#include <chrono>
#include <string>

#include "amr/domain.hpp"

namespace amr {

enum class VehicleHeartbeatTransition {
  None,
  MarkUnstable,
  MarkOffline,
};

struct VehicleHeartbeatPolicy {
  std::chrono::milliseconds unstable_after{3000};
  std::chrono::milliseconds offline_after{10000};
};

struct VehicleHeartbeatAssessment {
  VehicleHeartbeatTransition transition{VehicleHeartbeatTransition::None};
  ConnectionStatus target_connection_status{ConnectionStatus::Online};
  std::chrono::milliseconds age{0};
  std::string reason{"HEALTHY"};
};

enum class ReconnectDecision {
  Ignored,
  AutoResume,
  ReissueOrderUpdate,
  ManualRequired,
};

enum class TaskFailureDecision {
  Ignored,
  RetrySameVehicle,
  ReplanRoute,
  ReassignVehicle,
  WaitDevice,
  ManualRequired,
};

struct ReconnectAssessment {
  ReconnectDecision decision{ReconnectDecision::Ignored};
  std::string reason{"IGNORED"};
  std::string vehicle_id;
  std::string order_id;
};

struct TaskFailureAssessment {
  TaskFailureDecision decision{TaskFailureDecision::Ignored};
  std::string reason{"IGNORED"};
  std::string error_type;
  std::string vehicle_id;
  std::string order_id;
};

VehicleHeartbeatAssessment assess_vehicle_heartbeat(
    const Vehicle& vehicle, std::chrono::milliseconds time_since_last_state,
    const VehicleHeartbeatPolicy& policy = VehicleHeartbeatPolicy{});

ReconnectAssessment assess_reconnected_vda_state(
    const Vehicle& vehicle, const TransportOrder& order,
    const DispatchResult& dispatch, const VdaState& state);

TaskFailureAssessment assess_task_failure_from_vda_state(
    const Vehicle& vehicle, const TransportOrder& order,
    const DispatchResult& dispatch, const VdaState& state);

std::string to_string(VehicleHeartbeatTransition transition);
std::string to_string(ReconnectDecision decision);
std::string to_string(TaskFailureDecision decision);
std::string vehicle_heartbeat_assessment_to_json(
    const VehicleHeartbeatAssessment& assessment);
std::string reconnect_assessment_to_json(
    const ReconnectAssessment& assessment);
std::string task_failure_assessment_to_json(
    const TaskFailureAssessment& assessment);

}  // namespace amr
