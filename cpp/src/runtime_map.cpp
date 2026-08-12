#include "amr/runtime_map.hpp"

#include "amr/sha256.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace amr {

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr const char* kManifestSchema = "mhs.map-artifacts/v1";
constexpr const char* kSourceSchema = "mhs.map/v1";
constexpr const char* kVdaSchema = "mhs.vda5050-map/v1";
constexpr const char* kUiSchema = "mhs.ui-map/v1";
constexpr const char* kSupportedCompilerVersion =
    "mhs-map-compiler/0.2.0";
constexpr std::uintmax_t kMaximumArtifactBytes = 64U * 1024U * 1024U;

[[noreturn]] void fail(const std::string& message) {
  throw std::runtime_error("runtime map bundle: " + message);
}

void require(const bool condition, const std::string& message) {
  if (!condition) {
    fail(message);
  }
}

std::string field_path(const std::string& parent, const std::string& field) {
  return parent == "/" ? parent + field : parent + "/" + field;
}

Json parse_strict_json(const std::string& payload,
                       const std::string& artifact_name) {
  bool duplicate_key = false;
  std::vector<std::set<std::string>> object_keys;
  try {
    auto result = Json::parse(
        payload,
        [&](const int, const Json::parse_event_t event, Json& parsed) {
          if (event == Json::parse_event_t::object_start) {
            object_keys.emplace_back();
          } else if (event == Json::parse_event_t::key) {
            require(!object_keys.empty(),
                    artifact_name + " JSON parser lost object context");
            const auto key = parsed.get<std::string>();
            if (!object_keys.back().insert(key).second) {
              duplicate_key = true;
            }
          } else if (event == Json::parse_event_t::object_end) {
            require(!object_keys.empty(),
                    artifact_name + " JSON parser lost object context");
            object_keys.pop_back();
          }
          return true;
        },
        true, false);
    require(!duplicate_key, artifact_name + " contains a duplicate JSON key");
    return result;
  } catch (const nlohmann::json::exception& error) {
    fail(artifact_name + " is not valid JSON: " + error.what());
  }
}

void require_object_shape(
    const Json& value, const std::string& path,
    const std::initializer_list<std::string_view> required_fields,
    const std::initializer_list<std::string_view> optional_fields = {}) {
  require(value.is_object(), path + " must be an object");
  std::set<std::string> allowed;
  for (const auto field : required_fields) {
    allowed.emplace(field);
    require(value.contains(std::string(field)),
            field_path(path, std::string(field)) + " is required");
  }
  for (const auto field : optional_fields) {
    allowed.emplace(field);
  }
  for (auto iterator = value.begin(); iterator != value.end(); ++iterator) {
    require(allowed.count(iterator.key()) != 0,
            field_path(path, iterator.key()) + " is an unknown field");
  }
}

const Json* required_array(const Json& object, const std::string& key,
                           const std::string& path) {
  const auto& value = object.at(key);
  require(value.is_array(), field_path(path, key) + " must be an array");
  return &value;
}

std::string required_string(const Json& object, const std::string& key,
                            const std::string& path) {
  const auto& value = object.at(key);
  require(value.is_string(), field_path(path, key) + " must be a string");
  const auto result = value.get<std::string>();
  require(!result.empty(), field_path(path, key) + " must not be empty");
  return result;
}

double required_number(const Json& object, const std::string& key,
                       const std::string& path) {
  const auto& value = object.at(key);
  require(value.is_number(), field_path(path, key) + " must be a number");
  const auto result = value.get<double>();
  require(std::isfinite(result),
          field_path(path, key) + " must be a finite number");
  return result;
}

std::optional<double> optional_number(const Json& object,
                                      const std::string& key,
                                      const std::string& path) {
  if (!object.contains(key)) {
    return std::nullopt;
  }
  return required_number(object, key, path);
}

bool required_bool(const Json& object, const std::string& key,
                   const std::string& path) {
  const auto& value = object.at(key);
  require(value.is_boolean(), field_path(path, key) + " must be a boolean");
  return value.get<bool>();
}

std::size_t required_count(const Json& object, const std::string& key,
                           const std::string& path) {
  const auto& value = object.at(key);
  require(value.is_number_integer(),
          field_path(path, key) + " must be a non-negative integer");
  if (value.is_number_unsigned()) {
    const auto count = value.get<std::uint64_t>();
    require(count <= std::numeric_limits<std::size_t>::max(),
            field_path(path, key) + " is too large");
    return static_cast<std::size_t>(count);
  }
  const auto count = value.get<std::int64_t>();
  require(count >= 0,
          field_path(path, key) + " must be a non-negative integer");
  return static_cast<std::size_t>(count);
}

void require_properties(const Json& object, const std::string& path) {
  require(object.at("properties").is_object(),
          field_path(path, "properties") + " must be an object");
}

void require_same(const std::string& actual, const std::string& expected,
                  const std::string& path) {
  require(actual == expected,
          path + " does not match the manifest/runtime identity");
}

void require_same_number(const double actual, const double expected,
                         const std::string& path) {
  require(actual == expected,
          path + " does not match the corresponding artifact value");
}

void validate_sha256(const std::string& value, const std::string& path) {
  require(value.size() == 64, path + " must contain 64 lowercase hex digits");
  require(std::all_of(value.begin(), value.end(), [](const char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
          }),
          path + " must contain 64 lowercase hex digits");
}

std::string read_binary_file(const fs::path& path) {
  const auto byte_count = fs::file_size(path);
  require(byte_count <= kMaximumArtifactBytes,
          "artifact exceeds the 64 MiB size limit: " + path.string());
  std::ifstream input(path, std::ios::binary);
  require(static_cast<bool>(input), "cannot open " + path.string());
  std::string output(static_cast<std::size_t>(byte_count), '\0');
  if (!output.empty()) {
    input.read(output.data(), static_cast<std::streamsize>(output.size()));
    require(input.gcount() == static_cast<std::streamsize>(output.size()),
            "artifact changed or was truncated while reading: " +
                path.string());
  }
  char extra = 0;
  require(!input.get(extra),
          "artifact changed or exceeded its checked size while reading: " +
              path.string());
  require(input.eof() && !input.bad(), "cannot read " + path.string());
  return output;
}

