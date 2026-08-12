#include <functional>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "amr/map_activation_http_service.hpp"
#include "amr/map_runtime_verification_workflow.hpp"
#include "amr/sha256.hpp"

namespace {

using Json = nlohmann::json;

constexpr const char* kWindowId =
    "11111111-2222-4333-8444-555555555555";
constexpr const char* kActiveId =
    "22222222-3333-4444-8555-666666666666";
constexpr const char* kPreviousId =
    "33333333-4444-4555-8666-777777777777";
constexpr const char* kPublishedId =
    "44444444-5555-4666-8777-888888888888";
constexpr const char* kCommandId =
    "66666666-7777-4888-8999-aaaaaaaaaaaa";
constexpr const char* kEventId =
    "77777777-8888-4999-8aaa-bbbbbbbbbbbb";
constexpr const char* kVerificationId =
    "88888888-9999-4aaa-8bbb-cccccccccccc";
constexpr const char* kSourceSha =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr const char* kManifestSha =
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

Json response_json(const amr::HttpResponse& response) {
  expect(response.content_type == "application/json",
         "map activation endpoint did not return JSON");
  return Json::parse(response.body);
}

std::set<std::string> keys(const Json& value) {
  std::set<std::string> result;
  for (const auto& item : value.items()) {
    result.insert(item.key());
  }
  return result;
}

amr::MapVersionMetadata metadata(const std::string& id,
                                 const std::string& version,
                                 const std::string& status) {
  amr::MapVersionMetadata result;
  result.map_version_id = id;
  result.site_code = "SITE_DEMO";
  result.version = version;
  result.name = "Runtime map " + version;
  result.status = status;
  result.source_sha256 = kSourceSha;
  result.compiler_version = amr::kMapCompilerVersion;
  result.manifest_sha256 = kManifestSha;
  result.artifacts.manifest = "/private/manifest.json";
  result.artifacts.rmf = "/private/nav.yaml";
  result.artifacts.vda5050 = "/private/vda.json";
  result.artifacts.ui = "/private/ui.json";
  result.artifacts.gazebo = "/private/world.sdf";
  return result;
}

amr::MapMaintenanceWindow open_window() {
  return {kWindowId,
          "SITE_DEMO",
          "OPEN",
          "operator",
          "scheduled rollout",
          "CHG-7",
          "2026-08-07T01:02:03.000000Z",
          "",
          "",
          "",
          ""};
}

amr::MapMaintenanceWindow closed_window() {
  auto result = open_window();
  result.status = "CLOSED";
  result.closed_by = "operator";
  result.close_reason = "verification complete";
  result.verification_reference = "RUNBOOK-7";
  result.runtime_verification_id = kVerificationId;
  result.closed_at = "2026-08-07T02:03:04.000000Z";
  return result;
}

amr::MapActiveCatalogIdentity active_fence(
    const std::string& map_version_id = kPublishedId,
    const std::int64_t generation = 8) {
  amr::MapActiveCatalogIdentity result;
  result.map_version_id = map_version_id;
  result.source_sha256 = kSourceSha;
  result.manifest_sha256 = kManifestSha;
  result.activation_generation = generation;
  return result;
}

amr::MapActivationCommandResult current_command_result() {
  amr::MapActivationCommandResult result;
  result.command_id = kCommandId;
  result.window_id = kWindowId;
  result.site_code = "SITE_DEMO";
  result.operation = "ACTIVATE";
  result.target = active_fence();
  result.previous_map_version_id = kActiveId;
  result.activation_event_id = kEventId;
  result.activation_generation = 8;
  result.executed_by = "principal-1";
  result.reason = "execute approved rollout";
  result.approval_reference = "CAB-2026-42";
  result.executed_at = "2026-08-07T04:05:06.000000Z";
  result.runtime_changed = true;
  return result;
}

amr::MapRuntimeVerificationResult runtime_verification_result(
    const bool replay = false) {
  amr::MapRuntimeObservedIdentity observed;
  observed.map_version_id = kPublishedId;
  observed.source_sha256 = kSourceSha;
  observed.manifest_sha256 = kManifestSha;
  observed.site_code = "SITE_DEMO";
  observed.version = "1.1.0";
  observed.compiler_version = amr::kMapCompilerVersion;
  observed.activation_generation = 8;

  amr::MapRuntimeVerificationResult result;
  result.verification_id = kVerificationId;
  result.window_id = kWindowId;
  result.activation_command_id = kCommandId;
  result.site_code = "SITE_DEMO";
  result.expected_active = active_fence();
  result.observed = std::move(observed);
  result.map_service_instance_id = "map-service-SITE_DEMO-01";
  result.verified_by = "principal-1";
  result.reason = "loaded identity checked";
  result.adapter_evidence_reference = "ADAPTER-LOG-42";
  result.verified_at = "2026-08-07T05:06:07.000000Z";
  result.freshness_max_age_seconds = 300;
  result.fresh_until = "2026-08-07T05:11:07.000000Z";
  result.fresh = true;
  result.idempotent_replay = replay;
  return result;
}

struct OperationState {
  std::optional<amr::MapMaintenanceWindow> window{open_window()};
  std::vector<amr::MapMaintenanceWindow> windows{open_window()};
  std::optional<amr::MapRuntimeState> runtime;
  std::optional<amr::MapVersionMetadata> published;
  std::optional<amr::MapActivationCommandResult> current_command;
  std::optional<amr::MapRuntimeVerificationResult> current_verification;
  std::vector<amr::MapRuntimeVerificationResult> runtime_verifications;
  std::optional<amr::MapRuntimeVerificationResult> verification_by_id;
  amr::MapMaintenanceBlockers blockers;
  std::vector<amr::MapActivationEventRecord> events;
  std::set<std::string> corrupt_artifacts;
  bool verifier_internal_failure{false};
  bool open_replay{false};
  bool close_replay{false};
  bool verification_replay{false};
  bool open_admission_paused{true};
  bool close_admission_paused{false};
  bool command_replay{false};
  std::size_t list_window_limit{};
  std::size_t list_event_limit{};
  std::size_t list_verification_limit{};
  int open_calls{};
  int close_calls{};
  int command_calls{};
  int verify_calls{};
  std::string actor;
  std::string reason;
  std::string reference;
  std::string idempotency_key;
  std::string request_sha;
  std::string closed_window_id;
  std::optional<std::string> close_runtime_verification_id;
  std::optional<amr::MapActiveCatalogIdentity> expected_active;
  std::optional<amr::MapCatalogIdentity> expected_published;
  amr::MapCatalogIdentity command_target;
  std::string operation;
  std::string window_id;
  std::string approval_reference;
  std::string current_command_window_id;
  std::string verification_window_id;
  std::string verification_command_id;
  std::string verification_lookup_id;
  amr::MapActiveCatalogIdentity verification_expected_active;
  std::string adapter_evidence_reference;
};

amr::MapActivationOperations operations(OperationState& state) {
  amr::MapActivationOperations result;
  result.find_open_window = [&] { return state.window; };
  result.list_windows = [&](const std::size_t limit) {
    state.list_window_limit = limit;
    return state.windows;
  };
  result.open_window =
      [&](const std::string& actor, const std::string& reason,
          const std::string& reference, const std::string& key,
          const std::string& request_sha) {
        ++state.open_calls;
        state.actor = actor;
        state.reason = reason;
        state.reference = reference;
        state.idempotency_key = key;
        state.request_sha = request_sha;
        return amr::MapMaintenanceWindowResult{
            state.open_replay ? closed_window() : open_window(),
            state.open_replay, state.open_admission_paused};
      };
  result.close_window =
      [&](const std::string& window_id, const std::string& actor,
          const std::string& reason, const std::string& reference,
          const std::optional<std::string>& runtime_verification_id,
          const std::optional<amr::MapActiveCatalogIdentity>& expected,
          const std::string& key, const std::string& request_sha) {
        ++state.close_calls;
        state.closed_window_id = window_id;
        state.actor = actor;
        state.reason = reason;
        state.reference = reference;
        state.close_runtime_verification_id = runtime_verification_id;
        state.expected_active = expected;
        state.idempotency_key = key;
        state.request_sha = request_sha;
        return amr::MapMaintenanceWindowResult{closed_window(),
                                               state.close_replay,
                                               state.close_admission_paused};
      };
  result.find_active = [&] { return state.runtime; };
  result.find_current_published = [&] { return state.published; };
  result.find_blockers = [&] { return state.blockers; };
  result.list_activation_events = [&](const std::size_t limit) {
    state.list_event_limit = limit;
    return state.events;
  };
  result.verify_artifact = [&](const amr::MapVersionMetadata& target) {
    if (state.verifier_internal_failure) {
      throw std::runtime_error("database or verifier unavailable");
    }
    if (state.corrupt_artifacts.count(target.map_version_id) != 0U) {
      throw amr::MapActivationArtifactIntegrity(
          "private artifact path must never escape");
    }
  };
  result.execute_command =
      [&](const std::string& window_id, const std::string& operation,
          const amr::MapCatalogIdentity& target,
          const std::optional<amr::MapActiveCatalogIdentity>& expected_active,
          const std::optional<amr::MapCatalogIdentity>& expected_published,
          const std::string& actor, const std::string& reason,
          const std::string& approval_reference, const std::string& key,
          const std::string& request_sha) {
        ++state.command_calls;
        state.window_id = window_id;
        state.operation = operation;
        state.command_target = target;
        state.expected_active = expected_active;
        state.expected_published = expected_published;
        state.actor = actor;
        state.reason = reason;
        state.approval_reference = approval_reference;
        state.idempotency_key = key;
        state.request_sha = request_sha;
        return amr::MapActivationCommandResult{
            kCommandId,
            window_id,
            "SITE_DEMO",
            operation,
            target,
            kActiveId,
            kEventId,
            8,
            actor,
            reason,
            approval_reference,
            "2026-08-07T04:05:06.000000Z",
            state.command_replay,
            true};
      };
  result.find_current_activation_command = [&](const std::string& window_id) {
    state.current_command_window_id = window_id;
    return state.current_command;
  };
  result.find_latest_activation_command = [&](const std::string& window_id) {
    state.current_command_window_id = window_id;
    return state.current_command;
  };
  result.find_current_runtime_verification = [&] {
    return state.current_verification;
  };
  result.list_runtime_verifications = [&](const std::size_t limit) {
    state.list_verification_limit = limit;
    return state.runtime_verifications;
  };
  result.find_runtime_verification_by_id =
      [&](const std::string& verification_id) {
        state.verification_lookup_id = verification_id;
        return state.verification_by_id;
      };
  result.verify_runtime =
      [&](const std::string& window_id,
          const std::string& activation_command_id,
          const amr::MapActiveCatalogIdentity& expected_active,
          const std::string& actor, const std::string& reason,
          const std::string& adapter_evidence_reference,
          const std::string& key, const std::string& request_sha) {
        ++state.verify_calls;
        state.verification_window_id = window_id;
        state.verification_command_id = activation_command_id;
        state.verification_expected_active = expected_active;
        state.actor = actor;
        state.reason = reason;
        state.adapter_evidence_reference = adapter_evidence_reference;
        state.idempotency_key = key;
        state.request_sha = request_sha;
        auto result = runtime_verification_result(state.verification_replay);
        result.window_id = window_id;
        result.activation_command_id = activation_command_id;
        result.expected_active = expected_active;
        result.verified_by = actor;
        result.reason = reason;
        result.adapter_evidence_reference = adapter_evidence_reference;
        return result;
      };
  return result;
}

std::string auth_config(
    const std::vector<std::pair<std::string, std::vector<std::string>>>&
        principals = {{"operator-token",
                       {"map.maintenance.read",
                        "map.maintenance.operate",
                        "map.activation.execute",
                        "map.runtime.verify"}}}) {
  Json items = Json::array();
  int index = 0;
  for (const auto& [token, permissions] : principals) {
    items.push_back({{"subject", "principal-" + std::to_string(++index)},
                     {"tokenSha256", amr::sha256_hex(token)},
                     {"permissions", permissions}});
  }
  return Json{{"principals", std::move(items)}}.dump();
}

amr::HttpRequest request(const std::string& method, const std::string& path,
                         const std::string& token = "operator-token") {
  amr::HttpRequest result{method, path, ""};
  if (!token.empty()) {
    result.headers["Authorization"] = "Bearer " + token;
  }
  return result;
}

amr::HttpRequest command(const std::string& path, const Json& body,
                         const std::string& key = "command-key") {
  auto result = request("POST", path);
  result.body = body.dump();
  result.headers["Content-Type"] = "application/json; charset=UTF-8";
  if (!key.empty()) {
    result.headers["Idempotency-Key"] = key;
  }
  return result;
}

void expect_error(const amr::HttpResponse& response, const int status,
                  const std::string& code, const std::string& context) {
  const auto body = response_json(response);
  expect(response.status == status && body.at("success") == false &&
             body.at("data").is_null() &&
             body.at("error").at("code") == code,
         context + ": " + std::to_string(response.status) + " " +
             response.body);
}

void test_strict_authentication_and_public_health() {
  OperationState state;
  const amr::MapActivationHttpService service(
      "SITE_DEMO", auth_config(), operations(state));

  auto health_request = request("GET", "/healthz", "");
  const auto health = service.handle_request(health_request);
  const auto health_data = response_json(health).at("data");
  expect(health.status == 200 &&
             keys(health_data) == std::set<std::string>({"health", "service"}) &&
             health_data.at("health") == "ok" &&
             health_data.at("service") == "map-activation-service" &&
             health.body.find("SITE_DEMO") == std::string::npos,
         "public health leaked configured map identity");
  health_request.query = "siteCode=SITE_DEMO";
  expect_error(service.handle_request(health_request), 400,
               "VALIDATION_ERROR", "health query was accepted");
  health_request.query.clear();
  health_request.body = "{}";
  expect_error(service.handle_request(health_request), 400,
               "VALIDATION_ERROR", "health body was accepted");
  expect_error(service.handle_request(request("POST", "/healthz", "")), 405,
               "METHOD_NOT_ALLOWED", "health method was accepted");

  expect_error(service.handle_request(
                   request("GET", "/api/v1/map-runtime/maintenance", "")),
               401, "AUTHENTICATION_REQUIRED", "missing token was accepted");
  expect_error(service.handle_request(request(
                   "GET", "/api/v1/map-runtime/maintenance", "wrong")),
               401, "AUTHENTICATION_REQUIRED", "unknown token was accepted");
  expect_error(service.handle_request(request(
                   "GET", "/api/v1/map-runtime/maintenance",
                   "operator token")),
               401, "AUTHENTICATION_REQUIRED",
               "Bearer token with internal whitespace was accepted");
  auto control_token = request(
      "GET", "/api/v1/map-runtime/maintenance", "operator-token");
  control_token.headers["Authorization"] = "Bearer operator-token\t";
  expect_error(service.handle_request(control_token), 401,
               "AUTHENTICATION_REQUIRED",
               "Bearer token with a control byte was accepted");

  const amr::MapActivationHttpService reader(
      "SITE_DEMO",
      auth_config({{"reader-token", {"map.maintenance.read"}}}),
      operations(state));
  auto post = command("/api/v1/map-runtime/maintenance-windows",
                      Json{{"reason", "drain"},
                           {"changeReference", "CHG-1"}});
  post.headers["Authorization"] = "Bearer reader-token";
  expect_error(reader.handle_request(post), 403, "PERMISSION_DENIED",
               "read permission authorized a write");

  const amr::MapActivationHttpService writer(
      "SITE_DEMO",
      auth_config({{"writer-token", {"map.maintenance.operate"}}}),
      operations(state));
  expect_error(writer.handle_request(request(
                   "GET", "/api/v1/map-runtime/maintenance",
                   "writer-token")),
               403, "PERMISSION_DENIED",
               "operate permission implicitly authorized a read");

  bool rejected = false;
  try {
    const amr::MapActivationHttpService invalid(
        "SITE_DEMO",
        R"JSON({"principals":[{"subject":"duplicate","tokenSha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","permissions":["map.maintenance.read","map.maintenance.read"]}]})JSON",
        operations(state));
    (void)invalid;
  } catch (const std::invalid_argument&) {
    rejected = true;
  }
  expect(rejected, "auth config accepted duplicate permissions");

  rejected = false;
  try {
    Json configured =
        Json{{"principals",
              Json::array({
                  {{"subject", std::string("audit\0suffix", 12)},
                   {"tokenSha256", amr::sha256_hex("nul-token")},
                   {"permissions", Json::array({"map.maintenance.read"})}},
              })}};
    const amr::MapActivationHttpService invalid(
        "SITE_DEMO", configured.dump(), operations(state));
    (void)invalid;
  } catch (const std::invalid_argument&) {
    rejected = true;
  }
  expect(rejected, "auth config accepted an embedded NUL in subject");
}

void test_readiness_is_exact_and_artifact_failures_are_isolated() {
  OperationState state;
  state.runtime = amr::MapRuntimeState{
      metadata(kActiveId, "1.0.0", "ARCHIVED"),
      metadata(kPreviousId, "0.9.0", "ARCHIVED"), 7};
  state.published = metadata(kPublishedId, "1.1.0", "PUBLISHED");
  state.blockers.observed_at = "2026-08-07T03:04:05.000000Z";
  const amr::MapActivationHttpService service(
      "SITE_DEMO", auth_config(), operations(state));

  const auto ready = service.handle_request(
      request("GET", "/api/v1/map-runtime/maintenance"));
  const auto data = response_json(ready).at("data");
  expect(ready.status == 200 &&
             keys(data) ==
                 std::set<std::string>({
                     "actions", "active", "blockers", "currentPublished",
                     "observedAt", "onlineRolloutPerformed", "previous",
                     "principal", "runtimeReloadRequired",
                     "runtimeReverificationRequired", "runtimeVerification",
                     "siteCode", "window"}) &&
             data.at("principal") == "principal-1" &&
             data.at("runtimeReloadRequired") == false &&
             data.at("runtimeReverificationRequired") == false &&
             data.at("onlineRolloutPerformed") == false &&
             data.at("blockers").at("clear") == true &&
             data.at("actions").at("activate").at("eligible") == true &&
             data.at("actions").at("rollback").at("eligible") == true,
         "clear readiness snapshot does not match the fixed contract");
  const auto no_command_verification = data.at("runtimeVerification");
  const std::set<std::string> verification_snapshot_keys{
      "required",            "satisfied",       "verificationId",
      "activationCommandId", "mapServiceEvidence", "adapterEvidence",
      "adapterAckCollected", "verifiedAt", "status",
      "freshnessMaxAgeSeconds", "freshUntil", "fresh"};
  expect(keys(no_command_verification) == verification_snapshot_keys &&
             no_command_verification.at("required") == false &&
             no_command_verification.at("satisfied") == false &&
             no_command_verification.at("status") == "NOT_REQUIRED" &&
             no_command_verification.at("verificationId").is_null() &&
             no_command_verification.at("activationCommandId").is_null() &&
             no_command_verification.at("mapServiceEvidence").is_null() &&
             no_command_verification.at("adapterEvidence").is_null() &&
             no_command_verification.at("adapterAckCollected") == false &&
             no_command_verification.at("verifiedAt").is_null() &&
             no_command_verification.at("freshnessMaxAgeSeconds").is_null() &&
             no_command_verification.at("freshUntil").is_null() &&
             no_command_verification.at("fresh") == false &&
             state.current_command_window_id == kWindowId,
         "readiness no-command verification state changed shape or meaning");
  expect(keys(data.at("currentPublished")) ==
                 std::set<std::string>({
                     "compilerVersion", "manifestSha256", "mapName",
                     "mapVersion", "mapVersionId", "siteCode", "sourceSha256",
                     "status"}) &&
             ready.body.find("/private/") == std::string::npos &&
             ready.body.find("artifact_uri") == std::string::npos,
         "readiness leaked an artifact location or changed target identity");

  state.current_command = current_command_result();
  const auto pending = response_json(service.handle_request(
      request("GET", "/api/v1/map-runtime/maintenance"))).at("data");
  const auto pending_verification = pending.at("runtimeVerification");
  expect(keys(pending_verification) == verification_snapshot_keys &&
             pending_verification.at("required") == true &&
             pending_verification.at("satisfied") == false &&
             pending_verification.at("status") == "RELOAD_REQUIRED" &&
             pending_verification.at("verificationId").is_null() &&
             pending_verification.at("activationCommandId") == kCommandId &&
             pending_verification.at("mapServiceEvidence").is_null() &&
             pending_verification.at("adapterEvidence").is_null() &&
             pending_verification.at("adapterAckCollected") == false &&
             pending_verification.at("verifiedAt").is_null() &&
             pending_verification.at("freshnessMaxAgeSeconds").is_null() &&
             pending_verification.at("freshUntil").is_null() &&
             pending_verification.at("fresh") == false &&
             pending.at("runtimeReloadRequired") == true &&
             pending.at("runtimeReverificationRequired") == false,
         "readiness pending-verification state changed shape or meaning");

  state.current_verification = runtime_verification_result();
  const auto satisfied = response_json(service.handle_request(
      request("GET", "/api/v1/map-runtime/maintenance"))).at("data");
  const auto satisfied_verification = satisfied.at("runtimeVerification");
  expect(keys(satisfied_verification) == verification_snapshot_keys &&
             satisfied_verification.at("required") == true &&
             satisfied_verification.at("satisfied") == true &&
             satisfied_verification.at("status") == "FRESH" &&
             satisfied_verification.at("verificationId") == kVerificationId &&
             satisfied_verification.at("activationCommandId") == kCommandId &&
             satisfied_verification.at("mapServiceEvidence") ==
                 "LIVE_PROBE" &&
             satisfied_verification.at("adapterEvidence") ==
                 "EXTERNAL_REFERENCE" &&
             satisfied_verification.at("adapterAckCollected") == false &&
             satisfied_verification.at("verifiedAt") ==
                 "2026-08-07T05:06:07.000000Z" &&
             satisfied_verification.at("freshnessMaxAgeSeconds") == 300 &&
             satisfied_verification.at("freshUntil") ==
                 "2026-08-07T05:11:07.000000Z" &&
             satisfied_verification.at("fresh") == true &&
             satisfied.at("runtimeReloadRequired") == false &&
             satisfied.at("runtimeReverificationRequired") == false,
         "readiness satisfied-verification state changed shape or meaning");

  state.current_verification->fresh = false;
  const auto expired = response_json(service.handle_request(
      request("GET", "/api/v1/map-runtime/maintenance"))).at("data");
  const auto expired_verification = expired.at("runtimeVerification");
  expect(expired_verification.at("status") == "EXPIRED" &&
             expired_verification.at("required") == true &&
             expired_verification.at("satisfied") == false &&
             expired_verification.at("verificationId") == kVerificationId &&
             expired_verification.at("mapServiceEvidence") == "LIVE_PROBE" &&
             expired_verification.at("adapterEvidence") ==
                 "EXTERNAL_REFERENCE" &&
             expired_verification.at("freshnessMaxAgeSeconds") == 300 &&
             expired_verification.at("freshUntil") ==
                 "2026-08-07T05:11:07.000000Z" &&
             expired_verification.at("fresh") == false &&
             expired.at("runtimeReloadRequired") == false &&
             expired.at("runtimeReverificationRequired") == true,
         "readiness expired verification did not require re-verification");
  state.current_command.reset();
  state.current_verification.reset();

  state.corrupt_artifacts.insert(kPublishedId);
  const auto tampered = service.handle_request(
      request("GET", "/api/v1/map-runtime/maintenance"));
  const auto tampered_actions =
      response_json(tampered).at("data").at("actions");
  expect(tampered.status == 200 &&
             tampered_actions.at("activate").at("artifactReady") == false &&
             tampered_actions.at("activate").at("eligible") == false &&
             tampered_actions.at("activate").at("reasons") ==
                 Json::array({"ARTIFACT_INTEGRITY_FAILED"}) &&
             tampered_actions.at("rollback").at("artifactReady") == true &&
             tampered_actions.at("rollback").at("eligible") == true &&
             tampered.body.find("private artifact") == std::string::npos,
         "one corrupt action was not isolated without leaking verifier data");

  state.corrupt_artifacts.clear();
  state.corrupt_artifacts.insert(kPreviousId);
  const auto rollback_tampered = service.handle_request(
      request("GET", "/api/v1/map-runtime/maintenance"));
  const auto rollback_actions =
      response_json(rollback_tampered).at("data").at("actions");
  expect(rollback_tampered.status == 200 &&
             rollback_actions.at("activate").at("artifactReady") == true &&
             rollback_actions.at("activate").at("eligible") == true &&
             rollback_actions.at("rollback").at("artifactReady") == false &&
             rollback_actions.at("rollback").at("eligible") == false &&
             rollback_actions.at("rollback").at("reasons") ==
                 Json::array({"ARTIFACT_INTEGRITY_FAILED"}),
         "rollback integrity failure affected the activate action");

  state.corrupt_artifacts.clear();
  state.blockers.pending_outbox = 2;
  const auto blocked = response_json(service.handle_request(
      request("GET", "/api/v1/map-runtime/maintenance"))).at("data");
  expect(blocked.at("blockers").at("clear") == false &&
             blocked.at("actions").at("activate").at("eligible") == false &&
             blocked.at("actions").at("rollback").at("eligible") == false,
         "live blockers did not disable both maintenance actions");

  state.verifier_internal_failure = true;
  expect_error(service.handle_request(
                   request("GET", "/api/v1/map-runtime/maintenance")),
               500, "INTERNAL_ERROR",
               "unclassified verifier failure was exposed");
}

void test_window_commands_are_strict_and_actor_bound() {
  OperationState state;
  state.blockers.observed_at = "2026-08-07T03:04:05.000000Z";
  const amr::MapActivationHttpService service(
      "SITE_DEMO", auth_config(), operations(state));

  auto open = command(
      "/api/v1/map-runtime/maintenance-windows",
      Json{{"reason", "drain existing work"},
           {"changeReference", "CHG-42"}},
      "open-key");
  const auto opened = service.handle_request(open);
  const auto opened_data = response_json(opened).at("data");
  expect(opened.status == 201 && state.open_calls == 1 &&
             state.actor == "principal-1" &&
             state.reason == "drain existing work" &&
             state.reference == "CHG-42" &&
             state.idempotency_key == "open-key" &&
             state.request_sha.size() == 64U &&
             opened_data.at("idempotentReplay") == false &&
             opened_data.at("admissionPaused") == true &&
             opened_data.at("window").at("closedAt").is_null(),
         "maintenance open did not bind actor, identity, and receipt");
  state.open_replay = true;
  state.open_admission_paused = false;
  const auto replay = service.handle_request(open);
  expect(replay.status == 200 &&
             response_json(replay).at("data").at("idempotentReplay") == true &&
             response_json(replay).at("data").at("window").at("status") ==
                 "CLOSED" &&
             response_json(replay).at("data").at("admissionPaused") == false,
         "closed maintenance open replay did not preserve current state");
  state.open_admission_paused = true;
  const auto superseded_replay = service.handle_request(open);
  expect(superseded_replay.status == 200 &&
             response_json(superseded_replay)
                     .at("data")
                     .at("window")
                     .at("status") == "CLOSED" &&
             response_json(superseded_replay)
                     .at("data")
                     .at("admissionPaused") == true,
         "replay derived the Site gate from an old CLOSED window");

  auto invalid = open;
  invalid.headers.erase("Idempotency-Key");
  expect_error(service.handle_request(invalid), 400,
               "IDEMPOTENCY_KEY_REQUIRED", "missing key was accepted");
  invalid = open;
  invalid.headers["Idempotency-Key"] = "bad key";
  expect_error(service.handle_request(invalid), 400,
               "IDEMPOTENCY_KEY_REQUIRED", "non-visible key was accepted");
  invalid = open;
  invalid.headers["Content-Type"] = "text/plain";
  expect_error(service.handle_request(invalid), 415,
               "UNSUPPORTED_MEDIA_TYPE", "non-JSON command was accepted");
  invalid = open;
  invalid.body = R"JSON({"reason":"a","reason":"b","changeReference":"C"})JSON";
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "duplicate command field was accepted");
  invalid = open;
  invalid.body =
      R"JSON({"reason":"a","changeReference":"C","actor":"spoof"})JSON";
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "client-controlled actor was accepted");
  for (const auto& field : {"reason", "changeReference"}) {
    invalid = open;
    Json controlled{{"reason", "drain"}, {"changeReference", "CHG-1"}};
    controlled[field] = std::string("audit\0suffix", 12);
    invalid.body = controlled.dump();
    expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
                 std::string("command accepted control data in ") + field);
  }

  auto close = command(
      std::string("/api/v1/map-runtime/maintenance-windows/") + kWindowId +
          "/close",
      Json{{"reason", "three anchors verified"},
           {"verificationReference", "RUNBOOK-42"},
           {"runtimeVerificationId", nullptr},
           {"expectedActive", nullptr}},
      "close-key");
  const auto closed = service.handle_request(close);
  const auto closed_data = response_json(closed).at("data");
  expect(closed.status == 200 && state.close_calls == 1 &&
             state.closed_window_id == kWindowId &&
             !state.expected_active &&
             !state.close_runtime_verification_id &&
             state.reference == "RUNBOOK-42" &&
             closed_data.at("admissionPaused") == false &&
             closed_data.at("window").at("verificationReference") ==
                 "RUNBOOK-7" &&
             closed_data.at("window").at("runtimeVerificationId") ==
                 kVerificationId,
         "nullable ACTIVE close CAS was not forwarded exactly");

  auto invalid_close = close;
  auto invalid_close_body = Json::parse(invalid_close.body);
  invalid_close_body["verificationReference"] =
      std::string("verify\0suffix", 13);
  invalid_close.body = invalid_close_body.dump();
  expect_error(service.handle_request(invalid_close), 400,
               "VALIDATION_ERROR",
               "close accepted control data in verificationReference");

  state.close_replay = true;
  state.close_admission_paused = true;
  const auto superseded_close_replay = service.handle_request(close);
  expect(superseded_close_replay.status == 200 &&
             response_json(superseded_close_replay)
                     .at("data")
                     .at("window")
                     .at("status") == "CLOSED" &&
             response_json(superseded_close_replay)
                     .at("data")
                     .at("admissionPaused") == true,
         "close replay derived the Site gate from the old CLOSED window");
  state.close_replay = false;
  state.close_admission_paused = false;

  close.body =
      Json{{"reason", "three anchors verified"},
           {"verificationReference", "RUNBOOK-43"},
           {"runtimeVerificationId", kVerificationId},
           {"expectedActive",
            {{"mapVersionId", kActiveId},
             {"sourceSha256", kSourceSha},
             {"manifestSha256", kManifestSha},
             {"activationGeneration", 9}}}}
          .dump();
  const auto active_close = service.handle_request(close);
  expect(active_close.status == 200 && state.expected_active &&
             state.expected_active->map_version_id == kActiveId &&
             state.expected_active->source_sha256 == kSourceSha &&
             state.expected_active->manifest_sha256 == kManifestSha &&
             state.expected_active->activation_generation == 9 &&
             state.close_runtime_verification_id == kVerificationId,
         "non-null verification/ACTIVE close CAS was parsed incorrectly");
}

