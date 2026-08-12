#include "amr/map_compiler.hpp"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

#include "amr/postgres_repository.hpp"

namespace amr {

namespace {

std::shared_ptr<SqlExecutor> require_executor(
    std::shared_ptr<SqlExecutor> executor) {
  if (!executor) {
    throw std::invalid_argument(
        "PostgresMapRepository requires a SqlExecutor");
  }
  return executor;
}

std::string map_identity(const std::string& site_code,
                         const std::string& version) {
  return site_code + "/" + version;
}

std::string double_text(const double value) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::setprecision(std::numeric_limits<double>::max_digits10)
      << value;
  return out.str();
}

std::string optional_double_text(const std::optional<double>& value) {
  return value ? double_text(*value) : "";
}

std::string bool_text(const bool value) {
  return value ? "true" : "false";
}

double database_elevation(const double value) {
  constexpr long double kScale = 10000.0L;
  return static_cast<double>(
      std::round(static_cast<long double>(value) * kScale) / kScale);
}

bool is_lowercase_sha256(const std::string& value) {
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

std::string file_sha256(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("cannot read map artifact manifest: " + path);
  }
  std::ostringstream content;
  content << input.rdbuf();
  if (!input.eof() && input.fail()) {
    throw std::runtime_error("cannot read map artifact manifest: " + path);
  }
  return sha256_hex(content.str());
}

std::int64_t parse_generation(const std::string& value,
                              const std::string& context) {
  try {
    std::size_t consumed = 0;
    const auto parsed = std::stoll(value, &consumed);
    if (consumed != value.size() || parsed <= 0) {
      throw std::runtime_error("invalid generation");
    }
    return parsed;
  } catch (const std::exception&) {
    throw std::runtime_error("invalid map runtime generation in database: " +
                             context);
  }
}

std::int64_t parse_non_negative_count(const std::string& value,
                                      const std::string& context) {
  try {
    std::size_t consumed = 0;
    const auto parsed = std::stoll(value, &consumed);
    if (consumed != value.size() || parsed < 0) {
      throw std::runtime_error("invalid count");
    }
    return parsed;
  } catch (const std::exception&) {
    throw std::runtime_error(
        "invalid map maintenance count in database: " + context);
  }
}

std::int64_t parse_runtime_verification_freshness_max_age(
    const std::string& value, const std::string& context) {
  try {
    std::size_t consumed = 0;
    const auto parsed = std::stoll(value, &consumed);
    if (consumed != value.size() ||
        parsed < kMapRuntimeVerificationMinFreshnessMaxAgeSeconds ||
        parsed > kMapRuntimeVerificationMaxFreshnessMaxAgeSeconds) {
      throw std::runtime_error("invalid freshness policy");
    }
    return parsed;
  } catch (const std::exception&) {
    throw std::runtime_error(
        "invalid map runtime verification freshness policy in database: " +
        context);
  }
}

bool database_boolean(const std::string& value) {
  return value == "1" || value == "t" || value == "true" || value == "TRUE";
}

MapAuthoringVersion authoring_version_from_row(const SqlRow& row) {
  MapAuthoringVersion version;
  version.map_version_id = row.get("map_version_id");
  version.site_code = row.get("site_code");
  version.version = row.get("version");
  version.name = row.get("name");
  version.status = row.get("status");
  version.source_sha256 = row.get("source_sha256");
  version.canonical_source = row.get("canonical_source");
  version.compiler_version = row.get("compiler_version");
  version.manifest_sha256 = row.get("manifest_sha256");
  version.created_by = row.get("created_by");
  version.created_at = row.get("created_at");
  version.source_available = database_boolean(row.get("source_available"));
  return version;
}

MapVersionMetadata metadata_from_row(const SqlRow& row,
                                     const std::string& prefix = "") {
  MapVersionMetadata metadata;
  metadata.map_version_id = row.get(prefix + "map_version_id");
  metadata.site_code = row.get(prefix + "site_code");
  metadata.version = row.get(prefix + "version");
  metadata.name = row.get(prefix + "name");
  metadata.status = row.get(prefix + "status");
  metadata.source_sha256 = row.get(prefix + "source_sha256");
  metadata.compiler_version = row.get(prefix + "compiler_version");
  metadata.manifest_sha256 = row.get(prefix + "manifest_sha256");
  metadata.artifacts.manifest = row.get(prefix + "manifest_artifact_uri");
  metadata.artifacts.rmf = row.get(prefix + "rmf_artifact_uri");
  metadata.artifacts.vda5050 = row.get(prefix + "vda_artifact_uri");
  metadata.artifacts.ui = row.get(prefix + "ui_artifact_uri");
  metadata.artifacts.gazebo = row.get(prefix + "gazebo_artifact_uri");
  return metadata;
}

MapRuntimeState runtime_from_row(const SqlRow& row) {
  MapRuntimeState runtime;
  runtime.active = metadata_from_row(row, "active_");
  runtime.generation =
      parse_generation(row.get("generation"), runtime.active.site_code);
  if (row.get("runtime_manifest_sha256") !=
      runtime.active.manifest_sha256) {
    throw std::runtime_error(
        "map runtime manifest identity does not match the active map version: " +
        runtime.active.site_code);
  }
  if (!row.get("previous_map_version_id").empty()) {
    runtime.previous = metadata_from_row(row, "previous_");
  }
  return runtime;
}

MapMaintenanceWindow maintenance_window_from_row(const SqlRow& row) {
  MapMaintenanceWindow window;
  window.window_id = row.get("window_id");
  window.site_code = row.get("site_code");
  window.status = row.get("status");
  window.opened_by = row.get("opened_by");
  window.open_reason = row.get("open_reason");
  window.change_reference = row.get("change_reference");
  window.opened_at = row.get("opened_at");
  window.closed_by = row.get("closed_by");
  window.close_reason = row.get("close_reason");
  window.verification_reference = row.get("verification_reference");
  window.runtime_verification_id = row.get("runtime_verification_id");
  window.closed_at = row.get("closed_at");
  if (window.window_id.empty() || window.site_code.empty() ||
      (window.status != "OPEN" && window.status != "CLOSED") ||
      window.opened_by.empty() || window.open_reason.empty() ||
      window.change_reference.empty() || window.opened_at.empty()) {
    throw std::runtime_error(
        "map maintenance window row is incomplete");
  }
  if (window.status == "OPEN" &&
      (!window.closed_by.empty() || !window.close_reason.empty() ||
       !window.verification_reference.empty() ||
       !window.runtime_verification_id.empty() || !window.closed_at.empty())) {
    throw std::runtime_error(
        "open map maintenance window has closed fields");
  }
  if (window.status == "CLOSED" &&
      (window.closed_by.empty() || window.close_reason.empty() ||
       window.verification_reference.empty() || window.closed_at.empty())) {
    throw std::runtime_error(
        "closed map maintenance window is incomplete");
  }
  return window;
}

MapActivationEventRecord activation_event_from_row(const SqlRow& row) {
  MapActivationEventRecord event;
  event.activation_event_id = row.get("activation_event_id");
  event.site_code = row.get("site_code");
  event.operation = row.get("operation");
  event.mode = row.get("mode");
  event.target_map_version_id = row.get("target_map_version_id");
  event.target_map_version = row.get("target_map_version");
  event.previous_map_version_id = row.get("previous_map_version_id");
  event.generation =
      parse_generation(row.get("generation"), event.site_code);
  event.source_sha256 = row.get("source_sha256");
  event.compiler_version = row.get("compiler_version");
  event.manifest_sha256 = row.get("manifest_sha256");
  event.activated_by = row.get("activated_by");
  event.reason = row.get("reason");
  event.created_at = row.get("created_at");
  if (event.activation_event_id.empty() || event.site_code.empty() ||
      (event.operation != "ACTIVATE" && event.operation != "ROLLBACK") ||
      event.mode != "MAINTENANCE_WINDOW" ||
      event.target_map_version_id.empty() || event.target_map_version.empty() ||
      !is_lowercase_sha256(event.source_sha256) ||
      event.compiler_version.empty() ||
      !is_lowercase_sha256(event.manifest_sha256) ||
      event.activated_by.empty() || event.created_at.empty()) {
    throw std::runtime_error(
        "map activation event row is incomplete");
  }
  return event;
}

MapActivationCommandResult activation_command_from_row(const SqlRow& row,
                                                        const bool replay) {
  MapActivationCommandResult command;
  command.command_id = row.get("command_id");
  command.window_id = row.get("window_id");
  command.site_code = row.get("site_code");
  command.operation = row.get("operation");
  command.target.map_version_id = row.get("target_map_version_id");
  command.target.source_sha256 = row.get("target_source_sha256");
  command.target.manifest_sha256 = row.get("target_manifest_sha256");
  command.previous_map_version_id = row.get("previous_map_version_id");
  command.activation_event_id = row.get("activation_event_id");
  command.activation_generation = parse_generation(
      row.get("activation_generation"), command.site_code);
  command.executed_by = row.get("executed_by");
  command.reason = row.get("reason");
  command.approval_reference = row.get("approval_reference");
  command.executed_at = row.get("executed_at");
  command.idempotent_replay = replay;
  command.runtime_changed = database_boolean(row.get("runtime_changed"));
  if (command.command_id.empty() || command.window_id.empty() ||
      command.site_code.empty() ||
      (command.operation != "ACTIVATE" && command.operation != "ROLLBACK") ||
      command.target.map_version_id.empty() ||
      !is_lowercase_sha256(command.target.source_sha256) ||
      !is_lowercase_sha256(command.target.manifest_sha256) ||
      command.activation_event_id.empty() || command.executed_by.empty() ||
      command.reason.empty() || command.approval_reference.empty() ||
      command.executed_at.empty() || !command.runtime_changed) {
    throw std::runtime_error("map activation command row is incomplete");
  }
  return command;
}

MapRuntimeVerificationResult runtime_verification_from_row(
    const SqlRow& row, const bool replay) {
  MapRuntimeVerificationResult verification;
  verification.verification_id = row.get("verification_id");
  verification.window_id = row.get("window_id");
  verification.activation_command_id = row.get("activation_command_id");
  verification.site_code = row.get("site_code");
  verification.expected_active.map_version_id =
      row.get("expected_map_version_id");
  verification.expected_active.source_sha256 =
      row.get("expected_source_sha256");
  verification.expected_active.manifest_sha256 =
      row.get("expected_manifest_sha256");
  verification.expected_active.activation_generation = parse_generation(
      row.get("expected_activation_generation"), verification.site_code);
  verification.observed.site_code = verification.site_code;
  verification.observed.map_version_id = row.get("observed_map_version_id");
  verification.observed.version = row.get("observed_map_version");
  verification.observed.source_sha256 = row.get("observed_source_sha256");
  verification.observed.compiler_version =
      row.get("observed_compiler_version");
  verification.observed.manifest_sha256 =
      row.get("observed_manifest_sha256");
  verification.observed.activation_generation = parse_generation(
      row.get("observed_activation_generation"), verification.site_code);
  verification.map_service_instance_id =
      row.get("map_service_instance_id");
  verification.verified_by = row.get("verified_by");
  verification.reason = row.get("reason");
  verification.adapter_evidence_reference =
      row.get("adapter_evidence_reference");
  verification.verified_at = row.get("verified_at");
  verification.freshness_max_age_seconds =
      parse_runtime_verification_freshness_max_age(
          row.get("freshness_max_age_seconds"),
          verification.verification_id);
  verification.fresh_until = row.get("fresh_until");
  verification.fresh = database_boolean(row.get("fresh"));
  verification.idempotent_replay = replay;
  if (verification.verification_id.empty() ||
      verification.window_id.empty() ||
      verification.activation_command_id.empty() ||
      verification.site_code.empty() ||
      verification.expected_active.map_version_id.empty() ||
      !is_lowercase_sha256(verification.expected_active.source_sha256) ||
      !is_lowercase_sha256(verification.expected_active.manifest_sha256) ||
      verification.observed.map_version_id.empty() ||
      verification.observed.version.empty() ||
      !is_lowercase_sha256(verification.observed.source_sha256) ||
      verification.observed.compiler_version.empty() ||
      !is_lowercase_sha256(verification.observed.manifest_sha256) ||
      verification.map_service_instance_id.empty() ||
      verification.verified_by.empty() || verification.reason.empty() ||
      verification.adapter_evidence_reference.empty() ||
      verification.verified_at.empty() || verification.fresh_until.empty() ||
      verification.expected_active.map_version_id !=
          verification.observed.map_version_id ||
      verification.expected_active.source_sha256 !=
          verification.observed.source_sha256 ||
      verification.expected_active.manifest_sha256 !=
          verification.observed.manifest_sha256 ||
      verification.expected_active.activation_generation !=
          verification.observed.activation_generation) {
    throw std::runtime_error("map runtime verification row is incomplete");
  }
  return verification;
}

bool artifact_uris_equal(const MapArtifactUris& left,
                         const MapArtifactUris& right) {
  return left.manifest == right.manifest && left.rmf == right.rmf &&
         left.vda5050 == right.vda5050 && left.ui == right.ui &&
         left.gazebo == right.gazebo;
}

void require_bundle_input(const MapBundleIdentity& bundle,
                          const std::string& activated_by) {
  if (bundle.site_code.empty() || bundle.map_version_id.empty() ||
      bundle.version.empty()) {
    throw std::invalid_argument(
        "map activation requires site, version and map version identity");
  }
  if (!is_lowercase_sha256(bundle.source_sha256) ||
      !is_lowercase_sha256(bundle.manifest_sha256)) {
    throw std::invalid_argument(
        "map activation requires lowercase source and manifest SHA-256 digests");
  }
  if (bundle.compiler_version.empty()) {
    throw std::invalid_argument("map activation requires a compiler version");
  }
  if (bundle.artifacts.manifest.empty() || bundle.artifacts.rmf.empty() ||
      bundle.artifacts.vda5050.empty() || bundle.artifacts.ui.empty() ||
      bundle.artifacts.gazebo.empty()) {
    throw std::invalid_argument(
        "map activation requires all artifact URIs");
  }
  if (activated_by.empty()) {
    throw std::invalid_argument("map activation requires an actor");
  }
}

void require_bundle_matches(const MapBundleIdentity& bundle,
                            const MapVersionMetadata& persisted) {
  if (bundle.site_code != persisted.site_code ||
      bundle.map_version_id != persisted.map_version_id ||
      bundle.version != persisted.version ||
      bundle.source_sha256 != persisted.source_sha256 ||
      bundle.compiler_version != persisted.compiler_version ||
      bundle.manifest_sha256 != persisted.manifest_sha256 ||
      !artifact_uris_equal(bundle.artifacts, persisted.artifacts)) {
    throw std::runtime_error("map activation bundle identity conflict: " +
                             map_identity(bundle.site_code, bundle.version));
  }
}

bool runtime_identity_matches(const MapRuntimeState& runtime,
                              const MapBundleIdentity& target) {
  return runtime.active.map_version_id == target.map_version_id &&
         runtime.active.manifest_sha256 == target.manifest_sha256;
}

double parse_database_double(const std::string& value,
                             const std::string& context) {
  try {
    std::size_t consumed = 0;
    const double parsed = std::stod(value, &consumed);
    if (consumed != value.size() || !std::isfinite(parsed)) {
      throw std::runtime_error("invalid numeric value");
    }
    return parsed;
  } catch (const std::exception&) {
    throw std::runtime_error("invalid map numeric value in database: " +
                             context);
  }
}

void require_import_input(const UnifiedMap& map,
                          const std::string& canonical_source_json,
                          const std::string& source_sha256) {
  if (map.site.code.empty()) {
    throw std::invalid_argument("map import requires a site code");
  }
  if (map.site.name.empty()) {
    throw std::invalid_argument("map import requires a site name");
  }
  if (map.site.timezone.empty()) {
    throw std::invalid_argument("map import requires a site timezone");
  }
  if (map.map_version.version.empty()) {
    throw std::invalid_argument("map import requires a version");
  }
  if (canonical_source_json.empty()) {
    throw std::invalid_argument("map import requires canonical source JSON");
  }
  if (!is_lowercase_sha256(source_sha256)) {
    throw std::invalid_argument(
        "map import requires a lowercase SHA-256 digest");
  }
  const auto validation = validate_unified_map(map);
  if (!validation.valid()) {
    const auto invalid = std::find_if(
        validation.issues.begin(), validation.issues.end(),
        [](const auto& issue) {
          return issue.severity == MapIssueSeverity::Error;
        });
    throw std::invalid_argument(
        "map import validation failed: " + invalid->code + " " +
        invalid->path);
  }
  const auto expected_canonical_source = canonical_unified_map_json(map);
  if (canonical_source_json != expected_canonical_source) {
    throw std::invalid_argument(
        "map import canonical source does not match the map model");
  }
  if (source_sha256 != sha256_hex(expected_canonical_source)) {
    throw std::invalid_argument(
        "map import source SHA-256 does not match the canonical source");
  }
}

void require_validation_input(const std::string& site_code,
                              const std::string& version,
                              const std::string& source_sha256,
                              const MapArtifactUris& artifacts) {
  if (site_code.empty()) {
    throw std::invalid_argument("map validation requires a site code");
  }
  if (version.empty()) {
    throw std::invalid_argument("map validation requires a version");
  }
  if (!is_lowercase_sha256(source_sha256)) {
    throw std::invalid_argument(
        "map validation requires a lowercase SHA-256 digest");
  }
  if (artifacts.manifest.empty() || artifacts.rmf.empty() ||
      artifacts.vda5050.empty() || artifacts.ui.empty() ||
      artifacts.gazebo.empty()) {
    throw std::invalid_argument(
        "map validation requires all artifact URIs");
  }
}

void require_publish_input(const std::string& site_code,
                           const std::string& version) {
  if (site_code.empty()) {
    throw std::invalid_argument("map publish requires a site code");
  }
  if (version.empty()) {
    throw std::invalid_argument("map publish requires a version");
  }
}

void require_catalog_identity(const MapCatalogIdentity& identity,
                              const std::string& label) {
  if (identity.map_version_id.empty() ||
      !is_lowercase_sha256(identity.source_sha256) ||
      !is_lowercase_sha256(identity.manifest_sha256)) {
    throw std::invalid_argument(label +
                                " requires a map version ID and lowercase source/manifest SHA-256 digests");
  }
}

void require_catalog_publish_input(
    const MapBundleIdentity& target,
    const std::optional<MapActiveCatalogIdentity>& expected_active,
    const std::optional<MapCatalogIdentity>& expected_published) {
  if (target.site_code.empty() || target.map_version_id.empty() ||
      target.version.empty() || target.compiler_version.empty() ||
      !is_lowercase_sha256(target.source_sha256) ||
      !is_lowercase_sha256(target.manifest_sha256) ||
      target.artifacts.manifest.empty() || target.artifacts.rmf.empty() ||
      target.artifacts.vda5050.empty() || target.artifacts.ui.empty() ||
      target.artifacts.gazebo.empty()) {
    throw std::invalid_argument(
        "catalog publish requires a complete candidate bundle identity");
  }
  if (expected_active) {
    require_catalog_identity(*expected_active, "expected active map");
    if (expected_active->activation_generation <= 0) {
      throw std::invalid_argument(
          "expected active map requires a positive activation generation");
    }
  }
  if (expected_published) {
    require_catalog_identity(*expected_published, "expected published map");
  }
}

bool catalog_identity_matches(const MapCatalogIdentity& expected,
                              const SqlRow& actual,
                              const std::string& prefix = "") {
  return expected.map_version_id == actual.get(prefix + "map_version_id") &&
         expected.source_sha256 == actual.get(prefix + "source_sha256") &&
         expected.manifest_sha256 == actual.get(prefix + "manifest_sha256");
}

void require_maintenance_text(const std::string& value,
                              const std::size_t maximum,
                              const std::string& label) {
  const bool has_control =
      std::any_of(value.begin(), value.end(), [](const char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte < 0x20U || byte == 0x7fU;
      });
  if (value.empty() || value.size() > maximum || has_control) {
    throw std::invalid_argument(label + " must contain 1 to " +
                                std::to_string(maximum) +
                                " bytes without control characters");
  }
}

void require_maintenance_request(const std::string& site_code,
                                 const std::string& actor,
                                 const std::string& reason,
                                 const std::string& reference,
                                 const std::string& idempotency_key,
                                 const std::string& request_sha256) {
  require_maintenance_text(site_code, 256U, "map maintenance Site code");
  require_maintenance_text(actor, 256U, "map maintenance actor");
  require_maintenance_text(reason, 1024U, "map maintenance reason");
  require_maintenance_text(reference, 256U,
                           "map maintenance reference");
  require_maintenance_text(idempotency_key, 128U,
                           "map maintenance idempotency key");
  if (!is_lowercase_sha256(request_sha256)) {
    throw std::invalid_argument(
        "map maintenance request requires a lowercase SHA-256 digest");
  }
}

void require_activation_command_request(
    const MapBundleIdentity& target,
    const MapActivationCommandRequest& command) {
  require_bundle_input(target, command.executed_by);
  require_maintenance_text(command.window_id, 36U,
                           "map activation command window ID");
  if (command.operation != "ACTIVATE" && command.operation != "ROLLBACK") {
    throw std::invalid_argument(
        "map activation command operation must be ACTIVATE or ROLLBACK");
  }
  require_catalog_identity(command.target, "map activation command target");
  if (command.target.map_version_id != target.map_version_id ||
      command.target.source_sha256 != target.source_sha256 ||
      command.target.manifest_sha256 != target.manifest_sha256) {
    throw std::invalid_argument(
        "map activation command target does not match the verified bundle");
  }
  if (command.expected_active) {
    require_catalog_identity(*command.expected_active,
                             "expected active map");
    if (command.expected_active->activation_generation <= 0) {
      throw std::invalid_argument(
          "expected active map requires a positive activation generation");
    }
  }
  if (command.expected_published) {
    require_catalog_identity(*command.expected_published,
                             "expected published map");
  }
  require_maintenance_text(command.executed_by, 256U,
                           "map activation command actor");
  require_maintenance_text(command.reason, 1024U,
                           "map activation command reason");
  require_maintenance_text(command.approval_reference, 256U,
                           "map activation approval reference");
  require_maintenance_text(command.idempotency_key, 128U,
                           "map activation command idempotency key");
  if (!is_lowercase_sha256(command.request_sha256)) {
    throw std::invalid_argument(
        "map activation command requires a lowercase request SHA-256");
  }
}

void require_runtime_verification_request(
    const std::string& site_code,
    const MapRuntimeVerificationRequest& request) {
  require_maintenance_text(site_code, 256U,
                           "map runtime verification Site code");
  require_maintenance_text(request.window_id, 36U,
                           "map runtime verification window ID");
  require_maintenance_text(request.activation_command_id, 36U,
                           "map runtime verification command ID");
  require_catalog_identity(request.expected_active,
                           "expected active map");
  if (request.expected_active.activation_generation <= 0) {
    throw std::invalid_argument(
        "expected active map requires a positive activation generation");
  }
  require_catalog_identity(request.observed,
                           "observed runtime map");
  require_maintenance_text(request.observed.site_code, 256U,
                           "observed runtime Site code");
  require_maintenance_text(request.observed.version, 256U,
                           "observed runtime map version");
  require_maintenance_text(request.observed.compiler_version, 256U,
                           "observed runtime compiler version");
  if (request.observed.activation_generation <= 0) {
    throw std::invalid_argument(
        "observed runtime map requires a positive activation generation");
  }
  if (request.observed.site_code != site_code ||
      request.observed.map_version_id !=
          request.expected_active.map_version_id ||
      request.observed.source_sha256 !=
          request.expected_active.source_sha256 ||
      request.observed.manifest_sha256 !=
          request.expected_active.manifest_sha256 ||
      request.observed.activation_generation !=
          request.expected_active.activation_generation) {
    throw MapMaintenanceRuntimePreconditionFailed(
        "observed runtime identity does not match the expected active map");
  }
  require_maintenance_text(request.map_service_instance_id, 256U,
                           "Map Service instance ID");
  require_maintenance_text(request.verified_by, 256U,
                           "map runtime verification actor");
  require_maintenance_text(request.reason, 1024U,
                           "map runtime verification reason");
  require_maintenance_text(request.adapter_evidence_reference, 256U,
                           "adapter evidence reference");
  require_maintenance_text(request.idempotency_key, 128U,
                           "map runtime verification idempotency key");
  if (!is_lowercase_sha256(request.request_sha256)) {
    throw std::invalid_argument(
        "map runtime verification requires a lowercase request SHA-256");
  }
  if (request.freshness_max_age_seconds <
          kMapRuntimeVerificationMinFreshnessMaxAgeSeconds ||
      request.freshness_max_age_seconds >
          kMapRuntimeVerificationMaxFreshnessMaxAgeSeconds) {
    throw std::invalid_argument(
        "map runtime verification freshness max age must be between 30 and 3600 seconds");
  }
}

bool observed_identity_matches(const MapRuntimeObservedIdentity& expected,
                               const SqlRow& actual) {
  if (expected.site_code != actual.get("site_code") ||
      expected.map_version_id != actual.get("map_version_id") ||
      expected.version != actual.get("map_version") ||
      expected.source_sha256 != actual.get("source_sha256") ||
      expected.compiler_version != actual.get("compiler_version") ||
      expected.manifest_sha256 != actual.get("manifest_sha256")) {
    return false;
  }
  try {
    return parse_generation(actual.get("activation_generation"),
                            expected.site_code) ==
           expected.activation_generation;
  } catch (const std::runtime_error&) {
    return false;
  }
}

bool active_identity_matches(
    const std::optional<MapActiveCatalogIdentity>& expected,
    const std::optional<MapRuntimeState>& actual) {
  if (!expected || !actual) {
    return !expected && !actual;
  }
  return expected->map_version_id == actual->active.map_version_id &&
         expected->source_sha256 == actual->active.source_sha256 &&
         expected->manifest_sha256 == actual->active.manifest_sha256 &&
         expected->activation_generation == actual->generation;
}

bool catalog_identity_matches(
    const std::optional<MapCatalogIdentity>& expected,
    const std::optional<MapVersionMetadata>& actual) {
  if (!expected || !actual) {
    return !expected && !actual;
  }
  return expected->map_version_id == actual->map_version_id &&
         expected->source_sha256 == actual->source_sha256 &&
         expected->manifest_sha256 == actual->manifest_sha256;
}

bool active_identity_matches(const MapActiveCatalogIdentity& expected,
                             const SqlRow& actual) {
  if (!catalog_identity_matches(expected, actual)) {
    return false;
  }
  try {
    return parse_generation(actual.get("activation_generation"),
                            expected.map_version_id) ==
           expected.activation_generation;
  } catch (const std::runtime_error&) {
    return false;
  }
}

}  // namespace

