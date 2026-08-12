#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

#include "amr/http_server.hpp"
#include "amr/http_client.hpp"
#include "amr/libpq_sql_executor.hpp"
#include "amr/map_activation_http_service.hpp"
#include "amr/map_compiler.hpp"
#include "amr/map_runtime_verification_workflow.hpp"
#include "amr/runtime_map.hpp"

namespace {

namespace fs = std::filesystem;

std::string required_environment(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr || std::string(value).empty()) {
    throw std::invalid_argument(std::string(name) + " is required");
  }
  return value;
}

std::string environment_or(const char* name, const std::string& fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || std::string(value).empty()) {
    return fallback;
  }
  return value;
}

int environment_int_or(const char* name, const int fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || std::string(value).empty()) {
    return fallback;
  }
  const std::string text(value);
  std::size_t parsed{};
  const auto result = std::stoi(text, &parsed);
  if (parsed != text.size()) {
    throw std::invalid_argument(std::string(name) + " must be an integer");
  }
  return result;
}

fs::path canonical_regular_file(const std::string& configured) {
  std::error_code error;
  const auto result = fs::canonical(fs::path(configured), error);
  if (error || !fs::is_regular_file(result)) {
    throw std::runtime_error("map artifact is not a regular file");
  }
  return result;
}

bool lowercase_sha256(const std::string& value) {
  return value.size() == 64U &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           return (character >= '0' && character <= '9') ||
                  (character >= 'a' && character <= 'f');
         });
}

bool safe_audit_text(const std::string& value, const std::size_t maximum) {
  return !value.empty() && value.size() <= maximum &&
         std::none_of(value.begin(), value.end(), [](const char character) {
           const auto byte = static_cast<unsigned char>(character);
           return byte < 0x20U || byte == 0x7fU;
         });
}

bool matches_active_fence(
    const amr::MapRuntimeState& runtime,
    const amr::MapActiveCatalogIdentity& expected) {
  return runtime.active.map_version_id == expected.map_version_id &&
         runtime.active.source_sha256 == expected.source_sha256 &&
         runtime.active.manifest_sha256 == expected.manifest_sha256 &&
         runtime.generation == expected.activation_generation;
}

void verify_runtime_artifact(const amr::MapVersionMetadata& metadata,
                             const std::string& configured_site_code) {
  try {
    const bool compiled_status =
        metadata.status == "VALIDATED" || metadata.status == "PUBLISHED" ||
        metadata.status == "ARCHIVED";
    if (metadata.site_code != configured_site_code ||
        metadata.map_version_id.empty() || metadata.version.empty() ||
        !compiled_status || !lowercase_sha256(metadata.source_sha256) ||
        metadata.compiler_version != amr::kMapCompilerVersion ||
        !lowercase_sha256(metadata.manifest_sha256) ||
        metadata.artifacts.manifest.empty() || metadata.artifacts.rmf.empty() ||
        metadata.artifacts.vda5050.empty() || metadata.artifacts.ui.empty() ||
        metadata.artifacts.gazebo.empty()) {
      throw std::runtime_error("map artifact metadata is incomplete");
    }

    const auto bundle =
        amr::load_runtime_map_bundle(metadata.artifacts.manifest);
    if (bundle.site_code != metadata.site_code ||
        bundle.map_version != metadata.version ||
        bundle.source_sha256 != metadata.source_sha256 ||
        bundle.compiler_version != metadata.compiler_version ||
        bundle.manifest_sha256 != metadata.manifest_sha256 ||
        fs::canonical(bundle.artifacts.manifest) !=
            canonical_regular_file(metadata.artifacts.manifest) ||
        fs::canonical(bundle.artifacts.rmf_nav_graph) !=
            canonical_regular_file(metadata.artifacts.rmf) ||
        fs::canonical(bundle.artifacts.vda5050_mapping) !=
            canonical_regular_file(metadata.artifacts.vda5050) ||
        fs::canonical(bundle.artifacts.ui_map) !=
            canonical_regular_file(metadata.artifacts.ui) ||
        fs::canonical(bundle.artifacts.gazebo_world) !=
            canonical_regular_file(metadata.artifacts.gazebo)) {
      throw std::runtime_error(
          "map artifact identity does not match catalog metadata");
    }
  } catch (const amr::MapActivationArtifactIntegrity&) {
    throw;
  } catch (const std::exception&) {
    throw amr::MapActivationArtifactIntegrity(
        "Strict map artifact verification failed");
  }
}

amr::MapBundleIdentity bundle_identity(
    const amr::MapVersionMetadata& metadata) {
  return {metadata.site_code,
          metadata.map_version_id,
          metadata.version,
          metadata.source_sha256,
          metadata.compiler_version,
          metadata.manifest_sha256,
          metadata.artifacts};
}

}  // namespace

