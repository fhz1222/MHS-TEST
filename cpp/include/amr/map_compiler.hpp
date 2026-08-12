#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "amr/sha256.hpp"

namespace amr {

inline constexpr char kMapCompilerVersion[] = "mhs-map-compiler/0.2.0";

enum class MapIssueSeverity {
  Warning,
  Error,
};

struct MapValidationIssue {
  std::string code;
  std::string path;
  MapIssueSeverity severity{MapIssueSeverity::Error};
  std::string message;
};

struct MapSiteSpec {
  std::string code;
  std::string name;
  std::string timezone;
};

struct MapVersionSpec {
  std::string version;
  std::string name;
  std::optional<std::string> base_version;
};

struct MapFloorSpec {
  std::string code;
  std::string name;
  double elevation{};
};

struct MapWaypointSpec {
  std::string code;
  std::string floor_code;
  double x{};
  double y{};
  double yaw{};
  std::string type;
  std::string vda_node_id;
  std::string rmf_waypoint_name;
  std::string properties_json{"{}"};
};

struct MapLaneSpec {
  std::string from_waypoint_code;
  std::string to_waypoint_code;
  std::string direction;
  double length{};
  std::optional<double> speed_limit;
  std::string type;
  std::string vda_edge_id;
  std::string reverse_vda_edge_id;
  std::string rmf_lane_name;
  std::string reverse_rmf_lane_name;
  std::string properties_json{"{}"};
};

struct MapLocationSpec {
  std::string code;
  std::string name;
  std::string type;
  std::string waypoint_code;
  bool enabled{true};
  std::string properties_json{"{}"};
};

struct UnifiedMap {
  std::string schema_version{"mhs.map/v1"};
  MapSiteSpec site;
  MapVersionSpec map_version;
  std::vector<MapFloorSpec> floors;
  std::vector<MapWaypointSpec> waypoints;
  std::vector<MapLaneSpec> lanes;
  std::vector<MapLocationSpec> locations;
};

struct MapValidationResult {
  std::vector<MapValidationIssue> issues;

  bool valid() const;
};

struct MapParseResult {
  std::optional<UnifiedMap> map;
  MapValidationResult validation;
  std::string canonical_source_json;

  bool valid() const;
};

struct MapCompileOptions {
  std::string rmf_building_name;
  std::string rmf_level_name;
  std::string gazebo_world_name;
  double floor_elevation_y_scale{1.0};
};

struct MapArtifactSet {
  std::string rmf_nav_graph_yaml;
  std::string vda5050_mapping_json;
  std::string ui_map_json;
  std::string gazebo_world_sdf;
  std::string manifest_json;
};

struct MapArtifactUris {
  std::string rmf;
  std::string vda5050;
  std::string ui;
  std::string gazebo;
  std::string manifest;
};

struct MapImportResult {
  std::string map_version_id;
  std::string status;
  bool idempotent_replay{false};
};

struct MapVersionMetadata {
  std::string map_version_id;
  std::string site_code;
  std::string version;
  std::string name;
  std::string status;
  std::string source_sha256;
  std::string compiler_version;
  std::string manifest_sha256;
  MapArtifactUris artifacts;
};

struct MapAuthoringVersion {
  std::string map_version_id;
  std::string site_code;
  std::string version;
  std::string name;
  std::string status;
  std::string source_sha256;
  std::string canonical_source;
  std::string compiler_version;
  std::string manifest_sha256;
  std::string created_by;
  std::string created_at;
  bool source_available{false};
};

struct MapBundleIdentity {
  std::string site_code;
  std::string map_version_id;
  std::string version;
  std::string source_sha256;
  std::string compiler_version;
  std::string manifest_sha256;
  MapArtifactUris artifacts;
};

struct MapRuntimeState {
  MapVersionMetadata active;
  std::optional<MapVersionMetadata> previous;
  std::int64_t generation{};
};

struct MapRuntimeActivationResult {
  MapRuntimeState runtime;
  std::string activation_event_id;
  std::string operation;
  bool idempotent_replay{false};
};

struct MapCatalogIdentity {
  std::string map_version_id;
  std::string source_sha256;
  std::string manifest_sha256;
};

struct MapActiveCatalogIdentity : MapCatalogIdentity {
  std::int64_t activation_generation{};
};

struct MapRuntimeObservedIdentity : MapCatalogIdentity {
  std::string site_code;
  std::string version;
  std::string compiler_version;
  std::int64_t activation_generation{};
};

inline constexpr std::int64_t
    kMapRuntimeVerificationDefaultFreshnessMaxAgeSeconds = 300;
inline constexpr std::int64_t
    kMapRuntimeVerificationMinFreshnessMaxAgeSeconds = 30;
inline constexpr std::int64_t
    kMapRuntimeVerificationMaxFreshnessMaxAgeSeconds = 3600;

struct MapMaintenanceWindow {
  std::string window_id;
  std::string site_code;
  std::string status;
  std::string opened_by;
  std::string open_reason;
  std::string change_reference;
  std::string opened_at;
  std::string closed_by;
  std::string close_reason;
  std::string verification_reference;
  std::string runtime_verification_id;
  std::string closed_at;
};

struct MapMaintenanceWindowResult {
  MapMaintenanceWindow window;
  bool idempotent_replay{false};
  bool admission_paused{false};
};

struct MapMaintenanceBlockers {
  std::int64_t non_terminal_orders{};
  std::int64_t pending_outbox{};
  std::int64_t in_flight_outbox{};
  std::int64_t failed_outbox{};
  std::int64_t starting_simulations{};
  std::int64_t running_simulations{};
  std::string observed_at;

