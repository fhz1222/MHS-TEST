#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "amr/http_server.hpp"
#include "amr/libpq_sql_executor.hpp"
#include "amr/map_artifact_store.hpp"
#include "amr/map_authoring_compile_workflow.hpp"
#include "amr/map_authoring_http_service.hpp"
#include "amr/map_authoring_publish_workflow.hpp"
#include "amr/map_authoring_review_workflow.hpp"
#include "amr/map_compiler.hpp"

namespace {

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

bool authoring_conflict(const std::string& message) {
  for (const auto* prefix : {
           "map site metadata conflict:",
           "map floor definitions conflict:",
           "map base version not found:",
           "map version source SHA-256 conflict:",
           "map version source payload conflict:",
           "map version canonical source conflict:",
           "map version validation conflict:",
           "map version cannot be validated from status ",
           "map version validation update failed:",
       }) {
    if (message.rfind(prefix, 0U) == 0U) {
      return true;
    }
  }
  return false;
}

std::filesystem::path prepare_artifact_root(const std::string& configured) {
  namespace fs = std::filesystem;
  const fs::path configured_path(configured);
  const auto root = configured_path.lexically_normal();
  if (!root.is_absolute() || root == root.root_path()) {
    throw std::invalid_argument(
        "MAP_AUTHORING_ARTIFACT_ROOT must be an absolute non-root path");
  }
  if (configured_path != root) {
    throw std::invalid_argument(
        "MAP_AUTHORING_ARTIFACT_ROOT must use a canonical absolute spelling");
  }
  fs::path current = root.root_path();
  for (const auto& component : root.relative_path()) {
    current /= component;
    std::error_code status_error;
    auto status = fs::symlink_status(current, status_error);
    if (status_error && status_error != std::errc::no_such_file_or_directory) {
      throw fs::filesystem_error("cannot inspect map artifact root", current,
                                 status_error);
    }
    if (status.type() == fs::file_type::not_found) {
      std::error_code create_error;
      if (!fs::create_directory(current, create_error) && create_error) {
        throw fs::filesystem_error("cannot create map artifact root", current,
                                   create_error);
      }
      status = fs::symlink_status(current);
    }
    if (status.type() == fs::file_type::symlink || !fs::is_directory(status)) {
      throw std::invalid_argument(
          "MAP_AUTHORING_ARTIFACT_ROOT must not traverse symlinks: " +
          current.string());
    }
  }
  if (fs::canonical(root) != root) {
    throw std::invalid_argument(
        "MAP_AUTHORING_ARTIFACT_ROOT must be a canonical absolute path");
  }
  return root;
}

}  // namespace

