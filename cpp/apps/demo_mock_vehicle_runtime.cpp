#include <iostream>
#include <optional>
#include <vector>

#include "amr/json.hpp"
#include "amr/kernel.hpp"
#include "amr/mock_vehicle_runtime.hpp"

int main() {
  amr::KernelEngine kernel(amr::FileVdaOrderPublisher{"mock-vehicle-outbox"});

  amr::CreateTransportOrderRequest request;
  request.external_order_id = "WMS-MOCK-001";
  request.source_system = "WMS";
  request.pickup_location_code = "PICK-01";
  request.dropoff_location_code = "DROP-01";
  request.priority = 80;

  const auto order = kernel.create_order(request);
  const auto outcome = kernel.dispatch_order(order.order_id);
  if (!outcome) {
    std::cerr << "dispatch failed\n";
    return 1;
  }

  amr::MockVehicleRuntime vehicle(
      outcome->dispatch.route_segment.manufacturer,
      outcome->dispatch.route_segment.serial_number);
  if (!vehicle.accept_order_json(outcome->dispatch.vda_order_json)) {
    std::cerr << "mock vehicle rejected VDA5050 order\n";
    return 1;
  }

  std::vector<amr::VdaState> emitted_states;
  std::optional<amr::TransportOrder> latest_order;
  while (const auto state = vehicle.advance()) {
    emitted_states.push_back(*state);
    latest_order = kernel.apply_vda_state(*state);
    if (!latest_order) {
      std::cerr << "kernel rejected mock VDA5050 state\n";
      return 1;
    }
  }

  if (!latest_order) {
    std::cerr << "mock vehicle emitted no state\n";
    return 1;
  }

  std::cout << "{"
            << "\"orderId\":" << amr::quote(latest_order->order_id) << ","
            << "\"stateCount\":" << emitted_states.size() << ","
            << "\"firstNodeId\":"
            << amr::quote(emitted_states.front().last_node_id) << ","
            << "\"lastNodeId\":"
            << amr::quote(emitted_states.back().last_node_id) << ","
            << "\"lastNodeSequenceId\":"
            << emitted_states.back().last_node_sequence_id << ","
            << "\"finalStatus\":"
            << amr::quote(amr::to_string(latest_order->status)) << ","
            << "\"completedSteps\":" << latest_order->completed_steps << ","
            << "\"totalSteps\":" << latest_order->total_steps << "}\n";
  return 0;
}
