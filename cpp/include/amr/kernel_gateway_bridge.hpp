#pragma once

#include <optional>
#include <string>

#include "amr/domain.hpp"
#include "amr/kernel.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"

namespace amr {

struct KernelInboundStateResult {
  Vda5050InboundChannel channel{Vda5050InboundChannel::Unknown};
  std::string topic;
  bool applied{false};
  std::string reason;
  std::optional<VdaState> state;
  std::optional<ReconnectAssessment> reconnect_assessment;
  std::optional<TaskFailureAssessment> task_failure_assessment;
  std::optional<KernelDispatchOutcome> reassign_outcome;
  std::optional<TransportOrder> order;
  std::optional<Vehicle> vehicle;
};

KernelInboundStateResult apply_vda5050_inbound_to_kernel(
    KernelEngine& kernel, const Vda5050InboundMessage& message);

std::string kernel_inbound_state_result_to_json(
    const KernelInboundStateResult& result);

}  // namespace amr
