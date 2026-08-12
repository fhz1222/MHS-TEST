#include <iostream>

#include "amr/dispatch.hpp"
#include "amr/vda5050.hpp"

int main() {
  const auto order = amr::make_demo_transport_order();
  const auto vehicle = amr::make_demo_vehicle();
  const auto dispatch = amr::dispatch_dry_run(order, vehicle);
  const auto state = amr::build_mock_completed_state(dispatch.route_segment);
  const auto completed_order = amr::complete_order_from_state(dispatch.order, state);

  std::cout << "{"
            << "\"dispatch\":" << amr::dispatch_result_to_json(dispatch) << ","
            << "\"vehicleState\":" << amr::build_vda5050_state_json(state) << ","
            << "\"completedOrder\":" << amr::transport_order_to_json(completed_order)
            << "}" << std::endl;

  return 0;
}

