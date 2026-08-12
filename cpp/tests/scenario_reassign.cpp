#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "amr/dispatch.hpp"
#include "amr/json.hpp"
#include "amr/kernel.hpp"
#include "amr/kernel_gateway_bridge.hpp"
#include "amr/mqtt_session.hpp"
#include "amr/ros2_gazebo_mock_vehicle_adapter.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"

namespace {

std::string vehicle_order_topic(const std::string& prefix,
                                const std::string& manufacturer,
                                const std::string& serial_number) {
  return prefix + "/" + manufacturer + "/" + serial_number + "/order";
}

amr::Ros2GazeboMockVehicleConfig make_sim_vehicle_config(
    const std::string& vehicle_id, const std::string& serial_number,
    const std::string& topic_prefix) {
  amr::Ros2GazeboMockVehicleConfig config;
  config.vehicle_id = vehicle_id;
  config.manufacturer = "demo";
  config.serial_number = serial_number;
  config.ros_namespace = "/amr/" + vehicle_id;
  config.gazebo_model_name = vehicle_id;
  config.vda_topic_prefix = topic_prefix;
  return config;
}

bool publish_one_tick(amr::InMemoryMqttSession& session,
                      amr::Ros2GazeboMockVehicleAdapter& adapter) {
  const auto tick = adapter.tick();
  if (!tick) {
    return false;
  }
  session.publish(tick->vda_state_message);
  return true;
}

}  // namespace

