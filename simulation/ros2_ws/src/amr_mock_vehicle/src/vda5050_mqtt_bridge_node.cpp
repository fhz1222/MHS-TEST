#include <chrono>
#include <cctype>
#include <cstdlib>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include "amr/paho_mqtt_session.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"
#include "rclcpp/rclcpp.hpp"
#include "std_msgs/msg/string.hpp"

namespace {

std::string env_or_default(const char* key, const std::string& fallback) {
  const char* value = std::getenv(key);
  if (value == nullptr || std::string(value).empty()) {
    return fallback;
  }
  return value;
}

int env_int_or_default(const char* key, const int fallback) {
  const char* value = std::getenv(key);
  if (value == nullptr || std::string(value).empty()) {
    return fallback;
  }
  try {
    return std::stoi(value);
  } catch (const std::invalid_argument&) {
    return fallback;
  } catch (const std::out_of_range&) {
    return fallback;
  }
}

std::string strip_slashes(std::string value) {
  while (!value.empty() && value.front() == '/') {
    value.erase(value.begin());
  }
  while (!value.empty() && value.back() == '/') {
    value.pop_back();
  }
  return value;
}

std::string ros_topic_component(std::string value) {
  for (auto& character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (!std::isalnum(byte) && character != '_') {
      character = '_';
    }
  }
  return value;
}

std::string ros_topic_for_vehicle(const std::string& prefix,
                                  const std::string& manufacturer,
                                  const std::string& serial_number,
                                  const std::string& channel) {
  return "/" + strip_slashes(prefix) + "/" +
         ros_topic_component(manufacturer) + "/" +
         ros_topic_component(serial_number) + "/" + channel;
}

std::string mqtt_topic_for_vehicle(const std::string& prefix,
                                   const std::string& manufacturer,
                                   const std::string& serial_number,
                                   const std::string& channel) {
  return strip_slashes(prefix) + "/" + manufacturer + "/" + serial_number +
         "/" + channel;
}

}  // namespace

