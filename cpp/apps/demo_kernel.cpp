#include <iostream>

#include "amr/kernel.hpp"
#include "amr/vda5050.hpp"

int main() {
  amr::KernelEngine kernel;
  const auto order = kernel.create_order(
      {"WMS-20260802-0001", "WMS", "PICK-01", "DROP-01", 50});
  const auto outcome = kernel.dispatch_order(order.order_id);
  if (!outcome) {
    std::cerr << "dispatch failed" << std::endl;
    return 1;
  }

  const auto state = amr::build_mock_completed_state(outcome->dispatch.route_segment);
  const auto completed = kernel.apply_vda_state(state);
  if (!completed) {
    std::cerr << "state apply failed" << std::endl;
    return 1;
  }

  std::cout << "{"
            << "\"outcome\":" << amr::kernel_dispatch_outcome_to_json(*outcome)
            << ","
            << "\"state\":" << amr::build_vda5050_state_json(state) << ","
            << "\"completedOrder\":" << amr::transport_order_to_json(*completed)
            << "}" << std::endl;

  return 0;
}