PostgresMapRepository::PostgresMapRepository(
    std::shared_ptr<SqlExecutor> executor)
    : executor_(require_executor(std::move(executor))) {}

MapImportResult PostgresMapRepository::import_draft(
    const UnifiedMap& map, const std::string& canonical_source_json,
    const std::string& source_sha256, const std::string& created_by) {
  require_import_input(map, canonical_source_json, source_sha256);

  std::map<std::string, const MapFloorSpec*> floors_by_code;
  for (const auto& floor : map.floors) {
    if (floor.code.empty()) {
      throw std::invalid_argument("map import requires floor codes");
    }
    if (!std::isfinite(floor.elevation)) {
      throw std::invalid_argument("map import requires finite elevations");
    }
    if (!floors_by_code.emplace(floor.code, &floor).second) {
      throw std::invalid_argument("duplicate map floor code: " + floor.code);
    }
  }

  MapImportResult result;
  executor_->run_in_transaction([&] {
    executor_->execute({
        "maps.site.insert_if_missing",
        R"SQL(
INSERT INTO sites (code, name, timezone)
VALUES ($1, $2, $3)
ON CONFLICT (code) DO NOTHING
)SQL",
        {map.site.code, map.site.name, map.site.timezone},
    });

    const auto site_row = executor_->query_one({
        "maps.site.find_for_update",
        R"SQL(
SELECT id::text AS site_id, name, timezone
FROM sites
WHERE code = $1
FOR UPDATE
)SQL",
        {map.site.code},
    });
    if (!site_row) {
      throw std::runtime_error("map site persistence failed: " +
                               map.site.code);
    }
    if (site_row->get("name") != map.site.name ||
        site_row->get("timezone") != map.site.timezone) {
      throw std::runtime_error("map site metadata conflict: " +
                               map.site.code);
    }
    const std::string site_id = site_row->get("site_id");
    if (site_id.empty()) {
      throw std::runtime_error("map site persistence failed: " +
                               map.site.code);
    }

    for (const auto& floor : map.floors) {
      executor_->execute({
          "maps.floor.insert_if_missing",
          R"SQL(
INSERT INTO floors (site_id, code, name, elevation)
VALUES ($1::uuid, $2, $3, $4::numeric)
ON CONFLICT (site_id, code) DO NOTHING
)SQL",
          {site_id, floor.code, floor.name,
           double_text(floor.elevation)},
      });
    }

    const auto floor_rows = executor_->query({
        "maps.floors.list_for_site",
        R"SQL(
SELECT code, name, elevation::text AS elevation
FROM floors
WHERE site_id = $1::uuid
ORDER BY code
FOR UPDATE
)SQL",
        {site_id},
    });
    bool floors_match = floor_rows.size() == floors_by_code.size();
    for (const auto& floor_row : floor_rows) {
      const std::string code = floor_row.get("code");
      const auto expected = floors_by_code.find(code);
      if (expected == floors_by_code.end() ||
          floor_row.get("name") != expected->second->name ||
          parse_database_double(floor_row.get("elevation"),
                                map.site.code + "/" + code) !=
              database_elevation(expected->second->elevation)) {
        floors_match = false;
      }
    }
    if (!floors_match) {
      throw std::runtime_error("map floor definitions conflict: " +
                               map.site.code);
    }

    std::string base_version_id;
    if (map.map_version.base_version) {
      const auto base_row = executor_->query_one({
          "maps.version.find_base",
          R"SQL(
SELECT id::text AS map_version_id
FROM map_versions
WHERE site_id = $1::uuid AND version = $2
)SQL",
          {site_id, *map.map_version.base_version},
      });
      if (!base_row || base_row->get("map_version_id").empty()) {
        throw std::runtime_error(
            "map base version not found: " +
            map_identity(map.site.code, *map.map_version.base_version));
      }
      base_version_id = base_row->get("map_version_id");
    }

    const auto inserted_version = executor_->query_one({
        "maps.version.insert_draft",
        R"SQL(
INSERT INTO map_versions (
  site_id,
  version,
  name,
  status,
  base_version_id,
  source_sha256,
  source_payload,
  source_canonical,
  created_by
) VALUES (
  $1::uuid,
  $2,
  $3,
  'DRAFT',
  NULLIF($4, '')::uuid,
  $5,
  $6::jsonb,
  $7,
  NULLIF($8, '')
)
ON CONFLICT (site_id, version) DO NOTHING
RETURNING id::text AS map_version_id, status::text AS status
)SQL",
        {site_id, map.map_version.version, map.map_version.name,
         base_version_id, source_sha256, canonical_source_json,
         canonical_source_json, created_by},
    });

    if (!inserted_version) {
      const auto existing_version = executor_->query_one({
          "maps.version.find_for_update",
          R"SQL(
SELECT
  id::text AS map_version_id,
  status::text AS status,
  COALESCE(source_sha256::text, '') AS source_sha256,
  COALESCE(source_canonical, '') AS source_canonical,
  source_payload = $3::jsonb AS source_payload_matches
FROM map_versions
WHERE site_id = $1::uuid AND version = $2
FOR UPDATE
)SQL",
          {site_id, map.map_version.version, canonical_source_json},
      });
      if (!existing_version ||
          existing_version->get("map_version_id").empty()) {
        throw std::runtime_error(
            "map version persistence failed: " +
            map_identity(map.site.code, map.map_version.version));
      }
      if (existing_version->get("source_sha256") != source_sha256) {
        throw std::runtime_error(
            "map version source SHA-256 conflict: " +
            map_identity(map.site.code, map.map_version.version));
      }
      if (!database_boolean(
              existing_version->get("source_payload_matches"))) {
        throw std::runtime_error(
            "map version source payload conflict: " +
            map_identity(map.site.code, map.map_version.version));
      }
      const auto persisted_canonical =
          existing_version->get("source_canonical");
      if (!persisted_canonical.empty() &&
          persisted_canonical != canonical_source_json) {
        throw std::runtime_error(
            "map version canonical source conflict: " +
            map_identity(map.site.code, map.map_version.version));
      }
      if (persisted_canonical.empty()) {
        executor_->execute({
            "maps.version.backfill_source_canonical",
            R"SQL(
UPDATE map_versions
SET source_canonical = $2, updated_at = now()
WHERE id = $1::uuid
  AND source_canonical IS NULL
  AND source_sha256 = $3
  AND source_payload = $2::jsonb
)SQL",
            {existing_version->get("map_version_id"),
             canonical_source_json, source_sha256},
        });
      }
      result = {existing_version->get("map_version_id"),
                existing_version->get("status"), true};
      return;
    }

    const std::string map_version_id =
        inserted_version->get("map_version_id");
    if (map_version_id.empty()) {
      throw std::runtime_error(
          "map version persistence failed: " +
          map_identity(map.site.code, map.map_version.version));
    }

    for (const auto& waypoint : map.waypoints) {
      executor_->execute({
          "maps.waypoint.insert",
          R"SQL(
INSERT INTO waypoints (
  map_version_id,
  floor_id,
  code,
  x,
  y,
  yaw,
  type,
  vda_node_id,
  rmf_waypoint_name,
  properties
) VALUES (
  $1::uuid,
  (
    SELECT id
    FROM floors
    WHERE site_id = $2::uuid AND code = $3
  ),
  $4,
  $5::numeric,
  $6::numeric,
  $7::numeric,
  $8::waypoint_type,
  $9,
  $10,
  $11::jsonb
)
)SQL",
          {map_version_id, site_id, waypoint.floor_code, waypoint.code,
           double_text(waypoint.x), double_text(waypoint.y),
           double_text(waypoint.yaw), waypoint.type, waypoint.vda_node_id,
           waypoint.rmf_waypoint_name, waypoint.properties_json},
      });
    }

    const auto insert_lane = [&](const MapLaneSpec& lane,
                                 const std::string& from_code,
                                 const std::string& to_code,
                                 const std::string& vda_edge_id,
                                 const std::string& rmf_lane_name) {
      executor_->execute({
          "maps.lane.insert",
          R"SQL(
INSERT INTO lanes (
  map_version_id,
  from_waypoint_id,
  to_waypoint_id,
  direction,
  length,
  speed_limit,
  type,
  vda_edge_id,
  rmf_lane_name,
  properties
) VALUES (
  $1::uuid,
  (
    SELECT id FROM waypoints
    WHERE map_version_id = $1::uuid AND code = $2
  ),
  (
    SELECT id FROM waypoints
    WHERE map_version_id = $1::uuid AND code = $3
  ),
  'ONE_WAY',
  $4::numeric,
  NULLIF($5, '')::numeric,
  $6::lane_type,
  $7,
  NULLIF($8, ''),
  $9::jsonb
)
)SQL",
          {map_version_id, from_code, to_code, double_text(lane.length),
           optional_double_text(lane.speed_limit), lane.type, vda_edge_id,
           rmf_lane_name, lane.properties_json},
      });
    };

    for (const auto& lane : map.lanes) {
      if (lane.direction != "ONE_WAY" && lane.direction != "TWO_WAY") {
        throw std::invalid_argument("unsupported map lane direction: " +
                                    lane.direction);
      }
      insert_lane(lane, lane.from_waypoint_code, lane.to_waypoint_code,
                  lane.vda_edge_id, lane.rmf_lane_name);
      if (lane.direction == "TWO_WAY") {
        if (lane.reverse_vda_edge_id.empty() ||
            lane.reverse_rmf_lane_name.empty()) {
          throw std::invalid_argument(
              "two-way map lane requires explicit reverse ID and name: " +
              lane.vda_edge_id);
        }
        insert_lane(lane, lane.to_waypoint_code, lane.from_waypoint_code,
                    lane.reverse_vda_edge_id, lane.reverse_rmf_lane_name);
      }
    }

    for (const auto& location : map.locations) {
      executor_->execute({
          "maps.location.insert",
          R"SQL(
INSERT INTO locations (
  map_version_id,
  code,
  name,
  type,
  waypoint_id,
  enabled,
  properties
) VALUES (
  $1::uuid,
  $2,
  $3,
  $4::location_type,
  (
    SELECT id FROM waypoints
    WHERE map_version_id = $1::uuid AND code = $5
  ),
  $6::boolean,
  $7::jsonb
)
)SQL",
          {map_version_id, location.code, location.name, location.type,
           location.waypoint_code, bool_text(location.enabled),
           location.properties_json},
      });
    }

    result = {map_version_id, inserted_version->get("status", "DRAFT"),
              false};
  });
  return result;
}

