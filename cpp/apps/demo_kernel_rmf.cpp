#include <iostream>

#include "amr/kernel.hpp"
#include "amr/rmf_bridge.hpp"
#include "amr/vda5050.hpp"

int main() {
  amr::KernelEngine kernel(amr::FileVdaOrderPublisher("kernel-rmf-demo-outbox"));
  amr::InMemoryRmfTaskClient rmf_client;

  const auto order = kernel.create_order(
      {"WMS-RMF-20260802-0001", "WMS", "PICK-01", "DROP-01", 80});
  const auto outcome = kernel.dispatch_order_via_rmf(order.order_id, rmf_client);
  if (!outcome) {
    std::cerr << "RMF dispatch failed" << std::endl;
    return 1;
  }

  const auto state =
      amr::build_mock_completed_state(outcome->dispatch.route_segment);
  const auto completed = kernel.apply_vda_state(state);
  if (!completed) {
    std::cerr << "RMF dispatched state apply failed" << std::endl;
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
