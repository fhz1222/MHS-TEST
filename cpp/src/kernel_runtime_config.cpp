#include "amr/kernel_runtime_config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <stdexcept>
#include <utility>

#ifdef AMR_SCHEDULER_HAS_LIBPQ
#include "amr/libpq_sql_executor.hpp"
#endif

namespace amr {

namespace {

std::string env_or(const char* name, const std::string& fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || std::string(value).empty()) {
    return fallback;
  }
  return value;
}

std::string lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return value;
}

}  // namespace

bool KernelRuntimeConfig::uses_postgres() const {
  return lower(storage_backend) == "postgres";
}

bool KernelRuntimeConfig::uses_transactional_outbox() const {
  const auto mode = lower(vda_publish_mode);
  return mode == "postgres-outbox" || mode == "transactional-outbox";
}

KernelRuntimeConfig KernelRuntimeConfig::from_environment() {
  KernelRuntimeConfig config;
  config.storage_backend =
      env_or("AMR_STORAGE_BACKEND", config.storage_backend);
  config.vda_outbox_dir =
      env_or("VDA5050_OUTBOX_DIR", config.vda_outbox_dir);
  config.vda_topic_prefix =
      env_or("VDA5050_TOPIC_PREFIX",
             env_or("MQTT_TOPIC_PREFIX", config.vda_topic_prefix));
  config.vda_publish_mode =
      env_or("VDA5050_PUBLISH_MODE", config.vda_publish_mode);
  return config;
}

bool is_postgres_runtime_available() {
#ifdef AMR_SCHEDULER_HAS_LIBPQ
  return true;
#else
  return false;
#endif
}

KernelEngine make_kernel_engine(const KernelRuntimeConfig& config) {
  const auto storage_backend = lower(config.storage_backend);
  if (storage_backend != "memory" && storage_backend != "postgres") {
    throw std::invalid_argument("unsupported AMR_STORAGE_BACKEND: " +
                                config.storage_backend);
  }
  const auto publish_mode = lower(config.vda_publish_mode);
  if (publish_mode != "file" && publish_mode != "postgres-outbox" &&
      publish_mode != "transactional-outbox") {
    throw std::invalid_argument("unsupported VDA5050_PUBLISH_MODE: " +
                                config.vda_publish_mode);
  }
  FileVdaOrderPublisher publisher(config.vda_outbox_dir,
                                  config.vda_topic_prefix);
  if (!config.uses_postgres()) {
    if (config.uses_transactional_outbox()) {
      throw std::runtime_error(
          "VDA5050 transactional outbox requires AMR_STORAGE_BACKEND=postgres");
    }
    return KernelEngine(std::move(publisher));
  }

#ifdef AMR_SCHEDULER_HAS_LIBPQ
  return KernelEngine(
      make_libpq_postgres_repositories(
          LibpqConnectionConfig::from_environment()),
      std::move(publisher), config.uses_transactional_outbox());
#else
  throw std::runtime_error(
      "AMR_STORAGE_BACKEND=postgres requires libpq support in this build");
#endif
}

}  // namespace amr
