#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "amr/map_compiler.hpp"
#include "amr/postgres_repository.hpp"

namespace {

using amr::MapArtifactSet;
using amr::MapCompileOptions;
using amr::MapParseResult;
using amr::MapValidationIssue;
using amr::MapValidationResult;
using amr::UnifiedMap;
using Json = nlohmann::json;

class CommaSeparatedNumpunct : public std::numpunct<char> {
 protected:
  char do_decimal_point() const override { return ','; }
  char do_thousands_sep() const override { return '_'; }
  std::string do_grouping() const override { return "\3"; }
};

class ScopedGlobalLocale {
 public:
  ScopedGlobalLocale() : original_(std::locale()) {}
  ScopedGlobalLocale(const ScopedGlobalLocale&) = delete;
  ScopedGlobalLocale& operator=(const ScopedGlobalLocale&) = delete;
  ~ScopedGlobalLocale() { std::locale::global(original_); }

 private:
  std::locale original_;
};

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class ScriptedMapSqlExecutor final : public amr::SqlExecutor {
 public:
  std::vector<amr::SqlStatement> executed;
  std::vector<amr::SqlStatement> query_calls;
  std::vector<amr::SqlStatement> query_one_calls;
  std::vector<std::string> trace;
  std::map<std::string, std::vector<amr::SqlRow>> rows;
  std::map<std::string, amr::SqlRow> one_rows;

  void run_in_transaction(
      const std::function<void()>& operation) override {
    executed.push_back({"transaction.begin", "BEGIN", {}});
    trace.push_back("transaction.begin");
    try {
      operation();
      executed.push_back({"transaction.commit", "COMMIT", {}});
      trace.push_back("transaction.commit");
    } catch (...) {
      executed.push_back({"transaction.rollback", "ROLLBACK", {}});
      trace.push_back("transaction.rollback");
      throw;
    }
  }

  void execute(const amr::SqlStatement& statement) override {
    executed.push_back(statement);
    trace.push_back(statement.name);
  }

  std::optional<amr::SqlRow> query_one(
      const amr::SqlStatement& statement) override {
    query_one_calls.push_back(statement);
    trace.push_back(statement.name);
    const auto found = one_rows.find(statement.name);
    if (found == one_rows.end()) {
      return std::nullopt;
    }
    return found->second;
  }

  std::vector<amr::SqlRow> query(
      const amr::SqlStatement& statement) override {
    query_calls.push_back(statement);
    trace.push_back(statement.name);
    const auto found = rows.find(statement.name);
    if (found == rows.end()) {
      return {};
    }
    return found->second;
  }
};

amr::SqlRow sql_row(
    std::initializer_list<std::pair<const std::string, std::string>> columns) {
  amr::SqlRow row;
  row.columns = columns;
  return row;
}

void put_metadata_columns(amr::SqlRow& row,
                          const amr::MapBundleIdentity& identity,
                          const std::string& status,
                          const std::string& prefix = "") {
  row.columns[prefix + "map_version_id"] = identity.map_version_id;
  row.columns[prefix + "site_code"] = identity.site_code;
  row.columns[prefix + "version"] = identity.version;
  row.columns[prefix + "status"] = status;
  row.columns[prefix + "source_sha256"] = identity.source_sha256;
  row.columns[prefix + "compiler_version"] = identity.compiler_version;
  row.columns[prefix + "manifest_sha256"] = identity.manifest_sha256;
  row.columns[prefix + "manifest_artifact_uri"] =
      identity.artifacts.manifest;
  row.columns[prefix + "rmf_artifact_uri"] = identity.artifacts.rmf;
  row.columns[prefix + "vda_artifact_uri"] = identity.artifacts.vda5050;
  row.columns[prefix + "ui_artifact_uri"] = identity.artifacts.ui;
  row.columns[prefix + "gazebo_artifact_uri"] = identity.artifacts.gazebo;
}

amr::SqlRow metadata_row(const amr::MapBundleIdentity& identity,
                         const std::string& status) {
  amr::SqlRow row;
  put_metadata_columns(row, identity, status);
  return row;
}

amr::SqlRow runtime_row(
    const amr::MapBundleIdentity& active, const std::string& active_status,
    const std::int64_t generation,
    const std::optional<amr::MapBundleIdentity>& previous = std::nullopt,
    const std::string& previous_status = "ARCHIVED") {
  amr::SqlRow row;
  row.columns["generation"] = std::to_string(generation);
  row.columns["runtime_manifest_sha256"] = active.manifest_sha256;
  put_metadata_columns(row, active, active_status, "active_");
  if (previous) {
    row.columns["previous_map_version_id"] = previous->map_version_id;
    put_metadata_columns(row, *previous, previous_status, "previous_");
  } else {
    row.columns["previous_map_version_id"] = "";
  }
  return row;
}

amr::MapBundleIdentity bundle_identity(const std::string& version,
                                       const std::string& id,
                                       const char digest_character) {
  const std::string root = "/artifacts/SITE_DEMO/" + version;
  return {"SITE_DEMO",
          id,
          version,
          std::string(64, digest_character),
          "mhs-map-compiler/0.2.0",
          std::string(64, digest_character == 'f' ? 'e' : 'f'),
          {root + "/rmf-nav-graph.yaml", root + "/vda5050-map.json",
           root + "/ui-map.json", root + "/gazebo-world.sdf",
           root + "/manifest.json"}};
}

amr::MapCatalogIdentity catalog_identity(
    const amr::MapBundleIdentity& identity) {
  return {identity.map_version_id, identity.source_sha256,
          identity.manifest_sha256};
}

amr::MapActiveCatalogIdentity active_catalog_identity(
    const amr::MapBundleIdentity& identity,
    const std::int64_t generation) {
  amr::MapActiveCatalogIdentity result;
  result.map_version_id = identity.map_version_id;
  result.source_sha256 = identity.source_sha256;
  result.manifest_sha256 = identity.manifest_sha256;
  result.activation_generation = generation;
  return result;
}

bool statement_called(const std::vector<amr::SqlStatement>& statements,
                      const std::string& name) {
  return std::any_of(statements.begin(), statements.end(),
                     [&](const auto& statement) {
                       return statement.name == name;
                     });
}

std::size_t trace_index(const std::vector<std::string>& trace,
                        const std::string& name) {
  const auto found = std::find(trace.begin(), trace.end(), name);
  if (found == trace.end()) {
    throw std::runtime_error("missing SQL trace entry " + name);
  }
  return static_cast<std::size_t>(std::distance(trace.begin(), found));
}

const amr::SqlStatement& statement_named(
    const std::vector<amr::SqlStatement>& statements,
    const std::string& name) {
  const auto found = std::find_if(
      statements.begin(), statements.end(), [&](const auto& statement) {
        return statement.name == name;
      });
  if (found == statements.end()) {
    throw std::runtime_error("missing SQL statement " + name);
  }
  return *found;
}

std::string read_text(const std::filesystem::path& path) {
  std::ifstream input(path);
  if (!input) {
    throw std::runtime_error("cannot read " + path.string());
  }
  std::ostringstream out;
  out << input.rdbuf();
  return out.str();
}

std::string sample_map_json() {
  const auto source_root =
      std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
  const std::vector<std::filesystem::path> candidates{
      source_root / "examples/maps/mvp-simple-map.json",
      std::filesystem::current_path() / "examples/maps/mvp-simple-map.json",
      std::filesystem::current_path() /
          "../../examples/maps/mvp-simple-map.json",
  };
  for (const auto& candidate : candidates) {
    if (std::filesystem::is_regular_file(candidate)) {
      return read_text(candidate);
    }
  }
  throw std::runtime_error("cannot locate examples/maps/mvp-simple-map.json");
}

std::string golden_artifact_text(const std::string& name) {
  const auto source_root =
      std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
  const auto relative =
      std::filesystem::path("examples/maps/compiled/mvp-simple") / name;
  const std::vector<std::filesystem::path> candidates{
      source_root / relative,
      std::filesystem::current_path() / relative,
      std::filesystem::current_path() / "../../" / relative,
  };
  for (const auto& candidate : candidates) {
    if (std::filesystem::is_regular_file(candidate)) {
      return read_text(candidate);
    }
  }
  throw std::runtime_error("cannot locate golden map artifact " + name);
}

std::string replace_once(std::string text, const std::string& from,
                         const std::string& to) {
  const auto position = text.find(from);
  if (position == std::string::npos) {
    throw std::runtime_error("test fixture does not contain: " + from);
  }
  text.replace(position, from.size(), to);
  return text;
}

bool has_issue(const MapValidationResult& result, const std::string& code) {
  return std::any_of(result.issues.begin(), result.issues.end(),
                     [&](const MapValidationIssue& issue) {
                       return issue.code == code;
                     });
}

bool has_issue(const MapValidationResult& result, const std::string& code,
               const std::string& path) {
  return std::any_of(result.issues.begin(), result.issues.end(),
                     [&](const MapValidationIssue& issue) {
                       return issue.code == code && issue.path == path;
                     });
}

void expect_issue(const MapValidationResult& result, const std::string& code) {
  expect(!result.valid(), "validation unexpectedly succeeded; expected " + code);
  expect(has_issue(result, code), "missing validation issue " + code);
}

void expect_issue(const MapValidationResult& result, const std::string& code,
                  const std::string& path) {
  expect(!result.valid(), "validation unexpectedly succeeded; expected " + code);
  expect(has_issue(result, code, path),
         "missing validation issue " + code + " at " + path);
}

UnifiedMap parsed_sample() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(sample_map_json());
  expect(parsed.valid(), "the checked-in MVP sample map must be valid");
  expect(parsed.map.has_value(), "valid sample did not produce a map");
  return *parsed.map;
}

MapCompileOptions compile_options() {
  MapCompileOptions options;
  options.rmf_building_name = "mhs_demo";
  options.rmf_level_name = "mvp_simple";
  options.gazebo_world_name = "mvp_simple";
  options.floor_elevation_y_scale = 1.0;
  return options;
}

void expect_artifacts_equal(const MapArtifactSet& left,
                            const MapArtifactSet& right) {
  expect(left.rmf_nav_graph_yaml == right.rmf_nav_graph_yaml,
         "RMF graph is not deterministic");
  expect(left.vda5050_mapping_json == right.vda5050_mapping_json,
         "VDA5050 mapping is not deterministic");
  expect(left.ui_map_json == right.ui_map_json,
         "UI map is not deterministic");
  expect(left.gazebo_world_sdf == right.gazebo_world_sdf,
         "Gazebo world is not deterministic");
  expect(left.manifest_json == right.manifest_json,
         "artifact manifest is not deterministic");
}

