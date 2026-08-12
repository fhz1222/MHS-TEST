#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "amr/dispatch.hpp"
#include "amr/domain.hpp"
#include "amr/publisher.hpp"
#include "amr/repository.hpp"
#include "amr/recovery.hpp"
#include "amr/rmf_bridge.hpp"

namespace amr {

struct CreateTransportOrderRequest {
  std::string external_order_id;
  std::string source_system{"WMS"};
  std::string pickup_location_code;
  std::string dropoff_location_code;
  int priority{50};
  // Optional for the single-site legacy path, but callers should provide it
  // once runtime map activation is enabled so location resolution cannot
  // drift across sites that reuse business location codes.
  std::string site_code;
};

struct KernelDispatchOutcome {
  DispatchResult dispatch;
  PublishResult publish;
  bool idempotent_replay{false};
};

enum class KernelCancelRequestStatus {
  Accepted,
  NotFound,
  NotAllowed,
  Conflict,
  Inconsistent,
};

struct KernelCancelRequestResult {
  KernelCancelRequestStatus status{KernelCancelRequestStatus::NotAllowed};
  std::optional<TransportOrder> order;
  std::optional<PublishResult> publish;
  std::string action_id;
  bool idempotent_replay{false};
  std::string reason_code;
  std::string reason_message;
};

struct OrderControlRequest {
  std::string idempotency_key;
  std::string reason;
  // Vehicle-scoped aliases may fence the observed current owner without
  // creating a second command publisher. Empty means order-scoped request.
  std::string expected_vehicle_id;
};

enum class KernelOrderControlRequestStatus {
  Accepted,
  NotFound,
  NotAllowed,
  Conflict,
  Inconsistent,
};

struct KernelOrderControlRequestResult {
  KernelOrderControlRequestStatus status{
      KernelOrderControlRequestStatus::NotAllowed};
  std::optional<TransportOrder> order;
  std::optional<ControlCommand> command;
  std::optional<PublishResult> publish;
  bool idempotent_replay{false};
  std::string reason_code;
  std::string reason_message;
};

enum class RmfSubmissionApplyStatus {
  Applied,
  Rejected,
  Conflict,
  NotAllowed,
  NotFound,
  Inconsistent,
};

struct RmfSubmissionApplyResult {
  RmfSubmissionApplyStatus status{RmfSubmissionApplyStatus::NotAllowed};
  bool replayed{false};
  std::optional<KernelDispatchOutcome> outcome;
  std::optional<TransportOrder> order;
  std::string reason_code;
  std::string reason_message;
};

using RmfNavigationIntentApplyResult = RmfSubmissionApplyResult;

struct KernelRmfDispatchSnapshot {
  std::optional<TransportOrder> order;
  std::optional<DispatchResult> dispatch;
  std::optional<RmfSubmissionReceipt> receipt;
  std::optional<Vda5050OutboxMessage> outbox;
};

struct KernelHeartbeatOutcome {
  VehicleHeartbeatAssessment assessment;
  std::optional<Vehicle> vehicle;
  std::optional<TransportOrder> order;
};

struct KernelReconnectOutcome {
  ReconnectAssessment assessment;
  std::optional<TransportOrder> order;
  std::optional<Vehicle> vehicle;
};

struct KernelTaskFailureRecoveryOutcome {
  TaskFailureAssessment assessment;
  std::optional<TransportOrder> order;
  std::optional<Vehicle> vehicle;
  std::optional<KernelDispatchOutcome> reassign_outcome;
};

class KernelEngine {
 public:
  explicit KernelEngine(
      FileVdaOrderPublisher publisher = FileVdaOrderPublisher{},
      bool transactional_outbox_enabled = false);
  KernelEngine(RepositorySet repositories,
               FileVdaOrderPublisher publisher = FileVdaOrderPublisher{},
               bool transactional_outbox_enabled = false);

  void register_vehicle(const Vehicle& vehicle);

  std::optional<Vehicle> get_vehicle(const std::string& vehicle_id) const;

  std::optional<Vehicle> get_vehicle_by_vda_identity(
      const std::string& manufacturer, const std::string& serial_number) const;

  std::vector<Vehicle> list_vehicles() const;

  TransportOrder create_order(const CreateTransportOrderRequest& request);

  std::optional<TransportOrder> get_order(const std::string& order_id) const;

  std::optional<ControlCommand> get_cancel_command(
      const std::string& order_id) const;

  std::optional<ControlCommand> get_latest_control_command(
      const std::string& order_id) const;

  KernelOrderControlRequestResult get_order_control_command(
      const std::string& order_id, const std::string& command_id) const;

