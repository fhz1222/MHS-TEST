#pragma once

#include <stdexcept>
#include <string>

#include "amr/http_client.hpp"
#include "amr/map_compiler.hpp"

namespace amr {

enum class MapRuntimeVerificationProbeFailure {
  InvalidExpectedRuntime,
  InvalidMapServiceInstance,
  TransportFailure,
  UnexpectedHttpStatus,
  MalformedResponse,
  InvalidEnvelope,
  MapServiceUnhealthy,
  InvalidObservedIdentity,
  EndpointIdentityMismatch,
  ExpectedIdentityMismatch,
};

const char* map_runtime_verification_probe_failure_code(
    MapRuntimeVerificationProbeFailure failure) noexcept;

class MapRuntimeVerificationProbeFailed : public std::runtime_error {
 public:
  explicit MapRuntimeVerificationProbeFailed(
      MapRuntimeVerificationProbeFailure failure);

  MapRuntimeVerificationProbeFailure failure() const noexcept {
    return failure_;
  }

  const char* code() const noexcept {
    return map_runtime_verification_probe_failure_code(failure_);
  }

 private:
  MapRuntimeVerificationProbeFailure failure_;
};

// Verifies two already-collected Map Service responses. Network access,
// persistence, authorization, and rollout control deliberately remain outside
// this pure workflow.
class MapRuntimeVerificationWorkflow {
 public:
  MapRuntimeObservedIdentity verify(
      const MapRuntimeState& expected,
      const std::string& map_service_instance_id,
      const HttpClientResponse& health_response,
      const HttpClientResponse& current_response) const;
};

}  // namespace amr
