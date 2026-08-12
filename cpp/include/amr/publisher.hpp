#pragma once

#include <string>

#include "amr/domain.hpp"

namespace amr {

struct PublishResult {
  std::string mode;
  std::string topic;
  std::string target;
  std::string message_id;
  std::string delivery_phase;
};

struct MqttClientConfig {
  std::string host{"localhost"};
  int port{1883};
  std::string topic_prefix{"vda5050/v3"};
  std::string client_id{"amr-scheduler-vda5050-gateway"};
  std::string username;
  std::string password;
  int qos{1};
  bool retain{false};
};

std::string safe_filename(const std::string& raw);

std::string shell_quote(const std::string& value);

class FileVdaOrderPublisher {
 public:
  explicit FileVdaOrderPublisher(std::string outbox_dir = ".outbox/vda5050-orders",
                                 std::string topic_prefix = "vda5050/v3");

  PublishResult publish_order(const RouteSegment& segment,
                              const std::string& vda_order_json) const;

  std::string topic_for(const RouteSegment& segment) const;

 private:
  std::string outbox_dir_;
  std::string topic_prefix_;
};

class MqttCliVdaOrderPublisher {
 public:
  explicit MqttCliVdaOrderPublisher(
      MqttClientConfig config = MqttClientConfig{},
      std::string executable = "mosquitto_pub",
      int command_timeout_seconds = 5);

  PublishResult publish_order(const RouteSegment& segment,
                              const std::string& vda_order_json) const;

  PublishResult publish_message(const std::string& topic,
                                const std::string& payload, int qos,
                                bool retain) const;

  std::string build_command(const RouteSegment& segment,
                            const std::string& vda_order_json) const;

  std::string build_message_command(const std::string& topic,
                                    const std::string& payload, int qos,
                                    bool retain) const;

 private:
  MqttClientConfig config_;
  std::string executable_;
  int command_timeout_seconds_;
};

}  // namespace amr
