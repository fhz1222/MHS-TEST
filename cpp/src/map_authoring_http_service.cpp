#include "amr/map_authoring_http_service.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>

#include <nlohmann/json.hpp>

#include "amr/map_authoring_publish_workflow.hpp"

namespace amr {

namespace {

using Json = nlohmann::json;

constexpr std::size_t kMaxSourceBodyBytes = 4U * 1024U * 1024U;
constexpr std::size_t kMaxPublishBodyBytes = 16U * 1024U;
constexpr std::size_t kMaxValidationIssues = 256U;
constexpr const char* kCollectionPath = "/api/v1/maps/versions";
constexpr const char* kSourcePathSuffix = "/source";
constexpr const char* kCompilePathSuffix = "/compile";
constexpr const char* kUiMapPathSuffix = "/ui-map";
constexpr const char* kImpactPathSuffix = "/impact";
constexpr const char* kPublishPathSuffix = "/publish";
constexpr const char* kSourceShaHeader = "x-map-source-sha256";
constexpr const char* kManifestShaHeader = "x-map-manifest-sha256";

HttpResponse json_response(const int status, const Json& body) {
  return HttpResponse{status, "application/json", body.dump()};
}

Json success_envelope(Json data) {
  return Json{{"success", true},
              {"data", std::move(data)},
              {"error", nullptr},
              {"requestId", "req_map_authoring_cpp"}};
}

Json error_envelope(const std::string& code, const std::string& message,
                    Json details = nullptr) {
  Json error{{"code", code}, {"message", message}};
  if (!details.is_null()) {
    error["details"] = std::move(details);
  }
  return Json{{"success", false},
              {"data", nullptr},
              {"error", std::move(error)},
              {"requestId", "req_map_authoring_cpp"}};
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

std::string lowercase_ascii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](char ch) {
    return static_cast<char>(
        std::tolower(static_cast<unsigned char>(ch)));
  });
  return value;
}

std::optional<std::string> single_header(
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
  const auto content_type = single_header(headers, "content-type");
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
    const auto character = static_cast<unsigned char>(value[index]);
    if (!std::isxdigit(character)) {
      return false;
    }
  }
  return true;
}

void sort_validation_issues(MapValidationResult& validation) {
  const bool limit_reached =
      validation.issues.size() > kMaxValidationIssues ||
      std::any_of(validation.issues.begin(), validation.issues.end(),
                  [](const auto& issue) {
                    return issue.code == "ISSUE_LIMIT_EXCEEDED";
                  });
  validation.issues.erase(
      std::remove_if(validation.issues.begin(), validation.issues.end(),
                     [](const auto& issue) {
                       return issue.code == "ISSUE_LIMIT_EXCEEDED";
                     }),
      validation.issues.end());
  std::sort(validation.issues.begin(), validation.issues.end(),
            [](const auto& left, const auto& right) {
              return std::tie(left.path, left.code, left.severity,
                              left.message) <
                     std::tie(right.path, right.code, right.severity,
                              right.message);
            });
  validation.issues.erase(
      std::unique(validation.issues.begin(), validation.issues.end(),
                  [](const auto& left, const auto& right) {
                    return left.code == right.code && left.path == right.path &&
                           left.severity == right.severity &&
                           left.message == right.message;
                  }),
      validation.issues.end());
  if (limit_reached || validation.issues.size() > kMaxValidationIssues) {
    if (validation.issues.size() >= kMaxValidationIssues) {
      validation.issues.resize(kMaxValidationIssues - 1U);
    }
    validation.issues.push_back(MapValidationIssue{
        "ISSUE_LIMIT_EXCEEDED", "/", MapIssueSeverity::Error,
        "validation stopped after reaching the 256 issue limit"});
  }
}

void add_site_scope_issue(MapValidationResult& validation) {
  if (validation.issues.size() >= kMaxValidationIssues) {
    const auto limit = std::find_if(
        validation.issues.begin(), validation.issues.end(),
        [](const auto& issue) {
          return issue.code == "ISSUE_LIMIT_EXCEEDED";
        });
    if (limit != validation.issues.end() && limit != validation.issues.begin()) {
      validation.issues.erase(std::prev(limit));
    } else {
      validation.issues.pop_back();
    }
  }
  validation.issues.push_back(
      MapValidationIssue{"SITE_SCOPE_MISMATCH", "/site/code",
                         MapIssueSeverity::Error,
                         "map site code does not match the configured Site"});
  sort_validation_issues(validation);
}

