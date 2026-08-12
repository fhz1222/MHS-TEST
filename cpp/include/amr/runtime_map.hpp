#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace amr {

struct RuntimeMapArtifactPaths {
  std::filesystem::path manifest;
  std::filesystem::path rmf_nav_graph;
  std::filesystem::path vda5050_mapping;
  std::filesystem::path ui_map;
  std::filesystem::path gazebo_world;
};

struct RuntimeMapProjection {
  std::string mode;
  std::string rmf_building_name;
  std::string rmf_level_name;
  std::string gazebo_world_name;
  double floor_elevation_y_scale{};
};

struct RuntimeMapNode {
  std::string code;
  std::string floor_code;
  std::string map_id;
  std::string vda_node_id;
  std::string rmf_waypoint_name;
  std::string type;
  std::string properties_json{"{}"};
  double source_x{};
  double source_y{};
  double source_theta{};
  double projected_x{};
  double projected_y{};
  double projected_theta{};
  std::optional<std::string> enabled_location_code;
};

struct RuntimeMapEdge {
  std::string vda_edge_id;
  std::string rmf_lane_name;
  std::string from_waypoint_code;
  std::string to_waypoint_code;
  std::string start_node_id;
  std::string end_node_id;
  std::string type;
  std::string properties_json{"{}"};
  double length{};
  std::optional<double> max_speed;
};

struct RuntimeMapLocation {
  std::string code;
  std::string waypoint_code;
  std::string name;
  std::string type;
  std::string properties_json{"{}"};
  bool enabled{};
};

class RuntimeMapBundle {
 public:
  std::string site_code;
  std::string map_version;
  std::string source_sha256;
  std::string compiler_version;
  std::string manifest_sha256;
  RuntimeMapProjection projection;
  RuntimeMapArtifactPaths artifacts;
  std::uint64_t activation_generation{};

  const std::vector<RuntimeMapNode>& nodes() const noexcept;
  const std::vector<RuntimeMapEdge>& edges() const noexcept;
  const std::vector<RuntimeMapLocation>& locations() const noexcept;
  const std::string& ui_map_json() const noexcept;

  const RuntimeMapNode* node_by_waypoint_code(
      const std::string& code) const noexcept;
  const RuntimeMapNode* node_by_rmf_waypoint(
      const std::string& name) const noexcept;
  const RuntimeMapNode* node_by_vda_node_id(
      const std::string& node_id) const noexcept;
  const RuntimeMapNode* node_by_location_code(
      const std::string& location_code) const noexcept;
  const RuntimeMapLocation* location_by_code(
      const std::string& code) const noexcept;
  const RuntimeMapLocation* enabled_location_by_waypoint_code(
      const std::string& waypoint_code) const noexcept;

  const RuntimeMapEdge* edge_by_vda_edge_id(
      const std::string& edge_id) const noexcept;
  const RuntimeMapEdge* edge_by_rmf_lane(
      const std::string& lane_name) const noexcept;
  const RuntimeMapEdge* edge_by_waypoint_codes(
      const std::string& from_code,
      const std::string& to_code) const noexcept;
  const RuntimeMapEdge* edge_by_rmf_waypoints(
      const std::string& from_name,
      const std::string& to_name) const noexcept;

 private:
  friend RuntimeMapBundle load_runtime_map_bundle(
      const std::filesystem::path& manifest_path);

  std::vector<RuntimeMapNode> nodes_;
  std::vector<RuntimeMapEdge> edges_;
  std::vector<RuntimeMapLocation> locations_;
  std::string ui_map_json_;
  std::unordered_map<std::string, std::size_t> node_by_code_;
  std::unordered_map<std::string, std::size_t> node_by_rmf_waypoint_;
  std::unordered_map<std::string, std::size_t> node_by_vda_node_id_;
  std::unordered_map<std::string, std::size_t> location_by_code_;
  std::unordered_map<std::string, std::size_t>
      enabled_location_by_waypoint_code_;
  std::unordered_map<std::string, std::size_t> edge_by_vda_edge_id_;
  std::unordered_map<std::string, std::size_t> edge_by_rmf_lane_;
  std::map<std::pair<std::string, std::string>, std::size_t>
      edge_by_waypoint_codes_;
};

RuntimeMapBundle load_runtime_map_bundle(
    const std::filesystem::path& manifest_path);

}  // namespace amr