int main() {
  try {
#ifdef AMR_SCHEDULER_HAS_LIBPQ
    const auto site_code = required_environment("MAP_SITE_CODE");
    const auto auth_config =
        required_environment("MAP_ACTIVATION_AUTH_CONFIG_JSON");
    const auto map_service_base_url = environment_or(
        "MAP_RUNTIME_MAP_SERVICE_BASE_URL", "http://127.0.0.1:8084");
    const auto map_service_instance_id = environment_or(
        "MAP_RUNTIME_MAP_SERVICE_INSTANCE_ID", "map-service-primary");
    const auto verification_timeout_ms =
        environment_int_or("MAP_RUNTIME_VERIFICATION_TIMEOUT_MS", 3000);
    const auto verification_max_age_seconds =
        environment_int_or("MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS", 300);
    if (!safe_audit_text(map_service_instance_id, 256U)) {
      throw std::invalid_argument(
          "MAP_RUNTIME_MAP_SERVICE_INSTANCE_ID must be 1..256 bytes without control characters");
    }
    if (verification_timeout_ms < 100 || verification_timeout_ms > 10000) {
      throw std::invalid_argument(
          "MAP_RUNTIME_VERIFICATION_TIMEOUT_MS must be between 100 and 10000");
    }
    if (verification_max_age_seconds < 30 ||
        verification_max_age_seconds > 3600) {
      throw std::invalid_argument(
          "MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS must be between 30 and 3600");
    }
    amr::SimpleHttpClient map_service_client(
        map_service_base_url, verification_timeout_ms, 64U * 1024U);
    const amr::MapRuntimeVerificationWorkflow verification_workflow;
    amr::PostgresMapRepository repository(amr::make_libpq_sql_executor(
        amr::LibpqConnectionConfig::from_environment()));

    amr::MapActivationOperations operations;
    operations.find_open_window = [&repository, &site_code] {
      return repository.find_open_maintenance_window(site_code);
    };
    operations.list_windows = [&repository, &site_code](
                                  const std::size_t limit) {
      return repository.list_maintenance_windows(site_code, limit);
    };
    operations.open_window =
        [&repository, &site_code](const std::string& actor,
                                  const std::string& reason,
                                  const std::string& change_reference,
                                  const std::string& idempotency_key,
                                  const std::string& request_sha256) {
          return repository.open_maintenance_window(
              site_code, actor, reason, change_reference, idempotency_key,
              request_sha256);
        };
    operations.close_window =
        [&repository, &site_code](
            const std::string& window_id, const std::string& actor,
            const std::string& reason,
            const std::string& verification_reference,
            const std::optional<std::string>& runtime_verification_id,
            const std::optional<amr::MapActiveCatalogIdentity>& expected_active,
            const std::string& idempotency_key,
            const std::string& request_sha256) {
          return repository.close_maintenance_window(
              site_code, window_id, actor, reason, verification_reference,
              runtime_verification_id, expected_active, idempotency_key,
              request_sha256);
        };
    operations.find_active = [&repository, &site_code] {
      return repository.find_active(site_code);
    };
    operations.find_current_published = [&repository, &site_code] {
      return repository.find_published(site_code);
    };
    operations.find_blockers = [&repository, &site_code] {
      return repository.find_maintenance_blockers(site_code);
    };
    operations.list_activation_events =
        [&repository, &site_code](const std::size_t limit) {
          return repository.list_activation_events(site_code, limit);
        };
    operations.verify_artifact = [&site_code](
                                     const amr::MapVersionMetadata& metadata) {
      verify_runtime_artifact(metadata, site_code);
    };
    operations.execute_command =
        [&repository, &site_code](
            const std::string& window_id, const std::string& operation,
            const amr::MapCatalogIdentity& target,
            const std::optional<amr::MapActiveCatalogIdentity>& expected_active,
            const std::optional<amr::MapCatalogIdentity>& expected_published,
            const std::string& actor, const std::string& reason,
            const std::string& approval_reference,
            const std::string& idempotency_key,
            const std::string& request_sha256) {
          const auto durable_replay =
              repository.find_activation_command_replay(
                  site_code, idempotency_key, request_sha256);
          if (durable_replay) {
            return *durable_replay;
          }
          const auto metadata = repository.find_version_by_id(
              site_code, target.map_version_id);
          if (!metadata) {
            throw amr::MapActivationTargetNotFound(
                "map activation command target was not found");
          }
          if (metadata->source_sha256 != target.source_sha256 ||
              metadata->manifest_sha256 != target.manifest_sha256) {
            throw amr::MapActivationTargetPreconditionFailed(
                "map activation command target identity changed");
          }
          verify_runtime_artifact(*metadata, site_code);
          amr::MapActivationCommandRequest command;
          command.window_id = window_id;
          command.operation = operation;
          command.target = target;
          command.expected_active = expected_active;
          command.expected_published = expected_published;
          command.executed_by = actor;
          command.reason = reason;
          command.approval_reference = approval_reference;
          command.idempotency_key = idempotency_key;
          command.request_sha256 = request_sha256;
          return repository.execute_activation_command(
              bundle_identity(*metadata), command);
        };
    operations.find_current_activation_command =
        [&repository, &site_code](const std::string& window_id) {
          return repository.find_current_activation_command(site_code,
                                                            window_id);
        };
    operations.find_latest_activation_command =
        [&repository, &site_code](const std::string& window_id) {
          return repository.find_latest_activation_command(site_code,
                                                           window_id);
        };
    operations.find_current_runtime_verification =
        [&repository, &site_code] {
          return repository.find_current_runtime_verification(site_code);
        };
    operations.list_runtime_verifications =
        [&repository, &site_code](const std::size_t limit) {
          return repository.list_runtime_verifications(site_code, limit);
        };
    operations.find_runtime_verification_by_id =
        [&repository, &site_code](const std::string& verification_id) {
          return repository.find_runtime_verification_by_id(site_code,
                                                            verification_id);
        };
    operations.verify_runtime =
        [&repository, &site_code, &map_service_client,
         &map_service_instance_id, &verification_workflow,
         verification_max_age_seconds](
            const std::string& window_id,
            const std::string& activation_command_id,
            const amr::MapActiveCatalogIdentity& expected_active,
            const std::string& actor, const std::string& reason,
            const std::string& adapter_evidence_reference,
            const std::string& idempotency_key,
            const std::string& request_sha256) {
          const auto durable_replay =
              repository.find_runtime_verification_replay(
                  site_code, idempotency_key, request_sha256);
          if (durable_replay) {
            return *durable_replay;
          }

          const auto current_command =
              repository.find_current_activation_command(site_code,
                                                          window_id);
          const auto runtime = repository.find_active(site_code);
          if (!current_command || !runtime ||
              current_command->command_id != activation_command_id ||
              current_command->activation_generation !=
                  expected_active.activation_generation ||
              current_command->target.map_version_id !=
                  expected_active.map_version_id ||
              current_command->target.source_sha256 !=
                  expected_active.source_sha256 ||
              current_command->target.manifest_sha256 !=
                  expected_active.manifest_sha256 ||
              !matches_active_fence(*runtime, expected_active)) {
            throw amr::MapMaintenanceRuntimePreconditionFailed(
                "runtime verification command or ACTIVE fence is stale");
          }

          amr::HttpClientResponse health_response;
          amr::HttpClientResponse current_response;
          try {
            health_response = map_service_client.get("/healthz");
            current_response =
                map_service_client.get("/api/v1/maps/current");
          } catch (const std::exception&) {
            throw amr::MapRuntimeVerificationProbeFailed(
                amr::MapRuntimeVerificationProbeFailure::TransportFailure);
          }

          amr::MapRuntimeVerificationRequest verification;
          verification.window_id = window_id;
          verification.activation_command_id = activation_command_id;
          verification.expected_active = expected_active;
          verification.observed = verification_workflow.verify(
              *runtime, map_service_instance_id, health_response,
              current_response);
          verification.map_service_instance_id = map_service_instance_id;
          verification.verified_by = actor;
          verification.reason = reason;
          verification.adapter_evidence_reference =
              adapter_evidence_reference;
          verification.freshness_max_age_seconds =
              verification_max_age_seconds;
          verification.idempotency_key = idempotency_key;
          verification.request_sha256 = request_sha256;
          return repository.record_runtime_verification(site_code,
                                                        verification);
        };

    amr::MapActivationHttpService service(
        site_code, auth_config, std::move(operations));
    const auto host =
        environment_or("MAP_ACTIVATION_SERVICE_HOST", "127.0.0.1");
    const auto port =
        environment_int_or("MAP_ACTIVATION_SERVICE_PORT", 8086);
    if (port < 1 || port > 65535) {
      throw std::invalid_argument(
          "MAP_ACTIVATION_SERVICE_PORT must be between 1 and 65535");
    }

    amr::SimpleHttpServer server(
        host, port,
        [&service](const amr::HttpRequest& request) {
          return service.handle_request(request);
        });
    std::cout << "map-activation-service-cpp listening on " << host << ':'
              << port << " site=" << site_code << std::endl;
    server.serve_forever();
    return 0;
#else
    throw std::runtime_error(
        "map activation service requires a build with PostgreSQL/libpq support");
#endif
  } catch (const std::exception& error) {
    std::cerr << error.what() << std::endl;
    return 2;
  }
}
