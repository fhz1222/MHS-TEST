#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "amr/map_http_service.hpp"
#include "amr/runtime_map.hpp"

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <typename Operation>
void expect_rejected(Operation operation, const std::string& reason) {
  try {
    operation();
  } catch (const std::exception&) {
    return;
  }
  throw std::runtime_error("map HTTP service accepted " + reason);
}

fs::path bundle_directory() {
  return fs::path(AMR_SOURCE_ROOT) / "examples/maps/compiled/mvp-simple";
}

fs::path source_map_path() {
  return fs::path(AMR_SOURCE_ROOT) / "examples/maps/mvp-simple-map.json";
}

std::string read_file(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("failed to open " + path.string());
  }
  std::ostringstream payload;
  payload << input.rdbuf();
  if (!input.good() && !input.eof()) {
    throw std::runtime_error("failed to read " + path.string());
  }
  return payload.str();
}

amr::MapRuntimeState runtime_state() {
  const auto bundle = amr::load_runtime_map_bundle(
      bundle_directory() / "manifest.json");
  amr::MapVersionMetadata active;
  active.map_version_id = "map-version-demo";
  active.site_code = bundle.site_code;
  active.version = bundle.map_version;
  active.status = "PUBLISHED";
  active.source_sha256 = bundle.source_sha256;
  active.compiler_version = bundle.compiler_version;
  active.manifest_sha256 = bundle.manifest_sha256;
  active.artifacts.manifest = bundle.artifacts.manifest.string();
  active.artifacts.rmf = bundle.artifacts.rmf_nav_graph.string();
  active.artifacts.vda5050 = bundle.artifacts.vda5050_mapping.string();
  active.artifacts.ui = bundle.artifacts.ui_map.string();
  active.artifacts.gazebo = bundle.artifacts.gazebo_world.string();
  return amr::MapRuntimeState{std::move(active), std::nullopt, 7};
}

Json response_json(const amr::HttpResponse& response) {
  expect(response.content_type == "application/json",
         "map endpoint must return JSON");
  return Json::parse(response.body);
}

amr::HttpResponse request(const amr::MapHttpService& service,
                          const std::string& method,
                          const std::string& path,
                          const std::string& query = {}) {
  amr::HttpRequest value{method, path, ""};
  value.query = query;
  return service.handle_request(value);
}

amr::HttpResponse validation_request(
    const amr::MapHttpService& service, const std::string& body,
    const std::string& content_type = "application/json",
    const std::string& method = "POST") {
  amr::HttpRequest value{method, "/api/v1/maps/validate", body};
  if (!content_type.empty()) {
    value.headers["content-type"] = content_type;
  }
  return service.handle_request(value);
}

bool has_issue(const Json& data, const std::string& code,
               const std::string& path) {
  for (const auto& issue : data.at("issues")) {
    if (issue.at("code") == code && issue.at("path") == path) {
      return true;
    }
  }
  return false;
}

void test_runtime_identity_and_ui_map() {
  const amr::MapHttpService service("SITE_DEMO", runtime_state());

  const auto health = request(service, "GET", "/healthz");
  expect(health.status == 200, "health endpoint failed");
  const auto health_data = response_json(health).at("data");
  expect(health_data.at("health") == "ok" &&
             health_data.at("service") == "map-service" &&
             health_data.at("activationGeneration") == 7,
         "health endpoint lost runtime identity");

  const auto current = request(service, "GET", "/api/v1/maps/current");
  expect(current.status == 200, "current map endpoint failed");
  const auto current_data = response_json(current).at("data");
  expect(current_data.at("mapVersionId") == "map-version-demo" &&
             current_data.at("siteCode") == "SITE_DEMO" &&
             current_data.at("mapVersion") == "0.1.0" &&
             current_data.at("status") == "PUBLISHED" &&
             current_data.at("activationGeneration") == 7 &&
             current_data.at("uiMapUrl") ==
                 "/api/v1/maps/current/ui-map",
         "current map response has incomplete anchors");

  const auto ui = request(service, "GET", "/api/v1/maps/current/ui-map");
  expect(ui.status == 200, "current UI map endpoint failed");
  const auto ui_data = response_json(ui).at("data");
  expect(ui_data.at("runtime").at("manifestSha256") ==
             current_data.at("manifestSha256"),
         "UI map runtime anchor drifted");
  const auto& ui_map = ui_data.at("uiMap");
  expect(ui_map.at("schemaVersion") == "mhs.ui-map/v1" &&
             ui_map.at("site").at("code") == "SITE_DEMO" &&
             ui_map.at("floors").size() == 2 &&
             ui_map.at("waypoints").size() == 6 &&
             ui_map.at("sourceLanes").size() == 5 &&
             ui_map.at("directedLanes").size() == 10 &&
             ui_map.at("locations").size() == 3,
         "UI map response is not the validated compiler read model");
}