void test_valid_sample_and_canonical_source() {
  const auto payload = sample_map_json();
  const MapParseResult parsed =
      amr::parse_and_validate_unified_map_json(payload);
  expect(parsed.valid(), "MVP sample map failed validation");
  expect(parsed.validation.issues.empty(),
         "MVP sample map produced validation issues");
  expect(parsed.map->schema_version == "mhs.map/v1",
         "sample schemaVersion was not parsed");
  expect(parsed.map->site.code == "SITE_DEMO", "sample site was not parsed");
  expect(parsed.map->floors.size() == 2, "sample must have two floors");
  expect(parsed.map->waypoints.size() == 6,
         "sample must have six waypoints");
  expect(parsed.map->lanes.size() == 5, "sample must have five source lanes");
  expect(parsed.map->locations.size() == 3,
         "sample must have three locations");
  expect(!parsed.canonical_source_json.empty(),
         "valid parsing must return canonical source JSON");
  expect(parsed.canonical_source_json ==
             amr::canonical_unified_map_json(*parsed.map),
         "parse result and public canonicalizer disagree");

  const auto reparsed = amr::parse_and_validate_unified_map_json(
      parsed.canonical_source_json);
  expect(reparsed.valid(), "canonical source JSON is not parseable");
  expect(reparsed.canonical_source_json == parsed.canonical_source_json,
         "canonicalization is not idempotent");
}

void test_strict_json_schema_errors() {
  const auto sample = sample_map_json();

  expect_issue(amr::parse_and_validate_unified_map_json("[").validation,
               "INVALID_JSON");
  expect_issue(amr::parse_and_validate_unified_map_json("[]").validation,
               "ROOT_NOT_OBJECT", "/");
  expect_issue(amr::parse_and_validate_unified_map_json("{}").validation,
               "MISSING_FIELD", "/schemaVersion");

  const auto unknown = replace_once(sample, "{", "{\n  \"unexpected\": true,");
  expect_issue(amr::parse_and_validate_unified_map_json(unknown).validation,
               "UNKNOWN_FIELD", "/unexpected");

  const auto wrong_type = replace_once(
      sample, "\"timezone\": \"Asia/Shanghai\"", "\"timezone\": 42");
  expect_issue(amr::parse_and_validate_unified_map_json(wrong_type).validation,
               "TYPE_MISMATCH", "/site/timezone");

  const auto duplicate_key = replace_once(
      sample, "\"schemaVersion\": \"mhs.map/v1\",",
      "\"schemaVersion\": \"mhs.map/v1\",\n"
      "  \"schemaVersion\": \"mhs.map/v1\",");
  expect_issue(
      amr::parse_and_validate_unified_map_json(duplicate_key).validation,
      "DUPLICATE_JSON_KEY");

  const auto unsupported_schema = replace_once(
      sample, "\"schemaVersion\": \"mhs.map/v1\"",
      "\"schemaVersion\": \"mhs.map/v2\"");
  expect_issue(
      amr::parse_and_validate_unified_map_json(unsupported_schema).validation,
      "UNSUPPORTED_SCHEMA_VERSION", "/schemaVersion");
}

std::string nested_json(const std::size_t depth) {
  std::string payload(depth, '[');
  payload += "0";
  payload.append(depth, ']');
  return payload;
}

std::string flat_null_array(const std::size_t values) {
  std::string payload;
  payload.reserve(values * 5U + 2U);
  payload.push_back('[');
  for (std::size_t index = 0U; index < values; ++index) {
    if (index != 0U) {
      payload.push_back(',');
    }
    payload += "null";
  }
  payload.push_back(']');
  return payload;
}

std::string properties_with_size(const std::size_t serialized_size) {
  constexpr std::size_t framing_size = 8U;
  expect(serialized_size >= framing_size,
         "properties test payload is smaller than its JSON framing");
  return "{\"v\":\"" +
         std::string(serialized_size - framing_size, 'x') + "\"}";
}

void test_json_and_collection_complexity_limits() {
  const auto depth_boundary =
      amr::parse_and_validate_unified_map_json(nested_json(32U));
  expect(!has_issue(depth_boundary.validation, "JSON_DEPTH_LIMIT_EXCEEDED"),
         "legal JSON depth boundary was rejected");
  expect_issue(
      amr::parse_and_validate_unified_map_json(nested_json(33U)).validation,
      "JSON_DEPTH_LIMIT_EXCEEDED", "/");

  const auto event_boundary = amr::parse_and_validate_unified_map_json(
      flat_null_array(249998U));
  expect(!has_issue(event_boundary.validation, "JSON_EVENT_LIMIT_EXCEEDED"),
         "legal JSON parse-event boundary was rejected");
  expect_issue(amr::parse_and_validate_unified_map_json(
                   flat_null_array(249999U)).validation,
               "JSON_EVENT_LIMIT_EXCEEDED", "/");

  const std::vector<std::pair<std::string, std::size_t>> limits{
      {"floors", 256U},
      {"waypoints", 20000U},
      {"lanes", 40000U},
      {"locations", 20000U},
  };
  for (const auto& [key, limit] : limits) {
    auto source = Json::parse(sample_map_json());
    source[key] = Json::array();
    for (std::size_t index = 0U; index < limit; ++index) {
      source[key].push_back(nullptr);
    }
    const auto boundary =
        amr::parse_and_validate_unified_map_json(source.dump());
    expect(!has_issue(boundary.validation, "COLLECTION_LIMIT_EXCEEDED",
                      "/" + key),
           "legal collection boundary was rejected for " + key);
    source[key].push_back(nullptr);
    expect_issue(amr::parse_and_validate_unified_map_json(source.dump())
                     .validation,
                 "COLLECTION_LIMIT_EXCEEDED", "/" + key);
  }

  {
    UnifiedMap map;
    map.floors.resize(257U);
    expect_issue(amr::validate_unified_map(map),
                 "COLLECTION_LIMIT_EXCEEDED", "/floors");
  }
  {
    UnifiedMap map;
    map.waypoints.resize(20001U);
    expect_issue(amr::validate_unified_map(map),
                 "COLLECTION_LIMIT_EXCEEDED", "/waypoints");
  }
  {
    UnifiedMap map;
    map.lanes.resize(40001U);
    expect_issue(amr::validate_unified_map(map),
                 "COLLECTION_LIMIT_EXCEEDED", "/lanes");
  }
  {
    UnifiedMap map;
    map.locations.resize(20001U);
    expect_issue(amr::validate_unified_map(map),
                 "COLLECTION_LIMIT_EXCEEDED", "/locations");
  }
}

void test_properties_issue_and_canonical_source_limits() {
  constexpr std::size_t max_properties_bytes = 64U * 1024U;
  constexpr std::size_t max_total_properties_bytes = 1024U * 1024U;
  constexpr std::size_t max_canonical_source_bytes = 4U * 1024U * 1024U;

  auto single_boundary = parsed_sample();
  single_boundary.waypoints[0].properties_json =
      properties_with_size(max_properties_bytes);
  expect(!has_issue(amr::validate_unified_map(single_boundary),
                    "PROPERTIES_SIZE_LIMIT_EXCEEDED"),
         "legal per-properties byte boundary was rejected");
  single_boundary.waypoints[0].properties_json =
      properties_with_size(max_properties_bytes + 1U);
  expect_issue(amr::validate_unified_map(single_boundary),
               "PROPERTIES_SIZE_LIMIT_EXCEEDED",
               "/waypoints/0/properties");

  UnifiedMap total_boundary;
  total_boundary.waypoints.resize(max_total_properties_bytes /
                                  max_properties_bytes);
  for (auto& waypoint : total_boundary.waypoints) {
    waypoint.properties_json = properties_with_size(max_properties_bytes);
  }
  expect(!has_issue(amr::validate_unified_map(total_boundary),
                    "PROPERTIES_TOTAL_SIZE_LIMIT_EXCEEDED"),
         "legal total properties byte boundary was rejected");
  total_boundary.waypoints.push_back(total_boundary.waypoints.front());
  expect_issue(amr::validate_unified_map(total_boundary),
               "PROPERTIES_TOTAL_SIZE_LIMIT_EXCEEDED", "/");

  UnifiedMap issue_heavy;
  issue_heavy.floors.resize(256U);
  const auto capped = amr::validate_unified_map(issue_heavy);
  expect(capped.issues.size() == 256U &&
             capped.issues.back().code == "ISSUE_LIMIT_EXCEEDED" &&
             capped.issues.back().path == "/" &&
             capped.issues.back().severity == amr::MapIssueSeverity::Error,
         "validation issues were not deterministically capped at 256");

  auto canonical_boundary = parsed_sample();
  canonical_boundary.site.name = "x";
  const auto small_canonical =
      amr::canonical_unified_map_json(canonical_boundary);
  expect(small_canonical.size() < max_canonical_source_bytes,
         "canonical boundary fixture is already oversized");
  canonical_boundary.site.name.append(
      max_canonical_source_bytes - small_canonical.size(), 'x');
  const auto exact_canonical =
      amr::canonical_unified_map_json(canonical_boundary);
  expect(exact_canonical.size() == max_canonical_source_bytes &&
             amr::validate_unified_map(canonical_boundary).valid(),
         "legal canonical-source byte boundary was rejected");

  canonical_boundary.site.name.push_back('x');
  const auto oversized_source =
      amr::canonical_unified_map_json(canonical_boundary);
  const auto oversized =
      amr::parse_and_validate_unified_map_json(oversized_source);
  expect_issue(oversized.validation, "CANONICAL_SOURCE_TOO_LARGE", "/");
  expect(oversized.canonical_source_json.empty(),
         "oversized canonical source was returned to the caller");
  try {
    static_cast<void>(amr::compile_unified_map(canonical_boundary));
    throw std::runtime_error(
        "compiler accepted an oversized canonical map source");
  } catch (const std::invalid_argument& error) {
    expect(std::string(error.what()).find("CANONICAL_SOURCE_TOO_LARGE") !=
               std::string::npos,
           "compiler rejected oversized canonical source with an unstable "
           "error");
  }
}

