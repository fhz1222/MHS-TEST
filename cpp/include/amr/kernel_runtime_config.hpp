#pragma once

#include <string>

#include "amr/kernel.hpp"

namespace amr {

struct KernelRuntimeConfig {
  std::string storage_backend{"memory"};
  std::string vda_outbox_dir{".outbox/vda5050-orders"};
  std::string vda_topic_prefix{"vda5050/v3"};
  std::string vda_publish_mode{"file"};

  bool uses_postgres() const;
  bool uses_transactional_outbox() const;

  static KernelRuntimeConfig from_environment();
};

bool is_postgres_runtime_available();

KernelEngine make_kernel_engine(const KernelRuntimeConfig& config);

}  // namespace amr
