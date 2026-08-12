#include "amr/vda5050_mqtt_gateway.hpp"

#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include "amr/json.hpp"
#include "amr/vda5050.hpp"

namespace amr {

namespace {

std::vector<std::string> split_topic(const std::string& topic) {
  std::vector<std::string> parts;
  std::stringstream stream(topic);
  std::string part;
  while (std::getline(stream, part, '/')) {
    parts.push_back(part);
  }
  return parts;
}

std::string topic_for_vehicle(const std::string& manufacturer,
                              const std::string& serial_number,
                              const std::string& channel,
                              const std::string& topic_prefix) {
  return topic_prefix + "/" + manufacturer + "/" + serial_number + "/" +
         channel;
}

Vda5050InboundChannel channel_from_text(const std::string& channel) {
  if (channel == "state") {
    return Vda5050InboundChannel::State;
  }
  if (channel == "connection") {
    return Vda5050InboundChannel::Connection;
  }
  if (channel == "visualization") {
    return Vda5050InboundChannel::Visualization;
  }
  if (channel == "factsheet") {
    return Vda5050InboundChannel::Factsheet;
  }
  return Vda5050InboundChannel::Unknown;
}

}  // namespace

std::string to_string(const Vda5050InboundChannel channel) {
  switch (channel) {
    case Vda5050InboundChannel::State:
      return "state";
    case Vda5050InboundChannel::Connection:
      return "connection";
    case Vda5050InboundChannel::Visualization:
      return "visualization";
    case Vda5050InboundChannel::Factsheet:
      return "factsheet";
    case Vda5050InboundChannel::Unknown:
      return "unknown";
  }
  return "unknown";
}

std::string vda_instant_actions_topic(
    const std::string& manufacturer, const std::string& serial_number,
    const std::string& topic_prefix) {
  return topic_for_vehicle(manufacturer, serial_number, "instantActions",
                           topic_prefix);
}

std::string vda_state_topic(const std::string& manufacturer,
                            const std::string& serial_number,
                            const std::string& topic_prefix) {
  return topic_for_vehicle(manufacturer, serial_number, "state", topic_prefix);
}

std::string vda_connection_topic(const std::string& manufacturer,
                                 const std::string& serial_number,
                                 const std::string& topic_prefix) {
  return topic_for_vehicle(manufacturer, serial_number, "connection",
                           topic_prefix);
}

std::string build_vda5050_instant_action_json(
    const std::string& manufacturer, const std::string& serial_number,
    const std::string& action_type, const std::string& action_id,
    const int header_id, const std::string& target_order_id) {
  std::ostringstream out;
  out << "{"
      << "\"headerId\":" << header_id << ","
      << "\"timestamp\":\"1970-01-01T00:00:00Z\","
      << "\"version\":\"3.0.0\","
      << "\"manufacturer\":" << quote(manufacturer) << ","
      << "\"serialNumber\":" << quote(serial_number) << ","
      << "\"actions\":[{"
      << "\"actionType\":" << quote(action_type) << ","
      << "\"actionId\":" << quote(action_id) << ","
      << "\"blockingType\":\"NONE\"";
  if (!target_order_id.empty()) {
    out << ",\"actionParameters\":[{\"key\":\"orderId\",\"value\":"
        << quote(target_order_id) << "}]";
  }
  out
      << "}]"
      << "}";
  return out.str();
}

Vda5050InboundMessage parse_vda5050_inbound_topic(
    const std::string& topic_prefix, const MqttMessage& message) {
  Vda5050InboundMessage inbound;
  inbound.topic = message.topic;
  inbound.payload = message.payload;

  const auto prefix = topic_prefix + "/";
  if (message.topic.rfind(prefix, 0) != 0) {
    return inbound;
  }

  const auto suffix = message.topic.substr(prefix.size());
  const auto parts = split_topic(suffix);
  if (parts.size() != 3) {
    return inbound;
  }

  inbound.manufacturer = parts[0];
  inbound.serial_number = parts[1];
  inbound.channel = channel_from_text(parts[2]);
  return inbound;
}

Vda5050MqttGateway::Vda5050MqttGateway(
    MqttClientConfig config, std::shared_ptr<MqttSession> session)
    : config_(std::move(config)), session_(std::move(session)) {
  if (!session_) {
    throw std::invalid_argument("MQTT session is required");
  }
}

void Vda5050MqttGateway::connect() {
  session_->connect();
}

void Vda5050MqttGateway::disconnect() {
  session_->disconnect();
}

bool Vda5050MqttGateway::is_connected() const {
  return session_->is_connected();
}

void Vda5050MqttGateway::subscribe_vehicle_inputs(
    Vda5050InboundHandler handler) {
  if (!handler) {
    throw std::invalid_argument("VDA5050 inbound handler is required");
  }

  const auto subscribe_channel = [&](const std::string& channel) {
    session_->subscribe(config_.topic_prefix + "/+/+/" + channel, config_.qos,
                        [this, handler](const MqttMessage& message) {
                          handler(parse_vda5050_inbound_topic(
                              config_.topic_prefix, message));
                        });
  };

  subscribe_channel("state");
  subscribe_channel("connection");
  subscribe_channel("visualization");
  subscribe_channel("factsheet");
}

PublishResult Vda5050MqttGateway::publish_order(
    const RouteSegment& segment, const std::string& vda_order_json) {
  const auto topic = vda_order_topic(segment, config_.topic_prefix);
  session_->publish(MqttMessage{topic, vda_order_json, config_.qos,
                                config_.retain});
  return PublishResult{
      "mqtt-session",
      topic,
      config_.host + ":" + std::to_string(config_.port),
      "",
      "BROKER_ACKNOWLEDGED",
  };
}

PublishResult Vda5050MqttGateway::publish_instant_action(
    const std::string& manufacturer, const std::string& serial_number,
    const std::string& action_type, const std::string& action_id) {
  const auto topic = vda_instant_actions_topic(
      manufacturer, serial_number, config_.topic_prefix);
  const auto payload = build_vda5050_instant_action_json(
      manufacturer, serial_number, action_type, action_id, next_header_id_++);
  session_->publish(MqttMessage{topic, payload, config_.qos, config_.retain});
  return PublishResult{
      "mqtt-session",
      topic,
      config_.host + ":" + std::to_string(config_.port),
      "",
      "BROKER_ACKNOWLEDGED",
  };
}

}  // namespace amr