MapImportResult PostgresMapRepository::mark_validated(
    const std::string& site_code, const std::string& version,
    const std::string& source_sha256, const MapArtifactUris& artifacts) {
  require_validation_input(site_code, version, source_sha256, artifacts);
  const auto persisted = find_version(site_code, version);
  if (!persisted) {
    throw std::runtime_error("map version not found: " +
                             map_identity(site_code, version));
  }
  return mark_validated_by_id_impl(site_code, persisted->map_version_id,
                                   source_sha256, artifacts, true);
}

MapImportResult PostgresMapRepository::mark_validated_by_id(
    const std::string& site_code, const std::string& map_version_id,
    const std::string& source_sha256, const MapArtifactUris& artifacts) {
  return mark_validated_by_id_impl(site_code, map_version_id, source_sha256,
                                   artifacts, false);
}

MapImportResult PostgresMapRepository::mark_validated_by_id_impl(
    const std::string& site_code, const std::string& map_version_id,
    const std::string& source_sha256, const MapArtifactUris& artifacts,
    const bool allow_legacy_manifest_backfill) {
  require_validation_input(site_code, map_version_id, source_sha256, artifacts);
  const std::string manifest_sha256 = file_sha256(artifacts.manifest);

  MapImportResult result;
  executor_->run_in_transaction([&] {
    const auto version_row = executor_->query_one({
        "maps.version.find_for_validation",
        R"SQL(
SELECT
  mv.id::text AS map_version_id,
  mv.version,
  mv.status::text AS status,
	  COALESCE(mv.source_sha256::text, '') AS source_sha256,
	  COALESCE(mv.compiler_version, '') AS compiler_version,
	  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
	  COALESCE(mv.manifest_artifact_uri, '') AS manifest_artifact_uri,
  COALESCE(mv.rmf_artifact_uri, '') AS rmf_artifact_uri,
  COALESCE(mv.vda_artifact_uri, '') AS vda_artifact_uri,
  COALESCE(mv.ui_artifact_uri, '') AS ui_artifact_uri,
  COALESCE(mv.gazebo_artifact_uri, '') AS gazebo_artifact_uri
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE site.code = $1 AND mv.id = $2::uuid
FOR UPDATE OF mv
)SQL",
        {site_code, map_version_id},
    });
    if (!version_row || version_row->get("map_version_id").empty()) {
      throw std::runtime_error("map version ID not found for Site: " +
                               site_code + "/" + map_version_id);
    }
    const auto version = version_row->get("version");
    if (version_row->get("source_sha256") != source_sha256) {
      throw std::runtime_error(
          "map version source SHA-256 conflict: " +
          map_identity(site_code, version));
    }

    const std::string status = version_row->get("status");
    const bool artifacts_match =
        version_row->get("compiler_version") == kMapCompilerVersion &&
        version_row->get("manifest_artifact_uri") == artifacts.manifest &&
        version_row->get("rmf_artifact_uri") == artifacts.rmf &&
        version_row->get("vda_artifact_uri") == artifacts.vda5050 &&
        version_row->get("ui_artifact_uri") == artifacts.ui &&
        version_row->get("gazebo_artifact_uri") == artifacts.gazebo;

    if (status == "VALIDATED" || status == "PUBLISHED" ||
        status == "ARCHIVED") {
      if (!artifacts_match ||
          (allow_legacy_manifest_backfill
               ? (!version_row->get("manifest_sha256").empty() &&
                  version_row->get("manifest_sha256") != manifest_sha256)
               : version_row->get("manifest_sha256") != manifest_sha256)) {
        throw std::runtime_error("map version validation conflict: " +
                                 map_identity(site_code, version));
      }
      if (allow_legacy_manifest_backfill &&
          version_row->get("manifest_sha256").empty()) {
        executor_->execute({
            "maps.version.backfill_manifest_sha256",
            R"SQL(
UPDATE map_versions
SET manifest_sha256 = $2, updated_at = now()
WHERE id = $1::uuid AND manifest_sha256 IS NULL
)SQL",
            {version_row->get("map_version_id"), manifest_sha256},
        });
      }
      result = {version_row->get("map_version_id"), status, true};
      return;
    }
    if (status != "DRAFT") {
      throw std::runtime_error("map version cannot be validated from status " +
                               status + ": " +
                               map_identity(site_code, version));
    }

    if (!version_row->get("compiler_version").empty() ||
        !version_row->get("manifest_sha256").empty() ||
        !version_row->get("manifest_artifact_uri").empty() ||
        !version_row->get("rmf_artifact_uri").empty() ||
        !version_row->get("vda_artifact_uri").empty() ||
        !version_row->get("ui_artifact_uri").empty() ||
        !version_row->get("gazebo_artifact_uri").empty()) {
      throw std::runtime_error("map version validation conflict: " +
                               map_identity(site_code, version));
    }

    const auto updated = executor_->query_one({
        "maps.version.mark_validated",
        R"SQL(
UPDATE map_versions
SET
	  status = 'VALIDATED',
	  compiler_version = $2,
	  manifest_sha256 = $3,
	  manifest_artifact_uri = $4,
	  rmf_artifact_uri = $5,
	  vda_artifact_uri = $6,
	  ui_artifact_uri = $7,
	  gazebo_artifact_uri = $8,
  updated_at = now()
WHERE id = $1::uuid AND status = 'DRAFT'
RETURNING id::text AS map_version_id, status::text AS status
)SQL",
        {version_row->get("map_version_id"), kMapCompilerVersion,
         manifest_sha256, artifacts.manifest, artifacts.rmf,
         artifacts.vda5050, artifacts.ui, artifacts.gazebo},
    });
    if (!updated || updated->get("map_version_id") != map_version_id ||
        updated->get("status") != "VALIDATED") {
      throw std::runtime_error("map version validation update failed: " +
                               map_identity(site_code, version));
    }
    result = {version_row->get("map_version_id"), "VALIDATED", false};
  });
  return result;
}

MapImportResult PostgresMapRepository::publish(
    const std::string& site_code, const std::string& version) {
  require_publish_input(site_code, version);

  MapImportResult result;
  executor_->run_in_transaction([&] {
    const auto site_row = executor_->query_one({
        "maps.site.find_for_publish",
        R"SQL(
SELECT id::text AS site_id
FROM sites
WHERE code = $1
FOR UPDATE
)SQL",
        {site_code},
    });
    if (!site_row || site_row->get("site_id").empty()) {
      throw std::runtime_error("map site not found: " + site_code);
    }
    const std::string site_id = site_row->get("site_id");

    const auto version_row = executor_->query_one({
        "maps.version.find_for_publish",
        R"SQL(
SELECT id::text AS map_version_id, status::text AS status
FROM map_versions
WHERE site_id = $1::uuid AND version = $2
FOR UPDATE
)SQL",
        {site_id, version},
    });
    if (!version_row || version_row->get("map_version_id").empty()) {
      throw std::runtime_error("map version not found: " +
                               map_identity(site_code, version));
    }

    const std::string status = version_row->get("status");
    if (status == "PUBLISHED") {
      result = {version_row->get("map_version_id"), status, true};
      return;
    }
    if (status != "VALIDATED") {
      throw std::runtime_error("map version cannot be published from status " +
                               status + ": " +
                               map_identity(site_code, version));
    }

    executor_->execute({
        "maps.version.archive_published",
        R"SQL(
UPDATE map_versions
SET status = 'ARCHIVED', updated_at = now()
WHERE site_id = $1::uuid
  AND status = 'PUBLISHED'
  AND id <> $2::uuid
)SQL",
        {site_id, version_row->get("map_version_id")},
    });
    executor_->execute({
        "maps.version.publish",
        R"SQL(
UPDATE map_versions
SET
  status = 'PUBLISHED',
  published_at = COALESCE(published_at, now()),
  updated_at = now()
WHERE id = $1::uuid AND status = 'VALIDATED'
)SQL",
        {version_row->get("map_version_id")},
    });
    result = {version_row->get("map_version_id"), "PUBLISHED", false};
  });
  return result;
}

MapImportResult PostgresMapRepository::publish_by_id_if_current(
    const MapBundleIdentity& target,
    const std::optional<MapActiveCatalogIdentity>& expected_active,
    const std::optional<MapCatalogIdentity>& expected_published) {
  require_catalog_publish_input(target, expected_active, expected_published);

  MapImportResult result;
  executor_->run_in_transaction([&] {
    const auto site_row = executor_->query_one({
        "maps.catalog_publish.lock_site",
        R"SQL(
SELECT id::text AS site_id
FROM sites
WHERE code = $1
FOR UPDATE
)SQL",
        {target.site_code},
    });
    if (!site_row || site_row->get("site_id").empty()) {
      throw std::runtime_error("map site not found: " + target.site_code);
    }
    const std::string site_id = site_row->get("site_id");

    const auto target_row = executor_->query_one({
        "maps.catalog_publish.lock_target",
        R"SQL(
SELECT
  mv.id::text AS map_version_id,
  site.code AS site_code,
  mv.version,
  COALESCE(mv.name, '') AS name,
  mv.status::text AS status,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  COALESCE(mv.compiler_version, '') AS compiler_version,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(mv.manifest_artifact_uri, '') AS manifest_artifact_uri,
  COALESCE(mv.rmf_artifact_uri, '') AS rmf_artifact_uri,
  COALESCE(mv.vda_artifact_uri, '') AS vda_artifact_uri,
  COALESCE(mv.ui_artifact_uri, '') AS ui_artifact_uri,
  COALESCE(mv.gazebo_artifact_uri, '') AS gazebo_artifact_uri
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE mv.site_id = $1::uuid AND mv.id = $2::uuid
FOR UPDATE OF mv
)SQL",
        {site_id, target.map_version_id},
    });
    if (!target_row || target_row->get("map_version_id").empty()) {
      throw std::runtime_error("map version ID not found for Site: " +
                               target.site_code + "/" +
                               target.map_version_id);
    }
    const auto persisted_target = metadata_from_row(*target_row);
    require_bundle_matches(target, persisted_target);

    const auto target_status = target_row->get("status");
    if (target_status == "PUBLISHED") {
      result = {target.map_version_id, "PUBLISHED", true};
      return;
    }
    if (target_status != "VALIDATED") {
      throw std::runtime_error("map version cannot be published from status " +
                               target_status + ": " +
                               map_identity(target.site_code, target.version));
    }

    const auto active_row = executor_->query_one({
        "maps.catalog_publish.lock_active",
        R"SQL(
SELECT
  active.id::text AS map_version_id,
  COALESCE(active.source_sha256::text, '') AS source_sha256,
  COALESCE(active.manifest_sha256::text, '') AS manifest_sha256,
  runtime.generation::text AS activation_generation
FROM site_map_runtime runtime
JOIN map_versions active ON active.id = runtime.active_map_version_id
WHERE runtime.site_id = $1::uuid
FOR UPDATE OF runtime
)SQL",
        {site_id},
    });
    const bool active_matches =
        (!expected_active && !active_row) ||
        (expected_active && active_row &&
         catalog_identity_matches(*expected_active, *active_row) &&
         active_row->get("activation_generation") ==
             std::to_string(expected_active->activation_generation));
    if (!active_matches) {
      throw std::runtime_error(
          "map runtime precondition failed: active map changed");
    }

    const auto published_row = executor_->query_one({
        "maps.catalog_publish.lock_current_published",
        R"SQL(
SELECT
  mv.id::text AS map_version_id,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256
FROM map_versions mv
WHERE mv.site_id = $1::uuid AND mv.status = 'PUBLISHED'
FOR UPDATE
)SQL",
        {site_id},
    });
    const bool published_matches =
        (!expected_published && !published_row) ||
        (expected_published && published_row &&
         catalog_identity_matches(*expected_published, *published_row));
    if (!published_matches) {
      throw std::runtime_error(
          "map catalog precondition failed: published map changed");
    }

    if (published_row) {
      const auto archived = executor_->query_one({
          "maps.catalog_publish.archive_current",
          R"SQL(
UPDATE map_versions
SET status = 'ARCHIVED', updated_at = now()
WHERE id = $1::uuid AND site_id = $2::uuid AND status = 'PUBLISHED'
RETURNING id::text AS map_version_id
)SQL",
          {published_row->get("map_version_id"), site_id},
      });
      if (!archived || archived->get("map_version_id") !=
                           published_row->get("map_version_id")) {
        throw std::runtime_error(
            "map catalog publication failed while archiving current version");
      }
    }

    const auto published = executor_->query_one({
        "maps.catalog_publish.publish_target",
        R"SQL(
UPDATE map_versions
SET
  status = 'PUBLISHED',
  published_at = COALESCE(published_at, now()),
  updated_at = now()
WHERE id = $1::uuid AND site_id = $2::uuid AND status = 'VALIDATED'
RETURNING id::text AS map_version_id, status::text AS status
)SQL",
        {target.map_version_id, site_id},
    });
    if (!published ||
        published->get("map_version_id") != target.map_version_id ||
        published->get("status") != "PUBLISHED") {
      throw std::runtime_error(
          "map catalog publication failed while publishing target version");
    }
    result = {target.map_version_id, "PUBLISHED", false};
  });
  return result;
}