struct ManifestCounts {
  std::size_t directed_lanes{};
  std::size_t floors{};
  std::size_t locations{};
  std::size_t source_lanes{};
  std::size_t waypoints{};
};

struct ManifestArtifact {
  std::string role;
  std::string media_type;
  std::string relative_path;
  std::string sha256;
};

struct ParsedManifest {
  std::string site_code;
  std::string map_version;
  std::string source_sha256;
  std::string compiler_version;
  RuntimeMapProjection projection;
  ManifestCounts counts;
  std::map<std::string, ManifestArtifact> artifacts;
};

ParsedManifest parse_manifest(const std::string& payload) {
  const auto root = parse_strict_json(payload, "manifest");
  require_object_shape(
      root, "/",
      {"artifacts", "compilerVersion", "counts", "mapVersion", "projection",
       "schemaVersion", "siteCode", "sourceSchemaVersion", "sourceSha256"});

  require_same(required_string(root, "schemaVersion", "/"), kManifestSchema,
               "/schemaVersion");
  require_same(required_string(root, "sourceSchemaVersion", "/"),
               kSourceSchema, "/sourceSchemaVersion");

  ParsedManifest result;
  result.compiler_version = required_string(root, "compilerVersion", "/");
  require_same(result.compiler_version, kSupportedCompilerVersion,
               "/compilerVersion");
  result.site_code = required_string(root, "siteCode", "/");
  result.map_version = required_string(root, "mapVersion", "/");
  result.source_sha256 = required_string(root, "sourceSha256", "/");
  validate_sha256(result.source_sha256, "/sourceSha256");

  const auto& projection = root.at("projection");
  require_object_shape(
      projection, "/projection",
      {"floorElevationYScale", "gazeboWorldName", "mode", "rmfBuildingName",
       "rmfLevelName"});
  result.projection.floor_elevation_y_scale =
      required_number(projection, "floorElevationYScale", "/projection");
  require(result.projection.floor_elevation_y_scale >= 0.0,
          "/projection/floorElevationYScale must be non-negative");
  result.projection.mode = required_string(projection, "mode", "/projection");
  require_same(result.projection.mode, "LOGICAL_FLATTENED_ELEVATION_Y",
               "/projection/mode");
  result.projection.rmf_building_name =
      required_string(projection, "rmfBuildingName", "/projection");
  result.projection.rmf_level_name =
      required_string(projection, "rmfLevelName", "/projection");
  result.projection.gazebo_world_name =
      required_string(projection, "gazeboWorldName", "/projection");

  const auto& counts = root.at("counts");
  require_object_shape(counts, "/counts",
                       {"directedLanes", "floors", "locations", "sourceLanes",
                        "waypoints"});
  result.counts.directed_lanes =
      required_count(counts, "directedLanes", "/counts");
  result.counts.floors = required_count(counts, "floors", "/counts");
  result.counts.locations = required_count(counts, "locations", "/counts");
  result.counts.source_lanes =
      required_count(counts, "sourceLanes", "/counts");
  result.counts.waypoints = required_count(counts, "waypoints", "/counts");
  require(result.counts.floors > 0, "/counts/floors must be positive");
  require(result.counts.waypoints > 0, "/counts/waypoints must be positive");

  const std::map<std::string, std::pair<std::string, std::string>> expected{
      {"RMF_NAV_GRAPH", {"application/yaml", "rmf-nav-graph.yaml"}},
      {"VDA5050_MAPPING", {"application/json", "vda5050-map.json"}},
      {"UI_MAP", {"application/json", "ui-map.json"}},
      {"GAZEBO_WORLD", {"application/xml", "gazebo-world.sdf"}},
  };
  const auto& artifacts = *required_array(root, "artifacts", "/");
  require(artifacts.size() == expected.size(),
          "/artifacts must contain exactly four entries");
  std::set<std::string> paths;
  for (std::size_t index = 0; index < artifacts.size(); ++index) {
    const auto path = "/artifacts/" + std::to_string(index);
    const auto& value = artifacts.at(index);
    require_object_shape(value, path,
                         {"mediaType", "path", "role", "sha256"});
    ManifestArtifact artifact;
    artifact.role = required_string(value, "role", path);
    artifact.media_type = required_string(value, "mediaType", path);
    artifact.relative_path = required_string(value, "path", path);
    artifact.sha256 = required_string(value, "sha256", path);
    validate_sha256(artifact.sha256, field_path(path, "sha256"));
    const auto expected_artifact = expected.find(artifact.role);
    require(expected_artifact != expected.end(),
            field_path(path, "role") + " has an unsupported role");
    require(result.artifacts.count(artifact.role) == 0,
            field_path(path, "role") + " duplicates an artifact role");
    require(paths.insert(artifact.relative_path).second,
            field_path(path, "path") + " duplicates an artifact path");
    require_same(artifact.media_type, expected_artifact->second.first,
                 field_path(path, "mediaType"));
    require_same(artifact.relative_path, expected_artifact->second.second,
                 field_path(path, "path"));
    result.artifacts.emplace(artifact.role, std::move(artifact));
  }
  return result;
}

