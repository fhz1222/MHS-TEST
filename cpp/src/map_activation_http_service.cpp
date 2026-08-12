#include "amr/map_activation_http_service.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "amr/map_runtime_verification_workflow.hpp"
#include "amr/sha256.hpp"

namespace amr {

namespace {

using Json = nlohmann::json;

constexpr std::size_t kMaxCommandBodyBytes = 16U * 1024U;
constexpr std::size_t kDefaultListLimit = 20U;
constexpr std::size_t kMaxListLimit = 100U;
constexpr const char* kMaintenancePath =
    "/api/v1/map-runtime/maintenance";
constexpr const char* kWindowsPath =
    "/api/v1/map-runtime/maintenance-windows";
constexpr const char* kEventsPath =
    "/api/v1/map-runtime/activation-events";
constexpr const char* kRuntimeVerificationsPath =
    "/api/v1/map-runtime/runtime-verifications";

HttpResponse json_response(const int status, const Json& body) {
  return HttpResponse{status, "application/json", body.dump()};
}

Json success_envelope(Json data) {
  return Json{{"success", true},
              {"data", std::move(data)},
              {"error", nullptr},
              {"requestId", "req_map_activation_cpp"}};
}

Json error_envelope(const std::string& code, const std::string& message) {
  return Json{{"success", false},
              {"data", nullptr},
              {"error", {{"code", code}, {"message", message}}},
              {"requestId", "req_map_activation_cpp"}};
}

std::string lowercase_ascii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](const char ch) {
    return static_cast<char>(
        std::tolower(static_cast<unsigned char>(ch)));
  });
  return value;
}

std::string trim_ascii_whitespace(const std::string& value) {
  const auto first = std::find_if_not(value.begin(), value.end(), [](char ch) {
    return std::isspace(static_cast<unsigned char>(ch));
  });
  const auto last = std::find_if_not(value.rbegin(), value.rend(), [](char ch) {
                      return std::isspace(static_cast<unsigned char>(ch));
                    }).base();
  if (first >= last) {
    return {};
  }
  return std::string(first, last);
}

std::optional<std::string> header_value(
    const std::map<std::string, std::string>& headers,
    const std::string& expected_name) {
  std::optional<std::string> result;
  for (const auto& [name, value] : headers) {
    if (lowercase_ascii(name) != expected_name) {
      continue;
    }
    if (result) {
      return std::nullopt;
    }
    result = value;
  }
  return result;
}

bool accepts_json_content_type(
    const std::map<std::string, std::string>& headers) {
  const auto content_type = header_value(headers, "content-type");
  if (!content_type) {
    return false;
  }
  const auto separator = content_type->find(';');
  if (lowercase_ascii(trim_ascii_whitespace(
          content_type->substr(0, separator))) != "application/json") {
    return false;
  }
  if (separator == std::string::npos) {
    return true;
  }
  const auto parameter = trim_ascii_whitespace(
      content_type->substr(separator + 1U));
  const auto equal = parameter.find('=');
  if (equal == std::string::npos ||
      lowercase_ascii(trim_ascii_whitespace(parameter.substr(0, equal))) !=
          "charset") {
    return false;
  }
  auto charset = lowercase_ascii(
      trim_ascii_whitespace(parameter.substr(equal + 1U)));
  if (charset.size() >= 2U && charset.front() == '"' &&
      charset.back() == '"') {
    charset = charset.substr(1U, charset.size() - 2U);
  }
  return charset == "utf-8";
}

bool lowercase_sha256(const std::string& value) {
  return value.size() == 64U &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           return (character >= '0' && character <= '9') ||
                  (character >= 'a' && character <= 'f');
         });
}

