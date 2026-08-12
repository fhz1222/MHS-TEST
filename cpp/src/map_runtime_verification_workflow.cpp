#include "amr/map_runtime_verification_workflow.hpp"

#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace amr {

namespace {

using Json = nlohmann::json;
using Failure = MapRuntimeVerificationProbeFailure;

struct ParsedRuntimeIdentity {
  MapRuntimeObservedIdentity observed;
  std::string status;
};

[[noreturn]] void fail(const Failure failure) {
  throw MapRuntimeVerificationProbeFailed(failure);
}

bool lowercase_sha256(const std::string& value) {
  if (value.size() != 64U) {
    return false;
  }
  for (const char character : value) {
    if (!((character >= '0' && character <= '9') ||
          (character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool canonical_lowercase_uuid(const std::string& value) {
  if (value.size() != 36U || value[8] != '-' || value[13] != '-' ||
      value[18] != '-' || value[23] != '-') {
    return false;
  }
  for (std::size_t index = 0U; index < value.size(); ++index) {
    if (index == 8U || index == 13U || index == 18U || index == 23U) {
      continue;
    }
    const char character = value[index];
    if (!((character >= '0' && character <= '9') ||
          (character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

Json parse_strict_json(const std::string& body) {
  bool duplicate_key = false;
  std::vector<std::set<std::string>> object_keys;
  try {
    auto parsed = Json::parse(
        body,
        [&](const int, const Json::parse_event_t event, Json& value) {
          if (event == Json::parse_event_t::object_start) {
            object_keys.emplace_back();
          } else if (event == Json::parse_event_t::key) {
            if (object_keys.empty() ||
                !object_keys.back().insert(value.get<std::string>()).second) {
              duplicate_key = true;
            }
          } else if (event == Json::parse_event_t::object_end) {
            if (object_keys.empty()) {
              duplicate_key = true;
            } else {
              object_keys.pop_back();
            }
          }
          return true;
        },
        true, false);
    if (duplicate_key || !object_keys.empty()) {
      fail(Failure::MalformedResponse);
    }
    return parsed;
  } catch (const nlohmann::json::exception&) {
    fail(Failure::MalformedResponse);
  }
}

bool has_exact_keys(const Json& value,
                    const std::set<std::string>& expected) {
  if (!value.is_object() || value.size() != expected.size()) {
    return false;
  }
  for (const auto& [key, ignored] : value.items()) {
    static_cast<void>(ignored);
    if (expected.find(key) == expected.end()) {
      return false;
    }
  }
  return true;
}

Json parse_success_response(const HttpClientResponse& response) {
  if (response.status != 200) {
    fail(Failure::UnexpectedHttpStatus);
  }
  auto envelope = parse_strict_json(response.body);
  static const std::set<std::string> kEnvelopeKeys{
      "data", "error", "requestId", "success"};
  if (!has_exact_keys(envelope, kEnvelopeKeys) ||
      !envelope.at("success").is_boolean() ||
      !envelope.at("success").get<bool>() ||
      !envelope.at("error").is_null() ||
      !envelope.at("requestId").is_string() ||
      envelope.at("requestId").get_ref<const std::string&>().empty() ||
      !envelope.at("data").is_object()) {
    fail(Failure::InvalidEnvelope);
  }
  return envelope.at("data");
}

std::int64_t positive_generation(const Json& value) {
  if (!value.is_number_integer() && !value.is_number_unsigned()) {
    fail(Failure::InvalidObservedIdentity);
  }
  if (value.is_number_unsigned()) {
    const auto generation = value.get<std::uint64_t>();
    if (generation == 0U ||
        generation >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max())) {
      fail(Failure::InvalidObservedIdentity);
    }
    return static_cast<std::int64_t>(generation);
  }
  const auto generation = value.get<std::int64_t>();
  if (generation <= 0) {
    fail(Failure::InvalidObservedIdentity);
  }
  return generation;
}

ParsedRuntimeIdentity parse_runtime_identity(const Json& data) {
  for (const auto* field : {"mapVersionId", "siteCode", "mapVersion",
                            "status", "sourceSha256", "compilerVersion",
                            "manifestSha256", "uiMapUrl"}) {
    if (!data.at(field).is_string()) {
      fail(Failure::InvalidObservedIdentity);
    }
  }

  ParsedRuntimeIdentity result;
  result.observed.map_version_id = data.at("mapVersionId").get<std::string>();
  result.observed.site_code = data.at("siteCode").get<std::string>();
  result.observed.version = data.at("mapVersion").get<std::string>();
  result.status = data.at("status").get<std::string>();
  result.observed.source_sha256 = data.at("sourceSha256").get<std::string>();
  result.observed.compiler_version =
      data.at("compilerVersion").get<std::string>();
  result.observed.manifest_sha256 =
      data.at("manifestSha256").get<std::string>();
  result.observed.activation_generation =
      positive_generation(data.at("activationGeneration"));

  if (!canonical_lowercase_uuid(result.observed.map_version_id) ||
      result.observed.site_code.empty() || result.observed.version.empty() ||
      (result.status != "PUBLISHED" && result.status != "ARCHIVED") ||
      !lowercase_sha256(result.observed.source_sha256) ||
      result.observed.compiler_version.empty() ||
      !lowercase_sha256(result.observed.manifest_sha256) ||
      data.at("uiMapUrl").get_ref<const std::string&>() !=
          "/api/v1/maps/current/ui-map") {
    fail(Failure::InvalidObservedIdentity);
  }
  return result;
}

ParsedRuntimeIdentity parse_health(const HttpClientResponse& response) {
  const auto data = parse_success_response(response);
  static const std::set<std::string> kHealthKeys{
      "activationGeneration", "activeMapLoaded", "compilerVersion",
      "health",              "manifestSha256",  "mapVersion",
      "mapVersionId",        "service",         "siteCode",
      "sourceSha256",        "status",          "uiMapUrl"};
  if (!has_exact_keys(data, kHealthKeys)) {
    fail(Failure::InvalidEnvelope);
  }
  if (!data.at("service").is_string() ||
      data.at("service").get_ref<const std::string&>() != "map-service" ||
      !data.at("health").is_string() ||
      !data.at("activeMapLoaded").is_boolean()) {
    fail(Failure::InvalidEnvelope);
  }
  if (data.at("health").get_ref<const std::string&>() != "ok" ||
      !data.at("activeMapLoaded").get<bool>()) {
    fail(Failure::MapServiceUnhealthy);
  }
  return parse_runtime_identity(data);
}

ParsedRuntimeIdentity parse_current(const HttpClientResponse& response) {
  const auto data = parse_success_response(response);
  static const std::set<std::string> kCurrentKeys{
      "activationGeneration", "compilerVersion", "manifestSha256",
      "mapVersion",           "mapVersionId",     "siteCode",
      "sourceSha256",         "status",           "uiMapUrl"};
  if (!has_exact_keys(data, kCurrentKeys)) {
    fail(Failure::InvalidEnvelope);
  }
  return parse_runtime_identity(data);
}

bool same_observed_identity(const MapRuntimeObservedIdentity& left,
                            const MapRuntimeObservedIdentity& right) {
  return left.site_code == right.site_code &&
         left.map_version_id == right.map_version_id &&
         left.version == right.version &&
         left.source_sha256 == right.source_sha256 &&
         left.compiler_version == right.compiler_version &&
         left.manifest_sha256 == right.manifest_sha256 &&
         left.activation_generation == right.activation_generation;
}

bool matches_expected(const MapRuntimeObservedIdentity& observed,
                      const MapRuntimeState& expected) {
  return observed.site_code == expected.active.site_code &&
         observed.map_version_id == expected.active.map_version_id &&
         observed.version == expected.active.version &&
         observed.source_sha256 == expected.active.source_sha256 &&
         observed.compiler_version == expected.active.compiler_version &&
         observed.manifest_sha256 == expected.active.manifest_sha256 &&
         observed.activation_generation == expected.generation;
}

bool valid_expected(const MapRuntimeState& expected) {
  return expected.generation > 0 &&
         canonical_lowercase_uuid(expected.active.map_version_id) &&
         !expected.active.site_code.empty() && !expected.active.version.empty() &&
         lowercase_sha256(expected.active.source_sha256) &&
         !expected.active.compiler_version.empty() &&
         lowercase_sha256(expected.active.manifest_sha256);
}

}  // namespace

const char* map_runtime_verification_probe_failure_code(
    const MapRuntimeVerificationProbeFailure failure) noexcept {
  switch (failure) {
    case Failure::InvalidExpectedRuntime:
      return "INVALID_EXPECTED_RUNTIME";
    case Failure::InvalidMapServiceInstance:
      return "INVALID_MAP_SERVICE_INSTANCE";
    case Failure::TransportFailure:
      return "TRANSPORT_FAILURE";
    case Failure::UnexpectedHttpStatus:
      return "UNEXPECTED_HTTP_STATUS";
    case Failure::MalformedResponse:
      return "MALFORMED_RESPONSE";
    case Failure::InvalidEnvelope:
      return "INVALID_ENVELOPE";
    case Failure::MapServiceUnhealthy:
      return "MAP_SERVICE_UNHEALTHY";
    case Failure::InvalidObservedIdentity:
      return "INVALID_OBSERVED_IDENTITY";
    case Failure::EndpointIdentityMismatch:
      return "ENDPOINT_IDENTITY_MISMATCH";
    case Failure::ExpectedIdentityMismatch:
      return "EXPECTED_IDENTITY_MISMATCH";
  }
  return "UNKNOWN_PROBE_FAILURE";
}

MapRuntimeVerificationProbeFailed::MapRuntimeVerificationProbeFailed(
    const MapRuntimeVerificationProbeFailure failure)
    : std::runtime_error(std::string("Map runtime verification probe failed: ") +
                         map_runtime_verification_probe_failure_code(failure)),
      failure_(failure) {}

MapRuntimeObservedIdentity MapRuntimeVerificationWorkflow::verify(
    const MapRuntimeState& expected,
    const std::string& map_service_instance_id,
    const HttpClientResponse& health_response,
    const HttpClientResponse& current_response) const {
  if (!valid_expected(expected)) {
    fail(Failure::InvalidExpectedRuntime);
  }
  if (map_service_instance_id.empty()) {
    fail(Failure::InvalidMapServiceInstance);
  }

  const auto health = parse_health(health_response);
  const auto current = parse_current(current_response);
  if (health.status != current.status ||
      !same_observed_identity(health.observed, current.observed)) {
    fail(Failure::EndpointIdentityMismatch);
  }
  if (!matches_expected(current.observed, expected)) {
    fail(Failure::ExpectedIdentityMismatch);
  }
  return current.observed;
}

}  // namespace amr