void test_enum_validation() {
  auto map = parsed_sample();
  map.waypoints[0].type = "PORTAL";
  map.lanes[0].direction = "SIDEWAYS";
  map.lanes[1].type = "TUNNEL";
  map.locations[0].type = "BUFFER";

  const auto validation = amr::validate_unified_map(map);
  expect_issue(validation, "INVALID_ENUM", "/waypoints/0/type");
  expect(has_issue(validation, "INVALID_ENUM", "/lanes/0/direction"),
         "invalid lane direction was accepted");
  expect(has_issue(validation, "INVALID_ENUM", "/lanes/1/type"),
         "invalid lane type was accepted");
  expect(has_issue(validation, "INVALID_ENUM", "/locations/0/type"),
         "invalid location type was accepted");
}

void test_unique_identifiers() {
  {
    auto map = parsed_sample();
    map.floors[1].code = map.floors[0].code;
    expect_issue(amr::validate_unified_map(map), "DUPLICATE_FLOOR_CODE");
  }
  {
    auto map = parsed_sample();
    map.waypoints[1].code = map.waypoints[0].code;
    expect_issue(amr::validate_unified_map(map), "DUPLICATE_WAYPOINT_CODE");
  }
  {
    auto map = parsed_sample();
    map.waypoints[1].vda_node_id = map.waypoints[0].vda_node_id;
    expect_issue(amr::validate_unified_map(map), "DUPLICATE_VDA_NODE_ID");
  }
  {
    auto map = parsed_sample();
    map.waypoints[1].rmf_waypoint_name =
        map.waypoints[0].rmf_waypoint_name;
    expect_issue(amr::validate_unified_map(map),
                 "DUPLICATE_RMF_WAYPOINT_NAME");
  }
  {
    auto map = parsed_sample();
    map.lanes[1].vda_edge_id = map.lanes[0].vda_edge_id;
    expect_issue(amr::validate_unified_map(map), "DUPLICATE_VDA_EDGE_ID");
  }
  {
    auto map = parsed_sample();
    map.lanes[1].rmf_lane_name = map.lanes[0].rmf_lane_name;
    expect_issue(amr::validate_unified_map(map), "DUPLICATE_RMF_LANE_NAME");
  }
  {
    auto map = parsed_sample();
    map.locations[1].code = map.locations[0].code;
    expect_issue(amr::validate_unified_map(map), "DUPLICATE_LOCATION_CODE");
  }
}

void test_programmatic_required_fields_and_properties() {
  using MapEdit = std::function<void(UnifiedMap&)>;
  const auto expect_empty_value = [](const MapEdit& edit,
                                     const std::string& path) {
    auto map = parsed_sample();
    edit(map);
    expect_issue(amr::validate_unified_map(map), "EMPTY_VALUE", path);
  };

  expect_empty_value([](auto& map) { map.site.code.clear(); }, "/site/code");
  expect_empty_value([](auto& map) { map.site.name.clear(); }, "/site/name");
  expect_empty_value([](auto& map) { map.site.timezone.clear(); },
                     "/site/timezone");
  expect_empty_value([](auto& map) { map.map_version.version.clear(); },
                     "/mapVersion/version");
  expect_empty_value([](auto& map) { map.map_version.name.clear(); },
                     "/mapVersion/name");
  expect_empty_value(
      [](auto& map) { map.map_version.base_version = std::string{}; },
      "/mapVersion/baseVersion");
  expect_empty_value([](auto& map) { map.floors[0].code.clear(); },
                     "/floors/0/code");
  expect_empty_value([](auto& map) { map.floors[0].name.clear(); },
                     "/floors/0/name");
  expect_empty_value([](auto& map) { map.waypoints[0].code.clear(); },
                     "/waypoints/0/code");
  expect_empty_value([](auto& map) { map.waypoints[0].floor_code.clear(); },
                     "/waypoints/0/floorCode");
  expect_empty_value([](auto& map) { map.waypoints[0].vda_node_id.clear(); },
                     "/waypoints/0/vdaNodeId");
  expect_empty_value(
      [](auto& map) { map.waypoints[0].rmf_waypoint_name.clear(); },
      "/waypoints/0/rmfWaypointName");
  expect_empty_value([](auto& map) { map.lanes[0].from_waypoint_code.clear(); },
                     "/lanes/0/from");
  expect_empty_value([](auto& map) { map.lanes[0].to_waypoint_code.clear(); },
                     "/lanes/0/to");
  expect_empty_value([](auto& map) { map.lanes[0].vda_edge_id.clear(); },
                     "/lanes/0/vdaEdgeId");
  expect_empty_value([](auto& map) { map.lanes[0].rmf_lane_name.clear(); },
                     "/lanes/0/rmfLaneName");
  expect_empty_value([](auto& map) { map.locations[0].code.clear(); },
                     "/locations/0/code");
  expect_empty_value([](auto& map) { map.locations[0].name.clear(); },
                     "/locations/0/name");
  expect_empty_value([](auto& map) { map.locations[0].waypoint_code.clear(); },
                     "/locations/0/waypointCode");

  {
    auto map = parsed_sample();
    map.waypoints[0].type.clear();
    expect_issue(amr::validate_unified_map(map), "INVALID_ENUM",
                 "/waypoints/0/type");
  }
  {
    auto map = parsed_sample();
    map.lanes[0].direction.clear();
    expect_issue(amr::validate_unified_map(map), "INVALID_ENUM",
                 "/lanes/0/direction");
  }
  {
    auto map = parsed_sample();
    map.lanes[0].type.clear();
    expect_issue(amr::validate_unified_map(map), "INVALID_ENUM",
                 "/lanes/0/type");
  }
  {
    auto map = parsed_sample();
    map.locations[0].type.clear();
    expect_issue(amr::validate_unified_map(map), "INVALID_ENUM",
                 "/locations/0/type");
  }

  {
    auto map = parsed_sample();
    map.lanes[0].reverse_vda_edge_id.clear();
    expect_issue(amr::validate_unified_map(map), "EMPTY_VALUE",
                 "/lanes/0/reverseVdaEdgeId");
  }
  {
    auto map = parsed_sample();
    map.lanes[0].reverse_rmf_lane_name.clear();
    expect_issue(amr::validate_unified_map(map), "EMPTY_VALUE",
                 "/lanes/0/reverseRmfLaneName");
  }
  {
    auto map = parsed_sample();
    map.lanes[0].direction = "ONE_WAY";
    map.lanes[0].reverse_rmf_lane_name.clear();
    expect_issue(amr::validate_unified_map(map), "UNEXPECTED_REVERSE_ID",
                 "/lanes/0/reverseVdaEdgeId");
  }
  {
    auto map = parsed_sample();
    map.lanes[0].direction = "ONE_WAY";
    map.lanes[0].reverse_vda_edge_id.clear();
    expect_issue(amr::validate_unified_map(map), "UNEXPECTED_REVERSE_ID",
                 "/lanes/0/reverseRmfLaneName");
  }

  using PropertiesEdit =
      std::function<void(UnifiedMap&, const std::string&)>;
  const auto expect_invalid_properties = [](const PropertiesEdit& edit,
                                            const std::string& path) {
    for (const auto& payload : {std::string("[]"), std::string("{broken")}) {
      auto map = parsed_sample();
      edit(map, payload);
      expect_issue(amr::validate_unified_map(map), "INVALID_PROPERTIES", path);
    }
  };
  expect_invalid_properties(
      [](auto& map, const auto& value) {
        map.waypoints[0].properties_json = value;
      },
      "/waypoints/0/properties");
  expect_invalid_properties(
      [](auto& map, const auto& value) { map.lanes[0].properties_json = value; },
      "/lanes/0/properties");
  expect_invalid_properties(
      [](auto& map, const auto& value) {
        map.locations[0].properties_json = value;
      },
      "/locations/0/properties");
}

void test_numeric_database_contract_and_canonicalization() {
  using MapEdit = std::function<void(UnifiedMap&)>;
  const auto expect_numeric_issue = [](const MapEdit& edit,
                                       const std::string& code,
                                       const std::string& path) {
    auto map = parsed_sample();
    edit(map);
    expect_issue(amr::validate_unified_map(map), code, path);
  };

  expect_numeric_issue([](auto& map) { map.floors[0].elevation = 100000000.0; },
                       "NUMBER_OUT_OF_RANGE", "/floors/0/elevation");
  expect_numeric_issue([](auto& map) { map.waypoints[0].x = 100000000.0; },
                       "NUMBER_OUT_OF_RANGE", "/waypoints/0/x");
  expect_numeric_issue([](auto& map) { map.waypoints[0].y = -100000000.0; },
                       "NUMBER_OUT_OF_RANGE", "/waypoints/0/y");
  expect_numeric_issue([](auto& map) { map.waypoints[0].yaw = 1000000.0; },
                       "NUMBER_OUT_OF_RANGE", "/waypoints/0/yaw");
  expect_numeric_issue([](auto& map) { map.lanes[0].length = 100000000.0; },
                       "NUMBER_OUT_OF_RANGE", "/lanes/0/length");
  expect_numeric_issue(
      [](auto& map) { map.lanes[0].speed_limit = 10000.0; },
      "NUMBER_OUT_OF_RANGE", "/lanes/0/speedLimit");

  expect_numeric_issue([](auto& map) { map.floors[0].elevation = 0.00001; },
                       "NUMBER_PRECISION_LOSS", "/floors/0/elevation");
  expect_numeric_issue([](auto& map) { map.waypoints[0].x = 0.00001; },
                       "NUMBER_PRECISION_LOSS", "/waypoints/0/x");
  expect_numeric_issue([](auto& map) { map.waypoints[0].y = -0.00001; },
                       "NUMBER_PRECISION_LOSS", "/waypoints/0/y");
  expect_numeric_issue([](auto& map) { map.waypoints[0].yaw = 0.0000001; },
                       "NUMBER_PRECISION_LOSS", "/waypoints/0/yaw");
  expect_numeric_issue([](auto& map) { map.lanes[0].length = 1.00001; },
                       "NUMBER_PRECISION_LOSS", "/lanes/0/length");
  expect_numeric_issue(
      [](auto& map) { map.lanes[0].speed_limit = 1.00001; },
      "NUMBER_PRECISION_LOSS", "/lanes/0/speedLimit");

  auto boundary = parsed_sample();
  boundary.floors[0].elevation = 99999999.9999;
  boundary.waypoints[0].x = 99999999.9999;
  boundary.waypoints[0].y = -99999999.9999;
  boundary.waypoints[0].yaw = 999999.999999;
  boundary.lanes[0].length = 99999999.9999;
  boundary.lanes[0].speed_limit = 9999.9999;
  expect(amr::validate_unified_map(boundary).valid(),
         "legal numeric database boundaries were rejected");
  const auto boundary_canonical = amr::canonical_unified_map_json(boundary);
  const auto boundary_reparsed =
      amr::parse_and_validate_unified_map_json(boundary_canonical);
  expect(boundary_reparsed.valid(),
         "canonical legal-boundary map failed to parse");
  expect(boundary_reparsed.canonical_source_json == boundary_canonical,
         "legal-boundary canonical numbers are not idempotent");

  auto exact = parsed_sample();
  exact.waypoints[0].x = 0.3;
  exact.waypoints[0].y = 0.0;
  auto floating_equivalent = exact;
  floating_equivalent.waypoints[0].x = 0.1 + 0.2;
  floating_equivalent.waypoints[0].y = -0.0;
  expect(amr::validate_unified_map(floating_equivalent).valid(),
         "representational floating-point noise was rejected");
  expect(amr::canonical_unified_map_json(floating_equivalent) ==
             amr::canonical_unified_map_json(exact),
         "canonical numbers retain floating-point noise or negative zero");
}