Json validation_issues_json(const MapValidationResult& validation) {
  return Json::parse(map_validation_result_json(validation)).at("issues");
}

Json version_summary_json(const MapAuthoringVersion& version) {
  Json result{{"mapVersionId", version.map_version_id},
              {"siteCode", version.site_code},
              {"mapVersion", version.version},
              {"mapName", version.name},
              {"status", version.status},
              {"sourceSha256", version.source_sha256},
              {"sourceAvailable", version.source_available},
              {"sourceUrl", std::string(kCollectionPath) + "/" +
                                version.map_version_id + kSourcePathSuffix},
              {"createdBy", version.created_by},
              {"createdAt", version.created_at}};
  result["compilerVersion"] = version.compiler_version.empty()
                                  ? Json(nullptr)
                                  : Json(version.compiler_version);
  result["manifestSha256"] = version.manifest_sha256.empty()
                                 ? Json(nullptr)
                                 : Json(version.manifest_sha256);
  return result;
}

Json review_identity_json(const MapAuthoringReviewIdentity& identity) {
  return Json{{"mapVersionId", identity.map_version_id},
              {"siteCode", identity.site_code},
              {"mapVersion", identity.version},
              {"mapName", identity.name},
              {"status", identity.status},
              {"sourceSha256", identity.source_sha256},
              {"compilerVersion", identity.compiler_version},
              {"manifestSha256", identity.manifest_sha256}};
}

Json impact_collection_json(const MapImpactCollectionSummary& summary) {
  return Json{{"before", summary.before},
              {"after", summary.after},
              {"added", summary.added},
              {"removed", summary.removed},
              {"modified", summary.modified}};
}

Json impact_review_json(const MapAuthoringImpactReview& review) {
  Json changes = Json::array();
  for (const auto& change : review.changes) {
    changes.push_back(
        Json{{"entityType", change.entity_type},
             {"entityId", change.entity_id},
             {"changeType", change.change_type},
             {"level", map_impact_level_name(change.level)},
             {"fields", change.fields}});
  }
  Json baseline = nullptr;
  if (review.baseline) {
    baseline = review_identity_json(review.baseline->identity);
    baseline["activationGeneration"] = review.baseline->generation;
  }
  Json current_published = nullptr;
  if (review.current_published) {
    current_published = review_identity_json(*review.current_published);
  }
  return Json{
      {"policyVersion", review.policy},
      {"candidate", review_identity_json(review.candidate)},
      {"baseline", std::move(baseline)},
      {"currentPublished", std::move(current_published)},
      {"level", map_impact_level_name(review.level)},
      {"summary",
       {{"floors", impact_collection_json(review.summary.floors)},
        {"waypoints", impact_collection_json(review.summary.waypoints)},
        {"sourceLanes",
         impact_collection_json(review.summary.source_lanes)},
        {"directedLanes",
         impact_collection_json(review.summary.directed_lanes)},
        {"locations", impact_collection_json(review.summary.locations)},
        {"projection", {{"changed", review.summary.projection.changed}}}}},
      {"totalChanges", review.total_changes},
      {"changes", std::move(changes)},
      {"changesTruncated", review.changes_truncated},
      {"impactSha256", review.impact_sha256},
      {"publishEligible", review.publish_eligible}};
}

Json publish_receipt_json(const MapAuthoringPublishReceipt& receipt) {
  Json active = nullptr;
  if (receipt.active) {
    active = review_identity_json(receipt.active->identity);
    active["activationGeneration"] = receipt.active->generation;
  }
  return Json{{"candidate", review_identity_json(receipt.candidate)},
              {"impactSha256", receipt.impact_sha256},
              {"idempotentReplay", receipt.idempotent_replay},
              {"runtimeChanged", false},
              {"active", std::move(active)}};
}

void require_exact_object_shape(
    const Json& value, const std::set<std::string>& expected,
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

Json parse_strict_json(const std::string& payload) {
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
      throw std::invalid_argument(
          "publish confirmation contains duplicate JSON keys");
    }
    return parsed;
  } catch (const nlohmann::json::exception&) {
    throw std::invalid_argument(
        "publish confirmation is not valid JSON");
  }
}

