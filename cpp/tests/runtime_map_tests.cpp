#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "amr/map_compiler.hpp"
#include "amr/runtime_map.hpp"
#include "amr/sha256.hpp"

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
  throw std::runtime_error("runtime bundle accepted " + reason);
}

std::string read_file(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("cannot read " + path.string());
  }
  std::ostringstream output;
  output << input.rdbuf();
  return output.str();
}

void write_file(const fs::path& path, const std::string& payload) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    throw std::runtime_error("cannot write " + path.string());
  }
  output.write(payload.data(), static_cast<std::streamsize>(payload.size()));
  if (!output) {
    throw std::runtime_error("cannot write " + path.string());
  }
}

class TemporaryDirectory {
 public:
  TemporaryDirectory() {
    static std::uint64_t sequence = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = fs::temp_directory_path() /
            ("amr-runtime-map-tests-" + std::to_string(stamp) + "-" +
             std::to_string(++sequence));
    fs::create_directories(path_);
  }

  TemporaryDirectory(const TemporaryDirectory&) = delete;
  TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

  ~TemporaryDirectory() {
    std::error_code ignored;
    fs::remove_all(path_, ignored);
  }

  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

fs::path source_root() {
  return fs::path(__FILE__).parent_path().parent_path().parent_path();
}

amr::UnifiedMap sample_map() {
  const auto parsed = amr::parse_and_validate_unified_map_json(
      read_file(source_root() / "examples/maps/mvp-simple-map.json"));
  expect(parsed.valid() && parsed.map,
         "checked-in map must parse for runtime tests");
  return *parsed.map;
}

amr::MapCompileOptions compile_options() {
  amr::MapCompileOptions options;
  options.rmf_building_name = "mhs_demo";
  options.rmf_level_name = "mvp_simple";
  options.gazebo_world_name = "mvp_simple";
  return options;
}

amr::MapArtifactSet runtime_artifacts(amr::UnifiedMap map = sample_map()) {
  return amr::compile_unified_map(map, compile_options());
}

void write_bundle(const fs::path& directory,
                  const amr::MapArtifactSet& artifacts) {
  write_file(directory / "manifest.json", artifacts.manifest_json);
  write_file(directory / "rmf-nav-graph.yaml",
             artifacts.rmf_nav_graph_yaml);
  write_file(directory / "vda5050-map.json",
             artifacts.vda5050_mapping_json);
  write_file(directory / "ui-map.json", artifacts.ui_map_json);
  write_file(directory / "gazebo-world.sdf", artifacts.gazebo_world_sdf);
}

void update_artifact_sha(const fs::path& directory,
                         const std::string& role,
                         const std::string& payload) {
  auto manifest = Json::parse(read_file(directory / "manifest.json"));
  bool found = false;
  for (auto& artifact : manifest.at("artifacts")) {
    if (artifact.at("role") == role) {
      artifact["sha256"] = amr::sha256_hex(payload);
      found = true;
    }
  }
  expect(found, "test manifest is missing artifact role " + role);
  write_file(directory / "manifest.json", manifest.dump(2) + "\n");
}

template <typename Mutation>
void mutate_json_artifact(const fs::path& directory,
                          const std::string& filename,
                          const std::string& role, Mutation mutation) {
  auto value = Json::parse(read_file(directory / filename));
  mutation(value);
  const auto payload = value.dump(2) + "\n";
  write_file(directory / filename, payload);
  update_artifact_sha(directory, role, payload);
}

amr::UnifiedMap nonconventional_map() {
  auto map = sample_map();
  for (auto& waypoint : map.waypoints) {
    if (waypoint.code == "PICK-01") {
      waypoint.vda_node_id = "node_alpha_77";
      waypoint.rmf_waypoint_name = "rmf_alpha_pick";
    }
  }
  for (auto& location : map.locations) {
    if (location.waypoint_code == "PICK-01") {
      location.code = "BUSINESS-PICKUP-A";
    }
  }
  for (std::size_t index = 0; index < map.lanes.size(); ++index) {
    auto& lane = map.lanes[index];
    lane.vda_edge_id = "edge_forward_" + std::to_string(index);
    lane.rmf_lane_name = "rmf_lane_forward_" + std::to_string(index);
    if (lane.direction == "TWO_WAY") {
      lane.reverse_vda_edge_id = "edge_reverse_" + std::to_string(index);
      lane.reverse_rmf_lane_name =
          "rmf_lane_reverse_" + std::to_string(index);
    }
  }
  expect(amr::validate_unified_map(map).valid(),
         "nonconventional runtime fixture must be valid");
  return map;
}

void test_loads_and_resolves_nonconventional_identity() {
  TemporaryDirectory directory;
  const auto artifacts = runtime_artifacts(nonconventional_map());
  write_bundle(directory.path(), artifacts);

  auto bundle =
      amr::load_runtime_map_bundle(directory.path() / "manifest.json");
  expect(bundle.site_code == "SITE_DEMO", "site identity was not loaded");
  expect(bundle.map_version == "0.1.0", "map version was not loaded");
  expect(bundle.compiler_version == "mhs-map-compiler/0.2.0",
         "compiler identity was not loaded");
  expect(bundle.manifest_sha256 == amr::sha256_hex(artifacts.manifest_json),
         "manifest hash was not calculated from raw bytes");
  expect(bundle.nodes().size() == 6 && bundle.edges().size() == 10 &&
             bundle.locations().size() == 3,
         "runtime bundle counts are wrong");

  const auto* pickup = bundle.node_by_location_code("BUSINESS-PICKUP-A");
  expect(pickup != nullptr, "business location lookup failed");
  expect(pickup->code == "PICK-01" &&
             pickup->rmf_waypoint_name == "rmf_alpha_pick" &&
             pickup->vda_node_id == "node_alpha_77",
         "business/RMF/VDA identity was inferred instead of mapped");
  expect(bundle.node_by_rmf_waypoint("rmf_alpha_pick") == pickup,
         "RMF reverse lookup failed");
  expect(bundle.node_by_vda_node_id("node_alpha_77") == pickup,
         "VDA reverse lookup failed");
  expect(pickup->enabled_location_code == "BUSINESS-PICKUP-A",
         "enabled location reverse mapping failed");

  const auto* parking = bundle.node_by_waypoint_code("PARK-01");
  expect(parking != nullptr, "parking node is missing");
  const auto* edge = bundle.edge_by_rmf_waypoints(
      parking->rmf_waypoint_name, pickup->rmf_waypoint_name);
  expect(edge != nullptr && edge->vda_edge_id.rfind("edge_", 0) == 0 &&
             edge->rmf_lane_name.rfind("rmf_lane_", 0) == 0,
         "directed RMF edge lookup failed");
  expect(bundle.edge_by_vda_edge_id(edge->vda_edge_id) == edge,
         "VDA edge reverse lookup failed");
}

void test_rejects_checksum_and_manifest_schema_tampering() {
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    write_file(directory.path() / "vda5050-map.json",
               read_file(directory.path() / "vda5050-map.json") + " ");
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "an artifact checksum mismatch");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    fs::resize_file(directory.path() / "vda5050-map.json",
                    64U * 1024U * 1024U + 1U);
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "an artifact larger than 64 MiB");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    auto manifest = read_file(directory.path() / "manifest.json");
    const std::string marker =
        "\"schemaVersion\": \"mhs.map-artifacts/v1\",";
    const auto offset = manifest.find(marker);
    expect(offset != std::string::npos, "manifest marker is missing");
    manifest.insert(offset + marker.size(),
                    "\n  \"schemaVersion\": \"mhs.map-artifacts/v1\",");
    write_file(directory.path() / "manifest.json", manifest);
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "a duplicate manifest key");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    auto manifest = Json::parse(read_file(directory.path() / "manifest.json"));
    manifest["unexpected"] = true;
    write_file(directory.path() / "manifest.json", manifest.dump(2) + "\n");
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "an unknown manifest field");
  }
}

