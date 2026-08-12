#include <algorithm>
#include <cassert>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "amr/kernel.hpp"
#include "amr/kernel_http_service.hpp"
#include "amr/mqtt_session.hpp"
#include "amr/repository.hpp"
#include "amr/sha256.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_outbox.hpp"

namespace {

class HookedTransactionRunner final : public amr::TransactionRunner {
 public:
  void arm(std::function<void()> hook) {
    hook_ = std::move(hook);
    armed_ = true;
  }

  void run_in_transaction(
      const std::function<void()>& operation) override {
    operation();
    if (armed_) {
      armed_ = false;
      hook_();
    }
  }

 private:
  std::function<void()> hook_;
  bool armed_{false};
};

class HidingOrderRepository final : public amr::OrderRepository {
 public:
  HidingOrderRepository(std::shared_ptr<amr::OrderRepository> delegate,
                        std::string hidden_order_id)
      : delegate_(std::move(delegate)),
        hidden_order_id_(std::move(hidden_order_id)) {}

  void save(const amr::TransportOrder& order) override {
    delegate_->save(order);
  }

  std::optional<amr::TransportOrder> find_by_id(
      const std::string& order_id) const override {
    return order_id == hidden_order_id_ ? std::nullopt
                                        : delegate_->find_by_id(order_id);
  }

  std::optional<amr::TransportOrder> find_by_id_for_update(
      const std::string& order_id) override {
    return order_id == hidden_order_id_
               ? std::nullopt
               : delegate_->find_by_id_for_update(order_id);
  }

  std::vector<amr::TransportOrder> list() const override {
    auto orders = delegate_->list();
    orders.erase(std::remove_if(
                     orders.begin(), orders.end(), [&](const auto& order) {
                       return order.order_id == hidden_order_id_;
                     }),
                 orders.end());
    return orders;
  }

 private:
  std::shared_ptr<amr::OrderRepository> delegate_;
  std::string hidden_order_id_;
};

struct Harness {
  explicit Harness(const std::string& name)
      : repositories(amr::make_in_memory_repositories()),
        kernel(repositories,
               amr::FileVdaOrderPublisher("unused-" + name + "-outbox"),
               true),
        mqtt(std::make_shared<amr::InMemoryMqttSession>()),
        transport(
            std::make_shared<amr::MqttSessionOutboxTransport>(mqtt, name)),
        worker(repositories.outbox, transport,
               amr::Vda5050OutboxWorkerConfig{name + "-worker", 30, 0, 0,
                                               3}) {}

