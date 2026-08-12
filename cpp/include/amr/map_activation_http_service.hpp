#pragma once

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "amr/http_server.hpp"
#include "amr/map_compiler.hpp"

namespace amr {

class MapActivationArtifactIntegrity : public std::runtime_error {
 public:
  explicit MapActivationArtifactIntegrity(const std::string& message)
      : std::runtime_error(message) {}
};

struct MapActivationOperations {
  std::function<std::optional<MapMaintenanceWindow>()> find_open_window;
  std::function<std::vector<MapMaintenanceWindow>(std::size_t)> list_windows;
  std::function<MapMaintenanceWindowResult(
      const std::string&, const std::string&, const std::string&,
      const std::string&, const std::string&)>
      open_window;
  std::function<MapMaintenanceWindowResult(
      const std::string&, const std::string&, const std::string&,
      const std::string&, const std::optional<std::string>&,
      const std::optional<MapActiveCatalogIdentity>&, const std::string&,
      const std::string&)>
      close_window;
  std::function<std::optional<MapRuntimeState>()> find_active;
  std::function<std::optional<MapVersionMetadata>()> find_current_published;
  std::function<MapMaintenanceBlockers()> find_blockers;
  std::function<std::vector<MapActivationEventRecord>(std::size_t)>
      list_activation_events;
  std::function<void(const MapVersionMetadata&)> verify_artifact;
  std::function<MapActivationCommandResult(
      const std::string&, const std::string&, const MapCatalogIdentity&,
      const std::optional<MapActiveCatalogIdentity>&,
      const std::optional<MapCatalogIdentity>&, const std::string&,
      const std::string&, const std::string&, const std::string&,
      const std::string&)>
      execute_command;
  std::function<std::optional<MapActivationCommandResult>(const std::string&)>
      find_current_activation_command;
  std::function<std::optional<MapActivationCommandResult>(const std::string&)>
      find_latest_activation_command;
  std::function<std::optional<MapRuntimeVerificationResult>()>
      find_current_runtime_verification;
  std::function<std::vector<MapRuntimeVerificationResult>(std::size_t)>
      list_runtime_verifications;
  std::function<std::optional<MapRuntimeVerificationResult>(
      const std::string&)>
      find_runtime_verification_by_id;
  std::function<MapRuntimeVerificationResult(
      const std::string&, const std::string&,
      const MapActiveCatalogIdentity&, const std::string&,
      const std::string&, const std::string&, const std::string&,
      const std::string&)>
      verify_runtime;
};

class MapActivationHttpService {
 public:
  MapActivationHttpService(std::string configured_site_code,
                           std::string auth_config_json,
                           MapActivationOperations operations);

  HttpResponse handle_request(const HttpRequest& request) const;

 private:
  struct Principal {
    std::string subject;
    std::string token_sha256;
    bool can_read{false};
    bool can_operate{false};
    bool can_execute{false};
    bool can_verify{false};
  };

  std::optional<Principal> authenticate(const HttpRequest& request) const;

  std::string configured_site_code_;
  std::vector<Principal> principals_;
  MapActivationOperations operations_;
};

}  // namespace amr
