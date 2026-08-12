#pragma once

#include <memory>
#include <string>

#include "amr/mqtt_session.hpp"
#include "amr/publisher.hpp"

namespace amr {

struct PahoMqttOptions {
  std::string server_uri{"tcp://localhost:1883"};
  std::string client_id{"amr-scheduler-vda5050-gateway"};
  std::string username;
  std::string password;
  bool clean_session{true};
  int connect_timeout_seconds{5};
  int publish_timeout_milliseconds{5000};
};

PahoMqttOptions make_paho_options_from_config(
    const MqttClientConfig& config);

bool is_paho_mqtt_runtime_available();

class PahoMqttSession final : public MqttSession {
 public:
  explicit PahoMqttSession(PahoMqttOptions options = PahoMqttOptions{});
  ~PahoMqttSession() override;

  PahoMqttSession(const PahoMqttSession&) = delete;
  PahoMqttSession& operator=(const PahoMqttSession&) = delete;

  void connect() override;
  void disconnect() override;
  bool is_connected() const override;
  void publish(const MqttMessage& message) override;
  void subscribe(const std::string& topic_filter, int qos,
                 MqttMessageHandler handler) override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace amr