void test_vda_map_id_is_reversible() {
  using MapEdit = std::function<void(UnifiedMap&)>;
  const auto expect_invalid_identifier = [](const MapEdit& edit,
                                            const std::string& path) {
    auto map = parsed_sample();
    edit(map);
    expect_issue(amr::validate_unified_map(map), "INVALID_IDENTIFIER", path);
  };
  expect_invalid_identifier([](auto& map) { map.site.code = "SITE/DEMO"; },
                            "/site/code");
  expect_invalid_identifier(
      [](auto& map) { map.map_version.version = "0.1/0"; },
      "/mapVersion/version");
  expect_invalid_identifier([](auto& map) { map.floors[0].code = "F/1"; },
                            "/floors/0/code");

  auto site_contains_colon = parsed_sample();
  site_contains_colon.site.code = "SITE:DEMO";
  site_contains_colon.map_version.version = "0.1.0";
  auto version_contains_colon = parsed_sample();
  version_contains_colon.site.code = "SITE";
  version_contains_colon.map_version.version = "DEMO:0.1.0";
  expect(amr::validate_unified_map(site_contains_colon).valid(),
         "a colon in siteCode should be a valid identifier");
  expect(amr::validate_unified_map(version_contains_colon).valid(),
         "a colon in mapVersion should be a valid identifier");

  const auto legacy_site_tuple = site_contains_colon.site.code + ":" +
                                 site_contains_colon.map_version.version +
                                 ":F1";
  const auto legacy_version_tuple = version_contains_colon.site.code + ":" +
                                    version_contains_colon.map_version.version +
                                    ":F1";
  expect(legacy_site_tuple == legacy_version_tuple,
         "mapId collision fixture does not collide with colon separators");

  const auto site_map_id = site_contains_colon.site.code + "/" +
                           site_contains_colon.map_version.version + "/F1";
  const auto version_map_id = version_contains_colon.site.code + "/" +
                              version_contains_colon.map_version.version +
                              "/F1";
  expect(site_map_id != version_map_id,
         "slash-separated mapId tuples unexpectedly collide");
  const auto site_vda =
      amr::compile_unified_map(site_contains_colon, compile_options())
          .vda5050_mapping_json;
  const auto version_vda =
      amr::compile_unified_map(version_contains_colon, compile_options())
          .vda5050_mapping_json;
  expect(site_vda.find("\"mapId\": \"" + site_map_id + "\"") !=
             std::string::npos,
         "VDA mapping did not use the reversible site/version/floor mapId");
  expect(version_vda.find("\"mapId\": \"" + version_map_id + "\"") !=
             std::string::npos,
         "VDA mapping lost a colon-bearing mapVersion tuple");
  expect(site_vda.find("\"mapId\": \"" + legacy_site_tuple + "\"") ==
             std::string::npos,
         "VDA mapping still uses the ambiguous colon-only mapId format");
}

void test_references_and_reverse_id_collision() {
  {
    auto map = parsed_sample();
    map.waypoints[0].floor_code = "F404";
    expect_issue(amr::validate_unified_map(map), "UNKNOWN_FLOOR",
                 "/waypoints/0/floorCode");
  }
  {
    auto map = parsed_sample();
    map.lanes[0].from_waypoint_code = "MISSING";
    expect_issue(amr::validate_unified_map(map), "UNKNOWN_WAYPOINT",
                 "/lanes/0/from");
  }
  {
    auto map = parsed_sample();
    map.locations[0].waypoint_code = "MISSING";
    expect_issue(amr::validate_unified_map(map), "UNKNOWN_WAYPOINT",
                 "/locations/0/waypointCode");
  }
  {
    auto map = parsed_sample();
    map.lanes[0].reverse_vda_edge_id = map.lanes[1].vda_edge_id;
    expect_issue(amr::validate_unified_map(map), "DUPLICATE_VDA_EDGE_ID");
  }
  {
    auto map = parsed_sample();
    map.lanes[0].reverse_rmf_lane_name = map.lanes[1].rmf_lane_name;
    expect_issue(amr::validate_unified_map(map), "DUPLICATE_RMF_LANE_NAME");
  }
  {
    auto map = parsed_sample();
    auto duplicate = map.lanes[0];
    duplicate.vda_edge_id = "E-DUPLICATE-ENDPOINT";
    duplicate.reverse_vda_edge_id = "E-DUPLICATE-ENDPOINT-REVERSE";
    duplicate.rmf_lane_name = "duplicate_endpoint";
    duplicate.reverse_rmf_lane_name = "duplicate_endpoint_reverse";
    map.lanes.push_back(std::move(duplicate));
    expect_issue(amr::validate_unified_map(map),
                 "DUPLICATE_DIRECTED_LANE_ENDPOINT");
  }
  {
    auto map = parsed_sample();
    map.locations[1].waypoint_code = map.locations[0].waypoint_code;
    expect_issue(amr::validate_unified_map(map),
                 "DUPLICATE_ENABLED_WAYPOINT_LOCATION");
  }
}

void test_topology_and_lift_semantics() {
  {
    auto map = parsed_sample();
    map.lanes[0].to_waypoint_code = map.lanes[0].from_waypoint_code;
    expect_issue(amr::validate_unified_map(map), "LANE_SELF_LOOP");
  }
  {
    auto map = parsed_sample();
    const auto lift = std::find_if(
        map.lanes.begin(), map.lanes.end(), [](const auto& lane) {
          return lane.from_waypoint_code == "LIFT-F1" &&
                 lane.to_waypoint_code == "LIFT-F2";
        });
    expect(lift != map.lanes.end(), "sample cross-floor lift lane is missing");
    lift->type = "NORMAL";
    expect_issue(amr::validate_unified_map(map),
                 "CROSS_FLOOR_LANE_REQUIRES_LIFT");
  }
  {
    auto map = parsed_sample();
    const auto lift_waypoint = std::find_if(
        map.waypoints.begin(), map.waypoints.end(), [](const auto& waypoint) {
          return waypoint.code == "LIFT-F1";
        });
    expect(lift_waypoint != map.waypoints.end(),
           "sample lift waypoint is missing");
    lift_waypoint->type = "NORMAL";
    expect_issue(amr::validate_unified_map(map),
                 "LIFT_LANE_REQUIRES_LIFT_ENDPOINTS");
  }
  {
    auto map = parsed_sample();
    const auto parking = std::find_if(
        map.waypoints.begin(), map.waypoints.end(), [](const auto& waypoint) {
          return waypoint.type == "PARKING";
        });
    expect(parking != map.waypoints.end(), "sample parking waypoint is missing");
    parking->type = "NORMAL";
    expect_issue(amr::validate_unified_map(map),
                 "MISSING_PARKING_WAYPOINT");
  }
  {
    auto map = parsed_sample();
    map.lanes.erase(
        std::remove_if(map.lanes.begin(), map.lanes.end(), [](const auto& lane) {
          return lane.from_waypoint_code == "PARK-01" &&
                 lane.to_waypoint_code == "CHARGE-01";
        }),
        map.lanes.end());
    const auto validation = amr::validate_unified_map(map);
    expect_issue(validation, "DISCONNECTED_GRAPH");
    expect(has_issue(validation, "UNREACHABLE_LOCATION"),
           "isolated enabled charger was not reported as unreachable");
  }
}

void test_canonical_order_is_array_order_independent() {
  const auto original = parsed_sample();
  auto reordered = original;
  std::reverse(reordered.floors.begin(), reordered.floors.end());
  std::reverse(reordered.waypoints.begin(), reordered.waypoints.end());
  std::reverse(reordered.lanes.begin(), reordered.lanes.end());
  std::reverse(reordered.locations.begin(), reordered.locations.end());

  const auto original_canonical = amr::canonical_unified_map_json(original);
  const auto reordered_canonical = amr::canonical_unified_map_json(reordered);
  expect(original_canonical == reordered_canonical,
         "canonical map depends on input array order");
  expect(amr::sha256_hex(original_canonical) ==
             amr::sha256_hex(reordered_canonical),
         "canonical source hash depends on input array order");

  const auto options = compile_options();
  expect_artifacts_equal(amr::compile_unified_map(original, options),
                         amr::compile_unified_map(reordered, options));
}