void test_approved_activation_command_is_strict_and_replayable() {
  OperationState state;
  state.blockers.observed_at = "2026-08-07T03:04:05.000000Z";
  const amr::MapActivationHttpService service(
      "SITE_DEMO", auth_config(), operations(state));
  const std::string path =
      std::string("/api/v1/map-runtime/maintenance-windows/") + kWindowId +
      "/activation-commands";
  const Json body{
      {"operation", "ACTIVATE"},
      {"target",
       {{"mapVersionId", kPublishedId},
        {"sourceSha256", kSourceSha},
        {"manifestSha256", kManifestSha}}},
      {"expectedActive",
       {{"mapVersionId", kActiveId},
        {"sourceSha256", kSourceSha},
        {"manifestSha256", kManifestSha},
        {"activationGeneration", 7}}},
      {"expectedPublished",
       {{"mapVersionId", kPublishedId},
        {"sourceSha256", kSourceSha},
        {"manifestSha256", kManifestSha}}},
      {"approvalReference", "CAB-2026-42"},
      {"reason", "execute approved rollout"},
  };
  const auto execute = command(path, body, "activation-command-key");
  const auto created = service.handle_request(execute);
  const auto data = response_json(created).at("data");
  expect(created.status == 201 && state.command_calls == 1 &&
             state.window_id == kWindowId && state.operation == "ACTIVATE" &&
             state.command_target.map_version_id == kPublishedId &&
             state.expected_active &&
             state.expected_active->activation_generation == 7 &&
             state.expected_published &&
             state.expected_published->map_version_id == kPublishedId &&
             state.actor == "principal-1" &&
             state.approval_reference == "CAB-2026-42" &&
             state.idempotency_key == "activation-command-key" &&
             state.request_sha.size() == 64U &&
             data.at("idempotentReplay") == false &&
             data.at("runtimeChanged") == true &&
             data.at("runtimeReloadRequired") == true &&
             data.at("onlineRolloutPerformed") == false &&
             data.at("activationGeneration") == 8 &&
             data.at("target").at("mapVersionId") == kPublishedId &&
             data.at("previousMapVersionId") == kActiveId &&
             created.body.find("private") == std::string::npos,
         "approved activation command did not bind its exact receipt");

  state.command_replay = true;
  const auto replay = service.handle_request(execute);
  expect(replay.status == 200 && state.command_calls == 2 &&
             response_json(replay).at("data").at("idempotentReplay") == true &&
             response_json(replay).at("data").at("executedAt") ==
                 "2026-08-07T04:05:06.000000Z",
         "approved activation command replay changed its status or receipt");

  const amr::MapActivationHttpService maintenance_only(
      "SITE_DEMO",
      auth_config({{"maintenance-token", {"map.maintenance.operate"}}}),
      operations(state));
  auto forbidden = execute;
  forbidden.headers["Authorization"] = "Bearer maintenance-token";
  expect_error(maintenance_only.handle_request(forbidden), 403,
               "PERMISSION_DENIED",
               "maintenance operate permission executed an activation");

  auto invalid = execute;
  auto invalid_body = body;
  invalid_body["actor"] = "spoof";
  invalid.body = invalid_body.dump();
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "activation command accepted a client actor");
  invalid = execute;
  invalid_body = body;
  invalid_body["expectedPublished"] = nullptr;
  invalid.body = invalid_body.dump();
  state.command_replay = false;
  const auto null_published = service.handle_request(invalid);
  expect(null_published.status == 201 && !state.expected_published,
         "activation command did not preserve an explicit null PUBLISHED CAS");

  const auto expect_command_failure =
      [&](const std::function<void()>& failure, const int status,
          const std::string& code) {
        OperationState failed_state;
        auto failed_operations = operations(failed_state);
        failed_operations.execute_command =
            [failure](
                const std::string&, const std::string&,
                const amr::MapCatalogIdentity&,
                const std::optional<amr::MapActiveCatalogIdentity>&,
                const std::optional<amr::MapCatalogIdentity>&,
                const std::string&, const std::string&, const std::string&,
                const std::string&, const std::string&)
            -> amr::MapActivationCommandResult {
          failure();
          throw std::runtime_error("failure callback unexpectedly returned");
        };
        const amr::MapActivationHttpService failed_service(
            "SITE_DEMO", auth_config(), std::move(failed_operations));
        expect_error(failed_service.handle_request(execute), status, code,
                     "activation command exception mapping changed");
      };
  expect_command_failure(
      [] { throw amr::MapActivationTargetNotFound("missing"); }, 404,
      "MAP_ACTIVATION_TARGET_NOT_FOUND");
  expect_command_failure(
      [] { throw amr::MapActivationCommandConflict("blocked"); }, 409,
      "MAP_ACTIVATION_COMMAND_CONFLICT");
  expect_command_failure(
      [] {
        throw amr::MapActivationPublishedPreconditionFailed("stale");
      },
      412, "MAP_PUBLISHED_PRECONDITION_FAILED");
  expect_command_failure(
      [] { throw amr::MapActivationArtifactIntegrity("corrupt"); }, 500,
      "MAP_ARTIFACT_INTEGRITY_ERROR");
}

