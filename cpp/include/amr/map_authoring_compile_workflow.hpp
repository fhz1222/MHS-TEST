#pragma once

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "amr/map_artifact_store.hpp"
#include "amr/map_compiler.hpp"

namespace amr {

class MapAuthoringConflict : public std::runtime_error {
 public:
  explicit MapAuthoringConflict(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringNotFound : public std::runtime_error {
 public:
  explicit MapAuthoringNotFound(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringSourceUnavailable : public std::runtime_error {
 public:
  explicit MapAuthoringSourceUnavailable(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringPreconditionFailed : public std::runtime_error {
 public:
  explicit MapAuthoringPreconditionFailed(const std::string& message)
      : std::runtime_error(message) {}
};

class MapAuthoringPersistedSourceInvalid : public std::runtime_error {
 public:
  MapAuthoringPersistedSourceInvalid(const std::string& message,
                                     MapValidationResult validation)
      : std::runtime_error(message), validation_(std::move(validation)) {}

  const MapValidationResult& validation() const noexcept {
    return validation_;
  }

 private:
  MapValidationResult validation_;
};

struct MapAuthoringCompileReceipt {
  std::string map_version_id;
  std::string site_code;
  std::string version;
  std::string name;
  std::string status;
  std::string source_sha256;
  std::string compiler_version;
  std::string manifest_sha256;
  bool idempotent_replay{false};
};

struct MapAuthoringCompileOperations {
  std::function<std::optional<MapAuthoringVersion>(const std::string&)>
      find_version;
  std::function<MapImportResult(const std::string&, const std::string&,
                                const MapArtifactUris&)>
      mark_validated;
};

class MapAuthoringCompileWorkflow {
 public:
  MapAuthoringCompileWorkflow(std::string configured_site_code,
                              const MapArtifactStore& artifact_store,
                              MapAuthoringCompileOperations operations);

  MapAuthoringCompileReceipt compile(
      const std::string& map_version_id,
      const std::string& expected_source_sha256) const;

 private:
  std::string configured_site_code_;
  const MapArtifactStore& artifact_store_;
  MapAuthoringCompileOperations operations_;
};

}  // namespace amr