fs::path resolve_artifact(const fs::path& root,
                          const std::string& relative_text) {
  require(relative_text.find('\\') == std::string::npos,
          "artifact path must use portable '/' separators: " + relative_text);
  const fs::path relative(relative_text);
  require(!relative.empty() && !relative.is_absolute() &&
              !relative.has_root_name() && !relative.has_root_directory(),
          "artifact path must be relative: " + relative_text);
  require(relative == relative.lexically_normal(),
          "artifact path must be normalized: " + relative_text);
  for (const auto& component : relative) {
    require(component != "." && component != ".." && !component.empty(),
            "artifact path contains traversal: " + relative_text);
  }

  const auto target = (root / relative).lexically_normal();
  auto current = root;
  for (const auto& component : relative) {
    current /= component;
    const auto status = fs::symlink_status(current);
    require(status.type() != fs::file_type::symlink,
            "artifact path contains a symlink: " + current.string());
  }
  require(fs::is_regular_file(target),
          "artifact is not a regular file: " + target.string());
  const auto canonical_root = fs::canonical(root);
  const auto canonical_target = fs::canonical(target);
  const auto within_root = canonical_target.lexically_relative(canonical_root);
  require(!within_root.empty() && !within_root.is_absolute() &&
              *within_root.begin() != "..",
          "artifact escapes bundle directory: " + relative_text);
  return canonical_target;
}

void validate_directory_contents(const fs::path& root,
                                 const std::set<fs::path>& expected_files) {
  std::set<fs::path> found;
  for (fs::recursive_directory_iterator iterator(root), end; iterator != end;
       ++iterator) {
    const auto status = iterator->symlink_status();
    require(status.type() != fs::file_type::symlink,
            "bundle directory contains a symlink: " +
                iterator->path().string());
    require(!fs::is_directory(status),
            "bundle directory contains an extra directory: " +
                iterator->path().string());
    require(fs::is_regular_file(status),
            "bundle directory contains a non-regular file: " +
                iterator->path().string());
    const auto canonical = fs::canonical(iterator->path());
    require(expected_files.count(canonical) != 0,
            "bundle directory contains an extra file: " + canonical.string());
    found.insert(std::move(canonical));
  }
  require(found == expected_files,
          "bundle directory does not contain exactly the manifest and four "
          "artifacts");
}

struct SourcePose {
  double x{};
  double y{};
  double theta{};
};

SourcePose parse_position(const Json& value, const std::string& path) {
  require_object_shape(value, path, {"theta", "x", "y"});
  return SourcePose{required_number(value, "x", path),
                    required_number(value, "y", path),
                    required_number(value, "theta", path)};
}

struct ParsedVda {
  std::vector<RuntimeMapNode> nodes;
  std::vector<RuntimeMapEdge> edges;
  std::vector<RuntimeMapLocation> locations;
  std::map<std::string, SourcePose> source_pose_by_code;
};