void test_location_filters_and_errors() {
  const amr::MapHttpService service("SITE_DEMO", runtime_state());
  const auto all = request(service, "GET",
                           "/api/v1/maps/current/locations");
  expect(all.status == 200 &&
             response_json(all).at("data").at("items").size() == 3,
         "location endpoint lost active locations");

  const auto floor = request(service, "GET",
                             "/api/v1/maps/current/locations",
                             "floorCode=F1&enabled=true");
  const auto floor_items = response_json(floor).at("data").at("items");
  expect(floor.status == 200 && floor_items.size() == 2,
         "floor/enabled location filters are wrong");
  for (const auto& item : floor_items) {
    expect(item.at("floorCode") == "F1" && item.at("enabled") == true &&
               item.contains("waypointCode") && item.contains("x") &&
               item.contains("y"),
           "filtered location has incomplete map coordinates");
  }

  const auto charger = request(service, "GET",
                               "/api/v1/maps/current/locations",
                               "type=CHARGER");
  const auto charger_items = response_json(charger).at("data").at("items");
  expect(charger.status == 200 && charger_items.size() == 1 &&
             charger_items.at(0).at("type") == "CHARGER",
         "location type filter is wrong");

  const auto invalid = request(service, "GET",
                               "/api/v1/maps/current/locations",
                               "enabled=yes");
  expect(invalid.status == 400 &&
             response_json(invalid).at("error").at("code") ==
                 "VALIDATION_ERROR",
         "invalid location filter was not rejected");
  for (const auto& query : {"type=BOGUS", "type=", "floorCode=",
                            "enabled=%GG", "type=CHARGER&%74ype=CHARGER"}) {
    expect(request(service, "GET", "/api/v1/maps/current/locations",
                   query).status == 400,
           "malformed location filter was not rejected: " +
               std::string(query));
  }
  const auto encoded = request(service, "GET",
                               "/api/v1/maps/current/locations",
                               "type=%43HARGER");
  expect(encoded.status == 200 &&
             response_json(encoded).at("data").at("items").size() == 1,
         "percent-encoded location filter was not decoded");
  expect(request(service, "POST", "/api/v1/maps/current").status == 405,
         "map read endpoint accepted a write method");
  expect(request(service, "GET", "/api/v1/maps/missing").status == 404,
         "unknown map route was not rejected");
}

void test_rejects_inconsistent_runtime_identity() {
  {
    auto runtime = runtime_state();
    runtime.generation = 0;
    expect_rejected([&] { amr::MapHttpService service("SITE_DEMO", runtime); },
                    "an inactive generation");
  }
  {
    auto runtime = runtime_state();
    runtime.active.status = "VALIDATED";
    expect_rejected([&] { amr::MapHttpService service("SITE_DEMO", runtime); },
                    "a non-runnable catalog status");
  }
  {
    auto runtime = runtime_state();
    runtime.active.manifest_sha256 = std::string(64, '0');
    expect_rejected([&] { amr::MapHttpService service("SITE_DEMO", runtime); },
                    "a database/manifest checksum mismatch");
  }
  {
    auto runtime = runtime_state();
    runtime.active.artifacts.ui =
        (bundle_directory() / "vda5050-map.json").string();
    expect_rejected([&] { amr::MapHttpService service("SITE_DEMO", runtime); },
                    "a database/manifest artifact path mismatch");
  }
  expect_rejected(
      [&] { amr::MapHttpService service("OTHER_SITE", runtime_state()); },
      "a runtime from another configured Site");
  expect_rejected(
      [&] { amr::MapHttpService service("", std::nullopt); },
      "an empty configured Site");
}

void test_accepts_archived_catalog_version_selected_as_active() {
  auto runtime = runtime_state();
  runtime.active.status = "ARCHIVED";
  const amr::MapHttpService service("SITE_DEMO", runtime);
  const auto current = request(service, "GET", "/api/v1/maps/current");
  expect(current.status == 200 &&
             response_json(current).at("data").at("status") == "ARCHIVED",
         "ACTIVE pointer was incorrectly subordinated to catalog status");
}

