#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "amr/json.hpp"
#include "amr/kernel.hpp"
#include "amr/kernel_gateway_bridge.hpp"
#include "amr/mqtt_session.hpp"
#include "amr/ros2_gazebo_mock_vehicle_adapter.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"

int run_closed_loop_scenario() {
  amr::KernelEngine kernel(
      amr::FileVdaOrderPublisher("sim-mqtt-loop-outbox"));
  auto session = std::make_shared<amr::InMemoryMqttSession>();

  amr::MqttClientConfig mqtt_config;
  mqtt_config.host = "in-memory";
  mqtt_config.port = 0;
  mqtt_config.topic_prefix = "vda5050/v3";
  mqtt_config.client_id = "amr-demo-sim-mqtt-closed-loop";

  amr::Vda5050MqttGateway gateway(mqtt_config, session);
  gateway.connect();

  std::vector<amr::KernelInboundStateResult> applied_states;
  gateway.subscribe_vehicle_inputs(
      [&kernel, &applied_states](const amr::Vda5050InboundMessage& message) {
        const auto result =
            amr::apply_vda5050_inbound_to_kernel(kernel, message);
        if (result.applied) {
          applied_states.push_back(result);
        }
      });

  const auto order = kernel.create_order(
      {"WMS-SIM-MQTT-20260802-0001", "WMS", "PICK-01", "DROP-01", 80});
  const auto dispatched = kernel.dispatch_order(order.order_id);
  if (!dispatched) {
    std::cerr << "dispatch failed" << std::endl;
    return 1;
  }

  amr::Ros2GazeboMockVehicleConfig vehicle_config;
  vehicle_config.vehicle_id = dispatched->dispatch.vehicle.vehicle_id;
  vehicle_config.manufacturer = dispatched->dispatch.vehicle.manufacturer;
  vehicle_config.serial_number = dispatched->dispatch.vehicle.serial_number;
  vehicle_config.ros_namespace =
      "/amr/" + dispatched->dispatch.vehicle.vehicle_id;
  vehicle_config.gazebo_model_name = dispatched->dispatch.vehicle.vehicle_id;
  vehicle_config.vda_topic_prefix = mqtt_config.topic_prefix;

  amr::Ros2GazeboMockVehicleAdapter adapter(vehicle_config);
  bool order_delivered = false;
  const auto order_topic =
      amr::vda_order_topic(dispatched->dispatch.route_segment,
                           mqtt_config.topic_prefix);
  session->subscribe(
      order_topic, mqtt_config.qos,
      [&adapter, &order_delivered](const amr::MqttMessage& message) {
        order_delivered = adapter.accept_order_json(message.payload);
      });

  const auto publish = gateway.publish_order(
      dispatched->dispatch.route_segment, dispatched->dispatch.vda_order_json);
  if (!order_delivered) {
    std::cerr << "mock vehicle did not accept MQTT order" << std::endl;
    return 2;
  }

  int ticks = 0;
  while (const auto tick = adapter.tick()) {
    ++ticks;
    session->publish(tick->vda_state_message);
  }

  const auto final_order = kernel.get_order(order.order_id);
  if (!final_order ||
      final_order->status != amr::TransportOrderStatus::Completed) {
    std::cerr << "kernel did not complete order from simulated MQTT states"
              << std::endl;
    return 3;
  }

  if (applied_states.empty()) {
    std::cerr << "gateway did not apply any vehicle state" << std::endl;
    return 4;
  }

  std::optional<amr::KernelInboundStateResult> final_state;
  for (const auto& state : applied_states) {
    if (state.order && state.order->status ==
                           amr::TransportOrderStatus::Completed) {
      final_state = state;
    }
  }
  if (!final_state) {
    std::cerr << "no completed state observed through gateway bridge"
              << std::endl;
    return 5;
  }

  std::cout << "{"
            << "\"orderId\":" << amr::quote(order.order_id) << ","
            << "\"vehicleId\":"
            << amr::quote(dispatched->dispatch.vehicle.vehicle_id) << ","
            << "\"publishTopic\":" << amr::quote(publish.topic) << ","
            << "\"stateTopic\":"
            << amr::quote(applied_states.back().topic) << ","
            << "\"ticks\":" << ticks << ","
            << "\"appliedStates\":" << applied_states.size() << ","
            << "\"finalStatus\":"
            << amr::quote(amr::to_string(final_order->status)) << ","
            << "\"poseTopic\":"
            << amr::quote("/amr/" +
                          dispatched->dispatch.vehicle.vehicle_id + "/pose")
            << "}" << std::endl;

  gateway.disconnect();
  return 0;
}