  bool clear() const noexcept {
    return non_terminal_orders == 0 && pending_outbox == 0 &&
           in_flight_outbox == 0 && failed_outbox == 0 &&
           starting_simulations == 0 && running_simulations == 0;
  }
};

struct MapActivationEventRecord {
  std::string activation_event_id;
  std::string site_code;
  std::string operation;
  std::string mode;
  std::string target_map_version_id;
  std::string target_map_version;
  std::string previous_map_version_id;
  std::int64_t generation{};
  std::string source_sha256;
  std::string compiler_version;
  std::string manifest_sha256;
  std::string activated_by;
  std::string reason;
  std::string created_at;
};

struct MapActivationCommandRequest {
  std::string window_id;
  std::string operation;
  MapCatalogIdentity target;
  std::optional<MapActiveCatalogIdentity> expected_active;
  std::optional<MapCatalogIdentity> expected_published;
  std::string executed_by;
  std::string reason;
  std::string approval_reference;
  std::string idempotency_key;
  std::string request_sha256;
};

struct MapActivationCommandResult {
  std::string command_id;
  std::string window_id;
  std::string site_code;
  std::string operation;
  MapCatalogIdentity target;
  std::string previous_map_version_id;
  std::string activation_event_id;
  std::int64_t activation_generation{};
  std::string executed_by;
  std::string reason;
  std::string approval_reference;
  std::string executed_at;
  bool idempotent_replay{false};
  bool runtime_changed{false};
};

struct MapRuntimeVerificationRequest {
  std::string window_id;
  std::string activation_command_id;
  MapActiveCatalogIdentity expected_active;
  MapRuntimeObservedIdentity observed;
  std::string map_service_instance_id;
  std::string verified_by;
  std::string reason;
  std::string adapter_evidence_reference;
  std::string idempotency_key;
  std::string request_sha256;
  // Server-owned policy. Public clients never supply this value.
  std::int64_t freshness_max_age_seconds{
      kMapRuntimeVerificationDefaultFreshnessMaxAgeSeconds};
};

struct MapRuntimeVerificationResult {
  std::string verification_id;
  std::string window_id;
  std::string activation_command_id;
  std::string site_code;
  MapActiveCatalogIdentity expected_active;
  MapRuntimeObservedIdentity observed;
  std::string map_service_instance_id;
  std::string verified_by;
  std::string reason;
  std::string adapter_evidence_reference;
  std::string verified_at;
  std::int64_t freshness_max_age_seconds{};
  std::string fresh_until;
  bool fresh{false};
  bool idempotent_replay{false};
};

class MapRuntimeVerificationNotFound : public std::runtime_error {
 public:
  explicit MapRuntimeVerificationNotFound(const std::string& message)
      : std::runtime_error(message) {}
};

class MapRuntimeVerificationExpired : public std::runtime_error {
 public:
  explicit MapRuntimeVerificationExpired(const std::string& message)
      : std::runtime_error(message) {}
};

class MapMaintenanceWindowNotFound : public std::runtime_error {
 public:
  explicit MapMaintenanceWindowNotFound(const std::string& message)
      : std::runtime_error(message) {}
};

class MapMaintenanceWindowConflict : public std::runtime_error {
 public:
  explicit MapMaintenanceWindowConflict(const std::string& message)
      : std::runtime_error(message) {}
};

class MapMaintenanceIdempotencyConflict : public std::runtime_error {
 public:
  explicit MapMaintenanceIdempotencyConflict(const std::string& message)
      : std::runtime_error(message) {}
};

class MapMaintenanceRuntimePreconditionFailed : public std::runtime_error {
 public:
  explicit MapMaintenanceRuntimePreconditionFailed(
      const std::string& message)
      : std::runtime_error(message) {}
};

class MapActivationTargetNotFound : public std::runtime_error {
 public:
  explicit MapActivationTargetNotFound(const std::string& message)
      : std::runtime_error(message) {}
};

class MapActivationCommandConflict : public std::runtime_error {
 public:
  explicit MapActivationCommandConflict(const std::string& message)
      : std::runtime_error(message) {}
};

class MapActivationTargetPreconditionFailed : public std::runtime_error {
 public:
  explicit MapActivationTargetPreconditionFailed(const std::string& message)
      : std::runtime_error(message) {}
};

class MapActivationPublishedPreconditionFailed : public std::runtime_error {
 public:
  explicit MapActivationPublishedPreconditionFailed(const std::string& message)
      : std::runtime_error(message) {}
};

class SqlExecutor;

class PostgresMapRepository {
 public:
  explicit PostgresMapRepository(std::shared_ptr<SqlExecutor> executor);