std::optional<MapVersionMetadata> PostgresMapRepository::find_version(
    const std::string& site_code, const std::string& version) const {
  require_publish_input(site_code, version);
  const auto row = executor_->query_one({
      "maps.version.find_metadata",
      R"SQL(
SELECT
  mv.id::text AS map_version_id,
  site.code AS site_code,
  mv.version,
  COALESCE(mv.name, '') AS name,
  mv.status::text AS status,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  COALESCE(mv.compiler_version, '') AS compiler_version,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(mv.manifest_artifact_uri, '') AS manifest_artifact_uri,
  COALESCE(mv.rmf_artifact_uri, '') AS rmf_artifact_uri,
  COALESCE(mv.vda_artifact_uri, '') AS vda_artifact_uri,
  COALESCE(mv.ui_artifact_uri, '') AS ui_artifact_uri,
  COALESCE(mv.gazebo_artifact_uri, '') AS gazebo_artifact_uri
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE site.code = $1 AND mv.version = $2
)SQL",
      {site_code, version},
  });
  if (!row || row->get("map_version_id").empty()) {
    return std::nullopt;
  }
  return metadata_from_row(*row);
}

std::optional<MapVersionMetadata> PostgresMapRepository::find_version_by_id(
    const std::string& site_code,
    const std::string& map_version_id) const {
  if (site_code.empty()) {
    throw std::invalid_argument(
        "map version ID lookup requires a site code");
  }
  if (map_version_id.empty()) {
    throw std::invalid_argument(
        "map version ID lookup requires a map version ID");
  }
  const auto row = executor_->query_one({
      "maps.version.find_metadata_by_id",
      R"SQL(
SELECT
  mv.id::text AS map_version_id,
  site.code AS site_code,
  mv.version,
  COALESCE(mv.name, '') AS name,
  mv.status::text AS status,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  COALESCE(mv.compiler_version, '') AS compiler_version,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(mv.manifest_artifact_uri, '') AS manifest_artifact_uri,
  COALESCE(mv.rmf_artifact_uri, '') AS rmf_artifact_uri,
  COALESCE(mv.vda_artifact_uri, '') AS vda_artifact_uri,
  COALESCE(mv.ui_artifact_uri, '') AS ui_artifact_uri,
  COALESCE(mv.gazebo_artifact_uri, '') AS gazebo_artifact_uri
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE site.code = $1 AND mv.id = $2::uuid
)SQL",
      {site_code, map_version_id},
  });
  if (!row || row->get("map_version_id").empty()) {
    return std::nullopt;
  }
  return metadata_from_row(*row);
}

std::vector<MapAuthoringVersion>
PostgresMapRepository::list_authoring_versions(
    const std::string& site_code) const {
  if (site_code.empty()) {
    throw std::invalid_argument(
        "map authoring version list requires a site code");
  }
  const auto rows = executor_->query({
      "maps.authoring.list_versions",
      R"SQL(
SELECT
  mv.id::text AS map_version_id,
  site.code AS site_code,
  mv.version,
  COALESCE(mv.name, '') AS name,
  mv.status::text AS status,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  (mv.source_canonical IS NOT NULL) AS source_available,
  COALESCE(mv.compiler_version, '') AS compiler_version,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(mv.created_by, '') AS created_by,
  to_char(
    mv.created_at AT TIME ZONE 'UTC',
    'YYYY-MM-DD"T"HH24:MI:SS.US"Z"'
  ) AS created_at
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE site.code = $1
  AND mv.source_sha256 IS NOT NULL
ORDER BY mv.created_at DESC, mv.id DESC
)SQL",
      {site_code},
  });

  std::vector<MapAuthoringVersion> versions;
  versions.reserve(rows.size());
  for (const auto& row : rows) {
    auto version = authoring_version_from_row(row);
    if (version.map_version_id.empty() || version.site_code != site_code ||
        version.version.empty() || version.status.empty() ||
        version.created_at.empty()) {
      throw std::runtime_error(
          "map authoring version row is incomplete for site: " + site_code);
    }
    versions.push_back(std::move(version));
  }
  return versions;
}

std::optional<MapAuthoringVersion>
PostgresMapRepository::find_authoring_version(
    const std::string& site_code,
    const std::string& map_version_id) const {
  if (site_code.empty()) {
    throw std::invalid_argument(
        "map authoring version lookup requires a site code");
  }
  if (map_version_id.empty()) {
    throw std::invalid_argument(
        "map authoring version lookup requires a map version ID");
  }
  const auto row = executor_->query_one({
      "maps.authoring.find_version",
      R"SQL(
SELECT
  mv.id::text AS map_version_id,
  site.code AS site_code,
  mv.version,
  COALESCE(mv.name, '') AS name,
  mv.status::text AS status,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  COALESCE(mv.source_canonical, '') AS canonical_source,
  (mv.source_canonical IS NOT NULL) AS source_available,
  COALESCE(mv.compiler_version, '') AS compiler_version,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(mv.created_by, '') AS created_by,
  to_char(
    mv.created_at AT TIME ZONE 'UTC',
    'YYYY-MM-DD"T"HH24:MI:SS.US"Z"'
  ) AS created_at
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE site.code = $1 AND mv.id = $2::uuid
)SQL",
      {site_code, map_version_id},
  });
  if (!row) {
    return std::nullopt;
  }

  auto version = authoring_version_from_row(*row);
  if (version.map_version_id != map_version_id ||
      version.site_code != site_code || version.version.empty() ||
      version.status.empty() || version.created_at.empty()) {
    throw std::runtime_error(
        "map authoring version row is incomplete: " + map_version_id);
  }
  if (version.source_available &&
      (!is_lowercase_sha256(version.source_sha256) ||
       sha256_hex(version.canonical_source) != version.source_sha256)) {
    throw std::runtime_error(
        "map authoring canonical source identity conflict: " +
        map_version_id);
  }
  return version;
}

std::optional<MapVersionMetadata> PostgresMapRepository::find_published(
    const std::string& site_code) const {
  if (site_code.empty()) {
    throw std::invalid_argument("published map lookup requires a site code");
  }
  const auto row = executor_->query_one({
      "maps.version.find_published_metadata",
      R"SQL(
SELECT
  mv.id::text AS map_version_id,
  site.code AS site_code,
  mv.version,
  COALESCE(mv.name, '') AS name,
  mv.status::text AS status,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  COALESCE(mv.compiler_version, '') AS compiler_version,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(mv.manifest_artifact_uri, '') AS manifest_artifact_uri,
  COALESCE(mv.rmf_artifact_uri, '') AS rmf_artifact_uri,
  COALESCE(mv.vda_artifact_uri, '') AS vda_artifact_uri,
  COALESCE(mv.ui_artifact_uri, '') AS ui_artifact_uri,
  COALESCE(mv.gazebo_artifact_uri, '') AS gazebo_artifact_uri
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE site.code = $1 AND mv.status = 'PUBLISHED'
)SQL",
      {site_code},
  });
  if (!row || row->get("map_version_id").empty()) {
    return std::nullopt;
  }
  return metadata_from_row(*row);
}

std::optional<MapRuntimeState> PostgresMapRepository::find_active(
    const std::string& site_code) const {
  if (site_code.empty()) {
    throw std::invalid_argument("active map lookup requires a site code");
  }
  const auto row = executor_->query_one({
      "maps.runtime.find_active",
      R"SQL(
SELECT
  runtime.generation::text AS generation,
  runtime.manifest_sha256::text AS runtime_manifest_sha256,
  COALESCE(runtime.previous_map_version_id::text, '') AS runtime_previous_map_version_id,
  active.id::text AS active_map_version_id,
  site.code AS active_site_code,
  active.version AS active_version,
  COALESCE(active.name, '') AS active_name,
  active.status::text AS active_status,
  COALESCE(active.source_sha256::text, '') AS active_source_sha256,
  COALESCE(active.compiler_version, '') AS active_compiler_version,
  COALESCE(active.manifest_sha256::text, '') AS active_manifest_sha256,
  COALESCE(active.manifest_artifact_uri, '') AS active_manifest_artifact_uri,
  COALESCE(active.rmf_artifact_uri, '') AS active_rmf_artifact_uri,
  COALESCE(active.vda_artifact_uri, '') AS active_vda_artifact_uri,
  COALESCE(active.ui_artifact_uri, '') AS active_ui_artifact_uri,
  COALESCE(active.gazebo_artifact_uri, '') AS active_gazebo_artifact_uri,
  COALESCE(previous.id::text, '') AS previous_map_version_id,
  COALESCE(site.code, '') AS previous_site_code,
  COALESCE(previous.version, '') AS previous_version,
  COALESCE(previous.name, '') AS previous_name,
  COALESCE(previous.status::text, '') AS previous_status,
  COALESCE(previous.source_sha256::text, '') AS previous_source_sha256,
  COALESCE(previous.compiler_version, '') AS previous_compiler_version,
  COALESCE(previous.manifest_sha256::text, '') AS previous_manifest_sha256,
  COALESCE(previous.manifest_artifact_uri, '') AS previous_manifest_artifact_uri,
  COALESCE(previous.rmf_artifact_uri, '') AS previous_rmf_artifact_uri,
  COALESCE(previous.vda_artifact_uri, '') AS previous_vda_artifact_uri,
  COALESCE(previous.ui_artifact_uri, '') AS previous_ui_artifact_uri,
  COALESCE(previous.gazebo_artifact_uri, '') AS previous_gazebo_artifact_uri
FROM site_map_runtime runtime
JOIN sites site ON site.id = runtime.site_id
JOIN map_versions active ON active.id = runtime.active_map_version_id
LEFT JOIN map_versions previous ON previous.id = runtime.previous_map_version_id
WHERE site.code = $1
)SQL",
      {site_code},
  });
  if (!row || row->get("active_map_version_id").empty()) {
    return std::nullopt;
  }
  return runtime_from_row(*row);
}

std::optional<MapMaintenanceWindow>
PostgresMapRepository::find_open_maintenance_window(
    const std::string& site_code) const {
  if (site_code.empty()) {
    throw std::invalid_argument(
        "map maintenance window lookup requires a Site code");
  }
  const auto row = executor_->query_one({
      "maps.maintenance.find_open",
      R"SQL(
SELECT
  maintenance.id::text AS window_id,
  site.code AS site_code,
  maintenance.status,
  maintenance.opened_by,
  maintenance.open_reason,
  maintenance.change_reference,
  to_char(maintenance.opened_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS opened_at,
  COALESCE(maintenance.closed_by, '') AS closed_by,
  COALESCE(maintenance.close_reason, '') AS close_reason,
  COALESCE(maintenance.verification_reference, '') AS verification_reference,
  COALESCE(maintenance.runtime_verification_id::text, '')
    AS runtime_verification_id,
  COALESCE(to_char(maintenance.closed_at AT TIME ZONE 'UTC',
                   'YYYY-MM-DD"T"HH24:MI:SS.US"Z"'), '') AS closed_at
FROM map_maintenance_windows maintenance
JOIN sites site ON site.id = maintenance.site_id
WHERE site.code = $1 AND maintenance.status = 'OPEN'
)SQL",
      {site_code},
  });
  if (!row || row->get("window_id").empty()) {
    return std::nullopt;
  }
  return maintenance_window_from_row(*row);
}

std::vector<MapMaintenanceWindow>
PostgresMapRepository::list_maintenance_windows(
    const std::string& site_code, const std::size_t limit) const {
  if (site_code.empty()) {
    throw std::invalid_argument(
        "map maintenance window list requires a Site code");
  }
  if (limit == 0U || limit > 100U) {
    throw std::invalid_argument(
        "map maintenance window limit must be between 1 and 100");
  }
  const auto rows = executor_->query({
      "maps.maintenance.list_windows",
      R"SQL(
SELECT
  maintenance.id::text AS window_id,
  site.code AS site_code,
  maintenance.status,
  maintenance.opened_by,
  maintenance.open_reason,
  maintenance.change_reference,
  to_char(maintenance.opened_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS opened_at,
  COALESCE(maintenance.closed_by, '') AS closed_by,
  COALESCE(maintenance.close_reason, '') AS close_reason,
  COALESCE(maintenance.verification_reference, '') AS verification_reference,
  COALESCE(maintenance.runtime_verification_id::text, '')
    AS runtime_verification_id,
  COALESCE(to_char(maintenance.closed_at AT TIME ZONE 'UTC',
                   'YYYY-MM-DD"T"HH24:MI:SS.US"Z"'), '') AS closed_at
FROM map_maintenance_windows maintenance
JOIN sites site ON site.id = maintenance.site_id
WHERE site.code = $1
ORDER BY maintenance.opened_at DESC, maintenance.id DESC
LIMIT $2::integer
)SQL",
      {site_code, std::to_string(limit)},
  });
  std::vector<MapMaintenanceWindow> windows;
  windows.reserve(rows.size());
  for (const auto& row : rows) {
    windows.push_back(maintenance_window_from_row(row));
  }
  return windows;
}