void test_compilation_is_deterministic_and_contains_core_contract() {
  const auto map = parsed_sample();
  const auto options = compile_options();
  const auto first = amr::compile_unified_map(map, options);
  const auto second = amr::compile_unified_map(map, options);
  expect_artifacts_equal(first, second);

  expect(first.rmf_nav_graph_yaml.find("mhs_demo") != std::string::npos,
         "RMF artifact is missing the building name");
  expect(first.rmf_nav_graph_yaml.find("mvp_simple") != std::string::npos,
         "RMF artifact is missing the level name");
  expect(first.rmf_nav_graph_yaml.find("PARK-01") != std::string::npos,
         "RMF artifact is missing PARK-01");
  expect(first.rmf_nav_graph_yaml.find("CHARGE-01") != std::string::npos,
         "RMF artifact is missing CHARGE-01");

  expect(first.vda5050_mapping_json.find("N-PARK-01") != std::string::npos,
         "VDA5050 artifact is missing the parking node ID");
  expect(first.vda5050_mapping_json.find("E-PICK-01-PARK-01") !=
             std::string::npos,
         "VDA5050 artifact is missing a reverse edge ID");
  expect(first.vda5050_mapping_json.find("E-CHARGE-01-PARK-01") !=
             std::string::npos,
         "VDA5050 artifact is missing the charger reverse edge ID");
  expect(first.vda5050_mapping_json.find("\"locations\"") !=
             std::string::npos,
         "VDA5050 artifact is missing business locations");
  expect(first.vda5050_mapping_json.find("\"rmfWaypointName\"") !=
             std::string::npos,
         "VDA5050 location mapping is missing RMF waypoint identity");
  expect(first.vda5050_mapping_json.find("\"vdaNodeId\"") !=
             std::string::npos,
         "VDA5050 location mapping is missing VDA node identity");

  expect(first.ui_map_json.find("SITE_DEMO") != std::string::npos,
         "UI artifact is missing the site identity");
  expect(first.ui_map_json.find("CHARGE-01") != std::string::npos,
         "UI artifact is missing the charger");
  expect(first.gazebo_world_sdf.find("mvp_simple") != std::string::npos,
         "Gazebo artifact is missing the world name");
  expect(first.gazebo_world_sdf.find("station_park_01") != std::string::npos,
         "Gazebo artifact is missing the parking marker");

  expect(first.manifest_json.find("mhs-map-compiler/0.2.0") !=
             std::string::npos,
         "manifest is missing the compiler version");
  expect(first.manifest_json.find(amr::sha256_hex(first.rmf_nav_graph_yaml)) !=
             std::string::npos,
         "manifest RMF checksum does not match the artifact");
  expect(first.manifest_json.find(
             amr::sha256_hex(first.vda5050_mapping_json)) != std::string::npos,
         "manifest VDA5050 checksum does not match the artifact");
  expect(first.manifest_json.find(amr::sha256_hex(first.ui_map_json)) !=
             std::string::npos,
         "manifest UI checksum does not match the artifact");
  expect(first.manifest_json.find(amr::sha256_hex(first.gazebo_world_sdf)) !=
             std::string::npos,
         "manifest Gazebo checksum does not match the artifact");

  expect(first.rmf_nav_graph_yaml ==
             golden_artifact_text("rmf-nav-graph.yaml"),
         "RMF artifact differs from the checked-in golden");
  expect(first.vda5050_mapping_json ==
             golden_artifact_text("vda5050-map.json"),
         "VDA5050 artifact differs from the checked-in golden");
  expect(first.ui_map_json == golden_artifact_text("ui-map.json"),
         "UI artifact differs from the checked-in golden");
  expect(first.gazebo_world_sdf ==
             golden_artifact_text("gazebo-world.sdf"),
         "Gazebo artifact differs from the checked-in golden");
  expect(first.manifest_json == golden_artifact_text("manifest.json"),
         "manifest differs from the checked-in golden");
}

void test_compilation_is_independent_of_global_locale() {
  auto map = parsed_sample();
  map.floors[1].elevation = 1234.5;
  const auto options = compile_options();

  ScopedGlobalLocale restore_locale;
  std::locale::global(std::locale::classic());
  const auto classic_canonical = amr::canonical_unified_map_json(map);
  const auto classic_artifacts = amr::compile_unified_map(map, options);
  const auto classic_sha = amr::sha256_hex(classic_canonical);

  const std::locale comma_locale(std::locale::classic(),
                                 new CommaSeparatedNumpunct());
  std::locale::global(comma_locale);
  const auto localized_canonical = amr::canonical_unified_map_json(map);
  const auto localized_artifacts = amr::compile_unified_map(map, options);
  const auto localized_sha = amr::sha256_hex(localized_canonical);

  expect(localized_canonical == classic_canonical,
         "canonical map depends on the process-global locale");
  expect_artifacts_equal(localized_artifacts, classic_artifacts);
  expect(localized_sha == classic_sha,
         "source SHA-256 depends on the process-global locale");
  expect(localized_sha.size() == 64,
         "source SHA-256 is not exactly 64 characters");
  expect(std::all_of(localized_sha.begin(), localized_sha.end(), [](char ch) {
           return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
         }),
         "source SHA-256 is not lowercase hexadecimal");
}

void test_gazebo_model_names_survive_safe_name_collisions() {
  auto map = parsed_sample();
  const auto parking = std::find_if(
      map.waypoints.begin(), map.waypoints.end(), [](const auto& waypoint) {
        return waypoint.code == "PARK-01";
      });
  expect(parking != map.waypoints.end(), "sample parking waypoint is missing");

  auto colliding_waypoint = *parking;
  colliding_waypoint.code = "PARK_01";
  colliding_waypoint.x = -1.0;
  colliding_waypoint.vda_node_id = "N-PARK_01";
  colliding_waypoint.rmf_waypoint_name = "PARK_01";
  map.waypoints.push_back(std::move(colliding_waypoint));

  auto connector = map.lanes.front();
  connector.from_waypoint_code = "PARK_01";
  connector.to_waypoint_code = "PARK-01";
  connector.direction = "ONE_WAY";
  connector.length = 1.0;
  connector.speed_limit = 1.0;
  connector.type = "NORMAL";
  connector.vda_edge_id = "E-PARK_01-PARK-01";
  connector.reverse_vda_edge_id.clear();
  connector.rmf_lane_name = "PARK_01_to_PARK-01";
  connector.reverse_rmf_lane_name.clear();
  connector.properties_json = "{}";
  map.lanes.push_back(std::move(connector));

  const auto validation = amr::validate_unified_map(map);
  expect(validation.valid(),
         "safe-name collision fixture must remain a valid map");
  const auto sdf =
      amr::compile_unified_map(map, compile_options()).gazebo_world_sdf;

  constexpr const char* marker = "<model name=\"";
  std::set<std::string> model_names;
  std::size_t model_count = 0;
  std::size_t cursor = 0;
  while ((cursor = sdf.find(marker, cursor)) != std::string::npos) {
    const auto name_begin = cursor + std::string(marker).size();
    const auto name_end = sdf.find('"', name_begin);
    expect(name_end != std::string::npos,
           "generated SDF contains an unterminated model name");
    const auto name = sdf.substr(name_begin, name_end - name_begin);
    expect(model_names.insert(name).second,
           "generated SDF contains duplicate model name " + name);
    ++model_count;
    cursor = name_end + 1;
  }
  const auto expected_models =
      std::size_t{1} + map.lanes.size() + map.waypoints.size();
  expect(model_count == expected_models,
         "generated SDF did not contain every floor, lane and waypoint model");
}

void test_sha256_known_vectors() {
  expect(amr::sha256_hex("") ==
             "e3b0c44298fc1c149afbf4c8996fb924"
             "27ae41e4649b934ca495991b7852b855",
         "SHA-256 empty-input vector failed");
  expect(amr::sha256_hex("abc") ==
             "ba7816bf8f01cfea414140de5dae2223"
             "b00361a396177a9cb410ff61f20015ad",
         "SHA-256 abc vector failed");
  expect(amr::sha256_hex("The quick brown fox jumps over the lazy dog") ==
             "d7a8fbb307d7809469ca9abcb0082e4f"
             "8d5651e46d3cdb762d02d0bf37c9e592",
         "SHA-256 quick-brown-fox vector failed");
}

void configure_map_import_rows(
    const std::shared_ptr<ScriptedMapSqlExecutor>& sql) {
  sql->one_rows["maps.site.find_for_update"] =
      sql_row({{"site_id", "site-id"},
               {"name", "Demo Site"},
               {"timezone", "Asia/Shanghai"}});
  sql->rows["maps.floors.list_for_site"] = {
      sql_row({{"code", "F1"}, {"name", "Floor 1"}, {"elevation", "0"}}),
      sql_row({{"code", "F2"}, {"name", "Floor 2"}, {"elevation", "1"}}),
  };
}

void test_postgres_map_import_canonical_source_persistence() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(sample_map_json());
  expect(parsed.valid() && parsed.map.has_value(),
         "canonical persistence fixture is invalid");
  const auto& canonical = parsed.canonical_source_json;
  const auto source_sha = amr::sha256_hex(canonical);

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    configure_map_import_rows(sql);
    sql->one_rows["maps.version.insert_draft"] =
        sql_row({{"map_version_id", "map-new"}, {"status", "DRAFT"}});
    amr::PostgresMapRepository repository(sql);

    const auto imported = repository.import_draft(
        *parsed.map, canonical, source_sha, "map-authoring-test");
    expect(imported.map_version_id == "map-new" &&
               imported.status == "DRAFT" &&
               !imported.idempotent_replay,
           "new map import did not return its DRAFT identity");
    const auto& insert =
        statement_named(sql->query_one_calls, "maps.version.insert_draft");
    expect(insert.sql.find("source_canonical") != std::string::npos &&
               insert.params.size() == 8U &&
               insert.params[4] == source_sha &&
               insert.params[5] == canonical &&
               insert.params[6] == canonical,
           "new map import did not persist exact canonical source bytes");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    configure_map_import_rows(sql);
    sql->one_rows["maps.version.find_for_update"] = sql_row(
        {{"map_version_id", "map-existing"},
         {"status", "DRAFT"},
         {"source_sha256", source_sha},
         {"source_canonical", ""},
         {"source_payload_matches", "t"}});
    amr::PostgresMapRepository repository(sql);

    const auto replay = repository.import_draft(
        *parsed.map, canonical, source_sha, "map-authoring-replay");
    expect(replay.map_version_id == "map-existing" &&
               replay.idempotent_replay,
           "exact map replay did not preserve the existing identity");
    const auto& lookup = statement_named(
        sql->query_one_calls, "maps.version.find_for_update");
    expect(lookup.params.size() == 3U && lookup.params[2] == canonical,
           "exact replay did not compare the persisted JSON payload");
    const auto& backfill = statement_named(
        sql->executed, "maps.version.backfill_source_canonical");
    expect(backfill.params ==
               std::vector<std::string>{"map-existing", canonical, source_sha} &&
               backfill.sql.find("source_canonical IS NULL") !=
                   std::string::npos &&
               backfill.sql.find("source_sha256 = $3") != std::string::npos &&
               backfill.sql.find("source_payload = $2::jsonb") !=
                   std::string::npos,
           "exact replay canonical backfill is not identity-fenced");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    configure_map_import_rows(sql);
    sql->one_rows["maps.version.find_for_update"] = sql_row(
        {{"map_version_id", "map-corrupt"},
         {"status", "DRAFT"},
         {"source_sha256", source_sha},
         {"source_canonical", canonical + "\n"},
         {"source_payload_matches", "t"}});
    amr::PostgresMapRepository repository(sql);

    bool rejected = false;
    try {
      static_cast<void>(repository.import_draft(
          *parsed.map, canonical, source_sha, "map-authoring-conflict"));
    } catch (const std::runtime_error& error) {
      rejected =
          std::string(error.what()).find("canonical source conflict") !=
          std::string::npos;
    }
    expect(rejected &&
               statement_called(sql->executed, "transaction.rollback") &&
               !statement_called(
                   sql->executed,
                   "maps.version.backfill_source_canonical"),
           "exact replay overwrote conflicting canonical source text");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    configure_map_import_rows(sql);
    sql->one_rows["maps.version.find_for_update"] = sql_row(
        {{"map_version_id", "map-payload-conflict"},
         {"status", "DRAFT"},
         {"source_sha256", source_sha},
         {"source_canonical", ""},
         {"source_payload_matches", "f"}});
    amr::PostgresMapRepository repository(sql);

    bool rejected = false;
    try {
      static_cast<void>(repository.import_draft(
          *parsed.map, canonical, source_sha, "map-authoring-conflict"));
    } catch (const std::runtime_error& error) {
      rejected =
          std::string(error.what()).find("source payload conflict") !=
          std::string::npos;
    }
    expect(rejected &&
               !statement_called(
                   sql->executed,
                   "maps.version.backfill_source_canonical"),
           "exact replay backfilled a mismatched persisted JSON payload");
  }
}