  MapImportResult import_draft(const UnifiedMap& map,
                               const std::string& canonical_source_json,
                               const std::string& source_sha256,
                               const std::string& created_by);
  MapImportResult mark_validated(const std::string& site_code,
                                 const std::string& version,
                                 const std::string& source_sha256,
                                 const MapArtifactUris& artifacts);
  MapImportResult mark_validated_by_id(
      const std::string& site_code, const std::string& map_version_id,
      const std::string& source_sha256, const MapArtifactUris& artifacts);
  MapImportResult publish(const std::string& site_code,
                          const std::string& version);
  MapImportResult publish_by_id_if_current(
      const MapBundleIdentity& target,
      const std::optional<MapActiveCatalogIdentity>& expected_active,
      const std::optional<MapCatalogIdentity>& expected_published);

  std::optional<MapVersionMetadata> find_version(
      const std::string& site_code, const std::string& version) const;
  std::optional<MapVersionMetadata> find_version_by_id(
      const std::string& site_code,
      const std::string& map_version_id) const;
  std::vector<MapAuthoringVersion> list_authoring_versions(
      const std::string& site_code) const;
  std::optional<MapAuthoringVersion> find_authoring_version(
      const std::string& site_code,
      const std::string& map_version_id) const;
  std::optional<MapVersionMetadata> find_published(
      const std::string& site_code) const;
  std::optional<MapRuntimeState> find_active(
      const std::string& site_code) const;

  std::optional<MapMaintenanceWindow> find_open_maintenance_window(
      const std::string& site_code) const;
  std::vector<MapMaintenanceWindow> list_maintenance_windows(
      const std::string& site_code, std::size_t limit) const;
  MapMaintenanceWindowResult open_maintenance_window(
      const std::string& site_code, const std::string& actor,
      const std::string& reason, const std::string& change_reference,
      const std::string& idempotency_key,
      const std::string& request_sha256);
  MapMaintenanceWindowResult close_maintenance_window(
      const std::string& site_code, const std::string& window_id,
      const std::string& actor, const std::string& reason,
      const std::string& verification_reference,
      const std::optional<std::string>& runtime_verification_id,
      const std::optional<MapActiveCatalogIdentity>& expected_active,
      const std::string& idempotency_key,
      const std::string& request_sha256);
  MapMaintenanceBlockers find_maintenance_blockers(
      const std::string& site_code) const;
  std::vector<MapActivationEventRecord> list_activation_events(
      const std::string& site_code, std::size_t limit) const;

  MapRuntimeActivationResult activate_maintenance_window(
      const MapBundleIdentity& target, const std::string& activated_by,
      const std::string& reason);
  MapRuntimeActivationResult rollback_maintenance_window(
      const MapBundleIdentity& explicit_target,
      const std::string& activated_by, const std::string& reason);
  MapActivationCommandResult execute_activation_command(
      const MapBundleIdentity& target,
      const MapActivationCommandRequest& command);
  std::optional<MapActivationCommandResult> find_activation_command_replay(
      const std::string& site_code, const std::string& idempotency_key,
      const std::string& request_sha256) const;
  std::optional<MapActivationCommandResult> find_current_activation_command(
      const std::string& site_code, const std::string& window_id) const;
  std::optional<MapActivationCommandResult> find_latest_activation_command(
      const std::string& site_code, const std::string& window_id) const;
  std::optional<MapRuntimeVerificationResult>
  find_runtime_verification_replay(
      const std::string& site_code, const std::string& idempotency_key,
      const std::string& request_sha256) const;
  MapRuntimeVerificationResult record_runtime_verification(
      const std::string& site_code,
      const MapRuntimeVerificationRequest& request);
  std::optional<MapRuntimeVerificationResult>
  find_current_runtime_verification(const std::string& site_code) const;
  std::vector<MapRuntimeVerificationResult> list_runtime_verifications(
      const std::string& site_code, std::size_t limit) const;
  std::optional<MapRuntimeVerificationResult>
  find_runtime_verification_by_id(
      const std::string& site_code,
      const std::string& verification_id) const;

 private:
  MapImportResult mark_validated_by_id_impl(
      const std::string& site_code, const std::string& map_version_id,
      const std::string& source_sha256, const MapArtifactUris& artifacts,
      bool allow_legacy_manifest_backfill);
  MapRuntimeActivationResult change_active_map(
      const MapBundleIdentity& target, const std::string& activated_by,
      const std::string& reason, bool rollback,
      const MapActivationCommandRequest* command = nullptr,
      MapActivationCommandResult* command_result = nullptr);

  std::shared_ptr<SqlExecutor> executor_;
};

MapParseResult parse_and_validate_unified_map_json(
    const std::string& payload);

MapValidationResult validate_unified_map(const UnifiedMap& map);

std::string canonical_unified_map_json(const UnifiedMap& map);

std::string map_validation_result_json(const MapValidationResult& result);

MapArtifactSet compile_unified_map(
    const UnifiedMap& map, const MapCompileOptions& options = {});

}  // namespace amr