  amr::RepositorySet repositories;
  amr::KernelEngine kernel;
  std::shared_ptr<amr::InMemoryMqttSession> mqtt;
  std::shared_ptr<amr::MqttSessionOutboxTransport> transport;
  amr::Vda5050OutboxWorker worker;
};

amr::Vda5050OutboxMessage publish_next(Harness& harness) {
  const auto result = harness.worker.run_once();
  assert(result.status == amr::Vda5050OutboxWorkerStatus::Published);
  assert(result.message.has_value());
  assert(result.publish.has_value());
  assert(result.message->status == amr::Vda5050OutboxStatus::Published);
  assert(result.publish->delivery_phase == "BROKER_ACKNOWLEDGED");
  return *result.message;
}

amr::Vda5050OutboxMessage control_message(
    const Harness& harness, const amr::ControlCommand& command) {
  const auto message =
      harness.repositories.outbox->find_by_control_command_id(
          command.command_id);
  assert(message.has_value());
  return *message;
}

std::string wire_action_type(const amr::ControlCommandType type) {
  switch (type) {
    case amr::ControlCommandType::CancelOrder:
      return "cancelOrder";
    case amr::ControlCommandType::StartPause:
      return "startPause";
    case amr::ControlCommandType::StopPause:
      return "stopPause";
  }
  return "";
}

void assert_pause_wire(const amr::Vda5050OutboxMessage& message,
                       const amr::ControlCommand& command) {
  assert(message.message_type == "INSTANT_ACTION");
  assert(message.control_command_id == command.command_id);
  assert(message.payload.find("\"actionType\":\"" +
                              wire_action_type(command.type) + "\"") !=
         std::string::npos);
  assert(message.payload.find("\"actionId\":\"" + command.action_id +
                              "\"") != std::string::npos);
  assert(message.payload.find("\"headerId\":" +
                              std::to_string(command.header_id)) !=
         std::string::npos);
  assert(message.payload.find("\"blockingType\":\"NONE\"") !=
         std::string::npos);
  assert(message.payload.find("actionParameters") == std::string::npos);
}

amr::VdaState state_at_retained_node(
    const amr::DispatchResult& dispatch) {
  assert(!dispatch.route_segment.nodes.empty());
  const auto& node = dispatch.route_segment.nodes.front();
  amr::VdaState state;
  state.manufacturer = dispatch.route_segment.manufacturer;
  state.serial_number = dispatch.route_segment.serial_number;
  state.order_id = dispatch.route_segment.vda_order_id;
  state.order_update_id = dispatch.route_segment.order_update_id;
  state.last_node_id = node.node_id;
  state.last_node_sequence_id = node.sequence_id;
  return state;
}

amr::VdaState control_state(const amr::VdaState& base,
                            const amr::ControlCommand& command,
                            const std::string& status,
                            const std::optional<bool> paused) {
  auto state = base;
  state.paused = paused;
  state.instant_action_states = {
      {command.action_id, wire_action_type(command.type), status}};
  return state;
}

void assert_command_status(const Harness& harness,
                           const amr::ControlCommand& command,
                           const amr::ControlCommandStatus status) {
  const auto persisted =
      harness.repositories.control_commands->find_by_id(command.command_id);
  assert(persisted.has_value());
  assert(persisted->status == status);
}

void assert_delivery_status(const Harness& harness,
                            const amr::ControlCommand& command,
                            const amr::Vda5050OutboxStatus status) {
  const auto persisted =
      harness.repositories.outbox->find_by_control_command_id(
          command.command_id);
  assert(persisted.has_value());
  if (persisted->status != status) {
    std::cerr << "unexpected delivery status for " << command.command_id
              << ": actual=" << amr::to_string(persisted->status)
              << " expected=" << amr::to_string(status) << '\n';
  }
  assert(persisted->status == status);
}

void publish_initial_order(Harness& harness,
                           const amr::KernelDispatchOutcome& dispatch) {
  const auto rows_before_publish = harness.repositories.outbox->list();
  assert(rows_before_publish.size() == 1);
  assert(rows_before_publish.front().message_type == "ORDER");
  assert(rows_before_publish.front().order_id ==
         dispatch.dispatch.order.order_id);
  assert(rows_before_publish.front().status ==
         amr::Vda5050OutboxStatus::Pending);
  assert(dispatch.publish.message_id == rows_before_publish.front().message_id);
  assert(dispatch.publish.delivery_phase == "PENDING");

  const auto published = publish_next(harness);
  assert(published.message_id == rows_before_publish.front().message_id);
  assert(published.message_type == "ORDER");
  assert(harness.mqtt->published_messages().size() == 1);
  assert(harness.mqtt->published_messages().front().topic == published.topic);
  assert(harness.mqtt->published_messages().front().payload ==
         published.payload);
}

void test_two_pause_resume_cycles_and_failure() {
  Harness harness("durable-pause-resume");
  const auto created = harness.kernel.create_order(
      {"WMS-DURABLE-PAUSE-RESUME", "WMS", "PICK-01", "DROP-01", 80, ""});
  const auto dispatched = harness.kernel.dispatch_order(created.order_id);
  assert(dispatched.has_value());
  publish_initial_order(harness, *dispatched);

  const auto original_order = harness.kernel.get_order(created.order_id);
  const auto original_vehicle = harness.kernel.get_vehicle("sim_amr_001");
  assert(original_order.has_value());
  assert(original_vehicle.has_value());
  assert(original_order->status == amr::TransportOrderStatus::Assigned);
  assert(original_order->current_step == "MOVE_TO_PICKUP");
  assert(original_vehicle->status == amr::VehicleStatus::Executing);
  assert(original_vehicle->current_order_id == created.order_id);

  const amr::OrderControlRequest pause_request_1{
      "pause-cycle-1", "operator pause cycle one", ""};
  const auto pause_1 =
      harness.kernel.request_order_pause(created.order_id, pause_request_1);
  assert(pause_1.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(pause_1.order.has_value());
  assert(pause_1.command.has_value());
  assert(pause_1.publish.has_value());
  assert(!pause_1.idempotent_replay);
  assert(pause_1.order->status ==
         amr::TransportOrderStatus::PauseRequested);
  assert(pause_1.command->type == amr::ControlCommandType::StartPause);
  assert(pause_1.command->restore_order_status == original_order->status);
  assert(pause_1.command->restore_current_step ==
         original_order->current_step);
  assert(pause_1.command->restore_vehicle_status == original_vehicle->status);
  const auto pause_message_1 = control_message(harness, *pause_1.command);
  assert(pause_message_1.enqueue_sequence >
         harness.repositories.outbox->list().front().enqueue_sequence);
  assert_pause_wire(pause_message_1, *pause_1.command);

  const auto exact_pause_replay =
      harness.kernel.request_order_pause(created.order_id, pause_request_1);
  assert(exact_pause_replay.status ==
         amr::KernelOrderControlRequestStatus::Accepted);
  assert(exact_pause_replay.idempotent_replay);
  assert(exact_pause_replay.command->command_id ==
         pause_1.command->command_id);
  assert(exact_pause_replay.command->action_id == pause_1.command->action_id);
  assert(exact_pause_replay.publish->message_id ==
         pause_1.publish->message_id);
  assert(harness.repositories.outbox->list().size() == 2);

  const auto drifted_pause = harness.kernel.request_order_pause(
      created.order_id,
      {pause_request_1.idempotency_key, "drifted operator reason", ""});
  assert(drifted_pause.status ==
         amr::KernelOrderControlRequestStatus::Conflict);
  assert(drifted_pause.reason_code == "IDEMPOTENCY_KEY_CONFLICT");
  assert(harness.repositories.outbox->list().size() == 2);

  const auto published_pause_1 = publish_next(harness);
  assert(published_pause_1.message_id == pause_message_1.message_id);
  const auto base_state = state_at_retained_node(dispatched->dispatch);

  const auto running_pause = harness.kernel.apply_vda_state(
      control_state(base_state, *pause_1.command, "RUNNING", true));
  assert(running_pause.has_value());
  assert(running_pause->status ==
         amr::TransportOrderStatus::PauseRequested);
  assert_command_status(harness, *pause_1.command,
                        amr::ControlCommandStatus::Requested);
  assert_delivery_status(harness, *pause_1.command,
                         amr::Vda5050OutboxStatus::Published);

  assert(!harness.kernel.apply_vda_state(
      control_state(base_state, *pause_1.command, "FINISHED", std::nullopt)));
  assert_command_status(harness, *pause_1.command,
                        amr::ControlCommandStatus::Requested);
  assert_delivery_status(harness, *pause_1.command,
                         amr::Vda5050OutboxStatus::Published);

  assert(!harness.kernel.apply_vda_state(
      control_state(base_state, *pause_1.command, "FINISHED", false)));
  assert(harness.kernel.get_order(created.order_id)->status ==
         amr::TransportOrderStatus::PauseRequested);
  assert_command_status(harness, *pause_1.command,
                        amr::ControlCommandStatus::Requested);
  assert_delivery_status(harness, *pause_1.command,
                         amr::Vda5050OutboxStatus::Published);

  const auto paused_1 = harness.kernel.apply_vda_state(
      control_state(base_state, *pause_1.command, "FINISHED", true));
  assert(paused_1.has_value());
  assert(paused_1->status == amr::TransportOrderStatus::Paused);
  assert(paused_1->current_step == "PAUSED");
  assert(paused_1->assigned_vehicle_id == "sim_amr_001");
  assert(harness.kernel.get_vehicle("sim_amr_001")->status ==
         amr::VehicleStatus::Paused);
  assert_command_status(harness, *pause_1.command,
                        amr::ControlCommandStatus::Finished);
  assert_delivery_status(harness, *pause_1.command,
                         amr::Vda5050OutboxStatus::Published);

  const amr::OrderControlRequest resume_request_1{
      "resume-cycle-1", "operator resume cycle one", ""};
  const auto resume_1 =
      harness.kernel.request_order_resume(created.order_id, resume_request_1);
  assert(resume_1.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(resume_1.command.has_value());
  assert(resume_1.command->type == amr::ControlCommandType::StopPause);
  assert(resume_1.command->command_sequence >
         pause_1.command->command_sequence);
  assert(resume_1.command->header_id > pause_1.command->header_id);
  assert(resume_1.command->restore_order_status == original_order->status);
  assert(resume_1.command->restore_current_step ==
         original_order->current_step);
  assert(resume_1.command->restore_vehicle_status == original_vehicle->status);
  const auto resume_message_1 = control_message(harness, *resume_1.command);
  assert_pause_wire(resume_message_1, *resume_1.command);
  assert(publish_next(harness).message_id == resume_message_1.message_id);

  const auto resumed_1 = harness.kernel.apply_vda_state(
      control_state(base_state, *resume_1.command, "FINISHED", false));
  assert(resumed_1.has_value());
  assert(resumed_1->status == original_order->status);
  assert(resumed_1->current_step == original_order->current_step);
  assert(resumed_1->assigned_vehicle_id == "sim_amr_001");
  const auto resumed_vehicle_1 = harness.kernel.get_vehicle("sim_amr_001");
  assert(resumed_vehicle_1->status == original_vehicle->status);
  assert(resumed_vehicle_1->current_order_id == created.order_id);
  assert_command_status(harness, *resume_1.command,
                        amr::ControlCommandStatus::Finished);

  const auto pause_2 = harness.kernel.request_order_pause(
      created.order_id,
      {"pause-cycle-2", "operator pause cycle two", ""});
  assert(pause_2.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(pause_2.command.has_value());
  assert(pause_2.command->command_sequence >
         resume_1.command->command_sequence);
  assert(pause_2.command->header_id > resume_1.command->header_id);
  const auto pause_message_2 = control_message(harness, *pause_2.command);
  assert_pause_wire(pause_message_2, *pause_2.command);
  assert(publish_next(harness).message_id == pause_message_2.message_id);

  const auto old_pause_ack = harness.kernel.apply_vda_state(
      control_state(base_state, *pause_1.command, "FINISHED", true));
  assert(old_pause_ack.has_value());
  assert(old_pause_ack->status ==
         amr::TransportOrderStatus::PauseRequested);
  assert_command_status(harness, *pause_2.command,
                        amr::ControlCommandStatus::Requested);
  assert_delivery_status(harness, *pause_2.command,
                         amr::Vda5050OutboxStatus::Published);

  const auto paused_2 = harness.kernel.apply_vda_state(
      control_state(base_state, *pause_2.command, "FINISHED", true));
  assert(paused_2.has_value());
  assert(paused_2->status == amr::TransportOrderStatus::Paused);

  const auto resume_2 = harness.kernel.request_order_resume(
      created.order_id,
      {"resume-cycle-2", "operator resume cycle two", ""});
  assert(resume_2.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(resume_2.command.has_value());
  assert(resume_2.command->command_sequence >
         pause_2.command->command_sequence);
  assert(resume_2.command->header_id > pause_2.command->header_id);
  const auto resume_message_2 = control_message(harness, *resume_2.command);
  assert_pause_wire(resume_message_2, *resume_2.command);
  assert(publish_next(harness).message_id == resume_message_2.message_id);

  const auto old_resume_ack = harness.kernel.apply_vda_state(
      control_state(base_state, *resume_1.command, "FINISHED", false));
  assert(old_resume_ack.has_value());
  assert(old_resume_ack->status ==
         amr::TransportOrderStatus::ResumeRequested);
  assert_command_status(harness, *resume_2.command,
                        amr::ControlCommandStatus::Requested);
  assert_delivery_status(harness, *resume_2.command,
                         amr::Vda5050OutboxStatus::Published);

  const auto resumed_2 = harness.kernel.apply_vda_state(
      control_state(base_state, *resume_2.command, "FINISHED", false));
  assert(resumed_2.has_value());
  assert(resumed_2->status == original_order->status);
  assert(resumed_2->current_step == original_order->current_step);
  assert(harness.kernel.get_vehicle("sim_amr_001")->status ==
         original_vehicle->status);

  const auto pause_to_fail = harness.kernel.request_order_pause(
      created.order_id,
      {"pause-cycle-failed", "operator pause expected to fail", ""});
  assert(pause_to_fail.status ==
         amr::KernelOrderControlRequestStatus::Accepted);
  assert(pause_to_fail.command.has_value());
  assert(pause_to_fail.command->command_sequence >
         resume_2.command->command_sequence);
  assert(pause_to_fail.command->header_id > resume_2.command->header_id);
  assert(publish_next(harness).control_command_id ==
         pause_to_fail.command->command_id);

  const auto failed_pause = harness.kernel.apply_vda_state(
      control_state(base_state, *pause_to_fail.command, "FAILED", false));
  assert(failed_pause.has_value());
  assert(failed_pause->status ==
         amr::TransportOrderStatus::ManualRequired);
  assert(failed_pause->assigned_vehicle_id == "sim_amr_001");
  assert(failed_pause->current_step == "VDA_START_PAUSE_ACTION_FAILED");
  const auto failed_vehicle = harness.kernel.get_vehicle("sim_amr_001");
  assert(failed_vehicle->status == amr::VehicleStatus::ManualRequired);
  assert(failed_vehicle->current_order_id == created.order_id);
  assert_command_status(harness, *pause_to_fail.command,
                        amr::ControlCommandStatus::Failed);
  assert_delivery_status(harness, *pause_to_fail.command,
                         amr::Vda5050OutboxStatus::Published);
}

void test_cancel_withdraws_unattempted_pause() {
  Harness harness("durable-pause-local-cancel");
  const auto created = harness.kernel.create_order(
      {"WMS-DURABLE-PAUSE-LOCAL-CANCEL", "WMS", "PICK-01", "DROP-01",
       80, ""});
  const auto dispatched = harness.kernel.dispatch_order(created.order_id);
  assert(dispatched.has_value());

  const auto order_message = harness.repositories.outbox->list().front();
  assert(order_message.message_type == "ORDER");
  assert(order_message.status == amr::Vda5050OutboxStatus::Pending);

  const auto pause = harness.kernel.request_order_pause(
      created.order_id,
      {"pause-before-local-cancel", "pause before local cancel", ""});
  assert(pause.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(pause.command.has_value());
  assert_delivery_status(harness, *pause.command,
                         amr::Vda5050OutboxStatus::Pending);

  const auto cancel = harness.kernel.request_order_cancel(created.order_id);
  assert(cancel.status == amr::KernelCancelRequestStatus::Accepted);
  assert(cancel.order.has_value());
  assert(!cancel.publish.has_value());
  assert(cancel.order->status == amr::TransportOrderStatus::Canceled);
  assert(cancel.order->assigned_vehicle_id.empty());
  assert_command_status(harness, *pause.command,
                        amr::ControlCommandStatus::Superseded);
  assert_delivery_status(harness, *pause.command,
                         amr::Vda5050OutboxStatus::Superseded);

  const auto persisted_order_message =
      harness.repositories.outbox->find_by_id(order_message.message_id);
  assert(persisted_order_message.has_value());
  assert(persisted_order_message->status ==
         amr::Vda5050OutboxStatus::Superseded);
  const auto cancel_command =
      harness.kernel.get_cancel_command(created.order_id);
  assert(cancel_command.has_value());
  assert(cancel_command->status == amr::ControlCommandStatus::Finished);
  assert(cancel_command->command_sequence >
         pause.command->command_sequence);
  assert(!harness.repositories.outbox->claim_next("late-worker", 30));
  assert(harness.mqtt->published_messages().empty());
}

void test_cancel_preserves_inflight_pause_fifo() {
  Harness harness("durable-pause-inflight-cancel");
  const auto created = harness.kernel.create_order(
      {"WMS-DURABLE-PAUSE-INFLIGHT-CANCEL", "WMS", "PICK-01",
       "DROP-01", 80, ""});
  const auto dispatched = harness.kernel.dispatch_order(created.order_id);
  assert(dispatched.has_value());
  publish_initial_order(harness, *dispatched);

  const auto pause = harness.kernel.request_order_pause(
      created.order_id,
      {"pause-before-inflight-cancel", "pause claimed before cancel", ""});
  assert(pause.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(pause.command.has_value());
  const auto pause_message = control_message(harness, *pause.command);
  const auto claimed_pause =
      harness.repositories.outbox->claim_next("pause-owner", 30);
  assert(claimed_pause.has_value());
  assert(claimed_pause->message_id == pause_message.message_id);
  assert(claimed_pause->status == amr::Vda5050OutboxStatus::InFlight);
  assert(claimed_pause->attempt_count == 1);
  assert(!claimed_pause->claim_token.empty());

  const auto cancel = harness.kernel.request_order_cancel(created.order_id);
  assert(cancel.status == amr::KernelCancelRequestStatus::Accepted);
  assert(cancel.order.has_value());
  assert(cancel.order->status ==
         amr::TransportOrderStatus::CancelRequested);
  assert_command_status(harness, *pause.command,
                        amr::ControlCommandStatus::Superseded);
  const auto retained_pause = control_message(harness, *pause.command);
  assert(retained_pause.status == amr::Vda5050OutboxStatus::InFlight);
  assert(retained_pause.attempt_count == claimed_pause->attempt_count);
  assert(retained_pause.claimed_by == claimed_pause->claimed_by);
  assert(retained_pause.claim_token == claimed_pause->claim_token);

  const auto cancel_command =
      harness.kernel.get_cancel_command(created.order_id);
  assert(cancel_command.has_value());
  const auto cancel_message = control_message(harness, *cancel_command);
  assert(cancel_message.status == amr::Vda5050OutboxStatus::Pending);
  assert(cancel_message.enqueue_sequence > pause_message.enqueue_sequence);
  assert(!harness.repositories.outbox->claim_next("cancel-owner", 30));

  const auto published_pause = harness.repositories.outbox->mark_published(
      pause_message.message_id, claimed_pause->claimed_by,
      claimed_pause->claim_token);
  assert(published_pause.has_value());
  assert(published_pause->status == amr::Vda5050OutboxStatus::Published);
  const auto claimed_cancel =
      harness.repositories.outbox->claim_next("cancel-owner", 30);
  assert(claimed_cancel.has_value());
  assert(claimed_cancel->message_id == cancel_message.message_id);
}

void test_cancel_supersedes_published_pause() {
  Harness harness("durable-pause-cancel");
  const auto created = harness.kernel.create_order(
      {"WMS-DURABLE-PAUSE-CANCEL", "WMS", "PICK-01", "DROP-01", 80, ""});
  const auto dispatched = harness.kernel.dispatch_order(created.order_id);
  assert(dispatched.has_value());
  publish_initial_order(harness, *dispatched);
  const auto base_state = state_at_retained_node(dispatched->dispatch);

  const auto pause = harness.kernel.request_order_pause(
      created.order_id,
      {"pause-before-cancel", "pause before safety cancel", ""});
  assert(pause.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(pause.command.has_value());
  const auto pause_message = control_message(harness, *pause.command);
  assert(publish_next(harness).message_id == pause_message.message_id);
  assert_command_status(harness, *pause.command,
                        amr::ControlCommandStatus::Requested);

  const auto cancel = harness.kernel.request_order_cancel(created.order_id);
  assert(cancel.status == amr::KernelCancelRequestStatus::Accepted);
  assert(cancel.order.has_value());
  assert(cancel.publish.has_value());
  assert(cancel.order->status ==
         amr::TransportOrderStatus::CancelRequested);
  assert(cancel.order->assigned_vehicle_id == "sim_amr_001");
  assert_command_status(harness, *pause.command,
                        amr::ControlCommandStatus::Superseded);

  const auto cancel_command = harness.kernel.get_cancel_command(created.order_id);
  assert(cancel_command.has_value());
  assert(cancel_command->status == amr::ControlCommandStatus::Requested);
  assert(cancel_command->command_sequence > pause.command->command_sequence);
  assert(cancel_command->header_id > pause.command->header_id);
  const auto cancel_message = control_message(harness, *cancel_command);
  assert(cancel_message.payload.find("\"actionType\":\"cancelOrder\"") !=
         std::string::npos);
  assert(cancel_message.payload.find("actionParameters") !=
         std::string::npos);

  const auto late_pause_ack = harness.kernel.apply_vda_state(
      control_state(base_state, *pause.command, "FINISHED", true));
  assert(!late_pause_ack.has_value());
  assert(harness.kernel.get_order(created.order_id)->status ==
         amr::TransportOrderStatus::CancelRequested);
  assert(harness.kernel.get_order(created.order_id)->assigned_vehicle_id ==
         "sim_amr_001");
  assert_command_status(harness, *pause.command,
                        amr::ControlCommandStatus::Superseded);
  assert_command_status(harness, *cancel_command,
                        amr::ControlCommandStatus::Requested);

  assert(publish_next(harness).message_id == cancel_message.message_id);
  // cancelOrder does not imply stopPause. Once durable pause history exists,
  // omitting the paused fact must fail closed for vehicle reuse instead of
  // interpreting the missing value as false.
  auto cancel_finished = control_state(base_state, *cancel_command, "FINISHED",
                                       std::nullopt);
  cancel_finished.instant_action_states.insert(
      cancel_finished.instant_action_states.begin(),
      {pause.command->action_id, "startPause", "FINISHED"});
  const auto canceled = harness.kernel.apply_vda_state(cancel_finished);
  assert(canceled.has_value());
  assert(canceled->status == amr::TransportOrderStatus::Canceled);
  assert(canceled->assigned_vehicle_id.empty());
  const auto vehicle = harness.kernel.get_vehicle("sim_amr_001");
  assert(vehicle.has_value());
  assert(vehicle->status == amr::VehicleStatus::ManualRequired);
  assert(vehicle->status != amr::VehicleStatus::Idle);
  assert(vehicle->current_order_id.empty());
  assert_command_status(harness, *pause.command,
                        amr::ControlCommandStatus::Superseded);
  assert_command_status(harness, *cancel_command,
                        amr::ControlCommandStatus::Finished);
  assert_delivery_status(harness, *cancel_command,
                         amr::Vda5050OutboxStatus::Published);

  const auto terminal_replay = harness.kernel.apply_vda_state(cancel_finished);
  assert(terminal_replay.has_value());
  assert(terminal_replay->status == amr::TransportOrderStatus::Canceled);
  const auto replay_vehicle = harness.kernel.get_vehicle("sim_amr_001");
  assert(replay_vehicle.has_value());
  assert(replay_vehicle->status == amr::VehicleStatus::ManualRequired);
  assert(replay_vehicle->status != amr::VehicleStatus::Idle);
}

void assert_http_command_identity(const amr::HttpResponse& response,
                                  const amr::ControlCommand& command,
                                  const std::string& message_id) {
  assert(response.body.find("\"commandId\":\"" + command.command_id +
                            "\"") != std::string::npos);
  assert(response.body.find("\"commandSequence\":" +
                            std::to_string(command.command_sequence)) !=
         std::string::npos);
  assert(response.body.find("\"actionId\":\"" + command.action_id +
                            "\"") != std::string::npos);
  assert(response.body.find("\"headerId\":" +
                            std::to_string(command.header_id)) !=
         std::string::npos);
  assert(response.body.find("\"messageId\":\"" + message_id + "\"") !=
         std::string::npos);
}

void test_http_pause_contract() {
  auto repositories = amr::make_in_memory_repositories();
  amr::KernelHttpService service(amr::KernelEngine(
      repositories, amr::FileVdaOrderPublisher("unused-http-pause-outbox"),
      true));

  const auto created = service.handle_request(amr::HttpRequest{
      "POST",
      "/api/v1/transport-orders",
      "{\"externalOrderId\":\"WMS-DURABLE-PAUSE-HTTP\","
      "\"sourceSystem\":\"WMS\",\"pickupLocationCode\":\"PICK-01\","
      "\"dropoffLocationCode\":\"DROP-01\",\"priority\":80}",
      {},
      "",
  });
  assert(created.status == 202);
  const auto orders = repositories.orders->list();
  assert(orders.size() == 1);
  const auto& order_id = orders.front().order_id;
  const auto dispatched = service.handle_request(amr::HttpRequest{
      "POST", "/api/v1/transport-orders/" + order_id +
                  "/dispatch-dry-run",
      "", {}, ""});
  assert(dispatched.status == 202);
  const auto pause_path =
      "/api/v1/transport-orders/" + order_id + "/pause";

  const auto missing_key = service.handle_request(amr::HttpRequest{
      "POST", pause_path, "{\"reason\":\"operator pause\"}", {}, ""});
  assert(missing_key.status == 400);
  assert(missing_key.body.find("\"code\":\"IDEMPOTENCY_KEY_REQUIRED\"") !=
         std::string::npos);

  const auto empty_key = service.handle_request(amr::HttpRequest{
      "POST", pause_path, "{\"reason\":\"operator pause\"}",
      {{"Idempotency-Key", ""}}, ""});
  assert(empty_key.status == 400);
  assert(empty_key.body.find("\"code\":\"VALIDATION_ERROR\"") !=
         std::string::npos);

  const auto missing_reason = service.handle_request(amr::HttpRequest{
      "POST", pause_path, "{}", {{"Idempotency-Key", "http-pause-1"}},
      ""});
  assert(missing_reason.status == 400);
  assert(missing_reason.body.find("\"code\":\"VALIDATION_ERROR\"") !=
         std::string::npos);

  const auto blank_reason = service.handle_request(amr::HttpRequest{
      "POST", pause_path, "{\"reason\":\"   \"}",
      {{"Idempotency-Key", "http-pause-1"}}, ""});
  assert(blank_reason.status == 400);
  assert(blank_reason.body.find("\"code\":\"VALIDATION_ERROR\"") !=
         std::string::npos);

  const auto duplicate_reason = service.handle_request(amr::HttpRequest{
      "POST", pause_path,
      "{\"reason\":\"operator pause\",\"reason\":\"changed\"}",
      {{"Idempotency-Key", "http-pause-1"}}, ""});
  assert(duplicate_reason.status == 400);
  assert(duplicate_reason.body.find("\"code\":\"VALIDATION_ERROR\"") !=
         std::string::npos);

  const auto unknown_field = service.handle_request(amr::HttpRequest{
      "POST", pause_path,
      "{\"reason\":\"operator pause\",\"unexpected\":true}",
      {{"Idempotency-Key", "http-pause-1"}}, ""});
  assert(unknown_field.status == 400);
  assert(unknown_field.body.find("\"code\":\"VALIDATION_ERROR\"") !=
         std::string::npos);
  assert(repositories.control_commands->find_latest_by_order(order_id) ==
         std::nullopt);

  const amr::HttpRequest valid_pause{
      "POST", pause_path, "{\"reason\":\"operator pause\"}",
      {{"Idempotency-Key", "http-pause-1"}}, ""};
  const auto first = service.handle_request(valid_pause);
  assert(first.status == 202);
  assert(first.body.find("\"idempotentReplay\":false") !=
         std::string::npos);
  const auto command =
      repositories.control_commands->find_latest_by_order(order_id);
  assert(command.has_value());
  assert(command->type == amr::ControlCommandType::StartPause);
  assert(command->request_scope == amr::ControlRequestScope::Order);
  const auto message =
      repositories.outbox->find_by_control_command_id(command->command_id);
  assert(message.has_value());
  assert_http_command_identity(first, *command, message->message_id);
  assert(first.body.find("\"requestScope\":\"ORDER\"") !=
         std::string::npos);

  const auto replay = service.handle_request(valid_pause);
  assert(replay.status == 200);
  assert(replay.body.find("\"idempotentReplay\":true") !=
         std::string::npos);
  assert_http_command_identity(replay, *command, message->message_id);

  const auto drift = service.handle_request(amr::HttpRequest{
      "POST", pause_path, "{\"reason\":\"different reason\"}",
      {{"Idempotency-Key", "http-pause-1"}}, ""});
  assert(drift.status == 409);
  assert(drift.body.find("\"code\":\"IDEMPOTENCY_KEY_CONFLICT\"") !=
         std::string::npos);
  const auto command_after_drift =
      repositories.control_commands->find_latest_by_order(order_id);
  assert(command_after_drift.has_value());
  assert(command_after_drift->command_id == command->command_id);
  assert(command_after_drift->action_id == command->action_id);
  assert(command_after_drift->command_sequence == command->command_sequence);
  assert(command_after_drift->header_id == command->header_id);
  assert(repositories.outbox->list().size() == 2);

  const auto get_command = service.handle_request(amr::HttpRequest{
      "GET", "/api/v1/transport-orders/" + order_id +
                 "/control-commands/" + command->command_id,
      "", {}, ""});
  assert(get_command.status == 200);
  assert(get_command.body.find("idempotentReplay") == std::string::npos);
  assert_http_command_identity(get_command, *command, message->message_id);
}

void test_vehicle_scoped_pause_resume_cycle_and_replay() {
  Harness harness("durable-vehicle-pause-resume");
  const auto created = harness.kernel.create_order(
      {"WMS-DURABLE-VEHICLE-CONTROL", "WMS", "PICK-01", "DROP-01",
       80, ""});
  const auto dispatched = harness.kernel.dispatch_order(created.order_id);
  assert(dispatched.has_value());
  publish_initial_order(harness, *dispatched);
  const auto base_state = state_at_retained_node(dispatched->dispatch);
  const auto original_order = harness.kernel.get_order(created.order_id);
  const auto original_vehicle = harness.kernel.get_vehicle("sim_amr_001");
  assert(original_order.has_value());
  assert(original_vehicle.has_value());

  const amr::OrderControlRequest pause_request{
      "vehicle-pause-cycle-1", "vehicle alias pause", ""};
  const auto pause =
      harness.kernel.request_vehicle_pause("sim_amr_001", pause_request);
  assert(pause.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(!pause.idempotent_replay);
  assert(pause.order.has_value());
  assert(pause.order->order_id == created.order_id);
  assert(pause.command.has_value());
  assert(pause.command->request_scope == amr::ControlRequestScope::Vehicle);
  assert(pause.command->type == amr::ControlCommandType::StartPause);
  assert(pause.command->vehicle_id == "sim_amr_001");
  assert(amr::kernel_order_control_request_result_to_json(pause).find(
             "\"requestScope\":\"VEHICLE\"") != std::string::npos);
  const auto pause_message = control_message(harness, *pause.command);
  assert_pause_wire(pause_message, *pause.command);

  const auto exact_replay =
      harness.kernel.request_vehicle_pause("sim_amr_001", pause_request);
  assert(exact_replay.status ==
         amr::KernelOrderControlRequestStatus::Accepted);
  assert(exact_replay.idempotent_replay);
  assert(exact_replay.order->order_id == created.order_id);
  assert(exact_replay.command->command_id == pause.command->command_id);
  assert(exact_replay.publish->message_id == pause.publish->message_id);

  const auto drifted_replay = harness.kernel.request_vehicle_pause(
      "sim_amr_001",
      {pause_request.idempotency_key, "changed vehicle alias reason", ""});
  assert(drifted_replay.status ==
         amr::KernelOrderControlRequestStatus::Conflict);
  assert(drifted_replay.reason_code == "IDEMPOTENCY_KEY_CONFLICT");
  const auto changed_endpoint = harness.kernel.request_vehicle_resume(
      "sim_amr_001", pause_request);
  assert(changed_endpoint.status ==
         amr::KernelOrderControlRequestStatus::Conflict);
  assert(changed_endpoint.reason_code == "IDEMPOTENCY_KEY_CONFLICT");

  // The same active order and key cannot cross the ORDER/VEHICLE scope
  // boundary, even when type and reason are otherwise identical.
  const auto order_scope_collision =
      harness.kernel.request_order_pause(created.order_id, pause_request);
  assert(order_scope_collision.status ==
         amr::KernelOrderControlRequestStatus::Conflict);
  assert(order_scope_collision.reason_code == "IDEMPOTENCY_KEY_CONFLICT");

  const auto pending_resume = harness.kernel.request_vehicle_resume(
      "sim_amr_001", {"vehicle-resume-too-early", "too early", ""});
  assert(pending_resume.status ==
         amr::KernelOrderControlRequestStatus::NotAllowed);
  assert(pending_resume.reason_code == "VEHICLE_CONTROL_IN_PROGRESS");

  assert(publish_next(harness).message_id == pause_message.message_id);
  const auto paused = harness.kernel.apply_vda_state(
      control_state(base_state, *pause.command, "FINISHED", true));
  assert(paused.has_value());
  assert(paused->status == amr::TransportOrderStatus::Paused);

  const amr::OrderControlRequest resume_request{
      "vehicle-resume-cycle-1", "vehicle alias resume", ""};
  const auto resume =
      harness.kernel.request_vehicle_resume("sim_amr_001", resume_request);
  assert(resume.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(resume.command.has_value());
  assert(resume.command->request_scope == amr::ControlRequestScope::Vehicle);
  assert(resume.command->type == amr::ControlCommandType::StopPause);
  assert(resume.command->command_sequence > pause.command->command_sequence);
  const auto resume_message = control_message(harness, *resume.command);
  assert_pause_wire(resume_message, *resume.command);
  assert(publish_next(harness).message_id == resume_message.message_id);
  const auto resumed = harness.kernel.apply_vda_state(
      control_state(base_state, *resume.command, "FINISHED", false));
  assert(resumed.has_value());
  assert(resumed->status == original_order->status);
  assert(resumed->current_step == original_order->current_step);
  assert(harness.kernel.get_vehicle("sim_amr_001")->status ==
         original_vehicle->status);

  const auto resume_replay =
      harness.kernel.request_vehicle_resume("sim_amr_001", resume_request);
  assert(resume_replay.status ==
         amr::KernelOrderControlRequestStatus::Accepted);
  assert(resume_replay.idempotent_replay);
  assert(resume_replay.command->command_id == resume.command->command_id);
}

void test_vehicle_scoped_stable_fail_closed_codes() {
  Harness harness("durable-vehicle-control-errors");
  const auto missing = harness.kernel.request_vehicle_pause(
      "missing-vehicle", {"missing-vehicle-key", "pause missing", ""});
  assert(missing.status == amr::KernelOrderControlRequestStatus::NotFound);
  assert(missing.reason_code == "VEHICLE_NOT_FOUND");

  const auto idle = harness.kernel.request_vehicle_pause(
      "sim_amr_001", {"idle-vehicle-key", "pause idle", ""});
  assert(idle.status == amr::KernelOrderControlRequestStatus::NotAllowed);
  assert(idle.reason_code == "VEHICLE_CONTROL_NO_ACTIVE_ORDER");

  const auto created = harness.kernel.create_order(
      {"WMS-DURABLE-VEHICLE-ERRORS", "WMS", "PICK-01", "DROP-01",
       80, ""});
  assert(harness.kernel.dispatch_order(created.order_id).has_value());

  auto vehicle = harness.kernel.get_vehicle("sim_amr_001");
  assert(vehicle.has_value());
  vehicle->connection_status = amr::ConnectionStatus::Offline;
  harness.repositories.vehicles->save(*vehicle);
  const auto offline = harness.kernel.request_vehicle_pause(
      vehicle->vehicle_id, {"offline-vehicle-key", "pause offline", ""});
  assert(offline.status == amr::KernelOrderControlRequestStatus::NotAllowed);
  assert(offline.reason_code == "VEHICLE_CONTROL_VEHICLE_OFFLINE");

  vehicle->connection_status = amr::ConnectionStatus::Online;
  vehicle->status = amr::VehicleStatus::Idle;
  harness.repositories.vehicles->save(*vehicle);
  const auto not_allowed = harness.kernel.request_vehicle_pause(
      vehicle->vehicle_id,
      {"not-allowed-vehicle-key", "pause invalid state", ""});
  assert(not_allowed.status ==
         amr::KernelOrderControlRequestStatus::NotAllowed);
  assert(not_allowed.reason_code == "VEHICLE_PAUSE_NOT_ALLOWED");

  vehicle->status = amr::VehicleStatus::Executing;
  harness.repositories.vehicles->save(*vehicle);
  auto order = harness.kernel.get_order(created.order_id);
  assert(order.has_value());
  order->assigned_vehicle_id = "different-owner";
  harness.repositories.orders->save(*order);
  const auto ownership = harness.kernel.request_vehicle_pause(
      vehicle->vehicle_id,
      {"ownership-vehicle-key", "pause ownership drift", ""});
  assert(ownership.status ==
         amr::KernelOrderControlRequestStatus::Inconsistent);
  assert(ownership.reason_code == "VEHICLE_CONTROL_OWNERSHIP_CONFLICT");
}

void test_vehicle_scoped_additional_fail_closed_codes() {
  {
    Harness harness("durable-vehicle-resume-not-allowed");
    const auto created = harness.kernel.create_order(
        {"WMS-VEHICLE-RESUME-NOT-ALLOWED", "WMS", "PICK-01",
         "DROP-01", 80, ""});
    assert(harness.kernel.dispatch_order(created.order_id).has_value());
    const auto order_before = harness.kernel.get_order(created.order_id);
    const auto vehicle_before = harness.kernel.get_vehicle("sim_amr_001");
    const auto outbox_before = harness.repositories.outbox->list();
    assert(order_before.has_value());
    assert(vehicle_before.has_value());
    assert(!harness.repositories.control_commands
                ->find_latest_by_order(created.order_id));

    const auto result = harness.kernel.request_vehicle_resume(
        "sim_amr_001",
        {"vehicle-resume-not-allowed", "resume without pause", ""});
    assert(result.status ==
           amr::KernelOrderControlRequestStatus::NotAllowed);
    assert(result.reason_code == "VEHICLE_RESUME_NOT_ALLOWED");
    const auto order_after = harness.kernel.get_order(created.order_id);
    const auto vehicle_after = harness.kernel.get_vehicle("sim_amr_001");
    assert(order_after.has_value());
    assert(vehicle_after.has_value());
    assert(order_after->status == order_before->status);
    assert(order_after->current_step == order_before->current_step);
    assert(order_after->assigned_vehicle_id ==
           order_before->assigned_vehicle_id);
    assert(vehicle_after->status == vehicle_before->status);
    assert(vehicle_after->connection_status ==
           vehicle_before->connection_status);
    assert(vehicle_after->current_order_id ==
           vehicle_before->current_order_id);
    assert(!harness.repositories.control_commands
                ->find_latest_by_order(created.order_id));
    const auto outbox_after = harness.repositories.outbox->list();
    assert(outbox_after.size() == outbox_before.size());
    assert(outbox_after.front().message_id == outbox_before.front().message_id);
    assert(outbox_after.front().status == outbox_before.front().status);
    assert(outbox_after.front().attempt_count ==
           outbox_before.front().attempt_count);
  }

  {
    auto repositories = amr::make_in_memory_repositories();
    amr::KernelEngine kernel(
        repositories,
        amr::FileVdaOrderPublisher("unused-vehicle-control-unavailable"),
        false);
    const auto vehicles_before = repositories.vehicles->list();
    const auto orders_before = repositories.orders->list();
    const auto outbox_before = repositories.outbox->list();
    assert(!repositories.control_commands
                ->find_by_vehicle_and_idempotency(
                    "sim_amr_001", "vehicle-control-unavailable"));

    const auto result = kernel.request_vehicle_pause(
        "sim_amr_001",
        {"vehicle-control-unavailable", "pause without outbox", ""});
    assert(result.status ==
           amr::KernelOrderControlRequestStatus::NotAllowed);
    assert(result.reason_code == "DURABLE_VEHICLE_CONTROL_UNAVAILABLE");
    const auto vehicles_after = repositories.vehicles->list();
    assert(repositories.orders->list().size() == orders_before.size());
    assert(vehicles_after.size() == vehicles_before.size());
    assert(vehicles_after.front().status == vehicles_before.front().status);
    assert(vehicles_after.front().current_order_id ==
           vehicles_before.front().current_order_id);
    assert(!repositories.control_commands
                ->find_by_vehicle_and_idempotency(
                    "sim_amr_001", "vehicle-control-unavailable"));
    assert(repositories.outbox->list().size() == outbox_before.size());
  }

  {
    Harness harness("durable-vehicle-outbox-history-missing");
    const auto created = harness.kernel.create_order(
        {"WMS-VEHICLE-OUTBOX-HISTORY-MISSING", "WMS", "PICK-01",
         "DROP-01", 80, ""});
    assert(harness.kernel.dispatch_order(created.order_id).has_value());
    assert(harness.repositories.outbox->supersede_unpublished_for_order(
        created.order_id));
    const auto order_before = harness.kernel.get_order(created.order_id);
    const auto vehicle_before = harness.kernel.get_vehicle("sim_amr_001");
    const auto outbox_before = harness.repositories.outbox->list();
    assert(order_before.has_value());
    assert(vehicle_before.has_value());
    assert(outbox_before.size() == 1U);
    assert(outbox_before.front().status ==
           amr::Vda5050OutboxStatus::Superseded);
    assert(!harness.repositories.control_commands
                ->find_latest_by_order(created.order_id));

    const auto result = harness.kernel.request_vehicle_pause(
        "sim_amr_001",
        {"vehicle-outbox-history-missing", "pause without order history",
         ""});
    assert(result.status ==
           amr::KernelOrderControlRequestStatus::Inconsistent);
    assert(result.reason_code ==
           "VEHICLE_CONTROL_OUTBOX_HISTORY_NOT_FOUND");
    const auto order_after = harness.kernel.get_order(created.order_id);
    const auto vehicle_after = harness.kernel.get_vehicle("sim_amr_001");
    assert(order_after.has_value());
    assert(vehicle_after.has_value());
    assert(order_after->status == order_before->status);
    assert(order_after->current_step == order_before->current_step);
    assert(order_after->assigned_vehicle_id ==
           order_before->assigned_vehicle_id);
    assert(vehicle_after->status == vehicle_before->status);
    assert(vehicle_after->current_order_id ==
           vehicle_before->current_order_id);
    assert(!harness.repositories.control_commands
                ->find_latest_by_order(created.order_id));
    const auto outbox_after = harness.repositories.outbox->list();
    assert(outbox_after.size() == outbox_before.size());
    assert(outbox_after.front().message_id == outbox_before.front().message_id);
    assert(outbox_after.front().status == outbox_before.front().status);
    assert(outbox_after.front().attempt_count ==
           outbox_before.front().attempt_count);
  }

  {
    Harness harness("durable-vehicle-command-outbox-missing");
    const auto created = harness.kernel.create_order(
        {"WMS-VEHICLE-COMMAND-OUTBOX-MISSING", "WMS", "PICK-01",
         "DROP-01", 80, ""});
    const auto dispatched = harness.kernel.dispatch_order(created.order_id);
    assert(dispatched.has_value());
    const auto order_before = harness.kernel.get_order(created.order_id);
    const auto vehicle_before = harness.kernel.get_vehicle("sim_amr_001");
    assert(order_before.has_value());
    assert(vehicle_before.has_value());
    const amr::OrderControlRequest request{
        "vehicle-command-outbox-missing", "replay without delivery", ""};
    amr::ControlCommand command;
    command.command_id = "vehicle_command_without_outbox";
    command.order_id = created.order_id;
    command.vehicle_id = vehicle_before->vehicle_id;
    command.request_scope = amr::ControlRequestScope::Vehicle;
    command.type = amr::ControlCommandType::StartPause;
    command.command_sequence = 1;
    command.action_id = "vehicle_action_without_outbox";
    command.header_id = 1;
    command.vda_order_id = dispatched->dispatch.route_segment.vda_order_id;
    command.vda_order_update_id =
        dispatched->dispatch.route_segment.order_update_id;
    command.idempotency_key = request.idempotency_key;
    command.request_sha256 = amr::sha256_hex(
        "{\"requestScope\":\"VEHICLE\",\"commandType\":\"START_PAUSE\","
        "\"reason\":\"replay without delivery\"}");
    command.reason = request.reason;
    command.restore_order_status = order_before->status;
    command.restore_current_step = order_before->current_step;
    command.restore_vehicle_status = vehicle_before->status;
    harness.repositories.control_commands->save(command);
    const auto outbox_before = harness.repositories.outbox->list();

    const auto result = harness.kernel.request_vehicle_pause(
        vehicle_before->vehicle_id, request);
    assert(result.status ==
           amr::KernelOrderControlRequestStatus::Inconsistent);
    assert(result.reason_code ==
           "VEHICLE_CONTROL_OUTBOX_MESSAGE_NOT_FOUND");
    const auto order_after = harness.kernel.get_order(created.order_id);
    const auto vehicle_after =
        harness.kernel.get_vehicle(vehicle_before->vehicle_id);
    assert(order_after.has_value());
    assert(vehicle_after.has_value());
    assert(order_after->status == order_before->status);
    assert(order_after->current_step == order_before->current_step);
    assert(order_after->assigned_vehicle_id ==
           order_before->assigned_vehicle_id);
    assert(vehicle_after->status == vehicle_before->status);
    assert(vehicle_after->current_order_id ==
           vehicle_before->current_order_id);
    const auto command_after =
        harness.repositories.control_commands->find_by_id(command.command_id);
    assert(command_after.has_value());
    assert(command_after->status == command.status);
    assert(command_after->request_sha256 == command.request_sha256);
    assert(command_after->request_scope == command.request_scope);
    const auto outbox_after = harness.repositories.outbox->list();
    assert(outbox_after.size() == outbox_before.size());
    assert(outbox_after.front().message_id == outbox_before.front().message_id);
    assert(outbox_after.front().status == outbox_before.front().status);
    assert(outbox_after.front().attempt_count ==
           outbox_before.front().attempt_count);
  }
}

void test_vehicle_replay_wins_assignment_race() {
  auto repositories = amr::make_in_memory_repositories();
  amr::KernelEngine setup_kernel(
      repositories, amr::FileVdaOrderPublisher("unused-vehicle-race-setup"),
      true);
  const auto observed_order = setup_kernel.create_order(
      {"WMS-VEHICLE-RACE-OBSERVED", "WMS", "PICK-01", "DROP-01", 80,
       ""});
  assert(setup_kernel.dispatch_order(observed_order.order_id).has_value());
  const auto winning_order = setup_kernel.create_order(
      {"WMS-VEHICLE-RACE-WINNER", "WMS", "PICK-01", "DROP-01", 80,
       ""});

  auto runner = std::make_shared<HookedTransactionRunner>();
  repositories.transactions = runner;
  amr::KernelEngine kernel(
      repositories, amr::FileVdaOrderPublisher("unused-vehicle-race"), true);
  const amr::OrderControlRequest request{
      "vehicle-race-key", "race winner reason", ""};

  amr::ControlCommand winner;
  winner.command_id = "control_start_pause_race_winner";
  winner.order_id = winning_order.order_id;
  winner.vehicle_id = "sim_amr_001";
  winner.request_scope = amr::ControlRequestScope::Vehicle;
  winner.type = amr::ControlCommandType::StartPause;
  winner.command_sequence = 1;
  winner.action_id = "start_pause_race_winner";
  winner.header_id = 1;
  winner.vda_order_id = "race-winning-vda-order";
  winner.vda_order_update_id = 1;
  winner.idempotency_key = request.idempotency_key;
  winner.request_sha256 = amr::sha256_hex(
      "{\"requestScope\":\"VEHICLE\",\"commandType\":\"START_PAUSE\","
      "\"reason\":\"race winner reason\"}");
  winner.reason = request.reason;
  winner.restore_order_status = amr::TransportOrderStatus::Assigned;
  winner.restore_current_step = "MOVE_TO_PICKUP";
  winner.restore_vehicle_status = amr::VehicleStatus::Executing;

  runner->arm([&] {
    repositories.control_commands->save(winner);
    amr::Vda5050OutboxMessage message;
    message.deduplication_key = "race/vehicle/INSTANT_ACTION/" +
                                winner.action_id;
    message.order_id = winner.order_id;
    message.vehicle_id = winner.vehicle_id;
    message.control_command_id = winner.command_id;
    message.message_type = "INSTANT_ACTION";
    message.manufacturer = "OPENAI_AMR";
    message.serial_number = "SIM-001";
    message.vda_order_id = winner.vda_order_id;
    message.vda_order_update_id = winner.vda_order_update_id;
    message.topic = "uagv/v2/OPENAI_AMR/SIM-001/instantActions";
    message.payload = "{\"race\":true}";
    repositories.outbox->enqueue_control_command(message);
  });

  const auto outbox_size_before = repositories.outbox->list().size();
  const auto result =
      kernel.request_vehicle_pause("sim_amr_001", request);
  assert(result.status == amr::KernelOrderControlRequestStatus::Accepted);
  assert(result.idempotent_replay);
  assert(result.command.has_value());
  assert(result.command->command_id == winner.command_id);
  assert(result.order.has_value());
  assert(result.order->order_id == winning_order.order_id);
  assert(result.order->order_id != observed_order.order_id);
  assert(repositories.control_commands
             ->find_latest_by_order(observed_order.order_id) == std::nullopt);
  assert(repositories.outbox->list().size() == outbox_size_before + 1U);

  // The vehicle still points at the observed order, but the vehicle-wide key
  // remains permanently bound to the winning order and command.
  const auto delayed_retry =
      kernel.request_vehicle_pause("sim_amr_001", request);
  assert(delayed_retry.status ==
         amr::KernelOrderControlRequestStatus::Accepted);
  assert(delayed_retry.idempotent_replay);
  assert(delayed_retry.command->command_id == winner.command_id);
  assert(delayed_retry.order->order_id == winning_order.order_id);

  auto hidden_repositories = repositories;
  hidden_repositories.orders = std::make_shared<HidingOrderRepository>(
      repositories.orders, winning_order.order_id);
  amr::KernelEngine hidden_order_kernel(
      hidden_repositories,
      amr::FileVdaOrderPublisher("unused-vehicle-race-hidden-order"), true);
  const auto orphaned_replay =
      hidden_order_kernel.request_vehicle_pause("sim_amr_001", request);
  assert(orphaned_replay.status ==
         amr::KernelOrderControlRequestStatus::Inconsistent);
  assert(!orphaned_replay.order.has_value());
  assert(orphaned_replay.reason_code ==
         "VEHICLE_CONTROL_OWNERSHIP_CONFLICT");
}

void test_http_vehicle_control_contract() {
  auto repositories = amr::make_in_memory_repositories();
  amr::KernelHttpService service(amr::KernelEngine(
      repositories,
      amr::FileVdaOrderPublisher("unused-http-vehicle-control-outbox"),
      true));
  const std::string pause_path = "/api/v1/vehicles/sim_amr_001/pause";

  const auto missing_key = service.handle_request(amr::HttpRequest{
      "POST", pause_path, "{\"reason\":\"vehicle pause\"}", {}, ""});
  assert(missing_key.status == 400);
  assert(missing_key.body.find("\"code\":\"IDEMPOTENCY_KEY_REQUIRED\"") !=
         std::string::npos);
  const auto missing_vehicle = service.handle_request(amr::HttpRequest{
      "POST", "/api/v1/vehicles/missing/pause",
      "{\"reason\":\"vehicle pause\"}",
      {{"Idempotency-Key", "http-missing-vehicle"}}, ""});
  assert(missing_vehicle.status == 404);
  assert(missing_vehicle.body.find("\"code\":\"VEHICLE_NOT_FOUND\"") !=
         std::string::npos);
  const auto idle = service.handle_request(amr::HttpRequest{
      "POST", pause_path, "{\"reason\":\"vehicle pause\"}",
      {{"Idempotency-Key", "http-idle-vehicle"}}, ""});
  assert(idle.status == 409);
  assert(idle.body.find(
             "\"code\":\"VEHICLE_CONTROL_NO_ACTIVE_ORDER\"") !=
         std::string::npos);

  const auto created = service.handle_request(amr::HttpRequest{
      "POST", "/api/v1/transport-orders",
      "{\"externalOrderId\":\"WMS-HTTP-VEHICLE-CONTROL\","
      "\"sourceSystem\":\"WMS\",\"pickupLocationCode\":\"PICK-01\","
      "\"dropoffLocationCode\":\"DROP-01\",\"priority\":80}",
      {}, ""});
  assert(created.status == 202);
  const auto orders = repositories.orders->list();
  assert(orders.size() == 1);
  const auto order_id = orders.front().order_id;
  assert(service.handle_request(amr::HttpRequest{
             "POST", "/api/v1/transport-orders/" + order_id +
                         "/dispatch-dry-run",
             "", {}, ""})
             .status == 202);

  const amr::HttpRequest request{
      "POST", pause_path, "{\"reason\":\"vehicle pause\"}",
      {{"Idempotency-Key", "http-vehicle-pause-1"}}, ""};
  const auto first = service.handle_request(request);
  assert(first.status == 202);
  assert(first.body.find("\"requestScope\":\"VEHICLE\"") !=
         std::string::npos);
  assert(first.body.find("\"idempotentReplay\":false") !=
         std::string::npos);
  const auto command =
      repositories.control_commands->find_latest_by_order(order_id);
  assert(command.has_value());
  assert(command->request_scope == amr::ControlRequestScope::Vehicle);
  const auto message =
      repositories.outbox->find_by_control_command_id(command->command_id);
  assert(message.has_value());
  assert_http_command_identity(first, *command, message->message_id);

  const auto replay = service.handle_request(request);
  assert(replay.status == 200);
  assert(replay.body.find("\"idempotentReplay\":true") !=
         std::string::npos);
  assert_http_command_identity(replay, *command, message->message_id);

  const auto replacement_created = service.handle_request(amr::HttpRequest{
      "POST", "/api/v1/transport-orders",
      "{\"externalOrderId\":\"WMS-HTTP-VEHICLE-REPLACEMENT\","
      "\"sourceSystem\":\"WMS\",\"pickupLocationCode\":\"PICK-01\","
      "\"dropoffLocationCode\":\"DROP-01\",\"priority\":80}",
      {}, ""});
  assert(replacement_created.status == 202);
  const auto all_orders = repositories.orders->list();
  const auto replacement = std::find_if(
      all_orders.begin(), all_orders.end(), [&](const auto& candidate) {
        return candidate.order_id != order_id;
      });
  assert(replacement != all_orders.end());
  auto replacement_order = *replacement;
  replacement_order.status = amr::TransportOrderStatus::Assigned;
  replacement_order.assigned_vehicle_id = "sim_amr_001";
  replacement_order.current_step = "MOVE_TO_PICKUP";
  repositories.orders->save(replacement_order);
  auto reassigned_vehicle =
      repositories.vehicles->find_by_id("sim_amr_001");
  assert(reassigned_vehicle.has_value());
  reassigned_vehicle->current_order_id = replacement_order.order_id;
  reassigned_vehicle->status = amr::VehicleStatus::Executing;
  repositories.vehicles->save(*reassigned_vehicle);
  const auto message_count_before_cross_order_replay =
      repositories.outbox->list().size();
  const auto cross_order_replay = service.handle_request(request);
  assert(cross_order_replay.status == 200);
  assert(cross_order_replay.body.find("\"orderId\":\"" + order_id +
                                      "\"") != std::string::npos);
  assert(cross_order_replay.body.find(
             "\"orderId\":\"" + replacement_order.order_id + "\"") ==
         std::string::npos);
  assert_http_command_identity(cross_order_replay, *command,
                               message->message_id);
  assert(repositories.outbox->list().size() ==
         message_count_before_cross_order_replay);

  const auto drift = service.handle_request(amr::HttpRequest{
      "POST", pause_path, "{\"reason\":\"changed reason\"}",
      {{"Idempotency-Key", "http-vehicle-pause-1"}}, ""});
  assert(drift.status == 409);
  assert(drift.body.find("\"code\":\"IDEMPOTENCY_KEY_CONFLICT\"") !=
         std::string::npos);
  const auto changed_endpoint = service.handle_request(amr::HttpRequest{
      "POST", "/api/v1/vehicles/sim_amr_001/resume",
      "{\"reason\":\"vehicle pause\"}",
      {{"Idempotency-Key", "http-vehicle-pause-1"}}, ""});
  assert(changed_endpoint.status == 409);
  assert(changed_endpoint.body.find(
             "\"code\":\"IDEMPOTENCY_KEY_CONFLICT\"") !=
         std::string::npos);
  const auto order_scope_collision = service.handle_request(amr::HttpRequest{
      "POST", "/api/v1/transport-orders/" + order_id + "/pause",
      "{\"reason\":\"vehicle pause\"}",
      {{"Idempotency-Key", "http-vehicle-pause-1"}}, ""});
  assert(order_scope_collision.status == 409);
  assert(order_scope_collision.body.find(
             "\"code\":\"IDEMPOTENCY_KEY_CONFLICT\"") !=
         std::string::npos);
}

}  // namespace

int main() {
  test_two_pause_resume_cycles_and_failure();
  test_cancel_withdraws_unattempted_pause();
  test_cancel_preserves_inflight_pause_fifo();
  test_cancel_supersedes_published_pause();
  test_http_pause_contract();
  test_vehicle_scoped_pause_resume_cycle_and_replay();
  test_vehicle_scoped_stable_fail_closed_codes();
  test_vehicle_scoped_additional_fail_closed_codes();
  test_vehicle_replay_wins_assignment_race();
  test_http_vehicle_control_contract();
  std::cout << "durable pause/resume end-to-end tests passed\n";
  return 0;
}
