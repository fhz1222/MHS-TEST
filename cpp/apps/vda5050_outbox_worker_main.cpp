#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <unistd.h>

#include "amr/libpq_sql_executor.hpp"
#include "amr/paho_mqtt_session.hpp"
#include "amr/postgres_repository.hpp"
#include "amr/vda5050_outbox.hpp"

namespace {

std::atomic<bool> keep_running{true};

void stop_worker(int) {
  keep_running = false;
}

std::string env_or(const char* name, const std::string& fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || std::string(value).empty()) {
    return fallback;
  }
  return value;
}

int env_int_or(const char* name, const int fallback) {
  const auto value = env_or(name, "");
  if (value.empty()) {
    return fallback;
  }
  return std::stoi(value);
}

std::string default_worker_id() {
  char hostname[128]{};
  (void)::gethostname(hostname, sizeof(hostname) - 1);
  const std::string host = hostname[0] == '\0' ? "localhost" : hostname;
  return "vda5050-outbox-" + host + "-" + std::to_string(::getpid());
}

amr::MqttClientConfig mqtt_config_from_environment() {
  amr::MqttClientConfig config;
  config.host = env_or("AMR_MQTT_HOST", "127.0.0.1");
  config.port = env_int_or("AMR_MQTT_PORT", 1883);
  config.topic_prefix =
      env_or("AMR_MQTT_TOPIC_PREFIX", "vda5050/v3");
  config.client_id = env_or("AMR_MQTT_CLIENT_ID", default_worker_id());
  config.username = env_or("AMR_MQTT_USERNAME", "");
  config.password = env_or("AMR_MQTT_PASSWORD", "");
  config.qos = env_int_or("AMR_MQTT_QOS", 1);
  config.retain = env_int_or("AMR_MQTT_RETAIN", 0) != 0;
  return config;
}