  std::vector<TransportOrder> list_orders() const;

  std::optional<KernelDispatchOutcome> dispatch_order(
      const std::string& order_id, const std::string& vehicle_id = "sim_amr_001");

  std::optional<KernelDispatchOutcome> dispatch_order_via_rmf(
      const std::string& order_id, RmfTaskClient& rmf_client);

  std::optional<RmfTaskRequest> begin_rmf_dispatch(
      const std::string& order_id);

  std::optional<KernelDispatchOutcome> apply_rmf_task_submission(
      const std::string& order_id, const RmfTaskSubmission& submission);

  RmfSubmissionApplyResult apply_rmf_task_submission_result(
      const std::string& order_id, const RmfTaskSubmission& submission);

  RmfNavigationIntentApplyResult apply_rmf_navigation_intent_result(
      const std::string& order_id, const RmfNavigationIntent& intent);

  std::optional<TransportOrder> pause_order(const std::string& order_id);

  std::optional<TransportOrder> resume_order(const std::string& order_id);

  KernelOrderControlRequestResult request_order_pause(
      const std::string& order_id, const OrderControlRequest& request);

  KernelOrderControlRequestResult request_order_resume(
      const std::string& order_id, const OrderControlRequest& request);

  KernelOrderControlRequestResult request_vehicle_pause(
      const std::string& vehicle_id, const OrderControlRequest& request);

  KernelOrderControlRequestResult request_vehicle_resume(
      const std::string& vehicle_id, const OrderControlRequest& request);

  std::optional<TransportOrder> cancel_order(const std::string& order_id);

  KernelCancelRequestResult request_order_cancel(
      const std::string& order_id);

  std::optional<TransportOrder> report_order_failure(
      const std::string& order_id, const std::string& reason);

  std::optional<KernelDispatchOutcome> reassign_order(
      const std::string& order_id, const std::string& vehicle_id);

  std::optional<Vehicle> pause_vehicle(const std::string& vehicle_id);

  std::optional<Vehicle> mark_vehicle_unstable(
      const std::string& vehicle_id);

  KernelHeartbeatOutcome handle_vehicle_heartbeat_timeout(
      const std::string& vehicle_id,
      std::chrono::milliseconds time_since_last_state,
      const VehicleHeartbeatPolicy& policy = VehicleHeartbeatPolicy{});

  std::optional<Vehicle> report_vehicle_offline(const std::string& vehicle_id);

  std::optional<Vehicle> manual_release_vehicle(const std::string& vehicle_id);

  KernelReconnectOutcome reconcile_reconnected_vehicle(
      const VdaState& state);

  KernelTaskFailureRecoveryOutcome handle_task_failure_recovery(
      const VdaState& state);

  std::optional<TransportOrder> apply_vda_state(const VdaState& state);

  std::optional<DispatchResult> get_dispatch_result(
      const std::string& order_id) const;

  std::optional<RmfSubmissionReceipt> get_rmf_submission_receipt(
      const std::string& order_id) const;

  KernelRmfDispatchSnapshot get_rmf_dispatch_snapshot(
      const std::string& order_id);

  bool transactional_outbox_enabled() const;

 private:
  static std::string internal_order_id_from_vda_order_id(
      const std::string& vda_order_id);

  std::optional<Vda5050OutboxMessage> enqueue_vda5050_order(
      DispatchResult& dispatch);
  PublishResult publish_or_queue(
      const DispatchResult& dispatch,
      const std::optional<Vda5050OutboxMessage>& outbox_message) const;
  std::optional<KernelDispatchOutcome> reassign_order_if_current(
      const std::string& order_id, const std::string& vehicle_id,
      const std::optional<TransportOrder>& expected_order);
  KernelOrderControlRequestResult request_order_pause_change(
      const std::string& order_id, ControlCommandType type,
      const OrderControlRequest& request,
      ControlRequestScope request_scope = ControlRequestScope::Order);
  KernelOrderControlRequestResult request_vehicle_pause_change(
      const std::string& vehicle_id, ControlCommandType type,
      const OrderControlRequest& request);

  FileVdaOrderPublisher publisher_;
  RepositorySet repositories_;
  bool transactional_outbox_enabled_{false};
};

std::string kernel_dispatch_outcome_to_json(const KernelDispatchOutcome& outcome);
std::string kernel_cancel_request_result_to_json(
    const KernelCancelRequestResult& result);
std::string kernel_order_control_request_result_to_json(
    const KernelOrderControlRequestResult& result,
    bool include_idempotent_replay = true);

}  // namespace amr
