#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "amr/json.hpp"
#include "amr/kernel.hpp"
#include "amr/kernel_gateway_bridge.hpp"
#include "amr/paho_mqtt_session.hpp"
#include "amr/ros2_gazebo_mock_vehicle_adapter.hpp"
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

int main() {
  if (!amr::is_paho_mqtt_runtime_available()) {
    std::cerr << "Paho MQTT C++ support is not enabled in this build"
              << std::endl;
    return 2;
  }

  amr::MqttClientConfig gateway_config;
  gateway_config.host = env_or("AMR_MQTT_HOST", "127.0.0.1");
  gateway_config.port = env_int_or("AMR_MQTT_PORT", 1884);
  gateway_config.topic_prefix =
      env_or("AMR_MQTT_TOPIC_PREFIX", "vda5050/v3");
  gateway_config.client_id = "amr-real-mqtt-gateway";
  gateway_config.username = env_or("AMR_MQTT_USERNAME", "");
  gateway_config.password = env_or("AMR_MQTT_PASSWORD", "");
  gateway_config.qos = env_int_or("AMR_MQTT_QOS", 1);

  const auto timeout = std::chrono::seconds(
      env_int_or("AMR_MQTT_SMOKE_TIMEOUT_SECONDS", 15));

  amr::KernelEngine kernel(
      amr::FileVdaOrderPublisher("real-mqtt-smoke-outbox"));
  const auto order = kernel.create_order(
      {"WMS-REAL-MQTT-SMOKE", "WMS", "PICK-01", "DROP-01", 90});
  const auto dispatched = kernel.dispatch_order(order.order_id);
  if (!dispatched) {
    std::cerr << "dispatch failed" << std::endl;
    return 3;
  }

  auto gateway_session = std::make_shared<amr::PahoMqttSession>(
      amr::make_paho_options_from_config(gateway_config));
  amr::Vda5050MqttGateway gateway(gateway_config, gateway_session);

  amr::MqttClientConfig vehicle_mqtt_config = gateway_config;
  vehicle_mqtt_config.client_id = "amr-real-mqtt-vehicle";
  auto vehicle_session = std::make_shared<amr::PahoMqttSession>(
      amr::make_paho_options_from_config(vehicle_mqtt_config));

  std::mutex state_mutex;
  std::condition_variable state_condition;
  std::vector<amr::KernelInboundStateResult> applied_states;
  bool completed = false;
  std::string final_state_topic;

  gateway.connect();
  gateway.subscribe_vehicle_inputs(
      [&](const amr::Vda5050InboundMessage& message) {
        std::lock_guard<std::mutex> lock(state_mutex);
        const auto result =
            amr::apply_vda5050_inbound_to_kernel(kernel, message);
        if (!result.applied) {
          return;
        }
        applied_states.push_back(result);
        final_state_topic = message.topic;
        if (result.order && result.order->status ==
                                amr::TransportOrderStatus::Completed) {
          completed = true;
          state_condition.notify_all();
        }
      });

  amr::Ros2GazeboMockVehicleConfig adapter_config;
  adapter_config.vehicle_id = dispatched->dispatch.vehicle.vehicle_id;
  adapter_config.manufacturer = dispatched->dispatch.vehicle.manufacturer;
  adapter_config.serial_number = dispatched->dispatch.vehicle.serial_number;
  adapter_config.ros_namespace =
      "/amr/" + dispatched->dispatch.vehicle.vehicle_id;
  adapter_config.gazebo_model_name =
      dispatched->dispatch.vehicle.vehicle_id;
  adapter_config.vda_topic_prefix = gateway_config.topic_prefix;
  amr::Ros2GazeboMockVehicleAdapter adapter(adapter_config);

  std::mutex order_mutex;
  std::condition_variable order_condition;
  bool order_delivered = false;
  const auto order_topic = amr::vda_order_topic(
      dispatched->dispatch.route_segment, gateway_config.topic_prefix);

  vehicle_session->connect();
  vehicle_session->subscribe(
      order_topic, vehicle_mqtt_config.qos,
      [&](const amr::MqttMessage& message) {
        const bool accepted = adapter.accept_order_json(message.payload);
        {
          std::lock_guard<std::mutex> lock(order_mutex);
          order_delivered = accepted;
        }
        order_condition.notify_all();
      });

  const auto publish = gateway.publish_order(
      dispatched->dispatch.route_segment, dispatched->dispatch.vda_order_json);

  {
    std::unique_lock<std::mutex> lock(order_mutex);
    if (!order_condition.wait_for(
            lock, timeout, [&order_delivered] { return order_delivered; })) {
      std::cerr << "vehicle did not receive order through real MQTT broker"
                << std::endl;
      return 4;
    }
  }

  int ticks = 0;
  while (const auto tick = adapter.tick()) {
    ++ticks;
    vehicle_session->publish(tick->vda_state_message);
  }

  std::size_t applied_state_count = 0;
  std::string final_status;
  {
    std::unique_lock<std::mutex> lock(state_mutex);
    if (!state_condition.wait_for(lock, timeout,
                                  [&completed] { return completed; })) {
      std::cerr << "kernel did not complete order from real MQTT states"
                << std::endl;
      return 5;
    }
    const auto final_order = kernel.get_order(order.order_id);
    if (!final_order) {
      std::cerr << "completed order was not found" << std::endl;
      return 6;
    }
    final_status = amr::to_string(final_order->status);
    applied_state_count = applied_states.size();
  }

  vehicle_session->disconnect();
  gateway.disconnect();

  std::cout << "{"
            << "\"broker\":"
            << amr::quote(gateway_config.host + ":" +
                          std::to_string(gateway_config.port))
            << ",\"transport\":\"paho-mqtt-cpp\""
            << ",\"orderId\":" << amr::quote(order.order_id)
            << ",\"vehicleId\":"
            << amr::quote(dispatched->dispatch.vehicle.vehicle_id)
            << ",\"publishTopic\":" << amr::quote(publish.topic)
            << ",\"stateTopic\":" << amr::quote(final_state_topic)
            << ",\"ticks\":" << ticks
            << ",\"appliedStates\":" << applied_state_count
            << ",\"finalStatus\":" << amr::quote(final_status) << "}"
            << std::endl;
  return 0;
}