int main() {
  try {
#ifdef AMR_SCHEDULER_HAS_LIBPQ
    const auto site_code = required_environment("MAP_SITE_CODE");
    const auto created_by =
        environment_or("MAP_AUTHORING_CREATED_BY", "map-authoring-service");
    amr::PostgresMapRepository repository(amr::make_libpq_sql_executor(
        amr::LibpqConnectionConfig::from_environment()));
    const auto artifact_root = prepare_artifact_root(
        required_environment("MAP_AUTHORING_ARTIFACT_ROOT"));
    const amr::MapArtifactStore artifact_store(artifact_root);

    amr::MapAuthoringCompileOperations compile_operations;
    compile_operations.find_version = [&repository, &site_code](
                                          const std::string& map_version_id) {
      return repository.find_authoring_version(site_code, map_version_id);
    };
    compile_operations.mark_validated =
        [&repository, &site_code](const std::string& map_version_id,
                                  const std::string& source_sha256,
                                  const amr::MapArtifactUris& artifacts) {
          try {
            return repository.mark_validated_by_id(
                site_code, map_version_id, source_sha256, artifacts);
          } catch (const std::runtime_error& error) {
            if (authoring_conflict(error.what())) {
              throw amr::MapAuthoringConflict(error.what());
            }
            if (std::string(error.what()).rfind(
                    "map version ID not found for Site:", 0U) == 0U) {
              throw amr::MapAuthoringNotFound(error.what());
            }
            throw;
          }
        };
    const amr::MapAuthoringCompileWorkflow compile_workflow(
        site_code, artifact_store, std::move(compile_operations));

    amr::MapAuthoringReviewOperations review_operations;
    review_operations.find_candidate =
        [&repository, &site_code](const std::string& map_version_id) {
          return repository.find_version_by_id(site_code, map_version_id);
        };
    review_operations.find_active = [&repository, &site_code] {
      return repository.find_active(site_code);
    };
    review_operations.find_current_published = [&repository, &site_code] {
      return repository.find_published(site_code);
    };
    const amr::MapAuthoringReviewWorkflow review_workflow(
        site_code, artifact_store, std::move(review_operations));

    amr::MapAuthoringPublishOperations publish_operations;
    publish_operations.find_candidate =
        [&repository, &site_code](const std::string& map_version_id) {
          return repository.find_version_by_id(site_code, map_version_id);
        };
    publish_operations.review_candidate =
        [&review_workflow](const std::string& map_version_id,
                           const std::string& source_sha256,
                           const std::string& manifest_sha256) {
          return review_workflow.candidate(map_version_id, source_sha256,
                                           manifest_sha256);
        };
    publish_operations.review_impact =
        [&review_workflow](const std::string& map_version_id,
                           const std::string& source_sha256,
                           const std::string& manifest_sha256) {
          return review_workflow.impact(map_version_id, source_sha256,
                                        manifest_sha256);
        };
    publish_operations.publish_candidate =
        [&repository](
            const amr::MapBundleIdentity& target,
            const std::optional<amr::MapActiveCatalogIdentity>& expected_active,
            const std::optional<amr::MapCatalogIdentity>& expected_published) {
          try {
            return repository.publish_by_id_if_current(
                target, expected_active, expected_published);
          } catch (const std::runtime_error& error) {
            const std::string message = error.what();
            if (message.rfind("map runtime precondition failed:", 0U) == 0U) {
              throw amr::MapAuthoringRuntimePreconditionFailed(message);
            }
            if (message.rfind("map catalog precondition failed:", 0U) == 0U) {
              throw amr::MapAuthoringCatalogPreconditionFailed(message);
            }
            if (message.rfind("map version cannot be published from status ",
                              0U) == 0U ||
                message.rfind("map activation bundle identity conflict:",
                              0U) == 0U ||
                message.rfind("map version ID not found for Site:", 0U) ==
                    0U ||
                message.rfind("map site not found:", 0U) == 0U ||
                message.rfind("map catalog publication failed", 0U) == 0U) {
              throw amr::MapAuthoringPublicationConflict(message);
            }
            throw;
          }
        };
    publish_operations.find_active = [&repository, &site_code] {
      return repository.find_active(site_code);
    };
    const amr::MapAuthoringPublishWorkflow publish_workflow(
        std::move(publish_operations));

    amr::MapAuthoringOperations operations;
    operations.persist_draft =
        [&repository, &created_by](const amr::UnifiedMap& map,
                                   const std::string& canonical_source,
                                   const std::string& source_sha256) {
          try {
            return repository.import_draft(map, canonical_source,
                                           source_sha256, created_by);
          } catch (const std::runtime_error& error) {
            if (authoring_conflict(error.what())) {
              throw amr::MapAuthoringConflict(error.what());
            }
            std::cerr << "map authoring persistence failed: " << error.what()
                      << std::endl;
            throw;
          }
        };
    operations.list_versions = [&repository, &site_code] {
      return repository.list_authoring_versions(site_code);
    };
    operations.find_version = [&repository, &site_code](
                                  const std::string& map_version_id) {
      return repository.find_authoring_version(site_code, map_version_id);
    };
    operations.compile_version = [&compile_workflow](
                                     const std::string& map_version_id,
                                     const std::string& source_sha256) {
      return compile_workflow.compile(map_version_id, source_sha256);
    };
    operations.review_candidate =
        [&review_workflow](const std::string& map_version_id,
                           const std::string& source_sha256,
                           const std::string& manifest_sha256) {
          return review_workflow.candidate(map_version_id, source_sha256,
                                           manifest_sha256);
        };
    operations.review_impact =
        [&review_workflow](const std::string& map_version_id,
                           const std::string& source_sha256,
                           const std::string& manifest_sha256) {
          return review_workflow.impact(map_version_id, source_sha256,
                                        manifest_sha256);
        };
    operations.publish_version =
        [&publish_workflow](
            const std::string& map_version_id,
            const std::string& source_sha256,
            const std::string& manifest_sha256,
            const amr::MapAuthoringPublishConfirmation& confirmation) {
          return publish_workflow.publish(map_version_id, source_sha256,
                                          manifest_sha256, confirmation);
        };

    amr::MapAuthoringHttpService service(site_code, std::move(operations));
    const auto host = environment_or("MAP_AUTHORING_SERVICE_HOST", "127.0.0.1");
    const auto port = environment_int_or("MAP_AUTHORING_SERVICE_PORT", 8085);
    if (port < 1 || port > 65535) {
      throw std::invalid_argument(
          "MAP_AUTHORING_SERVICE_PORT must be between 1 and 65535");
    }

    amr::SimpleHttpServer server(
        host, port,
        [&service](const amr::HttpRequest& request) {
          return service.handle_request(request);
        });
    std::cout << "map-authoring-service-cpp listening on " << host << ':'
              << port << " site=" << site_code << std::endl;
    server.serve_forever();
    return 0;
#else
    throw std::runtime_error(
        "map authoring service requires a build with PostgreSQL/libpq support");
#endif
  } catch (const std::exception& error) {
    std::cerr << error.what() << std::endl;
    return 2;
  }
}
