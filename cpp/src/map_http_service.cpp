#include "amr/map_http_service.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

#include <nlohmann/json.hpp>

namespace amr {

namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr std::size_t kMaxValidationBodyBytes = 4U * 1024U * 1024U;
constexpr std::size_t kMaxValidationIssues = 256U;
constexpr const char* kIssueLimitCode = "ISSUE_LIMIT_EXCEEDED";

HttpResponse json_response(const int status, const Json& body) {
  return HttpResponse{status, "application/json", body.dump()};
}

Json success_envelope(Json data) {
  return Json{{"success", true},
              {"data", std::move(data)},
              {"error", nullptr},
              {"requestId", "req_map_cpp"}};
}

Json error_envelope(const std::string& code, const std::string& message) {
  return Json{{"success", false},
              {"data", nullptr},
              {"error", {{"code", code}, {"message", message}}},
              {"requestId", "req_map_cpp"}};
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

bool accepts_json_content_type(
    const std::map<std::string, std::string>& headers) {
  std::optional<std::string> content_type;
  for (const auto& [name, value] : headers) {
    if (lowercase_ascii(name) != "content-type") {
      continue;
    }
    if (content_type) {
      return false;
    }
    content_type = value;
  }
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

  bool charset_seen = false;
  std::size_t start = separator + 1U;
  while (start <= content_type->size()) {
    const auto end = content_type->find(';', start);
    const auto parameter = trim_ascii_whitespace(
        content_type->substr(start, end - start));
    const auto equal = parameter.find('=');
    if (equal == std::string::npos ||
        lowercase_ascii(trim_ascii_whitespace(
            parameter.substr(0, equal))) != "charset" ||
        charset_seen) {
      return false;
    }
    auto charset = lowercase_ascii(
        trim_ascii_whitespace(parameter.substr(equal + 1U)));
    if (charset.size() >= 2U && charset.front() == '"' &&
        charset.back() == '"') {
      charset = charset.substr(1U, charset.size() - 2U);
    }
    if (charset != "utf-8") {
      return false;
    }
    charset_seen = true;
    if (end == std::string::npos) {
      break;
    }
    start = end + 1U;
  }
  return charset_seen;
}

void sort_validation_issues(MapValidationResult& validation) {
  const bool limit_reached =
      validation.issues.size() > kMaxValidationIssues ||
      std::any_of(validation.issues.begin(), validation.issues.end(),
                  [](const auto& issue) {
                    return issue.code == kIssueLimitCode;
                  });
  validation.issues.erase(
      std::remove_if(validation.issues.begin(), validation.issues.end(),
                     [](const auto& issue) {
                       return issue.code == kIssueLimitCode;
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
  if (limit_reached) {
    if (validation.issues.size() >= kMaxValidationIssues) {
      validation.issues.resize(kMaxValidationIssues - 1U);
    }
    validation.issues.push_back(MapValidationIssue{
        kIssueLimitCode, "/", MapIssueSeverity::Error,
        "validation stopped after reaching the 256 issue limit"});
  }
}

void add_site_scope_issue(MapValidationResult& validation) {
  if (validation.issues.size() >= kMaxValidationIssues) {
    const auto limit = std::find_if(
        validation.issues.begin(), validation.issues.end(),
        [](const auto& issue) { return issue.code == kIssueLimitCode; });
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

Json validate_source_map(const std::string& payload,
                         const std::string& configured_site_code) {
  const auto parsed = parse_and_validate_unified_map_json(payload);
  auto validation = parsed.validation;
  if (parsed.map && !trim_ascii_whitespace(parsed.map->site.code).empty() &&
      parsed.map->site.code != configured_site_code) {
    add_site_scope_issue(validation);
  }

  const auto serialized_validation =
      Json::parse(map_validation_result_json(validation));
  Json data{{"valid", validation.valid()},
            {"issues", serialized_validation.at("issues")},
            {"canonicalSource", nullptr},
            {"sourceSha256", nullptr},
            {"compilerVersion", kMapCompilerVersion}};
  if (validation.valid()) {
    data["canonicalSource"] = parsed.canonical_source_json;
    data["sourceSha256"] = sha256_hex(parsed.canonical_source_json);
  }
  return data;
}

bool lowercase_sha256(const std::string& value) {
  return value.size() == 64U &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           return (character >= '0' && character <= '9') ||
                  (character >= 'a' && character <= 'f');
         });
}

fs::path canonical_artifact(const std::string& value,
                            const std::string& label) {
  if (value.empty()) {
    throw std::runtime_error("active runtime has no " + label + " artifact");
  }
  try {
    return fs::canonical(fs::path(value));
  } catch (const fs::filesystem_error& error) {
    throw std::runtime_error("active runtime " + label +
                             " artifact is unavailable: " + error.what());
  }
}

void require_same_path(const std::string& persisted, const fs::path& loaded,
                       const std::string& label) {
  if (canonical_artifact(persisted, label) != fs::canonical(loaded)) {
    throw std::runtime_error("active runtime " + label +
                             " artifact path does not match its manifest");
  }
}

void require_consistent_runtime(const MapRuntimeState& runtime,
                                const RuntimeMapBundle& bundle) {
  const auto& active = runtime.active;
  const bool runnable_catalog_status =
      active.status == "PUBLISHED" || active.status == "ARCHIVED";
  if (runtime.generation <= 0 || active.map_version_id.empty() ||
      !runnable_catalog_status || active.site_code.empty() ||
      active.version.empty() || !lowercase_sha256(active.source_sha256) ||
      !lowercase_sha256(active.manifest_sha256) ||
      active.compiler_version.empty()) {
    throw std::runtime_error("active runtime identity is incomplete");
  }
  if (active.site_code != bundle.site_code ||
      active.version != bundle.map_version ||
      active.source_sha256 != bundle.source_sha256 ||
      active.compiler_version != bundle.compiler_version ||
      active.manifest_sha256 != bundle.manifest_sha256) {
    throw std::runtime_error(
        "active runtime database identity does not match its strict bundle");
  }
  require_same_path(active.artifacts.manifest, bundle.artifacts.manifest,
                    "manifest");
  require_same_path(active.artifacts.rmf, bundle.artifacts.rmf_nav_graph, "RMF");
  require_same_path(active.artifacts.vda5050,
                    bundle.artifacts.vda5050_mapping, "VDA5050");
  require_same_path(active.artifacts.ui, bundle.artifacts.ui_map, "UI map");
  require_same_path(active.artifacts.gazebo, bundle.artifacts.gazebo_world,
                    "Gazebo");
}

Json runtime_summary(const MapRuntimeState& runtime) {
  const auto& active = runtime.active;
  return Json{{"mapVersionId", active.map_version_id},
              {"siteCode", active.site_code},
              {"mapVersion", active.version},
              {"status", active.status},
              {"sourceSha256", active.source_sha256},
              {"compilerVersion", active.compiler_version},
              {"manifestSha256", active.manifest_sha256},
              {"activationGeneration", runtime.generation},
              {"uiMapUrl", "/api/v1/maps/current/ui-map"}};
}

std::map<std::string, std::string> parse_query(const std::string& query) {
  const auto decode = [](const std::string& encoded) {
    const auto hex_value = [](const char character) -> int {
      if (character >= '0' && character <= '9') {
        return character - '0';
      }
      if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
      }
      if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
      }
      return -1;
    };
    std::string decoded;
    decoded.reserve(encoded.size());
    for (std::size_t index = 0; index < encoded.size(); ++index) {
      if (encoded[index] == '+') {
        decoded.push_back(' ');
        continue;
      }
      if (encoded[index] != '%') {
        decoded.push_back(encoded[index]);
        continue;
      }
      if (index + 2 >= encoded.size()) {
        throw std::invalid_argument("map location filter has invalid encoding");
      }
      const auto high = hex_value(encoded[index + 1]);
      const auto low = hex_value(encoded[index + 2]);
      if (high < 0 || low < 0 || (high == 0 && low == 0)) {
        throw std::invalid_argument("map location filter has invalid encoding");
      }
      decoded.push_back(static_cast<char>(high * 16 + low));
      index += 2;
    }
    return decoded;
  };

  std::map<std::string, std::string> result;
  std::size_t start = 0;
  while (start < query.size()) {
    const auto end = query.find('&', start);
    const auto token = query.substr(start, end - start);
    const auto equal = token.find('=');
    const auto key = decode(token.substr(0, equal));
    const auto value = decode(equal == std::string::npos
                                  ? std::string{}
                                  : token.substr(equal + 1));
    if (key.empty() || value.empty() || !result.emplace(key, value).second) {
      throw std::invalid_argument(
          "map location filters must be unique non-empty key=value pairs");
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  for (const auto& [key, value] : result) {
    if (key != "type" && key != "floorCode" && key != "enabled") {
      throw std::invalid_argument("unknown map location filter: " + key);
    }
    if (key == "type") {
      static const std::set<std::string> allowed_types{
          "PICKUP", "DROPOFF", "WORKSTATION", "STORAGE", "CHARGER",
          "PARKING"};
      if (allowed_types.count(value) == 0) {
        throw std::invalid_argument("unsupported map location type: " + value);
      }
    }
  }
  return result;
}

std::optional<bool> enabled_filter(
    const std::map<std::string, std::string>& filters) {
  const auto found = filters.find("enabled");
  if (found == filters.end()) {
    return std::nullopt;
  }
  if (found->second == "true") {
    return true;
  }
  if (found->second == "false") {
    return false;
  }
  throw std::invalid_argument("enabled filter must be true or false");
}

}  // namespace

MapHttpService::MapHttpService(std::string configured_site_code,
                               std::optional<MapRuntimeState> runtime)
    : configured_site_code_(std::move(configured_site_code)),
      runtime_(std::move(runtime)) {
  if (configured_site_code_.empty()) {
    throw std::invalid_argument("map service requires a configured Site code");
  }
  if (!runtime_) {
    return;
  }
  if (runtime_->active.site_code != configured_site_code_) {
    throw std::runtime_error(
        "active runtime Site does not match the configured Site");
  }
  bundle_.emplace(
      load_runtime_map_bundle(runtime_->active.artifacts.manifest));
  require_consistent_runtime(*runtime_, *bundle_);
  bundle_->activation_generation =
      static_cast<std::uint64_t>(runtime_->generation);
}

HttpResponse MapHttpService::handle_request(const HttpRequest& request) const {
  const bool read_path =
      request.path == "/healthz" ||
      request.path == "/api/v1/maps/current" ||
      request.path == "/api/v1/maps/current/ui-map" ||
      request.path == "/api/v1/maps/current/locations";
  const bool validation_path =
      request.path == "/api/v1/maps/validate";
  if (read_path && request.method != "GET") {
    return json_response(
        405, error_envelope("METHOD_NOT_ALLOWED", "Map read APIs require GET"));
  }
  if (validation_path && request.method != "POST") {
    return json_response(
        405,
        error_envelope("METHOD_NOT_ALLOWED", "Map validate API requires POST"));
  }
  if (validation_path) {
    if (request.body.size() > kMaxValidationBodyBytes) {
      return json_response(
          413, error_envelope("PAYLOAD_TOO_LARGE",
                              "Map validation body exceeds 4 MiB"));
    }
    if (!accepts_json_content_type(request.headers)) {
      return json_response(
          415,
          error_envelope("UNSUPPORTED_MEDIA_TYPE",
                         "Map validation requires application/json"));
    }
    return json_response(
        200,
        success_envelope(validate_source_map(request.body,
                                             configured_site_code_)));
  }
  if (request.method == "GET" && request.path == "/healthz") {
    Json health{{"service", "map-service"},
                {"health", has_active_map() ? "ok" : "degraded"},
                {"activeMapLoaded", has_active_map()}};
    if (runtime_) {
      health.update(runtime_summary(*runtime_));
    }
    return json_response(200, success_envelope(std::move(health)));
  }
  if (read_path && request.path != "/healthz" && !has_active_map()) {
    return json_response(
        404,
        error_envelope("MAP_RUNTIME_NOT_FOUND",
                       "Site has no active runtime map"));
  }
  if (request.method == "GET" &&
      request.path == "/api/v1/maps/current") {
    return json_response(200, success_envelope(runtime_summary(*runtime_)));
  }
  if (request.method == "GET" &&
      request.path == "/api/v1/maps/current/ui-map") {
    Json data{{"runtime", runtime_summary(*runtime_)},
              {"uiMap", Json::parse(bundle_->ui_map_json())}};
    return json_response(200, success_envelope(std::move(data)));
  }
  if (request.method == "GET" &&
      request.path == "/api/v1/maps/current/locations") {
    try {
      const auto filters = parse_query(request.query);
      const auto selected_enabled = enabled_filter(filters);
      const auto selected_type = filters.find("type");
      const auto selected_floor = filters.find("floorCode");
      Json items = Json::array();
      for (const auto& location : bundle_->locations()) {
        const auto* node = bundle_->node_by_location_code(location.code);
        if (node == nullptr) {
          throw std::runtime_error("strict bundle location has no waypoint node");
        }
        if (selected_type != filters.end() &&
            selected_type->second != location.type) {
          continue;
        }
        if (selected_floor != filters.end() &&
            selected_floor->second != node->floor_code) {
          continue;
        }
        if (selected_enabled && *selected_enabled != location.enabled) {
          continue;
        }
        items.push_back(Json{{"locationId", location.code},
                             {"code", location.code},
                             {"name", location.name},
                             {"type", location.type},
                             {"floorCode", node->floor_code},
                             {"x", node->source_x},
                             {"y", node->source_y},
                             {"enabled", location.enabled},
                             {"waypointCode", location.waypoint_code}});
      }
      return json_response(200,
                           success_envelope(Json{{"items", std::move(items)}}));
    } catch (const std::invalid_argument& error) {
      return json_response(400,
                           error_envelope("VALIDATION_ERROR", error.what()));
    }
  }
  return json_response(404,
                       error_envelope("NOT_FOUND", "Map route not found"));
}

bool MapHttpService::has_active_map() const noexcept {
  return runtime_.has_value() && bundle_.has_value();
}

const RuntimeMapBundle& MapHttpService::runtime_map() const {
  if (!bundle_) {
    throw std::logic_error("map service has no active runtime map");
  }
  return *bundle_;
}

const MapRuntimeState& MapHttpService::runtime_state() const {
  if (!runtime_) {
    throw std::logic_error("map service has no active runtime map");
  }
  return *runtime_;
}

}  // namespace amr
