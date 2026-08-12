#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "amr/dispatch.hpp"
#include "amr/json.hpp"
#include "amr/paho_mqtt_session.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"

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
  return std::atoi(value);
}

}  // namespace

int main(int argc, char** argv) {
  bool publish = false;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--publish") {
      publish = true;
    }
  }

  amr::MqttClientConfig config;
  config.host = env_or("AMR_MQTT_HOST", "localhost");
  config.port = env_int_or("AMR_MQTT_PORT", 1884);
  config.topic_prefix = env_or("AMR_MQTT_TOPIC_PREFIX", "vda5050/v3");
  config.client_id = env_or("AMR_MQTT_CLIENT_ID", "amr-demo-paho-session");
  config.username = env_or("AMR_MQTT_USERNAME", "");
  config.password = env_or("AMR_MQTT_PASSWORD", "");
  config.qos = env_int_or("AMR_MQTT_QOS", 1);

  const auto options = amr::make_paho_options_from_config(config);
  if (!publish) {
    std::cout << "{"
              << "\"adapter\":\"paho-mqtt-cpp\","
              << "\"available\":"
              << (amr::is_paho_mqtt_runtime_available() ? "true" : "false")
              << ","
              << "\"serverUri\":" << amr::quote(options.server_uri) << ","
              << "\"clientId\":" << amr::quote(options.client_id)
              << "}" << std::endl;
    return 0;
  }

  if (!amr::is_paho_mqtt_runtime_available()) {
    std::cerr << "Paho MQTT C++ support is not enabled in this build"
              << std::endl;
    return 2;
  }

  const auto order = amr::make_demo_transport_order();
  const auto vehicle = amr::make_demo_vehicle();
  const auto dispatch = amr::dispatch_dry_run(order, vehicle);

  auto session = std::make_shared<amr::PahoMqttSession>(options);
  amr::Vda5050MqttGateway gateway(config, session);
  gateway.connect();
  const auto result =
      gateway.publish_order(dispatch.route_segment, dispatch.vda_order_json);
  gateway.disconnect();

  std::cout << "{"
            << "\"mode\":" << amr::quote(result.mode) << ","
            << "\"topic\":" << amr::quote(result.topic) << ","
            << "\"target\":" << amr::quote(result.target) << "}"
            << std::endl;
  return 0;
}