std::string required_sha256(const Json& value, const std::string& field,
                            const std::string& path) {
  if (!value.at(field).is_string()) {
    throw std::invalid_argument(path + "/" + field + " must be a string");
  }
  const auto result = value.at(field).get<std::string>();
  if (!lowercase_sha256(result)) {
    throw std::invalid_argument(path + "/" + field +
                                " must be a lowercase SHA-256");
  }
  return result;
}

MapCatalogIdentity parse_catalog_identity(const Json& value,
                                          const std::string& path) {
  require_exact_object_shape(
      value, {"mapVersionId", "sourceSha256", "manifestSha256"}, path);
  if (!value.at("mapVersionId").is_string()) {
    throw std::invalid_argument(path + "/mapVersionId must be a UUID");
  }
  auto map_version_id = value.at("mapVersionId").get<std::string>();
  if (!uuid_text(map_version_id)) {
    throw std::invalid_argument(path + "/mapVersionId must be a UUID");
  }
  return {lowercase_ascii(std::move(map_version_id)),
          required_sha256(value, "sourceSha256", path),
          required_sha256(value, "manifestSha256", path)};
}

MapActiveCatalogIdentity parse_active_identity(const Json& value,
                                               const std::string& path) {
  require_exact_object_shape(
      value,
      {"mapVersionId", "sourceSha256", "manifestSha256",
       "activationGeneration"},
      path);
  const auto catalog = parse_catalog_identity(
      Json{{"mapVersionId", value.at("mapVersionId")},
           {"sourceSha256", value.at("sourceSha256")},
           {"manifestSha256", value.at("manifestSha256")}},
      path);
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
  result.map_version_id = catalog.map_version_id;
  result.source_sha256 = catalog.source_sha256;
  result.manifest_sha256 = catalog.manifest_sha256;
  result.activation_generation = generation;
  return result;
}

MapAuthoringPublishConfirmation parse_publish_confirmation(
    const std::string& payload) {
  const auto root = parse_strict_json(payload);
  require_exact_object_shape(
      root, {"impactSha256", "expectedActive", "expectedPublished"}, "/");
  MapAuthoringPublishConfirmation result;
  result.impact_sha256 = required_sha256(root, "impactSha256", "");
  if (!root.at("expectedActive").is_null()) {
    result.expected_active =
        parse_active_identity(root.at("expectedActive"), "/expectedActive");
  }
  if (!root.at("expectedPublished").is_null()) {
    result.expected_published = parse_catalog_identity(
        root.at("expectedPublished"), "/expectedPublished");
  }
  return result;
}

std::optional<std::string> resource_version_id(const std::string& path,
                                               const std::string& suffix) {
  const std::string prefix = std::string(kCollectionPath) + "/";
  if (path.rfind(prefix, 0U) != 0U ||
      path.size() <= prefix.size() + suffix.size() ||
      path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0) {
    return std::nullopt;
  }
  const auto identifier = path.substr(
      prefix.size(), path.size() - prefix.size() - suffix.size());
  if (identifier.find('/') != std::string::npos || !uuid_text(identifier)) {
    return std::nullopt;
  }
  return lowercase_ascii(identifier);
}

std::optional<std::string> source_version_id(const std::string& path) {
  return resource_version_id(path, kSourcePathSuffix);
}

std::optional<std::string> compile_version_id(const std::string& path) {
  return resource_version_id(path, kCompilePathSuffix);
}

std::optional<std::string> ui_map_version_id(const std::string& path) {
  return resource_version_id(path, kUiMapPathSuffix);
}

std::optional<std::string> impact_version_id(const std::string& path) {
  return resource_version_id(path, kImpactPathSuffix);
}

std::optional<std::string> publish_version_id(const std::string& path) {
  return resource_version_id(path, kPublishPathSuffix);
}

struct ArtifactRequestIdentity {
  std::string source_sha256;
  std::string manifest_sha256;
};

std::optional<HttpResponse> require_artifact_request_identity(
    const HttpRequest& request, ArtifactRequestIdentity& identity) {
  const auto source = single_header(request.headers, kSourceShaHeader);
  if (!source || !lowercase_sha256(*source)) {
    return json_response(
        400,
        error_envelope("SOURCE_IDENTITY_REQUIRED",
                       "A lowercase X-Map-Source-Sha256 header is required"));
  }
  const auto manifest = single_header(request.headers, kManifestShaHeader);
  if (!manifest || !lowercase_sha256(*manifest)) {
    return json_response(
        400,
        error_envelope("MANIFEST_IDENTITY_REQUIRED",
                       "A lowercase X-Map-Manifest-Sha256 header is required"));
  }
  identity = {*source, *manifest};
  return std::nullopt;
}

}  // namespace

