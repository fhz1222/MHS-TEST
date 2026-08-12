#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>

#include "amr/map_compiler.hpp"

namespace amr {

class MapArtifactConflict : public std::runtime_error {
 public:
  explicit MapArtifactConflict(const std::string& message)
      : std::runtime_error(message) {}
};

struct MapArtifactPublication {
  std::filesystem::path directory;
  MapArtifactUris uris;
  std::string manifest_sha256;
  bool idempotent_replay{false};
};

bool map_artifact_directory_matches(
    const std::filesystem::path& output_directory,
    const MapArtifactSet& artifacts);

bool write_map_artifacts_atomically(
    const std::filesystem::path& output_directory,
    const MapArtifactSet& artifacts);

MapArtifactUris map_artifact_uris(
    const std::filesystem::path& output_directory);

class MapArtifactStore {
 public:
  explicit MapArtifactStore(std::filesystem::path absolute_root);

  MapArtifactPublication publish(const std::string& map_version_id,
                                 const std::string& source_sha256,
                                 const MapArtifactSet& artifacts) const;

  std::filesystem::path expected_directory(
      const std::string& map_version_id,
      const std::string& source_sha256) const;

  const std::filesystem::path& root() const noexcept;

 private:
  std::filesystem::path root_;
};

}  // namespace amr