amr::SqlRow authoring_version_row(
    const std::string& id, const std::string& version,
    const std::string& status, const std::string& source_sha,
    const bool source_available, const std::string& canonical = {}) {
  return sql_row(
      {{"map_version_id", id},
       {"site_code", "SITE_DEMO"},
       {"version", version},
       {"name", "Authoring " + version},
       {"status", status},
       {"source_sha256", source_sha},
       {"canonical_source", canonical},
       {"source_available", source_available ? "t" : "f"},
       {"created_by", "operator"},
       {"created_at", "2026-08-05T04:00:00.000000Z"}});
}

void test_postgres_map_authoring_version_reads() {
  const auto canonical =
      amr::parse_and_validate_unified_map_json(sample_map_json())
          .canonical_source_json;
  const auto source_sha = amr::sha256_hex(canonical);
  auto sql = std::make_shared<ScriptedMapSqlExecutor>();
  sql->rows["maps.authoring.list_versions"] = {
      authoring_version_row("map-v2", "0.2.0", "DRAFT", source_sha,
                            true),
      authoring_version_row("map-v1", "0.1.0", "VALIDATED", source_sha,
                            false),
  };
  sql->one_rows["maps.authoring.find_version"] = authoring_version_row(
      "map-v2", "0.2.0", "DRAFT", source_sha, true, canonical);
  amr::PostgresMapRepository repository(sql);

  const auto versions = repository.list_authoring_versions("SITE_DEMO");
  expect(versions.size() == 2U &&
             versions[0].map_version_id == "map-v2" &&
             versions[0].source_available &&
             versions[0].canonical_source.empty() &&
             !versions[1].source_available,
         "authoring version list lost ordering or source availability");
  const auto& list_call =
      statement_named(sql->query_calls, "maps.authoring.list_versions");
  expect(list_call.params == std::vector<std::string>{"SITE_DEMO"} &&
             list_call.sql.find("source_canonical IS NOT NULL") !=
                 std::string::npos &&
             list_call.sql.find("mv.source_sha256 IS NOT NULL") !=
                 std::string::npos &&
             list_call.sql.find("AT TIME ZONE 'UTC'") !=
                 std::string::npos &&
             list_call.sql.find("ORDER BY mv.created_at DESC, mv.id DESC") !=
                 std::string::npos,
         "authoring version list is not identity-scoped, RFC3339, and deterministic");

  const auto found =
      repository.find_authoring_version("SITE_DEMO", "map-v2");
  expect(found && found->site_code == "SITE_DEMO" &&
             found->version == "0.2.0" && found->status == "DRAFT" &&
             found->source_sha256 == source_sha &&
             found->canonical_source == canonical &&
             found->source_available && found->created_by == "operator",
         "authoring version lookup lost canonical source identity");
  const auto& find_call =
      statement_named(sql->query_one_calls,
                      "maps.authoring.find_version");
  expect(find_call.params ==
             std::vector<std::string>{"SITE_DEMO", "map-v2"} &&
             find_call.sql.find("AT TIME ZONE 'UTC'") != std::string::npos,
         "authoring version lookup is not Site-scoped with RFC3339 time");

  sql->one_rows.erase("maps.authoring.find_version");
  expect(!repository.find_authoring_version("SITE_DEMO", "missing"),
         "missing authoring version must return nullopt");

  sql->one_rows["maps.authoring.find_version"] = authoring_version_row(
      "map-v2", "0.2.0", "DRAFT", source_sha, true,
      canonical + "\n");
  bool identity_rejected = false;
  try {
    static_cast<void>(
        repository.find_authoring_version("SITE_DEMO", "map-v2"));
  } catch (const std::runtime_error& error) {
    identity_rejected =
        std::string(error.what()).find("identity conflict") !=
        std::string::npos;
  }
  expect(identity_rejected,
         "authoring lookup returned canonical bytes with the wrong SHA-256");
}

void test_postgres_map_validation_by_immutable_id() {
  const auto manifest_path =
      (std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
       "examples/maps/mvp-simple-map.json")
          .string();
  const auto manifest_sha = amr::sha256_hex(read_text(manifest_path));
  const amr::MapArtifactUris artifacts{
      "/artifacts/rmf.yaml", "/artifacts/vda.json", "/artifacts/ui.json",
      "/artifacts/world.sdf", manifest_path};
  const std::string id = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
  const std::string source_sha(64U, 'b');

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.version.find_for_validation"] = sql_row(
        {{"map_version_id", id},
         {"version", "0.1.0"},
         {"status", "DRAFT"},
         {"source_sha256", source_sha},
         {"compiler_version", ""},
         {"manifest_sha256", ""},
         {"manifest_artifact_uri", ""},
         {"rmf_artifact_uri", ""},
         {"vda_artifact_uri", ""},
         {"ui_artifact_uri", ""},
         {"gazebo_artifact_uri", ""}});
    sql->one_rows["maps.version.mark_validated"] =
        sql_row({{"map_version_id", id}, {"status", "VALIDATED"}});
    amr::PostgresMapRepository repository(sql);
    const auto result = repository.mark_validated_by_id(
        "SITE_DEMO", id, source_sha, artifacts);
    expect(result.map_version_id == id && result.status == "VALIDATED" &&
               !result.idempotent_replay,
           "DRAFT did not transition to VALIDATED by immutable ID");
    const auto& lock = statement_named(
        sql->query_one_calls, "maps.version.find_for_validation");
    const auto& update = statement_named(
        sql->query_one_calls, "maps.version.mark_validated");
    expect(lock.params == std::vector<std::string>{"SITE_DEMO", id} &&
               lock.sql.find("mv.id = $2::uuid") != std::string::npos &&
               lock.sql.find("FOR UPDATE OF mv") != std::string::npos &&
               update.sql.find("status = 'DRAFT'") != std::string::npos &&
               update.sql.find("RETURNING") != std::string::npos &&
               update.params[2] == manifest_sha,
           "validation transition is not ID/Site locked and identity fenced");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.version.find_for_validation"] = sql_row(
        {{"map_version_id", id},
         {"version", "0.1.0"},
         {"status", "PUBLISHED"},
         {"source_sha256", source_sha},
         {"compiler_version", std::string(amr::kMapCompilerVersion)},
         {"manifest_sha256", manifest_sha},
         {"manifest_artifact_uri", artifacts.manifest},
         {"rmf_artifact_uri", artifacts.rmf},
         {"vda_artifact_uri", artifacts.vda5050},
         {"ui_artifact_uri", artifacts.ui},
         {"gazebo_artifact_uri", artifacts.gazebo}});
    amr::PostgresMapRepository repository(sql);
    const auto replay = repository.mark_validated_by_id(
        "SITE_DEMO", id, source_sha, artifacts);
    expect(replay.status == "PUBLISHED" && replay.idempotent_replay &&
               !statement_called(sql->query_one_calls,
                                 "maps.version.mark_validated"),
           "advanced exact validation replay changed lifecycle state");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.version.find_for_validation"] = sql_row(
        {{"map_version_id", id},
         {"version", "0.1.0"},
         {"status", "DRAFT"},
         {"source_sha256", source_sha},
         {"compiler_version", "stale-compiler"},
         {"manifest_sha256", ""},
         {"manifest_artifact_uri", ""},
         {"rmf_artifact_uri", ""},
         {"vda_artifact_uri", ""},
         {"ui_artifact_uri", ""},
         {"gazebo_artifact_uri", ""}});
    amr::PostgresMapRepository repository(sql);
    bool sha_rejected = false;
    try {
      static_cast<void>(repository.mark_validated_by_id(
          "SITE_DEMO", id, std::string(64U, 'c'), artifacts));
    } catch (const std::runtime_error& error) {
      sha_rejected = std::string(error.what()).find("source SHA-256 conflict") !=
                     std::string::npos;
    }
    bool rejected = false;
    try {
      static_cast<void>(repository.mark_validated_by_id(
          "SITE_DEMO", id, source_sha, artifacts));
    } catch (const std::runtime_error& error) {
      rejected = std::string(error.what()).find("validation conflict") !=
                 std::string::npos;
    }
    expect(sha_rejected && rejected &&
               !statement_called(sql->query_one_calls,
                                 "maps.version.mark_validated"),
           "source mismatch or dirty DRAFT artifact metadata was accepted");
  }
}