void test_runtime_verification_is_strict_replayable_and_permission_isolated() {
  OperationState state;
  state.blockers.observed_at = "2026-08-07T03:04:05.000000Z";
  const auto separated_auth = auth_config({
      {"reader-token", {"map.maintenance.read"}},
      {"maintenance-token", {"map.maintenance.operate"}},
      {"executor-token", {"map.activation.execute"}},
      {"verifier-token", {"map.runtime.verify"}},
  });
  const amr::MapActivationHttpService service(
      "SITE_DEMO", separated_auth, operations(state));
  const std::string path =
      std::string("/api/v1/map-runtime/maintenance-windows/") + kWindowId +
      "/runtime-verifications";
  const Json body{
      {"activationCommandId", kCommandId},
      {"expectedActive",
       {{"mapVersionId", kPublishedId},
        {"sourceSha256", kSourceSha},
        {"manifestSha256", kManifestSha},
        {"activationGeneration", 8}}},
      {"adapterEvidenceReference", "ADAPTER-LOG-42"},
      {"reason", "loaded identity checked"},
  };
  auto verify = command(path, body, "runtime-verification-key");
  verify.headers["Authorization"] = "Bearer verifier-token";

  const auto created = service.handle_request(verify);
  const auto data = response_json(created).at("data");
  const auto expected_request_sha = amr::sha256_hex(
      Json{{"activationCommandId", kCommandId},
           {"actor", "principal-4"},
           {"adapterEvidenceReference", "ADAPTER-LOG-42"},
           {"expectedActive",
            {{"mapVersionId", kPublishedId},
             {"sourceSha256", kSourceSha},
             {"manifestSha256", kManifestSha},
             {"activationGeneration", 8}}},
           {"operation", "VERIFY_RUNTIME"},
           {"reason", "loaded identity checked"},
           {"siteCode", "SITE_DEMO"},
           {"windowId", kWindowId}}
          .dump());
  expect(
      created.status == 201 && state.verify_calls == 1 &&
          state.verification_window_id == kWindowId &&
          state.verification_command_id == kCommandId &&
          state.verification_expected_active.map_version_id == kPublishedId &&
          state.verification_expected_active.activation_generation == 8 &&
          state.actor == "principal-4" &&
          state.reason == "loaded identity checked" &&
          state.adapter_evidence_reference == "ADAPTER-LOG-42" &&
          state.idempotency_key == "runtime-verification-key" &&
          state.request_sha == expected_request_sha,
      "runtime verification did not bind its window, actor, evidence, and hash");
  expect(
      keys(data) ==
              std::set<std::string>({
                  "activationCommandId", "adapterAckCollected",
                  "adapterEvidenceKind", "adapterEvidenceReference",
                  "adapterVerifiedBySystem", "expectedActive",
                  "fresh", "freshnessMaxAgeSeconds", "freshUntil",
                  "idempotentReplay", "manifestPathVerifiedBy",
                  "mapServiceInstanceId", "mapServiceVerifiedBySystem",
                  "observedMapService", "onlineRolloutPerformed", "reason",
                  "runtimeReloadRequired", "siteCode", "verificationId",
                  "verifiedAt", "verifiedBy", "windowId"}) &&
          keys(data.at("expectedActive")) ==
              std::set<std::string>({"activationGeneration",
                                     "manifestSha256", "mapVersionId",
                                     "sourceSha256"}) &&
          keys(data.at("observedMapService")) ==
              std::set<std::string>({"activationGeneration",
                                     "compilerVersion", "manifestSha256",
                                     "mapVersion", "mapVersionId",
                                     "sourceSha256"}) &&
          data.at("verificationId") == kVerificationId &&
          data.at("windowId") == kWindowId &&
          data.at("activationCommandId") == kCommandId &&
          data.at("siteCode") == "SITE_DEMO" &&
          data.at("expectedActive").at("mapVersionId") == kPublishedId &&
          data.at("expectedActive").at("activationGeneration") == 8 &&
          data.at("observedMapService").at("mapVersionId") == kPublishedId &&
          data.at("observedMapService").at("mapVersion") == "1.1.0" &&
          data.at("observedMapService").at("sourceSha256") == kSourceSha &&
          data.at("observedMapService").at("compilerVersion") ==
              amr::kMapCompilerVersion &&
          data.at("observedMapService").at("manifestSha256") ==
              kManifestSha &&
          data.at("observedMapService").at("activationGeneration") == 8 &&
          data.at("mapServiceInstanceId") ==
              "map-service-SITE_DEMO-01" &&
          data.at("verifiedBy") == "principal-4" &&
          data.at("reason") == "loaded identity checked" &&
          data.at("adapterEvidenceReference") == "ADAPTER-LOG-42" &&
          data.at("verifiedAt") == "2026-08-07T05:06:07.000000Z" &&
          data.at("freshnessMaxAgeSeconds") == 300 &&
          data.at("freshUntil") == "2026-08-07T05:11:07.000000Z" &&
          data.at("fresh") == true &&
          data.at("idempotentReplay") == false &&
          data.at("mapServiceVerifiedBySystem") == true &&
          data.at("manifestPathVerifiedBy") ==
              "MAP_SERVICE_DB_BUNDLE_LOAD" &&
          data.at("adapterEvidenceKind") == "EXTERNAL_REFERENCE" &&
          data.at("adapterVerifiedBySystem") == false &&
          data.at("adapterAckCollected") == false &&
          data.at("runtimeReloadRequired") == false &&
          data.at("onlineRolloutPerformed") == false &&
          created.body.find("/private/") == std::string::npos,
      "runtime verification receipt changed shape, literals, or identity");

  state.verification_replay = true;
  const auto replay = service.handle_request(verify);
  const auto replay_data = response_json(replay).at("data");
  expect(replay.status == 200 && state.verify_calls == 2 &&
             replay_data.at("idempotentReplay") == true &&
             replay_data.at("verificationId") == kVerificationId &&
             replay_data.at("verifiedAt") ==
                 "2026-08-07T05:06:07.000000Z",
         "runtime verification durable replay changed status or receipt");
  state.verification_replay = false;

  for (const auto& token : {"reader-token", "maintenance-token",
                            "executor-token"}) {
    auto forbidden = verify;
    forbidden.headers["Authorization"] = std::string("Bearer ") + token;
    expect_error(service.handle_request(forbidden), 403, "PERMISSION_DENIED",
                 std::string("non-verifier principal used runtime verification: ") +
                     token);
  }
  expect_error(service.handle_request(request(
                   "GET", "/api/v1/map-runtime/maintenance",
                   "verifier-token")),
               403, "PERMISSION_DENIED",
               "runtime verify permission implicitly authorized reads");
  auto verifier_close = command(
      std::string("/api/v1/map-runtime/maintenance-windows/") + kWindowId +
          "/close",
      Json{{"reason", "done"},
           {"verificationReference", "RUNBOOK-42"},
           {"runtimeVerificationId", kVerificationId},
           {"expectedActive", nullptr}},
      "verifier-close-key");
  verifier_close.headers["Authorization"] = "Bearer verifier-token";
  expect_error(service.handle_request(verifier_close), 403,
               "PERMISSION_DENIED",
               "runtime verify permission implicitly authorized close");

  auto invalid = verify;
  auto invalid_body = body;
  invalid_body["actor"] = "spoof";
  invalid.body = invalid_body.dump();
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "runtime verification accepted a client actor");
  invalid = verify;
  invalid_body = body;
  invalid_body.erase("adapterEvidenceReference");
  invalid.body = invalid_body.dump();
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "runtime verification accepted a missing evidence reference");
  invalid = verify;
  invalid.body.insert(1U, "\"reason\":\"duplicate\",");
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "runtime verification accepted a duplicate field");
  invalid = verify;
  invalid_body = body;
  invalid_body["activationCommandId"] = "not-a-uuid";
  invalid.body = invalid_body.dump();
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "runtime verification accepted an invalid command UUID");
  invalid = verify;
  invalid_body = body;
  invalid_body["adapterEvidenceReference"] =
      std::string("evidence\0suffix", 15);
  invalid.body = invalid_body.dump();
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "runtime verification accepted control data in evidence");
  invalid = verify;
  invalid.headers.erase("Idempotency-Key");
  expect_error(service.handle_request(invalid), 400,
               "IDEMPOTENCY_KEY_REQUIRED",
               "runtime verification accepted a missing idempotency key");
  invalid = verify;
  invalid.query = "force=true";
  expect_error(service.handle_request(invalid), 400, "VALIDATION_ERROR",
               "runtime verification accepted query parameters");
  invalid = verify;
  invalid.headers["Content-Type"] = "text/plain";
  expect_error(service.handle_request(invalid), 415,
               "UNSUPPORTED_MEDIA_TYPE",
               "runtime verification accepted a non-JSON body");

  OperationState failed_state;
  auto failed_operations = operations(failed_state);
  failed_operations.verify_runtime =
      [](const std::string&, const std::string&,
         const amr::MapActiveCatalogIdentity&, const std::string&,
         const std::string&, const std::string&, const std::string&,
         const std::string&) -> amr::MapRuntimeVerificationResult {
    throw amr::MapRuntimeVerificationProbeFailed(
        amr::MapRuntimeVerificationProbeFailure::ExpectedIdentityMismatch);
  };
  const amr::MapActivationHttpService failed_service(
      "SITE_DEMO", separated_auth, std::move(failed_operations));
  const auto failed = failed_service.handle_request(verify);
  expect_error(failed, 412, "MAP_RUNTIME_VERIFICATION_FAILED",
               "probe failure exception mapping changed");
  expect(response_json(failed).at("error").at("message") ==
             "Configured Map Service runtime verification failed: "
             "EXPECTED_IDENTITY_MISMATCH",
         "probe failure did not expose only its stable safe code");
}

