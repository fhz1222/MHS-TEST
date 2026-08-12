#pragma once

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

#include "amr/map_authoring_review_workflow.hpp"

namespace amr {

struct MapAuthoringPublishConfirmation {
  std::string impact_sha256;
  std::optional<MapActiveCatalogIdentity> expected_active;
  std::optional<MapCatalogIdentity> expected_published;
};

struct MapAuthoringPublishReceipt {
  MapAuthoringReviewIdentity candidate;
  std::string impact_sha256;
  bool idempotent_replay{false};
  std::optional<MapImpactBaseline> active;
};

class MapAuthoringPublishNotValidated : public std::runtime_error {
 public:
  explicit MapAuthoringPublishNotValidated(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringImpactStale : public std::runtime_error {
 public:
  explicit MapAuthoringImpactStale(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringRuntimePreconditionFailed : public std::runtime_error {
 public:
  explicit MapAuthoringRuntimePreconditionFailed(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringCatalogPreconditionFailed : public std::runtime_error {
 public:
  explicit MapAuthoringCatalogPreconditionFailed(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringPublicationConflict : public std::runtime_error {
 public:
  explicit MapAuthoringPublicationConflict(const std::string& message)
      : std::runtime_error(message) {}
};

struct MapAuthoringPublishOperations {
  std::function<std::optional<MapVersionMetadata>(const std::string&)>
      find_candidate;
  std::function<MapAuthoringCandidateReview(
      const std::string&, const std::string&, const std::string&)>
      review_candidate;
  std::function<MapAuthoringImpactReview(
      const std::string&, const std::string&, const std::string&)>
      review_impact;
  std::function<MapImportResult(
      const MapBundleIdentity&,
      const std::optional<MapActiveCatalogIdentity>&,
      const std::optional<MapCatalogIdentity>&)>
      publish_candidate;
  std::function<std::optional<MapRuntimeState>()> find_active;
};

class MapAuthoringPublishWorkflow {
 public:
  explicit MapAuthoringPublishWorkflow(MapAuthoringPublishOperations operations);

  MapAuthoringPublishReceipt publish(
      const std::string& map_version_id,
      const std::string& expected_source_sha256,
      const std::string& expected_manifest_sha256,
      const MapAuthoringPublishConfirmation& confirmation) const;

 private:
  MapAuthoringPublishOperations operations_;
};

}  // namespace amr