void test_reports_missing_runtime_without_serving_artifacts() {
  const amr::MapHttpService service("SITE_DEMO", std::nullopt);
  const auto health = request(service, "GET", "/healthz");
  expect(health.status == 200 &&
             response_json(health).at("data").at("activeMapLoaded") == false &&
             response_json(health).at("data").at("health") == "degraded",
         "map service did not report its empty runtime state");
  for (const auto& path : {"/api/v1/maps/current",
                           "/api/v1/maps/current/ui-map",
                           "/api/v1/maps/current/locations"}) {
    const auto response = request(service, "GET", path);
    expect(response.status == 404 &&
               response_json(response).at("error").at("code") ==
                   "MAP_RUNTIME_NOT_FOUND",
           "map service did not fail closed without an active map");
  }
}

void test_validates_source_map_and_returns_canonical_identity() {
  const amr::MapHttpService service("SITE_DEMO", runtime_state());
  const auto source = read_file(source_map_path());
  const auto parsed = amr::parse_and_validate_unified_map_json(source);
  expect(parsed.valid(), "source fixture is not valid");

  const auto response = validation_request(service, source);
  expect(response.status == 200, "valid map validation endpoint failed");
  const auto envelope = response_json(response);
  expect(envelope.at("success") == true && envelope.at("error").is_null() &&
             envelope.at("requestId").is_string(),
         "validation response lost the standard success envelope");
  const auto data = envelope.at("data");
  expect(data.at("valid") == true && data.at("issues").is_array() &&
             data.at("canonicalSource") == parsed.canonical_source_json &&
             data.at("sourceSha256") ==
                 amr::sha256_hex(parsed.canonical_source_json) &&
             data.at("compilerVersion") == amr::kMapCompilerVersion,
         "valid map response lost its canonical source identity");

  const auto with_charset = validation_request(
      service, source, "Application/JSON; charset=\"UTF-8\"");
  expect(with_charset.status == 200 &&
             response_json(with_charset).at("data").at("valid") == true,
         "JSON Content-Type with UTF-8 charset was rejected");

  auto warning_source = Json::parse(source);
  warning_source.at("lanes").at(0).at("length") = 10.0;
  const auto warning_response = validation_request(service,
                                                   warning_source.dump());
  const auto warning_data = response_json(warning_response).at("data");
  expect(warning_response.status == 200 && warning_data.at("valid") == true &&
             warning_data.at("canonicalSource").is_string() &&
             warning_data.at("sourceSha256") == amr::sha256_hex(
                 warning_data.at("canonicalSource").get<std::string>()) &&
             has_issue(warning_data, "LANE_LENGTH_MISMATCH",
                       "/lanes/0/length"),
         "warning-only validation did not preserve canonical export identity");
  expect(warning_data.at("issues").at(0).at("severity") == "WARNING",
         "warning-only validation changed issue severity");
}

void test_reports_invalid_source_without_export_identity() {
  const amr::MapHttpService service("SITE_DEMO", runtime_state());
  auto source = Json::parse(read_file(source_map_path()));
  source.at("lanes").at(0).at("to") = "MISSING-WAYPOINT";

  const auto response = validation_request(service, source.dump());
  expect(response.status == 200,
         "domain-invalid source map did not return HTTP 200");
  const auto data = response_json(response).at("data");
  expect(data.at("valid") == false &&
             data.at("canonicalSource").is_null() &&
             data.at("sourceSha256").is_null() &&
             has_issue(data, "UNKNOWN_WAYPOINT", "/lanes/0/to"),
         "invalid source map returned export identity or lost its issue");

  const auto empty = validation_request(service, "");
  const auto empty_data = response_json(empty).at("data");
  expect(empty.status == 200 && empty_data.at("valid") == false &&
             has_issue(empty_data, "INVALID_JSON", "/"),
         "empty JSON body was not returned as an invalid map result");

  auto duplicate_source = read_file(source_map_path());
  const std::string schema = "\"schemaVersion\": \"mhs.map/v1\",";
  const auto schema_position = duplicate_source.find(schema);
  expect(schema_position != std::string::npos,
         "source fixture has no schemaVersion field");
  duplicate_source.insert(schema_position + schema.size(),
                          "\n  " + schema);
  const auto duplicate_data = response_json(
      validation_request(service, duplicate_source)).at("data");
  expect(duplicate_data.at("valid") == false &&
             duplicate_data.at("canonicalSource").is_null() &&
             duplicate_data.at("sourceSha256").is_null() &&
             has_issue(duplicate_data, "DUPLICATE_JSON_KEY", "/"),
         "duplicate JSON key did not fail closed at the validation endpoint");
}