MapAuthoringHttpService::MapAuthoringHttpService(
    std::string configured_site_code, MapAuthoringOperations operations)
    : configured_site_code_(std::move(configured_site_code)),
      operations_(std::move(operations)) {
  if (configured_site_code_.empty()) {
    throw std::invalid_argument(
        "map authoring service requires a configured Site code");
  }
  if (!operations_.persist_draft || !operations_.list_versions ||
      !operations_.find_version || !operations_.compile_version ||
      !operations_.review_candidate || !operations_.review_impact ||
      !operations_.publish_version) {
    throw std::invalid_argument(
        "map authoring service requires persistence operations");
  }
}

HttpResponse MapAuthoringHttpService::handle_request(
    const HttpRequest& request) const {
  if (request.path == "/healthz") {
    if (request.method != "GET") {
      return json_response(
          405, error_envelope("METHOD_NOT_ALLOWED",
                              "Map authoring health requires GET"));
    }
    return json_response(
        200, success_envelope(Json{{"service", "map-authoring-service"},
                                   {"health", "ok"},
                                   {"siteCode", configured_site_code_}}));
  }

  if (request.path == kCollectionPath && request.method == "GET") {
    try {
      Json items = Json::array();
      for (const auto& version : operations_.list_versions()) {
        if (version.site_code != configured_site_code_) {
          throw std::runtime_error(
              "authoring repository returned a cross-Site version");
        }
        items.push_back(version_summary_json(version));
      }
      return json_response(
          200, success_envelope(Json{{"items", std::move(items)}}));
    } catch (const std::exception&) {
      return json_response(
          500, error_envelope("INTERNAL_ERROR",
                              "Map version catalog is unavailable"));
    }
  }

  if (request.path == kCollectionPath && request.method == "POST") {
    if (request.body.size() > kMaxSourceBodyBytes) {
      return json_response(
          413, error_envelope("PAYLOAD_TOO_LARGE",
                              "Map source body exceeds 4 MiB"));
    }
    if (!accepts_json_content_type(request.headers)) {
      return json_response(
          415, error_envelope("UNSUPPORTED_MEDIA_TYPE",
                              "Map draft persistence requires application/json"));
    }
    const auto expected_sha = single_header(request.headers, kSourceShaHeader);
    if (!expected_sha || !lowercase_sha256(*expected_sha)) {
      return json_response(
          400,
          error_envelope("SOURCE_IDENTITY_REQUIRED",
                         "A lowercase X-Map-Source-Sha256 header is required"));
    }

    auto parsed = parse_and_validate_unified_map_json(request.body);
    if (parsed.map && parsed.map->site.code != configured_site_code_) {
      add_site_scope_issue(parsed.validation);
    }
    if (!parsed.valid()) {
      return json_response(
          422,
          error_envelope(
              "MAP_SOURCE_INVALID",
              "Map source failed authoritative validation",
              Json{{"issues", validation_issues_json(parsed.validation)}}));
    }

    const auto canonical_sha = sha256_hex(parsed.canonical_source_json);
    if (*expected_sha != canonical_sha) {
      return json_response(
          412,
          error_envelope("SOURCE_IDENTITY_MISMATCH",
                         "Map source SHA-256 does not match canonical source"));
    }

    try {
      const auto result = operations_.persist_draft(
          *parsed.map, parsed.canonical_source_json, canonical_sha);
      Json data{{"mapVersionId", result.map_version_id},
                {"siteCode", parsed.map->site.code},
                {"mapVersion", parsed.map->map_version.version},
                {"mapName", parsed.map->map_version.name},
                {"status", result.status},
                {"sourceSha256", canonical_sha},
                {"idempotentReplay", result.idempotent_replay},
                {"sourceUrl", std::string(kCollectionPath) + "/" +
                                  result.map_version_id + kSourcePathSuffix}};
      return json_response(result.idempotent_replay ? 200 : 201,
                           success_envelope(std::move(data)));
    } catch (const MapAuthoringConflict&) {
      return json_response(
          409,
          error_envelope("MAP_VERSION_CONFLICT",
                         "Map Site/version conflicts with persisted state"));
    } catch (const std::invalid_argument&) {
      return json_response(
          400, error_envelope("VALIDATION_ERROR",
                              "Map draft persistence input is invalid"));
    } catch (const std::exception&) {
      return json_response(
          500, error_envelope("INTERNAL_ERROR",
                              "Map draft persistence failed"));
    }
  }

  if (request.path == kCollectionPath) {
    return json_response(
        405, error_envelope("METHOD_NOT_ALLOWED",
                            "Map versions support GET and POST"));
  }

  const auto compile_map_version_id = compile_version_id(request.path);
  if (compile_map_version_id) {
    if (request.method != "POST") {
      return json_response(
          405, error_envelope("METHOD_NOT_ALLOWED",
                              "Persisted map compilation requires POST"));
    }
    if (!request.body.empty()) {
      return json_response(
          400, error_envelope("VALIDATION_ERROR",
                              "Persisted map compilation does not accept a body"));
    }
    const auto expected_sha = single_header(request.headers, kSourceShaHeader);
    if (!expected_sha || !lowercase_sha256(*expected_sha)) {
      return json_response(
          400,
          error_envelope("SOURCE_IDENTITY_REQUIRED",
                         "A lowercase X-Map-Source-Sha256 header is required"));
    }
    try {
      const auto result = operations_.compile_version(*compile_map_version_id,
                                                      *expected_sha);
      return json_response(
          200,
          success_envelope(
              Json{{"mapVersionId", result.map_version_id},
                   {"siteCode", result.site_code},
                   {"mapVersion", result.version},
                   {"mapName", result.name},
                   {"status", result.status},
                   {"sourceSha256", result.source_sha256},
                   {"compilerVersion", result.compiler_version},
                   {"manifestSha256", result.manifest_sha256},
                   {"idempotentReplay", result.idempotent_replay}}));
    } catch (const MapAuthoringNotFound&) {
      return json_response(
          404, error_envelope("MAP_VERSION_NOT_FOUND",
                              "Map version was not found for configured Site"));
    } catch (const MapAuthoringSourceUnavailable&) {
      return json_response(
          409, error_envelope("MAP_SOURCE_BYTES_UNAVAILABLE",
                              "Exact canonical source is unavailable"));
    } catch (const MapAuthoringPreconditionFailed&) {
      return json_response(
          412, error_envelope("SOURCE_IDENTITY_MISMATCH",
                              "Map source SHA-256 precondition does not match"));
    } catch (const MapAuthoringPersistedSourceInvalid& error) {
      return json_response(
          422,
          error_envelope(
              "MAP_SOURCE_INVALID",
              "Persisted map source is invalid for this compiler",
              Json{{"issues", validation_issues_json(error.validation())}}));
    } catch (const MapAuthoringConflict&) {
      return json_response(
          409, error_envelope("MAP_COMPILATION_CONFLICT",
                              "Map compilation conflicts with persisted state"));
    } catch (const std::invalid_argument&) {
      return json_response(
          400, error_envelope("VALIDATION_ERROR",
                              "Map compilation input is invalid"));
    } catch (const std::exception&) {
      return json_response(
          500, error_envelope("INTERNAL_ERROR", "Map compilation failed"));
    }
  }

  const auto ui_map_id = ui_map_version_id(request.path);
  if (ui_map_id) {
    if (request.method != "GET") {
      return json_response(
          405, error_envelope("METHOD_NOT_ALLOWED",
                              "Compiled candidate UI map requires GET"));
    }
    ArtifactRequestIdentity identity;
    if (const auto rejected =
            require_artifact_request_identity(request, identity)) {
      return *rejected;
    }
    try {
      const auto review = operations_.review_candidate(
          *ui_map_id, identity.source_sha256, identity.manifest_sha256);
      return json_response(
          200,
          success_envelope(
              Json{{"candidate", review_identity_json(review.candidate)},
                   {"uiMap", Json::parse(review.ui_map_json)}}));
    } catch (const MapAuthoringReviewNotFound&) {
      return json_response(
          404, error_envelope("MAP_VERSION_NOT_FOUND",
                              "Map version was not found for configured Site"));
    } catch (const MapAuthoringReviewNotCompiled&) {
      return json_response(
          409, error_envelope("MAP_VERSION_NOT_COMPILED",
                              "Map version has no complete compiled artifacts"));
    } catch (const MapAuthoringReviewSourcePreconditionFailed&) {
      return json_response(
          412, error_envelope("SOURCE_IDENTITY_MISMATCH",
                              "Compiled candidate source identity precondition failed"));
    } catch (const MapAuthoringReviewManifestPreconditionFailed&) {
      return json_response(
          412, error_envelope("MANIFEST_IDENTITY_MISMATCH",
                              "Compiled candidate manifest identity precondition failed"));
    } catch (const MapAuthoringReviewSnapshotDrift&) {
      return json_response(
          409, error_envelope("MAP_SNAPSHOT_CHANGED",
                              "Map review snapshot changed; retry the request"));
    } catch (const MapAuthoringReviewArtifactIntegrity&) {
      return json_response(
          500, error_envelope("MAP_ARTIFACT_INTEGRITY_ERROR",
                              "Compiled map artifact integrity check failed"));
    } catch (const std::invalid_argument&) {
      return json_response(
          400, error_envelope("VALIDATION_ERROR",
                              "Candidate UI map request is invalid"));
    } catch (const std::exception&) {
      return json_response(
          500, error_envelope("INTERNAL_ERROR",
                              "Candidate UI map is unavailable"));
    }
  }

  const auto impact_id = impact_version_id(request.path);
  if (impact_id) {
    if (request.method != "GET") {
      return json_response(
          405, error_envelope("METHOD_NOT_ALLOWED",
                              "Compiled candidate impact requires GET"));
    }
    if (!request.query.empty()) {
      return json_response(
          400, error_envelope("VALIDATION_ERROR",
                              "Candidate impact currently compares only with ACTIVE"));
    }
    ArtifactRequestIdentity identity;
    if (const auto rejected =
            require_artifact_request_identity(request, identity)) {
      return *rejected;
    }
    try {
      const auto review = operations_.review_impact(
          *impact_id, identity.source_sha256, identity.manifest_sha256);
      return json_response(200,
                           success_envelope(impact_review_json(review)));
    } catch (const MapAuthoringReviewNotFound&) {
      return json_response(
          404, error_envelope("MAP_VERSION_NOT_FOUND",
                              "Map version was not found for configured Site"));
    } catch (const MapAuthoringReviewNotCompiled&) {
      return json_response(
          409, error_envelope("MAP_VERSION_NOT_COMPILED",
                              "Map version has no complete compiled artifacts"));
    } catch (const MapAuthoringReviewSourcePreconditionFailed&) {
      return json_response(
          412, error_envelope("SOURCE_IDENTITY_MISMATCH",
                              "Compiled candidate source identity precondition failed"));
    } catch (const MapAuthoringReviewManifestPreconditionFailed&) {
      return json_response(
          412, error_envelope("MANIFEST_IDENTITY_MISMATCH",
                              "Compiled candidate manifest identity precondition failed"));
    } catch (const MapAuthoringReviewSnapshotDrift&) {
      return json_response(
          409, error_envelope("MAP_SNAPSHOT_CHANGED",
                              "Map review snapshot changed; retry the request"));
    } catch (const MapAuthoringReviewArtifactIntegrity&) {
      return json_response(
          500, error_envelope("MAP_ARTIFACT_INTEGRITY_ERROR",
                              "Compiled map artifact integrity check failed"));
    } catch (const std::invalid_argument&) {
      return json_response(
          400, error_envelope("VALIDATION_ERROR",
                              "Candidate impact request is invalid"));
    } catch (const std::exception&) {
      return json_response(
          500, error_envelope("INTERNAL_ERROR",
                              "Candidate impact is unavailable"));
    }
  }

  const auto publish_id = publish_version_id(request.path);
  if (publish_id) {
    if (request.method != "POST") {
      return json_response(
          405, error_envelope("METHOD_NOT_ALLOWED",
                              "Catalog publication requires POST"));
    }
    if (request.body.size() > kMaxPublishBodyBytes) {
      return json_response(
          413, error_envelope("PAYLOAD_TOO_LARGE",
                              "Publish confirmation exceeds 16 KiB"));
    }
    if (!accepts_json_content_type(request.headers)) {
      return json_response(
          415, error_envelope("UNSUPPORTED_MEDIA_TYPE",
                              "Catalog publication requires application/json"));
    }
    ArtifactRequestIdentity identity;
    if (const auto rejected =
            require_artifact_request_identity(request, identity)) {
      return *rejected;
    }
    MapAuthoringPublishConfirmation confirmation;
    try {
      confirmation = parse_publish_confirmation(request.body);
    } catch (const std::invalid_argument&) {
      return json_response(
          400, error_envelope("PUBLISH_CONFIRMATION_REQUIRED",
                              "Publish confirmation body is invalid"));
    }
    try {
      const auto receipt = operations_.publish_version(
          *publish_id, identity.source_sha256, identity.manifest_sha256,
          confirmation);
      return json_response(
          200, success_envelope(publish_receipt_json(receipt)));
    } catch (const MapAuthoringReviewNotFound&) {
      return json_response(
          404, error_envelope("MAP_VERSION_NOT_FOUND",
                              "Map version was not found for configured Site"));
    } catch (const MapAuthoringReviewNotCompiled&) {
      return json_response(
          409, error_envelope("MAP_VERSION_NOT_COMPILED",
                              "Map version has no complete compiled artifacts"));
    } catch (const MapAuthoringReviewSourcePreconditionFailed&) {
      return json_response(
          412, error_envelope("SOURCE_IDENTITY_MISMATCH",
                              "Compiled candidate source identity precondition failed"));
    } catch (const MapAuthoringReviewManifestPreconditionFailed&) {
      return json_response(
          412, error_envelope("MANIFEST_IDENTITY_MISMATCH",
                              "Compiled candidate manifest identity precondition failed"));
    } catch (const MapAuthoringImpactStale&) {
      return json_response(
          412, error_envelope("MAP_IMPACT_STALE",
                              "Confirmed map impact is stale"));
    } catch (const MapAuthoringRuntimePreconditionFailed&) {
      return json_response(
          412, error_envelope("MAP_RUNTIME_PRECONDITION_FAILED",
                              "ACTIVE map identity changed"));
    } catch (const MapAuthoringCatalogPreconditionFailed&) {
      return json_response(
          412, error_envelope("MAP_CATALOG_PRECONDITION_FAILED",
                              "PUBLISHED map identity changed"));
    } catch (const MapAuthoringPublishNotValidated&) {
      return json_response(
          409, error_envelope("MAP_VERSION_NOT_VALIDATED",
                              "Map version is not eligible for publication"));
    } catch (const MapAuthoringPublicationConflict&) {
      return json_response(
          409, error_envelope("MAP_PUBLICATION_CONFLICT",
                              "Map publication conflicts with persisted state"));
    } catch (const MapAuthoringReviewSnapshotDrift&) {
      return json_response(
          409, error_envelope("MAP_SNAPSHOT_CHANGED",
                              "Map review snapshot changed; retry the request"));
    } catch (const MapAuthoringReviewArtifactIntegrity&) {
      return json_response(
          500, error_envelope("MAP_ARTIFACT_INTEGRITY_ERROR",
                              "Compiled map artifact integrity check failed"));
    } catch (const std::invalid_argument&) {
      return json_response(
          400, error_envelope("VALIDATION_ERROR",
                              "Catalog publication input is invalid"));
    } catch (const std::exception&) {
      return json_response(
          500, error_envelope("INTERNAL_ERROR",
                              "Catalog publication failed"));
    }
  }

  const auto map_version_id = source_version_id(request.path);
  if (map_version_id) {
    if (request.method != "GET") {
      return json_response(
          405, error_envelope("METHOD_NOT_ALLOWED",
                              "Persisted map source requires GET"));
    }
    try {
      const auto version = operations_.find_version(*map_version_id);
      if (!version) {
        return json_response(
            404, error_envelope("MAP_VERSION_NOT_FOUND",
                                "Map version was not found for configured Site"));
      }
      if (version->site_code != configured_site_code_) {
        throw std::runtime_error(
            "authoring repository returned a cross-Site version");
      }
      if (!version->source_available || version->canonical_source.empty()) {
        return json_response(
            409,
            error_envelope(
                "MAP_SOURCE_BYTES_UNAVAILABLE",
                "Exact canonical source is unavailable; replay the original source to backfill it"));
      }
      if (sha256_hex(version->canonical_source) != version->source_sha256) {
        throw std::runtime_error(
            "persisted canonical source identity is inconsistent");
      }
      auto data = version_summary_json(*version);
      data["canonicalSource"] = version->canonical_source;
      return json_response(200, success_envelope(std::move(data)));
    } catch (const std::exception&) {
      return json_response(
          500, error_envelope("INTERNAL_ERROR",
                              "Persisted map source is unavailable"));
    }
  }

  return json_response(404,
                       error_envelope("NOT_FOUND",
                                      "Map authoring route not found"));
}

}  // namespace amr
