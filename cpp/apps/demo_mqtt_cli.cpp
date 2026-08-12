#include <iostream>
#include <string>

#include "amr/dispatch.hpp"
#include "amr/publisher.hpp"

int main(int argc, char** argv) {
  bool publish = false;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--publish") {
      publish = true;
    }
  }

  const auto order = amr::make_demo_transport_order();
  const auto vehicle = amr::make_demo_vehicle();
  const auto dispatch = amr::dispatch_dry_run(order, vehicle);

  amr::MqttClientConfig config;
  config.host = "localhost";
  config.port = 1884;
  config.topic_prefix = "vda5050/v3";
  config.client_id = "amr-demo-mqtt-cli";
  config.qos = 1;

  const amr::MqttCliVdaOrderPublisher publisher(config);

  if (!publish) {
    std::cout << publisher.build_command(dispatch.route_segment,
                                         dispatch.vda_order_json)
              << std::endl;
    return 0;
  }

  const auto result =
      publisher.publish_order(dispatch.route_segment, dispatch.vda_order_json);
  std::cout << "{"
            << "\"mode\":\"" << result.mode << "\","
            << "\"topic\":\"" << result.topic << "\","
            << "\"target\":\"" << result.target << "\""
            << "}" << std::endl;

  return 0;
}