ParsedVda parse_vda_mapping(const std::string& payload,
                            const ParsedManifest& manifest) {
  const auto root = parse_strict_json(payload, "VDA5050 mapping");
  require_object_shape(root, "/",
                       {"compilerVersion", "edges", "locations", "mapVersion",
                        "nodes", "projection", "schemaVersion", "siteCode",
                        "sourceSha256"});
  require_same(required_string(root, "schemaVersion", "/"), kVdaSchema,
               "/schemaVersion");
  require_same(required_string(root, "compilerVersion", "/"),
               manifest.compiler_version, "/compilerVersion");
  require_same(required_string(root, "siteCode", "/"), manifest.site_code,
               "/siteCode");
  require_same(required_string(root, "mapVersion", "/"),
               manifest.map_version, "/mapVersion");
  require_same(required_string(root, "sourceSha256", "/"),
               manifest.source_sha256, "/sourceSha256");

  const auto& projection = root.at("projection");
  require_object_shape(projection, "/projection",
                       {"floorElevationYScale", "mode", "rmfLevelName"});
  require_same_number(
      required_number(projection, "floorElevationYScale", "/projection"),
      manifest.projection.floor_elevation_y_scale,
      "/projection/floorElevationYScale");
  require_same(required_string(projection, "mode", "/projection"),
               manifest.projection.mode, "/projection/mode");
  require_same(required_string(projection, "rmfLevelName", "/projection"),
               manifest.projection.rmf_level_name,
               "/projection/rmfLevelName");

  ParsedVda result;
  const auto& nodes = *required_array(root, "nodes", "/");
  require(nodes.size() == manifest.counts.waypoints,
          "/nodes count does not match manifest /counts/waypoints");
  std::set<std::string> codes;
  std::set<std::string> node_ids;
  std::set<std::string> rmf_names;
  std::map<std::string, std::string> node_id_by_code;
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const auto path = "/nodes/" + std::to_string(index);
    const auto& value = nodes.at(index);
    require_object_shape(value, path,
                         {"code", "floorCode", "mapId", "nodeId",
                          "projectedPosition", "properties",
                          "rmfWaypointName", "sourcePosition", "type"});
    require_properties(value, path);
    RuntimeMapNode node;
    node.code = required_string(value, "code", path);
    node.floor_code = required_string(value, "floorCode", path);
    node.map_id = required_string(value, "mapId", path);
    node.vda_node_id = required_string(value, "nodeId", path);
    node.rmf_waypoint_name =
        required_string(value, "rmfWaypointName", path);
    node.type = required_string(value, "type", path);
    node.properties_json = value.at("properties").dump();
    const auto projected =
        parse_position(value.at("projectedPosition"), path + "/projectedPosition");
    node.projected_x = projected.x;
    node.projected_y = projected.y;
    node.projected_theta = projected.theta;
    const auto source =
        parse_position(value.at("sourcePosition"), path + "/sourcePosition");
    node.source_x = source.x;
    node.source_y = source.y;
    node.source_theta = source.theta;
    require(codes.insert(node.code).second,
            field_path(path, "code") + " is duplicated");
    require(node_ids.insert(node.vda_node_id).second,
            field_path(path, "nodeId") + " is duplicated");
    require(rmf_names.insert(node.rmf_waypoint_name).second,
            field_path(path, "rmfWaypointName") + " is duplicated");
    require_same(node.map_id,
                 manifest.site_code + "/" + manifest.map_version + "/" +
                     node.floor_code,
                 field_path(path, "mapId"));
    node_id_by_code.emplace(node.code, node.vda_node_id);
    result.source_pose_by_code.emplace(node.code, source);
    result.nodes.push_back(std::move(node));
  }

  const auto& locations = *required_array(root, "locations", "/");
  require(locations.size() == manifest.counts.locations,
          "/locations count does not match manifest /counts/locations");
  std::set<std::string> location_codes;
  std::set<std::string> enabled_location_waypoints;
  for (std::size_t index = 0; index < locations.size(); ++index) {
    const auto path = "/locations/" + std::to_string(index);
    const auto& value = locations.at(index);
    require_object_shape(value, path,
                         {"code", "enabled", "name", "properties",
                          "rmfWaypointName", "type", "vdaNodeId",
                          "waypointCode"});
    require_properties(value, path);
    RuntimeMapLocation location;
    location.code = required_string(value, "code", path);
    location.enabled = required_bool(value, "enabled", path);
    location.name = required_string(value, "name", path);
    location.type = required_string(value, "type", path);
    location.properties_json = value.at("properties").dump();
    location.waypoint_code = required_string(value, "waypointCode", path);
    require(location_codes.insert(location.code).second,
            field_path(path, "code") + " is duplicated");
    const auto node_id = node_id_by_code.find(location.waypoint_code);
    require(node_id != node_id_by_code.end(),
            field_path(path, "waypointCode") + " references no node");
    const auto node = std::find_if(
        result.nodes.begin(), result.nodes.end(), [&](const auto& candidate) {
          return candidate.code == location.waypoint_code;
        });
    require(node != result.nodes.end(),
            field_path(path, "waypointCode") + " references no node");
    require_same(required_string(value, "rmfWaypointName", path),
                 node->rmf_waypoint_name,
                 field_path(path, "rmfWaypointName"));
    require_same(required_string(value, "vdaNodeId", path), node->vda_node_id,
                 field_path(path, "vdaNodeId"));
    if (location.enabled) {
      require(enabled_location_waypoints.insert(location.waypoint_code).second,
              path + " binds an enabled location to a waypoint that already "
                     "has an enabled location");
    }
    result.locations.push_back(std::move(location));
  }

  const auto& edges = *required_array(root, "edges", "/");
  require(edges.size() == manifest.counts.directed_lanes,
          "/edges count does not match manifest /counts/directedLanes");
  std::set<std::string> edge_ids;
  std::set<std::string> rmf_lane_names;
  std::set<std::pair<std::string, std::string>> endpoints;
  for (std::size_t index = 0; index < edges.size(); ++index) {
    const auto path = "/edges/" + std::to_string(index);
    const auto& value = edges.at(index);
    require_object_shape(
        value, path,
        {"direction", "edgeId", "endNodeId", "fromWaypointCode", "length",
         "properties", "rmfLaneName", "startNodeId", "toWaypointCode",
         "type"},
        {"maxSpeed"});
    require_properties(value, path);
    require_same(required_string(value, "direction", path), "ONE_WAY",
                 field_path(path, "direction"));
    RuntimeMapEdge edge;
    edge.vda_edge_id = required_string(value, "edgeId", path);
    edge.rmf_lane_name = required_string(value, "rmfLaneName", path);
    edge.from_waypoint_code =
        required_string(value, "fromWaypointCode", path);
    edge.to_waypoint_code = required_string(value, "toWaypointCode", path);
    edge.start_node_id = required_string(value, "startNodeId", path);
    edge.end_node_id = required_string(value, "endNodeId", path);
    edge.type = required_string(value, "type", path);
    edge.properties_json = value.at("properties").dump();
    edge.length = required_number(value, "length", path);
    edge.max_speed = optional_number(value, "maxSpeed", path);
    require(edge.length > 0.0, field_path(path, "length") + " must be positive");
    require(!edge.max_speed || *edge.max_speed > 0.0,
            field_path(path, "maxSpeed") + " must be positive");
    require(edge.from_waypoint_code != edge.to_waypoint_code,
            path + " must connect two different waypoints");
    const auto from_node = node_id_by_code.find(edge.from_waypoint_code);
    const auto to_node = node_id_by_code.find(edge.to_waypoint_code);
    require(from_node != node_id_by_code.end(),
            field_path(path, "fromWaypointCode") + " references no node");
    require(to_node != node_id_by_code.end(),
            field_path(path, "toWaypointCode") + " references no node");
    require_same(edge.start_node_id, from_node->second,
                 field_path(path, "startNodeId"));
    require_same(edge.end_node_id, to_node->second,
                 field_path(path, "endNodeId"));
    require(edge_ids.insert(edge.vda_edge_id).second,
            field_path(path, "edgeId") + " is duplicated");
    require(rmf_lane_names.insert(edge.rmf_lane_name).second,
            field_path(path, "rmfLaneName") + " is duplicated");
    require(endpoints
                .insert({edge.from_waypoint_code, edge.to_waypoint_code})
                .second,
            path + " duplicates a directed endpoint pair");
    result.edges.push_back(std::move(edge));
  }
  return result;
}

std::string format_number(const double value) {
  std::ostringstream output;
  output.imbue(std::locale::classic());
  output << std::fixed << std::setprecision(6) << value;
  auto result = output.str();
  while (result.size() > 2 && result.back() == '0') {
    result.pop_back();
  }
  if (!result.empty() && result.back() == '.') {
    result.push_back('0');
  }
  return result == "-0.0" ? "0.0" : result;
}