class Vda5050MqttBridgeNode final : public rclcpp::Node {
 public:
  Vda5050MqttBridgeNode() : Node("vda5050_mqtt_bridge") {
    manufacturer_ = declare_parameter<std::string>("manufacturer", "demo");
    serial_number_ = declare_parameter<std::string>("serial_number", "sim-001");
    mqtt_config_.topic_prefix = declare_parameter<std::string>(
        "vda_topic_prefix", env_or_default("AMR_MQTT_TOPIC_PREFIX",
                                           "vda5050/v3"));
    mqtt_config_.host = declare_parameter<std::string>(
        "mqtt_host", env_or_default("AMR_MQTT_HOST", "127.0.0.1"));
    mqtt_config_.port = declare_parameter<int>(
        "mqtt_port", env_int_or_default("AMR_MQTT_PORT", 1884));
    mqtt_config_.client_id = declare_parameter<std::string>(
        "mqtt_client_id", "amr-sim-vda5050-mqtt-bridge-" + serial_number_);
    mqtt_config_.username = declare_parameter<std::string>(
        "mqtt_username", env_or_default("AMR_MQTT_USERNAME", ""));
    mqtt_config_.password = declare_parameter<std::string>(
        "mqtt_password", env_or_default("AMR_MQTT_PASSWORD", ""));
    mqtt_config_.qos = declare_parameter<int>("mqtt_qos", 1);
    mqtt_config_.retain = declare_parameter<bool>("mqtt_retain", false);
    mqtt_reconnect_period_ms_ =
        declare_parameter<int>("mqtt_reconnect_period_ms", 1000);
    if (mqtt_config_.host.empty() || mqtt_config_.port < 1 ||
        mqtt_config_.port > 65535 || mqtt_config_.client_id.empty() ||
        mqtt_config_.qos < 0 || mqtt_config_.qos > 2 ||
        mqtt_reconnect_period_ms_ < 100) {
      throw std::invalid_argument(
          "invalid MQTT host/port/client/qos/reconnect configuration");
    }

    const auto configured_ros_order_topic = declare_parameter<std::string>(
        "ros_order_topic",
        ros_topic_for_vehicle(mqtt_config_.topic_prefix, manufacturer_,
                              serial_number_, "order"));
    const auto configured_ros_instant_actions_topic =
        declare_parameter<std::string>(
            "ros_instant_actions_topic",
            ros_topic_for_vehicle(mqtt_config_.topic_prefix, manufacturer_,
                                  serial_number_, "instantActions"));
    const auto legacy_ros_state_topic = declare_parameter<std::string>(
        "ros_state_topic",
        ros_topic_for_vehicle(mqtt_config_.topic_prefix, manufacturer_,
                              serial_number_, "state"));
    const auto configured_ros_state_input_topic =
        declare_parameter<std::string>("ros_state_input_topic", "");
    const auto configured_ros_state_output_topic =
        declare_parameter<std::string>("ros_state_output_topic", "");
    mqtt_order_topic_ = declare_parameter<std::string>(
        "mqtt_order_topic",
        mqtt_topic_for_vehicle(mqtt_config_.topic_prefix, manufacturer_,
                               serial_number_, "order"));
    mqtt_instant_actions_topic_ = declare_parameter<std::string>(
        "mqtt_instant_actions_topic",
        mqtt_topic_for_vehicle(mqtt_config_.topic_prefix, manufacturer_,
                               serial_number_, "instantActions"));
    mqtt_state_topic_ = declare_parameter<std::string>(
        "mqtt_state_topic",
        mqtt_topic_for_vehicle(mqtt_config_.topic_prefix, manufacturer_,
                               serial_number_, "state"));
    if (mqtt_order_topic_ == mqtt_state_topic_ ||
        mqtt_order_topic_ == mqtt_instant_actions_topic_ ||
        mqtt_state_topic_ == mqtt_instant_actions_topic_) {
      throw std::invalid_argument(
          "MQTT order, instantActions, and state topics must be pairwise "
          "distinct to avoid command/state channel aliasing");
    }

    order_publisher_ = create_publisher<std_msgs::msg::String>(
        configured_ros_order_topic, rclcpp::QoS(10));
    instant_actions_publisher_ = create_publisher<std_msgs::msg::String>(
        configured_ros_instant_actions_topic, rclcpp::QoS(10));
    const auto state_input_topic = configured_ros_state_input_topic.empty()
                                       ? legacy_ros_state_topic
                                       : configured_ros_state_input_topic;
    state_subscriber_ = create_subscription<std_msgs::msg::String>(
        state_input_topic, rclcpp::QoS(10),
        [this](const std_msgs::msg::String::SharedPtr message) {
          publish_state_to_mqtt(message->data);
        });
    if (!configured_ros_state_output_topic.empty()) {
      state_publisher_ = create_publisher<std_msgs::msg::String>(
          configured_ros_state_output_topic, rclcpp::QoS(10));
    }

    ros_order_topic_ = order_publisher_->get_topic_name();
    ros_instant_actions_topic_ =
        instant_actions_publisher_->get_topic_name();
    ros_state_input_topic_ = state_subscriber_->get_topic_name();
    if (state_publisher_) {
      ros_state_output_topic_ = state_publisher_->get_topic_name();
      if (ros_state_output_topic_ == ros_state_input_topic_) {
        throw std::invalid_argument(
            "resolved ROS state input and output topics must differ to avoid "
            "a ROS/MQTT state loop: " +
            ros_state_input_topic_);
      }
    }
    if (ros_order_topic_ == ros_state_input_topic_) {
      throw std::invalid_argument(
          "resolved ROS order and state input topics must differ to avoid "
          "command/state channel aliasing: " +
          ros_order_topic_);
    }
    if (state_publisher_ && ros_order_topic_ == ros_state_output_topic_) {
      throw std::invalid_argument(
          "resolved ROS order and state output topics must differ to avoid "
          "command/state channel aliasing: " +
          ros_order_topic_);
    }
    if (ros_instant_actions_topic_ == ros_order_topic_ ||
        ros_instant_actions_topic_ == ros_state_input_topic_ ||
        (state_publisher_ &&
         ros_instant_actions_topic_ == ros_state_output_topic_)) {
      throw std::invalid_argument(
          "resolved ROS instantActions topic must differ from order and state "
          "topics to avoid command/state channel aliasing: " +
          ros_instant_actions_topic_);
    }

    initialize_mqtt_session();
    maintain_mqtt_connection();
    mqtt_reconnect_timer_ = create_wall_timer(
        std::chrono::milliseconds(mqtt_reconnect_period_ms_),
        [this]() { maintain_mqtt_connection(); });

    RCLCPP_INFO(get_logger(),
                "VDA5050 MQTT bridge ready: mqtt_order=%s ros_order=%s "
                "mqtt_instant_actions=%s ros_instant_actions=%s "
                "ros_state_input=%s mqtt_state=%s ros_state_output=%s",
                mqtt_order_topic_.c_str(), ros_order_topic_.c_str(),
                mqtt_instant_actions_topic_.c_str(),
                ros_instant_actions_topic_.c_str(),
                ros_state_input_topic_.c_str(), mqtt_state_topic_.c_str(),
                ros_state_output_topic_.empty()
                    ? "<disabled>"
                    : ros_state_output_topic_.c_str());
  }

