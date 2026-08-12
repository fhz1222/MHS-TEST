#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

#include "amr/http_server.hpp"
#include "amr/kernel_http_service.hpp"
#include "amr/kernel_runtime_config.hpp"

namespace {

std::string env_or(const char* name, const std::string& fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || std::string(value).empty()) {
    return fallback;
  }
  return value;
}

int env_int_or(const char* name, const int fallback) {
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
    const auto runtime_config = amr::KernelRuntimeConfig::from_environment();
    amr::KernelHttpService service(amr::make_kernel_engine(runtime_config));
    const auto host = env_or("SERVICE_HOST", "0.0.0.0");
    const auto port = env_int_or("SERVICE_PORT", 8080);
    if (port < 1 || port > 65535) {
      throw std::invalid_argument("SERVICE_PORT must be between 1 and 65535");
    }

    amr::SimpleHttpServer server(
        host, port,
        [&service](const amr::HttpRequest& request) {
          return service.handle_request(request);
        });

    std::cout << "kernel-service-cpp listening on " << host << ":" << port
              << " storage=" << runtime_config.storage_backend
              << " publishMode=" << runtime_config.vda_publish_mode
              << " outbox=" << runtime_config.vda_outbox_dir
              << std::endl;
    server.serve_forever();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << std::endl;
    return 2;
  }
}
