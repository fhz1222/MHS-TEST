#include "amr/map_authoring_publish_workflow.hpp"

#include <utility>

namespace amr {

namespace {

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

bool same_candidate(const MapVersionMetadata& metadata,
                    const MapAuthoringReviewIdentity& reviewed) {
  return metadata.map_version_id == reviewed.map_version_id &&
         metadata.site_code == reviewed.site_code &&
         metadata.version == reviewed.version &&
         metadata.name == reviewed.name &&
         metadata.status == reviewed.status &&
         metadata.source_sha256 == reviewed.source_sha256 &&
         metadata.compiler_version == reviewed.compiler_version &&
         metadata.manifest_sha256 == reviewed.manifest_sha256;
}

MapBundleIdentity bundle_identity(const MapVersionMetadata& metadata) {
  return {metadata.site_code,
          metadata.map_version_id,
          metadata.version,
          metadata.source_sha256,
          metadata.compiler_version,
          metadata.manifest_sha256,
          metadata.artifacts};
}

bool same_catalog_identity(const MapCatalogIdentity& expected,
                           const MapAuthoringReviewIdentity& actual) {
  return expected.map_version_id == actual.map_version_id &&
         expected.source_sha256 == actual.source_sha256 &&
         expected.manifest_sha256 == actual.manifest_sha256;
}

bool same_active_identity(const MapActiveCatalogIdentity& expected,
                          const MapImpactBaseline& actual) {
  return same_catalog_identity(expected, actual.identity) &&
         expected.activation_generation == actual.generation;
}

std::optional<MapImpactBaseline> active_receipt(
    const std::optional<MapRuntimeState>& active) {
  if (!active) {
    return std::nullopt;
  }
  return MapImpactBaseline{review_identity(active->active),
                           active->generation};
}

}  // namespace

MapAuthoringPublishWorkflow::MapAuthoringPublishWorkflow(
    MapAuthoringPublishOperations operations)
    : operations_(std::move(operations)) {
  if (!operations_.find_candidate || !operations_.review_candidate ||
      !operations_.review_impact || !operations_.publish_candidate ||
      !operations_.find_active) {
    throw std::invalid_argument(
        "map authoring publish workflow requires all operations");
  }
}

MapAuthoringPublishReceipt MapAuthoringPublishWorkflow::publish(
    const std::string& map_version_id,
    const std::string& expected_source_sha256,
    const std::string& expected_manifest_sha256,
    const MapAuthoringPublishConfirmation& confirmation) const {
  const auto initial = operations_.find_candidate(map_version_id);
  if (!initial) {
    throw MapAuthoringReviewNotFound("map candidate not found");
  }
  const auto candidate = operations_.review_candidate(
      map_version_id, expected_source_sha256, expected_manifest_sha256);
  const auto persisted = operations_.find_candidate(map_version_id);
  if (!persisted || !same_metadata(*initial, *persisted) ||
      !same_candidate(*persisted, candidate.candidate)) {
    throw MapAuthoringReviewSnapshotDrift(
        "candidate identity changed after strict review");
  }

  if (candidate.candidate.status == "PUBLISHED") {
    const auto replay = operations_.publish_candidate(
        bundle_identity(*persisted), confirmation.expected_active,
        confirmation.expected_published);
    if (!replay.idempotent_replay || replay.status != "PUBLISHED") {
      throw std::runtime_error(
          "exact published replay returned an invalid lifecycle result");
    }
    auto published_identity = candidate.candidate;
    published_identity.status = "PUBLISHED";
    return {std::move(published_identity), confirmation.impact_sha256, true,
            active_receipt(operations_.find_active())};
  }
  if (candidate.candidate.status != "VALIDATED") {
    throw MapAuthoringPublishNotValidated(
        "map candidate must be VALIDATED before catalog publication");
  }

  const auto impact = operations_.review_impact(
      map_version_id, expected_source_sha256, expected_manifest_sha256);
  if (impact.impact_sha256 != confirmation.impact_sha256) {
    throw MapAuthoringImpactStale(
        "confirmed map impact SHA-256 is stale");
  }
  const bool active_matches =
      (!confirmation.expected_active && !impact.baseline) ||
      (confirmation.expected_active && impact.baseline &&
       same_active_identity(*confirmation.expected_active, *impact.baseline));
  if (!active_matches) {
    throw MapAuthoringRuntimePreconditionFailed(
        "confirmed ACTIVE map identity is stale");
  }
  const bool published_matches =
      (!confirmation.expected_published && !impact.current_published) ||
      (confirmation.expected_published && impact.current_published &&
       same_catalog_identity(*confirmation.expected_published,
                             *impact.current_published));
  if (!published_matches) {
    throw MapAuthoringCatalogPreconditionFailed(
        "confirmed PUBLISHED map identity is stale");
  }

  const auto current_candidate = operations_.find_candidate(map_version_id);
  if (!current_candidate ||
      !same_metadata(*persisted, *current_candidate) ||
      !same_candidate(*current_candidate, impact.candidate)) {
    throw MapAuthoringReviewSnapshotDrift(
        "candidate identity changed after impact review");
  }
  const auto published = operations_.publish_candidate(
      bundle_identity(*current_candidate), confirmation.expected_active,
      confirmation.expected_published);
  if (published.map_version_id != map_version_id ||
      published.status != "PUBLISHED" || published.idempotent_replay) {
    throw std::runtime_error(
        "catalog publication returned an invalid lifecycle result");
  }
  auto published_identity = impact.candidate;
  published_identity.status = "PUBLISHED";
  return {std::move(published_identity), impact.impact_sha256, false,
          active_receipt(operations_.find_active())};
}

}  // namespace amr