void test_postgres_map_runtime_metadata_reads() {
  const auto published = bundle_identity("1.0.0", "map-v1", 'a');
  const auto previous = bundle_identity("0.9.0", "map-v0", 'b');
  auto sql = std::make_shared<ScriptedMapSqlExecutor>();
  sql->one_rows["maps.version.find_metadata"] =
      metadata_row(published, "PUBLISHED");
  sql->one_rows["maps.version.find_published_metadata"] =
      metadata_row(published, "PUBLISHED");
  sql->one_rows["maps.runtime.find_active"] =
      runtime_row(published, "PUBLISHED", 4, previous);
  amr::PostgresMapRepository repository(sql);

  const auto by_version = repository.find_version("SITE_DEMO", "1.0.0");
  expect(by_version && by_version->map_version_id == "map-v1",
         "map metadata lookup lost the version identity");
  const auto current_published = repository.find_published("SITE_DEMO");
  expect(current_published && current_published->manifest_sha256 ==
                                  published.manifest_sha256,
         "published map lookup lost the manifest identity");
  const auto active = repository.find_active("SITE_DEMO");
  expect(active && active->generation == 4,
         "active map lookup lost the generation");
  expect(active->previous && active->previous->map_version_id == "map-v0",
         "active map lookup lost the previous pointer");

  sql->one_rows.erase("maps.version.find_metadata");
  expect(!repository.find_version("SITE_DEMO", "missing"),
         "missing map metadata must return nullopt");
}

void test_postgres_catalog_publish_by_id_cas_and_replay() {
  const auto active = bundle_identity("1.0.0", "map-active", 'a');
  const auto candidate = bundle_identity("2.0.0", "map-candidate", 'b');

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.version.find_metadata_by_id"] =
        metadata_row(candidate, "VALIDATED");
    amr::PostgresMapRepository repository(sql);
    const auto found =
        repository.find_version_by_id("SITE_DEMO", candidate.map_version_id);
    expect(found && found->map_version_id == candidate.map_version_id &&
               found->manifest_sha256 == candidate.manifest_sha256,
           "map metadata UUID lookup lost candidate identity");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.catalog_publish.lock_site"] =
        sql_row({{"site_id", "site"}});
    sql->one_rows["maps.catalog_publish.lock_target"] =
        metadata_row(candidate, "VALIDATED");
    sql->one_rows["maps.catalog_publish.lock_active"] = sql_row(
        {{"map_version_id", active.map_version_id},
         {"source_sha256", active.source_sha256},
         {"manifest_sha256", active.manifest_sha256},
         {"activation_generation", "7"}});
    sql->one_rows["maps.catalog_publish.lock_current_published"] =
        sql_row({{"map_version_id", active.map_version_id},
                 {"source_sha256", active.source_sha256},
                 {"manifest_sha256", active.manifest_sha256}});
    sql->one_rows["maps.catalog_publish.archive_current"] =
        sql_row({{"map_version_id", active.map_version_id}});
    sql->one_rows["maps.catalog_publish.publish_target"] =
        sql_row({{"map_version_id", candidate.map_version_id},
                 {"status", "PUBLISHED"}});
    amr::PostgresMapRepository repository(sql);

    const auto published = repository.publish_by_id_if_current(
        candidate, active_catalog_identity(active, 7),
        catalog_identity(active));
    expect(published.map_version_id == candidate.map_version_id &&
               published.status == "PUBLISHED" &&
               !published.idempotent_replay &&
               statement_called(sql->query_one_calls,
                                "maps.catalog_publish.lock_active") &&
               statement_called(sql->query_one_calls,
                                "maps.catalog_publish.archive_current") &&
               statement_called(sql->query_one_calls,
                                "maps.catalog_publish.publish_target") &&
               statement_called(sql->executed, "transaction.commit"),
           "catalog publish did not CAS and commit the candidate");
    expect(!statement_called(sql->executed, "maps.runtime.upsert_active") &&
               !statement_called(sql->query_one_calls,
                                 "maps.activation.insert_event") &&
               !statement_called(sql->query_one_calls,
                                 "maps.runtime.find_maintenance_blockers"),
           "catalog publish touched runtime activation state");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.catalog_publish.lock_site"] =
        sql_row({{"site_id", "site"}});
    sql->one_rows["maps.catalog_publish.lock_target"] =
        metadata_row(candidate, "VALIDATED");
    sql->one_rows["maps.catalog_publish.publish_target"] =
        sql_row({{"map_version_id", candidate.map_version_id},
                 {"status", "PUBLISHED"}});
    amr::PostgresMapRepository repository(sql);
    const auto published = repository.publish_by_id_if_current(
        candidate, std::nullopt, std::nullopt);
    expect(published.status == "PUBLISHED" &&
               !published.idempotent_replay &&
               !statement_called(sql->query_one_calls,
                                 "maps.catalog_publish.archive_current") &&
               statement_called(sql->query_one_calls,
                                "maps.catalog_publish.publish_target") &&
               statement_called(sql->executed, "transaction.commit"),
           "first catalog publish did not accept explicit null fences");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.catalog_publish.lock_site"] =
        sql_row({{"site_id", "site"}});
    sql->one_rows["maps.catalog_publish.lock_target"] =
        metadata_row(candidate, "PUBLISHED");
    amr::PostgresMapRepository repository(sql);
    const auto replay = repository.publish_by_id_if_current(
        candidate, active_catalog_identity(active, 6),
        catalog_identity(active));
    expect(replay.idempotent_replay && replay.status == "PUBLISHED" &&
               !statement_called(sql->query_one_calls,
                                 "maps.catalog_publish.lock_active") &&
               !statement_called(
                   sql->query_one_calls,
                   "maps.catalog_publish.lock_current_published") &&
               !statement_called(sql->query_one_calls,
                                 "maps.catalog_publish.publish_target"),
           "exact PUBLISHED replay evaluated stale impact/CAS state");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.catalog_publish.lock_site"] =
        sql_row({{"site_id", "site"}});
    sql->one_rows["maps.catalog_publish.lock_target"] =
        metadata_row(candidate, "VALIDATED");
    sql->one_rows["maps.catalog_publish.lock_active"] = sql_row(
        {{"map_version_id", active.map_version_id},
         {"source_sha256", active.source_sha256},
         {"manifest_sha256", active.manifest_sha256},
         {"activation_generation", "8"}});
    amr::PostgresMapRepository repository(sql);
    bool rejected = false;
    try {
      static_cast<void>(repository.publish_by_id_if_current(
          candidate, active_catalog_identity(active, 7),
          catalog_identity(active)));
    } catch (const std::runtime_error& error) {
      rejected = std::string(error.what()).find(
                     "runtime precondition failed") != std::string::npos;
    }
    expect(rejected &&
               statement_called(sql->executed, "transaction.rollback") &&
               !statement_called(sql->query_one_calls,
                                 "maps.catalog_publish.archive_current"),
           "stale ACTIVE generation did not roll back catalog publish");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.catalog_publish.lock_site"] =
        sql_row({{"site_id", "site"}});
    auto drifted_target = metadata_row(candidate, "VALIDATED");
    drifted_target.columns["ui_artifact_uri"] =
        "/tampered/ui-map.json";
    sql->one_rows["maps.catalog_publish.lock_target"] = drifted_target;
    amr::PostgresMapRepository repository(sql);
    bool rejected = false;
    try {
      static_cast<void>(repository.publish_by_id_if_current(
          candidate, active_catalog_identity(active, 7),
          catalog_identity(active)));
    } catch (const std::runtime_error& error) {
      rejected = std::string(error.what()).find("bundle identity conflict") !=
                 std::string::npos;
    }
    expect(rejected &&
               statement_called(sql->executed, "transaction.rollback") &&
               !statement_called(sql->query_one_calls,
                                 "maps.catalog_publish.lock_active"),
           "target artifact URI drift bypassed transactional identity CAS");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.catalog_publish.lock_site"] =
        sql_row({{"site_id", "site"}});
    sql->one_rows["maps.catalog_publish.lock_target"] =
        metadata_row(candidate, "VALIDATED");
    sql->one_rows["maps.catalog_publish.lock_active"] = sql_row(
        {{"map_version_id", active.map_version_id},
         {"source_sha256", active.source_sha256},
         {"manifest_sha256", active.manifest_sha256},
         {"activation_generation", "7"}});
    sql->one_rows["maps.catalog_publish.lock_current_published"] =
        sql_row({{"map_version_id", active.map_version_id},
                 {"source_sha256", active.source_sha256},
                 {"manifest_sha256", std::string(64U, '0')}});
    amr::PostgresMapRepository repository(sql);
    bool rejected = false;
    try {
      static_cast<void>(repository.publish_by_id_if_current(
          candidate, active_catalog_identity(active, 7),
          catalog_identity(active)));
    } catch (const std::runtime_error& error) {
      rejected = std::string(error.what()).find(
                     "catalog precondition failed") != std::string::npos;
    }
    expect(rejected &&
               statement_called(sql->executed, "transaction.rollback") &&
               !statement_called(sql->query_one_calls,
                                 "maps.catalog_publish.archive_current"),
           "stale PUBLISHED identity did not roll back catalog publish");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.catalog_publish.lock_site"] =
        sql_row({{"site_id", "site"}});
    sql->one_rows["maps.catalog_publish.lock_target"] =
        metadata_row(candidate, "VALIDATED");
    sql->one_rows["maps.catalog_publish.lock_active"] = sql_row(
        {{"map_version_id", active.map_version_id},
         {"source_sha256", active.source_sha256},
         {"manifest_sha256", active.manifest_sha256},
         {"activation_generation", "7"}});
    sql->one_rows["maps.catalog_publish.lock_current_published"] =
        sql_row({{"map_version_id", active.map_version_id},
                 {"source_sha256", active.source_sha256},
                 {"manifest_sha256", active.manifest_sha256}});
    sql->one_rows["maps.catalog_publish.archive_current"] =
        sql_row({{"map_version_id", active.map_version_id}});
    amr::PostgresMapRepository repository(sql);
    bool rejected = false;
    try {
      static_cast<void>(repository.publish_by_id_if_current(
          candidate, active_catalog_identity(active, 7),
          catalog_identity(active)));
    } catch (const std::runtime_error& error) {
      rejected = std::string(error.what()).find(
                     "publishing target version") != std::string::npos;
    }
    expect(rejected &&
               statement_called(sql->executed, "transaction.rollback") &&
               !statement_called(sql->executed, "maps.runtime.upsert_active"),
           "target update failure did not roll back catalog publication");
  }
}

