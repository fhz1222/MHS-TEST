#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "amr/map_artifact_store.hpp"
#include "amr/map_compiler.hpp"

namespace amr {

class MapAuthoringReviewNotFound : public std::runtime_error {
 public:
  explicit MapAuthoringReviewNotFound(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringReviewNotCompiled : public std::runtime_error {
 public:
  explicit MapAuthoringReviewNotCompiled(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringReviewPreconditionFailed : public std::runtime_error {
 public:
  explicit MapAuthoringReviewPreconditionFailed(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringReviewSourcePreconditionFailed
    : public MapAuthoringReviewPreconditionFailed {
 public:
  explicit MapAuthoringReviewSourcePreconditionFailed(
      const std::string& message)
      : MapAuthoringReviewPreconditionFailed(message) {}
};

class MapAuthoringReviewManifestPreconditionFailed
    : public MapAuthoringReviewPreconditionFailed {
 public:
  explicit MapAuthoringReviewManifestPreconditionFailed(
      const std::string& message)
      : MapAuthoringReviewPreconditionFailed(message) {}
};

class MapAuthoringReviewArtifactIntegrity : public std::runtime_error {
 public:
  explicit MapAuthoringReviewArtifactIntegrity(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringReviewSnapshotDrift : public std::runtime_error {
 public:
  explicit MapAuthoringReviewSnapshotDrift(const std::string& message)
      : std::runtime_error(message) {}
};

enum class MapImpactLevel {
  None,
  Soft,
  Medium,
  Hard,
};

const char* map_impact_level_name(MapImpactLevel level) noexcept;

struct MapAuthoringReviewIdentity {
  std::string map_version_id;
  std::string site_code;
  std::string version;
  std::string name;
  std::string status;
  std::string source_sha256;
  std::string compiler_version;
  std::string manifest_sha256;
};

struct MapAuthoringCandidateReview {
  MapAuthoringReviewIdentity candidate;
  std::string ui_map_json;
};

struct MapImpactCollectionSummary {
  std::size_t before{};
  std::size_t after{};
  std::size_t added{};
  std::size_t removed{};
  std::size_t modified{};
};

struct MapImpactProjectionSummary {
  bool changed{false};
};

struct MapImpactSummary {
  MapImpactCollectionSummary floors;
  MapImpactCollectionSummary waypoints;
  MapImpactCollectionSummary source_lanes;
  MapImpactCollectionSummary directed_lanes;
  MapImpactCollectionSummary locations;
  MapImpactProjectionSummary projection;
};

struct MapImpactChange {
  std::string entity_type;
  std::string entity_id;
  std::string change_type;
  MapImpactLevel level{MapImpactLevel::None};
  std::vector<std::string> fields;
};

struct MapImpactBaseline {
  MapAuthoringReviewIdentity identity;
  std::int64_t generation{};
};

struct MapAuthoringImpactReview {
  std::string policy;
  MapImpactLevel level{MapImpactLevel::None};
  std::string impact_sha256;
  MapAuthoringReviewIdentity candidate;
  std::optional<MapImpactBaseline> baseline;
  std::optional<MapAuthoringReviewIdentity> current_published;
  bool publish_eligible{false};
  MapImpactSummary summary;
  std::vector<MapImpactChange> changes;
  std::size_t total_changes{};
  bool changes_truncated{false};
};

struct MapAuthoringReviewOperations {
  std::function<std::optional<MapVersionMetadata>(const std::string&)>
      find_candidate;
  std::function<std::optional<MapRuntimeState>()> find_active;
  std::function<std::optional<MapVersionMetadata>()>
      find_current_published;
};

class MapAuthoringReviewWorkflow {
 public:
  static constexpr std::size_t kMaxExternalChanges = 256U;

  MapAuthoringReviewWorkflow(std::string configured_site_code,
                             const MapArtifactStore& artifact_store,
                             MapAuthoringReviewOperations operations);

  MapAuthoringCandidateReview candidate(
      const std::string& map_version_id,
      const std::string& expected_source_sha256,
      const std::string& expected_manifest_sha256) const;

  MapAuthoringImpactReview impact(
      const std::string& map_version_id,
      const std::string& expected_source_sha256,
      const std::string& expected_manifest_sha256) const;

 private:
  std::string configured_site_code_;
  const MapArtifactStore& artifact_store_;
  MapAuthoringReviewOperations operations_;
};

}  // namespace amr
