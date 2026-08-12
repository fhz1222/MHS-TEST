#include "amr/map_authoring_review_workflow.hpp"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <tuple>
#include <utility>

#include <nlohmann/json.hpp>

#include "amr/runtime_map.hpp"

namespace amr {

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr const char* kImpactPolicy = "mhs.map-impact/v1";

bool lowercase_sha256(const std::string& value) {
  return value.size() == 64U &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           return (character >= '0' && character <= '9') ||
                  (character >= 'a' && character <= 'f');
         });
}

bool canonical_uuid(const std::string& value) {
  if (value.size() != 36U || value[8] != '-' || value[13] != '-' ||
      value[18] != '-' || value[23] != '-') {
    return false;
  }
  for (std::size_t index = 0U; index < value.size(); ++index) {
    if (index == 8U || index == 13U || index == 18U || index == 23U) {
      continue;
    }
    const char character = value[index];
    if (!((character >= '0' && character <= '9') ||
          (character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool compiled_status(const std::string& status) {
  return status == "VALIDATED" || status == "PUBLISHED" ||
         status == "ARCHIVED";
}

bool same_artifacts(const MapArtifactUris& left,
                    const MapArtifactUris& right) {
  return left.manifest == right.manifest && left.rmf == right.rmf &&
         left.vda5050 == right.vda5050 && left.ui == right.ui &&
         left.gazebo == right.gazebo;
}

bool same_metadata(const MapVersionMetadata& left,
                   const MapVersionMetadata& right) {
  return left.map_version_id == right.map_version_id &&
         left.site_code == right.site_code && left.version == right.version &&
         left.name == right.name && left.status == right.status &&
         left.source_sha256 == right.source_sha256 &&
         left.compiler_version == right.compiler_version &&
         left.manifest_sha256 == right.manifest_sha256 &&
         same_artifacts(left.artifacts, right.artifacts);
}

bool same_optional_metadata(
    const std::optional<MapVersionMetadata>& left,
    const std::optional<MapVersionMetadata>& right) {
  if (left.has_value() != right.has_value()) {
    return false;
  }
  return !left || same_metadata(*left, *right);
}

bool same_runtime(const std::optional<MapRuntimeState>& left,
                  const std::optional<MapRuntimeState>& right) {
  if (left.has_value() != right.has_value()) {
    return false;
  }
  return !left || (left->generation == right->generation &&
                   same_metadata(left->active, right->active));
}

MapAuthoringReviewIdentity review_identity(
    const MapVersionMetadata& metadata) {
  return {metadata.map_version_id,
          metadata.site_code,
          metadata.version,
          metadata.name,
          metadata.status,
          metadata.source_sha256,
          metadata.compiler_version,
          metadata.manifest_sha256};
}

Json identity_json(const MapAuthoringReviewIdentity& identity) {
  return Json{{"compilerVersion", identity.compiler_version},
              {"manifestSha256", identity.manifest_sha256},
              {"mapName", identity.name},
              {"mapVersion", identity.version},
              {"mapVersionId", identity.map_version_id},
              {"siteCode", identity.site_code},
              {"sourceSha256", identity.source_sha256},
              {"status", identity.status}};
}

Json projection_json(const RuntimeMapProjection& projection) {
  return Json{{"floorElevationYScale", projection.floor_elevation_y_scale},
              {"gazeboWorldName", projection.gazebo_world_name},
              {"mode", projection.mode},
              {"rmfBuildingName", projection.rmf_building_name},
              {"rmfLevelName", projection.rmf_level_name}};
}

Json impact_projection_json(const RuntimeMapProjection& projection,
                            const MapAuthoringReviewIdentity&) {
  auto value = projection_json(projection);
  // D2 fixes default compile options, whose Gazebo name is derived from the
  // version envelope. Treating it as semantic would make every successor HARD.
  value.erase("gazeboWorldName");
  return value;
}

void require_complete_metadata(const MapVersionMetadata& metadata,
                               const std::string& configured_site_code,
                               const std::optional<std::string>& expected_id,
                               const std::string& role,
                               const bool candidate_role = false) {
  if (metadata.site_code != configured_site_code ||
      (expected_id && metadata.map_version_id != *expected_id)) {
    throw MapAuthoringReviewArtifactIntegrity(
        role + " repository identity is outside the configured Site");
  }
  if (!canonical_uuid(metadata.map_version_id) || metadata.version.empty()) {
    throw MapAuthoringReviewArtifactIntegrity(role +
                                               " metadata is incomplete");
  }
  if (!compiled_status(metadata.status) ||
      metadata.compiler_version.empty() ||
      !lowercase_sha256(metadata.source_sha256) ||
      !lowercase_sha256(metadata.manifest_sha256) ||
      metadata.artifacts.manifest.empty() || metadata.artifacts.rmf.empty() ||
      metadata.artifacts.vda5050.empty() || metadata.artifacts.ui.empty() ||
      metadata.artifacts.gazebo.empty()) {
    if (candidate_role) {
      throw MapAuthoringReviewNotCompiled(
          role + " has no complete compiled identity");
    }
    throw MapAuthoringReviewArtifactIntegrity(
        role + " has no complete compiled identity");
  }
  if (metadata.compiler_version != kMapCompilerVersion) {
    throw MapAuthoringReviewArtifactIntegrity(
        role + " was compiled by an unsupported compiler");
  }
}

void require_preconditions(const MapVersionMetadata& metadata,
                           const std::string& expected_source_sha256,
                           const std::string& expected_manifest_sha256) {
  if (metadata.source_sha256 != expected_source_sha256) {
    throw MapAuthoringReviewSourcePreconditionFailed(
        "candidate source identity differs from the request");
  }
  if (metadata.manifest_sha256 != expected_manifest_sha256) {
    throw MapAuthoringReviewManifestPreconditionFailed(
        "candidate manifest identity differs from the request");
  }
}

RuntimeMapBundle load_verified_bundle(const MapVersionMetadata& metadata,
                                      const MapArtifactStore& store,
                                      const std::string& role,
                                      const bool require_server_owned_path) {
  try {
    auto expected = metadata.artifacts;
    if (require_server_owned_path) {
      const auto expected_directory =
          store.expected_directory(metadata.map_version_id,
                                   metadata.source_sha256);
      expected = map_artifact_uris(expected_directory);
      if (!same_artifacts(metadata.artifacts, expected)) {
        throw std::runtime_error(
            "catalog artifact URIs are not the server-owned exact five URIs");
      }
    }

    auto bundle = load_runtime_map_bundle(metadata.artifacts.manifest);
    if (bundle.site_code != metadata.site_code ||
        bundle.map_version != metadata.version ||
        bundle.source_sha256 != metadata.source_sha256 ||
        bundle.compiler_version != metadata.compiler_version ||
        bundle.manifest_sha256 != metadata.manifest_sha256 ||
        bundle.artifacts.manifest != fs::path(expected.manifest) ||
        bundle.artifacts.rmf_nav_graph != fs::path(expected.rmf) ||
        bundle.artifacts.vda5050_mapping != fs::path(expected.vda5050) ||
        bundle.artifacts.ui_map != fs::path(expected.ui) ||
        bundle.artifacts.gazebo_world != fs::path(expected.gazebo)) {
      throw std::runtime_error(
          "strict bundle identity differs from catalog metadata");
    }
    return bundle;
  } catch (const MapAuthoringReviewArtifactIntegrity&) {
    throw;
  } catch (const std::exception& error) {
    throw MapAuthoringReviewArtifactIntegrity(
        role + " artifact integrity check failed: " + error.what());
  }
}

MapImpactLevel maximum_level(const MapImpactLevel left,
                             const MapImpactLevel right) {
  return static_cast<int>(left) >= static_cast<int>(right) ? left : right;
}

std::vector<std::string> object_fields(const Json& object) {
  std::vector<std::string> fields;
  for (auto iterator = object.begin(); iterator != object.end(); ++iterator) {
    fields.push_back(iterator.key());
  }
  return fields;
}

std::vector<std::string> modified_fields(const Json& before,
                                         const Json& after) {
  std::set<std::string> names;
  for (auto iterator = before.begin(); iterator != before.end(); ++iterator) {
    names.insert(iterator.key());
  }
  for (auto iterator = after.begin(); iterator != after.end(); ++iterator) {
    names.insert(iterator.key());
  }
  std::vector<std::string> changed;
  for (const auto& name : names) {
    const auto before_value = before.find(name);
    const auto after_value = after.find(name);
    if (before_value == before.end() || after_value == after.end() ||
        *before_value != *after_value) {
      changed.push_back(name);
    }
  }
  return changed;
}

bool contains_any(const std::vector<std::string>& values,
                  const std::set<std::string>& expected) {
  return std::any_of(values.begin(), values.end(), [&](const auto& value) {
    return expected.count(value) != 0U;
  });
}

MapImpactLevel modified_level(const std::string& entity_type,
                              const std::vector<std::string>& fields,
                              const Json& before, const Json& after) {
  if (!fields.empty() &&
      std::all_of(fields.begin(), fields.end(), [](const auto& field) {
        return field == "name";
      })) {
    return MapImpactLevel::Soft;
  }
  if (entity_type == "FLOOR") {
    return contains_any(fields, {"code", "elevation"})
               ? MapImpactLevel::Hard
               : MapImpactLevel::Medium;
  }
  if (entity_type == "WAYPOINT") {
    return contains_any(
               fields,
               {"code", "floorCode", "nodeId", "rmfWaypointName"})
               ? MapImpactLevel::Hard
               : MapImpactLevel::Medium;
  }
  if (entity_type == "SOURCE_LANE") {
    if (contains_any(fields,
                     {"direction", "from", "reverseVdaEdgeId", "to",
                      "vdaEdgeId", "rmfLaneName", "reverseRmfLaneName"})) {
      return MapImpactLevel::Hard;
    }
    return MapImpactLevel::Medium;
  }
  if (entity_type == "DIRECTED_LANE") {
    if (contains_any(fields,
                     {"edgeId", "from", "rmfLaneName", "to"})) {
      return MapImpactLevel::Hard;
    }
    return MapImpactLevel::Medium;
  }
  if (entity_type == "LOCATION") {
    if (contains_any(fields, {"code", "waypointCode"}) ||
        (contains_any(fields, {"enabled"}) && before.at("enabled") == true &&
         after.at("enabled") == false)) {
      return MapImpactLevel::Hard;
    }
    return MapImpactLevel::Medium;
  }
  return MapImpactLevel::Hard;
}

std::map<std::string, Json> indexed_entities(const Json& root,
                                             const std::string& collection,
                                             const std::string& id_field) {
  std::map<std::string, Json> result;
  const auto& values = root.at(collection);
  for (const auto& value : values) {
    const auto id = value.at(id_field).get<std::string>();
    if (!result.emplace(id, value).second) {
      throw MapAuthoringReviewArtifactIntegrity(
          "strict UI map contains duplicate " + collection + " identity");
    }
  }
  return result;
}

void compare_collection(const Json& before_root, const Json& after_root,
                        const std::string& collection,
                        const std::string& id_field,
                        const std::string& entity_type,
                        MapImpactCollectionSummary& summary,
                        std::vector<MapImpactChange>& changes,
                        MapImpactLevel& overall) {
  const auto before = indexed_entities(before_root, collection, id_field);
  const auto after = indexed_entities(after_root, collection, id_field);
  summary.before = before.size();
  summary.after = after.size();

  std::set<std::string> ids;
  for (const auto& [id, unused] : before) {
    static_cast<void>(unused);
    ids.insert(id);
  }
  for (const auto& [id, unused] : after) {
    static_cast<void>(unused);
    ids.insert(id);
  }

  for (const auto& id : ids) {
    const auto old_value = before.find(id);
    const auto new_value = after.find(id);
    MapImpactChange change;
    change.entity_type = entity_type;
    change.entity_id = id;
    if (old_value == before.end()) {
      ++summary.added;
      change.change_type = "ADDED";
      change.level = MapImpactLevel::Medium;
      change.fields = object_fields(new_value->second);
    } else if (new_value == after.end()) {
      ++summary.removed;
      change.change_type = "REMOVED";
      change.level = MapImpactLevel::Hard;
      change.fields = object_fields(old_value->second);
    } else if (old_value->second != new_value->second) {
      ++summary.modified;
      change.change_type = "MODIFIED";
      change.fields = modified_fields(old_value->second, new_value->second);
      change.level = modified_level(entity_type, change.fields,
                                    old_value->second, new_value->second);
    } else {
      continue;
    }
    overall = maximum_level(overall, change.level);
    changes.push_back(std::move(change));
  }
}

Json empty_ui_map() {
  return Json{{"directedLanes", Json::array()},
              {"floors", Json::array()},
              {"locations", Json::array()},
              {"sourceLanes", Json::array()},
              {"waypoints", Json::array()}};
}

Json parse_ui_map(const RuntimeMapBundle& bundle) {
  try {
    auto value = Json::parse(bundle.ui_map_json());
    // These identity-envelope fields are deliberately outside semantic impact.
    value.erase("mapVersion");
    value.erase("source");
    value.erase("sourceSha256");
    value.erase("mapId");
    return value;
  } catch (const std::exception& error) {
    throw MapAuthoringReviewArtifactIntegrity(
        std::string("strict UI map cannot be reviewed: ") + error.what());
  }
}

void compare_projection(
    const std::optional<RuntimeMapProjection>& before,
    const std::optional<MapAuthoringReviewIdentity>& before_identity,
    const RuntimeMapProjection& after,
    const MapAuthoringReviewIdentity& after_identity,
    MapImpactSummary& summary, std::vector<MapImpactChange>& changes,
    MapImpactLevel& overall) {
  if (before.has_value() != before_identity.has_value()) {
    throw std::logic_error("projection baseline identity is inconsistent");
  }
  const auto after_json = impact_projection_json(after, after_identity);
  const auto before_json = before
                               ? impact_projection_json(*before,
                                                        *before_identity)
                               : Json(nullptr);
  if (before_json == after_json) {
    return;
  }
  summary.projection.changed = true;
  MapImpactChange change;
  change.entity_type = "PROJECTION";
  change.entity_id = "projection";
  change.change_type = before ? "MODIFIED" : "ADDED";
  change.level = before ? MapImpactLevel::Hard : MapImpactLevel::Medium;
  change.fields = before ? modified_fields(before_json, after_json)
                         : object_fields(after_json);
  overall = maximum_level(overall, change.level);
  changes.push_back(std::move(change));
}

bool change_less(const MapImpactChange& left, const MapImpactChange& right) {
  return std::tie(left.entity_type, left.entity_id, left.change_type,
                  left.fields) <
         std::tie(right.entity_type, right.entity_id, right.change_type,
                  right.fields);
}

Json change_json(const MapImpactChange& change) {
  return Json{{"changeType", change.change_type},
              {"entityId", change.entity_id},
              {"entityType", change.entity_type},
              {"fields", change.fields},
              {"level", map_impact_level_name(change.level)}};
}

Json collection_summary_json(const MapImpactCollectionSummary& summary) {
  return Json{{"added", summary.added},
              {"after", summary.after},
              {"before", summary.before},
              {"modified", summary.modified},
              {"removed", summary.removed}};
}

Json summary_json(const MapImpactSummary& summary) {
  return Json{{"directedLanes",
               collection_summary_json(summary.directed_lanes)},
              {"floors", collection_summary_json(summary.floors)},
              {"locations", collection_summary_json(summary.locations)},
              {"projection", Json{{"changed", summary.projection.changed}}},
              {"sourceLanes", collection_summary_json(summary.source_lanes)},
              {"waypoints", collection_summary_json(summary.waypoints)}};
}

std::string review_sha256(
    const MapAuthoringReviewIdentity& candidate,
    const std::optional<MapImpactBaseline>& baseline,
    const std::optional<MapAuthoringReviewIdentity>& current_published,
    const bool publish_eligible, const MapImpactLevel level,
    const MapImpactSummary& summary,
    const std::vector<MapImpactChange>& full_changes) {
  Json changes = Json::array();
  for (const auto& change : full_changes) {
    changes.push_back(change_json(change));
  }
  Json baseline_json = nullptr;
  if (baseline) {
    baseline_json = Json{{"activationGeneration", baseline->generation},
                         {"identity", identity_json(baseline->identity)}};
  }
  const Json published_json = current_published
                                  ? identity_json(*current_published)
                                  : Json(nullptr);
  const Json canonical_review{
      {"baseline", std::move(baseline_json)},
      {"candidate", identity_json(candidate)},
      {"changes", std::move(changes)},
      {"currentPublished", published_json},
      {"level", map_impact_level_name(level)},
      {"policy", kImpactPolicy},
      {"publishEligible", publish_eligible},
      {"summary", summary_json(summary)},
      {"totalChanges", full_changes.size()},
  };
  return sha256_hex(canonical_review.dump());
}

}  // namespace

const char* map_impact_level_name(const MapImpactLevel level) noexcept {
  switch (level) {
    case MapImpactLevel::None:
      return "NONE";
    case MapImpactLevel::Soft:
      return "SOFT";
    case MapImpactLevel::Medium:
      return "MEDIUM";
    case MapImpactLevel::Hard:
      return "HARD";
  }
  return "HARD";
}

MapAuthoringReviewWorkflow::MapAuthoringReviewWorkflow(
    std::string configured_site_code, const MapArtifactStore& artifact_store,
    MapAuthoringReviewOperations operations)
    : configured_site_code_(std::move(configured_site_code)),
      artifact_store_(artifact_store),
      operations_(std::move(operations)) {
  if (configured_site_code_.empty()) {
    throw std::invalid_argument(
        "map authoring review requires a configured Site code");
  }
  if (!operations_.find_candidate || !operations_.find_active ||
      !operations_.find_current_published) {
    throw std::invalid_argument(
        "map authoring review requires complete snapshot operations");
  }
}

MapAuthoringCandidateReview MapAuthoringReviewWorkflow::candidate(
    const std::string& map_version_id,
    const std::string& expected_source_sha256,
    const std::string& expected_manifest_sha256) const {
  if (!canonical_uuid(map_version_id) ||
      !lowercase_sha256(expected_source_sha256) ||
      !lowercase_sha256(expected_manifest_sha256)) {
    throw std::invalid_argument(
        "candidate review requires a canonical UUID and lowercase SHA-256 preconditions");
  }
  const auto first = operations_.find_candidate(map_version_id);
  if (!first) {
    throw MapAuthoringReviewNotFound("map candidate not found");
  }
  if (!compiled_status(first->status)) {
    throw MapAuthoringReviewNotCompiled(
        "map candidate has not completed compilation");
  }
  require_complete_metadata(*first, configured_site_code_, map_version_id,
                            "candidate", true);
  require_preconditions(*first, expected_source_sha256,
                        expected_manifest_sha256);
  const auto bundle = load_verified_bundle(*first, artifact_store_,
                                           "candidate", true);

  const auto second = operations_.find_candidate(map_version_id);
  if (!second || !same_metadata(*first, *second)) {
    throw MapAuthoringReviewSnapshotDrift(
        "candidate identity changed while its bundle was being reviewed");
  }
  return {review_identity(*first), bundle.ui_map_json()};
}

MapAuthoringImpactReview MapAuthoringReviewWorkflow::impact(
    const std::string& map_version_id,
    const std::string& expected_source_sha256,
    const std::string& expected_manifest_sha256) const {
  if (!canonical_uuid(map_version_id) ||
      !lowercase_sha256(expected_source_sha256) ||
      !lowercase_sha256(expected_manifest_sha256)) {
    throw std::invalid_argument(
        "map impact requires a canonical UUID and lowercase SHA-256 preconditions");
  }

  const auto first_candidate = operations_.find_candidate(map_version_id);
  if (!first_candidate) {
    throw MapAuthoringReviewNotFound("map candidate not found");
  }
  if (!compiled_status(first_candidate->status)) {
    throw MapAuthoringReviewNotCompiled(
        "map candidate has not completed compilation");
  }
  require_complete_metadata(*first_candidate, configured_site_code_,
                            map_version_id, "candidate", true);
  require_preconditions(*first_candidate, expected_source_sha256,
                        expected_manifest_sha256);

  const auto first_active = operations_.find_active();
  const auto first_published = operations_.find_current_published();
  if (first_active) {
    if (first_active->generation <= 0) {
      throw MapAuthoringReviewArtifactIntegrity(
          "active map generation is invalid");
    }
    require_complete_metadata(first_active->active, configured_site_code_,
                              std::nullopt, "active baseline");
    if (first_active->active.status != "PUBLISHED" &&
        first_active->active.status != "ARCHIVED") {
      throw MapAuthoringReviewArtifactIntegrity(
          "active baseline has an invalid catalog status");
    }
  }
  if (first_published) {
    require_complete_metadata(*first_published, configured_site_code_,
                              std::nullopt, "current published map");
    if (first_published->status != "PUBLISHED") {
      throw MapAuthoringReviewArtifactIntegrity(
          "current published identity is not PUBLISHED");
    }
  }
  if (first_candidate->status == "PUBLISHED" &&
      (!first_published ||
       !same_metadata(*first_candidate, *first_published))) {
    throw MapAuthoringReviewArtifactIntegrity(
        "candidate PUBLISHED identity differs from the current catalog");
  }

  const auto candidate_bundle =
      load_verified_bundle(*first_candidate, artifact_store_, "candidate",
                           true);
  std::optional<RuntimeMapBundle> active_bundle;
  if (first_active) {
    active_bundle = load_verified_bundle(first_active->active, artifact_store_,
                                         "active baseline", false);
  }
  if (first_published &&
      (!first_active ||
       !same_metadata(*first_published, first_active->active)) &&
      !same_metadata(*first_published, *first_candidate)) {
    static_cast<void>(load_verified_bundle(*first_published, artifact_store_,
                                           "current published map", false));
  }

  const Json candidate_ui = parse_ui_map(candidate_bundle);
  const Json baseline_ui =
      active_bundle ? parse_ui_map(*active_bundle) : empty_ui_map();
  MapAuthoringImpactReview result;
  result.policy = kImpactPolicy;
  result.candidate = review_identity(*first_candidate);
  if (first_active) {
    result.baseline = MapImpactBaseline{review_identity(first_active->active),
                                        first_active->generation};
  }
  if (first_published) {
    result.current_published = review_identity(*first_published);
  }
  result.publish_eligible = first_candidate->status == "VALIDATED";

  std::vector<MapImpactChange> full_changes;
  compare_collection(baseline_ui, candidate_ui, "floors", "code", "FLOOR",
                     result.summary.floors, full_changes, result.level);
  compare_collection(baseline_ui, candidate_ui, "waypoints", "code",
                     "WAYPOINT", result.summary.waypoints, full_changes,
                     result.level);
  compare_collection(baseline_ui, candidate_ui, "sourceLanes", "vdaEdgeId",
                     "SOURCE_LANE", result.summary.source_lanes, full_changes,
                     result.level);
  compare_collection(baseline_ui, candidate_ui, "directedLanes", "edgeId",
                     "DIRECTED_LANE", result.summary.directed_lanes,
                     full_changes, result.level);
  compare_collection(baseline_ui, candidate_ui, "locations", "code",
                     "LOCATION", result.summary.locations, full_changes,
                     result.level);
  compare_projection(active_bundle
                         ? std::optional<RuntimeMapProjection>{
                               active_bundle->projection}
                         : std::nullopt,
                     result.baseline
                         ? std::optional<MapAuthoringReviewIdentity>{
                               result.baseline->identity}
                         : std::nullopt,
                     candidate_bundle.projection, result.candidate,
                     result.summary, full_changes, result.level);
  std::sort(full_changes.begin(), full_changes.end(), change_less);
  result.total_changes = full_changes.size();
  result.changes_truncated =
      full_changes.size() > MapAuthoringReviewWorkflow::kMaxExternalChanges;
  result.changes.assign(
      full_changes.begin(),
      full_changes.begin() +
          static_cast<std::vector<MapImpactChange>::difference_type>(
              std::min(full_changes.size(),
                       MapAuthoringReviewWorkflow::kMaxExternalChanges)));
  result.impact_sha256 = review_sha256(
      result.candidate, result.baseline, result.current_published,
      result.publish_eligible, result.level, result.summary, full_changes);

  const auto second_candidate = operations_.find_candidate(map_version_id);
  const auto second_active = operations_.find_active();
  const auto second_published = operations_.find_current_published();
  if (!second_candidate ||
      !same_metadata(*first_candidate, *second_candidate) ||
      !same_runtime(first_active, second_active) ||
      !same_optional_metadata(first_published, second_published)) {
    throw MapAuthoringReviewSnapshotDrift(
        "map catalog or active generation changed during impact review");
  }
  return result;
}

}  // namespace amr
