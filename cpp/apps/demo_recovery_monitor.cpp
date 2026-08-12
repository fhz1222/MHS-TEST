#include <chrono>
#include <iostream>

#include "amr/dispatch.hpp"
#include "amr/kernel.hpp"
#include "amr/publisher.hpp"
#include "amr/recovery.hpp"

int main() {
  amr::KernelEngine kernel(
      amr::FileVdaOrderPublisher("recovery-demo-outbox"));
  auto spare_vehicle = amr::make_demo_vehicle();
  spare_vehicle.vehicle_id = "sim_amr_002";
  spare_vehicle.code = "SIM-AMR-002";
  spare_vehicle.serial_number = "sim-002";
  kernel.register_vehicle(spare_vehicle);

  const auto order = kernel.create_order(
      {"WMS-RECOVERY-20260802-0001", "WMS", "PICK-01", "DROP-01", 80});
  const auto dispatched = kernel.dispatch_order(order.order_id);
  if (!dispatched) {
    std::cerr << "dispatch failed" << std::endl;
    return 1;
  }

  const auto vehicle = kernel.get_vehicle("sim_amr_001");
  if (!vehicle) {
    std::cerr << "vehicle not found" << std::endl;
    return 1;
  }

  const auto unstable = amr::assess_vehicle_heartbeat(
      *vehicle, std::chrono::milliseconds(3000));
  std::cout << "\"heartbeatUnstable\":"
            << amr::vehicle_heartbeat_assessment_to_json(unstable)
            << std::endl;

  const auto offline = amr::assess_vehicle_heartbeat(
      *vehicle, std::chrono::milliseconds(10000));
  std::cout << "\"heartbeatOffline\":"
            << amr::vehicle_heartbeat_assessment_to_json(offline)
            << std::endl;

  kernel.report_vehicle_offline("sim_amr_001");

  amr::VdaState reconnect_state;
  reconnect_state.manufacturer = "demo";
  reconnect_state.serial_number = "sim-001";
  reconnect_state.order_id = dispatched->dispatch.route_segment.vda_order_id;
  reconnect_state.order_update_id =
      dispatched->dispatch.route_segment.order_update_id;
  reconnect_state.last_node_id = "N-PICK-01";
  reconnect_state.last_node_sequence_id = 2;

  const auto reconnected =
      kernel.reconcile_reconnected_vehicle(reconnect_state);
  std::cout << "\"reconnect\":"
            << amr::reconnect_assessment_to_json(reconnected.assessment)
            << std::endl;

  amr::VdaState vehicle_error_state = reconnect_state;
  vehicle_error_state.has_errors = true;
  vehicle_error_state.error_types = {"VEHICLE_ERROR"};
  const auto task_failure =
      kernel.handle_task_failure_recovery(vehicle_error_state);
  std::cout << "\"taskFailure\":"
            << amr::task_failure_assessment_to_json(task_failure.assessment)
            << std::endl;
  if (task_failure.reassign_outcome) {
    std::cout << "\"reassign\":"
              << amr::kernel_dispatch_outcome_to_json(
                     *task_failure.reassign_outcome)
              << std::endl;
  }

  return reconnected.assessment.decision == amr::ReconnectDecision::AutoResume
                 && task_failure.assessment.decision ==
                        amr::TaskFailureDecision::ReassignVehicle
                 && task_failure.reassign_outcome.has_value()
             ? 0
             : 1;
}