void test_postgres_map_runtime_activation_and_replay() {
  const auto target = bundle_identity("1.0.0", "map-v1", 'a');
  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.runtime.lock_site"] =
        sql_row({{"site_id", "site"}});
    amr::PostgresMapRepository repository(sql);
    bool rejected = false;
    try {
      static_cast<void>(repository.activate_maintenance_window(
          target, "operator", "activation without an open window"));
    } catch (const std::runtime_error& error) {
      rejected = std::string(error.what()).find(
                     "requires an open maintenance window") !=
                 std::string::npos;
    }
    expect(rejected &&
               trace_index(sql->trace,
                           "maps.runtime.lock_maintenance_tables") <
                   trace_index(sql->trace, "maps.runtime.lock_site") &&
               statement_called(sql->executed, "transaction.rollback") &&
               !statement_called(sql->query_one_calls,
                                 "maps.runtime.lock_target_version"),
           "activation without an OPEN window did not fail before map locks");
  }

  for (const bool rollback : {false, true}) {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.runtime.lock_site"] =
        sql_row({{"site_id", "site"}});
    sql->one_rows["maps.runtime.require_open_maintenance_window"] =
        sql_row({{"window_id", "window"}});
    sql->one_rows["maps.runtime.find_window_activation_command"] =
        sql_row({{"command_id", "command"}});
    amr::PostgresMapRepository repository(sql);
    bool rejected = false;
    try {
      if (rollback) {
        static_cast<void>(repository.rollback_maintenance_window(
            target, "cli-operator", "mixed-mode rollback"));
      } else {
        static_cast<void>(repository.activate_maintenance_window(
            target, "cli-operator", "mixed-mode activation"));
      }
    } catch (const std::runtime_error& error) {
      rejected = std::string(error.what()).find(
                     "direct CLI map activation is disabled") !=
                 std::string::npos;
    }
    const auto& guard = statement_named(
        sql->query_one_calls,
        "maps.runtime.find_window_activation_command");
    expect(rejected &&
               guard.params ==
                   std::vector<std::string>({"site", "window"}) &&
               guard.sql.find("maintenance_window_id = $2::uuid") !=
                   std::string::npos &&
               statement_called(sql->executed, "transaction.rollback") &&
               !statement_called(sql->query_one_calls,
                                 "maps.runtime.lock_target_version"),
           std::string("direct CLI ") +
               (rollback ? "rollback" : "activation") +
               " crossed an HTTP-command maintenance boundary");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.runtime.lock_site"] = sql_row({{"site_id", "site"}});
    sql->one_rows["maps.runtime.require_open_maintenance_window"] =
        sql_row({{"window_id", "window"}});
    sql->one_rows["maps.runtime.lock_target_version"] =
        metadata_row(target, "PUBLISHED");
    sql->one_rows["maps.runtime.find_maintenance_blockers"] = sql_row(
        {{"has_non_terminal_orders", "f"},
         {"has_pending_outbox", "f"},
         {"has_running_simulations", "f"}});
    sql->one_rows["maps.activation.insert_event"] =
        sql_row({{"event_id", "event-1"}});
    amr::PostgresMapRepository repository(sql);

    const auto activated = repository.activate_maintenance_window(
        target, "operator", "initial activation");
    expect(activated.runtime.generation == 1,
           "initial map activation did not allocate generation one");
    expect(!activated.runtime.previous,
           "initial map activation unexpectedly has a previous map");
    expect(activated.activation_event_id == "event-1" &&
               !activated.idempotent_replay,
           "initial activation ledger result is incomplete");
    expect(statement_called(sql->executed,
                            "maps.runtime.lock_maintenance_tables") &&
               trace_index(sql->trace,
                           "maps.runtime.lock_maintenance_tables") <
                   trace_index(sql->trace, "maps.runtime.lock_site") &&
               trace_index(sql->trace, "maps.runtime.lock_site") <
                   trace_index(
                       sql->trace,
                       "maps.runtime.require_open_maintenance_window") &&
               statement_named(
                   sql->query_one_calls,
                   "maps.runtime.find_maintenance_blockers")
                       .sql.find("orders.map_version_id") !=
                   std::string::npos &&
               statement_named(
                   sql->query_one_calls,
                   "maps.runtime.find_maintenance_blockers")
                       .sql.find("pinned_map.site_id") !=
                   std::string::npos &&
               statement_called(sql->executed, "maps.runtime.upsert_active") &&
               statement_called(sql->executed, "transaction.commit"),
           "initial activation did not lock, persist and commit atomically");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.runtime.lock_site"] = sql_row({{"site_id", "site"}});
    sql->one_rows["maps.runtime.require_open_maintenance_window"] =
        sql_row({{"window_id", "window"}});
    sql->one_rows["maps.runtime.lock_target_version"] =
        metadata_row(target, "PUBLISHED");
    sql->one_rows["maps.runtime.find_for_update"] =
        runtime_row(target, "PUBLISHED", 7);
    sql->one_rows["maps.activation.find_replay_event"] =
        sql_row({{"event_id", "event-7"}});
    amr::PostgresMapRepository repository(sql);

    const auto replay = repository.activate_maintenance_window(
        target, "operator", "exact replay");
    expect(replay.idempotent_replay && replay.runtime.generation == 7,
           "exact active bundle replay changed the generation");
    expect(!statement_called(sql->query_one_calls,
                             "maps.runtime.find_maintenance_blockers") &&
               !statement_called(sql->query_one_calls,
                                 "maps.activation.insert_event") &&
               !statement_called(sql->executed,
                                 "maps.runtime.upsert_active"),
           "exact replay performed maintenance activation writes");
  }
}

void test_postgres_map_runtime_blockers_and_explicit_rollback() {
  const auto old_map = bundle_identity("1.0.0", "map-v1", 'a');
  const auto new_map = bundle_identity("2.0.0", "map-v2", 'b');
  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.runtime.lock_site"] = sql_row({{"site_id", "site"}});
    sql->one_rows["maps.runtime.require_open_maintenance_window"] =
        sql_row({{"window_id", "window"}});
    sql->one_rows["maps.runtime.lock_target_version"] =
        metadata_row(new_map, "PUBLISHED");
    sql->one_rows["maps.runtime.find_for_update"] =
        runtime_row(old_map, "ARCHIVED", 1);
    sql->one_rows["maps.runtime.find_maintenance_blockers"] = sql_row(
        {{"has_non_terminal_orders", "t"},
         {"has_pending_outbox", "f"},
         {"has_running_simulations", "f"}});
    amr::PostgresMapRepository repository(sql);

    bool rejected = false;
    try {
      static_cast<void>(repository.activate_maintenance_window(
          new_map, "operator", "blocked activation"));
    } catch (const std::runtime_error&) {
      rejected = true;
    }
    expect(rejected && statement_called(sql->executed, "transaction.rollback"),
           "non-terminal order did not roll back map activation");
    expect(!statement_called(sql->executed, "maps.runtime.upsert_active"),
           "blocked activation changed the active pointer");
  }

  {
    auto sql = std::make_shared<ScriptedMapSqlExecutor>();
    sql->one_rows["maps.runtime.lock_site"] = sql_row({{"site_id", "site"}});
    sql->one_rows["maps.runtime.require_open_maintenance_window"] =
        sql_row({{"window_id", "window"}});
    sql->one_rows["maps.runtime.lock_target_version"] =
        metadata_row(old_map, "ARCHIVED");
    sql->one_rows["maps.runtime.find_for_update"] =
        runtime_row(new_map, "PUBLISHED", 2, old_map);
    sql->one_rows["maps.runtime.find_maintenance_blockers"] = sql_row(
        {{"has_non_terminal_orders", "f"},
         {"has_pending_outbox", "f"},
         {"has_running_simulations", "f"}});
    sql->one_rows["maps.activation.insert_event"] =
        sql_row({{"event_id", "rollback-event"}});
    amr::PostgresMapRepository repository(sql);

    const auto rolled_back = repository.rollback_maintenance_window(
        old_map, "operator", "explicit rollback");
    expect(rolled_back.operation == "ROLLBACK" &&
               rolled_back.runtime.generation == 3 &&
               rolled_back.runtime.active.map_version_id == "map-v1" &&
               rolled_back.runtime.previous &&
               rolled_back.runtime.previous->map_version_id == "map-v2",
           "explicit rollback did not swap active and previous identities");
    expect(statement_called(sql->executed,
                            "maps.runtime.archive_published_for_rollback") &&
               statement_called(sql->executed,
                                "maps.runtime.publish_rollback_target") &&
               statement_called(sql->executed, "maps.runtime.upsert_active") &&
               statement_called(sql->executed, "transaction.commit"),
           "rollback did not atomically switch catalog and runtime state");
  }
}

}  // namespace

int main() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"valid sample and canonical source",
       test_valid_sample_and_canonical_source},
      {"strict JSON schema errors", test_strict_json_schema_errors},
      {"JSON and collection complexity limits",
       test_json_and_collection_complexity_limits},
      {"properties, issue, and canonical source limits",
       test_properties_issue_and_canonical_source_limits},
      {"enum validation", test_enum_validation},
      {"unique identifiers", test_unique_identifiers},
      {"programmatic required fields and properties",
       test_programmatic_required_fields_and_properties},
      {"numeric database contract and canonicalization",
       test_numeric_database_contract_and_canonicalization},
      {"reversible VDA mapId", test_vda_map_id_is_reversible},
      {"references and reverse ID collision",
       test_references_and_reverse_id_collision},
      {"topology and lift semantics", test_topology_and_lift_semantics},
      {"canonical array order", test_canonical_order_is_array_order_independent},
      {"global locale independent compilation",
       test_compilation_is_independent_of_global_locale},
      {"Gazebo safe-name collisions",
       test_gazebo_model_names_survive_safe_name_collisions},
      {"deterministic compilation",
       test_compilation_is_deterministic_and_contains_core_contract},
      {"SHA-256 known vectors", test_sha256_known_vectors},
      {"PostgreSQL map import canonical source persistence",
       test_postgres_map_import_canonical_source_persistence},
      {"PostgreSQL map authoring version reads",
       test_postgres_map_authoring_version_reads},
      {"PostgreSQL validation by immutable map ID",
       test_postgres_map_validation_by_immutable_id},
      {"PostgreSQL map runtime metadata reads",
       test_postgres_map_runtime_metadata_reads},
      {"PostgreSQL catalog publish by ID CAS and replay",
       test_postgres_catalog_publish_by_id_cas_and_replay},
      {"PostgreSQL map runtime activation and replay",
       test_postgres_map_runtime_activation_and_replay},
      {"PostgreSQL map runtime blockers and rollback",
       test_postgres_map_runtime_blockers_and_explicit_rollback},
  };

  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_compiler_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map compiler test failed: " << error.what() << '\n';
    return 1;
  }

  std::cout << tests.size() << " map compiler tests passed\n";
  return 0;
}