void test_enforces_validation_site_scope() {
  const amr::MapHttpService service("SITE_DEMO", runtime_state());
  auto source = Json::parse(read_file(source_map_path()));
  source.at("site").at("code") = "OTHER_SITE";
  source.at("lanes").at(0).at("to") = "MISSING-WAYPOINT";

  const auto response = validation_request(service, source.dump());
  const auto data = response_json(response).at("data");
  expect(response.status == 200 && data.at("valid") == false &&
             data.at("canonicalSource").is_null() &&
             data.at("sourceSha256").is_null() &&
             has_issue(data, "SITE_SCOPE_MISMATCH", "/site/code") &&
             has_issue(data, "UNKNOWN_WAYPOINT", "/lanes/0/to"),
         "cross-Site invalid source validation was not fenced");

  auto issue_heavy = source;
  issue_heavy.at("floors") = Json::array();
  for (std::size_t index = 0U; index < 256U; ++index) {
    issue_heavy.at("floors").push_back(Json::object());
  }
  const auto capped = response_json(
      validation_request(service, issue_heavy.dump())).at("data");
  expect(capped.at("issues").size() == 256U &&
             capped.at("issues").back().at("code") ==
                 "ISSUE_LIMIT_EXCEEDED" &&
             has_issue(capped, "SITE_SCOPE_MISMATCH", "/site/code"),
         "Site fencing exceeded or displaced the stable validation issue cap");
}

void test_validation_is_available_without_active_runtime() {
  const amr::MapHttpService service("SITE_DEMO", std::nullopt);
  const auto response = validation_request(service, read_file(source_map_path()));
  expect(response.status == 200 &&
             response_json(response).at("data").at("valid") == true,
         "stateless validation incorrectly depends on an ACTIVE map");
  expect(request(service, "GET", "/api/v1/maps/current").status == 404,
         "stateless validation changed missing-runtime read semantics");
}

void test_validation_http_boundaries() {
  const amr::MapHttpService service("SITE_DEMO", runtime_state());
  const auto source = read_file(source_map_path());

  for (const auto& content_type : {std::string{}, std::string("text/plain"),
                                   std::string("application/json; version=1"),
                                   std::string("application/json; charset=latin1")}) {
    const auto response = validation_request(service, source, content_type);
    expect(response.status == 415 &&
               response_json(response).at("error").at("code") ==
                   "UNSUPPORTED_MEDIA_TYPE",
           "unsupported validation Content-Type was accepted");
  }

  const std::string oversized(4U * 1024U * 1024U + 1U, ' ');
  const auto too_large = validation_request(service, oversized);
  expect(too_large.status == 413 &&
             response_json(too_large).at("error").at("code") ==
                 "PAYLOAD_TOO_LARGE",
         "oversized validation body was not rejected");
  expect(validation_request(service, source, "application/json", "GET").status ==
             405,
         "validation endpoint accepted GET");
  expect(validation_request(service, source, "application/json", "PUT").status ==
             405,
         "validation endpoint accepted PUT");
}

}  // namespace

int main() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"runtime identity and UI map", test_runtime_identity_and_ui_map},
      {"location filters and errors", test_location_filters_and_errors},
      {"runtime identity rejection", test_rejects_inconsistent_runtime_identity},
      {"archived catalog active runtime",
       test_accepts_archived_catalog_version_selected_as_active},
      {"missing runtime", test_reports_missing_runtime_without_serving_artifacts},
      {"source validation canonical identity",
       test_validates_source_map_and_returns_canonical_identity},
      {"invalid source validation",
       test_reports_invalid_source_without_export_identity},
      {"validation Site scope", test_enforces_validation_site_scope},
      {"validation without active runtime",
       test_validation_is_available_without_active_runtime},
      {"validation HTTP boundaries", test_validation_http_boundaries},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_http_service_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map HTTP service test failed: " << error.what() << '\n';
    return 1;
  }
  std::cout << tests.size() << " map HTTP service tests passed\n";
  return 0;
}
