#include "amr/paho_mqtt_session.hpp"

#include <stdexcept>
#include <utility>

#if AMR_SCHEDULER_HAS_PAHO_MQTT_CPP
#include <mqtt/async_client.h>

#include <mutex>
#include <vector>
#endif

namespace amr {

PahoMqttOptions make_paho_options_from_config(
    const MqttClientConfig& config) {
  PahoMqttOptions options;
  options.server_uri =
      "tcp://" + config.host + ":" + std::to_string(config.port);
  options.client_id = config.client_id;
  options.username = config.username;
  options.password = config.password;
  return options;
}

bool is_paho_mqtt_runtime_available() {
#if AMR_SCHEDULER_HAS_PAHO_MQTT_CPP
  return true;
#else
  return false;
#endif
}

#if AMR_SCHEDULER_HAS_PAHO_MQTT_CPP

class PahoMqttSession::Impl final : public virtual mqtt::callback {
 public:
  explicit Impl(PahoMqttOptions options)
      : options_(std::move(options)) {
    create_client();
  }

  void connect() {
    create_client();
    mqtt::connect_options connect_options;
    connect_options.set_clean_session(options_.clean_session);
    connect_options.set_connect_timeout(options_.connect_timeout_seconds);
    if (!options_.username.empty()) {
      connect_options.set_user_name(options_.username);
    }
    if (!options_.password.empty()) {
      connect_options.set_password(options_.password);
    }

    client_->connect(connect_options)->wait();

    std::vector<Subscription> subscriptions;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      subscriptions = subscriptions_;
    }

    for (const auto& subscription : subscriptions) {
      client_->subscribe(subscription.topic_filter, subscription.qos)->wait();
    }
  }

  void disconnect() {
    if (client_ && client_->is_connected()) {
      client_->disconnect()->wait();
    }
  }

  bool is_connected() const {
    return client_ && client_->is_connected();
  }

  void publish(const MqttMessage& message) {
    if (!client_ || !client_->is_connected()) {
      throw std::runtime_error("MQTT session is not connected");
    }

    auto mqtt_message = mqtt::make_message(message.topic, message.payload);
    mqtt_message->set_qos(message.qos);
    mqtt_message->set_retained(message.retain);
    auto token = client_->publish(mqtt_message);
    if (!token->wait_for(options_.publish_timeout_milliseconds)) {
      // wait_for() only stops waiting; the async operation may still finish in
      // the background. Destroy the entire client before exposing the timeout
      // to the outbox worker, otherwise a retry from another client could be
      // followed by this stale publish and violate per-vehicle ordering.
      token.reset();
      client_.reset();
      throw std::runtime_error("MQTT publish timed out before broker acknowledgement");
    }
  }

  void subscribe(const std::string& topic_filter, int qos,
                 MqttMessageHandler handler) {
    if (!handler) {
      throw std::invalid_argument("MQTT subscription handler is required");
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      subscriptions_.push_back(Subscription{topic_filter, qos,
                                            std::move(handler)});
    }

    if (client_ && client_->is_connected()) {
      client_->subscribe(topic_filter, qos)->wait();
    }
  }

  void message_arrived(mqtt::const_message_ptr message) override {
    if (!message) {
      return;
    }

    const MqttMessage inbound{
        message->get_topic(),
        message->to_string(),
        message->get_qos(),
        message->is_retained(),
    };

    std::vector<MqttMessageHandler> handlers;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (const auto& subscription : subscriptions_) {
        if (mqtt_topic_matches(subscription.topic_filter, inbound.topic)) {
          handlers.push_back(subscription.handler);
        }
      }
    }

    for (const auto& handler : handlers) {
      handler(inbound);
    }
  }

 private:
  struct Subscription {
    std::string topic_filter;
    int qos{};
    MqttMessageHandler handler;
  };

  void create_client() {
    if (client_) {
      return;
    }
    client_ =
        std::make_unique<mqtt::async_client>(options_.server_uri,
                                             options_.client_id);
    client_->set_callback(*this);
  }

  PahoMqttOptions options_;
  std::unique_ptr<mqtt::async_client> client_;
  mutable std::mutex mutex_;
  std::vector<Subscription> subscriptions_;
};

#else

class PahoMqttSession::Impl final {
 public:
  explicit Impl(PahoMqttOptions options) : options_(std::move(options)) {}

  const PahoMqttOptions& options() const {
    return options_;
  }

 private:
  PahoMqttOptions options_;
};

#endif

PahoMqttSession::PahoMqttSession(PahoMqttOptions options)
    : impl_(nullptr) {
  if (options.server_uri.empty() || options.client_id.empty() ||
      options.connect_timeout_seconds < 1 ||
      options.publish_timeout_milliseconds < 1) {
    throw std::invalid_argument("invalid Paho MQTT session options");
  }
  impl_ = std::make_unique<Impl>(std::move(options));
}

PahoMqttSession::~PahoMqttSession() = default;

void PahoMqttSession::connect() {
#if AMR_SCHEDULER_HAS_PAHO_MQTT_CPP
  impl_->connect();
#else
  (void)impl_->options();
  throw std::runtime_error(
      "Paho MQTT C++ support is not enabled in this build");
#endif
}

void PahoMqttSession::disconnect() {
#if AMR_SCHEDULER_HAS_PAHO_MQTT_CPP
  impl_->disconnect();
#endif
}

bool PahoMqttSession::is_connected() const {
#if AMR_SCHEDULER_HAS_PAHO_MQTT_CPP
  return impl_->is_connected();
#else
  return false;
#endif
}

void PahoMqttSession::publish(const MqttMessage& message) {
#if AMR_SCHEDULER_HAS_PAHO_MQTT_CPP
  impl_->publish(message);
#else
  (void)message;
  throw std::runtime_error(
      "Paho MQTT C++ support is not enabled in this build");
#endif
}

void PahoMqttSession::subscribe(const std::string& topic_filter, int qos,
                                MqttMessageHandler handler) {
#if AMR_SCHEDULER_HAS_PAHO_MQTT_CPP
  impl_->subscribe(topic_filter, qos, std::move(handler));
#else
  (void)topic_filter;
  (void)qos;
  (void)handler;
  throw std::runtime_error(
      "Paho MQTT C++ support is not enabled in this build");
#endif
}

}  // namespace amr
