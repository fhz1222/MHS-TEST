#include "amr/map_authoring_compile_workflow.hpp"

#include <utility>

#include "amr/runtime_map.hpp"

namespace amr {

namespace {

bool lowercase_sha256(const std::string& value) {
  if (value.size() != 64U) {
    return false;
  }
  for (const char character : value) {
    if (!((character >= '0' && character <= '9') ||
          (character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

void require_bundle_identity(const RuntimeMapBundle& bundle,
                             const MapAuthoringVersion& version,
                             const MapArtifactPublication& publication) {
  if (bundle.site_code != version.site_code ||
      bundle.map_version != version.version ||
      bundle.source_sha256 != version.source_sha256 ||
      bundle.compiler_version != kMapCompilerVersion ||
      bundle.manifest_sha256 != publication.manifest_sha256 ||
      bundle.artifacts.manifest.string() != publication.uris.manifest ||
      bundle.artifacts.rmf_nav_graph.string() != publication.uris.rmf ||
      bundle.artifacts.vda5050_mapping.string() != publication.uris.vda5050 ||
      bundle.artifacts.ui_map.string() != publication.uris.ui ||
      bundle.artifacts.gazebo_world.string() != publication.uris.gazebo) {
    throw MapAuthoringConflict(
        "compiled map bundle identity does not match persisted source");
  }
}

}  // namespace

MapAuthoringCompileWorkflow::MapAuthoringCompileWorkflow(
    std::string configured_site_code, const MapArtifactStore& artifact_store,
    MapAuthoringCompileOperations operations)
    : configured_site_code_(std::move(configured_site_code)),
      artifact_store_(artifact_store),
      operations_(std::move(operations)) {
  if (configured_site_code_.empty()) {
    throw std::invalid_argument(
        "map authoring compile workflow requires a configured Site code");
  }
  if (!operations_.find_version || !operations_.mark_validated) {
    throw std::invalid_argument(
        "map authoring compile workflow requires repository operations");
  }
}

MapAuthoringCompileReceipt MapAuthoringCompileWorkflow::compile(
    const std::string& map_version_id,
    const std::string& expected_source_sha256) const {
  if (map_version_id.empty()) {
    throw std::invalid_argument("map compile requires a map version ID");
  }
  if (!lowercase_sha256(expected_source_sha256)) {
    throw std::invalid_argument(
        "map compile requires a lowercase source SHA-256");
  }

  const auto persisted = operations_.find_version(map_version_id);
  if (!persisted) {
    throw MapAuthoringNotFound("map version not found");
  }
  if (persisted->site_code != configured_site_code_ ||
      persisted->map_version_id != map_version_id) {
    throw std::runtime_error(
        "authoring repository returned a cross-identity map version");
  }
  if (!persisted->source_available || persisted->canonical_source.empty()) {
    throw MapAuthoringSourceUnavailable(
        "exact canonical source is unavailable");
  }
  if (persisted->source_sha256 != expected_source_sha256) {
    throw MapAuthoringPreconditionFailed(
        "persisted map source SHA-256 differs from request precondition");
  }
  if (sha256_hex(persisted->canonical_source) != persisted->source_sha256) {
    throw std::runtime_error(
        "persisted canonical source identity is inconsistent");
  }

  const auto parsed =
      parse_and_validate_unified_map_json(persisted->canonical_source);
  if (!parsed.valid() || !parsed.map) {
    throw MapAuthoringPersistedSourceInvalid(
        "persisted map source is invalid for the current compiler",
        parsed.validation);
  }
  if (parsed.canonical_source_json != persisted->canonical_source ||
      parsed.map->site.code != persisted->site_code ||
      parsed.map->map_version.version != persisted->version ||
      parsed.map->map_version.name != persisted->name ||
      sha256_hex(parsed.canonical_source_json) != persisted->source_sha256) {
    throw MapAuthoringConflict(
        "persisted map source does not match its immutable identity");
  }

  const auto artifacts = compile_unified_map(*parsed.map, MapCompileOptions{});
  MapArtifactPublication publication;
  try {
    publication = artifact_store_.publish(
        persisted->map_version_id, persisted->source_sha256, artifacts);
  } catch (const MapArtifactConflict& error) {
    throw MapAuthoringConflict(error.what());
  }
  const auto bundle = load_runtime_map_bundle(publication.uris.manifest);
  require_bundle_identity(bundle, *persisted, publication);

  const auto transition = operations_.mark_validated(
      persisted->map_version_id, persisted->source_sha256, publication.uris);
  if (transition.map_version_id != persisted->map_version_id ||
      (transition.status != "VALIDATED" &&
       transition.status != "PUBLISHED" && transition.status != "ARCHIVED")) {
    throw std::runtime_error(
        "map validation transition returned an invalid identity or status");
  }
  return {persisted->map_version_id,
          persisted->site_code,
          persisted->version,
          persisted->name,
          transition.status,
          persisted->source_sha256,
          kMapCompilerVersion,
          publication.manifest_sha256,
          transition.idempotent_replay};
}

}  // namespace amr