MapMaintenanceWindowResult PostgresMapRepository::open_maintenance_window(
    const std::string& site_code, const std::string& actor,
    const std::string& reason, const std::string& change_reference,
    const std::string& idempotency_key,
    const std::string& request_sha256) {
  require_maintenance_request(site_code, actor, reason, change_reference,
                              idempotency_key, request_sha256);
  MapMaintenanceWindowResult result;
  executor_->run_in_transaction([&] {
    const auto site_row = executor_->query_one({
        "maps.maintenance.lock_site",
        R"SQL(
SELECT id::text AS site_id
FROM sites
WHERE code = $1
FOR UPDATE
)SQL",
        {site_code},
    });
    if (!site_row || site_row->get("site_id").empty()) {
      throw MapMaintenanceWindowNotFound(
          "map maintenance Site was not found");
    }
    const auto site_id = site_row->get("site_id");

    const auto replay = executor_->query_one({
        "maps.maintenance.find_open_replay",
        R"SQL(
SELECT
  maintenance.id::text AS window_id,
  site.code AS site_code,
  maintenance.status,
  maintenance.opened_by,
  maintenance.open_reason,
  maintenance.change_reference,
  to_char(maintenance.opened_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS opened_at,
  COALESCE(maintenance.closed_by, '') AS closed_by,
  COALESCE(maintenance.close_reason, '') AS close_reason,
  COALESCE(maintenance.verification_reference, '') AS verification_reference,
  COALESCE(maintenance.runtime_verification_id::text, '')
    AS runtime_verification_id,
  COALESCE(to_char(maintenance.closed_at AT TIME ZONE 'UTC',
                   'YYYY-MM-DD"T"HH24:MI:SS.US"Z"'), '') AS closed_at,
  maintenance.open_request_sha256::text AS request_sha256,
  EXISTS (
    SELECT 1
    FROM map_maintenance_windows gate
    WHERE gate.site_id = maintenance.site_id AND gate.status = 'OPEN'
  ) AS admission_paused
FROM map_maintenance_windows maintenance
JOIN sites site ON site.id = maintenance.site_id
WHERE maintenance.site_id = $1::uuid
  AND maintenance.open_idempotency_key = $2
FOR UPDATE OF maintenance
)SQL",
        {site_id, idempotency_key},
    });
    if (replay && !replay->get("window_id").empty()) {
      if (replay->get("request_sha256") != request_sha256) {
        throw MapMaintenanceIdempotencyConflict(
            "map maintenance open idempotency key has another request");
      }
      result = {maintenance_window_from_row(*replay), true,
                database_boolean(replay->get("admission_paused"))};
      return;
    }

    const auto open = executor_->query_one({
        "maps.maintenance.lock_open_window",
        R"SQL(
SELECT id::text AS window_id
FROM map_maintenance_windows
WHERE site_id = $1::uuid AND status = 'OPEN'
FOR UPDATE
)SQL",
        {site_id},
    });
    if (open && !open->get("window_id").empty()) {
      throw MapMaintenanceWindowConflict(
          "the Site already has an open map maintenance window");
    }

    const auto inserted = executor_->query_one({
        "maps.maintenance.insert_window",
        R"SQL(
WITH inserted AS (
  INSERT INTO map_maintenance_windows (
    site_id, status, opened_by, open_reason, change_reference,
    open_idempotency_key, open_request_sha256
  ) VALUES (
    $1::uuid, 'OPEN', $2, $3, $4, $5, $6
  )
  RETURNING *
)
SELECT
  inserted.id::text AS window_id,
  site.code AS site_code,
  inserted.status,
  inserted.opened_by,
  inserted.open_reason,
  inserted.change_reference,
  to_char(inserted.opened_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS opened_at,
  '' AS closed_by,
  '' AS close_reason,
  '' AS verification_reference,
  '' AS runtime_verification_id,
  '' AS closed_at
FROM inserted
JOIN sites site ON site.id = inserted.site_id
)SQL",
        {site_id, actor, reason, change_reference, idempotency_key,
         request_sha256},
    });
    if (!inserted || inserted->get("window_id").empty()) {
      throw std::runtime_error(
          "map maintenance window insert returned no result");
    }
    result = {maintenance_window_from_row(*inserted), false, true};
  });
  return result;
}

MapMaintenanceWindowResult PostgresMapRepository::close_maintenance_window(
    const std::string& site_code, const std::string& window_id,
    const std::string& actor, const std::string& reason,
    const std::string& verification_reference,
    const std::optional<std::string>& runtime_verification_id,
    const std::optional<MapActiveCatalogIdentity>& expected_active,
    const std::string& idempotency_key,
    const std::string& request_sha256) {
  require_maintenance_request(site_code, actor, reason,
                              verification_reference, idempotency_key,
                              request_sha256);
  require_maintenance_text(window_id, 36U,
                           "map maintenance window ID");
  if (runtime_verification_id) {
    require_maintenance_text(*runtime_verification_id, 36U,
                             "map runtime verification ID");
  }
  if (expected_active) {
    require_catalog_identity(*expected_active, "expected active map");
    if (expected_active->activation_generation <= 0) {
      throw std::invalid_argument(
          "expected active map requires a positive activation generation");
    }
  }

  MapMaintenanceWindowResult result;
  executor_->run_in_transaction([&] {
    const auto site_row = executor_->query_one({
        "maps.maintenance.lock_site",
        R"SQL(
SELECT id::text AS site_id
FROM sites
WHERE code = $1
FOR UPDATE
)SQL",
        {site_code},
    });
    if (!site_row || site_row->get("site_id").empty()) {
      throw MapMaintenanceWindowNotFound(
          "map maintenance Site was not found");
    }
    const auto site_id = site_row->get("site_id");

    const auto replay = executor_->query_one({
        "maps.maintenance.find_close_replay",
        R"SQL(
SELECT
  maintenance.id::text AS window_id,
  site.code AS site_code,
  maintenance.status,
  maintenance.opened_by,
  maintenance.open_reason,
  maintenance.change_reference,
  to_char(maintenance.opened_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS opened_at,
  COALESCE(maintenance.closed_by, '') AS closed_by,
  COALESCE(maintenance.close_reason, '') AS close_reason,
  COALESCE(maintenance.verification_reference, '') AS verification_reference,
  COALESCE(maintenance.runtime_verification_id::text, '')
    AS runtime_verification_id,
  COALESCE(to_char(maintenance.closed_at AT TIME ZONE 'UTC',
                   'YYYY-MM-DD"T"HH24:MI:SS.US"Z"'), '') AS closed_at,
  maintenance.close_request_sha256::text AS request_sha256,
  EXISTS (
    SELECT 1
    FROM map_maintenance_windows gate
    WHERE gate.site_id = maintenance.site_id AND gate.status = 'OPEN'
  ) AS admission_paused
FROM map_maintenance_windows maintenance
JOIN sites site ON site.id = maintenance.site_id
WHERE maintenance.site_id = $1::uuid
  AND maintenance.close_idempotency_key = $2
FOR UPDATE OF maintenance
)SQL",
        {site_id, idempotency_key},
    });
    if (replay && !replay->get("window_id").empty()) {
      if (replay->get("request_sha256") != request_sha256 ||
          replay->get("window_id") != window_id) {
        throw MapMaintenanceIdempotencyConflict(
            "map maintenance close idempotency key has another request");
      }
      result = {maintenance_window_from_row(*replay), true,
                database_boolean(replay->get("admission_paused"))};
      return;
    }

    const auto locked = executor_->query_one({
        "maps.maintenance.lock_window",
        R"SQL(
SELECT id::text AS window_id, status
FROM map_maintenance_windows
WHERE site_id = $1::uuid AND id = $2::uuid
FOR UPDATE
)SQL",
        {site_id, window_id},
    });
    if (!locked || locked->get("window_id").empty()) {
      throw MapMaintenanceWindowNotFound(
          "map maintenance window was not found");
    }
    if (locked->get("status") != "OPEN") {
      throw MapMaintenanceWindowConflict(
          "map maintenance window is already closed");
    }

    const auto active = executor_->query_one({
        "maps.maintenance.lock_active",
        R"SQL(
SELECT
  active.id::text AS map_version_id,
  COALESCE(active.source_sha256::text, '') AS source_sha256,
  COALESCE(active.manifest_sha256::text, '') AS manifest_sha256,
  runtime.generation::text AS activation_generation
FROM site_map_runtime runtime
JOIN map_versions active ON active.id = runtime.active_map_version_id
WHERE runtime.site_id = $1::uuid
FOR UPDATE OF runtime
)SQL",
        {site_id},
    });
    const bool active_present =
        active && !active->get("map_version_id").empty();
    const bool active_matches =
        (!expected_active && !active_present) ||
        (expected_active && active_present &&
         active_identity_matches(*expected_active, *active));
    if (!active_matches) {
      throw MapMaintenanceRuntimePreconditionFailed(
          "map runtime changed before the maintenance window was closed");
    }

    const auto latest_command = executor_->query_one({
        "maps.maintenance.lock_latest_activation_command",
        R"SQL(
SELECT
  command.id::text AS command_id,
  command.target_map_version_id::text AS map_version_id,
  command.target_source_sha256::text AS source_sha256,
  command.target_manifest_sha256::text AS manifest_sha256,
  command.activation_generation::text AS activation_generation
FROM map_activation_commands command
WHERE command.site_id = $1::uuid
  AND command.maintenance_window_id = $2::uuid
ORDER BY command.activation_generation DESC, command.executed_at DESC,
         command.id DESC
LIMIT 1
FOR UPDATE OF command
)SQL",
        {site_id, window_id},
    });
    if (latest_command && !latest_command->get("command_id").empty()) {
      if (!runtime_verification_id || !expected_active || !active_present ||
          !active_identity_matches(*expected_active, *latest_command) ||
          !active_identity_matches(*expected_active, *active)) {
        throw MapMaintenanceRuntimePreconditionFailed(
            "the latest activation command is not verified for the current runtime");
      }
      const auto verification = executor_->query_one({
          "maps.maintenance.lock_runtime_verification",
          R"SQL(
SELECT
  verification.id::text AS verification_id,
  verification.activation_command_id::text AS activation_command_id,
  verification.expected_map_version_id::text AS map_version_id,
  verification.expected_source_sha256::text AS source_sha256,
  verification.expected_manifest_sha256::text AS manifest_sha256,
  verification.expected_activation_generation::text
    AS activation_generation,
  (verification.fresh_until > clock_timestamp())::text AS fresh
FROM map_runtime_verifications verification
WHERE verification.site_id = $1::uuid
  AND verification.maintenance_window_id = $2::uuid
  AND verification.id = $3::uuid
FOR UPDATE OF verification
)SQL",
          {site_id, window_id, *runtime_verification_id},
      });
      if (!verification || verification->get("verification_id").empty() ||
          verification->get("activation_command_id") !=
              latest_command->get("command_id") ||
          !active_identity_matches(*expected_active, *verification)) {
        throw MapMaintenanceRuntimePreconditionFailed(
            "the runtime verification does not match the latest activation command");
      }
      if (!database_boolean(verification->get("fresh"))) {
        throw MapRuntimeVerificationExpired(
            "map runtime verification expired before the maintenance window was closed");
      }
    } else if (runtime_verification_id) {
      throw MapMaintenanceRuntimePreconditionFailed(
          "a runtime verification cannot close a window without an HTTP activation command");
    }

    const auto closed = executor_->query_one({
        "maps.maintenance.close_window",
        R"SQL(
WITH close_clock AS MATERIALIZED (
  SELECT clock_timestamp() AS closed_at
), closed AS (
  UPDATE map_maintenance_windows maintenance
  SET
    status = 'CLOSED',
    closed_by = $3,
    close_reason = $4,
    verification_reference = $5,
    runtime_verification_id = NULLIF($6, '')::uuid,
    closed_at = close_clock.closed_at,
    close_idempotency_key = $7,
    close_request_sha256 = $8,
    updated_at = close_clock.closed_at
  FROM close_clock
  WHERE maintenance.site_id = $1::uuid
    AND maintenance.id = $2::uuid
    AND maintenance.status = 'OPEN'
    AND (
      NULLIF($6, '') IS NULL
      OR EXISTS (
        SELECT 1
        FROM map_runtime_verifications verification
        WHERE verification.site_id = maintenance.site_id
          AND verification.maintenance_window_id = maintenance.id
          AND verification.id = NULLIF($6, '')::uuid
          AND verification.fresh_until > close_clock.closed_at
      )
    )
  RETURNING maintenance.*
)
SELECT
  closed.id::text AS window_id,
  site.code AS site_code,
  closed.status,
  closed.opened_by,
  closed.open_reason,
  closed.change_reference,
  to_char(closed.opened_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS opened_at,
  closed.closed_by,
  closed.close_reason,
  closed.verification_reference,
  COALESCE(closed.runtime_verification_id::text, '')
    AS runtime_verification_id,
  to_char(closed.closed_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS closed_at
FROM closed
JOIN sites site ON site.id = closed.site_id
)SQL",
        {site_id, window_id, actor, reason, verification_reference,
         runtime_verification_id.value_or(""), idempotency_key,
         request_sha256},
    });
    if (!closed || closed->get("window_id").empty()) {
      if (runtime_verification_id) {
        const auto verification = executor_->query_one({
            "maps.maintenance.find_expired_after_close_gate",
            R"SQL(
SELECT
  verification.id::text AS verification_id,
  (verification.fresh_until <= clock_timestamp())::text AS expired
FROM map_runtime_verifications verification
WHERE verification.site_id = $1::uuid
  AND verification.maintenance_window_id = $2::uuid
  AND verification.id = $3::uuid
FOR UPDATE OF verification
)SQL",
            {site_id, window_id, *runtime_verification_id},
        });
        if (verification &&
            !verification->get("verification_id").empty() &&
            database_boolean(verification->get("expired"))) {
          throw MapRuntimeVerificationExpired(
              "map runtime verification expired before the maintenance window was closed");
        }
      }
      throw MapMaintenanceWindowConflict(
          "map maintenance window close lost its OPEN precondition");
    }
    result = {maintenance_window_from_row(*closed), false, false};
  });
  return result;
}

MapMaintenanceBlockers PostgresMapRepository::find_maintenance_blockers(
    const std::string& site_code) const {
  if (site_code.empty()) {
    throw std::invalid_argument(
        "map maintenance blocker lookup requires a Site code");
  }
  const auto row = executor_->query_one({
      "maps.maintenance.find_blockers",
      R"SQL(
WITH selected_site AS (
  SELECT id FROM sites WHERE code = $1
), site_orders AS (
  SELECT DISTINCT orders.id, orders.status::text AS status
  FROM transport_orders orders
  LEFT JOIN map_versions pinned_map ON pinned_map.id = orders.map_version_id
  JOIN locations pickup ON pickup.id = orders.pickup_location_id
  JOIN map_versions pickup_map ON pickup_map.id = pickup.map_version_id
  JOIN locations dropoff ON dropoff.id = orders.dropoff_location_id
  JOIN map_versions dropoff_map ON dropoff_map.id = dropoff.map_version_id
  WHERE pinned_map.site_id = (SELECT id FROM selected_site)
     OR pickup_map.site_id = (SELECT id FROM selected_site)
     OR dropoff_map.site_id = (SELECT id FROM selected_site)
), site_outbox AS (
  SELECT outbox.status
  FROM vda5050_outbox outbox
  JOIN site_orders orders ON orders.id = outbox.order_id
), site_simulations AS (
  SELECT simulation.status::text AS status
  FROM simulations simulation
  JOIN map_versions map ON map.id = simulation.map_version_id
  WHERE map.site_id = (SELECT id FROM selected_site)
)
SELECT
  (SELECT count(*) FROM site_orders WHERE status IN (
    'CREATED', 'ACCEPTED', 'DISPATCHING', 'ASSIGNED', 'EXECUTING',
    'GOING_TO_PICKUP', 'PICKING', 'GOING_TO_DROPOFF', 'DROPPING',
    'PAUSED', 'RECOVERING', 'CANCEL_REQUESTED', 'MANUAL_REQUIRED'
  ))::text AS non_terminal_orders,
  (SELECT count(*) FROM site_outbox WHERE status = 'PENDING')::text
    AS pending_outbox,
  (SELECT count(*) FROM site_outbox WHERE status = 'IN_FLIGHT')::text
    AS in_flight_outbox,
  (SELECT count(*) FROM site_outbox WHERE status = 'FAILED')::text
    AS failed_outbox,
  (SELECT count(*) FROM site_simulations WHERE status = 'STARTING')::text
    AS starting_simulations,
  (SELECT count(*) FROM site_simulations WHERE status = 'RUNNING')::text
    AS running_simulations,
  to_char(statement_timestamp() AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS observed_at
FROM selected_site
)SQL",
      {site_code},
  });
  if (!row) {
    throw MapMaintenanceWindowNotFound(
        "map maintenance Site was not found");
  }
  MapMaintenanceBlockers blockers;
  blockers.non_terminal_orders = parse_non_negative_count(
      row->get("non_terminal_orders"), "non-terminal orders");
  blockers.pending_outbox = parse_non_negative_count(
      row->get("pending_outbox"), "pending outbox");
  blockers.in_flight_outbox = parse_non_negative_count(
      row->get("in_flight_outbox"), "in-flight outbox");
  blockers.failed_outbox = parse_non_negative_count(
      row->get("failed_outbox"), "failed outbox");
  blockers.starting_simulations = parse_non_negative_count(
      row->get("starting_simulations"), "starting simulations");
  blockers.running_simulations = parse_non_negative_count(
      row->get("running_simulations"), "running simulations");
  blockers.observed_at = row->get("observed_at");
  if (blockers.observed_at.empty()) {
    throw std::runtime_error(
        "map maintenance blocker snapshot has no observation time");
  }
  return blockers;
}

