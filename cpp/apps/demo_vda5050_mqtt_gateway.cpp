#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "amr/dispatch.hpp"
#include "amr/mqtt_session.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"

int main() {
  auto session = std::make_shared<amr::InMemoryMqttSession>();

  amr::MqttClientConfig config;
  config.host = "emqx";
  config.port = 1883;
  config.topic_prefix = "vda5050/v3";
  config.client_id = "amr-demo-vda5050-gateway";
  config.qos = 1;

  amr::Vda5050MqttGateway gateway(config, session);
  gateway.connect();

  std::vector<amr::Vda5050InboundMessage> inbound_messages;
  std::vector<amr::VdaState> parsed_states;
  gateway.subscribe_vehicle_inputs(
      [&inbound_messages, &parsed_states](
          const amr::Vda5050InboundMessage& message) {
        inbound_messages.push_back(message);
        if (message.channel == amr::Vda5050InboundChannel::State) {
          const auto state = amr::parse_vda5050_state_json(message.payload);
          if (state) {
            parsed_states.push_back(*state);
          }
        }
      });

  const auto order = amr::make_demo_transport_order();
  const auto vehicle = amr::make_demo_vehicle();
  const auto dispatch = amr::dispatch_dry_run(order, vehicle);

  const auto order_publish =
      gateway.publish_order(dispatch.route_segment, dispatch.vda_order_json);
  const auto pause_publish = gateway.publish_instant_action(
      vehicle.manufacturer, vehicle.serial_number, "pause", "ia_pause_001");

  const auto state = amr::build_mock_completed_state(dispatch.route_segment);
  session->publish(amr::MqttMessage{
      amr::vda_state_topic(vehicle.manufacturer, vehicle.serial_number,
                           config.topic_prefix),
      amr::build_vda5050_state_json(state),
      config.qos,
      false,
  });
  session->publish(amr::MqttMessage{
      amr::vda_connection_topic(vehicle.manufacturer, vehicle.serial_number,
                                config.topic_prefix),
      "{\"connectionState\":\"ONLINE\"}",
      config.qos,
      false,
  });

  std::cout << "{"
            << "\"connected\":" << (gateway.is_connected() ? "true" : "false")
            << ","
            << "\"orderTopic\":\"" << order_publish.topic << "\","
            << "\"instantActionTopic\":\"" << pause_publish.topic << "\","
            << "\"publishedMessages\":" << session->published_messages().size()
            << ","
            << "\"inboundMessages\":" << inbound_messages.size()
            << ","
            << "\"parsedStates\":" << parsed_states.size()
            << ","
            << "\"lastParsedNode\":\""
            << (parsed_states.empty() ? "none" : parsed_states.back().last_node_id)
            << "\","
            << "\"lastInboundChannel\":\""
            << (inbound_messages.empty()
                    ? "none"
                    : amr::to_string(inbound_messages.back().channel))
            << "\""
            << "}" << std::endl;

  gateway.disconnect();
  return 0;
}