std::string expected_rmf_graph(const ParsedManifest& manifest,
                               const ParsedVda& vda) {
  std::ostringstream graph;
  graph.imbue(std::locale::classic());
  graph << "building_name: " << Json(manifest.projection.rmf_building_name).dump()
        << "\nlevels:\n"
        << "  " << Json(manifest.projection.rmf_level_name).dump() << ":\n"
        << "    vertices:\n";
  std::map<std::string, std::size_t> vertex_index_by_code;
  for (std::size_t index = 0; index < vda.nodes.size(); ++index) {
    const auto& node = vda.nodes[index];
    vertex_index_by_code.emplace(node.code, index);
    graph << "      - [" << format_number(node.projected_x) << ", "
          << format_number(node.projected_y) << ", {name: "
          << Json(node.rmf_waypoint_name).dump();
    if (node.type == "CHARGER") {
      graph << ", is_charger: true";
    }
    if (node.type == "PARKING" || node.type == "CHARGER") {
      graph << ", is_parking_spot: true";
    }
    if (node.type == "LOCATION" || node.type == "WAITING" ||
        node.type == "LIFT" || node.type == "DOOR") {
      graph << ", is_holding_point: true";
    }
    graph << "}]\n";
  }
  graph << "    lanes:\n";
  for (const auto& edge : vda.edges) {
    graph << "      - [" << vertex_index_by_code.at(edge.from_waypoint_code)
          << ", " << vertex_index_by_code.at(edge.to_waypoint_code) << ", {";
    if (edge.max_speed) {
      graph << "speed_limit: " << format_number(*edge.max_speed);
    }
    graph << "}]\n";
  }
  return graph.str();
}

std::string xml_escape(const std::string& value) {
  std::ostringstream output;
  for (const auto ch : value) {
    switch (ch) {
      case '&':
        output << "&amp;";
        break;
      case '<':
        output << "&lt;";
        break;
      case '>':
        output << "&gt;";
        break;
      case '\"':
        output << "&quot;";
        break;
      case '\'':
        output << "&apos;";
        break;
      default:
        output << ch;
    }
  }
  return output.str();
}

std::size_t count_occurrences(const std::string& text,
                              const std::string& marker) {
  std::size_t count = 0;
  std::size_t offset = 0;
  while ((offset = text.find(marker, offset)) != std::string::npos) {
    ++count;
    offset += marker.size();
  }
  return count;
}

void validate_gazebo_world(const std::string& payload,
                           const ParsedManifest& manifest) {
  require(payload.rfind("<?xml version=\"1.0\"?>\n<sdf version=\"1.9\">\n", 0) ==
              0,
          "Gazebo world has an unsupported SDF header");
  const auto world_marker = "<world name=\"" +
                            xml_escape(manifest.projection.gazebo_world_name) +
                            "\">";
  require(count_occurrences(payload, world_marker) == 1,
          "Gazebo world identity does not match manifest projection");
  require(payload.size() >= std::string("</world>\n</sdf>\n").size() &&
              payload.compare(payload.size() - std::string("</world>\n</sdf>\n").size(),
                              std::string("</world>\n</sdf>\n").size(),
                              "</world>\n</sdf>\n") == 0,
          "Gazebo world has an invalid document terminator");
  const auto expected_models = std::size_t{1} + manifest.counts.source_lanes +
                               manifest.counts.waypoints;
  require(count_occurrences(payload, "<model name=\"") == expected_models,
          "Gazebo world model count does not match manifest counts");
}