std::vector<MapActivationEventRecord>
PostgresMapRepository::list_activation_events(
    const std::string& site_code, const std::size_t limit) const {
  if (site_code.empty()) {
    throw std::invalid_argument(
        "map activation event list requires a Site code");
  }
  if (limit == 0U || limit > 100U) {
    throw std::invalid_argument(
        "map activation event limit must be between 1 and 100");
  }
  const auto rows = executor_->query({
      "maps.maintenance.list_activation_events",
      R"SQL(
SELECT
  event.id::text AS activation_event_id,
  site.code AS site_code,
  event.operation,
  event.mode,
  event.target_map_version_id::text AS target_map_version_id,
  target.version AS target_map_version,
  COALESCE(event.previous_map_version_id::text, '')
    AS previous_map_version_id,
  event.generation::text AS generation,
  event.source_sha256::text AS source_sha256,
  event.compiler_version,
  event.manifest_sha256::text AS manifest_sha256,
  event.activated_by,
  COALESCE(event.reason, '') AS reason,
  to_char(event.created_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS created_at
FROM map_activation_events event
JOIN sites site ON site.id = event.site_id
JOIN map_versions target ON target.id = event.target_map_version_id
WHERE site.code = $1
ORDER BY event.generation DESC, event.created_at DESC, event.id DESC
LIMIT $2::integer
)SQL",
      {site_code, std::to_string(limit)},
  });
  std::vector<MapActivationEventRecord> events;
  events.reserve(rows.size());
  for (const auto& row : rows) {
    events.push_back(activation_event_from_row(row));
  }
  return events;
}

MapRuntimeActivationResult
PostgresMapRepository::activate_maintenance_window(
    const MapBundleIdentity& target, const std::string& activated_by,
    const std::string& reason) {
  return change_active_map(target, activated_by, reason, false);
}

MapRuntimeActivationResult
PostgresMapRepository::rollback_maintenance_window(
    const MapBundleIdentity& explicit_target,
    const std::string& activated_by, const std::string& reason) {
  return change_active_map(explicit_target, activated_by, reason, true);
}

std::optional<MapActivationCommandResult>
PostgresMapRepository::find_activation_command_replay(
    const std::string& site_code, const std::string& idempotency_key,
    const std::string& request_sha256) const {
  require_maintenance_text(site_code, 256U,
                           "map activation command Site code");
  require_maintenance_text(idempotency_key, 128U,
                           "map activation command idempotency key");
  if (!is_lowercase_sha256(request_sha256)) {
    throw std::invalid_argument(
        "map activation command requires a lowercase request SHA-256");
  }
  const auto replay = executor_->query_one({
      "maps.activation_command.find_durable_replay",
      R"SQL(
SELECT
  command.id::text AS command_id,
  command.maintenance_window_id::text AS window_id,
  site.code AS site_code,
  command.operation,
  command.target_map_version_id::text AS target_map_version_id,
  command.target_source_sha256::text AS target_source_sha256,
  command.target_manifest_sha256::text AS target_manifest_sha256,
  COALESCE(command.previous_map_version_id::text, '') AS previous_map_version_id,
  command.activation_event_id::text AS activation_event_id,
  command.activation_generation::text AS activation_generation,
  command.executed_by,
  command.reason,
  command.approval_reference,
  command.request_sha256::text AS request_sha256,
  command.runtime_changed::text AS runtime_changed,
  to_char(command.executed_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS executed_at
FROM map_activation_commands command
JOIN sites site ON site.id = command.site_id
WHERE site.code = $1 AND command.idempotency_key = $2
)SQL",
      {site_code, idempotency_key},
  });
  if (!replay || replay->get("command_id").empty()) {
    return std::nullopt;
  }
  if (replay->get("request_sha256") != request_sha256) {
    throw MapMaintenanceIdempotencyConflict(
        "map activation command idempotency key has another request");
  }
  return activation_command_from_row(*replay, true);
}

std::optional<MapActivationCommandResult>
PostgresMapRepository::find_current_activation_command(
    const std::string& site_code, const std::string& window_id) const {
  require_maintenance_text(site_code, 256U,
                           "map activation command Site code");
  require_maintenance_text(window_id, 36U,
                           "map activation command window ID");
  const auto current = executor_->query_one({
      "maps.activation_command.find_current",
      R"SQL(
SELECT
  command.id::text AS command_id,
  command.maintenance_window_id::text AS window_id,
  site.code AS site_code,
  command.operation,
  command.target_map_version_id::text AS target_map_version_id,
  command.target_source_sha256::text AS target_source_sha256,
  command.target_manifest_sha256::text AS target_manifest_sha256,
  COALESCE(command.previous_map_version_id::text, '') AS previous_map_version_id,
  command.activation_event_id::text AS activation_event_id,
  command.activation_generation::text AS activation_generation,
  command.executed_by,
  command.reason,
  command.approval_reference,
  command.runtime_changed::text AS runtime_changed,
  to_char(command.executed_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS executed_at
FROM map_activation_commands command
JOIN sites site ON site.id = command.site_id
JOIN site_map_runtime runtime
  ON runtime.site_id = command.site_id
 AND runtime.active_map_version_id = command.target_map_version_id
 AND runtime.manifest_sha256 = command.target_manifest_sha256
 AND runtime.generation = command.activation_generation
JOIN map_versions active
  ON active.id = runtime.active_map_version_id
 AND active.site_id = command.site_id
 AND active.source_sha256 = command.target_source_sha256
 AND active.manifest_sha256 = command.target_manifest_sha256
WHERE site.code = $1
  AND command.maintenance_window_id = $2::uuid
ORDER BY command.executed_at DESC, command.id DESC
LIMIT 1
)SQL",
      {site_code, window_id},
  });
  if (!current || current->get("command_id").empty()) {
    return std::nullopt;
  }
  return activation_command_from_row(*current, false);
}

std::optional<MapActivationCommandResult>
PostgresMapRepository::find_latest_activation_command(
    const std::string& site_code, const std::string& window_id) const {
  require_maintenance_text(site_code, 256U,
                           "map activation command Site code");
  require_maintenance_text(window_id, 36U,
                           "map activation command window ID");
  const auto latest = executor_->query_one({
      "maps.activation_command.find_latest_in_window",
      R"SQL(
SELECT
  command.id::text AS command_id,
  command.maintenance_window_id::text AS window_id,
  site.code AS site_code,
  command.operation,
  command.target_map_version_id::text AS target_map_version_id,
  command.target_source_sha256::text AS target_source_sha256,
  command.target_manifest_sha256::text AS target_manifest_sha256,
  COALESCE(command.previous_map_version_id::text, '') AS previous_map_version_id,
  command.activation_event_id::text AS activation_event_id,
  command.activation_generation::text AS activation_generation,
  command.executed_by,
  command.reason,
  command.approval_reference,
  command.runtime_changed::text AS runtime_changed,
  to_char(command.executed_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS executed_at
FROM map_activation_commands command
JOIN sites site ON site.id = command.site_id
WHERE site.code = $1
  AND command.maintenance_window_id = $2::uuid
ORDER BY command.activation_generation DESC, command.executed_at DESC,
         command.id DESC
LIMIT 1
)SQL",
      {site_code, window_id},
  });
  if (!latest || latest->get("command_id").empty()) {
    return std::nullopt;
  }
  return activation_command_from_row(*latest, false);
}

std::optional<MapRuntimeVerificationResult>
PostgresMapRepository::find_runtime_verification_replay(
    const std::string& site_code, const std::string& idempotency_key,
    const std::string& request_sha256) const {
  require_maintenance_text(site_code, 256U,
                           "map runtime verification Site code");
  require_maintenance_text(idempotency_key, 128U,
                           "map runtime verification idempotency key");
  if (!is_lowercase_sha256(request_sha256)) {
    throw std::invalid_argument(
        "map runtime verification requires a lowercase request SHA-256");
  }
  const auto replay = executor_->query_one({
      "maps.runtime_verification.find_durable_replay",
      R"SQL(
SELECT
  verification.id::text AS verification_id,
  verification.maintenance_window_id::text AS window_id,
  verification.activation_command_id::text AS activation_command_id,
  site.code AS site_code,
  verification.expected_map_version_id::text AS expected_map_version_id,
  verification.expected_source_sha256::text AS expected_source_sha256,
  verification.expected_manifest_sha256::text AS expected_manifest_sha256,
  verification.expected_activation_generation::text
    AS expected_activation_generation,
  verification.observed_map_version_id::text AS observed_map_version_id,
  verification.observed_map_version,
  verification.observed_source_sha256::text AS observed_source_sha256,
  verification.observed_compiler_version,
  verification.observed_manifest_sha256::text AS observed_manifest_sha256,
  verification.observed_activation_generation::text
    AS observed_activation_generation,
  verification.map_service_instance_id,
  verification.verified_by,
  verification.reason,
  verification.adapter_evidence_reference,
  verification.request_sha256::text AS request_sha256,
  to_char(verification.verified_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS verified_at,
  verification.freshness_max_age_seconds::text
    AS freshness_max_age_seconds,
  to_char(verification.fresh_until AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS fresh_until,
  (verification.fresh_until > clock_timestamp())::text AS fresh
FROM map_runtime_verifications verification
JOIN sites site ON site.id = verification.site_id
WHERE site.code = $1 AND verification.idempotency_key = $2
)SQL",
      {site_code, idempotency_key},
  });
  if (!replay || replay->get("verification_id").empty()) {
    return std::nullopt;
  }
  if (replay->get("request_sha256") != request_sha256) {
    throw MapMaintenanceIdempotencyConflict(
        "map runtime verification idempotency key has another request");
  }
  return runtime_verification_from_row(*replay, true);
}

MapRuntimeVerificationResult
PostgresMapRepository::record_runtime_verification(
    const std::string& site_code,
    const MapRuntimeVerificationRequest& request) {
  require_runtime_verification_request(site_code, request);
  MapRuntimeVerificationResult result;
  executor_->run_in_transaction([&] {
    const auto site_row = executor_->query_one({
        "maps.runtime_verification.lock_site",
        R"SQL(
SELECT id::text AS site_id
FROM sites
WHERE code = $1
FOR UPDATE
)SQL",
        {site_code},
    });
    if (!site_row || site_row->get("site_id").empty()) {
      throw MapMaintenanceWindowNotFound(
          "map runtime verification Site was not found");
    }
    const auto site_id = site_row->get("site_id");

    const auto replay = executor_->query_one({
        "maps.runtime_verification.find_replay",
        R"SQL(
SELECT
  verification.id::text AS verification_id,
  verification.maintenance_window_id::text AS window_id,
  verification.activation_command_id::text AS activation_command_id,
  site.code AS site_code,
  verification.expected_map_version_id::text AS expected_map_version_id,
  verification.expected_source_sha256::text AS expected_source_sha256,
  verification.expected_manifest_sha256::text AS expected_manifest_sha256,
  verification.expected_activation_generation::text
    AS expected_activation_generation,
  verification.observed_map_version_id::text AS observed_map_version_id,
  verification.observed_map_version,
  verification.observed_source_sha256::text AS observed_source_sha256,
  verification.observed_compiler_version,
  verification.observed_manifest_sha256::text AS observed_manifest_sha256,
  verification.observed_activation_generation::text
    AS observed_activation_generation,
  verification.map_service_instance_id,
  verification.verified_by,
  verification.reason,
  verification.adapter_evidence_reference,
  verification.request_sha256::text AS request_sha256,
  to_char(verification.verified_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS verified_at,
  verification.freshness_max_age_seconds::text
    AS freshness_max_age_seconds,
  to_char(verification.fresh_until AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS fresh_until,
  (verification.fresh_until > clock_timestamp())::text AS fresh
FROM map_runtime_verifications verification
JOIN sites site ON site.id = verification.site_id
WHERE verification.site_id = $1::uuid
  AND verification.idempotency_key = $2
FOR UPDATE OF verification
)SQL",
        {site_id, request.idempotency_key},
    });
    if (replay && !replay->get("verification_id").empty()) {
      if (replay->get("request_sha256") != request.request_sha256) {
        throw MapMaintenanceIdempotencyConflict(
            "map runtime verification idempotency key has another request");
      }
      result = runtime_verification_from_row(*replay, true);
      return;
    }

    const auto window = executor_->query_one({
        "maps.runtime_verification.lock_window",
        R"SQL(
SELECT id::text AS window_id, status
FROM map_maintenance_windows
WHERE site_id = $1::uuid AND id = $2::uuid
FOR UPDATE
)SQL",
        {site_id, request.window_id},
    });
    if (!window || window->get("window_id").empty()) {
      throw MapMaintenanceWindowNotFound(
          "map runtime verification window was not found");
    }
    if (window->get("status") != "OPEN") {
      throw MapMaintenanceRuntimePreconditionFailed(
          "map runtime verification requires the exact OPEN window");
    }

    const auto active = executor_->query_one({
        "maps.runtime_verification.lock_active",
        R"SQL(
SELECT
  site.code AS site_code,
  active.id::text AS map_version_id,
  active.version AS map_version,
  COALESCE(active.source_sha256::text, '') AS source_sha256,
  COALESCE(active.compiler_version, '') AS compiler_version,
  COALESCE(active.manifest_sha256::text, '') AS manifest_sha256,
  runtime.generation::text AS activation_generation
FROM site_map_runtime runtime
JOIN sites site ON site.id = runtime.site_id
JOIN map_versions active ON active.id = runtime.active_map_version_id
WHERE runtime.site_id = $1::uuid
FOR UPDATE OF runtime, active
)SQL",
        {site_id},
    });
    if (!active || active->get("map_version_id").empty() ||
        !active_identity_matches(request.expected_active, *active) ||
        !observed_identity_matches(request.observed, *active)) {
      throw MapMaintenanceRuntimePreconditionFailed(
          "map runtime changed before verification was recorded");
    }

    const auto command = executor_->query_one({
        "maps.runtime_verification.lock_activation_command",
        R"SQL(
SELECT
  command.id::text AS command_id,
  command.maintenance_window_id::text AS window_id,
  command.target_map_version_id::text AS map_version_id,
  command.target_source_sha256::text AS source_sha256,
  command.target_manifest_sha256::text AS manifest_sha256,
  command.activation_generation::text AS activation_generation
FROM map_activation_commands command
WHERE command.site_id = $1::uuid AND command.id = $2::uuid
FOR UPDATE OF command
)SQL",
        {site_id, request.activation_command_id},
    });
    if (!command || command->get("command_id").empty() ||
        command->get("window_id") != request.window_id ||
        !active_identity_matches(request.expected_active, *command)) {
      throw MapMaintenanceRuntimePreconditionFailed(
          "activation command does not match the verified runtime and window");
    }

    const auto inserted = executor_->query_one({
        "maps.runtime_verification.insert",
        R"SQL(
WITH inserted AS (
  INSERT INTO map_runtime_verifications (
    site_id,
    maintenance_window_id,
    activation_command_id,
    expected_map_version_id,
    expected_source_sha256,
    expected_manifest_sha256,
    expected_activation_generation,
    observed_map_version_id,
    observed_map_version,
    observed_source_sha256,
    observed_compiler_version,
    observed_manifest_sha256,
    observed_activation_generation,
    map_service_instance_id,
    verified_by,
    reason,
    adapter_evidence_reference,
    idempotency_key,
    request_sha256,
    freshness_max_age_seconds,
    verified_at,
    fresh_until
  )
  SELECT
    $1::uuid, $2::uuid, $3::uuid, $4::uuid, $5, $6, $7::bigint,
    $8::uuid, $9, $10, $11, $12, $13::bigint, $14, $15, $16, $17,
    $18, $19, $20::integer, verification_clock.verified_at,
    verification_clock.verified_at
      + make_interval(secs => $20::integer)
  FROM (SELECT clock_timestamp() AS verified_at) verification_clock
  RETURNING *
)
SELECT
  inserted.id::text AS verification_id,
  inserted.maintenance_window_id::text AS window_id,
  inserted.activation_command_id::text AS activation_command_id,
  site.code AS site_code,
  inserted.expected_map_version_id::text AS expected_map_version_id,
  inserted.expected_source_sha256::text AS expected_source_sha256,
  inserted.expected_manifest_sha256::text AS expected_manifest_sha256,
  inserted.expected_activation_generation::text
    AS expected_activation_generation,
  inserted.observed_map_version_id::text AS observed_map_version_id,
  inserted.observed_map_version,
  inserted.observed_source_sha256::text AS observed_source_sha256,
  inserted.observed_compiler_version,
  inserted.observed_manifest_sha256::text AS observed_manifest_sha256,
  inserted.observed_activation_generation::text
    AS observed_activation_generation,
  inserted.map_service_instance_id,
  inserted.verified_by,
  inserted.reason,
  inserted.adapter_evidence_reference,
  to_char(inserted.verified_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS verified_at,
  inserted.freshness_max_age_seconds::text AS freshness_max_age_seconds,
  to_char(inserted.fresh_until AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS fresh_until,
  (inserted.fresh_until > clock_timestamp())::text AS fresh
FROM inserted
JOIN sites site ON site.id = inserted.site_id
)SQL",
        {site_id,
         request.window_id,
         request.activation_command_id,
         request.expected_active.map_version_id,
         request.expected_active.source_sha256,
         request.expected_active.manifest_sha256,
         std::to_string(request.expected_active.activation_generation),
         request.observed.map_version_id,
         request.observed.version,
         request.observed.source_sha256,
         request.observed.compiler_version,
         request.observed.manifest_sha256,
         std::to_string(request.observed.activation_generation),
         request.map_service_instance_id,
         request.verified_by,
         request.reason,
         request.adapter_evidence_reference,
         request.idempotency_key,
         request.request_sha256,
         std::to_string(request.freshness_max_age_seconds)},
    });
    if (!inserted || inserted->get("verification_id").empty()) {
      throw std::runtime_error(
          "map runtime verification insert returned no result");
    }
    result = runtime_verification_from_row(*inserted, false);
  });
  return result;
}

