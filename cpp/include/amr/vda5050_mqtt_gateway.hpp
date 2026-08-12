#pragma once

#include <functional>
#include <memory>
#include <string>

#include "amr/mqtt_session.hpp"
#include "amr/publisher.hpp"

namespace amr {

enum class Vda5050InboundChannel {
  State,
  Connection,
  Visualization,
  Factsheet,
  Unknown,
};

struct Vda5050InboundMessage {
  Vda5050InboundChannel channel{Vda5050InboundChannel::Unknown};
  std::string manufacturer;
  std::string serial_number;
  std::string topic;
  std::string payload;
};

using Vda5050InboundHandler =
    std::function<void(const Vda5050InboundMessage&)>;

std::string to_string(Vda5050InboundChannel channel);

std::string vda_instant_actions_topic(
    const std::string& manufacturer, const std::string& serial_number,
    const std::string& topic_prefix = "vda5050/v3");

std::string vda_state_topic(
    const std::string& manufacturer, const std::string& serial_number,
    const std::string& topic_prefix = "vda5050/v3");

std::string vda_connection_topic(
    const std::string& manufacturer, const std::string& serial_number,
    const std::string& topic_prefix = "vda5050/v3");

std::string build_vda5050_instant_action_json(
    const std::string& manufacturer, const std::string& serial_number,
    const std::string& action_type, const std::string& action_id,
    int header_id = 1, const std::string& target_order_id = "");

Vda5050InboundMessage parse_vda5050_inbound_topic(
    const std::string& topic_prefix, const MqttMessage& message);

class Vda5050MqttGateway {
 public:
  Vda5050MqttGateway(MqttClientConfig config,
                     std::shared_ptr<MqttSession> session);

  void connect();
  void disconnect();
  bool is_connected() const;

  void subscribe_vehicle_inputs(Vda5050InboundHandler handler);

  PublishResult publish_order(const RouteSegment& segment,
                              const std::string& vda_order_json);

  PublishResult publish_instant_action(
      const std::string& manufacturer, const std::string& serial_number,
      const std::string& action_type, const std::string& action_id);

 private:
  MqttClientConfig config_;
  std::shared_ptr<MqttSession> session_;
  int next_header_id_{1};
};

}  // namespace amr