void test_rejects_unsafe_or_nonexclusive_directory() {
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    auto manifest = Json::parse(read_file(directory.path() / "manifest.json"));
    manifest.at("artifacts").at(0)["path"] = "../rmf-nav-graph.yaml";
    write_file(directory.path() / "manifest.json", manifest.dump(2) + "\n");
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "an artifact traversal path");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    fs::remove(directory.path() / "rmf-nav-graph.yaml");
    fs::create_symlink("vda5050-map.json",
                       directory.path() / "rmf-nav-graph.yaml");
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "an artifact symlink");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    write_file(directory.path() / "extra.txt", "not part of the bundle\n");
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "an extra file");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    fs::create_directory(directory.path() / "extra-directory");
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "an extra directory");
  }
}

void test_rejects_vda_shape_identity_and_counts() {
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    mutate_json_artifact(directory.path(), "vda5050-map.json",
                         "VDA5050_MAPPING",
                         [](Json& vda) { vda["unexpected"] = true; });
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "an unknown VDA field");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    mutate_json_artifact(directory.path(), "vda5050-map.json",
                         "VDA5050_MAPPING", [](Json& vda) {
                           vda["siteCode"] = "OTHER_SITE";
                         });
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "a VDA identity mismatch");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    auto manifest = Json::parse(read_file(directory.path() / "manifest.json"));
    manifest.at("counts")["locations"] =
        manifest.at("counts").at("locations").get<std::size_t>() + 1;
    write_file(directory.path() / "manifest.json", manifest.dump(2) + "\n");
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "a manifest count mismatch");
  }
}