int run_reassign_scenario() {
  amr::KernelEngine kernel(
      amr::FileVdaOrderPublisher("sim-mqtt-reassign-loop-outbox"));
  auto spare_vehicle = amr::make_demo_vehicle();
  spare_vehicle.vehicle_id = "sim_amr_002";
  spare_vehicle.code = "SIM-AMR-002";
  spare_vehicle.serial_number = "sim-002";
  kernel.register_vehicle(spare_vehicle);

  auto session = std::make_shared<amr::InMemoryMqttSession>();

  amr::MqttClientConfig mqtt_config;
  mqtt_config.host = "in-memory";
  mqtt_config.port = 0;
  mqtt_config.topic_prefix = "vda5050/v3";
  mqtt_config.client_id = "amr-demo-sim-mqtt-reassign-loop";

  amr::Vda5050MqttGateway gateway(mqtt_config, session);
  gateway.connect();

  std::vector<amr::KernelInboundStateResult> applied_states;
  std::vector<amr::PublishResult> reassign_publishes;
  gateway.subscribe_vehicle_inputs(
      [&kernel, &gateway, &applied_states, &reassign_publishes](
          const amr::Vda5050InboundMessage& message) {
        const auto result =
            amr::apply_vda5050_inbound_to_kernel(kernel, message);
        if (!result.applied) {
          return;
        }

        applied_states.push_back(result);
        if (result.reassign_outcome) {
          reassign_publishes.push_back(gateway.publish_order(
              result.reassign_outcome->dispatch.route_segment,
              result.reassign_outcome->dispatch.vda_order_json));
        }
      });

  auto primary_adapter = amr::Ros2GazeboMockVehicleAdapter(
      make_sim_vehicle_config("sim_amr_001", "sim-001",
                              mqtt_config.topic_prefix));
  auto spare_adapter = amr::Ros2GazeboMockVehicleAdapter(
      make_sim_vehicle_config("sim_amr_002", "sim-002",
                              mqtt_config.topic_prefix));

  bool primary_order_delivered = false;
  bool spare_order_delivered = false;
  session->subscribe(
      vehicle_order_topic(mqtt_config.topic_prefix, "demo", "sim-001"),
      mqtt_config.qos,
      [&primary_adapter, &primary_order_delivered](
          const amr::MqttMessage& message) {
        primary_order_delivered =
            primary_adapter.accept_order_json(message.payload);
      });
  session->subscribe(
      vehicle_order_topic(mqtt_config.topic_prefix, "demo", "sim-002"),
      mqtt_config.qos,
      [&spare_adapter, &spare_order_delivered](
          const amr::MqttMessage& message) {
        spare_order_delivered =
            spare_adapter.accept_order_json(message.payload);
      });

  const auto order = kernel.create_order(
      {"WMS-SIM-MQTT-REASSIGN-20260802-0001", "WMS", "PICK-01", "DROP-01",
       90});
  const auto dispatched = kernel.dispatch_order(order.order_id);
  if (!dispatched) {
    std::cerr << "dispatch failed" << std::endl;
    return 1;
  }

  const auto initial_publish = gateway.publish_order(
      dispatched->dispatch.route_segment, dispatched->dispatch.vda_order_json);
  if (!primary_order_delivered) {
    std::cerr << "primary mock vehicle did not accept MQTT order" << std::endl;
    return 2;
  }

  const auto first_primary_tick = primary_adapter.tick();
  if (!first_primary_tick) {
    std::cerr << "primary mock vehicle emitted no initial state" << std::endl;
    return 3;
  }
  session->publish(first_primary_tick->vda_state_message);

  auto failure_state = first_primary_tick->state;
  failure_state.has_errors = true;
  failure_state.error_types = {"VEHICLE_ERROR"};
  session->publish(amr::MqttMessage{
      first_primary_tick->vda_state_message.topic,
      amr::build_vda5050_state_json(failure_state),
      mqtt_config.qos,
      false,
  });

  if (reassign_publishes.empty() || !spare_order_delivered) {
    std::cerr << "task failure did not publish a reassigned MQTT order"
              << std::endl;
    return 4;
  }

  int spare_ticks = 0;
  while (publish_one_tick(*session, spare_adapter)) {
    ++spare_ticks;
  }

  const auto final_order = kernel.get_order(order.order_id);
  const auto failed_primary = kernel.get_vehicle("sim_amr_001");
  const auto reassigned_spare = kernel.get_vehicle("sim_amr_002");
  if (!final_order ||
      final_order->status != amr::TransportOrderStatus::Completed ||
      final_order->assigned_vehicle_id != "sim_amr_002" ||
      !failed_primary || failed_primary->status != amr::VehicleStatus::Error ||
      !reassigned_spare ||
      reassigned_spare->status != amr::VehicleStatus::Idle) {
    std::cerr << "reassign MQTT loop did not finish in expected state"
              << std::endl;
    return 5;
  }

  std::optional<amr::KernelInboundStateResult> failure_result;
  for (const auto& state : applied_states) {
    if (state.task_failure_assessment) {
      failure_result = state;
    }
  }
  if (!failure_result ||
      failure_result->task_failure_assessment->decision !=
          amr::TaskFailureDecision::ReassignVehicle) {
    std::cerr << "task failure assessment was not REASSIGN_VEHICLE"
              << std::endl;
    return 6;
  }

  std::cout << "{"
            << "\"orderId\":" << amr::quote(order.order_id) << ","
            << "\"initialVehicleId\":\"sim_amr_001\","
            << "\"reassignedVehicleId\":\"sim_amr_002\","
            << "\"initialPublishTopic\":"
            << amr::quote(initial_publish.topic) << ","
            << "\"reassignPublishTopic\":"
            << amr::quote(reassign_publishes.back().topic) << ","
            << "\"failureDecision\":"
            << amr::quote(amr::to_string(
                   failure_result->task_failure_assessment->decision))
            << ","
            << "\"primaryStatus\":"
            << amr::quote(amr::to_string(failed_primary->status)) << ","
            << "\"spareStatus\":"
            << amr::quote(amr::to_string(reassigned_spare->status)) << ","
            << "\"spareTicks\":" << spare_ticks << ","
            << "\"appliedStates\":" << applied_states.size() << ","
            << "\"finalStatus\":"
            << amr::quote(amr::to_string(final_order->status))
            << "}" << std::endl;

  gateway.disconnect();
  return 0;
}
