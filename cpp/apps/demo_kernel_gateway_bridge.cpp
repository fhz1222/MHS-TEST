#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "amr/kernel.hpp"
#include "amr/kernel_gateway_bridge.hpp"
#include "amr/mqtt_session.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"

int main() {
  amr::KernelEngine kernel(
      amr::FileVdaOrderPublisher("kernel-gateway-bridge-demo-outbox"));
  auto session = std::make_shared<amr::InMemoryMqttSession>();

  amr::MqttClientConfig config;
  config.topic_prefix = "vda5050/v3";
  config.client_id = "amr-demo-kernel-gateway-bridge";

  amr::Vda5050MqttGateway gateway(config, session);
  gateway.connect();

  std::vector<amr::KernelInboundStateResult> applied_results;
  gateway.subscribe_vehicle_inputs(
      [&kernel, &applied_results](const amr::Vda5050InboundMessage& message) {
        const auto result =
            amr::apply_vda5050_inbound_to_kernel(kernel, message);
        if (result.applied) {
          applied_results.push_back(result);
        }
      });

  const auto order = kernel.create_order(
      {"WMS-GW-20260802-0001", "WMS", "PICK-01", "DROP-01", 80});
  const auto outcome = kernel.dispatch_order(order.order_id);
  if (!outcome) {
    std::cerr << "dispatch failed" << std::endl;
    return 1;
  }

  const auto completed_state =
      amr::build_mock_completed_state(outcome->dispatch.route_segment);
  session->publish(amr::MqttMessage{
      amr::vda_state_topic(outcome->dispatch.vehicle.manufacturer,
                           outcome->dispatch.vehicle.serial_number,
                           config.topic_prefix),
      amr::build_vda5050_state_json(completed_state),
      config.qos,
      false,
  });

  if (applied_results.empty()) {
    std::cerr << "state was not applied to kernel" << std::endl;
    return 2;
  }

  std::cout << amr::kernel_inbound_state_result_to_json(applied_results.back())
            << std::endl;

  gateway.disconnect();
  return 0;
}