void test_rejects_ambiguous_runtime_mappings() {
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    mutate_json_artifact(directory.path(), "vda5050-map.json",
                         "VDA5050_MAPPING", [](Json& vda) {
                           auto duplicate = vda.at("edges").at(0);
                           duplicate["edgeId"] = "parallel_edge";
                           duplicate["rmfLaneName"] = "parallel_rmf_lane";
                           vda.at("edges").push_back(std::move(duplicate));
                         });
    auto manifest = Json::parse(read_file(directory.path() / "manifest.json"));
    manifest.at("counts")["directedLanes"] =
        manifest.at("counts").at("directedLanes").get<std::size_t>() + 1;
    write_file(directory.path() / "manifest.json", manifest.dump(2) + "\n");
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "parallel directed edges");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    mutate_json_artifact(directory.path(), "vda5050-map.json",
                         "VDA5050_MAPPING", [](Json& vda) {
                           auto& first = vda.at("locations").at(0);
                           auto& second = vda.at("locations").at(1);
                           second["waypointCode"] = first.at("waypointCode");
                           second["rmfWaypointName"] =
                               first.at("rmfWaypointName");
                           second["vdaNodeId"] = first.at("vdaNodeId");
                           second["enabled"] = true;
                         });
    expect_rejected(
        [&] { amr::load_runtime_map_bundle(directory.path() / "manifest.json"); },
        "multiple enabled locations on one waypoint");
  }
}

void test_rejects_cross_artifact_location_drift() {
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    mutate_json_artifact(directory.path(), "ui-map.json", "UI_MAP",
                         [](Json& ui) {
                           ui.at("locations").at(0)["name"] =
                               "drifted location name";
                         });
    expect_rejected(
        [&] {
          amr::load_runtime_map_bundle(directory.path() / "manifest.json");
        },
        "UI/VDA location drift");
  }
  {
    TemporaryDirectory directory;
    write_bundle(directory.path(), runtime_artifacts());
    mutate_json_artifact(directory.path(), "ui-map.json", "UI_MAP",
                         [](Json& ui) {
                           ui.at("waypoints").at(0)["properties"]["drift"] =
                               true;
                         });
    expect_rejected(
        [&] {
          amr::load_runtime_map_bundle(directory.path() / "manifest.json");
        },
        "UI/VDA waypoint property drift");
  }
}

}  // namespace

int main() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"nonconventional identity lookup",
       test_loads_and_resolves_nonconventional_identity},
      {"checksum and manifest schema",
       test_rejects_checksum_and_manifest_schema_tampering},
      {"safe exclusive directory",
       test_rejects_unsafe_or_nonexclusive_directory},
      {"VDA shape identity and counts",
       test_rejects_vda_shape_identity_and_counts},
      {"unambiguous mappings", test_rejects_ambiguous_runtime_mappings},
      {"cross-artifact locations", test_rejects_cross_artifact_location_drift},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok runtime_map_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "runtime map test failed: " << error.what() << '\n';
    return 1;
  }
  std::cout << tests.size() << " runtime map tests passed\n";
  return 0;
}
