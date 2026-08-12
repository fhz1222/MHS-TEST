#pragma once

#include <functional>
#include <string>
#include <vector>

namespace amr {

struct MqttMessage {
  std::string topic;
  std::string payload;
  int qos{1};
  bool retain{false};
};

using MqttMessageHandler = std::function<void(const MqttMessage&)>;

class MqttSession {
 public:
  virtual ~MqttSession() = default;

  virtual void connect() = 0;
  virtual void disconnect() = 0;
  virtual bool is_connected() const = 0;
  virtual void publish(const MqttMessage& message) = 0;
  virtual void subscribe(const std::string& topic_filter, int qos,
                         MqttMessageHandler handler) = 0;
};

bool mqtt_topic_matches(const std::string& topic_filter,
                        const std::string& topic);

class InMemoryMqttSession final : public MqttSession {
 public:
  void connect() override;
  void disconnect() override;
  bool is_connected() const override;
  void publish(const MqttMessage& message) override;
  void subscribe(const std::string& topic_filter, int qos,
                 MqttMessageHandler handler) override;

  const std::vector<MqttMessage>& published_messages() const;

 private:
  struct Subscription {
    std::string topic_filter;
    int qos{};
    MqttMessageHandler handler;
  };

  bool connected_{false};
  std::vector<MqttMessage> published_messages_;
  std::vector<Subscription> subscriptions_;
};

}  // namespace amr
