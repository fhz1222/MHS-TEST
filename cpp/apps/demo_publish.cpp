#include <iostream>

#include "amr/dispatch.hpp"
#include "amr/publisher.hpp"

int main() {
  const auto order = amr::make_demo_transport_order();
  const auto vehicle = amr::make_demo_vehicle();
  const auto dispatch = amr::dispatch_dry_run(order, vehicle);

  const amr::FileVdaOrderPublisher publisher;
  const auto result =
      publisher.publish_order(dispatch.route_segment, dispatch.vda_order_json);

  std::cout << "{"
            << "\"mode\":\"" << result.mode << "\","
            << "\"topic\":\"" << result.topic << "\","
            << "\"target\":\"" << result.target << "\""
            << "}" << std::endl;

  return 0;
}