amr::Vda5050OutboxWorkerConfig worker_config_from_environment() {
  amr::Vda5050OutboxWorkerConfig config;
  config.worker_id =
      env_or("VDA5050_OUTBOX_WORKER_ID", default_worker_id());
  config.lease_seconds =
      env_int_or("VDA5050_OUTBOX_LEASE_SECONDS", config.lease_seconds);
  config.retry_base_seconds = env_int_or(
      "VDA5050_OUTBOX_RETRY_BASE_SECONDS", config.retry_base_seconds);
  config.retry_max_seconds = env_int_or(
      "VDA5050_OUTBOX_RETRY_MAX_SECONDS", config.retry_max_seconds);
  config.max_attempts =
      env_int_or("VDA5050_OUTBOX_MAX_ATTEMPTS", config.max_attempts);
  return config;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    bool run_once = false;
    bool drain = false;
    bool claim_only = false;
    std::string requeue_message_id;
    for (int index = 1; index < argc; ++index) {
      const std::string argument = argv[index];
      if (argument == "--once") {
        run_once = true;
      } else if (argument == "--drain") {
        drain = true;
      } else if (argument == "--claim-only") {
        claim_only = true;
      } else if (argument == "--requeue" && index + 1 < argc) {
        requeue_message_id = argv[++index];
      } else {
        throw std::invalid_argument("unknown outbox worker argument: " +
                                    argument);
      }
    }

    auto repositories = amr::make_libpq_postgres_repositories(
        amr::LibpqConnectionConfig::from_environment());
    const auto worker_config = worker_config_from_environment();

    if (!requeue_message_id.empty()) {
      const auto requeued =
          repositories.outbox->requeue_failed(requeue_message_id);
      if (!requeued) {
        std::cerr << "outbox message is missing or not FAILED" << std::endl;
        return 3;
      }
      std::cout << amr::vda5050_outbox_message_to_json(*requeued)
                << std::endl;
      return 0;
    }

    if (claim_only) {
      const auto claimed = repositories.outbox->claim_next(
          worker_config.worker_id, worker_config.lease_seconds);
      if (claimed) {
        std::cout << amr::vda5050_outbox_message_to_json(*claimed)
                  << std::endl;
      } else {
        std::cout << "{\"status\":\"NO_MESSAGE\"}" << std::endl;
      }
      return 0;
    }

    const auto mqtt_config = mqtt_config_from_environment();
    const auto requested_transport = env_or(
        "VDA5050_OUTBOX_TRANSPORT",
        amr::is_paho_mqtt_runtime_available() ? "paho" : "mqtt-cli");
    std::shared_ptr<amr::Vda5050OutboxTransport> transport;
    long long maximum_publish_block_milliseconds{};
    if (requested_transport == "paho") {
      if (!amr::is_paho_mqtt_runtime_available()) {
        throw std::runtime_error(
            "VDA5050_OUTBOX_TRANSPORT=paho requires Paho MQTT C++ support");
      }
      auto options = amr::make_paho_options_from_config(mqtt_config);
      options.connect_timeout_seconds = env_int_or(
          "AMR_MQTT_CONNECT_TIMEOUT_SECONDS",
          options.connect_timeout_seconds);
      options.publish_timeout_milliseconds = env_int_or(
          "AMR_MQTT_PUBLISH_TIMEOUT_MS", options.publish_timeout_milliseconds);
      maximum_publish_block_milliseconds =
          static_cast<long long>(options.connect_timeout_seconds) * 1000 +
          options.publish_timeout_milliseconds;
      auto session = std::make_shared<amr::PahoMqttSession>(options);
      transport = std::make_shared<amr::MqttSessionOutboxTransport>(
          session, options.server_uri);
    } else if (requested_transport == "mqtt-cli") {
      const auto timeout_milliseconds = env_int_or(
          "AMR_MQTT_PUBLISH_TIMEOUT_MS", 5000);
      if (timeout_milliseconds < 1) {
        throw std::invalid_argument(
            "AMR_MQTT_PUBLISH_TIMEOUT_MS must be positive");
      }
      const auto timeout_seconds = static_cast<int>(std::max<long long>(
          1, (static_cast<long long>(timeout_milliseconds) + 999) / 1000));
      maximum_publish_block_milliseconds =
          static_cast<long long>(timeout_seconds) * 1000;
      transport = std::make_shared<amr::MqttCliOutboxTransport>(
          mqtt_config, env_or("MQTT_PUBLISH_EXECUTABLE", "mosquitto_pub"),
          timeout_seconds);
    } else {
      throw std::invalid_argument("unsupported VDA5050 outbox transport: " +
                                  requested_transport);
    }

    const auto lease_margin_milliseconds =
        env_int_or("VDA5050_OUTBOX_LEASE_MARGIN_MS", 1000);
    if (lease_margin_milliseconds < 0 ||
        static_cast<long long>(worker_config.lease_seconds) * 1000 <=
            maximum_publish_block_milliseconds + lease_margin_milliseconds) {
      throw std::invalid_argument(
          "VDA5050 outbox lease must exceed MQTT connect/publish timeout plus lease margin");
    }

    amr::Vda5050OutboxWorker worker(repositories.outbox, transport,
                                    worker_config);
    if (run_once) {
      const auto result = worker.run_once();
      std::cout << amr::vda5050_outbox_worker_result_to_json(result)
                << std::endl;
      return 0;
    }
    if (drain) {
      const auto results = worker.drain(static_cast<std::size_t>(
          std::max(1, env_int_or("VDA5050_OUTBOX_DRAIN_LIMIT", 100))));
      for (const auto& result : results) {
        std::cout << amr::vda5050_outbox_worker_result_to_json(result)
                  << std::endl;
      }
      return 0;
    }

    std::signal(SIGINT, stop_worker);
    std::signal(SIGTERM, stop_worker);
    const auto poll_interval = std::chrono::milliseconds(
        std::max(10, env_int_or("VDA5050_OUTBOX_POLL_MS", 250)));
    while (keep_running) {
      try {
        const auto result = worker.run_once();
        if (result.status != amr::Vda5050OutboxWorkerStatus::NoMessage) {
          std::cout << amr::vda5050_outbox_worker_result_to_json(result)
                    << std::endl;
        } else {
          std::this_thread::sleep_for(poll_interval);
        }
      } catch (const std::exception& error) {
        std::cerr << "outbox worker iteration failed: " << error.what()
                  << std::endl;
        std::this_thread::sleep_for(poll_interval);
      }
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << std::endl;
    return 2;
  }
}