  ~Vda5050MqttBridgeNode() override {
    if (mqtt_session_) {
      try {
        mqtt_session_->disconnect();
      } catch (const std::exception&) {
      }
    }
  }

 private:
  void initialize_mqtt_session() {
    try {
      mqtt_session_ = std::make_unique<amr::PahoMqttSession>(
          amr::make_paho_options_from_config(mqtt_config_));
      mqtt_session_->subscribe(
          mqtt_order_topic_, mqtt_config_.qos,
          [this](const amr::MqttMessage& message) {
            publish_order_to_ros(message.payload);
          });
      mqtt_session_->subscribe(
          mqtt_instant_actions_topic_, mqtt_config_.qos,
          [this](const amr::MqttMessage& message) {
            publish_instant_actions_to_ros(message.payload);
          });
      mqtt_session_->subscribe(
          mqtt_state_topic_, mqtt_config_.qos,
          [this](const amr::MqttMessage& message) {
            publish_state_to_ros(message.payload);
          });
    } catch (const std::exception& error) {
      mqtt_session_.reset();
      warn_mqtt_unavailable(std::string("MQTT bridge runtime is unavailable: ") +
                            error.what());
    }
  }

  void maintain_mqtt_connection() {
    if (!mqtt_session_) {
      warn_mqtt_unavailable("MQTT session is unavailable; reconnect disabled");
      return;
    }

    if (mqtt_session_->is_connected() && mqtt_connected_) {
      flush_latest_state_to_mqtt();
      return;
    }

    // A broker connection alone is not a healthy bridge session: connect()
    // also restores every registered subscription and waits for its SUBACK.
    // If a previous attempt failed after the broker accepted the connection,
    // force it down before trying the complete connect/subscribe sequence.
    if (mqtt_session_->is_connected()) {
      try {
        mqtt_session_->disconnect();
      } catch (const std::exception& error) {
        warn_mqtt_unavailable(
            std::string("MQTT session is connected without confirmed ") +
            "subscriptions; clean disconnect before retry failed: " +
            error.what());
        return;
      }
    }

    if (mqtt_connected_) {
      mqtt_connected_ = false;
      warn_mqtt_unavailable(
          "MQTT connection lost; retaining the latest VDA5050 state and "
          "retrying");
    }

    try {
      mqtt_session_->connect();
      if (!mqtt_session_->is_connected()) {
        throw std::runtime_error("MQTT connect returned without a connection");
      }
      mqtt_connected_ = true;
      log_mqtt_connected();
      flush_latest_state_to_mqtt();
    } catch (const std::exception& error) {
      mqtt_connected_ = false;
      std::string failure =
          std::string("MQTT connection attempt failed: ") + error.what();
      try {
        mqtt_session_->disconnect();
        failure +=
            "; disconnected the partial session before the next full "
            "connect/subscribe attempt";
      } catch (const std::exception& disconnect_error) {
        failure += "; best-effort disconnect also failed: ";
        failure += disconnect_error.what();
      }
      warn_mqtt_unavailable(failure);
    }
  }