bool uuid_text(const std::string& value) {
  if (value.size() != 36U || value[8] != '-' || value[13] != '-' ||
      value[18] != '-' || value[23] != '-') {
    return false;
  }
  for (std::size_t index = 0U; index < value.size(); ++index) {
    if (index == 8U || index == 13U || index == 18U || index == 23U) {
      continue;
    }
    const auto character = value[index];
    if (!((character >= '0' && character <= '9') ||
          (character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool constant_time_equal(const std::string& left,
                         const std::string& right) {
  if (left.size() != right.size()) {
    return false;
  }
  unsigned char difference = 0U;
  for (std::size_t index = 0U; index < left.size(); ++index) {
    difference |= static_cast<unsigned char>(left[index]) ^
                  static_cast<unsigned char>(right[index]);
  }
  return difference == 0U;
}

Json parse_strict_json(const std::string& payload,
                       const std::string& label) {
  bool duplicate_key = false;
  std::vector<std::set<std::string>> object_keys;
  try {
    auto parsed = Json::parse(
        payload,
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
      throw std::invalid_argument(label +
                                  " contains duplicate JSON keys");
    }
    return parsed;
  } catch (const nlohmann::json::exception&) {
    throw std::invalid_argument(label + " is not valid JSON");
  }
}

void require_exact_object_shape(const Json& value,
                                const std::set<std::string>& expected,
                                const std::string& path) {
  if (!value.is_object()) {
    throw std::invalid_argument(path + " must be an object");
  }
  std::set<std::string> actual;
  for (const auto& item : value.items()) {
    actual.insert(item.key());
  }
  if (actual != expected) {
    throw std::invalid_argument(path +
                                " has missing or unknown fields");
  }
}

std::string required_string(const Json& value, const std::string& field,
                            const std::size_t maximum,
                            const std::string& path) {
  if (!value.at(field).is_string()) {
    throw std::invalid_argument(path + "/" + field + " must be a string");
  }
  const auto result = value.at(field).get<std::string>();
  if (result.empty() || result.size() > maximum ||
      trim_ascii_whitespace(result).empty()) {
    throw std::invalid_argument(path + "/" + field +
                                " has an invalid length or is blank");
  }
  if (std::any_of(result.begin(), result.end(), [](const char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte < 0x20U || byte == 0x7fU;
      })) {
    throw std::invalid_argument(path + "/" + field +
                                " contains a control character");
  }
  return result;
}

std::string required_sha256(const Json& value, const std::string& field,
                            const std::string& path) {
  const auto result = required_string(value, field, 64U, path);
  if (!lowercase_sha256(result)) {
    throw std::invalid_argument(path + "/" + field +
                                " must be a lowercase SHA-256");
  }
  return result;
}

MapActiveCatalogIdentity parse_active_identity(const Json& value,
                                               const std::string& path) {
  require_exact_object_shape(
      value,
      {"mapVersionId", "sourceSha256", "manifestSha256",
       "activationGeneration"},
      path);
  const auto map_version_id =
      required_string(value, "mapVersionId", 36U, path);
  if (!uuid_text(map_version_id)) {
    throw std::invalid_argument(path + "/mapVersionId must be a UUID");
  }
  if (!value.at("activationGeneration").is_number_integer() &&
      !value.at("activationGeneration").is_number_unsigned()) {
    throw std::invalid_argument(
        path + "/activationGeneration must be a positive integer");
  }
  std::int64_t generation{};
  try {
    generation = value.at("activationGeneration").get<std::int64_t>();
  } catch (const nlohmann::json::exception&) {
    throw std::invalid_argument(
        path + "/activationGeneration must be a positive integer");
  }
  if (generation <= 0) {
    throw std::invalid_argument(
        path + "/activationGeneration must be a positive integer");
  }
  MapActiveCatalogIdentity result;
  result.map_version_id = map_version_id;
  result.source_sha256 = required_sha256(value, "sourceSha256", path);
  result.manifest_sha256 = required_sha256(value, "manifestSha256", path);
  result.activation_generation = generation;
  return result;
}

MapCatalogIdentity parse_catalog_identity(const Json& value,
                                          const std::string& path) {
  require_exact_object_shape(
      value, {"mapVersionId", "sourceSha256", "manifestSha256"}, path);
  const auto map_version_id =
      required_string(value, "mapVersionId", 36U, path);
  if (!uuid_text(map_version_id)) {
    throw std::invalid_argument(path + "/mapVersionId must be a UUID");
  }
  MapCatalogIdentity result;
  result.map_version_id = map_version_id;
  result.source_sha256 = required_sha256(value, "sourceSha256", path);
  result.manifest_sha256 = required_sha256(value, "manifestSha256", path);
  return result;
}

struct OpenRequest {
  std::string reason;
  std::string change_reference;
};

OpenRequest parse_open_request(const std::string& payload) {
  const auto root = parse_strict_json(payload, "maintenance open body");
  require_exact_object_shape(root, {"reason", "changeReference"}, "/");
  return {required_string(root, "reason", 1024U, ""),
          required_string(root, "changeReference", 256U, "")};
}

struct CloseRequest {
  std::string reason;
  std::string verification_reference;
  std::optional<std::string> runtime_verification_id;
  std::optional<MapActiveCatalogIdentity> expected_active;
};

CloseRequest parse_close_request(const std::string& payload) {
  const auto root = parse_strict_json(payload, "maintenance close body");
  require_exact_object_shape(
      root,
      {"reason", "verificationReference", "runtimeVerificationId",
       "expectedActive"},
      "/");
  CloseRequest result;
  result.reason = required_string(root, "reason", 1024U, "");
  result.verification_reference =
      required_string(root, "verificationReference", 256U, "");
  if (!root.at("runtimeVerificationId").is_null()) {
    const auto verification_id =
        required_string(root, "runtimeVerificationId", 36U, "");
    if (!uuid_text(verification_id)) {
      throw std::invalid_argument(
          "/runtimeVerificationId must be a UUID or null");
    }
    result.runtime_verification_id = verification_id;
  }
  if (!root.at("expectedActive").is_null()) {
    result.expected_active =
        parse_active_identity(root.at("expectedActive"), "/expectedActive");
  }
  return result;
}

struct RuntimeVerificationRequest {
  std::string activation_command_id;
  MapActiveCatalogIdentity expected_active;
  std::string adapter_evidence_reference;
  std::string reason;
};

RuntimeVerificationRequest parse_runtime_verification_request(
    const std::string& payload) {
  const auto root =
      parse_strict_json(payload, "map runtime verification body");
  require_exact_object_shape(
      root,
      {"activationCommandId", "expectedActive",
       "adapterEvidenceReference", "reason"},
      "/");
  RuntimeVerificationRequest result;
  result.activation_command_id =
      required_string(root, "activationCommandId", 36U, "");
  if (!uuid_text(result.activation_command_id)) {
    throw std::invalid_argument("/activationCommandId must be a UUID");
  }
  result.expected_active =
      parse_active_identity(root.at("expectedActive"), "/expectedActive");
  result.adapter_evidence_reference =
      required_string(root, "adapterEvidenceReference", 256U, "");
  result.reason = required_string(root, "reason", 1024U, "");
  return result;
}

struct ActivationCommandRequest {
  std::string operation;
  MapCatalogIdentity target;
  std::optional<MapActiveCatalogIdentity> expected_active;
  std::optional<MapCatalogIdentity> expected_published;
  std::string approval_reference;
  std::string reason;
};

ActivationCommandRequest parse_activation_command_request(
    const std::string& payload) {
  const auto root =
      parse_strict_json(payload, "map activation command body");
  require_exact_object_shape(
      root,
      {"operation", "target", "expectedActive", "expectedPublished",
       "approvalReference", "reason"},
      "/");
  ActivationCommandRequest result;
  result.operation = required_string(root, "operation", 8U, "");
  if (result.operation != "ACTIVATE" && result.operation != "ROLLBACK") {
    throw std::invalid_argument(
        "/operation must be ACTIVATE or ROLLBACK");
  }
  result.target = parse_catalog_identity(root.at("target"), "/target");
  if (!root.at("expectedActive").is_null()) {
    result.expected_active = parse_active_identity(
        root.at("expectedActive"), "/expectedActive");
  }
  if (!root.at("expectedPublished").is_null()) {
    result.expected_published = parse_catalog_identity(
        root.at("expectedPublished"), "/expectedPublished");
  }
  result.approval_reference =
      required_string(root, "approvalReference", 256U, "");
  result.reason = required_string(root, "reason", 1024U, "");
  return result;
}

std::string required_idempotency_key(const HttpRequest& request) {
  const auto key = header_value(request.headers, "idempotency-key");
  if (!key || key->empty() || key->size() > 128U ||
      !std::all_of(key->begin(), key->end(), [](const char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte >= 0x21U && byte <= 0x7eU;
      })) {
    throw std::invalid_argument("Idempotency-Key is required");
  }
  return *key;
}

std::size_t parse_limit(const std::string& query) {
  if (query.empty()) {
    return kDefaultListLimit;
  }
  if (query.find('&') != std::string::npos ||
      query.rfind("limit=", 0U) != 0U) {
    throw std::invalid_argument(
        "query must contain only one limit parameter");
  }
  const auto text = query.substr(6U);
  if (text.empty() ||
      !std::all_of(text.begin(), text.end(), [](const char ch) {
        return ch >= '0' && ch <= '9';
      })) {
    throw std::invalid_argument("limit must be an integer from 1 to 100");
  }
  try {
    std::size_t consumed = 0U;
    const auto parsed = std::stoull(text, &consumed);
    if (consumed != text.size() || parsed == 0U ||
        parsed > kMaxListLimit) {
      throw std::invalid_argument(
          "limit must be an integer from 1 to 100");
    }
    return static_cast<std::size_t>(parsed);
  } catch (const std::out_of_range&) {
    throw std::invalid_argument(
        "limit must be an integer from 1 to 100");
  }
}

std::optional<std::string> close_window_id(const std::string& path) {
  const std::string prefix = std::string(kWindowsPath) + "/";
  const std::string suffix = "/close";
  if (path.rfind(prefix, 0U) != 0U ||
      path.size() <= prefix.size() + suffix.size() ||
      path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0) {
    return std::nullopt;
  }
  const auto identifier = path.substr(
      prefix.size(), path.size() - prefix.size() - suffix.size());
  if (!uuid_text(identifier)) {
    return std::nullopt;
  }
  return identifier;
}

std::optional<std::string> activation_command_window_id(
    const std::string& path) {
  const std::string prefix = std::string(kWindowsPath) + "/";
  const std::string suffix = "/activation-commands";
  if (path.rfind(prefix, 0U) != 0U ||
      path.size() <= prefix.size() + suffix.size() ||
      path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0) {
    return std::nullopt;
  }
  const auto identifier = path.substr(
      prefix.size(), path.size() - prefix.size() - suffix.size());
  if (!uuid_text(identifier)) {
    return std::nullopt;
  }
  return identifier;
}

std::optional<std::string> runtime_verification_window_id(
    const std::string& path) {
  const std::string prefix = std::string(kWindowsPath) + "/";
  const std::string suffix = "/runtime-verifications";
  if (path.rfind(prefix, 0U) != 0U ||
      path.size() <= prefix.size() + suffix.size() ||
      path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0) {
    return std::nullopt;
  }
  const auto identifier = path.substr(
      prefix.size(), path.size() - prefix.size() - suffix.size());
  if (!uuid_text(identifier)) {
    return std::nullopt;
  }
  return identifier;
}

bool runtime_verification_item_candidate(const std::string& path) {
  const std::string prefix = std::string(kRuntimeVerificationsPath) + "/";
  return path.rfind(prefix, 0U) == 0U;
}

std::string runtime_verification_id(const std::string& path) {
  const std::string prefix = std::string(kRuntimeVerificationsPath) + "/";
  if (path.rfind(prefix, 0U) != 0U || path.size() <= prefix.size()) {
    throw std::invalid_argument(
        "runtime verification detail path requires a verificationId");
  }
  const auto identifier = path.substr(prefix.size());
  if (!uuid_text(identifier)) {
    throw std::invalid_argument(
        "verificationId path parameter must be a UUID");
  }
  return identifier;
}

Json map_identity_json(const MapVersionMetadata& metadata) {
  return Json{{"mapVersionId", metadata.map_version_id},
              {"siteCode", metadata.site_code},
              {"mapVersion", metadata.version},
              {"mapName", metadata.name},
              {"status", metadata.status},
              {"sourceSha256", metadata.source_sha256},
              {"compilerVersion", metadata.compiler_version},
              {"manifestSha256", metadata.manifest_sha256}};
}

Json active_identity_json(const MapRuntimeState& runtime) {
  auto result = map_identity_json(runtime.active);
  result["activationGeneration"] = runtime.generation;
  return result;
}

Json window_json(const MapMaintenanceWindow& window) {
  Json result{{"windowId", window.window_id},
              {"siteCode", window.site_code},
              {"status", window.status},
              {"openedBy", window.opened_by},
              {"openReason", window.open_reason},
              {"changeReference", window.change_reference},
              {"openedAt", window.opened_at}};
  result["closedBy"] =
      window.closed_by.empty() ? Json(nullptr) : Json(window.closed_by);
  result["closeReason"] =
      window.close_reason.empty() ? Json(nullptr) : Json(window.close_reason);
  result["verificationReference"] =
      window.verification_reference.empty()
          ? Json(nullptr)
          : Json(window.verification_reference);
  result["runtimeVerificationId"] =
      window.runtime_verification_id.empty()
          ? Json(nullptr)
          : Json(window.runtime_verification_id);
  result["closedAt"] =
      window.closed_at.empty() ? Json(nullptr) : Json(window.closed_at);
  return result;
}

Json window_result_json(const MapMaintenanceWindowResult& result) {
  return Json{{"window", window_json(result.window)},
              {"idempotentReplay", result.idempotent_replay},
              {"admissionPaused", result.admission_paused}};
}

Json event_json(const MapActivationEventRecord& event) {
  return Json{
      {"activationEventId", event.activation_event_id},
      {"siteCode", event.site_code},
      {"operation", event.operation},
      {"mode", event.mode},
      {"target",
       {{"mapVersionId", event.target_map_version_id},
        {"mapVersion", event.target_map_version},
        {"sourceSha256", event.source_sha256},
        {"compilerVersion", event.compiler_version},
        {"manifestSha256", event.manifest_sha256}}},
      {"previousMapVersionId",
       event.previous_map_version_id.empty()
           ? Json(nullptr)
           : Json(event.previous_map_version_id)},
      {"generation", event.generation},
      {"activatedBy", event.activated_by},
      {"reason", event.reason.empty() ? Json(nullptr) : Json(event.reason)},
      {"createdAt", event.created_at}};
}

Json active_confirmation_json(
    const std::optional<MapActiveCatalogIdentity>& active) {
  if (!active) {
    return nullptr;
  }
  return Json{{"mapVersionId", active->map_version_id},
              {"sourceSha256", active->source_sha256},
              {"manifestSha256", active->manifest_sha256},
              {"activationGeneration", active->activation_generation}};
}

Json catalog_confirmation_json(
    const std::optional<MapCatalogIdentity>& identity) {
  if (!identity) {
    return nullptr;
  }
  return Json{{"mapVersionId", identity->map_version_id},
              {"sourceSha256", identity->source_sha256},
              {"manifestSha256", identity->manifest_sha256}};
}

Json catalog_identity_json(const MapCatalogIdentity& identity) {
  return Json{{"mapVersionId", identity.map_version_id},
              {"sourceSha256", identity.source_sha256},
              {"manifestSha256", identity.manifest_sha256}};
}

Json activation_command_result_json(
    const MapActivationCommandResult& result) {
  return Json{
      {"commandId", result.command_id},
      {"windowId", result.window_id},
      {"siteCode", result.site_code},
      {"operation", result.operation},
      {"target", catalog_identity_json(result.target)},
      {"previousMapVersionId",
       result.previous_map_version_id.empty()
           ? Json(nullptr)
           : Json(result.previous_map_version_id)},
      {"activationEventId", result.activation_event_id},
      {"activationGeneration", result.activation_generation},
      {"executedBy", result.executed_by},
      {"reason", result.reason},
      {"approvalReference", result.approval_reference},
      {"executedAt", result.executed_at},
      {"idempotentReplay", result.idempotent_replay},
      {"runtimeChanged", result.runtime_changed},
      {"runtimeReloadRequired", true},
      {"onlineRolloutPerformed", false},
  };
}

Json observed_runtime_identity_json(
    const MapRuntimeObservedIdentity& observed) {
  return Json{{"mapVersionId", observed.map_version_id},
              {"mapVersion", observed.version},
              {"sourceSha256", observed.source_sha256},
              {"compilerVersion", observed.compiler_version},
              {"manifestSha256", observed.manifest_sha256},
              {"activationGeneration", observed.activation_generation}};
}

Json runtime_verification_result_json(
    const MapRuntimeVerificationResult& result,
    const bool include_idempotent_replay = true) {
  Json receipt{
      {"verificationId", result.verification_id},
      {"windowId", result.window_id},
      {"activationCommandId", result.activation_command_id},
      {"siteCode", result.site_code},
      {"expectedActive", active_confirmation_json(result.expected_active)},
      {"observedMapService", observed_runtime_identity_json(result.observed)},
      {"mapServiceInstanceId", result.map_service_instance_id},
      {"verifiedBy", result.verified_by},
      {"reason", result.reason},
      {"adapterEvidenceReference", result.adapter_evidence_reference},
      {"verifiedAt", result.verified_at},
      {"freshnessMaxAgeSeconds", result.freshness_max_age_seconds},
      {"freshUntil", result.fresh_until},
      {"fresh", result.fresh},
      {"mapServiceVerifiedBySystem", true},
      {"manifestPathVerifiedBy", "MAP_SERVICE_DB_BUNDLE_LOAD"},
      {"adapterEvidenceKind", "EXTERNAL_REFERENCE"},
      {"adapterVerifiedBySystem", false},
      {"adapterAckCollected", false},
      {"runtimeReloadRequired", false},
      {"onlineRolloutPerformed", false},
  };
  if (include_idempotent_replay) {
    receipt["idempotentReplay"] = result.idempotent_replay;
  }
  return receipt;
}

bool same_runtime_target(const MapRuntimeState& runtime,
                         const MapVersionMetadata& target) {
  return runtime.active.map_version_id == target.map_version_id &&
         runtime.active.source_sha256 == target.source_sha256 &&
         runtime.active.manifest_sha256 == target.manifest_sha256;
}

Json action_json(const std::optional<MapVersionMetadata>& target,
                 const bool artifact_ready,
                 const std::vector<std::string>& reasons) {
  return Json{{"target", target ? map_identity_json(*target) : Json(nullptr)},
              {"artifactReady", artifact_ready},
              {"eligible", reasons.empty()},
              {"reasons", reasons}};
}

bool known_path(const std::string& path) {
  return path == kMaintenancePath || path == kWindowsPath ||
         path == kEventsPath || path == kRuntimeVerificationsPath ||
         runtime_verification_item_candidate(path) ||
         close_window_id(path).has_value() ||
         activation_command_window_id(path).has_value() ||
         runtime_verification_window_id(path).has_value();
}

}  // namespace

MapActivationHttpService::MapActivationHttpService(
    std::string configured_site_code, std::string auth_config_json,
    MapActivationOperations operations)
    : configured_site_code_(std::move(configured_site_code)),
      operations_(std::move(operations)) {
  if (configured_site_code_.empty()) {
    throw std::invalid_argument(
        "map activation service requires a configured Site code");
  }
  if (!operations_.find_open_window || !operations_.list_windows ||
      !operations_.open_window || !operations_.close_window ||
      !operations_.find_active || !operations_.find_current_published ||
      !operations_.find_blockers || !operations_.list_activation_events ||
      !operations_.verify_artifact || !operations_.execute_command ||
      !operations_.find_current_activation_command ||
      !operations_.find_latest_activation_command ||
      !operations_.find_current_runtime_verification ||
      !operations_.list_runtime_verifications ||
      !operations_.find_runtime_verification_by_id ||
      !operations_.verify_runtime) {
    throw std::invalid_argument(
        "map activation service requires all operations");
  }

  const auto root =
      parse_strict_json(auth_config_json, "map activation auth config");
  require_exact_object_shape(root, {"principals"}, "/");
  if (!root.at("principals").is_array() ||
      root.at("principals").empty() ||
      root.at("principals").size() > 256U) {
    throw std::invalid_argument(
        "/principals must contain between 1 and 256 principals");
  }
  std::set<std::string> subjects;
  std::set<std::string> token_digests;
  for (const auto& configured : root.at("principals")) {
    require_exact_object_shape(
        configured, {"subject", "tokenSha256", "permissions"},
        "/principals/*");
    Principal principal;
    principal.subject =
        required_string(configured, "subject", 256U, "/principals/*");
    principal.token_sha256 =
        required_sha256(configured, "tokenSha256", "/principals/*");
    if (!configured.at("permissions").is_array() ||
        configured.at("permissions").empty()) {
      throw std::invalid_argument(
          "/principals/*/permissions must be a non-empty array");
    }
    std::set<std::string> permissions;
    for (const auto& value : configured.at("permissions")) {
      if (!value.is_string() ||
          !permissions.insert(value.get<std::string>()).second) {
        throw std::invalid_argument(
            "/principals/*/permissions must contain unique strings");
      }
    }
    for (const auto& permission : permissions) {
      if (permission == "map.maintenance.read") {
        principal.can_read = true;
      } else if (permission == "map.maintenance.operate") {
        principal.can_operate = true;
      } else if (permission == "map.activation.execute") {
        principal.can_execute = true;
      } else if (permission == "map.runtime.verify") {
        principal.can_verify = true;
      } else {
        throw std::invalid_argument(
            "/principals/*/permissions contains an unknown permission");
      }
    }
    if (!subjects.insert(principal.subject).second ||
        !token_digests.insert(principal.token_sha256).second) {
      throw std::invalid_argument(
          "map activation auth principals must have unique subjects and tokens");
    }
    principals_.push_back(std::move(principal));
  }
}

std::optional<MapActivationHttpService::Principal>
MapActivationHttpService::authenticate(const HttpRequest& request) const {
  const auto authorization = header_value(request.headers, "authorization");
  constexpr const char* kBearerPrefix = "Bearer ";
  if (!authorization || authorization->rfind(kBearerPrefix, 0U) != 0U) {
    return std::nullopt;
  }
  const auto token = authorization->substr(std::char_traits<char>::length(
      kBearerPrefix));
  if (token.empty() ||
      !std::all_of(token.begin(), token.end(), [](const char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte >= 0x21U && byte <= 0x7eU;
      })) {
    return std::nullopt;
  }
  const auto digest = sha256_hex(token);
  const auto found = std::find_if(
      principals_.begin(), principals_.end(), [&](const auto& principal) {
        return constant_time_equal(principal.token_sha256, digest);
      });
  if (found == principals_.end()) {
    return std::nullopt;
  }
  return *found;
}

HttpResponse MapActivationHttpService::handle_request(
    const HttpRequest& request) const {
  if (request.path == "/healthz") {
    if (request.method != "GET") {
      return json_response(
          405, error_envelope("METHOD_NOT_ALLOWED",
                              "healthz requires GET"));
    }
    if (!request.query.empty() || !request.body.empty()) {
      return json_response(
          400, error_envelope("VALIDATION_ERROR",
                              "healthz does not accept query or body data"));
    }
    return json_response(
        200, success_envelope(Json{{"service", "map-activation-service"},
                                   {"health", "ok"}}));
  }

  const auto principal = authenticate(request);
  if (!principal) {
    return json_response(
        401,
        error_envelope("AUTHENTICATION_REQUIRED",
                       "A valid Bearer token is required"));
  }
  const bool activation_command_path =
      activation_command_window_id(request.path).has_value();
  const bool runtime_verification_path =
      runtime_verification_window_id(request.path).has_value();
  if ((request.method == "GET" && !principal->can_read) ||
      (request.method == "POST" && activation_command_path &&
       !principal->can_execute) ||
      (request.method == "POST" && runtime_verification_path &&
       !principal->can_verify) ||
      (request.method == "POST" && !activation_command_path &&
       !runtime_verification_path &&
       !principal->can_operate)) {
    return json_response(
        403,
        error_envelope("PERMISSION_DENIED",
                       "The authenticated principal lacks permission"));
  }

  if (known_path(request.path) && request.method != "GET" &&
      request.method != "POST") {
    return json_response(
        405, error_envelope("METHOD_NOT_ALLOWED",
                            "Map maintenance APIs require GET or POST"));
  }

  try {
    if (request.method == "GET" && request.path == kMaintenancePath) {
      if (!request.query.empty() || !request.body.empty()) {
        throw std::invalid_argument(
            "maintenance readiness does not accept query or body data");
      }
      const auto window = operations_.find_open_window();
      const auto runtime = operations_.find_active();
      const auto published = operations_.find_current_published();
      const auto blockers = operations_.find_blockers();
      std::optional<MapActivationCommandResult> current_command;
      std::optional<MapRuntimeVerificationResult> current_verification;
      if (window) {
        current_command =
            operations_.find_latest_activation_command(window->window_id);
        if (current_command) {
          current_verification =
              operations_.find_current_runtime_verification();
        }
      }
      const bool verification_required = current_command.has_value();
      const bool matching_verification =
          current_command && current_verification &&
          current_verification->window_id == window->window_id &&
          current_verification->activation_command_id ==
              current_command->command_id &&
          current_verification->expected_active.map_version_id ==
              current_command->target.map_version_id &&
          current_verification->expected_active.source_sha256 ==
              current_command->target.source_sha256 &&
          current_verification->expected_active.manifest_sha256 ==
              current_command->target.manifest_sha256 &&
          current_verification->expected_active.activation_generation ==
              current_command->activation_generation;
      const bool verification_satisfied =
          matching_verification && current_verification->fresh;
      const std::string verification_status =
          !verification_required
              ? "NOT_REQUIRED"
              : !matching_verification
                    ? "RELOAD_REQUIRED"
                    : verification_satisfied ? "FRESH" : "EXPIRED";

      bool activate_artifact_ready = false;
      bool activate_artifact_integrity_failed = false;
      if (published) {
        try {
          operations_.verify_artifact(*published);
          activate_artifact_ready = true;
        } catch (const MapActivationArtifactIntegrity&) {
          activate_artifact_integrity_failed = true;
        }
      }
      std::optional<MapVersionMetadata> rollback_target;
      bool rollback_artifact_ready = false;
      bool rollback_artifact_integrity_failed = false;
      if (runtime && runtime->previous) {
        rollback_target = runtime->previous;
        try {
          operations_.verify_artifact(*rollback_target);
          rollback_artifact_ready = true;
        } catch (const MapActivationArtifactIntegrity&) {
          rollback_artifact_integrity_failed = true;
        }
      }

      std::vector<std::string> activate_reasons;
      std::vector<std::string> rollback_reasons;
      if (!window) {
        activate_reasons.push_back("MAINTENANCE_WINDOW_NOT_OPEN");
        rollback_reasons.push_back("MAINTENANCE_WINDOW_NOT_OPEN");
      }
      if (!blockers.clear()) {
        activate_reasons.push_back("MAINTENANCE_BLOCKERS_PRESENT");
        rollback_reasons.push_back("MAINTENANCE_BLOCKERS_PRESENT");
      }
      if (!published) {
        activate_reasons.push_back("NO_PUBLISHED_TARGET");
      } else if (runtime && same_runtime_target(*runtime, *published)) {
        activate_reasons.push_back("TARGET_ALREADY_ACTIVE");
      }
      if (activate_artifact_integrity_failed) {
        activate_reasons.push_back("ARTIFACT_INTEGRITY_FAILED");
      }
      if (!rollback_target) {
        rollback_reasons.push_back("NO_ROLLBACK_TARGET");
      } else if (rollback_target->status != "ARCHIVED") {
        rollback_reasons.push_back("ROLLBACK_TARGET_NOT_ARCHIVED");
      }
      if (rollback_artifact_integrity_failed) {
        rollback_reasons.push_back("ARTIFACT_INTEGRITY_FAILED");
      }

      Json blocker_json{
          {"nonTerminalOrders", blockers.non_terminal_orders},
          {"pendingOutbox", blockers.pending_outbox},
          {"inFlightOutbox", blockers.in_flight_outbox},
          {"failedOutbox", blockers.failed_outbox},
          {"startingSimulations", blockers.starting_simulations},
          {"runningSimulations", blockers.running_simulations},
          {"clear", blockers.clear()},
      };
      Json data{
          {"siteCode", configured_site_code_},
          {"principal", principal->subject},
          {"window", window ? window_json(*window) : Json(nullptr)},
          {"active", runtime ? active_identity_json(*runtime) : Json(nullptr)},
          {"previous",
           runtime && runtime->previous
               ? map_identity_json(*runtime->previous)
               : Json(nullptr)},
          {"currentPublished",
           published ? map_identity_json(*published) : Json(nullptr)},
          {"blockers", std::move(blocker_json)},
          {"actions",
           {{"activate",
            action_json(published, activate_artifact_ready,
                         activate_reasons)},
            {"rollback",
             action_json(rollback_target, rollback_artifact_ready,
                         rollback_reasons)}}},
          {"runtimeVerification",
           {{"required", verification_required},
            {"satisfied", verification_satisfied},
            {"status", verification_status},
            {"verificationId",
             matching_verification
                 ? Json(current_verification->verification_id)
                 : Json(nullptr)},
            {"activationCommandId",
             current_command ? Json(current_command->command_id)
                             : Json(nullptr)},
            {"mapServiceEvidence",
             matching_verification ? Json("LIVE_PROBE") : Json(nullptr)},
            {"adapterEvidence",
             matching_verification ? Json("EXTERNAL_REFERENCE")
                                   : Json(nullptr)},
            {"adapterAckCollected", false},
            {"verifiedAt",
             matching_verification ? Json(current_verification->verified_at)
                                   : Json(nullptr)},
            {"freshnessMaxAgeSeconds",
             matching_verification
                 ? Json(current_verification->freshness_max_age_seconds)
                 : Json(nullptr)},
            {"freshUntil",
             matching_verification ? Json(current_verification->fresh_until)
                                   : Json(nullptr)},
            {"fresh", verification_satisfied}}},
          {"observedAt", blockers.observed_at},
          {"runtimeReloadRequired",
           verification_status == "RELOAD_REQUIRED"},
          {"runtimeReverificationRequired",
           verification_status == "EXPIRED"},
          {"onlineRolloutPerformed", false},
      };
      return json_response(200, success_envelope(std::move(data)));
    }

    if (request.method == "GET" && request.path == kWindowsPath) {
      if (!request.body.empty()) {
        throw std::invalid_argument(
            "maintenance window list does not accept a body");
      }
      Json items = Json::array();
      for (const auto& window : operations_.list_windows(
               parse_limit(request.query))) {
        items.push_back(window_json(window));
      }
      return json_response(
          200, success_envelope(Json{{"items", std::move(items)}}));
    }

    if (request.method == "POST" && request.path == kWindowsPath) {
      if (!request.query.empty()) {
        throw std::invalid_argument(
            "maintenance window open does not accept query parameters");
      }
      if (request.body.size() > kMaxCommandBodyBytes) {
        return json_response(
            413, error_envelope("PAYLOAD_TOO_LARGE",
                                "Maintenance command body exceeds 16 KiB"));
      }
      if (!accepts_json_content_type(request.headers)) {
        return json_response(
            415, error_envelope("UNSUPPORTED_MEDIA_TYPE",
                                "Maintenance commands require application/json"));
      }
      const auto key = required_idempotency_key(request);
      const auto body = parse_open_request(request.body);
      const auto request_sha = sha256_hex(
          Json{{"actor", principal->subject},
               {"changeReference", body.change_reference},
               {"operation", "OPEN"},
               {"reason", body.reason},
               {"siteCode", configured_site_code_}}
              .dump());
      const auto result = operations_.open_window(
          principal->subject, body.reason, body.change_reference, key,
          request_sha);
      return json_response(result.idempotent_replay ? 200 : 201,
                           success_envelope(window_result_json(result)));
    }

    if (request.method == "POST") {
      const auto window_id = activation_command_window_id(request.path);
      if (window_id) {
        if (!request.query.empty()) {
          throw std::invalid_argument(
              "map activation command does not accept query parameters");
        }
        if (request.body.size() > kMaxCommandBodyBytes) {
          return json_response(
              413,
              error_envelope("PAYLOAD_TOO_LARGE",
                             "Map activation command body exceeds 16 KiB"));
        }
        if (!accepts_json_content_type(request.headers)) {
          return json_response(
              415,
              error_envelope(
                  "UNSUPPORTED_MEDIA_TYPE",
                  "Map activation commands require application/json"));
        }
        const auto key = required_idempotency_key(request);
        const auto body = parse_activation_command_request(request.body);
        const auto request_sha = sha256_hex(
            Json{{"actor", principal->subject},
                 {"approvalReference", body.approval_reference},
                 {"expectedActive",
                  active_confirmation_json(body.expected_active)},
                 {"expectedPublished",
                  catalog_confirmation_json(body.expected_published)},
                 {"operation", body.operation},
                 {"reason", body.reason},
                 {"siteCode", configured_site_code_},
                 {"target", catalog_identity_json(body.target)},
                 {"windowId", *window_id}}
                .dump());
        const auto result = operations_.execute_command(
            *window_id, body.operation, body.target, body.expected_active,
            body.expected_published, principal->subject, body.reason,
            body.approval_reference, key, request_sha);
        return json_response(
            result.idempotent_replay ? 200 : 201,
            success_envelope(activation_command_result_json(result)));
      }
    }

    if (request.method == "POST") {
      const auto window_id =
          runtime_verification_window_id(request.path);
      if (window_id) {
        if (!request.query.empty()) {
          throw std::invalid_argument(
              "map runtime verification does not accept query parameters");
        }
        if (request.body.size() > kMaxCommandBodyBytes) {
          return json_response(
              413,
              error_envelope(
                  "PAYLOAD_TOO_LARGE",
                  "Map runtime verification body exceeds 16 KiB"));
        }
        if (!accepts_json_content_type(request.headers)) {
          return json_response(
              415,
              error_envelope(
                  "UNSUPPORTED_MEDIA_TYPE",
                  "Map runtime verification requires application/json"));
        }
        const auto key = required_idempotency_key(request);
        const auto body =
            parse_runtime_verification_request(request.body);
        const auto request_sha = sha256_hex(
            Json{{"activationCommandId", body.activation_command_id},
                 {"actor", principal->subject},
                 {"adapterEvidenceReference",
                  body.adapter_evidence_reference},
                 {"expectedActive",
                  active_confirmation_json(body.expected_active)},
                 {"operation", "VERIFY_RUNTIME"},
                 {"reason", body.reason},
                 {"siteCode", configured_site_code_},
                 {"windowId", *window_id}}
                .dump());
        const auto result = operations_.verify_runtime(
            *window_id, body.activation_command_id, body.expected_active,
            principal->subject, body.reason,
            body.adapter_evidence_reference, key, request_sha);
        return json_response(
            result.idempotent_replay ? 200 : 201,
            success_envelope(runtime_verification_result_json(result)));
      }
    }

    if (request.method == "POST") {
      const auto window_id = close_window_id(request.path);
      if (window_id) {
        if (!request.query.empty()) {
          throw std::invalid_argument(
              "maintenance window close does not accept query parameters");
        }
        if (request.body.size() > kMaxCommandBodyBytes) {
          return json_response(
              413, error_envelope("PAYLOAD_TOO_LARGE",
                                  "Maintenance command body exceeds 16 KiB"));
        }
        if (!accepts_json_content_type(request.headers)) {
          return json_response(
              415,
              error_envelope("UNSUPPORTED_MEDIA_TYPE",
                             "Maintenance commands require application/json"));
        }
        const auto key = required_idempotency_key(request);
        const auto body = parse_close_request(request.body);
        const auto request_sha = sha256_hex(
            Json{{"actor", principal->subject},
                 {"expectedActive",
                  active_confirmation_json(body.expected_active)},
                 {"operation", "CLOSE"},
                 {"reason", body.reason},
                 {"siteCode", configured_site_code_},
                 {"runtimeVerificationId",
                  body.runtime_verification_id
                      ? Json(*body.runtime_verification_id)
                      : Json(nullptr)},
                 {"verificationReference", body.verification_reference},
                 {"windowId", *window_id}}
                .dump());
        const auto result = operations_.close_window(
            *window_id, principal->subject, body.reason,
            body.verification_reference, body.runtime_verification_id,
            body.expected_active, key, request_sha);
        return json_response(
            200, success_envelope(window_result_json(result)));
      }
    }

    if (request.method == "GET" && request.path == kEventsPath) {
      if (!request.body.empty()) {
        throw std::invalid_argument(
            "activation event list does not accept a body");
      }
      Json items = Json::array();
      for (const auto& event : operations_.list_activation_events(
               parse_limit(request.query))) {
        items.push_back(event_json(event));
      }
      return json_response(
          200, success_envelope(Json{{"items", std::move(items)}}));
    }

    if (request.method == "GET" &&
        request.path == kRuntimeVerificationsPath) {
      if (!request.body.empty()) {
        throw std::invalid_argument(
            "runtime verification list does not accept a body");
      }
      Json items = Json::array();
      for (const auto& verification : operations_.list_runtime_verifications(
               parse_limit(request.query))) {
        items.push_back(
            runtime_verification_result_json(verification, false));
      }
      return json_response(
          200, success_envelope(Json{{"items", std::move(items)}}));
    }

    if (request.method == "GET" &&
        runtime_verification_item_candidate(request.path)) {
      if (!request.query.empty() || !request.body.empty()) {
        throw std::invalid_argument(
            "runtime verification detail does not accept query or body data");
      }
      const auto verification = operations_.find_runtime_verification_by_id(
          runtime_verification_id(request.path));
      if (!verification) {
        return json_response(
            404,
            error_envelope(
                "MAP_RUNTIME_VERIFICATION_NOT_FOUND",
                "Map runtime verification was not found for the configured Site"));
      }
      return json_response(
          200,
          success_envelope(
              runtime_verification_result_json(*verification, false)));
    }

    if (known_path(request.path)) {
      return json_response(
          405, error_envelope("METHOD_NOT_ALLOWED",
                              "Method is not allowed for this resource"));
    }
    return json_response(
        404, error_envelope("NOT_FOUND", "Route not found"));
  } catch (const MapMaintenanceWindowNotFound& error) {
    return json_response(
        404, error_envelope("MAP_MAINTENANCE_WINDOW_NOT_FOUND",
                            error.what()));
  } catch (const MapMaintenanceIdempotencyConflict& error) {
    return json_response(
        409, error_envelope("IDEMPOTENCY_KEY_CONFLICT", error.what()));
  } catch (const MapMaintenanceWindowConflict& error) {
    return json_response(
        409, error_envelope("MAP_MAINTENANCE_WINDOW_CONFLICT",
                            error.what()));
  } catch (const MapMaintenanceRuntimePreconditionFailed& error) {
    return json_response(
        412, error_envelope("MAP_RUNTIME_PRECONDITION_FAILED",
                            error.what()));
  } catch (const MapRuntimeVerificationNotFound& error) {
    return json_response(
        404, error_envelope("MAP_RUNTIME_VERIFICATION_NOT_FOUND",
                            error.what()));
  } catch (const MapRuntimeVerificationExpired& error) {
    return json_response(
        412, error_envelope("MAP_RUNTIME_VERIFICATION_EXPIRED",
                            error.what()));
  } catch (const MapActivationTargetNotFound& error) {
    return json_response(
        404, error_envelope("MAP_ACTIVATION_TARGET_NOT_FOUND", error.what()));
  } catch (const MapActivationCommandConflict& error) {
    return json_response(
        409, error_envelope("MAP_ACTIVATION_COMMAND_CONFLICT", error.what()));
  } catch (const MapActivationTargetPreconditionFailed& error) {
    return json_response(
        412, error_envelope("MAP_ACTIVATION_TARGET_PRECONDITION_FAILED",
                            error.what()));
  } catch (const MapActivationPublishedPreconditionFailed& error) {
    return json_response(
        412, error_envelope("MAP_PUBLISHED_PRECONDITION_FAILED",
                            error.what()));
  } catch (const MapActivationArtifactIntegrity&) {
    return json_response(
        500, error_envelope("MAP_ARTIFACT_INTEGRITY_ERROR",
                            "Strict map artifact verification failed"));
  } catch (const MapRuntimeVerificationProbeFailed& error) {
    return json_response(
        412,
        error_envelope(
            "MAP_RUNTIME_VERIFICATION_FAILED",
            std::string("Configured Map Service runtime verification failed: ") +
                error.code()));
  } catch (const std::invalid_argument& error) {
    const auto missing_key =
        std::string(error.what()) == "Idempotency-Key is required";
    return json_response(
        400, error_envelope(missing_key ? "IDEMPOTENCY_KEY_REQUIRED"
                                        : "VALIDATION_ERROR",
                            error.what()));
  } catch (const std::exception&) {
    return json_response(
        500, error_envelope("INTERNAL_ERROR",
                            "Map maintenance operation failed"));
  }
}

}  // namespace amr