void test_runtime_verification_audit_is_read_only_and_strict() {
  OperationState state;
  auto receipt = runtime_verification_result();
  state.runtime_verifications.push_back(receipt);
  state.verification_by_id = receipt;
  const auto separated_auth = auth_config({
      {"reader-token", {"map.maintenance.read"}},
      {"verifier-token", {"map.runtime.verify"}},
  });
  const amr::MapActivationHttpService service(
      "SITE_DEMO", separated_auth, operations(state));
  const std::string collection =
      "/api/v1/map-runtime/runtime-verifications";
  const std::string detail = collection + "/" + kVerificationId;

  auto list = request("GET", collection, "reader-token");
  const auto listed = service.handle_request(list);
  const auto listed_items = response_json(listed).at("data").at("items");
  expect(listed.status == 200 && state.list_verification_limit == 20U &&
             listed_items.size() == 1U &&
             listed_items.at(0).at("verificationId") == kVerificationId &&
             listed_items.at(0).at("freshnessMaxAgeSeconds") == 300 &&
             listed_items.at(0).at("freshUntil") ==
                 "2026-08-07T05:11:07.000000Z" &&
             listed_items.at(0).at("fresh") == true &&
             !listed_items.at(0).contains("idempotentReplay") &&
             listed.body.find("Idempotency-Key") == std::string::npos &&
             listed.body.find("request_sha") == std::string::npos &&
             listed.body.find("127.0.0.1") == std::string::npos &&
             listed.body.find("/private/") == std::string::npos,
         "runtime verification audit list changed shape or leaked internals");

  list.query = "limit=37";
  expect(service.handle_request(list).status == 200 &&
             state.list_verification_limit == 37U,
         "runtime verification audit list ignored its strict limit");
  for (const auto& invalid_query : {
           "limit=0", "limit=101", "limit=1&limit=2", "cursor=opaque",
       }) {
    list.query = invalid_query;
    expect_error(service.handle_request(list), 400, "VALIDATION_ERROR",
                 "runtime verification audit accepted invalid query");
  }
  list.query.clear();
  list.body = "{}";
  expect_error(service.handle_request(list), 400, "VALIDATION_ERROR",
               "runtime verification audit list accepted a body");

  const auto found = service.handle_request(
      request("GET", detail, "reader-token"));
  const auto found_data = response_json(found).at("data");
  expect(found.status == 200 && state.verification_lookup_id == kVerificationId &&
             found_data.at("verificationId") == kVerificationId &&
             found_data.at("fresh") == true &&
             !found_data.contains("idempotentReplay") &&
             found.body.find("requestSha256") == std::string::npos &&
             found.body.find("token") == std::string::npos &&
             found.body.find("/private/") == std::string::npos,
         "runtime verification audit detail changed shape or leaked internals");

  auto invalid_detail = request(
      "GET", collection + "/not-a-uuid", "reader-token");
  expect_error(service.handle_request(invalid_detail), 400, "VALIDATION_ERROR",
               "runtime verification audit accepted an invalid UUID");
  invalid_detail = request("GET", collection + "/", "reader-token");
  expect_error(service.handle_request(invalid_detail), 400, "VALIDATION_ERROR",
               "runtime verification audit accepted an empty UUID");
  invalid_detail = request("GET", detail, "reader-token");
  invalid_detail.query = "limit=1";
  expect_error(service.handle_request(invalid_detail), 400, "VALIDATION_ERROR",
               "runtime verification detail accepted query data");
  invalid_detail.query.clear();
  invalid_detail.body = "{}";
  expect_error(service.handle_request(invalid_detail), 400, "VALIDATION_ERROR",
               "runtime verification detail accepted a body");

  state.verification_by_id.reset();
  expect_error(service.handle_request(request("GET", detail, "reader-token")),
               404, "MAP_RUNTIME_VERIFICATION_NOT_FOUND",
               "missing or cross-Site runtime verification leaked state");
  expect_error(service.handle_request(request("GET", collection, "")), 401,
               "AUTHENTICATION_REQUIRED",
               "runtime verification audit accepted no token");
  expect_error(
      service.handle_request(request("GET", collection, "verifier-token")),
      403, "PERMISSION_DENIED",
      "runtime verify permission implicitly authorized audit reads");
}

