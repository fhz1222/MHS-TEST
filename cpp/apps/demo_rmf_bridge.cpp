#include <iostream>
#include <vector>

#include "amr/dispatch.hpp"
#include "amr/rmf_bridge.hpp"
#include "amr/vda5050.hpp"

int main() {
  const auto order = amr::make_demo_transport_order();
  const auto vehicle = amr::make_demo_vehicle();
  const auto request = amr::build_rmf_task_request(order);
  const auto api_request = amr::build_rmf_dispatch_api_request_json(
      request, 1785756000000, "mhs-kernel-demo", vehicle.fleet_id);

  amr::InMemoryRmfTaskClient rmf_client;
  const auto submission = rmf_client.submit_task(request, {vehicle});
  if (!submission.accepted || !submission.route_plan) {
    std::cerr << "RMF task submission failed: " << submission.message
              << std::endl;
    return 1;
  }

  const auto segment = amr::convert_rmf_plan_to_route_segment(
      *submission.route_plan, order, vehicle);
  const auto vda_order_json = amr::build_vda5050_order_json(segment);

  std::cout << "{"
            << "\"rmfApiRequest\":" << api_request << ","
            << "\"rmfSubmission\":"
            << amr::rmf_task_submission_to_json(submission)
            << ","
            << "\"vdaOrder\":" << vda_order_json
            << "}" << std::endl;

  return 0;
}
