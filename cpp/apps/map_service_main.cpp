#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

#include "amr/http_server.hpp"
#include "amr/libpq_sql_executor.hpp"
#include "amr/map_compiler.hpp"
#include "amr/map_http_service.hpp"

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

}  // namespace

int main() {
  try {
#ifdef AMR_SCHEDULER_HAS_LIBPQ
    const auto site_code = required_environment("MAP_SITE_CODE");
    amr::PostgresMapRepository repository(amr::make_libpq_sql_executor(
        amr::LibpqConnectionConfig::from_environment()));
    amr::MapHttpService service(site_code, repository.find_active(site_code));
    const auto host = environment_or("MAP_SERVICE_HOST", "127.0.0.1");
    const auto port = environment_int_or("MAP_SERVICE_PORT", 8084);
    if (port < 1 || port > 65535) {
      throw std::invalid_argument(
          "MAP_SERVICE_PORT must be between 1 and 65535");
    }

    amr::SimpleHttpServer server(
        host, port,
        [&service](const amr::HttpRequest& request) {
          return service.handle_request(request);
        });

    std::cout << "map-service-cpp listening on " << host << ':' << port
              << " site=" << site_code;
    if (service.has_active_map()) {
      std::cout << " mapVersion=" << service.runtime_map().map_version
                << " generation=" << service.runtime_state().generation;
    } else {
      std::cout << " activeMap=none";
    }
    std::cout << std::endl;
    server.serve_forever();
    return 0;
#else
    throw std::runtime_error(
        "map service requires a build with PostgreSQL/libpq support");
#endif
  } catch (const std::exception& error) {
    std::cerr << error.what() << std::endl;
    return 2;
  }
}