  void log_mqtt_connected() {
    RCLCPP_INFO(get_logger(), "%s to MQTT broker at %s:%d",
                mqtt_connected_once_ ? "reconnected" : "connected",
                mqtt_config_.host.c_str(), mqtt_config_.port);
    mqtt_connected_once_ = true;
  }

  void publish_order_to_ros(const std::string& payload) const {
    std_msgs::msg::String message;
    message.data = payload;
    order_publisher_->publish(message);
  }

  void publish_instant_actions_to_ros(const std::string& payload) const {
    std_msgs::msg::String message;
    message.data = payload;
    instant_actions_publisher_->publish(message);
  }

  void publish_state_to_mqtt(const std::string& payload) {
    latest_pending_state_payload_ = payload;
    if (!mqtt_connected_ || !mqtt_session_ || !mqtt_session_->is_connected()) {
      pending_state_waiting_for_reconnect_ = true;
      warn_mqtt_unavailable(
          "MQTT session is not connected; retaining the latest VDA5050 state");
      return;
    }

    flush_latest_state_to_mqtt();
  }

  void flush_latest_state_to_mqtt() {
    if (!latest_pending_state_payload_ || !mqtt_session_ ||
        !mqtt_session_->is_connected()) {
      return;
    }
    try {
      mqtt_session_->publish(
          amr::MqttMessage{mqtt_state_topic_, *latest_pending_state_payload_,
                           mqtt_config_.qos, mqtt_config_.retain});
      latest_pending_state_payload_.reset();
      if (pending_state_waiting_for_reconnect_) {
        pending_state_waiting_for_reconnect_ = false;
        RCLCPP_INFO(get_logger(),
                    "published the latest buffered VDA5050 state after MQTT "
                    "reconnect");
      }
    } catch (const std::exception& error) {
      mqtt_connected_ = false;
      pending_state_waiting_for_reconnect_ = true;
      try {
        mqtt_session_->disconnect();
      } catch (const std::exception&) {
      }
      warn_mqtt_unavailable(
          std::string("failed to publish VDA5050 state to MQTT; retaining the ") +
          "latest snapshot for reconnect: " + error.what());
    }
  }

  void publish_state_to_ros(const std::string& payload) const {
    if (!state_publisher_) {
      return;
    }
    std_msgs::msg::String message;
    message.data = payload;
    state_publisher_->publish(message);
  }

  void warn_mqtt_unavailable(const std::string& message) {
    const auto now = std::chrono::steady_clock::now();
    if (last_mqtt_warn_.time_since_epoch().count() != 0 &&
        now - last_mqtt_warn_ < std::chrono::seconds(5)) {
      return;
    }
    last_mqtt_warn_ = now;
    RCLCPP_WARN(get_logger(), "%s", message.c_str());
  }

  std::string manufacturer_;
  std::string serial_number_;
  amr::MqttClientConfig mqtt_config_;
  std::string mqtt_order_topic_;
  std::string mqtt_instant_actions_topic_;
  std::string mqtt_state_topic_;
  std::string ros_order_topic_;
  std::string ros_instant_actions_topic_;
  std::string ros_state_input_topic_;
  std::string ros_state_output_topic_;
  int mqtt_reconnect_period_ms_{1000};
  bool mqtt_connected_{false};
  bool mqtt_connected_once_{false};
  bool pending_state_waiting_for_reconnect_{false};
  std::optional<std::string> latest_pending_state_payload_;
  std::unique_ptr<amr::PahoMqttSession> mqtt_session_;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr order_publisher_;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr
      instant_actions_publisher_;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr state_publisher_;
  rclcpp::Subscription<std_msgs::msg::String>::SharedPtr state_subscriber_;
  rclcpp::TimerBase::SharedPtr mqtt_reconnect_timer_;
  std::chrono::steady_clock::time_point last_mqtt_warn_{};
};

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<Vda5050MqttBridgeNode>());
  rclcpp::shutdown();
  return 0;
}