std::optional<MapRuntimeVerificationResult>
PostgresMapRepository::find_current_runtime_verification(
    const std::string& site_code) const {
  require_maintenance_text(site_code, 256U,
                           "map runtime verification Site code");
  const auto current = executor_->query_one({
      "maps.runtime_verification.find_current",
      R"SQL(
SELECT
  verification.id::text AS verification_id,
  verification.maintenance_window_id::text AS window_id,
  verification.activation_command_id::text AS activation_command_id,
  site.code AS site_code,
  verification.expected_map_version_id::text AS expected_map_version_id,
  verification.expected_source_sha256::text AS expected_source_sha256,
  verification.expected_manifest_sha256::text AS expected_manifest_sha256,
  verification.expected_activation_generation::text
    AS expected_activation_generation,
  verification.observed_map_version_id::text AS observed_map_version_id,
  verification.observed_map_version,
  verification.observed_source_sha256::text AS observed_source_sha256,
  verification.observed_compiler_version,
  verification.observed_manifest_sha256::text AS observed_manifest_sha256,
  verification.observed_activation_generation::text
    AS observed_activation_generation,
  verification.map_service_instance_id,
  verification.verified_by,
  verification.reason,
  verification.adapter_evidence_reference,
  to_char(verification.verified_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS verified_at,
  verification.freshness_max_age_seconds::text
    AS freshness_max_age_seconds,
  to_char(verification.fresh_until AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS fresh_until,
  (verification.fresh_until > clock_timestamp())::text AS fresh
FROM map_runtime_verifications verification
JOIN sites site ON site.id = verification.site_id
JOIN map_activation_commands command
  ON command.id = verification.activation_command_id
 AND command.site_id = verification.site_id
 AND command.maintenance_window_id = verification.maintenance_window_id
 AND command.target_map_version_id = verification.expected_map_version_id
 AND command.target_source_sha256 = verification.expected_source_sha256
 AND command.target_manifest_sha256 = verification.expected_manifest_sha256
 AND command.activation_generation =
       verification.expected_activation_generation
JOIN site_map_runtime runtime
  ON runtime.site_id = verification.site_id
 AND runtime.active_map_version_id = verification.expected_map_version_id
 AND runtime.manifest_sha256 = verification.expected_manifest_sha256
 AND runtime.generation = verification.expected_activation_generation
JOIN map_versions active
  ON active.id = runtime.active_map_version_id
 AND active.site_id = verification.site_id
 AND active.source_sha256 = verification.expected_source_sha256
 AND active.manifest_sha256 = verification.expected_manifest_sha256
 AND active.version = verification.observed_map_version
 AND active.compiler_version = verification.observed_compiler_version
WHERE site.code = $1
ORDER BY verification.verified_at DESC, verification.id DESC
LIMIT 1
)SQL",
      {site_code},
  });
  if (!current || current->get("verification_id").empty()) {
    return std::nullopt;
  }
  return runtime_verification_from_row(*current, false);
}

std::vector<MapRuntimeVerificationResult>
PostgresMapRepository::list_runtime_verifications(
    const std::string& site_code, const std::size_t limit) const {
  require_maintenance_text(site_code, 256U,
                           "map runtime verification Site code");
  if (limit == 0U || limit > 100U) {
    throw std::invalid_argument(
        "map runtime verification limit must be between 1 and 100");
  }
  const auto rows = executor_->query({
      "maps.runtime_verification.list",
      R"SQL(
SELECT
  verification.id::text AS verification_id,
  verification.maintenance_window_id::text AS window_id,
  verification.activation_command_id::text AS activation_command_id,
  site.code AS site_code,
  verification.expected_map_version_id::text AS expected_map_version_id,
  verification.expected_source_sha256::text AS expected_source_sha256,
  verification.expected_manifest_sha256::text AS expected_manifest_sha256,
  verification.expected_activation_generation::text
    AS expected_activation_generation,
  verification.observed_map_version_id::text AS observed_map_version_id,
  verification.observed_map_version,
  verification.observed_source_sha256::text AS observed_source_sha256,
  verification.observed_compiler_version,
  verification.observed_manifest_sha256::text AS observed_manifest_sha256,
  verification.observed_activation_generation::text
    AS observed_activation_generation,
  verification.map_service_instance_id,
  verification.verified_by,
  verification.reason,
  verification.adapter_evidence_reference,
  to_char(verification.verified_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS verified_at,
  verification.freshness_max_age_seconds::text
    AS freshness_max_age_seconds,
  to_char(verification.fresh_until AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS fresh_until,
  (verification.fresh_until > clock_timestamp())::text AS fresh
FROM map_runtime_verifications verification
JOIN sites site ON site.id = verification.site_id
WHERE site.code = $1
ORDER BY verification.verified_at DESC, verification.id DESC
LIMIT $2::integer
)SQL",
      {site_code, std::to_string(limit)},
  });
  std::vector<MapRuntimeVerificationResult> verifications;
  verifications.reserve(rows.size());
  for (const auto& row : rows) {
    verifications.push_back(runtime_verification_from_row(row, false));
  }
  return verifications;
}

std::optional<MapRuntimeVerificationResult>
PostgresMapRepository::find_runtime_verification_by_id(
    const std::string& site_code,
    const std::string& verification_id) const {
  require_maintenance_text(site_code, 256U,
                           "map runtime verification Site code");
  require_maintenance_text(verification_id, 36U,
                           "map runtime verification ID");
  const auto verification = executor_->query_one({
      "maps.runtime_verification.find_by_id",
      R"SQL(
SELECT
  verification.id::text AS verification_id,
  verification.maintenance_window_id::text AS window_id,
  verification.activation_command_id::text AS activation_command_id,
  site.code AS site_code,
  verification.expected_map_version_id::text AS expected_map_version_id,
  verification.expected_source_sha256::text AS expected_source_sha256,
  verification.expected_manifest_sha256::text AS expected_manifest_sha256,
  verification.expected_activation_generation::text
    AS expected_activation_generation,
  verification.observed_map_version_id::text AS observed_map_version_id,
  verification.observed_map_version,
  verification.observed_source_sha256::text AS observed_source_sha256,
  verification.observed_compiler_version,
  verification.observed_manifest_sha256::text AS observed_manifest_sha256,
  verification.observed_activation_generation::text
    AS observed_activation_generation,
  verification.map_service_instance_id,
  verification.verified_by,
  verification.reason,
  verification.adapter_evidence_reference,
  to_char(verification.verified_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS verified_at,
  verification.freshness_max_age_seconds::text
    AS freshness_max_age_seconds,
  to_char(verification.fresh_until AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS fresh_until,
  (verification.fresh_until > clock_timestamp())::text AS fresh
FROM map_runtime_verifications verification
JOIN sites site ON site.id = verification.site_id
WHERE site.code = $1 AND verification.id = $2::uuid
)SQL",
      {site_code, verification_id},
  });
  if (!verification || verification->get("verification_id").empty()) {
    return std::nullopt;
  }
  return runtime_verification_from_row(*verification, false);
}

MapActivationCommandResult
PostgresMapRepository::execute_activation_command(
    const MapBundleIdentity& target,
    const MapActivationCommandRequest& command) {
  require_activation_command_request(target, command);
  MapActivationCommandResult result;
  static_cast<void>(change_active_map(
      target, command.executed_by, command.reason,
      command.operation == "ROLLBACK", &command, &result));
  return result;
}

MapRuntimeActivationResult PostgresMapRepository::change_active_map(
    const MapBundleIdentity& target, const std::string& activated_by,
    const std::string& reason, const bool rollback,
    const MapActivationCommandRequest* command,
    MapActivationCommandResult* command_result) {
  require_bundle_input(target, activated_by);
  if ((command == nullptr) != (command_result == nullptr)) {
    throw std::invalid_argument(
        "map activation command request and result must be paired");
  }

  MapRuntimeActivationResult result;
  executor_->run_in_transaction([&] {
    // Admission writers acquire a RowExclusive table lock before their Site
    // gate trigger takes a row lock. Take the conflicting table locks first so
    // activation never holds the Site row while waiting behind such a writer.
    executor_->execute({
        "maps.runtime.lock_maintenance_tables",
        R"SQL(
LOCK TABLE transport_orders, vda5050_outbox, simulations IN SHARE MODE
)SQL",
        {},
    });

    const auto site_row = executor_->query_one({
        "maps.runtime.lock_site",
        R"SQL(
SELECT id::text AS site_id
FROM sites
WHERE code = $1
FOR UPDATE
)SQL",
        {target.site_code},
    });
    if (!site_row || site_row->get("site_id").empty()) {
      throw std::runtime_error("map site not found: " + target.site_code);
    }
    const std::string site_id = site_row->get("site_id");

    if (command) {
      const auto replay = executor_->query_one({
          "maps.activation_command.find_replay",
          R"SQL(
SELECT
  command.id::text AS command_id,
  command.maintenance_window_id::text AS window_id,
  site.code AS site_code,
  command.operation,
  command.target_map_version_id::text AS target_map_version_id,
  command.target_source_sha256::text AS target_source_sha256,
  command.target_manifest_sha256::text AS target_manifest_sha256,
  COALESCE(command.previous_map_version_id::text, '') AS previous_map_version_id,
  command.activation_event_id::text AS activation_event_id,
  command.activation_generation::text AS activation_generation,
  command.executed_by,
  command.reason,
  command.approval_reference,
  command.request_sha256::text AS request_sha256,
  command.runtime_changed::text AS runtime_changed,
  to_char(command.executed_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS executed_at
FROM map_activation_commands command
JOIN sites site ON site.id = command.site_id
WHERE command.site_id = $1::uuid AND command.idempotency_key = $2
FOR UPDATE OF command
)SQL",
          {site_id, command->idempotency_key},
      });
      if (replay && !replay->get("command_id").empty()) {
        if (replay->get("request_sha256") != command->request_sha256) {
          throw MapMaintenanceIdempotencyConflict(
              "map activation command idempotency key has another request");
        }
        *command_result = activation_command_from_row(*replay, true);
        result = {MapRuntimeState{}, command_result->activation_event_id,
                  command_result->operation, true};
        return;
      }
    }

    const auto maintenance_window = executor_->query_one({
        "maps.runtime.require_open_maintenance_window",
        R"SQL(
SELECT id::text AS window_id
FROM map_maintenance_windows
WHERE site_id = $1::uuid
  AND ($2 = '' OR id = NULLIF($2, '')::uuid)
  AND status = 'OPEN'
FOR UPDATE
)SQL",
        {site_id, command ? command->window_id : ""},
    });
    if (!maintenance_window ||
        maintenance_window->get("window_id").empty()) {
      if (command) {
        throw MapMaintenanceWindowNotFound(
            "the exact OPEN map maintenance window was not found");
      }
      throw std::runtime_error(
          "map activation requires an open maintenance window: " +
          target.site_code);
    }

    if (!command) {
      const auto existing_command = executor_->query_one({
          "maps.runtime.find_window_activation_command",
          R"SQL(
SELECT command.id::text AS command_id
FROM map_activation_commands command
WHERE command.site_id = $1::uuid
  AND command.maintenance_window_id = $2::uuid
ORDER BY command.executed_at DESC, command.id DESC
LIMIT 1
FOR SHARE OF command
)SQL",
          {site_id, maintenance_window->get("window_id")},
      });
      if (existing_command &&
          !existing_command->get("command_id").empty()) {
        throw std::runtime_error(
            "direct CLI map activation is disabled after an HTTP activation "
            "command has executed in the open maintenance window");
      }
    }

    const auto target_row = executor_->query_one({
        "maps.runtime.lock_target_version",
        R"SQL(
SELECT
  mv.id::text AS map_version_id,
  site.code AS site_code,
  mv.version,
  COALESCE(mv.name, '') AS name,
  mv.status::text AS status,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  COALESCE(mv.compiler_version, '') AS compiler_version,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(mv.manifest_artifact_uri, '') AS manifest_artifact_uri,
  COALESCE(mv.rmf_artifact_uri, '') AS rmf_artifact_uri,
  COALESCE(mv.vda_artifact_uri, '') AS vda_artifact_uri,
  COALESCE(mv.ui_artifact_uri, '') AS ui_artifact_uri,
  COALESCE(mv.gazebo_artifact_uri, '') AS gazebo_artifact_uri
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE site.id = $1::uuid AND mv.id = $2::uuid
FOR UPDATE OF mv
)SQL",
        {site_id, target.map_version_id},
    });
    if (!target_row || target_row->get("map_version_id").empty()) {
      if (command) {
        throw MapActivationTargetNotFound(
            "map activation command target was not found");
      }
      throw std::runtime_error("map version not found: " +
                               map_identity(target.site_code, target.version));
    }
    MapVersionMetadata target_metadata = metadata_from_row(*target_row);
    try {
      require_bundle_matches(target, target_metadata);
    } catch (const std::runtime_error&) {
      if (command) {
        throw MapActivationTargetPreconditionFailed(
            "map activation command target identity changed");
      }
      throw;
    }

    const auto runtime_row = executor_->query_one({
        "maps.runtime.find_for_update",
        R"SQL(
SELECT
  runtime.generation::text AS generation,
  runtime.manifest_sha256::text AS runtime_manifest_sha256,
  COALESCE(runtime.previous_map_version_id::text, '') AS runtime_previous_map_version_id,
  active.id::text AS active_map_version_id,
  site.code AS active_site_code,
  active.version AS active_version,
  COALESCE(active.name, '') AS active_name,
  active.status::text AS active_status,
  COALESCE(active.source_sha256::text, '') AS active_source_sha256,
  COALESCE(active.compiler_version, '') AS active_compiler_version,
  COALESCE(active.manifest_sha256::text, '') AS active_manifest_sha256,
  COALESCE(active.manifest_artifact_uri, '') AS active_manifest_artifact_uri,
  COALESCE(active.rmf_artifact_uri, '') AS active_rmf_artifact_uri,
  COALESCE(active.vda_artifact_uri, '') AS active_vda_artifact_uri,
  COALESCE(active.ui_artifact_uri, '') AS active_ui_artifact_uri,
  COALESCE(active.gazebo_artifact_uri, '') AS active_gazebo_artifact_uri,
  COALESCE(previous.id::text, '') AS previous_map_version_id,
  COALESCE(site.code, '') AS previous_site_code,
  COALESCE(previous.version, '') AS previous_version,
  COALESCE(previous.name, '') AS previous_name,
  COALESCE(previous.status::text, '') AS previous_status,
  COALESCE(previous.source_sha256::text, '') AS previous_source_sha256,
  COALESCE(previous.compiler_version, '') AS previous_compiler_version,
  COALESCE(previous.manifest_sha256::text, '') AS previous_manifest_sha256,
  COALESCE(previous.manifest_artifact_uri, '') AS previous_manifest_artifact_uri,
  COALESCE(previous.rmf_artifact_uri, '') AS previous_rmf_artifact_uri,
  COALESCE(previous.vda_artifact_uri, '') AS previous_vda_artifact_uri,
  COALESCE(previous.ui_artifact_uri, '') AS previous_ui_artifact_uri,
  COALESCE(previous.gazebo_artifact_uri, '') AS previous_gazebo_artifact_uri
FROM site_map_runtime runtime
JOIN sites site ON site.id = runtime.site_id
JOIN map_versions active ON active.id = runtime.active_map_version_id
LEFT JOIN map_versions previous ON previous.id = runtime.previous_map_version_id
WHERE runtime.site_id = $1::uuid
FOR UPDATE OF runtime
)SQL",
        {site_id},
    });

    std::optional<MapRuntimeState> current;
    if (runtime_row && !runtime_row->get("active_map_version_id").empty()) {
      current = runtime_from_row(*runtime_row);
      if (current->active.map_version_id == target.map_version_id &&
          current->active.manifest_sha256 != target.manifest_sha256) {
        if (command) {
          throw MapActivationTargetPreconditionFailed(
              "active target identity no longer matches the approved command");
        }
        throw std::runtime_error(
            "active map version has a different manifest identity: " +
            map_identity(target.site_code, target.version));
      }
    }

    if (command && !active_identity_matches(command->expected_active, current)) {
      throw MapMaintenanceRuntimePreconditionFailed(
          "map runtime changed after the activation command was approved");
    }

    std::optional<MapVersionMetadata> current_published;
    if (command) {
      const auto published_row = executor_->query_one({
          "maps.activation_command.lock_published",
          R"SQL(
SELECT
  mv.id::text AS map_version_id,
  site.code AS site_code,
  mv.version,
  COALESCE(mv.name, '') AS name,
  mv.status::text AS status,
  COALESCE(mv.source_sha256::text, '') AS source_sha256,
  COALESCE(mv.compiler_version, '') AS compiler_version,
  COALESCE(mv.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(mv.manifest_artifact_uri, '') AS manifest_artifact_uri,
  COALESCE(mv.rmf_artifact_uri, '') AS rmf_artifact_uri,
  COALESCE(mv.vda_artifact_uri, '') AS vda_artifact_uri,
  COALESCE(mv.ui_artifact_uri, '') AS ui_artifact_uri,
  COALESCE(mv.gazebo_artifact_uri, '') AS gazebo_artifact_uri
FROM map_versions mv
JOIN sites site ON site.id = mv.site_id
WHERE mv.site_id = $1::uuid AND mv.status = 'PUBLISHED'
FOR UPDATE OF mv
)SQL",
          {site_id},
      });
      if (published_row && !published_row->get("map_version_id").empty()) {
        current_published = metadata_from_row(*published_row);
      }
      if (!catalog_identity_matches(command->expected_published,
                                    current_published)) {
        throw MapActivationPublishedPreconditionFailed(
            "published map changed after the activation command was approved");
      }
      if (rollback &&
          (!current || !current->previous ||
           current->previous->map_version_id != target.map_version_id ||
           current->previous->source_sha256 != target.source_sha256 ||
           current->previous->manifest_sha256 != target.manifest_sha256)) {
        throw MapActivationTargetPreconditionFailed(
            "rollback target is no longer the exact previous runtime map");
      }
    }

    const bool exact_active_replay =
        current && runtime_identity_matches(*current, target);
    if (exact_active_replay && target_metadata.status == "PUBLISHED") {
      if (command) {
        throw MapActivationCommandConflict(
            "the approved activation target is already active");
      }
      const std::string operation = rollback ? "ROLLBACK" : "ACTIVATE";
      const auto event_row = executor_->query_one({
          "maps.activation.find_replay_event",
          R"SQL(
SELECT id::text AS event_id
FROM map_activation_events
WHERE site_id = $1::uuid
  AND target_map_version_id = $2::uuid
  AND generation = $3::bigint
  AND operation = $4
ORDER BY created_at DESC, id DESC
LIMIT 1
)SQL",
          {site_id, target.map_version_id,
           std::to_string(current->generation), operation},
      });
      if (!event_row || event_row->get("event_id").empty()) {
        throw std::runtime_error(
            "active map runtime is missing its activation ledger event: " +
            map_identity(target.site_code, target.version));
      }
      result = {*current, event_row->get("event_id"), operation, true};
      return;
    }

    if ((!rollback && target_metadata.status != "PUBLISHED") ||
        (rollback && target_metadata.status != "ARCHIVED")) {
      if (command) {
        throw MapActivationCommandConflict(
            std::string("map version cannot be ") +
            (rollback ? "rolled back" : "activated") +
            " from its current catalog status");
      }
      throw std::runtime_error(
          std::string("map version cannot be ") +
          (rollback ? "rolled back" : "activated") + " from status " +
          target_metadata.status + ": " +
          map_identity(target.site_code, target.version));
    }

    const auto blockers = executor_->query_one({
        "maps.runtime.find_maintenance_blockers",
        R"SQL(
SELECT
  EXISTS (
    SELECT 1
    FROM transport_orders orders
    WHERE orders.status::text IN (
      'CREATED', 'ACCEPTED', 'DISPATCHING', 'ASSIGNED', 'EXECUTING',
      'GOING_TO_PICKUP', 'PICKING', 'GOING_TO_DROPOFF', 'DROPPING',
      'PAUSED', 'RECOVERING', 'CANCEL_REQUESTED', 'MANUAL_REQUIRED'
    )
      AND (
        EXISTS (
          SELECT 1
          FROM locations location
          JOIN map_versions location_map
            ON location_map.id = location.map_version_id
          WHERE location.id IN (
            orders.pickup_location_id, orders.dropoff_location_id
          )
            AND location_map.site_id = $1::uuid
        )
        OR EXISTS (
          SELECT 1
          FROM map_versions pinned_map
          WHERE pinned_map.id = orders.map_version_id
            AND pinned_map.site_id = $1::uuid
        )
      )
  ) AS has_non_terminal_orders,
  EXISTS (
    SELECT 1
    FROM vda5050_outbox outbox
    JOIN transport_orders orders ON orders.id = outbox.order_id
    WHERE outbox.status IN ('PENDING', 'IN_FLIGHT', 'FAILED')
      AND (
        EXISTS (
          SELECT 1
          FROM locations location
          JOIN map_versions location_map
            ON location_map.id = location.map_version_id
          WHERE location.id IN (
            orders.pickup_location_id, orders.dropoff_location_id
          )
            AND location_map.site_id = $1::uuid
        )
        OR EXISTS (
          SELECT 1
          FROM map_versions pinned_map
          WHERE pinned_map.id = orders.map_version_id
            AND pinned_map.site_id = $1::uuid
        )
      )
  ) AS has_pending_outbox,
  EXISTS (
    SELECT 1
    FROM simulations simulation
    JOIN map_versions simulation_map
      ON simulation_map.id = simulation.map_version_id
    WHERE simulation_map.site_id = $1::uuid
      AND simulation.status IN ('STARTING', 'RUNNING')
  ) AS has_running_simulations
)SQL",
        {site_id},
    });
    if (!blockers) {
      throw std::runtime_error(
          "map activation maintenance blocker query returned no result");
    }
    if (database_boolean(blockers->get("has_non_terminal_orders"))) {
      if (command) {
        throw MapActivationCommandConflict(
            "map activation command is blocked by non-terminal orders");
      }
      throw std::runtime_error(
          "map activation blocked by non-terminal transport orders");
    }
    if (database_boolean(blockers->get("has_pending_outbox"))) {
      if (command) {
        throw MapActivationCommandConflict(
            "map activation command is blocked by pending outbox delivery");
      }
      throw std::runtime_error(
          "map activation blocked by pending VDA5050 outbox delivery");
    }
    if (database_boolean(blockers->get("has_running_simulations"))) {
      if (command) {
        throw MapActivationCommandConflict(
            "map activation command is blocked by a running simulation");
      }
      throw std::runtime_error(
          "map activation blocked by a running simulation");
    }

    const bool changes_runtime = !exact_active_replay;
    std::int64_t generation = 1;
    if (current) {
      generation = current->generation;
      if (changes_runtime) {
        if (generation == std::numeric_limits<std::int64_t>::max()) {
          throw std::runtime_error("map runtime generation is exhausted");
        }
        ++generation;
      }
    }

    if (rollback) {
      executor_->execute({
          "maps.runtime.archive_published_for_rollback",
          R"SQL(
UPDATE map_versions
SET status = 'ARCHIVED', updated_at = now()
WHERE site_id = $1::uuid
  AND status = 'PUBLISHED'
  AND id <> $2::uuid
)SQL",
          {site_id, target.map_version_id},
      });
      executor_->execute({
          "maps.runtime.publish_rollback_target",
          R"SQL(
UPDATE map_versions
SET
  status = 'PUBLISHED',
  published_at = now(),
  updated_at = now()
WHERE id = $1::uuid AND site_id = $2::uuid AND status = 'ARCHIVED'
)SQL",
          {target.map_version_id, site_id},
      });
      target_metadata.status = "PUBLISHED";
    }

    MapRuntimeState next;
    next.active = target_metadata;
    next.generation = generation;
    if (changes_runtime && current) {
      next.previous = current->active;
      if (rollback) {
        next.previous->status = "ARCHIVED";
      }
    } else if (current) {
      next.previous = current->previous;
    }

    const std::string operation = rollback ? "ROLLBACK" : "ACTIVATE";
    const std::string previous_event_version_id =
        current ? current->active.map_version_id : "";
    const auto event_row = executor_->query_one({
        "maps.activation.insert_event",
        R"SQL(
INSERT INTO map_activation_events (
  site_id,
  operation,
  mode,
  target_map_version_id,
  previous_map_version_id,
  generation,
  source_sha256,
  compiler_version,
  manifest_sha256,
  activated_by,
  reason
) VALUES (
  $1::uuid,
  $2,
  'MAINTENANCE_WINDOW',
  $3::uuid,
  NULLIF($4, '')::uuid,
  $5::bigint,
  $6,
  $7,
  $8,
  $9,
  NULLIF($10, '')
)
RETURNING id::text AS event_id
)SQL",
        {site_id, operation, target.map_version_id,
         previous_event_version_id, std::to_string(generation),
         target.source_sha256, target.compiler_version,
         target.manifest_sha256, activated_by, reason},
    });
    if (!event_row || event_row->get("event_id").empty()) {
      throw std::runtime_error("map activation ledger insert failed");
    }

    const std::string previous_runtime_version_id =
        next.previous ? next.previous->map_version_id : "";
    executor_->execute({
        "maps.runtime.upsert_active",
        R"SQL(
INSERT INTO site_map_runtime (
  site_id,
  active_map_version_id,
  previous_map_version_id,
  generation,
  manifest_sha256,
  activated_at,
  updated_at
) VALUES (
  $1::uuid,
  $2::uuid,
  NULLIF($3, '')::uuid,
  $4::bigint,
  $5,
  now(),
  now()
)
ON CONFLICT (site_id) DO UPDATE SET
  active_map_version_id = EXCLUDED.active_map_version_id,
  previous_map_version_id = EXCLUDED.previous_map_version_id,
  generation = EXCLUDED.generation,
  manifest_sha256 = EXCLUDED.manifest_sha256,
  activated_at = EXCLUDED.activated_at,
  updated_at = now()
)SQL",
        {site_id, target.map_version_id, previous_runtime_version_id,
         std::to_string(generation), target.manifest_sha256},
    });

    if (command) {
      const std::string expected_active_id =
          command->expected_active
              ? command->expected_active->map_version_id
              : "";
      const std::string expected_active_source =
          command->expected_active ? command->expected_active->source_sha256
                                   : "";
      const std::string expected_active_manifest =
          command->expected_active ? command->expected_active->manifest_sha256
                                   : "";
      const std::string expected_active_generation =
          command->expected_active
              ? std::to_string(
                    command->expected_active->activation_generation)
              : "";
      const std::string expected_published_id =
          command->expected_published
              ? command->expected_published->map_version_id
              : "";
      const std::string expected_published_source =
          command->expected_published
              ? command->expected_published->source_sha256
              : "";
      const std::string expected_published_manifest =
          command->expected_published
              ? command->expected_published->manifest_sha256
              : "";
      const auto inserted_command = executor_->query_one({
          "maps.activation_command.insert",
          R"SQL(
WITH inserted AS (
  INSERT INTO map_activation_commands (
    site_id,
    maintenance_window_id,
    operation,
    target_map_version_id,
    target_source_sha256,
    target_manifest_sha256,
    expected_active_map_version_id,
    expected_active_source_sha256,
    expected_active_manifest_sha256,
    expected_activation_generation,
    expected_published_map_version_id,
    expected_published_source_sha256,
    expected_published_manifest_sha256,
    previous_map_version_id,
    activation_event_id,
    activation_generation,
    executed_by,
    reason,
    approval_reference,
    idempotency_key,
    request_sha256,
    runtime_changed
  ) VALUES (
    $1::uuid, $2::uuid, $3, $4::uuid, $5, $6,
    NULLIF($7, '')::uuid, NULLIF($8, ''), NULLIF($9, ''),
    NULLIF($10, '')::bigint,
    NULLIF($11, '')::uuid, NULLIF($12, ''), NULLIF($13, ''),
    NULLIF($14, '')::uuid, $15::uuid, $16::bigint, $17, $18, $19,
    $20, $21, true
  )
  RETURNING *
)
SELECT
  inserted.id::text AS command_id,
  inserted.maintenance_window_id::text AS window_id,
  site.code AS site_code,
  inserted.operation,
  inserted.target_map_version_id::text AS target_map_version_id,
  inserted.target_source_sha256::text AS target_source_sha256,
  inserted.target_manifest_sha256::text AS target_manifest_sha256,
  COALESCE(inserted.previous_map_version_id::text, '') AS previous_map_version_id,
  inserted.activation_event_id::text AS activation_event_id,
  inserted.activation_generation::text AS activation_generation,
  inserted.executed_by,
  inserted.reason,
  inserted.approval_reference,
  inserted.runtime_changed::text AS runtime_changed,
  to_char(inserted.executed_at AT TIME ZONE 'UTC',
          'YYYY-MM-DD"T"HH24:MI:SS.US"Z"') AS executed_at
FROM inserted
JOIN sites site ON site.id = inserted.site_id
)SQL",
          {site_id,
           command->window_id,
           operation,
           target.map_version_id,
           target.source_sha256,
           target.manifest_sha256,
           expected_active_id,
           expected_active_source,
           expected_active_manifest,
           expected_active_generation,
           expected_published_id,
           expected_published_source,
           expected_published_manifest,
           previous_event_version_id,
           event_row->get("event_id"),
           std::to_string(generation),
           command->executed_by,
           command->reason,
           command->approval_reference,
           command->idempotency_key,
           command->request_sha256},
      });
      if (!inserted_command || inserted_command->get("command_id").empty()) {
        throw std::runtime_error(
            "map activation command ledger insert failed");
      }
      *command_result =
          activation_command_from_row(*inserted_command, false);
    }

    result = {std::move(next), event_row->get("event_id"), operation, false};
  });
  return result;
}

}  // namespace amr