std::vector<RuntimeMapLocation> parse_and_validate_ui_map(
    const std::string& payload, const ParsedManifest& manifest,
    const ParsedVda& vda) {
  const auto root = parse_strict_json(payload, "UI map");
  require_object_shape(
      root, "/",
      {"compilerVersion", "directedLanes", "floors", "locations",
       "mapVersion", "schemaVersion", "site", "sourceLanes", "sourceSha256",
       "waypoints"});
  require_same(required_string(root, "schemaVersion", "/"), kUiSchema,
               "/schemaVersion");
  require_same(required_string(root, "compilerVersion", "/"),
               manifest.compiler_version, "/compilerVersion");
  require_same(required_string(root, "mapVersion", "/"),
               manifest.map_version, "/mapVersion");
  require_same(required_string(root, "sourceSha256", "/"),
               manifest.source_sha256, "/sourceSha256");

  const auto& site = root.at("site");
  require_object_shape(site, "/site", {"code", "name", "timezone"});
  require_same(required_string(site, "code", "/site"), manifest.site_code,
               "/site/code");
  static_cast<void>(required_string(site, "name", "/site"));
  static_cast<void>(required_string(site, "timezone", "/site"));

  const auto& floors = *required_array(root, "floors", "/");
  require(floors.size() == manifest.counts.floors,
          "/floors count does not match manifest /counts/floors");
  std::set<std::string> floor_codes;
  for (std::size_t index = 0; index < floors.size(); ++index) {
    const auto path = "/floors/" + std::to_string(index);
    const auto& floor = floors.at(index);
    require_object_shape(floor, path, {"code", "elevation", "name"});
    const auto code = required_string(floor, "code", path);
    require(floor_codes.insert(code).second,
            field_path(path, "code") + " is duplicated");
    static_cast<void>(required_number(floor, "elevation", path));
    static_cast<void>(required_string(floor, "name", path));
  }
  for (const auto& node : vda.nodes) {
    require(floor_codes.count(node.floor_code) != 0,
            "VDA node " + node.code + " references no UI floor");
  }

  std::map<std::string, const RuntimeMapNode*> node_by_code;
  for (const auto& node : vda.nodes) {
    node_by_code.emplace(node.code, &node);
  }
  const auto& waypoints = *required_array(root, "waypoints", "/");
  require(waypoints.size() == manifest.counts.waypoints,
          "/waypoints count does not match manifest /counts/waypoints");
  std::set<std::string> ui_waypoint_codes;
  for (std::size_t index = 0; index < waypoints.size(); ++index) {
    const auto path = "/waypoints/" + std::to_string(index);
    const auto& waypoint = waypoints.at(index);
    require_object_shape(
        waypoint, path,
        {"code", "floorCode", "nodeId", "projectedX", "projectedY",
         "properties", "rmfWaypointName", "type", "x", "y", "yaw"});
    require_properties(waypoint, path);
    const auto code = required_string(waypoint, "code", path);
    require(ui_waypoint_codes.insert(code).second,
            field_path(path, "code") + " is duplicated");
    const auto mapped = node_by_code.find(code);
    require(mapped != node_by_code.end(),
            field_path(path, "code") + " has no VDA node");
    const auto& node = *mapped->second;
    require_same(required_string(waypoint, "floorCode", path), node.floor_code,
                 field_path(path, "floorCode"));
    require_same(required_string(waypoint, "nodeId", path), node.vda_node_id,
                 field_path(path, "nodeId"));
    require_same(required_string(waypoint, "rmfWaypointName", path),
                 node.rmf_waypoint_name,
                 field_path(path, "rmfWaypointName"));
    require_same(required_string(waypoint, "type", path), node.type,
                 field_path(path, "type"));
    require_same(waypoint.at("properties").dump(), node.properties_json,
                 field_path(path, "properties"));
    require_same_number(required_number(waypoint, "projectedX", path),
                        node.projected_x, field_path(path, "projectedX"));
    require_same_number(required_number(waypoint, "projectedY", path),
                        node.projected_y, field_path(path, "projectedY"));
    const auto source = vda.source_pose_by_code.at(code);
    require_same_number(required_number(waypoint, "x", path), source.x,
                        field_path(path, "x"));
    require_same_number(required_number(waypoint, "y", path), source.y,
                        field_path(path, "y"));
    require_same_number(required_number(waypoint, "yaw", path), source.theta,
                        field_path(path, "yaw"));
  }

  std::map<std::string, const RuntimeMapEdge*> edge_by_id;
  for (const auto& edge : vda.edges) {
    edge_by_id.emplace(edge.vda_edge_id, &edge);
  }
  const auto& directed_lanes = *required_array(root, "directedLanes", "/");
  require(directed_lanes.size() == manifest.counts.directed_lanes,
          "/directedLanes count does not match manifest counts");
  std::set<std::string> ui_directed_edge_ids;
  for (std::size_t index = 0; index < directed_lanes.size(); ++index) {
    const auto path = "/directedLanes/" + std::to_string(index);
    const auto& lane = directed_lanes.at(index);
    require_object_shape(lane, path,
                         {"edgeId", "from", "rmfLaneName", "to", "type"},
                         {"speedLimit"});
    const auto edge_id = required_string(lane, "edgeId", path);
    require(ui_directed_edge_ids.insert(edge_id).second,
            field_path(path, "edgeId") + " is duplicated");
    const auto mapped = edge_by_id.find(edge_id);
    require(mapped != edge_by_id.end(),
            field_path(path, "edgeId") + " has no VDA edge");
    const auto& edge = *mapped->second;
    require_same(required_string(lane, "from", path),
                 edge.from_waypoint_code, field_path(path, "from"));
    require_same(required_string(lane, "to", path), edge.to_waypoint_code,
                 field_path(path, "to"));
    require_same(required_string(lane, "rmfLaneName", path),
                 edge.rmf_lane_name, field_path(path, "rmfLaneName"));
    require_same(required_string(lane, "type", path), edge.type,
                 field_path(path, "type"));
    require(optional_number(lane, "speedLimit", path) == edge.max_speed,
            field_path(path, "speedLimit") +
                " does not match the VDA edge");
  }

  const auto& source_lanes = *required_array(root, "sourceLanes", "/");
  require(source_lanes.size() == manifest.counts.source_lanes,
          "/sourceLanes count does not match manifest counts");
  std::set<std::string> consumed_directed_edges;
  std::size_t normalized_lane_count = 0;
  for (std::size_t index = 0; index < source_lanes.size(); ++index) {
    const auto path = "/sourceLanes/" + std::to_string(index);
    const auto& lane = source_lanes.at(index);
    require_object_shape(
        lane, path,
        {"direction", "from", "length", "properties", "to", "type",
         "vdaEdgeId"},
        {"reverseVdaEdgeId", "speedLimit"});
    require_properties(lane, path);
    const auto direction = required_string(lane, "direction", path);
    require(direction == "ONE_WAY" || direction == "TWO_WAY",
            field_path(path, "direction") + " is unsupported");
    const auto from = required_string(lane, "from", path);
    const auto to = required_string(lane, "to", path);
    require(node_by_code.count(from) != 0 && node_by_code.count(to) != 0,
            path + " references an unknown waypoint");
    const auto edge_id = required_string(lane, "vdaEdgeId", path);
    const auto forward = edge_by_id.find(edge_id);
    require(forward != edge_by_id.end(),
            field_path(path, "vdaEdgeId") + " has no directed lane");
    require(consumed_directed_edges.insert(edge_id).second,
            field_path(path, "vdaEdgeId") + " is used by multiple source lanes");
    require_same(forward->second->from_waypoint_code, from,
                 field_path(path, "from"));
    require_same(forward->second->to_waypoint_code, to,
                 field_path(path, "to"));
    require_same(forward->second->type, required_string(lane, "type", path),
                 field_path(path, "type"));
    require_same(lane.at("properties").dump(),
                 forward->second->properties_json,
                 field_path(path, "properties"));
    require_same_number(forward->second->length,
                        required_number(lane, "length", path),
                        field_path(path, "length"));
    require(forward->second->max_speed ==
                optional_number(lane, "speedLimit", path),
            field_path(path, "speedLimit") +
                " does not match the directed lane");
    ++normalized_lane_count;
    if (direction == "ONE_WAY") {
      require(!lane.contains("reverseVdaEdgeId"),
              field_path(path, "reverseVdaEdgeId") +
                  " is forbidden for ONE_WAY");
      continue;
    }
    require(lane.contains("reverseVdaEdgeId"),
            field_path(path, "reverseVdaEdgeId") +
                " is required for TWO_WAY");
    const auto reverse_id = required_string(lane, "reverseVdaEdgeId", path);
    const auto reverse = edge_by_id.find(reverse_id);
    require(reverse != edge_by_id.end(),
            field_path(path, "reverseVdaEdgeId") + " has no directed lane");
    require(consumed_directed_edges.insert(reverse_id).second,
            field_path(path, "reverseVdaEdgeId") +
                " is used by multiple source lanes");
    require_same(reverse->second->from_waypoint_code, to,
                 field_path(path, "reverseVdaEdgeId"));
    require_same(reverse->second->to_waypoint_code, from,
                 field_path(path, "reverseVdaEdgeId"));
    require_same(reverse->second->type, forward->second->type,
                 field_path(path, "reverseVdaEdgeId"));
    require_same(reverse->second->properties_json,
                 forward->second->properties_json,
                 field_path(path, "reverseVdaEdgeId"));
    require_same_number(reverse->second->length, forward->second->length,
                        field_path(path, "reverseVdaEdgeId"));
    require(reverse->second->max_speed == forward->second->max_speed,
            field_path(path, "reverseVdaEdgeId") +
                " speed does not match the forward lane");
    ++normalized_lane_count;
  }
  require(normalized_lane_count == manifest.counts.directed_lanes &&
              consumed_directed_edges.size() == vda.edges.size(),
          "UI source lanes do not account for every directed lane exactly once");

  const auto& locations = *required_array(root, "locations", "/");
  require(locations.size() == manifest.counts.locations,
          "/locations count does not match manifest /counts/locations");
  std::map<std::string, const RuntimeMapLocation*> vda_location_by_code;
  for (const auto& location : vda.locations) {
    vda_location_by_code.emplace(location.code, &location);
  }
  std::vector<RuntimeMapLocation> parsed_locations;
  std::set<std::string> location_codes;
  std::set<std::string> enabled_location_waypoints;
  for (std::size_t index = 0; index < locations.size(); ++index) {
    const auto path = "/locations/" + std::to_string(index);
    const auto& value = locations.at(index);
    require_object_shape(value, path,
                         {"code", "enabled", "name", "properties", "type",
                          "waypointCode"});
    require_properties(value, path);
    RuntimeMapLocation location;
    location.code = required_string(value, "code", path);
    location.enabled = required_bool(value, "enabled", path);
    location.name = required_string(value, "name", path);
    location.type = required_string(value, "type", path);
    location.properties_json = value.at("properties").dump();
    location.waypoint_code = required_string(value, "waypointCode", path);
    require(location_codes.insert(location.code).second,
            field_path(path, "code") + " is duplicated");
    const auto vda_location = vda_location_by_code.find(location.code);
    require(vda_location != vda_location_by_code.end(),
            field_path(path, "code") + " has no VDA location");
    require_same(location.name, vda_location->second->name,
                 field_path(path, "name"));
    require_same(location.type, vda_location->second->type,
                 field_path(path, "type"));
    require_same(location.properties_json,
                 vda_location->second->properties_json,
                 field_path(path, "properties"));
    require_same(location.waypoint_code,
                 vda_location->second->waypoint_code,
                 field_path(path, "waypointCode"));
    require(location.enabled == vda_location->second->enabled,
            field_path(path, "enabled") +
                " does not match the VDA location");
    require(node_by_code.count(location.waypoint_code) != 0,
            field_path(path, "waypointCode") + " references no node");
    if (location.enabled) {
      require(enabled_location_waypoints.insert(location.waypoint_code).second,
              path + " binds an enabled location to a waypoint that already "
                     "has an enabled location");
    }
    parsed_locations.push_back(std::move(location));
  }
  return parsed_locations;
}

