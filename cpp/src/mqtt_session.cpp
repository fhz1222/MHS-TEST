#include "amr/mqtt_session.hpp"

#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace amr {

namespace {

std::vector<std::string> split_topic(const std::string& topic) {
  std::vector<std::string> parts;
  std::stringstream stream(topic);
  std::string part;
  while (std::getline(stream, part, '/')) {
    parts.push_back(part);
  }
  if (!topic.empty() && topic.back() == '/') {
    parts.emplace_back();
  }
  return parts;
}

}  // namespace

bool mqtt_topic_matches(const std::string& topic_filter,
                        const std::string& topic) {
  const auto filter_parts = split_topic(topic_filter);
  const auto topic_parts = split_topic(topic);

  for (std::size_t index = 0; index < filter_parts.size(); ++index) {
    const auto& filter_part = filter_parts[index];
    if (filter_part == "#") {
      return index + 1 == filter_parts.size();
    }
    if (index >= topic_parts.size()) {
      return false;
    }
    if (filter_part == "+") {
      continue;
    }
    if (filter_part != topic_parts[index]) {
      return false;
    }
  }

  return filter_parts.size() == topic_parts.size();
}

void InMemoryMqttSession::connect() {
  connected_ = true;
}

void InMemoryMqttSession::disconnect() {
  connected_ = false;
}

bool InMemoryMqttSession::is_connected() const {
  return connected_;
}

void InMemoryMqttSession::publish(const MqttMessage& message) {
  if (!connected_) {
    throw std::runtime_error("MQTT session is not connected");
  }

  published_messages_.push_back(message);
  for (const auto& subscription : subscriptions_) {
    if (mqtt_topic_matches(subscription.topic_filter, message.topic)) {
      subscription.handler(message);
    }
  }
}

void InMemoryMqttSession::subscribe(const std::string& topic_filter, int qos,
                                    MqttMessageHandler handler) {
  if (!connected_) {
    throw std::runtime_error("MQTT session is not connected");
  }
  if (!handler) {
    throw std::invalid_argument("MQTT subscription handler is required");
  }

  subscriptions_.push_back(Subscription{
      topic_filter,
      qos,
      std::move(handler),
  });
}

const std::vector<MqttMessage>& InMemoryMqttSession::published_messages()
    const {
  return published_messages_;
}

}  // namespace amr