void test_lists_routes_and_stable_repository_errors() {
  OperationState state;
  state.blockers.observed_at = "2026-08-07T03:04:05.000000Z";
  state.events.push_back(amr::MapActivationEventRecord{
      "55555555-6666-4777-8888-999999999999", "SITE_DEMO", "ACTIVATE",
      "MAINTENANCE_WINDOW", kPublishedId, "1.1.0", kActiveId, 8,
      kSourceSha, amr::kMapCompilerVersion, kManifestSha, "cli-operator",
      "approved rollout", "2026-08-07T02:03:04.000000Z"});
  const amr::MapActivationHttpService service(
      "SITE_DEMO", auth_config(), operations(state));

  auto list = request("GET", "/api/v1/map-runtime/maintenance-windows");
  list.query = "limit=37";
  const auto listed = service.handle_request(list);
  expect(listed.status == 200 && state.list_window_limit == 37U &&
             response_json(listed).at("data").at("items").size() == 1U,
         "window list limit or response changed");
  list.query = "limit=1&limit=2";
  expect_error(service.handle_request(list), 400, "VALIDATION_ERROR",
               "duplicate list limit was accepted");
  list.query = "cursor=x";
  expect_error(service.handle_request(list), 400, "VALIDATION_ERROR",
               "unknown list parameter was accepted");

  auto events = request("GET", "/api/v1/map-runtime/activation-events");
  const auto event_response = service.handle_request(events);
  const auto event =
      response_json(event_response).at("data").at("items").at(0);
  expect(event_response.status == 200 && state.list_event_limit == 20U &&
             keys(event) == std::set<std::string>({
                                "activatedBy", "activationEventId", "createdAt",
                                "generation", "mode", "operation",
                                "previousMapVersionId", "reason", "siteCode",
                                "target"}) &&
             event.at("target").at("mapVersionId") == kPublishedId &&
             event_response.body.find("/private/") == std::string::npos,
         "activation event history changed shape or leaked an artifact URI");

  for (const auto& route : {
           "/api/v1/map-runtime/activate",
           "/api/v1/map-runtime/rollback",
           "/api/v1/map-runtime/execute",
       }) {
    expect_error(service.handle_request(request("POST", route)), 404,
                 "NOT_FOUND", std::string("forbidden route exists: ") + route);
  }

  const auto valid_close = command(
      std::string("/api/v1/map-runtime/maintenance-windows/") + kWindowId +
          "/close",
      Json{{"reason", "done"},
           {"verificationReference", "RUNBOOK"},
           {"runtimeVerificationId", kVerificationId},
           {"expectedActive", nullptr}});
  const auto expect_close_failure = [&](const auto& failure,
                                        const int status,
                                        const std::string& code) {
    OperationState failed_state;
    failed_state.blockers.observed_at = state.blockers.observed_at;
    auto failed_operations = operations(failed_state);
    failed_operations.close_window =
        [failure](const std::string&, const std::string&, const std::string&,
                  const std::string&,
                  const std::optional<std::string>&,
                  const std::optional<amr::MapActiveCatalogIdentity>&,
                  const std::string&, const std::string&)
        -> amr::MapMaintenanceWindowResult {
      failure();
      throw std::runtime_error("failure callback unexpectedly returned");
    };
    const amr::MapActivationHttpService failed_service(
        "SITE_DEMO", auth_config(), std::move(failed_operations));
    expect_error(failed_service.handle_request(valid_close), status, code,
                 "repository exception mapping changed for " + code);
  };
  expect_close_failure(
      [] { throw amr::MapMaintenanceWindowNotFound("missing"); }, 404,
      "MAP_MAINTENANCE_WINDOW_NOT_FOUND");
  expect_close_failure(
      [] { throw amr::MapMaintenanceIdempotencyConflict("drift"); }, 409,
      "IDEMPOTENCY_KEY_CONFLICT");
  expect_close_failure(
      [] { throw amr::MapMaintenanceWindowConflict("closed"); }, 409,
      "MAP_MAINTENANCE_WINDOW_CONFLICT");
  expect_close_failure(
      [] { throw amr::MapMaintenanceRuntimePreconditionFailed("stale"); },
      412, "MAP_RUNTIME_PRECONDITION_FAILED");
  expect_close_failure(
      [] { throw amr::MapRuntimeVerificationExpired("expired"); }, 412,
      "MAP_RUNTIME_VERIFICATION_EXPIRED");
}

}  // namespace

int main() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"strict authentication and public health",
       test_strict_authentication_and_public_health},
      {"exact and isolated readiness",
       test_readiness_is_exact_and_artifact_failures_are_isolated},
      {"strict actor-bound window commands",
       test_window_commands_are_strict_and_actor_bound},
      {"strict approved activation command",
       test_approved_activation_command_is_strict_and_replayable},
      {"strict runtime verification",
       test_runtime_verification_is_strict_replayable_and_permission_isolated},
      {"strict runtime verification audit",
       test_runtime_verification_audit_is_read_only_and_strict},
      {"lists, absent execute routes, and repository errors",
       test_lists_routes_and_stable_repository_errors},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_activation_http_service_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map activation HTTP service test failed: " << error.what()
              << '\n';
    return 1;
  }
  std::cout << tests.size() << " map activation HTTP service tests passed\n";
  return 0;
}