template <typename Value>
const Value* lookup_index(
    const std::unordered_map<std::string, std::size_t>& index,
    const std::vector<Value>& values, const std::string& key) noexcept {
  const auto found = index.find(key);
  return found == index.end() ? nullptr : &values[found->second];
}

}  // namespace

const std::vector<RuntimeMapNode>& RuntimeMapBundle::nodes() const noexcept {
  return nodes_;
}

const std::vector<RuntimeMapEdge>& RuntimeMapBundle::edges() const noexcept {
  return edges_;
}

const std::vector<RuntimeMapLocation>& RuntimeMapBundle::locations() const
    noexcept {
  return locations_;
}

const std::string& RuntimeMapBundle::ui_map_json() const noexcept {
  return ui_map_json_;
}

const RuntimeMapNode* RuntimeMapBundle::node_by_waypoint_code(
    const std::string& code) const noexcept {
  return lookup_index(node_by_code_, nodes_, code);
}

const RuntimeMapNode* RuntimeMapBundle::node_by_rmf_waypoint(
    const std::string& name) const noexcept {
  return lookup_index(node_by_rmf_waypoint_, nodes_, name);
}

const RuntimeMapNode* RuntimeMapBundle::node_by_vda_node_id(
    const std::string& node_id) const noexcept {
  return lookup_index(node_by_vda_node_id_, nodes_, node_id);
}

const RuntimeMapNode* RuntimeMapBundle::node_by_location_code(
    const std::string& location_code) const noexcept {
  const auto location = location_by_code(location_code);
  return location == nullptr ? nullptr
                             : node_by_waypoint_code(location->waypoint_code);
}

const RuntimeMapLocation* RuntimeMapBundle::location_by_code(
    const std::string& code) const noexcept {
  return lookup_index(location_by_code_, locations_, code);
}

const RuntimeMapLocation* RuntimeMapBundle::enabled_location_by_waypoint_code(
    const std::string& waypoint_code) const noexcept {
  return lookup_index(enabled_location_by_waypoint_code_, locations_,
                      waypoint_code);
}

const RuntimeMapEdge* RuntimeMapBundle::edge_by_vda_edge_id(
    const std::string& edge_id) const noexcept {
  return lookup_index(edge_by_vda_edge_id_, edges_, edge_id);
}

const RuntimeMapEdge* RuntimeMapBundle::edge_by_rmf_lane(
    const std::string& lane_name) const noexcept {
  return lookup_index(edge_by_rmf_lane_, edges_, lane_name);
}

const RuntimeMapEdge* RuntimeMapBundle::edge_by_waypoint_codes(
    const std::string& from_code, const std::string& to_code) const noexcept {
  const auto found = edge_by_waypoint_codes_.find({from_code, to_code});
  return found == edge_by_waypoint_codes_.end() ? nullptr
                                                : &edges_[found->second];
}

