#pragma once

#include <optional>
#include <string>

#include "amr/http_server.hpp"
#include "amr/map_compiler.hpp"
#include "amr/runtime_map.hpp"

namespace amr {

class MapHttpService {
 public:
  MapHttpService(std::string configured_site_code,
                 std::optional<MapRuntimeState> runtime);

  HttpResponse handle_request(const HttpRequest& request) const;

  bool has_active_map() const noexcept;
  const RuntimeMapBundle& runtime_map() const;
  const MapRuntimeState& runtime_state() const;

 private:
  std::string configured_site_code_;
  std::optional<MapRuntimeState> runtime_;
  std::optional<RuntimeMapBundle> bundle_;
};

}  // namespace amr
