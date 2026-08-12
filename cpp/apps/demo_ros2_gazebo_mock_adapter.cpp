#include <iostream>
#include <optional>

#include "amr/json.hpp"
#include "amr/kernel.hpp"
#include "amr/ros2_gazebo_mock_vehicle_adapter.hpp"

int main() {
  amr::KernelEngine kernel(
      amr::FileVdaOrderPublisher{"ros2-gazebo-mock-outbox"});

  amr::CreateTransportOrderRequest request;
  request.external_order_id = "WMS-ROS2-GAZEBO-001";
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

  amr::Ros2GazeboMockVehicleConfig config;
  config.vehicle_id = outcome->dispatch.vehicle.vehicle_id;
  config.manufacturer = outcome->dispatch.vehicle.manufacturer;
  config.serial_number = outcome->dispatch.vehicle.serial_number;
  config.ros_namespace = "/amr/" + outcome->dispatch.vehicle.vehicle_id;
  config.gazebo_model_name = outcome->dispatch.vehicle.vehicle_id;

  amr::Ros2GazeboMockVehicleAdapter adapter(config);
  if (!adapter.accept_order_json(outcome->dispatch.vda_order_json)) {
    std::cerr << "adapter rejected VDA5050 order\n";
    return 1;
  }

  int tick_count = 0;
  std::optional<amr::Ros2GazeboMockVehicleTick> last_tick;
  std::optional<amr::TransportOrder> latest_order;
  while (const auto tick = adapter.tick()) {
    ++tick_count;
    last_tick = *tick;
    latest_order = kernel.apply_vda_state(tick->state);
    if (!latest_order) {
      std::cerr << "kernel rejected adapter state\n";
      return 1;
    }
  }

  if (!last_tick || !latest_order) {
    std::cerr << "adapter emitted no tick\n";
    return 1;
  }

  std::cout << "{"
            << "\"vehicleId\":" << amr::quote(config.vehicle_id) << ","
            << "\"ticks\":" << tick_count << ","
            << "\"rosPoseTopic\":"
            << amr::quote(last_tick->ros_pose_topic) << ","
            << "\"vdaStateTopic\":"
            << amr::quote(last_tick->vda_state_message.topic) << ","
            << "\"lastNodeId\":"
            << amr::quote(last_tick->state.last_node_id) << ","
            << "\"lastNodeSequenceId\":"
            << last_tick->state.last_node_sequence_id << ","
            << "\"lastX\":" << last_tick->pose.x << ","
            << "\"finalStatus\":"
            << amr::quote(amr::to_string(latest_order->status))
            << "}\n";
  return 0;
}