const RuntimeMapEdge* RuntimeMapBundle::edge_by_rmf_waypoints(
    const std::string& from_name, const std::string& to_name) const noexcept {
  const auto* from = node_by_rmf_waypoint(from_name);
  const auto* to = node_by_rmf_waypoint(to_name);
  return from == nullptr || to == nullptr
             ? nullptr
             : edge_by_waypoint_codes(from->code, to->code);
}

RuntimeMapBundle load_runtime_map_bundle(const fs::path& manifest_path) {
  require(!manifest_path.empty(), "manifest path must not be empty");
  const auto absolute_manifest = fs::absolute(manifest_path).lexically_normal();
  const auto manifest_status = fs::symlink_status(absolute_manifest);
  require(manifest_status.type() != fs::file_type::symlink,
          "manifest must not be a symlink: " + absolute_manifest.string());
  require(fs::is_regular_file(manifest_status),
          "manifest is not a regular file: " + absolute_manifest.string());
  const auto root = absolute_manifest.parent_path();
  const auto root_status = fs::symlink_status(root);
  require(root_status.type() != fs::file_type::symlink &&
              fs::is_directory(root_status),
          "manifest parent must be a non-symlink directory: " + root.string());
  const auto canonical_manifest = fs::canonical(absolute_manifest);
  const auto manifest_payload = read_binary_file(canonical_manifest);
  const auto manifest = parse_manifest(manifest_payload);

  RuntimeMapBundle bundle;
  bundle.site_code = manifest.site_code;
  bundle.map_version = manifest.map_version;
  bundle.source_sha256 = manifest.source_sha256;
  bundle.compiler_version = manifest.compiler_version;
  bundle.manifest_sha256 = sha256_hex(manifest_payload);
  bundle.projection = manifest.projection;
  bundle.artifacts.manifest = canonical_manifest;
  bundle.artifacts.rmf_nav_graph = resolve_artifact(
      root, manifest.artifacts.at("RMF_NAV_GRAPH").relative_path);
  bundle.artifacts.vda5050_mapping = resolve_artifact(
      root, manifest.artifacts.at("VDA5050_MAPPING").relative_path);
  bundle.artifacts.ui_map =
      resolve_artifact(root, manifest.artifacts.at("UI_MAP").relative_path);
  bundle.artifacts.gazebo_world = resolve_artifact(
      root, manifest.artifacts.at("GAZEBO_WORLD").relative_path);

  const std::set<fs::path> expected_files{
      bundle.artifacts.manifest, bundle.artifacts.rmf_nav_graph,
      bundle.artifacts.vda5050_mapping, bundle.artifacts.ui_map,
      bundle.artifacts.gazebo_world};
  require(expected_files.size() == 5,
          "manifest and artifacts must resolve to five distinct files");
  validate_directory_contents(fs::canonical(root), expected_files);

  const auto rmf_payload = read_binary_file(bundle.artifacts.rmf_nav_graph);
  const auto vda_payload = read_binary_file(bundle.artifacts.vda5050_mapping);
  const auto ui_payload = read_binary_file(bundle.artifacts.ui_map);
  const auto gazebo_payload = read_binary_file(bundle.artifacts.gazebo_world);
  const std::map<std::string, std::pair<std::string, fs::path>> payloads{
      {"RMF_NAV_GRAPH", {rmf_payload, bundle.artifacts.rmf_nav_graph}},
      {"VDA5050_MAPPING", {vda_payload, bundle.artifacts.vda5050_mapping}},
      {"UI_MAP", {ui_payload, bundle.artifacts.ui_map}},
      {"GAZEBO_WORLD", {gazebo_payload, bundle.artifacts.gazebo_world}},
  };
  for (const auto& [role, value] : payloads) {
    require_same(sha256_hex(value.first), manifest.artifacts.at(role).sha256,
                 value.second.string() + " SHA-256");
  }

  const auto vda = parse_vda_mapping(vda_payload, manifest);
  bundle.nodes_ = vda.nodes;
  bundle.edges_ = vda.edges;
  for (std::size_t index = 0; index < bundle.nodes_.size(); ++index) {
    const auto& node = bundle.nodes_[index];
    require(bundle.node_by_code_.emplace(node.code, index).second,
            "duplicate waypoint code " + node.code);
    require(bundle.node_by_rmf_waypoint_
                .emplace(node.rmf_waypoint_name, index)
                .second,
            "duplicate RMF waypoint name " + node.rmf_waypoint_name);
    require(bundle.node_by_vda_node_id_.emplace(node.vda_node_id, index).second,
            "duplicate VDA node ID " + node.vda_node_id);
  }
  for (std::size_t index = 0; index < bundle.edges_.size(); ++index) {
    const auto& edge = bundle.edges_[index];
    require(bundle.edge_by_vda_edge_id_.emplace(edge.vda_edge_id, index).second,
            "duplicate VDA edge ID " + edge.vda_edge_id);
    require(bundle.edge_by_rmf_lane_.emplace(edge.rmf_lane_name, index).second,
            "duplicate RMF lane name " + edge.rmf_lane_name);
    require(bundle.edge_by_waypoint_codes_
                .emplace(std::make_pair(edge.from_waypoint_code,
                                        edge.to_waypoint_code),
                         index)
                .second,
            "duplicate directed edge endpoints");
  }

  require_same(rmf_payload, expected_rmf_graph(manifest, vda),
               "RMF graph content");
  bundle.locations_ = parse_and_validate_ui_map(ui_payload, manifest, vda);
  bundle.ui_map_json_ = ui_payload;
  for (std::size_t index = 0; index < bundle.locations_.size(); ++index) {
    const auto& location = bundle.locations_[index];
    bundle.location_by_code_.emplace(location.code, index);
    if (location.enabled) {
      bundle.enabled_location_by_waypoint_code_.emplace(location.waypoint_code,
                                                        index);
      bundle.nodes_[bundle.node_by_code_.at(location.waypoint_code)]
          .enabled_location_code = location.code;
    }
  }
  validate_gazebo_world(gazebo_payload, manifest);
  return bundle;
}

}  // namespace amr
