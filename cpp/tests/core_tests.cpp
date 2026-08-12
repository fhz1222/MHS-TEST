#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "amr/dispatch.hpp"
#include "amr/http_client.hpp"
#include "amr/kernel_http_service.hpp"
#include "amr/kernel.hpp"
#include "amr/kernel_gateway_bridge.hpp"
#include "amr/kernel_runtime_config.hpp"
#ifdef AMR_SCHEDULER_HAS_LIBPQ
#include "amr/libpq_sql_executor.hpp"
#endif
#include "amr/mock_vehicle_runtime.hpp"
#include "amr/mqtt_session.hpp"
#include "amr/paho_mqtt_session.hpp"
#include "amr/postgres_repository.hpp"
#include "amr/publisher.hpp"
#include "amr/repository.hpp"
#include "amr/recovery.hpp"
#include "amr/rmf_bridge.hpp"
#include "amr/ros2_gazebo_mock_vehicle_adapter.hpp"
#include "amr/vda5050.hpp"
#include "amr/vda5050_mqtt_gateway.hpp"
#include "amr/vda5050_outbox.hpp"

class FakeSqlExecutor final : public amr::SqlExecutor {
 public:
  std::vector<amr::SqlStatement> executed;
  std::vector<amr::SqlStatement> query_one_calls;
  std::vector<amr::SqlStatement> query_calls;
  std::map<std::string, amr::SqlRow> one_rows;
  std::map<std::string, std::vector<amr::SqlRow>> many_rows;
  std::optional<std::string> fail_execute_name;
  std::string fail_execute_message{"injected SQL statement failure"};

  void run_in_transaction(
      const std::function<void()>& operation) override {
    executed.push_back({"transaction.begin", "BEGIN", {}});
    try {
      operation();
      executed.push_back({"transaction.commit", "COMMIT", {}});
    } catch (...) {
      executed.push_back({"transaction.rollback", "ROLLBACK", {}});
      throw;
    }
  }

  void execute(const amr::SqlStatement& statement) override {
    executed.push_back(statement);
    if (fail_execute_name && statement.name == *fail_execute_name) {
      throw std::runtime_error(fail_execute_message);
    }
  }

  std::optional<amr::SqlRow> query_one(
      const amr::SqlStatement& statement) override {
    query_one_calls.push_back(statement);
    const auto found = one_rows.find(statement.name);
    if (found == one_rows.end()) {
      return std::nullopt;
    }
    return found->second;
  }

  std::vector<amr::SqlRow> query(
      const amr::SqlStatement& statement) override {
    query_calls.push_back(statement);
    const auto found = many_rows.find(statement.name);
    if (found == many_rows.end()) {
      return {};
    }
    return found->second;
  }
};

class PausedOrderRepository final : public amr::OrderRepository {
 public:
  void save(const amr::TransportOrder&) override {
    throw amr::SiteOrderIntakePaused(
        "Site order intake is paused for map maintenance");
  }

  std::optional<amr::TransportOrder> find_by_id(
      const std::string&) const override {
    return std::nullopt;
  }

  std::optional<amr::TransportOrder> find_by_id_for_update(
      const std::string&) override {
    return std::nullopt;
  }

  std::vector<amr::TransportOrder> list() const override { return {}; }
};

class ScriptedOutboxTransport final : public amr::Vda5050OutboxTransport {
 public:
  int failures_remaining{};
  int publish_calls{};
  std::vector<amr::Vda5050OutboxMessage> published_messages;

  amr::PublishResult publish(
      const amr::Vda5050OutboxMessage& message) override {
    ++publish_calls;
    if (failures_remaining > 0) {
      --failures_remaining;
      throw std::runtime_error("injected broker failure");
    }
    published_messages.push_back(message);
    return {"scripted", message.topic, "test-broker", message.message_id,
            "BROKER_ACKNOWLEDGED"};
  }
};

class OwnershipLosingOutboxRepository final
    : public amr::Vda5050OutboxRepository {
 public:
  explicit OwnershipLosingOutboxRepository(
      std::shared_ptr<amr::InMemoryVda5050OutboxRepository> delegate)
      : delegate_(std::move(delegate)) {}

  bool lose_publish_ownership{};
  bool lose_failure_ownership{};

  amr::Vda5050OutboxMessage enqueue_order(
      const amr::Vda5050OutboxMessage& message) override {
    return delegate_->enqueue_order(message);
  }

  std::optional<amr::Vda5050OutboxMessage> find_by_deduplication_key(
      const std::string& deduplication_key) const override {
    return delegate_->find_by_deduplication_key(deduplication_key);
  }

  std::optional<amr::Vda5050OutboxMessage> find_by_id(
      const std::string& message_id) const override {
    return delegate_->find_by_id(message_id);
  }

  std::optional<amr::Vda5050OutboxMessage> find_by_control_command_id(
      const std::string& control_command_id) const override {
    return delegate_->find_by_control_command_id(control_command_id);
  }

  int next_order_update_id(
      const std::string& vda_order_id) const override {
    return delegate_->next_order_update_id(vda_order_id);
  }

  bool supersede_unpublished_for_order(
      const std::string& order_id) override {
    return delegate_->supersede_unpublished_for_order(order_id);
  }

  bool supersede_unattempted_control_delivery(
      const std::string& control_command_id) override {
    return delegate_->supersede_unattempted_control_delivery(
        control_command_id);
  }

  std::optional<amr::Vda5050OutboxMessage>
  find_latest_published_order_for_order(
      const std::string& order_id) const override {
    return delegate_->find_latest_published_order_for_order(order_id);
  }

  std::optional<amr::Vda5050OutboxMessage> claim_next(
      const std::string& worker_id, const int lease_seconds) override {
    return delegate_->claim_next(worker_id, lease_seconds);
  }

  std::optional<amr::Vda5050OutboxMessage> mark_published(
      const std::string& message_id, const std::string& worker_id,
      const std::string& claim_token) override {
    if (lose_publish_ownership) {
      return std::nullopt;
    }
    return delegate_->mark_published(message_id, worker_id, claim_token);
  }

  std::optional<amr::Vda5050OutboxMessage> settle_control_delivery(
      const std::string& control_command_id) override {
    return delegate_->settle_control_delivery(control_command_id);
  }

  std::optional<amr::Vda5050OutboxMessage> mark_failed(
      const std::string& message_id, const std::string& worker_id,
      const std::string& claim_token, const std::string& error,
      const int retry_delay_seconds, const int max_attempts) override {
    if (lose_failure_ownership) {
      return std::nullopt;
    }
    return delegate_->mark_failed(message_id, worker_id, claim_token, error,
                                  retry_delay_seconds, max_attempts);
  }

  std::optional<amr::Vda5050OutboxMessage> requeue_failed(
      const std::string& message_id) override {
    return delegate_->requeue_failed(message_id);
  }

  std::vector<amr::Vda5050OutboxMessage> list() const override {
    return delegate_->list();
  }

 private:
  std::shared_ptr<amr::InMemoryVda5050OutboxRepository> delegate_;
};

class OneShotHookOrderRepository final : public amr::OrderRepository {
 public:
  explicit OneShotHookOrderRepository(
      std::shared_ptr<amr::OrderRepository> delegate)
      : delegate_(std::move(delegate)) {}

  void arm(std::function<void()> hook) {
    hook_ = std::move(hook);
    hook_fired = false;
  }

  void save(const amr::TransportOrder& order) override {
    delegate_->save(order);
  }

  std::optional<amr::TransportOrder> find_by_id(
      const std::string& order_id) const override {
    return delegate_->find_by_id(order_id);
  }

  std::optional<amr::TransportOrder> find_by_id_for_update(
      const std::string& order_id) override {
    if (hook_) {
      auto hook = std::move(*hook_);
      hook_.reset();
      hook_fired = true;
      hook();
    }
    return delegate_->find_by_id_for_update(order_id);
  }

  std::vector<amr::TransportOrder> list() const override {
    return delegate_->list();
  }

  bool hook_fired{false};

 private:
  std::shared_ptr<amr::OrderRepository> delegate_;
  std::optional<std::function<void()>> hook_;
};

class OneShotHookVehicleRepository final : public amr::VehicleRepository {
 public:
  explicit OneShotHookVehicleRepository(
      std::shared_ptr<amr::VehicleRepository> delegate)
      : delegate_(std::move(delegate)) {}

  void arm_list(std::function<void()> hook) {
    list_hook_ = std::move(hook);
    hook_fired = false;
  }

  void arm_for_update(std::function<void()> hook) {
    for_update_hook_ = std::move(hook);
    for_update_hook_fired = false;
  }

  void save(const amr::Vehicle& vehicle) override {
    delegate_->save(vehicle);
  }

  std::optional<amr::Vehicle> find_by_id(
      const std::string& vehicle_id) const override {
    return delegate_->find_by_id(vehicle_id);
  }

  std::optional<amr::Vehicle> find_by_id_for_update(
      const std::string& vehicle_id) override {
    if (for_update_hook_) {
      auto hook = std::move(*for_update_hook_);
      for_update_hook_.reset();
      for_update_hook_fired = true;
      hook();
    }
    return delegate_->find_by_id_for_update(vehicle_id);
  }

  std::optional<amr::Vehicle> find_by_vda_identity(
      const std::string& manufacturer,
      const std::string& serial_number) const override {
    return delegate_->find_by_vda_identity(manufacturer, serial_number);
  }

  std::vector<amr::Vehicle> list() const override {
    if (list_hook_) {
      auto hook = std::move(*list_hook_);
      list_hook_.reset();
      hook_fired = true;
      hook();
    }
    return delegate_->list();
  }

  mutable bool hook_fired{false};
  bool for_update_hook_fired{false};

 private:
  std::shared_ptr<amr::VehicleRepository> delegate_;
  mutable std::optional<std::function<void()>> list_hook_;
  std::optional<std::function<void()>> for_update_hook_;
};

amr::SqlRow make_outbox_sql_row(
    const amr::Vda5050OutboxMessage& message, const std::string& status,
    const std::string& claimed_by = "",
    const std::string& claim_token = "") {
  return amr::SqlRow{{
      {"message_id", message.message_id},
      {"enqueue_sequence", std::to_string(message.enqueue_sequence)},
      {"deduplication_key", message.deduplication_key},
      {"order_id", message.order_id},
      {"vehicle_id", message.vehicle_id},
      {"route_segment_id", message.route_segment_id},
      {"control_command_id", message.control_command_id},
      {"message_type", message.message_type},
      {"manufacturer", message.manufacturer},
      {"serial_number", message.serial_number},
      {"vda_order_id", message.vda_order_id},
      {"vda_order_update_id",
       std::to_string(message.vda_order_update_id)},
      {"topic", message.topic},
      {"payload", message.payload},
      {"qos", std::to_string(message.qos)},
      {"retain", message.retain ? "true" : "false"},
      {"status", status},
      {"attempt_count", std::to_string(message.attempt_count)},
      {"claim_token", claim_token},
      {"claimed_by", claimed_by},
      {"last_error", message.last_error},
  }};
}

std::string find_json_string_field(const std::string& payload,
                                   const std::string& key) {
  const auto key_token = "\"" + key + "\":\"";
  const auto start = payload.find(key_token);
  assert(start != std::string::npos);
  const auto value_start = start + key_token.size();
  const auto value_end = payload.find('"', value_start);
  assert(value_end != std::string::npos);
  return payload.substr(value_start, value_end - value_start);
}

std::size_t count_text_occurrences(const std::string& text,
                                   const std::string& needle) {
  if (needle.empty()) {
    return 0;
  }
  std::size_t count = 0;
  std::size_t position = 0;
  while ((position = text.find(needle, position)) != std::string::npos) {
    ++count;
    position += needle.size();
  }
  return count;
}

struct RouteActionSummary {
  std::size_t pick_count{0};
  std::size_t drop_count{0};
  std::map<std::string, std::size_t> action_id_counts;
};

RouteActionSummary summarize_route_actions(const amr::RouteSegment& segment) {
  RouteActionSummary summary;
  for (const auto& node : segment.nodes) {
    for (const auto& action : node.actions) {
      assert(!action.action_id.empty());
      if (action.action_type == "pick") {
        ++summary.pick_count;
      } else if (action.action_type == "drop") {
        ++summary.drop_count;
      }
      ++summary.action_id_counts[action.action_id];
    }
  }
  return summary;
}

void assert_unique_route_action_ids(const RouteActionSummary& summary) {
  for (const auto& item : summary.action_id_counts) {
    assert(item.second == 1);
  }
}

using CancelRaceOperation = std::function<void(
    amr::KernelEngine&, const amr::TransportOrder&,
    const amr::KernelDispatchOutcome&)>;

void assert_cancel_wins_at_order_lock(
    const std::string& tag, const CancelRaceOperation& operation,
    const CancelRaceOperation& prepare = {}) {
  auto repositories = amr::make_in_memory_repositories();
  amr::KernelEngine setup_kernel(
      repositories,
      amr::FileVdaOrderPublisher("kernel-cancel-race-" + tag + "-outbox"),
      true);
  const auto order = setup_kernel.create_order(
      {"WMS-TEST-CANCEL-RACE-" + tag, "WMS", "PICK-01", "DROP-01", 80});
  const auto dispatch = setup_kernel.dispatch_order(order.order_id);
  assert(dispatch.has_value());
  const auto claimed =
      repositories.outbox->claim_next("cancel-race-publisher-" + tag, 30);
  assert(claimed.has_value());
  assert(repositories.outbox
             ->mark_published(claimed->message_id,
                              "cancel-race-publisher-" + tag,
                              claimed->claim_token)
             .has_value());
  if (prepare) {
    prepare(setup_kernel, order, *dispatch);
  }
  const auto task_steps_before_race =
      repositories.dispatches->find_task_steps(order.order_id);

  const auto delegate = repositories.orders;
  const auto hooked_orders =
      std::make_shared<OneShotHookOrderRepository>(delegate);
  repositories.orders = hooked_orders;
  amr::KernelEngine cancel_kernel(
      repositories,
      amr::FileVdaOrderPublisher("kernel-cancel-race-cancel-" + tag), true);
  amr::KernelEngine operation_kernel(
      repositories,
      amr::FileVdaOrderPublisher("kernel-cancel-race-operation-" + tag), true);

  std::optional<amr::KernelCancelRequestResult> cancel_result;
  hooked_orders->arm([&] {
    cancel_result = cancel_kernel.request_order_cancel(order.order_id);
  });
  operation(operation_kernel, order, *dispatch);

  assert(hooked_orders->hook_fired);
  assert(cancel_result.has_value());
  assert(cancel_result->status == amr::KernelCancelRequestStatus::Accepted);
  const auto final_order = operation_kernel.get_order(order.order_id);
  assert(final_order.has_value());
  assert(final_order->status == amr::TransportOrderStatus::CancelRequested);
  assert(final_order->assigned_vehicle_id == dispatch->dispatch.vehicle.vehicle_id);
  const auto final_vehicle = operation_kernel.get_vehicle(
      dispatch->dispatch.vehicle.vehicle_id);
  assert(final_vehicle.has_value());
  assert(final_vehicle->current_order_id == order.order_id);
  const auto command = operation_kernel.get_cancel_command(order.order_id);
  assert(command.has_value());
  assert(command->status == amr::ControlCommandStatus::Requested);
  const auto final_dispatch =
      repositories.dispatches->find_dispatch_result(order.order_id);
  assert(final_dispatch.has_value());
  assert(final_dispatch->order.status ==
         amr::TransportOrderStatus::CancelRequested);
  assert(final_dispatch->order.assigned_vehicle_id ==
         dispatch->dispatch.vehicle.vehicle_id);
  const auto final_task_steps =
      repositories.dispatches->find_task_steps(order.order_id);
  assert(final_task_steps.size() == task_steps_before_race.size());
  for (std::size_t index = 0; index < final_task_steps.size(); ++index) {
    assert(final_task_steps[index].step_id ==
           task_steps_before_race[index].step_id);
    assert(final_task_steps[index].sequence ==
           task_steps_before_race[index].sequence);
    assert(final_task_steps[index].type ==
           task_steps_before_race[index].type);
    assert(final_task_steps[index].status ==
           task_steps_before_race[index].status);
  }

  int order_messages = 0;
  int control_messages = 0;
  for (const auto& message : repositories.outbox->list()) {
    if (message.order_id != order.order_id) {
      continue;
    }
    if (message.message_type == "ORDER") {
      ++order_messages;
    } else if (message.message_type == "INSTANT_ACTION") {
      ++control_messages;
      assert(message.control_command_id == command->command_id);
    }
  }
  assert(order_messages == 1);
  assert(control_messages == 1);
}

int main() {
  assert(amr::http_reason_phrase(401) == "Unauthorized");
  assert(amr::http_reason_phrase(403) == "Forbidden");

  const auto legacy_order_json =
      amr::transport_order_to_json(amr::make_demo_transport_order());
  assert(legacy_order_json.find("\"mapVersion\"") == std::string::npos);
  assert(legacy_order_json.find("\"manifestSha256\"") == std::string::npos);

  auto runtime_order_json_value = amr::make_demo_transport_order();
  runtime_order_json_value.site_code = "SITE_RUNTIME";
  runtime_order_json_value.map_version = "2026.08";
  runtime_order_json_value.source_sha256 = std::string(64, 'a');
  runtime_order_json_value.manifest_sha256 = std::string(64, 'b');
  runtime_order_json_value.activation_generation = 17;
  const auto runtime_order_json =
      amr::transport_order_to_json(runtime_order_json_value);
  assert(runtime_order_json.find("\"mapVersion\":\"2026.08\"") !=
         std::string::npos);
  assert(runtime_order_json.find("\"mapActivationGeneration\":17") !=
         std::string::npos);

  bool rejected_https_client = false;
  try {
    amr::SimpleHttpClient("https://127.0.0.1:8080");
  } catch (const std::invalid_argument&) {
    rejected_https_client = true;
  }
  assert(rejected_https_client);
  bool rejected_http_port = false;
  try {
    amr::SimpleHttpClient("http://127.0.0.1:70000");
  } catch (const std::invalid_argument&) {
    rejected_http_port = true;
  }
  assert(rejected_http_port);

  const auto order = amr::make_demo_transport_order();
  const auto vehicle = amr::make_demo_vehicle();
  const auto dispatch = amr::dispatch_dry_run(order, vehicle);

  assert(dispatch.order.status == amr::TransportOrderStatus::Assigned);
  assert(dispatch.order.assigned_vehicle_id == "sim_amr_001");
  assert(vehicle.connection_status == amr::ConnectionStatus::Online);
  assert(dispatch.publish_topic == "vda5050/v3/demo/sim-001/order");
  assert(dispatch.vda_order_json.find("\"version\":\"3.0.0\"") != std::string::npos);
  assert(dispatch.vda_order_json.find("\"actionType\":\"pick\"") != std::string::npos);
  assert(dispatch.vda_order_json.find("\"actionType\":\"drop\"") != std::string::npos);

  const auto parsed_mock_order =
      amr::parse_mock_vehicle_order_json(dispatch.vda_order_json);
  assert(parsed_mock_order.has_value());
  assert(parsed_mock_order->manufacturer == "demo");
  assert(parsed_mock_order->serial_number == "sim-001");
  assert(parsed_mock_order->node_ids.size() == 5);
  assert(parsed_mock_order->node_ids.front() == "N-PARK-01");
  assert(parsed_mock_order->node_ids.back() == "N-DROP-01");
  assert(parsed_mock_order->nodes[1].x == 5.0);
  assert(parsed_mock_order->nodes.back().x == 15.0);

  amr::MockVehicleRuntime dry_run_vehicle("demo", "sim-001");
  assert(dry_run_vehicle.accept_order_json(dispatch.vda_order_json));
  assert(dry_run_vehicle.has_active_order());
  std::vector<amr::VdaState> dry_run_states;
  const auto first_dry_run_state = dry_run_vehicle.advance();
  assert(first_dry_run_state.has_value());
  assert(first_dry_run_state->last_node_id == "N-PARK-01");
  dry_run_states.push_back(*first_dry_run_state);

  const auto semantically_equivalent_redelivery =
      " \n" + dispatch.vda_order_json + "\n";
  assert(dry_run_vehicle.accept_order_json(
      semantically_equivalent_redelivery));
  const auto state_after_redelivery = dry_run_vehicle.advance();
  assert(state_after_redelivery.has_value());
  assert(state_after_redelivery->last_node_id == "N-PICK-01");
  dry_run_states.push_back(*state_after_redelivery);

  auto conflicting_segment = dispatch.route_segment;
  conflicting_segment.nodes[2].x += 0.25;
  assert(!dry_run_vehicle.accept_order_json(
      amr::build_vda5050_order_json(conflicting_segment)));
  auto conflicting_action_segment = dispatch.route_segment;
  conflicting_action_segment.nodes[1].actions.front().action_type = "scan";
  assert(!dry_run_vehicle.accept_order_json(
      amr::build_vda5050_order_json(conflicting_action_segment)));
  const auto state_after_conflict = dry_run_vehicle.advance();
  assert(state_after_conflict.has_value());
  assert(state_after_conflict->last_node_id == "N-LIFT-F1");
  dry_run_states.push_back(*state_after_conflict);

  auto newer_segment = dispatch.route_segment;
  newer_segment.order_update_id = dispatch.route_segment.order_update_id + 1;
  assert(dry_run_vehicle.accept_order_json(
      amr::build_vda5050_order_json(newer_segment)));
  assert(dry_run_vehicle.active_order()->order_update_id == 2);
  const auto first_newer_state = dry_run_vehicle.advance();
  assert(first_newer_state.has_value());
  assert(first_newer_state->last_node_id == "N-PARK-01");
  assert(first_newer_state->order_update_id == 2);

  assert(!dry_run_vehicle.accept_order_json(dispatch.vda_order_json));
  const auto state_after_stale_update = dry_run_vehicle.advance();
  assert(state_after_stale_update.has_value());
  assert(state_after_stale_update->last_node_id == "N-PICK-01");
  assert(state_after_stale_update->order_update_id == 2);

  dry_run_states.clear();
  dry_run_states.push_back(*first_newer_state);
  dry_run_states.push_back(*state_after_stale_update);
  while (const auto next_state = dry_run_vehicle.advance()) {
    dry_run_states.push_back(*next_state);
  }
  assert(dry_run_states.size() == 5);
  assert(dry_run_states.front().last_node_id == "N-PARK-01");
  assert(dry_run_states.back().last_node_id == "N-DROP-01");
  assert(!dry_run_vehicle.has_active_order());
  assert(dry_run_vehicle.is_completed());
  assert(dry_run_vehicle.accept_order_json(
      amr::build_vda5050_order_json(newer_segment)));
  assert(dry_run_vehicle.is_completed());
  assert(!dry_run_vehicle.advance().has_value());

  amr::Ros2GazeboMockVehicleConfig sim_config;
  sim_config.vehicle_id = "sim_amr_001";
  sim_config.manufacturer = "demo";
  sim_config.serial_number = "sim-001";
  sim_config.ros_namespace = "amr/sim_amr_001/";
  sim_config.gazebo_model_name = "sim_amr_001";
  amr::Ros2GazeboMockVehicleAdapter sim_adapter(sim_config);
  assert(sim_adapter.config().ros_namespace == "/amr/sim_amr_001");
  assert(sim_adapter.accept_order_json(dispatch.vda_order_json));
  const auto first_sim_tick = sim_adapter.tick();
  assert(first_sim_tick.has_value());
  assert(first_sim_tick->state.last_node_id == "N-PARK-01");
  assert(first_sim_tick->pose.frame_id == "map");
  assert(first_sim_tick->pose.x == 0.0);
  assert(first_sim_tick->ros_pose_topic == "/amr/sim_amr_001/pose");
  assert(first_sim_tick->vda_state_message.topic ==
         "vda5050/v3/demo/sim-001/state");
  assert(first_sim_tick->ros_pose_payload.find("\"nodeId\":\"N-PARK-01\"") !=
         std::string::npos);
  std::optional<amr::Ros2GazeboMockVehicleTick> final_sim_tick =
      first_sim_tick;
  while (const auto next_sim_tick = sim_adapter.tick()) {
    final_sim_tick = *next_sim_tick;
  }
  assert(final_sim_tick.has_value());
  assert(final_sim_tick->completed);
  assert(final_sim_tick->state.last_node_id == "N-DROP-01");
  assert(final_sim_tick->pose.x == 15.0);

  const auto state = amr::build_mock_completed_state(dispatch.route_segment);
  const auto parsed_state =
      amr::parse_vda5050_state_json(amr::build_vda5050_state_json(state));
  assert(parsed_state.has_value());
  assert(parsed_state->manufacturer == vehicle.manufacturer);
  assert(parsed_state->serial_number == vehicle.serial_number);
  assert(parsed_state->order_id == dispatch.route_segment.vda_order_id);
  assert(parsed_state->last_node_id == "N-DROP-01");
  assert(!parsed_state->has_errors);

  auto instant_state = state;
  instant_state.instant_action_states = {
      {"cancel_to_parser", "cancelOrder", "RUNNING"}};
  const auto parsed_instant_state = amr::parse_vda5050_state_json(
      amr::build_vda5050_state_json(instant_state));
  assert(parsed_instant_state.has_value());
  assert(parsed_instant_state->instant_action_states.size() == 1);
  assert(parsed_instant_state->instant_action_states.front().action_id ==
         "cancel_to_parser");
  assert(parsed_instant_state->instant_action_states.front().action_type ==
         "cancelOrder");
  assert(parsed_instant_state->instant_action_states.front().action_status ==
         "RUNNING");
  const std::string instant_state_prefix =
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_to_parser\",\"orderUpdateId\":1,"
      "\"lastNodeId\":\"N-PICK-01\",\"lastNodeSequenceId\":2,";
  const auto missing_action_type_state = amr::parse_vda5050_state_json(
      instant_state_prefix +
      "\"instantActionStates\":[{\"actionId\":\"cancel\","
      "\"actionStatus\":\"FINISHED\"}],\"errors\":[]}");
  assert(missing_action_type_state.has_value());
  assert(missing_action_type_state->instant_action_states.front()
             .action_type.empty());
  assert(!amr::parse_vda5050_state_json(
              instant_state_prefix +
              "\"instantActionStates\":[{\"actionId\":\"cancel\","
              "\"actionType\":\"\",\"actionStatus\":\"FINISHED\"}],"
              "\"errors\":[]}")
              .has_value());
  assert(!amr::parse_vda5050_state_json(
              instant_state_prefix +
              "\"instantActionStates\":[{\"actionId\":\"cancel\","
              "\"actionType\":\"cancelOrder\",\"actionStatus\":\"FINISHED\"},"
              "{\"actionId\":\"cancel\",\"actionType\":\"cancelOrder\","
              "\"actionStatus\":\"FINISHED\"}],\"errors\":[]}")
              .has_value());
  assert(!amr::parse_vda5050_state_json(
              instant_state_prefix +
              "\"instantActionStates\":[{\"actionId\":\"cancel\","
              "\"actionType\":\"cancelOrder\",\"actionStatus\":\"UNKNOWN\"}],"
              "\"errors\":[]}")
              .has_value());
  const auto retriable_action_state = amr::parse_vda5050_state_json(
      instant_state_prefix +
      "\"instantActionStates\":[{\"actionId\":\"cancel\","
      "\"actionType\":\"cancelOrder\",\"actionStatus\":\"RETRIABLE\"}],"
      "\"errors\":[]}");
  assert(retriable_action_state.has_value());
  assert(retriable_action_state->instant_action_states.front().action_status ==
         "RETRIABLE");
  const auto nested_instant_state = amr::parse_vda5050_state_json(
      instant_state_prefix +
      "\"batteryState\":{\"instantActionStates\":[{\"actionId\":\"cancel\","
      "\"actionType\":\"cancelOrder\",\"actionStatus\":\"FINISHED\"}]},"
      "\"errors\":[]}");
  assert(nested_instant_state.has_value());
  assert(nested_instant_state->instant_action_states.empty());

  const auto invalid_state = amr::parse_vda5050_state_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\"}");
  assert(!invalid_state.has_value());

  const auto connection_online =
      amr::parse_vda5050_connection_json("{\"connectionState\":\"ONLINE\"}");
  assert(connection_online.has_value());
  assert(*connection_online == amr::ConnectionStatus::Online);
  const auto connection_broken = amr::parse_vda5050_connection_json(
      "{\"connectionState\":\"CONNECTIONBROKEN\"}");
  assert(connection_broken.has_value());
  assert(*connection_broken == amr::ConnectionStatus::Offline);
  const auto invalid_connection =
      amr::parse_vda5050_connection_json("{\"connectionState\":\"MAYBE\"}");
  assert(!invalid_connection.has_value());

  const auto error_state = amr::parse_vda5050_state_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_to_error\",\"orderUpdateId\":1,"
      "\"lastNodeId\":\"N-PICK-01\",\"lastNodeSequenceId\":2,"
      "\"errors\":[{\"errorType\":\"PICK_FAILED\"}]}");
  assert(error_state.has_value());
  assert(error_state->has_errors);
  assert(error_state->error_types.size() == 1);
  assert(error_state->error_types.front() == "PICK_FAILED");
  assert(amr::build_vda5050_state_json(*error_state)
             .find("\"errorType\":\"PICK_FAILED\"") != std::string::npos);

  const auto completed = amr::complete_order_from_state(dispatch.order, state);
  assert(completed.status == amr::TransportOrderStatus::Completed);
  assert(completed.current_node_id == "N-DROP-01");
  assert(completed.completed_steps == completed.total_steps);

  const auto outbox = std::filesystem::path("test-outbox");
  const amr::FileVdaOrderPublisher publisher(outbox.string());
  const auto publish_result =
      publisher.publish_order(dispatch.route_segment, dispatch.vda_order_json);
  assert(publish_result.mode == "file");
  assert(publish_result.topic == "vda5050/v3/demo/sim-001/order");
  assert(std::filesystem::exists(publish_result.target));

  std::ifstream in(publish_result.target);
  std::stringstream buffer;
  buffer << in.rdbuf();
  assert(buffer.str().find("\"orderId\":\"vda_to_") != std::string::npos);

  amr::Vda5050OutboxMessage outbox_message;
  outbox_message.deduplication_key =
      amr::vda5050_outbox_deduplication_key(dispatch.route_segment);
  outbox_message.order_id = dispatch.order.order_id;
  outbox_message.vehicle_id = dispatch.vehicle.vehicle_id;
  outbox_message.route_segment_id = dispatch.route_segment.segment_id;
  outbox_message.manufacturer = dispatch.route_segment.manufacturer;
  outbox_message.serial_number = dispatch.route_segment.serial_number;
  outbox_message.vda_order_id = dispatch.route_segment.vda_order_id;
  outbox_message.vda_order_update_id =
      dispatch.route_segment.order_update_id;
  outbox_message.topic = dispatch.publish_topic;
  outbox_message.payload = dispatch.vda_order_json;

  auto memory_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  const auto enqueued_outbox = memory_outbox->enqueue_order(outbox_message);
  assert(enqueued_outbox.status == amr::Vda5050OutboxStatus::Pending);
  assert(enqueued_outbox.attempt_count == 0);
  const auto order_outbox_json =
      amr::vda5050_outbox_message_to_json(enqueued_outbox);
  assert(order_outbox_json.find(
             "\"routeSegmentId\":\"" +
             dispatch.route_segment.segment_id + "\"") != std::string::npos);
  assert(order_outbox_json.find("\"controlCommandId\":null") !=
         std::string::npos);
  auto control_outbox_json_fixture = enqueued_outbox;
  control_outbox_json_fixture.route_segment_id.clear();
  control_outbox_json_fixture.control_command_id = "control_cancel_test";
  control_outbox_json_fixture.message_type = "INSTANT_ACTION";
  const auto control_outbox_json =
      amr::vda5050_outbox_message_to_json(control_outbox_json_fixture);
  assert(control_outbox_json.find("\"routeSegmentId\":null") !=
         std::string::npos);
  assert(control_outbox_json.find(
             "\"controlCommandId\":\"control_cancel_test\"") !=
         std::string::npos);
  auto memory_control_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  control_outbox_json_fixture.message_id.clear();
  control_outbox_json_fixture.deduplication_key += "/control_cancel_test";
  const auto enqueued_memory_control =
      memory_control_outbox->enqueue_control_command(
          control_outbox_json_fixture);
  const auto found_memory_control =
      memory_control_outbox->find_by_control_command_id(
          control_outbox_json_fixture.control_command_id);
  assert(found_memory_control.has_value());
  assert(found_memory_control->message_id ==
         enqueued_memory_control.message_id);
  assert(memory_control_outbox->supersede_unattempted_control_delivery(
      control_outbox_json_fixture.control_command_id));
  const auto superseded_memory_control =
      memory_control_outbox->find_by_control_command_id(
          control_outbox_json_fixture.control_command_id);
  assert(superseded_memory_control.has_value());
  assert(superseded_memory_control->status ==
         amr::Vda5050OutboxStatus::Superseded);
  assert(superseded_memory_control->attempt_count == 0);
  assert(superseded_memory_control->claimed_by.empty());
  assert(superseded_memory_control->claim_token.empty());
  assert(!memory_control_outbox->supersede_unattempted_control_delivery(
      control_outbox_json_fixture.control_command_id));
  assert(!memory_control_outbox->supersede_unattempted_control_delivery(
      "missing_control_command"));

  auto in_flight_control_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  auto in_flight_control_fixture = control_outbox_json_fixture;
  in_flight_control_fixture.deduplication_key += "/in_flight";
  in_flight_control_fixture.control_command_id = "control_in_flight_test";
  in_flight_control_outbox->enqueue_control_command(in_flight_control_fixture);
  const auto claimed_memory_control =
      in_flight_control_outbox->claim_next("control-worker", 30);
  assert(claimed_memory_control.has_value());
  assert(!in_flight_control_outbox->supersede_unattempted_control_delivery(
      in_flight_control_fixture.control_command_id));
  const auto preserved_in_flight_control =
      in_flight_control_outbox->find_by_control_command_id(
          in_flight_control_fixture.control_command_id);
  assert(preserved_in_flight_control.has_value());
  assert(preserved_in_flight_control->status ==
         amr::Vda5050OutboxStatus::InFlight);
  assert(preserved_in_flight_control->attempt_count == 1);
  assert(preserved_in_flight_control->claim_token ==
         claimed_memory_control->claim_token);

  auto published_control_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  auto published_control_fixture = control_outbox_json_fixture;
  published_control_fixture.deduplication_key += "/published";
  published_control_fixture.control_command_id = "control_published_test";
  const auto enqueued_published_control =
      published_control_outbox->enqueue_control_command(
          published_control_fixture);
  const auto claimed_published_control =
      published_control_outbox->claim_next("published-control-worker", 30);
  assert(claimed_published_control.has_value());
  assert(published_control_outbox
             ->mark_published(enqueued_published_control.message_id,
                              "published-control-worker",
                              claimed_published_control->claim_token)
             .has_value());
  assert(!published_control_outbox->supersede_unattempted_control_delivery(
      published_control_fixture.control_command_id));
  assert(published_control_outbox
             ->find_by_control_command_id(
                 published_control_fixture.control_command_id)
             ->status == amr::Vda5050OutboxStatus::Published);

  auto failed_control_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  auto failed_control_fixture = control_outbox_json_fixture;
  failed_control_fixture.deduplication_key += "/failed";
  failed_control_fixture.control_command_id = "control_failed_test";
  const auto enqueued_failed_control =
      failed_control_outbox->enqueue_control_command(failed_control_fixture);
  const auto claimed_failed_control =
      failed_control_outbox->claim_next("failed-control-worker", 30);
  assert(claimed_failed_control.has_value());
  const auto terminal_failed_control = failed_control_outbox->mark_failed(
      enqueued_failed_control.message_id, "failed-control-worker",
      claimed_failed_control->claim_token, "PUBACK_TIMEOUT", 0, 1);
  assert(terminal_failed_control.has_value());
  assert(terminal_failed_control->status ==
         amr::Vda5050OutboxStatus::Failed);
  assert(!failed_control_outbox->supersede_unattempted_control_delivery(
      failed_control_fixture.control_command_id));
  const auto preserved_failed_control =
      failed_control_outbox->find_by_control_command_id(
          failed_control_fixture.control_command_id);
  assert(preserved_failed_control.has_value());
  assert(preserved_failed_control->status ==
         amr::Vda5050OutboxStatus::Failed);
  assert(preserved_failed_control->attempt_count == 1);
  assert(preserved_failed_control->last_error == "PUBACK_TIMEOUT");
  const auto duplicate_outbox = memory_outbox->enqueue_order(outbox_message);
  assert(duplicate_outbox.message_id == enqueued_outbox.message_id);
  assert(memory_outbox->list().size() == 1);
  auto conflicting_outbox = outbox_message;
  conflicting_outbox.payload += " ";
  bool rejected_outbox_conflict = false;
  try {
    memory_outbox->enqueue_order(conflicting_outbox);
  } catch (const std::runtime_error&) {
    rejected_outbox_conflict = true;
  }
  assert(rejected_outbox_conflict);
  auto conflicting_delivery_identity = outbox_message;
  conflicting_delivery_identity.deduplication_key += "/different-key";
  bool rejected_delivery_identity_conflict = false;
  try {
    memory_outbox->enqueue_order(conflicting_delivery_identity);
  } catch (const std::runtime_error&) {
    rejected_delivery_identity_conflict = true;
  }
  assert(rejected_delivery_identity_conflict);

  const auto first_claim = memory_outbox->claim_next("worker-a", 0);
  assert(first_claim.has_value());
  assert(first_claim->status == amr::Vda5050OutboxStatus::InFlight);
  assert(first_claim->attempt_count == 1);
  assert(!memory_outbox->supersede_unpublished_for_order(
      outbox_message.order_id));
  const auto reclaimed = memory_outbox->claim_next("worker-b", 60);
  assert(reclaimed.has_value());
  assert(reclaimed->message_id == first_claim->message_id);
  assert(reclaimed->claim_token != first_claim->claim_token);
  assert(!memory_outbox
              ->mark_published(first_claim->message_id, "worker-a",
                               first_claim->claim_token)
              .has_value());
  const auto fenced_publish = memory_outbox->mark_published(
      reclaimed->message_id, "worker-b", reclaimed->claim_token);
  assert(fenced_publish.has_value());
  assert(fenced_publish->status == amr::Vda5050OutboxStatus::Published);
  assert(!memory_outbox->claim_next("worker-c", 30).has_value());

  auto retry_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  retry_outbox->enqueue_order(outbox_message);
  auto scripted_transport = std::make_shared<ScriptedOutboxTransport>();
  scripted_transport->failures_remaining = 1;
  amr::Vda5050OutboxWorker retry_worker(
      retry_outbox, scripted_transport,
      amr::Vda5050OutboxWorkerConfig{"retry-worker", 30, 0, 0, 3});
  const auto retry_scheduled = retry_worker.run_once();
  assert(retry_scheduled.status ==
         amr::Vda5050OutboxWorkerStatus::RetryScheduled);
  assert(retry_scheduled.message->status ==
         amr::Vda5050OutboxStatus::Pending);
  assert(retry_scheduled.message->attempt_count == 1);
  assert(!retry_outbox->supersede_unpublished_for_order(
      outbox_message.order_id));
  const auto retry_published = retry_worker.run_once();
  assert(retry_published.status ==
         amr::Vda5050OutboxWorkerStatus::Published);
  assert(retry_published.message->status ==
         amr::Vda5050OutboxStatus::Published);
  assert(retry_published.message->attempt_count == 2);
  assert(scripted_transport->publish_calls == 2);
  assert(retry_worker.run_once().status ==
         amr::Vda5050OutboxWorkerStatus::NoMessage);
  assert(scripted_transport->publish_calls == 2);
  bool rejected_zero_worker_lease = false;
  try {
    amr::Vda5050OutboxWorker invalid_lease_worker(
        retry_outbox, scripted_transport,
        amr::Vda5050OutboxWorkerConfig{"invalid-lease-worker", 0, 0, 0, 3});
    (void)invalid_lease_worker;
  } catch (const std::invalid_argument&) {
    rejected_zero_worker_lease = true;
  }
  assert(rejected_zero_worker_lease);
  bool rejected_inverted_retry_window = false;
  try {
    amr::Vda5050OutboxWorker invalid_retry_worker(
        retry_outbox, scripted_transport,
        amr::Vda5050OutboxWorkerConfig{"invalid-retry-worker", 30, 10, 5, 3});
    (void)invalid_retry_worker;
  } catch (const std::invalid_argument&) {
    rejected_inverted_retry_window = true;
  }
  assert(rejected_inverted_retry_window);

  auto failed_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  const auto failed_enqueued = failed_outbox->enqueue_order(outbox_message);
  auto failing_transport = std::make_shared<ScriptedOutboxTransport>();
  failing_transport->failures_remaining = 1;
  amr::Vda5050OutboxWorker failed_worker(
      failed_outbox, failing_transport,
      amr::Vda5050OutboxWorkerConfig{"failed-worker", 30, 0, 0, 1});
  const auto terminal_failure = failed_worker.run_once();
  assert(terminal_failure.status ==
         amr::Vda5050OutboxWorkerStatus::Failed);
  assert(terminal_failure.message.has_value());
  assert(terminal_failure.message->status ==
         amr::Vda5050OutboxStatus::Failed);
  assert(terminal_failure.message->last_error == "injected broker failure");
  assert(!failed_outbox->supersede_unpublished_for_order(
      outbox_message.order_id));
  assert(!failed_outbox->claim_next("failed-bypass", 30).has_value());
  const auto manually_requeued =
      failed_outbox->requeue_failed(failed_enqueued.message_id);
  assert(manually_requeued.has_value());
  assert(manually_requeued->status == amr::Vda5050OutboxStatus::Pending);
  assert(manually_requeued->attempt_count == 0);
  assert(!manually_requeued->last_error.empty());
  assert(!failed_outbox->supersede_unpublished_for_order(
      outbox_message.order_id));
  const auto published_after_requeue = failed_worker.run_once();
  assert(published_after_requeue.status ==
         amr::Vda5050OutboxWorkerStatus::Published);
  assert(published_after_requeue.message->status ==
         amr::Vda5050OutboxStatus::Published);
  assert(failing_transport->publish_calls == 2);
  assert(!failed_outbox->requeue_failed(failed_enqueued.message_id)
              .has_value());

  auto publish_loss_delegate =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  publish_loss_delegate->enqueue_order(outbox_message);
  auto publish_loss_repository =
      std::make_shared<OwnershipLosingOutboxRepository>(
          publish_loss_delegate);
  publish_loss_repository->lose_publish_ownership = true;
  auto publish_loss_transport = std::make_shared<ScriptedOutboxTransport>();
  amr::Vda5050OutboxWorker publish_loss_worker(
      publish_loss_repository, publish_loss_transport,
      amr::Vda5050OutboxWorkerConfig{"publish-loss-worker", 30, 0, 0, 3});
  const auto publish_ownership_lost = publish_loss_worker.run_once();
  assert(publish_ownership_lost.status ==
         amr::Vda5050OutboxWorkerStatus::OwnershipLost);
  assert(publish_ownership_lost.publish.has_value());
  assert(publish_loss_transport->publish_calls == 1);
  assert(publish_loss_delegate->list().front().status ==
         amr::Vda5050OutboxStatus::InFlight);

  auto failure_loss_delegate =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  failure_loss_delegate->enqueue_order(outbox_message);
  auto failure_loss_repository =
      std::make_shared<OwnershipLosingOutboxRepository>(
          failure_loss_delegate);
  failure_loss_repository->lose_failure_ownership = true;
  auto failure_loss_transport = std::make_shared<ScriptedOutboxTransport>();
  failure_loss_transport->failures_remaining = 1;
  amr::Vda5050OutboxWorker failure_loss_worker(
      failure_loss_repository, failure_loss_transport,
      amr::Vda5050OutboxWorkerConfig{"failure-loss-worker", 30, 0, 0, 3});
  const auto failure_ownership_lost = failure_loss_worker.run_once();
  assert(failure_ownership_lost.status ==
         amr::Vda5050OutboxWorkerStatus::OwnershipLost);
  assert(!failure_ownership_lost.publish.has_value());
  assert(failure_ownership_lost.error == "injected broker failure");
  assert(failure_loss_delegate->list().front().status ==
         amr::Vda5050OutboxStatus::InFlight);

  auto ordered_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  const auto first_ordered = ordered_outbox->enqueue_order(outbox_message);
  auto second_same_vehicle = outbox_message;
  second_same_vehicle.vda_order_update_id += 1;
  second_same_vehicle.deduplication_key += "/2";
  second_same_vehicle.payload = "{\"orderUpdateId\":2}";
  ordered_outbox->enqueue_order(second_same_vehicle);
  auto other_vehicle = outbox_message;
  other_vehicle.vehicle_id = "sim_amr_002";
  other_vehicle.manufacturer = "demo";
  other_vehicle.serial_number = "sim-002";
  other_vehicle.vda_order_id = "vda_other";
  other_vehicle.deduplication_key = "demo/sim-002/ORDER/vda_other/1";
  other_vehicle.topic = "vda5050/v3/demo/sim-002/order";
  const auto other_enqueued = ordered_outbox->enqueue_order(other_vehicle);
  const auto ordered_first_claim =
      ordered_outbox->claim_next("ordered-a", 60);
  assert(ordered_first_claim.has_value());
  assert(ordered_first_claim->message_id == first_ordered.message_id);
  const auto parallel_vehicle_claim =
      ordered_outbox->claim_next("ordered-b", 60);
  assert(parallel_vehicle_claim.has_value());
  assert(parallel_vehicle_claim->message_id == other_enqueued.message_id);
  assert(!ordered_outbox->claim_next("ordered-c", 60).has_value());

  auto superseded_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  superseded_outbox->enqueue_order(outbox_message);
  superseded_outbox->enqueue_order(second_same_vehicle);
  assert(superseded_outbox->next_order_update_id(
             outbox_message.vda_order_id) == 3);
  assert(superseded_outbox->supersede_unpublished_for_order(
      outbox_message.order_id));
  const auto superseded_rows = superseded_outbox->list();
  assert(superseded_rows.size() == 2);
  assert(superseded_rows.front().status ==
         amr::Vda5050OutboxStatus::Superseded);
  assert(superseded_rows.back().status ==
         amr::Vda5050OutboxStatus::Superseded);
  assert(!superseded_outbox->claim_next("superseded-worker", 30)
              .has_value());

  auto reset_budget_outbox =
      std::make_shared<amr::InMemoryVda5050OutboxRepository>();
  const auto reset_budget_message =
      reset_budget_outbox->enqueue_order(outbox_message);
  auto reset_budget_transport = std::make_shared<ScriptedOutboxTransport>();
  reset_budget_transport->failures_remaining = 4;
  amr::Vda5050OutboxWorker reset_budget_worker(
      reset_budget_outbox, reset_budget_transport,
      amr::Vda5050OutboxWorkerConfig{"reset-budget-worker", 30, 0, 0, 3});
  assert(reset_budget_worker.run_once().status ==
         amr::Vda5050OutboxWorkerStatus::RetryScheduled);
  assert(reset_budget_worker.run_once().status ==
         amr::Vda5050OutboxWorkerStatus::RetryScheduled);
  assert(reset_budget_worker.run_once().status ==
         amr::Vda5050OutboxWorkerStatus::Failed);
  const auto reset_budget_requeued =
      reset_budget_outbox->requeue_failed(reset_budget_message.message_id);
  assert(reset_budget_requeued.has_value());
  assert(reset_budget_requeued->attempt_count == 0);
  const auto reset_budget_retry = reset_budget_worker.run_once();
  assert(reset_budget_retry.status ==
         amr::Vda5050OutboxWorkerStatus::RetryScheduled);
  assert(reset_budget_retry.message->attempt_count == 1);

  amr::MqttClientConfig mqtt_config;
  mqtt_config.host = "localhost";
  mqtt_config.port = 1884;
  mqtt_config.topic_prefix = "vda5050/v3";
  mqtt_config.client_id = "test-client";
  mqtt_config.qos = 1;
  const amr::MqttCliVdaOrderPublisher mqtt_publisher(mqtt_config);
  const auto command =
      mqtt_publisher.build_command(dispatch.route_segment, dispatch.vda_order_json);
  assert(command.find("mosquitto_pub") != std::string::npos);
  assert(command.find("-p 1884") != std::string::npos);
  assert(command.find("vda5050/v3/demo/sim-001/order") != std::string::npos);
  assert(command.find("timeout --signal=TERM") != std::string::npos);
  amr::PahoMqttOptions invalid_paho_options;
  invalid_paho_options.publish_timeout_milliseconds = 0;
  bool rejected_invalid_paho_timeout = false;
  try {
    amr::PahoMqttSession invalid_paho_session(invalid_paho_options);
    (void)invalid_paho_session;
  } catch (const std::invalid_argument&) {
    rejected_invalid_paho_timeout = true;
  }
  assert(rejected_invalid_paho_timeout);
  assert(command.find("\"version\":\"3.0.0\"") != std::string::npos);

  const auto paho_options = amr::make_paho_options_from_config(mqtt_config);
  assert(paho_options.server_uri == "tcp://localhost:1884");
  assert(paho_options.client_id == "test-client");
  if (!amr::is_paho_mqtt_runtime_available()) {
    amr::PahoMqttSession paho_session(paho_options);
    assert(!paho_session.is_connected());
    bool unavailable_thrown = false;
    try {
      paho_session.publish(amr::MqttMessage{
          "vda5050/v3/demo/sim-001/order", "{}", 1, false});
    } catch (const std::runtime_error&) {
      unavailable_thrown = true;
    }
    assert(unavailable_thrown);
  }

  assert(amr::mqtt_topic_matches("vda5050/v3/+/+/state",
                                 "vda5050/v3/demo/sim-001/state"));
  assert(amr::mqtt_topic_matches("vda5050/v3/#",
                                 "vda5050/v3/demo/sim-001/connection"));
  assert(!amr::mqtt_topic_matches("vda5050/v3/+/+/state",
                                  "vda5050/v3/demo/sim-001/order"));

  auto mqtt_session = std::make_shared<amr::InMemoryMqttSession>();
  amr::Vda5050MqttGateway vda_gateway(mqtt_config, mqtt_session);
  vda_gateway.connect();
  assert(vda_gateway.is_connected());

  std::vector<amr::Vda5050InboundMessage> inbound_messages;
  vda_gateway.subscribe_vehicle_inputs(
      [&inbound_messages](const amr::Vda5050InboundMessage& message) {
        inbound_messages.push_back(message);
      });

  const auto gateway_publish =
      vda_gateway.publish_order(dispatch.route_segment, dispatch.vda_order_json);
  assert(gateway_publish.mode == "mqtt-session");
  assert(gateway_publish.topic == "vda5050/v3/demo/sim-001/order");
  assert(mqtt_session->published_messages().size() == 1);

  const auto instant_action = vda_gateway.publish_instant_action(
      vehicle.manufacturer, vehicle.serial_number, "pause", "ia_pause_test");
  assert(instant_action.topic ==
         "vda5050/v3/demo/sim-001/instantActions");
  assert(mqtt_session->published_messages().back().payload.find(
             "\"actionType\":\"pause\"") != std::string::npos);
  assert(mqtt_session->published_messages().back().payload.find(
             "\"actions\":[{") != std::string::npos);
  assert(mqtt_session->published_messages().back().payload.find(
             "\"blockingType\":\"NONE\"") != std::string::npos);
  assert(mqtt_session->published_messages().back().payload.find(
             "\"instantActions\"") == std::string::npos);

  mqtt_session->publish(amr::MqttMessage{
      amr::vda_state_topic(vehicle.manufacturer, vehicle.serial_number),
      amr::build_vda5050_state_json(state),
      1,
      false,
  });
  mqtt_session->publish(amr::MqttMessage{
      amr::vda_connection_topic(vehicle.manufacturer, vehicle.serial_number),
      "{\"connectionState\":\"ONLINE\"}",
      1,
      false,
  });
  assert(inbound_messages.size() == 2);
  assert(inbound_messages.front().channel ==
         amr::Vda5050InboundChannel::State);
  assert(inbound_messages.front().manufacturer == "demo");
  assert(inbound_messages.front().serial_number == "sim-001");
  assert(inbound_messages.back().channel ==
         amr::Vda5050InboundChannel::Connection);

  amr::KernelEngine inbound_connection_kernel(
      amr::FileVdaOrderPublisher("kernel-inbound-connection-test-outbox"));
  const auto inbound_connection_order =
      inbound_connection_kernel.create_order(
          {"WMS-TEST-CONN-001", "WMS", "PICK-01", "DROP-01", 80});
  const auto inbound_connection_dispatch =
      inbound_connection_kernel.dispatch_order(inbound_connection_order.order_id);
  assert(inbound_connection_dispatch.has_value());
  const auto connection_offline_result = amr::apply_vda5050_inbound_to_kernel(
      inbound_connection_kernel,
      amr::Vda5050InboundMessage{
          amr::Vda5050InboundChannel::Connection,
          "demo",
          "sim-001",
          amr::vda_connection_topic("demo", "sim-001"),
          "{\"connectionState\":\"CONNECTIONBROKEN\"}",
      });
  assert(connection_offline_result.applied);
  assert(connection_offline_result.reason == "CONNECTION_OFFLINE_APPLIED");
  assert(connection_offline_result.vehicle.has_value());
  assert(connection_offline_result.vehicle->connection_status ==
         amr::ConnectionStatus::Offline);
  const auto order_after_connection_offline =
      inbound_connection_kernel.get_order(inbound_connection_order.order_id);
  assert(order_after_connection_offline.has_value());
  assert(order_after_connection_offline->status ==
         amr::TransportOrderStatus::Recovering);

  const auto rmf_request = amr::build_rmf_task_request(order);
  assert(rmf_request.request_id == "rmf_req_" + order.order_id);
  assert(rmf_request.kind == amr::RmfTaskKind::PickupDropoff);
  assert(rmf_request.pickup_location_code == "PICK-01");
  assert(rmf_request.dropoff_location_code == "DROP-01");
  auto runtime_mapped_order = order;
  runtime_mapped_order.pickup_rmf_waypoint_name = "rmf_pick_alpha";
  runtime_mapped_order.dropoff_rmf_waypoint_name = "rmf_drop_omega";
  const auto runtime_mapped_request =
      amr::build_rmf_task_request(runtime_mapped_order);
  assert(runtime_mapped_request.pickup_location_code == "rmf_pick_alpha");
  assert(runtime_mapped_request.dropoff_location_code == "rmf_drop_omega");

  const auto rmf_api_request = amr::build_rmf_dispatch_api_request_json(
      rmf_request, 1785756000000, "mhs-kernel-test", "sim_fleet");
  assert(rmf_api_request.find("\"type\":\"dispatch_task_request\"") !=
         std::string::npos);
  assert(rmf_api_request.find("\"category\":\"compose\"") !=
         std::string::npos);
  assert(rmf_api_request.find("\"category\":\"go_to_place\"") !=
         std::string::npos);
  assert(rmf_api_request.find("\"waypoint\":\"PICK-01\"}]") !=
         std::string::npos);
  assert(rmf_api_request.find("\"waypoint\":\"DROP-01\"}]") !=
         std::string::npos);
  assert(rmf_api_request.find("\"fleet_name\":\"sim_fleet\"") !=
         std::string::npos);
  assert(rmf_api_request.find(
             "mhs_priority=" + std::to_string(rmf_request.priority)) !=
         std::string::npos);

  amr::InMemoryRmfTaskClient rmf_client;
  const auto rmf_submission = rmf_client.submit_task(rmf_request, {vehicle});
  assert(rmf_submission.accepted);
  assert(rmf_submission.status == amr::RmfTaskStatus::Awarded);
  assert(rmf_submission.assigned_vehicle_id == vehicle.vehicle_id);
  assert(rmf_submission.route_plan.has_value());
  assert(rmf_submission.route_plan->waypoints.size() == 5);
  assert(rmf_submission.route_plan->lanes.size() == 4);
  const auto rmf_route_json =
      amr::rmf_route_plan_to_json(*rmf_submission.route_plan);
  assert(rmf_route_json.find("\"locationCode\":\"PICK-01\"") !=
         std::string::npos);
  assert(rmf_route_json.find("\"vdaEdgeId\":\"E-LIFT-F1-LIFT-F2\"") !=
         std::string::npos);
  const auto parsed_rmf_route =
      amr::parse_rmf_route_plan_json(rmf_route_json);
  assert(parsed_rmf_route.has_value());
  assert(parsed_rmf_route->plan_id == rmf_submission.route_plan->plan_id);
  assert(parsed_rmf_route->task_id == rmf_submission.task_id);
  assert(parsed_rmf_route->waypoints.size() == 5);
  assert(parsed_rmf_route->waypoints[2].location_code == "LIFT-F1");
  assert(parsed_rmf_route->lanes.size() == 4);
  assert(parsed_rmf_route->lanes[2].max_speed == 0.5);
  assert(!amr::parse_rmf_route_plan_json("{\"planId\":\"incomplete\"}"));

  auto runtime_route = *rmf_submission.route_plan;
  runtime_route.site_code = "SITE_RUNTIME";
  runtime_route.map_version = "2026.08";
  runtime_route.source_sha256 = std::string(64, 'a');
  runtime_route.manifest_sha256 = std::string(64, 'b');
  runtime_route.activation_generation = 17;
  for (auto& waypoint : runtime_route.waypoints) {
    waypoint.map_id = runtime_route.site_code + "/" +
                      runtime_route.map_version + "/" + waypoint.floor_code;
  }
  const auto runtime_route_json = amr::rmf_route_plan_to_json(runtime_route);
  assert(runtime_route_json.find("\"activationGeneration\":17") !=
         std::string::npos);
  assert(runtime_route_json.find(
             "\"mapId\":\"SITE_RUNTIME/2026.08/F1\"") !=
         std::string::npos);
  const auto parsed_runtime_route =
      amr::parse_rmf_route_plan_json(runtime_route_json);
  assert(parsed_runtime_route.has_value());
  assert(parsed_runtime_route->manifest_sha256 == std::string(64, 'b'));
  assert(parsed_runtime_route->activation_generation == 17);
  assert(parsed_runtime_route->waypoints.front().map_id ==
         "SITE_RUNTIME/2026.08/F1");
  auto partial_runtime_identity = runtime_route_json;
  const auto manifest_identity_field =
      ",\"manifestSha256\":\"" + std::string(64, 'b') + "\"";
  const auto manifest_identity_position =
      partial_runtime_identity.find(manifest_identity_field);
  assert(manifest_identity_position != std::string::npos);
  partial_runtime_identity.erase(manifest_identity_position,
                                 manifest_identity_field.size());
  assert(!amr::parse_rmf_route_plan_json(partial_runtime_identity));

  const auto serialized_rmf_request =
      amr::rmf_task_request_to_json(rmf_request);
  assert(serialized_rmf_request.find(
             "\"requestId\":\"" + rmf_request.request_id + "\"") !=
         std::string::npos);
  assert(serialized_rmf_request.find("\"kind\":\"PICKUP_DROPOFF\"") !=
         std::string::npos);
  const auto serialized_rmf_submission =
      amr::rmf_task_submission_to_json(rmf_submission);
  const auto parsed_rmf_submission =
      amr::parse_rmf_task_submission_json(serialized_rmf_submission);
  assert(parsed_rmf_submission.has_value());
  assert(parsed_rmf_submission->accepted);
  assert(parsed_rmf_submission->task_id == rmf_submission.task_id);
  assert(parsed_rmf_submission->assigned_vehicle_id == vehicle.vehicle_id);
  assert(parsed_rmf_submission->route_plan.has_value());
  assert(parsed_rmf_submission->route_plan->plan_id ==
         rmf_submission.route_plan->plan_id);
  assert(!amr::parse_rmf_task_submission_json(
      "{\"accepted\":true,\"status\":\"AWARDED\"}"));
  const auto parsed_rejected_rmf_submission =
      amr::parse_rmf_task_submission_json(
          "{\"accepted\":false,\"taskId\":\"\",\"status\":\"FAILED\","
          "\"assignedVehicleId\":\"\",\"message\":\"no bid\","
          "\"routePlan\":null}");
  assert(parsed_rejected_rmf_submission.has_value());
  assert(!parsed_rejected_rmf_submission->accepted);
  assert(!parsed_rejected_rmf_submission->route_plan.has_value());

  const auto rmf_segment = amr::convert_rmf_plan_to_route_segment(
      *rmf_submission.route_plan, order, vehicle);
  assert(rmf_segment.segment_id == "seg_" + order.order_id);
  assert(rmf_segment.nodes.size() == 5);
  assert(rmf_segment.edges.size() == 4);
  assert(rmf_segment.nodes[1].actions.front().action_type == "pick");
  assert(rmf_segment.nodes.back().actions.front().action_type == "drop");
  const auto rmf_vda_order = amr::build_vda5050_order_json(rmf_segment);
  assert(rmf_vda_order.find("\"orderId\":\"vda_to_") != std::string::npos);
  assert(rmf_vda_order.find("\"edgeId\":\"E-LIFT-F1-LIFT-F2\"") !=
         std::string::npos);
  const auto runtime_segment = amr::convert_rmf_plan_to_route_segment(
      runtime_route, runtime_mapped_order, vehicle);
  const auto runtime_vda_order =
      amr::build_vda5050_order_json(runtime_segment);
  assert(runtime_segment.activation_generation == 17);
  assert(runtime_segment.nodes[1].location_code == "PICK-01");
  assert(runtime_vda_order.find(
             "\"mapId\":\"SITE_RUNTIME/2026.08/F1\"") !=
         std::string::npos);

  auto runtime_binding_repositories = amr::make_in_memory_repositories();
  auto runtime_binding_order = runtime_mapped_order;
  runtime_binding_order.site_code = runtime_route.site_code;
  runtime_binding_order.map_version = runtime_route.map_version;
  runtime_binding_order.source_sha256 = runtime_route.source_sha256;
  runtime_binding_order.manifest_sha256 = runtime_route.manifest_sha256;
  runtime_binding_order.activation_generation =
      runtime_route.activation_generation;
  runtime_binding_order.status = amr::TransportOrderStatus::Dispatching;
  for (const auto& waypoint : runtime_route.waypoints) {
    if (waypoint.location_code == runtime_binding_order.pickup_location_code) {
      runtime_binding_order.pickup_rmf_waypoint_name = waypoint.waypoint_name;
    }
    if (waypoint.location_code == runtime_binding_order.dropoff_location_code) {
      runtime_binding_order.dropoff_rmf_waypoint_name = waypoint.waypoint_name;
    }
  }
  runtime_binding_repositories.orders->save(runtime_binding_order);
  runtime_binding_repositories.vehicles->save(vehicle);
  amr::KernelEngine runtime_binding_kernel(
      runtime_binding_repositories,
      amr::FileVdaOrderPublisher("kernel-runtime-binding-unused"), true);
  auto tampered_runtime_binding = rmf_submission;
  tampered_runtime_binding.route_plan = runtime_route;
  for (auto& waypoint : tampered_runtime_binding.route_plan->waypoints) {
    if (waypoint.location_code == runtime_binding_order.pickup_location_code) {
      waypoint.waypoint_name += "_tampered";
    }
  }
  const auto rejected_runtime_binding =
      runtime_binding_kernel.apply_rmf_task_submission_result(
          runtime_binding_order.order_id, tampered_runtime_binding);
  assert(rejected_runtime_binding.status ==
         amr::RmfSubmissionApplyStatus::Rejected);
  assert(rejected_runtime_binding.reason_code ==
         "RMF_ROUTE_TOPOLOGY_INVALID");

  const std::filesystem::path transactional_file_outbox =
      "kernel-transactional-outbox-must-stay-empty";
  std::filesystem::remove_all(transactional_file_outbox);
  auto transactional_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine transactional_kernel(
      transactional_repositories,
      amr::FileVdaOrderPublisher(transactional_file_outbox.string()), true);
  assert(transactional_kernel.transactional_outbox_enabled());
  const auto transactional_order = transactional_kernel.create_order(
      {"WMS-TEST-RMF-TRANSACTIONAL-OUTBOX-001", "WMS", "PICK-01",
       "DROP-01", 92});
  const auto transactional_request =
      transactional_kernel.begin_rmf_dispatch(transactional_order.order_id);
  assert(transactional_request.has_value());
  const auto transactional_submission = rmf_client.submit_task(
      *transactional_request, transactional_kernel.list_vehicles());
  const auto transactional_applied =
      transactional_kernel.apply_rmf_task_submission_result(
          transactional_order.order_id, transactional_submission);
  assert(transactional_applied.status ==
         amr::RmfSubmissionApplyStatus::Applied);
  assert(!transactional_applied.replayed);
  assert(transactional_applied.outcome.has_value());
  assert(transactional_applied.outcome->publish.mode == "postgres-outbox");
  assert(transactional_applied.outcome->publish.delivery_phase == "PENDING");
  assert(!transactional_applied.outcome->publish.message_id.empty());
  assert(transactional_applied.outcome->publish.target ==
         transactional_applied.outcome->publish.message_id);
  assert(!std::filesystem::exists(transactional_file_outbox));
  const auto transactional_message_id =
      transactional_applied.outcome->publish.message_id;
  const auto transactional_rows = transactional_repositories.outbox->list();
  assert(transactional_rows.size() == 1);
  assert(transactional_rows.front().message_id == transactional_message_id);
  assert(transactional_rows.front().status ==
         amr::Vda5050OutboxStatus::Pending);

  const auto transactional_replay =
      transactional_kernel.apply_rmf_task_submission_result(
          transactional_order.order_id, transactional_submission);
  assert(transactional_replay.status ==
         amr::RmfSubmissionApplyStatus::Applied);
  assert(transactional_replay.replayed);
  assert(transactional_replay.outcome.has_value());
  assert(transactional_replay.outcome->publish.message_id ==
         transactional_message_id);
  assert(transactional_repositories.outbox->list().size() == 1);
  assert(!std::filesystem::exists(transactional_file_outbox));

  auto transactional_transport =
      std::make_shared<ScriptedOutboxTransport>();
  amr::Vda5050OutboxWorker transactional_worker(
      transactional_repositories.outbox, transactional_transport,
      amr::Vda5050OutboxWorkerConfig{"transactional-worker", 30, 0, 0, 3});
  const auto transactional_published = transactional_worker.run_once();
  assert(transactional_published.status ==
         amr::Vda5050OutboxWorkerStatus::Published);
  assert(transactional_published.message->message_id ==
         transactional_message_id);
  assert(transactional_published.message->status ==
         amr::Vda5050OutboxStatus::Published);
  assert(transactional_transport->publish_calls == 1);

  const auto replay_after_transactional_publish =
      transactional_kernel.apply_rmf_task_submission_result(
          transactional_order.order_id, transactional_submission);
  assert(replay_after_transactional_publish.status ==
         amr::RmfSubmissionApplyStatus::Applied);
  assert(replay_after_transactional_publish.replayed);
  assert(replay_after_transactional_publish.outcome.has_value());
  assert(replay_after_transactional_publish.outcome->publish.message_id ==
         transactional_message_id);
  assert(replay_after_transactional_publish.outcome->publish.delivery_phase ==
         "PUBLISHED");
  assert(transactional_repositories.outbox->list().size() == 1);
  assert(transactional_worker.run_once().status ==
         amr::Vda5050OutboxWorkerStatus::NoMessage);
  assert(transactional_transport->publish_calls == 1);
  assert(!std::filesystem::exists(transactional_file_outbox));

  // EasyFullControl releases navigation one destination at a time. Verify
  // that every fragment becomes one durable command while the aggregate route
  // remains the dispatch/state-fencing view.
  const std::filesystem::path progressive_file_outbox =
      "kernel-progressive-rmf-outbox-must-stay-empty";
  std::filesystem::remove_all(progressive_file_outbox);
  auto progressive_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine progressive_kernel(
      progressive_repositories,
      amr::FileVdaOrderPublisher(progressive_file_outbox.string()), true);
  const auto progressive_order = progressive_kernel.create_order(
      {"WMS-TEST-RMF-PROGRESSIVE-001", "WMS", "PICK-01", "DROP-01", 93});
  const auto progressive_request =
      progressive_kernel.begin_rmf_dispatch(progressive_order.order_id);
  assert(progressive_request.has_value());
  const auto progressive_submission = rmf_client.submit_task(
      *progressive_request, progressive_kernel.list_vehicles());
  assert(progressive_submission.route_plan.has_value());
  const auto& progressive_full_route = *progressive_submission.route_plan;

  auto first_fragment = progressive_full_route;
  first_fragment.plan_id += "_nav_1";
  first_fragment.waypoints.assign(progressive_full_route.waypoints.begin(),
                                  progressive_full_route.waypoints.begin() + 2);
  first_fragment.lanes.assign(progressive_full_route.lanes.begin(),
                              progressive_full_route.lanes.begin() + 1);
  auto first_aggregate = first_fragment;
  first_aggregate.plan_id = progressive_full_route.plan_id;
  const amr::RmfNavigationIntent first_intent{
      progressive_submission.task_id + ":1", 1, false, first_fragment,
      first_aggregate};
  const auto first_intent_json =
      amr::rmf_navigation_intent_to_json(first_intent);
  const auto parsed_first_intent =
      amr::parse_rmf_navigation_intent_json(first_intent_json);
  assert(parsed_first_intent.has_value());
  assert(parsed_first_intent->intent_id == first_intent.intent_id);
  assert(parsed_first_intent->navigation_sequence == 1);
  assert(!parsed_first_intent->route_complete);
  assert(parsed_first_intent->fragment_route.waypoints.size() == 2);

  const auto first_applied =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, first_intent);
  assert(first_applied.status == amr::RmfSubmissionApplyStatus::Applied);
  assert(!first_applied.replayed);
  assert(first_applied.outcome.has_value());
  assert(first_applied.outcome->dispatch.route_segment.order_update_id == 1);
  assert(!first_applied.outcome->dispatch.route_segment.completes_order);
  assert(first_applied.outcome->dispatch.route_segment.nodes.size() == 2);
  assert(first_applied.outcome->dispatch.vda_order_json.find("N-DROP-01") ==
         std::string::npos);
  const auto first_route_actions = summarize_route_actions(
      first_applied.outcome->dispatch.route_segment);
  assert(first_route_actions.pick_count == 1);
  assert(first_route_actions.drop_count == 0);
  assert_unique_route_action_ids(first_route_actions);
  const auto progressive_pick_action_id =
      "act_pick_" + progressive_order.order_id;
  const auto progressive_drop_action_id =
      "act_drop_" + progressive_order.order_id;
  assert(progressive_pick_action_id != progressive_drop_action_id);
  assert(count_text_occurrences(
             first_applied.outcome->dispatch.vda_order_json,
             "\"actionType\":\"pick\"") == 1);
  assert(count_text_occurrences(
             first_applied.outcome->dispatch.vda_order_json,
             "\"actionId\":\"" + progressive_pick_action_id + "\"") ==
         1);
  assert(count_text_occurrences(
             first_applied.outcome->dispatch.vda_order_json,
             "\"actionType\":\"drop\"") == 0);
  const auto first_message_id = first_applied.outcome->publish.message_id;
  assert(!first_message_id.empty());
  assert(progressive_repositories.outbox->list().size() == 1);
  assert(!std::filesystem::exists(progressive_file_outbox));

  auto first_state = amr::build_mock_completed_state(
      first_applied.outcome->dispatch.route_segment);
  const auto first_state_order = progressive_kernel.apply_vda_state(first_state);
  assert(first_state_order.has_value());
  assert(first_state_order->status == amr::TransportOrderStatus::Assigned);
  assert(first_state_order->current_step == "WAITING_RMF_NAVIGATION");
  const auto first_state_vehicle =
      progressive_kernel.get_vehicle(first_aggregate.vehicle_id);
  assert(first_state_vehicle.has_value());
  assert(first_state_vehicle->status == amr::VehicleStatus::Executing);
  assert(first_state_vehicle->current_order_id == progressive_order.order_id);

  auto final_fragment = progressive_full_route;
  final_fragment.plan_id += "_nav_2";
  final_fragment.waypoints.assign(progressive_full_route.waypoints.begin() + 1,
                                  progressive_full_route.waypoints.end());
  final_fragment.lanes.assign(progressive_full_route.lanes.begin() + 1,
                              progressive_full_route.lanes.end());
  const amr::RmfNavigationIntent final_intent{
      progressive_submission.task_id + ":2", 2, true, final_fragment,
      progressive_full_route};
  auto pre_final_gap_intent = final_intent;
  pre_final_gap_intent.intent_id += ":gap";
  pre_final_gap_intent.navigation_sequence = 3;
  const auto pre_final_gap =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, pre_final_gap_intent);
  assert(pre_final_gap.status == amr::RmfSubmissionApplyStatus::Conflict);
  assert(pre_final_gap.reason_code == "RMF_NAVIGATION_SEQUENCE_CONFLICT");

  auto tampered_historical_pose = final_intent;
  tampered_historical_pose.intent_id += ":tampered-historical-pose";
  tampered_historical_pose.aggregate_route.waypoints.front().x += 0.25;
  const auto rejected_historical_pose =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, tampered_historical_pose);
  assert(rejected_historical_pose.status ==
         amr::RmfSubmissionApplyStatus::Conflict);
  assert(rejected_historical_pose.reason_code ==
         "RMF_NAVIGATION_ROUTE_CONFLICT");

  auto tampered_historical_location = final_intent;
  tampered_historical_location.intent_id += ":tampered-historical-location";
  tampered_historical_location.aggregate_route.waypoints.front()
      .location_code += "-TAMPERED";
  const auto rejected_historical_location =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, tampered_historical_location);
  assert(rejected_historical_location.status ==
         amr::RmfSubmissionApplyStatus::Conflict);
  assert(rejected_historical_location.reason_code ==
         "RMF_NAVIGATION_ROUTE_CONFLICT");

  auto tampered_fragment_pose = final_intent;
  tampered_fragment_pose.intent_id += ":tampered-fragment-pose";
  tampered_fragment_pose.fragment_route.waypoints.back().yaw += 0.25;
  const auto rejected_fragment_pose =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, tampered_fragment_pose);
  assert(rejected_fragment_pose.status ==
         amr::RmfSubmissionApplyStatus::Conflict);
  assert(rejected_fragment_pose.reason_code ==
         "RMF_NAVIGATION_ROUTE_CONFLICT");

  auto tampered_fragment_lane = final_intent;
  tampered_fragment_lane.intent_id += ":tampered-fragment-lane";
  tampered_fragment_lane.fragment_route.lanes.back().max_speed += 0.1;
  const auto rejected_fragment_lane =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, tampered_fragment_lane);
  assert(rejected_fragment_lane.status ==
         amr::RmfSubmissionApplyStatus::Conflict);
  assert(rejected_fragment_lane.reason_code ==
         "RMF_NAVIGATION_ROUTE_CONFLICT");
  assert(progressive_repositories.outbox->list().size() == 1);

  const auto final_applied =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, final_intent);
  assert(final_applied.status == amr::RmfSubmissionApplyStatus::Applied);
  assert(!final_applied.replayed);
  assert(final_applied.outcome.has_value());
  assert(final_applied.outcome->dispatch.route_segment.order_update_id == 2);
  assert(final_applied.outcome->dispatch.route_segment.completes_order);
  assert(final_applied.outcome->dispatch.route_segment.nodes.size() == 5);
  assert(final_applied.outcome->dispatch.vda_order_json.find("N-PARK-01") ==
         std::string::npos);
  const auto progressive_aggregate_actions = summarize_route_actions(
      final_applied.outcome->dispatch.route_segment);
  assert(progressive_aggregate_actions.pick_count == 1);
  assert(progressive_aggregate_actions.drop_count == 1);
  assert(progressive_aggregate_actions.action_id_counts.size() == 2);
  assert_unique_route_action_ids(progressive_aggregate_actions);
  const auto parsed_progressive_final_fragment =
      amr::parse_mock_vehicle_order_json(
          final_applied.outcome->dispatch.vda_order_json);
  assert(parsed_progressive_final_fragment.has_value());
  assert(parsed_progressive_final_fragment->node_ids.front() == "N-PICK-01");
  // The overlap node is present for VDA5050 continuity, but its pick action
  // was already released by update 1 and must not be emitted again.
  assert(count_text_occurrences(
             final_applied.outcome->dispatch.vda_order_json,
             "\"actionType\":\"pick\"") == 0);
  assert(count_text_occurrences(
             final_applied.outcome->dispatch.vda_order_json,
             "\"actionId\":\"" + progressive_pick_action_id + "\"") ==
         0);
  assert(count_text_occurrences(
             final_applied.outcome->dispatch.vda_order_json,
             "\"actionType\":\"drop\"") == 1);
  assert(count_text_occurrences(
             final_applied.outcome->dispatch.vda_order_json,
             "\"actionId\":\"" + progressive_drop_action_id + "\"") ==
         1);
  const auto final_message_id = final_applied.outcome->publish.message_id;
  assert(final_message_id != first_message_id);
  assert(progressive_repositories.outbox->list().size() == 2);

  const auto old_intent_replay =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, first_intent);
  assert(old_intent_replay.status == amr::RmfSubmissionApplyStatus::Applied);
  assert(old_intent_replay.replayed);
  assert(old_intent_replay.outcome->publish.message_id == first_message_id);
  assert(progressive_repositories.outbox->list().size() == 2);

  auto conflicting_first_intent = first_intent;
  conflicting_first_intent.fragment_route.lanes.front().max_speed += 0.1;
  const auto conflicting_first =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, conflicting_first_intent);
  assert(conflicting_first.status == amr::RmfSubmissionApplyStatus::Conflict);
  assert(conflicting_first.reason_code ==
         "RMF_NAVIGATION_INTENT_CONFLICT");
  auto gap_intent = final_intent;
  gap_intent.intent_id += ":gap";
  gap_intent.navigation_sequence = 4;
  const auto gap_result =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, gap_intent);
  assert(gap_result.status == amr::RmfSubmissionApplyStatus::NotAllowed);
  assert(gap_result.reason_code == "RMF_NAVIGATION_ALREADY_COMPLETE");

  const auto final_state = amr::build_mock_completed_state(
      final_applied.outcome->dispatch.route_segment);
  const auto completed_progressive_order =
      progressive_kernel.apply_vda_state(final_state);
  assert(completed_progressive_order.has_value());
  assert(completed_progressive_order->status ==
         amr::TransportOrderStatus::Completed);
  const auto final_intent_replay =
      progressive_kernel.apply_rmf_navigation_intent_result(
          progressive_order.order_id, final_intent);
  assert(final_intent_replay.status ==
         amr::RmfSubmissionApplyStatus::Applied);
  assert(final_intent_replay.replayed);
  assert(final_intent_replay.outcome->publish.message_id == final_message_id);
  const auto final_submission_replay =
      progressive_kernel.apply_rmf_task_submission_result(
          progressive_order.order_id, progressive_submission);
  assert(final_submission_replay.status ==
         amr::RmfSubmissionApplyStatus::Applied);
  assert(final_submission_replay.replayed);
  assert(final_submission_replay.outcome->publish.message_id ==
         final_message_id);
  assert(progressive_repositories.outbox->list().size() == 2);
  assert(!std::filesystem::exists(progressive_file_outbox));

  // A progressive RMF task may start at the dropoff, travel to pickup, and
  // return over the same graph. VDA5050 identifies each occurrence by
  // sequenceId, so repeated nodeId/edgeId values must remain valid without
  // allowing an earlier occurrence to complete or regress the order.
  auto looping_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine looping_kernel(
      looping_repositories,
      amr::FileVdaOrderPublisher(
          "kernel-looping-rmf-outbox-must-stay-empty"),
      true);
  const auto looping_order = looping_kernel.create_order(
      {"WMS-TEST-RMF-LOOPING-001", "WMS", "PICK-01", "DROP-01", 94});
  const auto looping_request =
      looping_kernel.begin_rmf_dispatch(looping_order.order_id);
  assert(looping_request.has_value());
  const auto looping_submission =
      rmf_client.submit_task(*looping_request, looping_kernel.list_vehicles());
  assert(looping_submission.route_plan.has_value());
  const auto demo_route = *looping_submission.route_plan;
  assert(demo_route.waypoints.size() == 5);
  assert(demo_route.lanes.size() == 4);

  auto reverse_lane = [](amr::RmfLanePlan lane) {
    lane.lane_name += "_reverse";
    std::swap(lane.start_vda_node_id, lane.end_vda_node_id);
    return lane;
  };
  auto looping_route = demo_route;
  looping_route.plan_id += "_round_trip";
  looping_route.waypoints = {
      demo_route.waypoints[4], demo_route.waypoints[3],
      demo_route.waypoints[2], demo_route.waypoints[1],
      demo_route.waypoints[2], demo_route.waypoints[3],
      demo_route.waypoints[4],
  };
  looping_route.lanes = {
      reverse_lane(demo_route.lanes[3]),
      reverse_lane(demo_route.lanes[2]),
      reverse_lane(demo_route.lanes[1]),
      demo_route.lanes[1],
      demo_route.lanes[2],
      demo_route.lanes[3],
  };
  assert(looping_route.waypoints.front().vda_node_id ==
         looping_route.waypoints.back().vda_node_id);
  assert(looping_route.lanes.front().vda_edge_id ==
         looping_route.lanes.back().vda_edge_id);

  auto looping_first_fragment = looping_route;
  looping_first_fragment.plan_id += "_nav_1";
  looping_first_fragment.waypoints.assign(looping_route.waypoints.begin(),
                                          looping_route.waypoints.begin() + 2);
  looping_first_fragment.lanes.assign(looping_route.lanes.begin(),
                                      looping_route.lanes.begin() + 1);
  auto looping_first_aggregate = looping_first_fragment;
  looping_first_aggregate.plan_id = looping_route.plan_id;
  const amr::RmfNavigationIntent looping_first_intent{
      looping_submission.task_id + ":loop:1", 1, false,
      looping_first_fragment, looping_first_aggregate};
  const auto looping_first_applied =
      looping_kernel.apply_rmf_navigation_intent_result(
          looping_order.order_id, looping_first_intent);
  assert(looping_first_applied.status ==
         amr::RmfSubmissionApplyStatus::Applied);
  assert(looping_first_applied.outcome.has_value());
  assert(looping_first_applied.outcome->dispatch.route_segment.nodes.front()
             .node_id == "N-DROP-01");
  assert(looping_first_applied.outcome->dispatch.route_segment.nodes.front()
             .actions.empty());
  const auto looping_first_actions = summarize_route_actions(
      looping_first_applied.outcome->dispatch.route_segment);
  assert(looping_first_actions.pick_count == 0);
  assert(looping_first_actions.drop_count == 0);
  assert(looping_first_actions.action_id_counts.empty());
  assert(count_text_occurrences(
             looping_first_applied.outcome->dispatch.vda_order_json,
             "\"actionType\":\"drop\"") == 0);

  auto looping_final_fragment = looping_route;
  looping_final_fragment.plan_id += "_nav_2";
  looping_final_fragment.waypoints.assign(looping_route.waypoints.begin() + 1,
                                          looping_route.waypoints.end());
  looping_final_fragment.lanes.assign(looping_route.lanes.begin() + 1,
                                      looping_route.lanes.end());
  const amr::RmfNavigationIntent looping_final_intent{
      looping_submission.task_id + ":loop:2", 2, true,
      looping_final_fragment, looping_route};
  const auto looping_final_applied =
      looping_kernel.apply_rmf_navigation_intent_result(
          looping_order.order_id, looping_final_intent);
  assert(looping_final_applied.status ==
         amr::RmfSubmissionApplyStatus::Applied);
  assert(looping_final_applied.outcome.has_value());
  const auto& looping_segment =
      looping_final_applied.outcome->dispatch.route_segment;
  assert(looping_segment.nodes.front().node_id ==
         looping_segment.nodes.back().node_id);
  assert(looping_segment.nodes.front().sequence_id == 0);
  assert(looping_segment.nodes.back().sequence_id == 12);
  assert(looping_segment.edges.front().edge_id ==
         looping_segment.edges.back().edge_id);
  assert(looping_segment.edges.front().sequence_id == 1);
  assert(looping_segment.edges.back().sequence_id == 11);
  assert(looping_segment.nodes.front().actions.empty());
  assert(looping_segment.nodes.back().actions.size() == 1);
  assert(looping_segment.nodes.back().actions.front().action_type == "drop");
  const auto looping_aggregate_actions =
      summarize_route_actions(looping_segment);
  assert(looping_aggregate_actions.pick_count == 1);
  assert(looping_aggregate_actions.drop_count == 1);
  assert(looping_aggregate_actions.action_id_counts.size() == 2);
  assert_unique_route_action_ids(looping_aggregate_actions);
  const auto looping_pick_action_id = "act_pick_" + looping_order.order_id;
  const auto looping_drop_action_id = "act_drop_" + looping_order.order_id;
  assert(looping_pick_action_id != looping_drop_action_id);
  assert(looping_aggregate_actions.action_id_counts.at(
             looping_pick_action_id) == 1);
  assert(looping_aggregate_actions.action_id_counts.at(
             looping_drop_action_id) == 1);

  // route_segment is the full state-fencing aggregate; vda_order_json is the
  // actual second fragment delivered to the vehicle.
  const auto parsed_looping_final_fragment =
      amr::parse_mock_vehicle_order_json(
          looping_final_applied.outcome->dispatch.vda_order_json);
  assert(parsed_looping_final_fragment.has_value());
  assert(parsed_looping_final_fragment->node_ids.size() == 6);
  assert(parsed_looping_final_fragment->node_ids.front() != "N-DROP-01");
  assert(parsed_looping_final_fragment->node_ids.back() == "N-DROP-01");
  assert(count_text_occurrences(
             looping_final_applied.outcome->dispatch.vda_order_json,
             "\"actionType\":\"pick\"") == 1);
  assert(count_text_occurrences(
             looping_final_applied.outcome->dispatch.vda_order_json,
             "\"actionType\":\"drop\"") == 1);
  assert(count_text_occurrences(
             looping_final_applied.outcome->dispatch.vda_order_json,
             "\"actionId\":\"" + looping_pick_action_id + "\"") == 1);
  assert(count_text_occurrences(
             looping_final_applied.outcome->dispatch.vda_order_json,
             "\"actionId\":\"" + looping_drop_action_id + "\"") == 1);
  assert(count_text_occurrences(
             looping_final_applied.outcome->dispatch.vda_order_json,
             "\"actionId\":") == 2);

  auto early_drop_state = amr::build_mock_completed_state(looping_segment);
  early_drop_state.last_node_id = looping_segment.nodes.front().node_id;
  early_drop_state.last_node_sequence_id =
      looping_segment.nodes.front().sequence_id;
  const auto early_drop_progress =
      looping_kernel.apply_vda_state(early_drop_state);
  assert(early_drop_progress.has_value());
  assert(early_drop_progress->status == amr::TransportOrderStatus::Assigned);
  assert(early_drop_progress->current_node_sequence_id == 0);

  auto later_lift_state = early_drop_state;
  later_lift_state.last_node_id = looping_segment.nodes[5].node_id;
  later_lift_state.last_node_sequence_id =
      looping_segment.nodes[5].sequence_id;
  const auto later_lift_progress =
      looping_kernel.apply_vda_state(later_lift_state);
  assert(later_lift_progress.has_value());
  assert(later_lift_progress->status == amr::TransportOrderStatus::Assigned);
  assert(later_lift_progress->current_node_sequence_id == 10);

  auto stale_same_lift_state = later_lift_state;
  stale_same_lift_state.last_node_id = looping_segment.nodes[1].node_id;
  stale_same_lift_state.last_node_sequence_id =
      looping_segment.nodes[1].sequence_id;
  assert(!looping_kernel.apply_vda_state(stale_same_lift_state));
  const auto after_stale_same_lift =
      looping_kernel.get_order(looping_order.order_id);
  assert(after_stale_same_lift.has_value());
  assert(after_stale_same_lift->current_node_sequence_id == 10);

  const auto looping_completed = looping_kernel.apply_vda_state(
      amr::build_mock_completed_state(looping_segment));
  assert(looping_completed.has_value());
  assert(looping_completed->status == amr::TransportOrderStatus::Completed);
  assert(looping_completed->current_node_sequence_id == 12);
  assert(looping_repositories.outbox->list().size() == 2);

  auto progressive_http_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine progressive_http_kernel(
      progressive_http_repositories,
      amr::FileVdaOrderPublisher(
          "kernel-progressive-http-outbox-must-stay-empty"),
      true);
  const auto progressive_http_order = progressive_http_kernel.create_order(
      {"WMS-TEST-RMF-PROGRESSIVE-HTTP-001", "WMS", "PICK-01", "DROP-01",
       93});
  const auto progressive_http_request =
      progressive_http_kernel.begin_rmf_dispatch(progressive_http_order.order_id);
  assert(progressive_http_request.has_value());
  const auto progressive_http_submission = rmf_client.submit_task(
      *progressive_http_request, progressive_http_kernel.list_vehicles());
  auto progressive_http_fragment =
      *progressive_http_submission.route_plan;
  progressive_http_fragment.plan_id += "_nav_1";
  progressive_http_fragment.waypoints.resize(2);
  progressive_http_fragment.lanes.resize(1);
  auto progressive_http_aggregate = progressive_http_fragment;
  progressive_http_aggregate.plan_id =
      progressive_http_submission.route_plan->plan_id;
  const amr::RmfNavigationIntent progressive_http_intent{
      progressive_http_submission.task_id + ":1", 1, false,
      progressive_http_fragment, progressive_http_aggregate};
  amr::KernelHttpService progressive_http_service(
      std::move(progressive_http_kernel));
  const auto progressive_http_applied = progressive_http_service.handle_request(
      amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" +
              progressive_http_order.order_id + "/navigation-intents",
          amr::rmf_navigation_intent_to_json(progressive_http_intent),
      });
  assert(progressive_http_applied.status == 202);
  assert(progressive_http_applied.body.find(
             "\"deliveryPhase\":\"PENDING\"") != std::string::npos);
  assert(progressive_http_applied.body.find("\"routeComplete\":false") !=
         std::string::npos);
  const auto progressive_http_replay = progressive_http_service.handle_request(
      amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" +
              progressive_http_order.order_id + "/navigation-intents",
          amr::rmf_navigation_intent_to_json(progressive_http_intent),
      });
  assert(progressive_http_replay.status == 200);
  assert(progressive_http_replay.body.find("\"idempotentReplay\":true") !=
         std::string::npos);
  const auto progressive_http_invalid =
      progressive_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" +
              progressive_http_order.order_id + "/navigation-intents",
          "{\"intentId\":\"broken\"}",
      });
  assert(progressive_http_invalid.status == 400);

  const std::filesystem::path reassign_transactional_file_outbox =
      "kernel-reassign-transactional-outbox-must-stay-empty";
  std::filesystem::remove_all(reassign_transactional_file_outbox);
  auto reassign_transactional_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine reassign_transactional_kernel(
      reassign_transactional_repositories,
      amr::FileVdaOrderPublisher(
          reassign_transactional_file_outbox.string()),
      true);
  auto reassign_transactional_spare = amr::make_demo_vehicle();
  reassign_transactional_spare.vehicle_id = "sim_amr_002";
  reassign_transactional_spare.code = "SIM-AMR-002";
  reassign_transactional_spare.serial_number = "sim-002";
  reassign_transactional_kernel.register_vehicle(
      reassign_transactional_spare);
  const auto reassign_transactional_order =
      reassign_transactional_kernel.create_order(
          {"WMS-TEST-TRANSACTIONAL-REASSIGN-001", "WMS", "PICK-01",
           "DROP-01", 91});
  const auto reassign_transactional_initial =
      reassign_transactional_kernel.dispatch_order(
          reassign_transactional_order.order_id);
  assert(reassign_transactional_initial.has_value());
  assert(reassign_transactional_initial->dispatch.route_segment.order_update_id ==
         1);
  assert(reassign_transactional_kernel
             .report_order_failure(reassign_transactional_order.order_id,
                                   "REASSIGN_TEST")
             .has_value());
  const auto reassign_to_spare = reassign_transactional_kernel.reassign_order(
      reassign_transactional_order.order_id, "sim_amr_002");
  assert(reassign_to_spare.has_value());
  assert(reassign_to_spare->dispatch.route_segment.order_update_id == 2);
  auto reassign_rows = reassign_transactional_repositories.outbox->list();
  assert(reassign_rows.size() == 2);
  assert(reassign_rows[0].status ==
         amr::Vda5050OutboxStatus::Superseded);
  assert(reassign_rows[1].status == amr::Vda5050OutboxStatus::Pending);
  const auto reassign_back_to_primary =
      reassign_transactional_kernel.reassign_order(
          reassign_transactional_order.order_id, "sim_amr_001");
  assert(reassign_back_to_primary.has_value());
  assert(reassign_back_to_primary->dispatch.route_segment.order_update_id == 3);
  reassign_rows = reassign_transactional_repositories.outbox->list();
  assert(reassign_rows.size() == 3);
  assert(reassign_rows[0].status ==
         amr::Vda5050OutboxStatus::Superseded);
  assert(reassign_rows[1].status ==
         amr::Vda5050OutboxStatus::Superseded);
  assert(reassign_rows[2].status == amr::Vda5050OutboxStatus::Pending);
  auto reassign_transactional_transport =
      std::make_shared<ScriptedOutboxTransport>();
  amr::Vda5050OutboxWorker reassign_transactional_worker(
      reassign_transactional_repositories.outbox,
      reassign_transactional_transport,
      amr::Vda5050OutboxWorkerConfig{"reassign-transactional-worker", 30, 0,
                                     0, 3});
  const auto latest_reassign_published =
      reassign_transactional_worker.run_once();
  assert(latest_reassign_published.status ==
         amr::Vda5050OutboxWorkerStatus::Published);
  assert(reassign_transactional_transport->publish_calls == 1);
  assert(reassign_transactional_transport->published_messages.front()
             .vehicle_id == "sim_amr_001");
  assert(reassign_transactional_transport->published_messages.front()
             .vda_order_update_id == 3);
  assert(reassign_transactional_worker.run_once().status ==
         amr::Vda5050OutboxWorkerStatus::NoMessage);
  assert(!std::filesystem::exists(reassign_transactional_file_outbox));

  auto offline_vehicle = vehicle;
  offline_vehicle.status = amr::VehicleStatus::Offline;
  offline_vehicle.connection_status = amr::ConnectionStatus::Offline;
  const auto failed_submission =
      rmf_client.submit_task(rmf_request, {offline_vehicle});
  assert(!failed_submission.accepted);
  assert(failed_submission.status == amr::RmfTaskStatus::Failed);
  assert(rmf_client.cancel_task(rmf_submission.task_id));
  assert(rmf_client.canceled_task_ids().back() == rmf_submission.task_id);

  const auto healthy_heartbeat = amr::assess_vehicle_heartbeat(
      vehicle, std::chrono::milliseconds(2999));
  assert(healthy_heartbeat.transition ==
         amr::VehicleHeartbeatTransition::None);
  assert(healthy_heartbeat.reason == "HEALTHY");
  const auto unstable_heartbeat = amr::assess_vehicle_heartbeat(
      vehicle, std::chrono::milliseconds(3000));
  assert(unstable_heartbeat.transition ==
         amr::VehicleHeartbeatTransition::MarkUnstable);
  assert(unstable_heartbeat.target_connection_status ==
         amr::ConnectionStatus::Unstable);
  const auto offline_heartbeat = amr::assess_vehicle_heartbeat(
      vehicle, std::chrono::milliseconds(10000));
  assert(offline_heartbeat.transition ==
         amr::VehicleHeartbeatTransition::MarkOffline);
  assert(offline_heartbeat.target_connection_status ==
         amr::ConnectionStatus::Offline);

  auto pick_failed_state = state;
  pick_failed_state.last_node_id = "N-PICK-01";
  pick_failed_state.last_node_sequence_id = 2;
  pick_failed_state.has_errors = true;
  pick_failed_state.error_types = {"PICK_FAILED"};
  const auto pick_failure_assessment =
      amr::assess_task_failure_from_vda_state(
          vehicle, dispatch.order, dispatch, pick_failed_state);
  assert(pick_failure_assessment.decision ==
         amr::TaskFailureDecision::RetrySameVehicle);
  assert(pick_failure_assessment.reason ==
         "TASK_FAILURE_PICK_FAILED_RETRY_SAME_VEHICLE");

  auto vehicle_error_state = state;
  vehicle_error_state.last_node_id = "N-PICK-01";
  vehicle_error_state.last_node_sequence_id = 2;
  vehicle_error_state.has_errors = true;
  vehicle_error_state.error_types = {"VEHICLE_ERROR"};
  const auto vehicle_failure_assessment =
      amr::assess_task_failure_from_vda_state(
          vehicle, dispatch.order, dispatch, vehicle_error_state);
  assert(vehicle_failure_assessment.decision ==
         amr::TaskFailureDecision::ReassignVehicle);

  auto repositories = amr::make_in_memory_repositories();
  repositories.orders->save(order);
  repositories.vehicles->save(vehicle);
  assert(repositories.orders->find_by_id(order.order_id).has_value());
  assert(repositories.vehicles->find_by_id(vehicle.vehicle_id).has_value());
  assert(repositories.vehicles
             ->find_by_vda_identity(vehicle.manufacturer, vehicle.serial_number)
             .has_value());
  repositories.dispatches->save_task_steps(order.order_id, dispatch.task_steps);
  repositories.dispatches->save_dispatch_result(dispatch);
  assert(repositories.dispatches->find_task_steps(order.order_id).size() == 4);
  assert(repositories.dispatches->find_dispatch_result(order.order_id).has_value());
  const amr::RmfSubmissionReceipt memory_receipt{
      amr::RmfSubmissionReceiptPhase::Applied,
      rmf_submission,
      "",
      "",
  };
  repositories.dispatches->save_rmf_submission_receipt(order.order_id,
                                                       memory_receipt);
  const auto restored_memory_receipt =
      repositories.dispatches->find_rmf_submission_receipt(order.order_id);
  assert(restored_memory_receipt.has_value());
  assert(restored_memory_receipt->submission.task_id == rmf_submission.task_id);

  amr::ControlCommand memory_cancel_command;
  memory_cancel_command.command_id = "control_cancel_test";
  memory_cancel_command.order_id = order.order_id;
  memory_cancel_command.vehicle_id = vehicle.vehicle_id;
  memory_cancel_command.type = amr::ControlCommandType::CancelOrder;
  memory_cancel_command.command_sequence = 1;
  memory_cancel_command.action_id = "cancel_test";
  memory_cancel_command.header_id = 1;
  memory_cancel_command.vda_order_id = dispatch.route_segment.vda_order_id;
  memory_cancel_command.vda_order_update_id =
      dispatch.route_segment.order_update_id;
  memory_cancel_command.idempotency_key = "cancel-idempotency-test";
  memory_cancel_command.request_sha256 = std::string(64, 'a');
  memory_cancel_command.status = amr::ControlCommandStatus::Requested;
  assert(repositories.control_commands->next_header_id_for_vehicle(
             vehicle.vehicle_id) == 1);
  assert(repositories.control_commands->next_sequence_for_order(
             order.order_id) == 1);
  repositories.control_commands->save(memory_cancel_command);
  assert(repositories.control_commands->next_header_id_for_vehicle(
             vehicle.vehicle_id) == 2);
  assert(repositories.control_commands->next_sequence_for_order(
             order.order_id) == 2);
  const auto restored_memory_cancel =
      repositories.control_commands->find_by_action_id("cancel_test");
  assert(restored_memory_cancel.has_value());
  assert(restored_memory_cancel->status ==
         amr::ControlCommandStatus::Requested);
  memory_cancel_command.status = amr::ControlCommandStatus::Failed;
  memory_cancel_command.failure_reason = "VDA_CANCEL_ACTION_FAILED";
  repositories.control_commands->save(memory_cancel_command);
  auto invalid_cancel_transition = memory_cancel_command;
  invalid_cancel_transition.status = amr::ControlCommandStatus::Finished;
  invalid_cancel_transition.failure_reason.clear();
  bool rejected_cancel_terminal_rewrite = false;
  try {
    repositories.control_commands->save(invalid_cancel_transition);
  } catch (const std::runtime_error&) {
    rejected_cancel_terminal_rewrite = true;
  }
  assert(rejected_cancel_terminal_rewrite);

  amr::ControlCommand memory_start_pause;
  memory_start_pause.command_id = "control_start_pause_test_1";
  memory_start_pause.order_id = order.order_id;
  memory_start_pause.vehicle_id = vehicle.vehicle_id;
  memory_start_pause.type = amr::ControlCommandType::StartPause;
  memory_start_pause.command_sequence = 2;
  memory_start_pause.action_id = "start_pause_test_1";
  memory_start_pause.header_id = 2;
  memory_start_pause.vda_order_id = dispatch.route_segment.vda_order_id;
  memory_start_pause.vda_order_update_id =
      dispatch.route_segment.order_update_id;
  memory_start_pause.idempotency_key = "pause-cycle-1-start";
  memory_start_pause.request_sha256 = std::string(64, 'b');
  memory_start_pause.reason = "pause for aisle inspection";
  memory_start_pause.restore_order_status =
      amr::TransportOrderStatus::Assigned;
  memory_start_pause.restore_current_step = "MOVE_TO_PICKUP";
  memory_start_pause.restore_vehicle_status = amr::VehicleStatus::Executing;
  auto missing_pause_reason = memory_start_pause;
  missing_pause_reason.reason.clear();
  bool rejected_missing_pause_reason = false;
  try {
    repositories.control_commands->save(missing_pause_reason);
  } catch (const std::invalid_argument&) {
    rejected_missing_pause_reason = true;
  }
  assert(rejected_missing_pause_reason);
  repositories.control_commands->save(memory_start_pause);
  assert(repositories.control_commands->find_latest_by_order(order.order_id)
             ->command_id == memory_start_pause.command_id);
  assert(repositories.control_commands
             ->find_by_order_and_idempotency(
                 order.order_id, memory_start_pause.idempotency_key)
             ->request_sha256 == memory_start_pause.request_sha256);
  assert(repositories.control_commands->find_by_id(memory_start_pause.command_id)
             ->reason == memory_start_pause.reason);

  memory_start_pause.status = amr::ControlCommandStatus::Finished;
  repositories.control_commands->save(memory_start_pause);
  auto memory_stop_pause = memory_start_pause;
  memory_stop_pause.command_id = "control_stop_pause_test_1";
  memory_stop_pause.type = amr::ControlCommandType::StopPause;
  memory_stop_pause.command_sequence = 3;
  memory_stop_pause.action_id = "stop_pause_test_1";
  memory_stop_pause.header_id = 3;
  memory_stop_pause.idempotency_key = "pause-cycle-1-stop";
  memory_stop_pause.request_sha256 = std::string(64, 'c');
  memory_stop_pause.reason = "inspection complete";
  memory_stop_pause.status = amr::ControlCommandStatus::Finished;
  repositories.control_commands->save(memory_stop_pause);

  auto memory_second_start = memory_start_pause;
  memory_second_start.command_id = "control_start_pause_test_2";
  memory_second_start.command_sequence = 4;
  memory_second_start.action_id = "start_pause_test_2";
  memory_second_start.header_id = 4;
  memory_second_start.idempotency_key = "pause-cycle-2-start";
  memory_second_start.request_sha256 = std::string(64, 'd');
  memory_second_start.reason = "second pause cycle";
  memory_second_start.status = amr::ControlCommandStatus::Requested;
  repositories.control_commands->save(memory_second_start);
  const auto latest_memory_start =
      repositories.control_commands->find_by_order_and_type(
          order.order_id, amr::ControlCommandType::StartPause);
  assert(latest_memory_start.has_value());
  assert(latest_memory_start->command_sequence == 4);

  auto duplicate_memory_sequence = memory_second_start;
  duplicate_memory_sequence.command_id = "control_duplicate_sequence_test";
  duplicate_memory_sequence.action_id = "duplicate_sequence_test";
  duplicate_memory_sequence.header_id = 5;
  duplicate_memory_sequence.idempotency_key = "duplicate-sequence-key";
  bool rejected_duplicate_memory_sequence = false;
  try {
    repositories.control_commands->save(duplicate_memory_sequence);
  } catch (const std::runtime_error&) {
    rejected_duplicate_memory_sequence = true;
  }
  assert(rejected_duplicate_memory_sequence);

  auto duplicate_memory_idempotency = duplicate_memory_sequence;
  duplicate_memory_idempotency.command_id =
      "control_duplicate_idempotency_test";
  duplicate_memory_idempotency.command_sequence = 5;
  duplicate_memory_idempotency.idempotency_key =
      memory_stop_pause.idempotency_key;
  bool rejected_duplicate_memory_idempotency = false;
  try {
    repositories.control_commands->save(duplicate_memory_idempotency);
  } catch (const std::runtime_error&) {
    rejected_duplicate_memory_idempotency = true;
  }
  assert(rejected_duplicate_memory_idempotency);

  auto duplicate_memory_cancel = memory_cancel_command;
  duplicate_memory_cancel.command_id = "control_duplicate_cancel_test";
  duplicate_memory_cancel.command_sequence = 5;
  duplicate_memory_cancel.action_id = "duplicate_cancel_test";
  duplicate_memory_cancel.header_id = 5;
  duplicate_memory_cancel.idempotency_key = "duplicate-cancel-key";
  bool rejected_duplicate_memory_cancel = false;
  try {
    repositories.control_commands->save(duplicate_memory_cancel);
  } catch (const std::runtime_error&) {
    rejected_duplicate_memory_cancel = true;
  }
  assert(rejected_duplicate_memory_cancel);

  memory_second_start.status = amr::ControlCommandStatus::Superseded;
  memory_second_start.failure_reason = "SUPERSEDED_BY_CANCEL";
  repositories.control_commands->save(memory_second_start);
  auto invalid_superseded_rewrite = memory_second_start;
  invalid_superseded_rewrite.status = amr::ControlCommandStatus::Finished;
  invalid_superseded_rewrite.failure_reason.clear();
  bool rejected_superseded_rewrite = false;
  try {
    repositories.control_commands->save(invalid_superseded_rewrite);
  } catch (const std::runtime_error&) {
    rejected_superseded_rewrite = true;
  }
  assert(rejected_superseded_rewrite);

  assert(amr::to_string(amr::ControlRequestScope::Order) == "ORDER");
  assert(amr::to_string(amr::ControlRequestScope::Vehicle) == "VEHICLE");
  auto scoped_repositories = amr::make_in_memory_repositories();
  auto vehicle_scoped_command = memory_start_pause;
  vehicle_scoped_command.command_id = "vehicle_scope_command_a";
  vehicle_scoped_command.order_id = "vehicle_scope_order_a";
  vehicle_scoped_command.request_scope = amr::ControlRequestScope::Vehicle;
  vehicle_scoped_command.command_sequence = 1;
  vehicle_scoped_command.action_id = "vehicle_scope_action_a";
  vehicle_scoped_command.header_id = 1;
  vehicle_scoped_command.idempotency_key = "shared-vehicle-scope-key";
  vehicle_scoped_command.request_sha256 = std::string(64, 'e');
  vehicle_scoped_command.status = amr::ControlCommandStatus::Requested;
  vehicle_scoped_command.failure_reason.clear();
  scoped_repositories.control_commands->save(vehicle_scoped_command);
  const auto vehicle_scoped_replay =
      scoped_repositories.control_commands
          ->find_by_vehicle_and_idempotency(
              vehicle.vehicle_id, vehicle_scoped_command.idempotency_key);
  assert(vehicle_scoped_replay.has_value());
  assert(vehicle_scoped_replay->command_id ==
         vehicle_scoped_command.command_id);
  assert(vehicle_scoped_replay->request_scope ==
         amr::ControlRequestScope::Vehicle);

  auto duplicate_vehicle_scoped_command = vehicle_scoped_command;
  duplicate_vehicle_scoped_command.command_id = "vehicle_scope_command_b";
  duplicate_vehicle_scoped_command.order_id = "vehicle_scope_order_b";
  duplicate_vehicle_scoped_command.action_id = "vehicle_scope_action_b";
  duplicate_vehicle_scoped_command.header_id = 2;
  bool rejected_cross_order_vehicle_key = false;
  try {
    scoped_repositories.control_commands->save(
        duplicate_vehicle_scoped_command);
  } catch (const std::runtime_error&) {
    rejected_cross_order_vehicle_key = true;
  }
  assert(rejected_cross_order_vehicle_key);

  // ORDER-scoped commands are intentionally outside the vehicle partial
  // uniqueness rule, even when their vehicle and key match.
  auto order_scoped_command = duplicate_vehicle_scoped_command;
  order_scoped_command.request_scope = amr::ControlRequestScope::Order;
  scoped_repositories.control_commands->save(order_scoped_command);
  assert(scoped_repositories.control_commands
             ->find_by_order_and_idempotency(
                 order_scoped_command.order_id,
                 order_scoped_command.idempotency_key)
             ->request_scope == amr::ControlRequestScope::Order);
  assert(scoped_repositories.control_commands
             ->find_by_vehicle_and_idempotency(
                 vehicle.vehicle_id, order_scoped_command.idempotency_key)
             ->command_id == vehicle_scoped_command.command_id);

  auto invalid_scope_rewrite = vehicle_scoped_command;
  invalid_scope_rewrite.request_scope = amr::ControlRequestScope::Order;
  bool rejected_scope_rewrite = false;
  try {
    scoped_repositories.control_commands->save(invalid_scope_rewrite);
  } catch (const std::runtime_error&) {
    rejected_scope_rewrite = true;
  }
  assert(rejected_scope_rewrite);
  auto invalid_scope_command = vehicle_scoped_command;
  invalid_scope_command.command_id = "invalid_scope_command";
  invalid_scope_command.action_id = "invalid_scope_action";
  invalid_scope_command.header_id = 3;
  invalid_scope_command.idempotency_key = "invalid-scope-key";
  invalid_scope_command.request_scope =
      static_cast<amr::ControlRequestScope>(99);
  bool rejected_unknown_request_scope = false;
  try {
    scoped_repositories.control_commands->save(invalid_scope_command);
  } catch (const std::invalid_argument&) {
    rejected_unknown_request_scope = true;
  }
  assert(rejected_unknown_request_scope);
  auto invalid_vehicle_cancel = memory_cancel_command;
  invalid_vehicle_cancel.command_id = "invalid_vehicle_scope_cancel";
  invalid_vehicle_cancel.action_id = "invalid_vehicle_scope_cancel_action";
  invalid_vehicle_cancel.header_id = 3;
  invalid_vehicle_cancel.idempotency_key = "invalid-vehicle-cancel-key";
  invalid_vehicle_cancel.request_scope = amr::ControlRequestScope::Vehicle;
  invalid_vehicle_cancel.status = amr::ControlCommandStatus::Requested;
  invalid_vehicle_cancel.failure_reason.clear();
  bool rejected_vehicle_scoped_cancel = false;
  try {
    scoped_repositories.control_commands->save(invalid_vehicle_cancel);
  } catch (const std::invalid_argument&) {
    rejected_vehicle_scoped_cancel = true;
  }
  assert(rejected_vehicle_scoped_cancel);
  auto invalid_vehicle_without_target = vehicle_scoped_command;
  invalid_vehicle_without_target.command_id =
      "invalid_vehicle_scope_without_target";
  invalid_vehicle_without_target.vehicle_id.clear();
  invalid_vehicle_without_target.action_id =
      "invalid_vehicle_scope_without_target_action";
  invalid_vehicle_without_target.header_id = 3;
  invalid_vehicle_without_target.idempotency_key =
      "invalid-vehicle-without-target-key";
  bool rejected_vehicle_scope_without_target = false;
  try {
    scoped_repositories.control_commands->save(
        invalid_vehicle_without_target);
  } catch (const std::invalid_argument&) {
    rejected_vehicle_scope_without_target = true;
  }
  assert(rejected_vehicle_scope_without_target);

  const auto source_root = std::filesystem::path(__FILE__)
                               .parent_path()
                               .parent_path()
                               .parent_path();
  const auto read_source_file = [](const std::filesystem::path& path) {
    std::ifstream stream(path);
    assert(stream.is_open());
    std::stringstream contents;
    contents << stream.rdbuf();
    return contents.str();
  };
  const auto schema_sql = read_source_file(source_root / "db/schema.sql");
  assert(schema_sql.find(
             "request_scope text NOT NULL DEFAULT 'ORDER'") !=
         std::string::npos);
  assert(schema_sql.find(
             "CHECK (request_scope IN ('ORDER', 'VEHICLE'))") !=
         std::string::npos);
  assert(schema_sql.find(
             "UNIQUE (order_id, idempotency_key)") !=
         std::string::npos);
  assert(schema_sql.find(
             "control_commands_vehicle_idempotency_uidx") !=
         std::string::npos);
  assert(schema_sql.find(
             "control_commands_request_scope_target_check") !=
         std::string::npos);
  assert(schema_sql.find(
             "ON control_commands(vehicle_id, idempotency_key)") !=
         std::string::npos);
  assert(schema_sql.find("WHERE request_scope = 'VEHICLE'") !=
         std::string::npos);
  const auto vehicle_scope_migration = read_source_file(
      source_root /
      "db/migrations/010-active-order-vehicle-control.sql");
  assert(vehicle_scope_migration.find(
             "ADD COLUMN IF NOT EXISTS request_scope text DEFAULT 'ORDER'") !=
         std::string::npos);
  assert(vehicle_scope_migration.find("SET request_scope = 'ORDER'") !=
         std::string::npos);
  assert(vehicle_scope_migration.find(
             "ALTER COLUMN request_scope SET NOT NULL") !=
         std::string::npos);
  assert(vehicle_scope_migration.find(
             "control_commands_request_scope_check") !=
         std::string::npos);
  assert(vehicle_scope_migration.find(
             "control_commands_vehicle_idempotency_uidx") !=
         std::string::npos);
  assert(vehicle_scope_migration.find(
             "DROP INDEX IF EXISTS "
             "control_commands_vehicle_idempotency_uidx") !=
         std::string::npos);
  assert(vehicle_scope_migration.find(
             "control_commands_request_scope_target_check") !=
         std::string::npos);
  assert(vehicle_scope_migration.find(
             "WHERE request_scope = 'VEHICLE'") !=
         std::string::npos);

  auto restored_repositories = amr::make_in_memory_repositories();
  auto persisted_executing_vehicle = vehicle;
  persisted_executing_vehicle.status = amr::VehicleStatus::Executing;
  persisted_executing_vehicle.current_order_id = order.order_id;
  restored_repositories.vehicles->save(persisted_executing_vehicle);
  amr::KernelEngine restored_kernel(restored_repositories);
  const auto vehicle_after_kernel_restart =
      restored_kernel.get_vehicle(persisted_executing_vehicle.vehicle_id);
  assert(vehicle_after_kernel_restart.has_value());
  assert(vehicle_after_kernel_restart->status ==
         amr::VehicleStatus::Executing);
  assert(vehicle_after_kernel_restart->current_order_id == order.order_id);

  auto sql = std::make_shared<FakeSqlExecutor>();
  auto postgres_repositories = amr::make_postgres_repositories(sql);
  postgres_repositories.orders->save(order);
  assert(sql->executed.back().name == "transport_orders.upsert");
  assert(sql->executed.back().params[0] == order.order_id);
  assert(sql->executed.back().params[6] == "ACCEPTED");
  assert(sql->executed.back().params[10] == "-1");
  assert(sql->executed.back().params.size() == 18);
  assert(sql->executed.back().params[13].empty());
  assert(sql->executed.back().params[14].empty());
  assert(sql->executed.back().params[17] == "0");
  assert(sql->executed.back().sql.find("site_map_runtime") !=
         std::string::npos);
  assert(sql->executed.back().sql.find("FROM (VALUES (1))") !=
         std::string::npos);
  auto explicitly_mapped_postgres_order = order;
  explicitly_mapped_postgres_order.site_code = "SITE_RUNTIME";
  explicitly_mapped_postgres_order.map_version = "2026.08";
  explicitly_mapped_postgres_order.source_sha256 = std::string(64, 'a');
  explicitly_mapped_postgres_order.manifest_sha256 = std::string(64, 'b');
  explicitly_mapped_postgres_order.activation_generation = 17;
  postgres_repositories.orders->save(explicitly_mapped_postgres_order);
  assert(sql->executed.back().params[13] == "SITE_RUNTIME");
  assert(sql->executed.back().params[14] == "2026.08");
  assert(sql->executed.back().params[15] == std::string(64, 'a'));
  assert(sql->executed.back().params[16] == std::string(64, 'b'));
  assert(sql->executed.back().params[17] == "17");
  assert(sql->executed.back().sql.find("THEN $18::bigint") !=
         std::string::npos);

  auto paused_sql = std::make_shared<FakeSqlExecutor>();
  paused_sql->fail_execute_name = "transport_orders.upsert";
  paused_sql->fail_execute_message =
      "ERROR: SITE_ORDER_INTAKE_PAUSED: Site has an open window";
  amr::PostgresOrderRepository paused_postgres_orders(paused_sql);
  bool translated_order_intake_pause = false;
  try {
    paused_postgres_orders.save(order);
  } catch (const amr::SiteOrderIntakePaused&) {
    translated_order_intake_pause = true;
  }
  assert(translated_order_intake_pause);

  auto partial_map_identity_order = explicitly_mapped_postgres_order;
  partial_map_identity_order.manifest_sha256.clear();
  bool rejected_partial_order_map_identity = false;
  try {
    postgres_repositories.orders->save(partial_map_identity_order);
  } catch (const std::invalid_argument&) {
    rejected_partial_order_map_identity = true;
  }
  assert(rejected_partial_order_map_identity);

  sql->one_rows["transport_orders.find_by_public_id"] = amr::SqlRow{{
      {"order_id", order.order_id},
      {"external_order_id", order.external_order_id},
      {"source_system", order.source_system},
      {"pickup_location_code", order.pickup_location_code},
      {"dropoff_location_code", order.dropoff_location_code},
      {"priority", "50"},
      {"status", "ACCEPTED"},
      {"assigned_vehicle_id", ""},
      {"current_step", ""},
      {"current_node_id", ""},
      {"current_node_sequence_id", "-1"},
      {"completed_steps", "0"},
      {"total_steps", "0"},
  }};
  const auto postgres_order =
      postgres_repositories.orders->find_by_id(order.order_id);
  assert(postgres_order.has_value());
  assert(postgres_order->order_id == order.order_id);
  assert(postgres_order->status == amr::TransportOrderStatus::Accepted);
  assert(postgres_order->current_node_sequence_id == -1);
  auto unknown_order_status_row =
      sql->one_rows["transport_orders.find_by_public_id"];
  unknown_order_status_row.columns["status"] = "UNKNOWN_ORDER_STATUS";
  sql->one_rows["transport_orders.find_by_public_id"] =
      unknown_order_status_row;
  bool rejected_unknown_order_status = false;
  try {
    (void)postgres_repositories.orders->find_by_id(order.order_id);
  } catch (const std::runtime_error&) {
    rejected_unknown_order_status = true;
  }
  assert(rejected_unknown_order_status);
  unknown_order_status_row.columns["status"] = "ACCEPTED";
  sql->one_rows["transport_orders.find_by_public_id"] =
      unknown_order_status_row;
  auto runtime_order_row =
      sql->one_rows["transport_orders.find_by_public_id"];
  runtime_order_row.columns["site_code"] = "SITE_RUNTIME";
  runtime_order_row.columns["map_version"] = "2026.08";
  runtime_order_row.columns["pickup_rmf_waypoint_name"] = "rmf_pick_alpha";
  runtime_order_row.columns["dropoff_rmf_waypoint_name"] = "rmf_drop_omega";
  runtime_order_row.columns["source_sha256"] = std::string(64, 'a');
  runtime_order_row.columns["manifest_sha256"] = std::string(64, 'b');
  runtime_order_row.columns["activation_generation"] = "17";
  sql->one_rows["transport_orders.find_by_public_id"] = runtime_order_row;
  const auto mapped_postgres_order =
      postgres_repositories.orders->find_by_id(order.order_id);
  assert(mapped_postgres_order.has_value());
  assert(mapped_postgres_order->pickup_rmf_waypoint_name == "rmf_pick_alpha");
  assert(mapped_postgres_order->manifest_sha256 == std::string(64, 'b'));
  assert(mapped_postgres_order->activation_generation == 17);
  sql->one_rows["transport_orders.find_by_public_id"] = amr::SqlRow{{
      {"order_id", order.order_id},
      {"external_order_id", order.external_order_id},
      {"source_system", order.source_system},
      {"pickup_location_code", order.pickup_location_code},
      {"dropoff_location_code", order.dropoff_location_code},
      {"priority", "50"},
      {"status", "ACCEPTED"},
      {"assigned_vehicle_id", ""},
      {"current_step", ""},
      {"current_node_id", ""},
      {"current_node_sequence_id", "-1"},
      {"completed_steps", "0"},
      {"total_steps", "0"},
  }};
  sql->one_rows["transport_orders.find_by_public_id_for_update"] =
      sql->one_rows["transport_orders.find_by_public_id"];
  const auto locked_postgres_order =
      postgres_repositories.orders->find_by_id_for_update(order.order_id);
  assert(locked_postgres_order.has_value());
  assert(sql->query_one_calls.back().name ==
         "transport_orders.find_by_public_id_for_update");
  assert(sql->query_one_calls.back().sql.find("FOR UPDATE OF o") !=
         std::string::npos);

  postgres_repositories.vehicles->save(vehicle);
  assert(sql->executed.back().name == "vehicles.upsert");
  assert(sql->executed.back().params[0] == vehicle.vehicle_id);
  assert(sql->executed.back().params[7] == "ONLINE");

  const amr::SqlRow vehicle_row{{
      {"vehicle_id", vehicle.vehicle_id},
      {"fleet_id", vehicle.fleet_id},
      {"code", vehicle.code},
      {"manufacturer", vehicle.manufacturer},
      {"serial_number", vehicle.serial_number},
      {"model", vehicle.model},
      {"status", "IDLE"},
      {"connection_status", "ONLINE"},
      {"battery_level", "90"},
      {"floor_code", "F1"},
      {"x", "0"},
      {"y", "0"},
      {"yaw", "0"},
      {"loaded", "false"},
      {"current_order_id", ""},
  }};
  sql->one_rows["vehicles.find_by_public_id"] = vehicle_row;
  sql->one_rows["vehicles.find_by_vda_identity"] = vehicle_row;
  const auto postgres_vehicle =
      postgres_repositories.vehicles->find_by_id(vehicle.vehicle_id);
  assert(postgres_vehicle.has_value());
  assert(postgres_vehicle->vehicle_id == vehicle.vehicle_id);
  assert(postgres_vehicle->connection_status == amr::ConnectionStatus::Online);
  auto unknown_vehicle_status_row = vehicle_row;
  unknown_vehicle_status_row.columns["status"] = "UNKNOWN_VEHICLE_STATUS";
  sql->one_rows["vehicles.find_by_public_id"] = unknown_vehicle_status_row;
  bool rejected_unknown_vehicle_status = false;
  try {
    (void)postgres_repositories.vehicles->find_by_id(vehicle.vehicle_id);
  } catch (const std::runtime_error&) {
    rejected_unknown_vehicle_status = true;
  }
  assert(rejected_unknown_vehicle_status);
  auto unknown_connection_status_row = vehicle_row;
  unknown_connection_status_row.columns["connection_status"] =
      "UNKNOWN_CONNECTION_STATUS";
  sql->one_rows["vehicles.find_by_public_id"] =
      unknown_connection_status_row;
  bool rejected_unknown_connection_status = false;
  try {
    (void)postgres_repositories.vehicles->find_by_id(vehicle.vehicle_id);
  } catch (const std::runtime_error&) {
    rejected_unknown_connection_status = true;
  }
  assert(rejected_unknown_connection_status);
  sql->one_rows["vehicles.find_by_public_id"] = vehicle_row;
  sql->one_rows["vehicles.find_by_public_id_for_update"] = vehicle_row;
  const auto locked_postgres_vehicle =
      postgres_repositories.vehicles->find_by_id_for_update(vehicle.vehicle_id);
  assert(locked_postgres_vehicle.has_value());
  assert(sql->query_one_calls.back().name ==
         "vehicles.find_by_public_id_for_update");
  assert(sql->query_one_calls.back().sql.find("FOR UPDATE OF v") !=
         std::string::npos);
  assert(postgres_repositories.vehicles
             ->find_by_vda_identity(vehicle.manufacturer, vehicle.serial_number)
             .has_value());

  auto postgres_cancel_command = memory_cancel_command;
  postgres_cancel_command.command_id = "control_cancel_postgres_test";
  postgres_cancel_command.action_id = "cancel_postgres_test";
  postgres_cancel_command.status = amr::ControlCommandStatus::Requested;
  postgres_cancel_command.failure_reason.clear();
  sql->one_rows["control_commands.next_header_id_for_vehicle"] =
      amr::SqlRow{{{"next_header_id", "2"}}};
  assert(postgres_repositories.control_commands->next_header_id_for_vehicle(
             vehicle.vehicle_id) == 2);
  const auto& next_control_header_call = sql->query_one_calls.back();
  assert(next_control_header_call.params ==
         std::vector<std::string>{vehicle.vehicle_id});
  assert(next_control_header_call.sql.find("MAX(control_row.header_id)") !=
         std::string::npos);
  sql->one_rows["control_commands.next_sequence_for_order"] =
      amr::SqlRow{{{"next_command_sequence", "2"}}};
  assert(postgres_repositories.control_commands->next_sequence_for_order(
             order.order_id) == 2);
  const auto& next_control_sequence_call = sql->query_one_calls.back();
  assert(next_control_sequence_call.params ==
         std::vector<std::string>{order.order_id});
  assert(next_control_sequence_call.sql.find(
             "MAX(control_row.command_sequence)") != std::string::npos);
  sql->one_rows["control_commands.save"] =
      amr::SqlRow{{{"command_id", postgres_cancel_command.command_id}}};
  postgres_repositories.control_commands->save(postgres_cancel_command);
  const auto& save_control_call = sql->query_one_calls.back();
  assert(save_control_call.name == "control_commands.save");
  assert(save_control_call.params[0] == postgres_cancel_command.command_id);
  assert(save_control_call.params[3] == "ORDER");
  assert(save_control_call.params[5] == "1");
  assert(save_control_call.params[10] ==
         postgres_cancel_command.idempotency_key);
  assert(save_control_call.params[11] ==
         postgres_cancel_command.request_sha256);
  assert(save_control_call.params[16] == "REQUESTED");
  assert(save_control_call.sql.find(
             "control_commands.status = 'REQUESTED'") !=
         std::string::npos);
  assert(save_control_call.sql.find(
             "control_commands.status = 'FAILED'") ==
         std::string::npos);
  assert(save_control_call.sql.find("ON CONFLICT (public_id)") !=
         std::string::npos);
  assert(save_control_call.sql.find(
             "control_commands.command_sequence = "
             "EXCLUDED.command_sequence") != std::string::npos);
  assert(save_control_call.sql.find(
             "control_commands.request_sha256 = EXCLUDED.request_sha256") !=
         std::string::npos);
  assert(save_control_call.sql.find(
             "control_commands.request_scope = EXCLUDED.request_scope") !=
         std::string::npos);
  const auto postgres_queries_before_invalid_scope =
      sql->query_one_calls.size();
  auto invalid_postgres_vehicle_cancel = postgres_cancel_command;
  invalid_postgres_vehicle_cancel.command_id =
      "invalid_postgres_vehicle_cancel";
  invalid_postgres_vehicle_cancel.request_scope =
      amr::ControlRequestScope::Vehicle;
  bool rejected_postgres_vehicle_cancel = false;
  try {
    postgres_repositories.control_commands->save(
        invalid_postgres_vehicle_cancel);
  } catch (const std::invalid_argument&) {
    rejected_postgres_vehicle_cancel = true;
  }
  assert(rejected_postgres_vehicle_cancel);
  auto invalid_postgres_vehicle_without_target = memory_start_pause;
  invalid_postgres_vehicle_without_target.command_id =
      "invalid_postgres_vehicle_without_target";
  invalid_postgres_vehicle_without_target.vehicle_id.clear();
  invalid_postgres_vehicle_without_target.request_scope =
      amr::ControlRequestScope::Vehicle;
  bool rejected_postgres_vehicle_without_target = false;
  try {
    postgres_repositories.control_commands->save(
        invalid_postgres_vehicle_without_target);
  } catch (const std::invalid_argument&) {
    rejected_postgres_vehicle_without_target = true;
  }
  assert(rejected_postgres_vehicle_without_target);
  assert(sql->query_one_calls.size() ==
         postgres_queries_before_invalid_scope);
  const amr::SqlRow postgres_control_row{{
      {"command_id", postgres_cancel_command.command_id},
      {"order_id", postgres_cancel_command.order_id},
      {"vehicle_id", postgres_cancel_command.vehicle_id},
      {"request_scope", "ORDER"},
      {"command_type", "CANCEL_ORDER"},
      {"command_sequence",
       std::to_string(postgres_cancel_command.command_sequence)},
      {"action_id", postgres_cancel_command.action_id},
      {"header_id", "1"},
      {"vda_order_id", postgres_cancel_command.vda_order_id},
      {"vda_order_update_id",
       std::to_string(postgres_cancel_command.vda_order_update_id)},
      {"idempotency_key", postgres_cancel_command.idempotency_key},
      {"request_sha256", postgres_cancel_command.request_sha256},
      {"reason", ""},
      {"restore_order_status", ""},
      {"restore_current_step", ""},
      {"restore_vehicle_status", ""},
      {"status", "REQUESTED"},
      {"failure_reason", ""},
  }};
  sql->one_rows["control_commands.find_by_order_and_type"] =
      postgres_control_row;
  const auto restored_postgres_control =
      postgres_repositories.control_commands->find_by_order_and_type(
          order.order_id, amr::ControlCommandType::CancelOrder);
  assert(restored_postgres_control.has_value());
  assert(restored_postgres_control->action_id ==
         postgres_cancel_command.action_id);
  assert(sql->query_one_calls.back().sql.find(
             "ORDER BY control_row.command_sequence DESC") !=
         std::string::npos);

  sql->one_rows["control_commands.find_latest_by_order"] =
      postgres_control_row;
  const auto latest_postgres_control =
      postgres_repositories.control_commands->find_latest_by_order(
          order.order_id);
  assert(latest_postgres_control.has_value());
  assert(latest_postgres_control->command_sequence == 1);
  assert(sql->query_one_calls.back().sql.find(
             "ORDER BY control_row.command_sequence DESC") !=
         std::string::npos);

  sql->one_rows["control_commands.find_by_order_and_idempotency"] =
      postgres_control_row;
  const auto idempotent_postgres_control =
      postgres_repositories.control_commands->find_by_order_and_idempotency(
          order.order_id, postgres_cancel_command.idempotency_key);
  assert(idempotent_postgres_control.has_value());
  assert(idempotent_postgres_control->request_sha256 ==
         postgres_cancel_command.request_sha256);
  assert(sql->query_one_calls.back().params ==
         (std::vector<std::string>{order.order_id,
                                   postgres_cancel_command.idempotency_key}));

  auto postgres_vehicle_control_row = postgres_control_row;
  postgres_vehicle_control_row.columns["request_scope"] = "VEHICLE";
  sql->one_rows["control_commands.find_by_vehicle_and_idempotency"] =
      postgres_vehicle_control_row;
  const auto idempotent_postgres_vehicle_control =
      postgres_repositories.control_commands
          ->find_by_vehicle_and_idempotency(
              vehicle.vehicle_id, postgres_cancel_command.idempotency_key);
  assert(idempotent_postgres_vehicle_control.has_value());
  assert(idempotent_postgres_vehicle_control->request_scope ==
         amr::ControlRequestScope::Vehicle);
  const auto& vehicle_idempotency_call = sql->query_one_calls.back();
  assert(vehicle_idempotency_call.params ==
         (std::vector<std::string>{vehicle.vehicle_id,
                                   postgres_cancel_command.idempotency_key}));
  assert(vehicle_idempotency_call.sql.find(
             "control_row.request_scope = 'VEHICLE'") !=
         std::string::npos);

  sql->one_rows["control_commands.find_by_id"] = postgres_control_row;
  const auto postgres_control_by_id =
      postgres_repositories.control_commands->find_by_id(
          postgres_cancel_command.command_id);
  assert(postgres_control_by_id.has_value());
  assert(postgres_control_by_id->idempotency_key ==
         postgres_cancel_command.idempotency_key);

  auto unknown_control_type_row = postgres_control_row;
  unknown_control_type_row.columns["command_type"] = "UNKNOWN_CONTROL";
  sql->one_rows["control_commands.find_by_id"] = unknown_control_type_row;
  bool rejected_unknown_control_type = false;
  try {
    (void)postgres_repositories.control_commands->find_by_id(
        postgres_cancel_command.command_id);
  } catch (const std::runtime_error&) {
    rejected_unknown_control_type = true;
  }
  assert(rejected_unknown_control_type);
  auto unknown_control_scope_row = postgres_control_row;
  unknown_control_scope_row.columns["request_scope"] =
      "UNKNOWN_REQUEST_SCOPE";
  sql->one_rows["control_commands.find_by_id"] =
      unknown_control_scope_row;
  bool rejected_unknown_control_scope = false;
  try {
    (void)postgres_repositories.control_commands->find_by_id(
        postgres_cancel_command.command_id);
  } catch (const std::runtime_error&) {
    rejected_unknown_control_scope = true;
  }
  assert(rejected_unknown_control_scope);
  auto unknown_control_status_row = postgres_control_row;
  unknown_control_status_row.columns["status"] = "UNKNOWN_CONTROL_STATUS";
  sql->one_rows["control_commands.find_by_id"] = unknown_control_status_row;
  bool rejected_unknown_control_status = false;
  try {
    (void)postgres_repositories.control_commands->find_by_id(
        postgres_cancel_command.command_id);
  } catch (const std::runtime_error&) {
    rejected_unknown_control_status = true;
  }
  assert(rejected_unknown_control_status);
  sql->one_rows["control_commands.find_by_id"] = postgres_control_row;

  auto postgres_outbox_message = outbox_message;
  postgres_outbox_message.message_id =
      "00000000-0000-4000-8000-000000000001";
  postgres_outbox_message.enqueue_sequence = 17;
  sql->one_rows["vda5050_outbox.enqueue_order"] =
      make_outbox_sql_row(postgres_outbox_message, "PENDING");
  const auto persisted_postgres_outbox =
      postgres_repositories.outbox->enqueue_order(outbox_message);
  assert(persisted_postgres_outbox.message_id ==
         postgres_outbox_message.message_id);
  const auto& enqueue_outbox_call = sql->query_one_calls.back();
  assert(enqueue_outbox_call.name == "vda5050_outbox.enqueue_order");
  assert(enqueue_outbox_call.params[0] == outbox_message.deduplication_key);
  assert(enqueue_outbox_call.params[1] == outbox_message.order_id);
  assert(enqueue_outbox_call.params[2] == outbox_message.vehicle_id);
  assert(enqueue_outbox_call.sql.find(
             "ON CONFLICT (deduplication_key)") != std::string::npos);
  assert(enqueue_outbox_call.sql.find(
             "vda5050_outbox.control_command_id IS NOT DISTINCT FROM") !=
         std::string::npos);
  assert(enqueue_outbox_call.sql.find(
             "vda5050_outbox.payload = EXCLUDED.payload") !=
         std::string::npos);
  const auto idempotent_postgres_outbox =
      postgres_repositories.outbox->enqueue_order(outbox_message);
  assert(idempotent_postgres_outbox.message_id ==
         persisted_postgres_outbox.message_id);

  sql->one_rows.erase("vda5050_outbox.enqueue_order");
  auto conflicting_postgres_outbox = outbox_message;
  conflicting_postgres_outbox.payload += " conflicting";
  bool postgres_outbox_conflict = false;
  try {
    postgres_repositories.outbox->enqueue_order(
        conflicting_postgres_outbox);
  } catch (const std::runtime_error&) {
    postgres_outbox_conflict = true;
  }
  assert(postgres_outbox_conflict);

  sql->one_rows["vda5050_outbox.find_by_deduplication_key"] =
      make_outbox_sql_row(postgres_outbox_message, "PENDING");
  const auto found_postgres_outbox =
      postgres_repositories.outbox->find_by_deduplication_key(
          outbox_message.deduplication_key);
  assert(found_postgres_outbox.has_value());
  assert(found_postgres_outbox->message_id ==
         postgres_outbox_message.message_id);
  assert(sql->query_one_calls.back().name ==
         "vda5050_outbox.find_by_deduplication_key");
  assert(sql->query_one_calls.back().params ==
         std::vector<std::string>{outbox_message.deduplication_key});

  auto postgres_control_outbox = postgres_outbox_message;
  postgres_control_outbox.message_id =
      "00000000-0000-4000-8000-000000000010";
  postgres_control_outbox.route_segment_id.clear();
  postgres_control_outbox.control_command_id =
      postgres_cancel_command.command_id;
  postgres_control_outbox.message_type = "INSTANT_ACTION";
  sql->one_rows["vda5050_outbox.find_by_control_command_id"] =
      make_outbox_sql_row(postgres_control_outbox, "PENDING");
  const auto found_postgres_control_outbox =
      postgres_repositories.outbox->find_by_control_command_id(
          postgres_cancel_command.command_id);
  assert(found_postgres_control_outbox.has_value());
  assert(found_postgres_control_outbox->control_command_id ==
         postgres_cancel_command.command_id);
  assert(sql->query_one_calls.back().name ==
         "vda5050_outbox.find_by_control_command_id");
  assert(sql->query_one_calls.back().params ==
         std::vector<std::string>{postgres_cancel_command.command_id});
  assert(sql->query_one_calls.back().sql.find(
             "control_row.public_id = $1") != std::string::npos);

  sql->one_rows["vda5050_outbox.find_latest_published_order_for_order"] =
      make_outbox_sql_row(postgres_outbox_message, "PUBLISHED");
  const auto latest_postgres_published =
      postgres_repositories.outbox->find_latest_published_order_for_order(
          order.order_id);
  assert(latest_postgres_published.has_value());
  assert(latest_postgres_published->message_id ==
         postgres_outbox_message.message_id);
  const auto& latest_published_call = sql->query_one_calls.back();
  assert(latest_published_call.sql.find("message_type = 'ORDER'") !=
         std::string::npos);
  assert(latest_published_call.sql.find(
             "ORDER BY outbox.enqueue_sequence DESC") !=
         std::string::npos);

  sql->one_rows["vda5050_outbox.next_order_update_id"] =
      amr::SqlRow{{{"next_order_update_id", "2"}}};
  assert(postgres_repositories.outbox->next_order_update_id(
             outbox_message.vda_order_id) == 2);
  const auto& next_update_call = sql->query_one_calls.back();
  assert(next_update_call.params ==
         std::vector<std::string>{outbox_message.vda_order_id});
  assert(next_update_call.sql.find("MAX(version.vda_order_update_id)") !=
         std::string::npos);
  assert(next_update_call.sql.find("FROM route_segments") !=
         std::string::npos);

  sql->one_rows["vda5050_outbox.supersede_unpublished_for_order"] =
      amr::SqlRow{{{"allowed", "true"}}};
  assert(postgres_repositories.outbox->supersede_unpublished_for_order(
      outbox_message.order_id));
  const auto& supersede_call = sql->query_one_calls.back();
  assert(supersede_call.params ==
         std::vector<std::string>{outbox_message.order_id});
  assert(supersede_call.sql.find("FOR UPDATE OF outbox") !=
         std::string::npos);
  assert(supersede_call.sql.find("status = 'IN_FLIGHT'") !=
         std::string::npos);
  assert(supersede_call.sql.find("attempt_count > 0") !=
         std::string::npos);
  assert(supersede_call.sql.find("attempt_count = 0") !=
         std::string::npos);
  assert(supersede_call.sql.find("last_error IS NOT NULL") !=
         std::string::npos);
  assert(supersede_call.sql.find("last_error IS NULL") !=
         std::string::npos);
  assert(supersede_call.sql.find("message_type = 'ORDER'") !=
         std::string::npos);
  assert(supersede_call.sql.find("status = 'SUPERSEDED'") !=
         std::string::npos);

  sql->one_rows[
      "vda5050_outbox.supersede_unattempted_control_delivery"] =
      amr::SqlRow{{{"superseded", "true"}}};
  assert(postgres_repositories.outbox
             ->supersede_unattempted_control_delivery(
                 postgres_cancel_command.command_id));
  const auto& supersede_control_call = sql->query_one_calls.back();
  assert(supersede_control_call.name ==
         "vda5050_outbox.supersede_unattempted_control_delivery");
  assert(supersede_control_call.params ==
         std::vector<std::string>{postgres_cancel_command.command_id});
  assert(supersede_control_call.sql.find(
             "message_type = 'INSTANT_ACTION'") != std::string::npos);
  assert(supersede_control_call.sql.find(
             "status IN ('PENDING', 'FAILED')") != std::string::npos);
  assert(supersede_control_call.sql.find("attempt_count = 0") !=
         std::string::npos);
  assert(supersede_control_call.sql.find(
             "last_error IS NULL OR outbox_row.last_error = ''") !=
         std::string::npos);
  assert(supersede_control_call.sql.find("status = 'SUPERSEDED'") !=
         std::string::npos);
  assert(supersede_control_call.sql.find("claim_token = NULL") !=
         std::string::npos);
  assert(supersede_control_call.sql.find("claimed_by = NULL") !=
         std::string::npos);
  assert(supersede_control_call.sql.find("lease_expires_at = NULL") !=
         std::string::npos);
  assert(supersede_control_call.sql.find("'IN_FLIGHT'") ==
         std::string::npos);
  assert(supersede_control_call.sql.find("'PUBLISHED'") ==
         std::string::npos);
  sql->one_rows[
      "vda5050_outbox.supersede_unattempted_control_delivery"] =
      amr::SqlRow{{{"superseded", "false"}}};
  assert(!postgres_repositories.outbox
              ->supersede_unattempted_control_delivery(
                  postgres_cancel_command.command_id));

  auto claimed_postgres_outbox = postgres_outbox_message;
  claimed_postgres_outbox.status = amr::Vda5050OutboxStatus::InFlight;
  claimed_postgres_outbox.attempt_count = 1;
  const std::string postgres_worker = "postgres-worker-a";
  const std::string postgres_claim_token =
      "00000000-0000-4000-8000-000000000002";
  sql->one_rows["vda5050_outbox.claim_next"] = make_outbox_sql_row(
      claimed_postgres_outbox, "IN_FLIGHT", postgres_worker,
      postgres_claim_token);
  const auto postgres_claim =
      postgres_repositories.outbox->claim_next(postgres_worker, 45);
  assert(postgres_claim.has_value());
  assert(postgres_claim->claimed_by == postgres_worker);
  assert(postgres_claim->claim_token == postgres_claim_token);
  const auto& claim_outbox_call = sql->query_one_calls.back();
  assert(claim_outbox_call.name == "vda5050_outbox.claim_next");
  assert(claim_outbox_call.params ==
         (std::vector<std::string>{postgres_worker, "45"}));
  assert(claim_outbox_call.sql.find("FOR UPDATE SKIP LOCKED") !=
         std::string::npos);
  assert(claim_outbox_call.sql.find("NOT EXISTS") != std::string::npos);
  assert(claim_outbox_call.sql.find(
             "earlier.vehicle_id = candidate.vehicle_id") !=
         std::string::npos);
  assert(claim_outbox_call.sql.find(
             "earlier.enqueue_sequence < candidate.enqueue_sequence") !=
         std::string::npos);
  assert(claim_outbox_call.sql.find(
             "earlier.status NOT IN ('PUBLISHED', 'SUPERSEDED')") !=
         std::string::npos);

  auto published_postgres_outbox = claimed_postgres_outbox;
  published_postgres_outbox.status = amr::Vda5050OutboxStatus::Published;
  published_postgres_outbox.attempt_count = 1;
  sql->one_rows["vda5050_outbox.mark_published"] =
      make_outbox_sql_row(published_postgres_outbox, "PUBLISHED");
  const auto postgres_published =
      postgres_repositories.outbox->mark_published(
          postgres_outbox_message.message_id, postgres_worker,
          postgres_claim_token);
  assert(postgres_published.has_value());
  assert(postgres_published->status ==
         amr::Vda5050OutboxStatus::Published);
  const auto& mark_published_call = sql->query_one_calls.back();
  assert(mark_published_call.name == "vda5050_outbox.mark_published");
  assert(mark_published_call.params ==
         (std::vector<std::string>{postgres_outbox_message.message_id,
                                   postgres_worker,
                                   postgres_claim_token}));
  assert(mark_published_call.sql.find(
             "outbox_row.status = 'IN_FLIGHT'") != std::string::npos);
  assert(mark_published_call.sql.find("outbox_row.claimed_by = $2") !=
         std::string::npos);
  assert(mark_published_call.sql.find("outbox_row.claim_token = $3::uuid") !=
         std::string::npos);

  auto settled_postgres_outbox = claimed_postgres_outbox;
  settled_postgres_outbox.message_type = "INSTANT_ACTION";
  settled_postgres_outbox.route_segment_id.clear();
  settled_postgres_outbox.control_command_id =
      postgres_cancel_command.command_id;
  settled_postgres_outbox.status = amr::Vda5050OutboxStatus::Superseded;
  sql->one_rows["vda5050_outbox.settle_control_delivery"] =
      make_outbox_sql_row(settled_postgres_outbox, "SUPERSEDED");
  const auto postgres_settled =
      postgres_repositories.outbox->settle_control_delivery(
          postgres_cancel_command.command_id);
  assert(postgres_settled.has_value());
  assert(postgres_settled->status ==
         amr::Vda5050OutboxStatus::Superseded);
  const auto& settle_control_call = sql->query_one_calls.back();
  assert(settle_control_call.name ==
         "vda5050_outbox.settle_control_delivery");
  assert(settle_control_call.params ==
         std::vector<std::string>{postgres_cancel_command.command_id});
  assert(settle_control_call.sql.find(
             "WHEN outbox_row.status = 'PUBLISHED' THEN 'PUBLISHED'") !=
         std::string::npos);
  assert(settle_control_call.sql.find("ELSE 'SUPERSEDED'") !=
         std::string::npos);
  assert(settle_control_call.sql.find(
             "outbox_row.message_type = 'INSTANT_ACTION'") !=
         std::string::npos);
  assert(settle_control_call.sql.find("control_row.public_id = $1") !=
         std::string::npos);

  const auto statements_before_steps = sql->executed.size();
  postgres_repositories.dispatches->save_task_steps(order.order_id,
                                                    dispatch.task_steps);
  assert(sql->executed[statements_before_steps].name ==
         "task_steps.delete_by_order_public_id");
  assert(sql->executed[statements_before_steps + 1].name ==
         "task_steps.insert");
  assert(sql->executed[statements_before_steps + 1].params[1] ==
         order.order_id);

  sql->many_rows["task_steps.find_by_order_public_id"] = {
      amr::SqlRow{{
          {"step_id", "step_pg_1"},
          {"order_id", order.order_id},
          {"sequence", "1"},
          {"type", "MOVE"},
          {"status", "PENDING"},
          {"target_location_code", order.pickup_location_code},
          {"action_name", "MOVE_TO_PICKUP"},
      }},
  };
  const auto postgres_steps =
      postgres_repositories.dispatches->find_task_steps(order.order_id);
  assert(postgres_steps.size() == 1);
  assert(postgres_steps.front().step_id == "step_pg_1");

  const auto transaction_start = sql->executed.size();
  postgres_repositories.transactions->run_in_transaction([&] {
    sql->execute({"transaction.test.write", "SELECT 1", {}});
  });
  assert(sql->executed[transaction_start].name == "transaction.begin");
  assert(sql->executed[transaction_start + 1].name ==
         "transaction.test.write");
  assert(sql->executed[transaction_start + 2].name == "transaction.commit");

  const auto rollback_start = sql->executed.size();
  bool transaction_failed = false;
  try {
    postgres_repositories.transactions->run_in_transaction([&] {
      sql->execute({"transaction.test.before_failure", "SELECT 1", {}});
      throw std::runtime_error("injected repository failure");
    });
  } catch (const std::runtime_error&) {
    transaction_failed = true;
  }
  assert(transaction_failed);
  assert(sql->executed[rollback_start].name == "transaction.begin");
  assert(sql->executed[rollback_start + 1].name ==
         "transaction.test.before_failure");
  assert(sql->executed[rollback_start + 2].name == "transaction.rollback");

  postgres_repositories.dispatches->save_rmf_submission_receipt(
      order.order_id, memory_receipt);
  assert(sql->executed.back().name ==
         "order_events.insert_rmf_submission_result");
  sql->one_rows["order_events.find_latest_rmf_submission_result"] =
      amr::SqlRow{{
          {"phase", "APPLIED"},
          {"submission_json",
           amr::rmf_task_submission_to_json(rmf_submission)},
          {"reason_code", ""},
          {"reason_message", ""},
      }};
  const auto postgres_receipt =
      postgres_repositories.dispatches->find_rmf_submission_receipt(
          order.order_id);
  assert(postgres_receipt.has_value());
  assert(postgres_receipt->phase == amr::RmfSubmissionReceiptPhase::Applied);
  assert(postgres_receipt->submission.task_id == rmf_submission.task_id);
  sql->one_rows["order_events.find_latest_rmf_submission_result"]
      .columns["phase"] = "CORRUPT";
  bool rejected_corrupt_receipt = false;
  try {
    postgres_repositories.dispatches->find_rmf_submission_receipt(
        order.order_id);
  } catch (const std::runtime_error&) {
    rejected_corrupt_receipt = true;
  }
  assert(rejected_corrupt_receipt);

  const amr::RmfNavigationIntentReceipt postgres_intent_receipt{
      first_intent, 7};
  postgres_repositories.dispatches->save_rmf_navigation_intent_receipt(
      order.order_id, postgres_intent_receipt);
  assert(sql->executed.back().name ==
         "order_events.insert_rmf_navigation_intent");
  assert(sql->executed.back().params[1].find(
             "\"intentId\":\"" + first_intent.intent_id + "\"") !=
         std::string::npos);
  const amr::SqlRow postgres_intent_row{{
      {"intent_json", amr::rmf_navigation_intent_to_json(first_intent)},
      {"vda_order_update_id", "7"},
  }};
  sql->one_rows["order_events.find_rmf_navigation_intent"] =
      postgres_intent_row;
  sql->one_rows["order_events.find_latest_rmf_navigation_intent"] =
      postgres_intent_row;
  const auto restored_postgres_intent =
      postgres_repositories.dispatches->find_rmf_navigation_intent_receipt(
          order.order_id, first_intent.intent_id);
  assert(restored_postgres_intent.has_value());
  assert(restored_postgres_intent->intent.intent_id == first_intent.intent_id);
  assert(restored_postgres_intent->vda_order_update_id == 7);
  const auto latest_postgres_intent =
      postgres_repositories.dispatches
          ->find_latest_rmf_navigation_intent_receipt(order.order_id);
  assert(latest_postgres_intent.has_value());
  assert(latest_postgres_intent->intent.navigation_sequence == 1);

  const auto statements_before_dispatch = sql->executed.size();
  postgres_repositories.dispatches->save_dispatch_result(dispatch);
  assert(sql->executed[statements_before_dispatch].name ==
         "route_segments.upsert_current");
  assert(sql->executed[statements_before_dispatch].params[0] ==
         dispatch.route_segment.segment_id);
  assert(sql->executed[statements_before_dispatch].params[9].find(
             "\"version\":\"3.0.0\"") != std::string::npos);
  assert(sql->executed[statements_before_dispatch].params.size() == 12);
  assert(sql->executed[statements_before_dispatch].params[10].empty());
  assert(sql->executed[statements_before_dispatch].params[11] == "0");
  assert(sql->executed[statements_before_dispatch].sql.find(
             "map_activation_generation") != std::string::npos);
  assert(sql->executed[statements_before_dispatch].sql.find(
             "WITH pinned_order AS") != std::string::npos);
  assert(sql->executed[statements_before_dispatch].sql.find(
             "map.manifest_sha256::text = $11") != std::string::npos);
  assert(sql->executed[statements_before_dispatch].sql.find(
             "map_manifest_sha256 = EXCLUDED.map_manifest_sha256") !=
         std::string::npos);
  bool saw_runtime_node_binding_fence = false;
  bool saw_runtime_edge_binding_fence = false;
  for (std::size_t index = statements_before_dispatch;
       index < sql->executed.size(); ++index) {
    const auto& statement = sql->executed[index];
    if (statement.name == "route_nodes.insert") {
      saw_runtime_node_binding_fence =
          statement.params.size() == 7 &&
          statement.sql.find("location.waypoint_id = waypoint.id") !=
              std::string::npos &&
          statement.sql.find("location.code = $7") != std::string::npos;
    }
    if (statement.name == "route_edges.insert") {
      saw_runtime_edge_binding_fence =
          statement.params.size() == 7 &&
          statement.sql.find("start_waypoint.vda_node_id = $6") !=
              std::string::npos &&
          statement.sql.find("end_waypoint.vda_node_id = $7") !=
              std::string::npos &&
          statement.sql.find("lane.speed_limit - $5::numeric") !=
              std::string::npos;
    }
  }
  assert(saw_runtime_node_binding_fence);
  assert(saw_runtime_edge_binding_fence);
  auto mismatched_dispatch_identity = dispatch;
  mismatched_dispatch_identity.route_segment.site_code = "SITE_RUNTIME";
  mismatched_dispatch_identity.route_segment.map_version = "2026.08";
  mismatched_dispatch_identity.route_segment.source_sha256 =
      std::string(64, 'a');
  mismatched_dispatch_identity.route_segment.manifest_sha256 =
      std::string(64, 'b');
  mismatched_dispatch_identity.route_segment.activation_generation = 17;
  bool rejected_mismatched_dispatch_identity = false;
  try {
    postgres_repositories.dispatches->save_dispatch_result(
        mismatched_dispatch_identity);
  } catch (const std::invalid_argument&) {
    rejected_mismatched_dispatch_identity = true;
  }
  assert(rejected_mismatched_dispatch_identity);
  auto postgres_rmf_mapping = dispatch;
  postgres_rmf_mapping.rmf_task_id = "compose.dispatch-postgres";
  postgres_rmf_mapping.rmf_plan_id = "rmf_plan_postgres";
  const auto statements_before_rmf_mapping = sql->executed.size();
  postgres_repositories.dispatches->save_dispatch_result(
      postgres_rmf_mapping);
  assert(sql->executed[statements_before_rmf_mapping].params[3] ==
         "compose.dispatch-postgres");
  assert(sql->executed[statements_before_rmf_mapping].params[4] ==
         "rmf_plan_postgres");

  sql->one_rows["route_segments.find_current_by_order_public_id"] = amr::SqlRow{{
      {"order_id", dispatch.order.order_id},
      {"external_order_id", dispatch.order.external_order_id},
      {"source_system", dispatch.order.source_system},
      {"pickup_location_code", dispatch.order.pickup_location_code},
      {"dropoff_location_code", dispatch.order.dropoff_location_code},
      {"priority", "50"},
      {"status", "ASSIGNED"},
      {"assigned_vehicle_id", dispatch.vehicle.vehicle_id},
      {"current_step", dispatch.order.current_step},
      {"current_node_id", dispatch.order.current_node_id},
      {"current_node_sequence_id",
       std::to_string(dispatch.order.current_node_sequence_id)},
      {"completed_steps", "0"},
      {"total_steps", "4"},
      {"segment_id", dispatch.route_segment.segment_id},
      {"rmf_task_id", ""},
      {"rmf_plan_id", ""},
      {"vda_order_id", dispatch.route_segment.vda_order_id},
      {"vda_order_update_id", "1"},
      {"rmf_route_complete", "false"},
      {"publish_topic", dispatch.publish_topic},
      {"vda_order_json", dispatch.vda_order_json},
  }};
  sql->many_rows["route_nodes.find_by_segment_public_id"] = {
      amr::SqlRow{{
          {"node_id", "N-PARK-01"},
          {"sequence_id", "0"},
          {"x", "0"},
          {"y", "0"},
          {"theta", "0"},
          {"released", "true"},
      }},
  };
  sql->many_rows["route_edges.find_by_segment_public_id"] = {
      amr::SqlRow{{
          {"edge_id", "E-PARK-01-PICK-01"},
          {"sequence_id", "1"},
          {"start_node_id", "N-PARK-01"},
          {"end_node_id", "N-PICK-01"},
          {"released", "true"},
          {"max_speed", "1.2"},
      }},
  };
  const auto postgres_dispatch =
      postgres_repositories.dispatches->find_dispatch_result(order.order_id);
  assert(postgres_dispatch.has_value());
  assert(postgres_dispatch->route_segment.segment_id ==
         dispatch.route_segment.segment_id);
  assert(postgres_dispatch->rmf_task_id.empty());
  assert(postgres_dispatch->rmf_plan_id.empty());
  assert(!postgres_dispatch->route_segment.completes_order);
  assert(postgres_dispatch->order.current_node_sequence_id ==
         dispatch.order.current_node_sequence_id);
  assert(postgres_dispatch->route_segment.nodes.size() == 1);
  assert(postgres_dispatch->route_segment.edges.size() == 1);

  // VDA state application must lock the authoritative order and vehicle and
  // keep every order/dispatch/vehicle/step mutation inside one PostgreSQL
  // transaction. A repository failure after the first write must roll back.
  sql->one_rows.erase("control_commands.find_by_order_and_type");
  const amr::SqlRow postgres_state_assigned_order_row{{
      {"order_id", dispatch.order.order_id},
      {"external_order_id", dispatch.order.external_order_id},
      {"source_system", dispatch.order.source_system},
      {"pickup_location_code", dispatch.order.pickup_location_code},
      {"dropoff_location_code", dispatch.order.dropoff_location_code},
      {"priority", std::to_string(dispatch.order.priority)},
      {"status", "ASSIGNED"},
      {"assigned_vehicle_id", dispatch.vehicle.vehicle_id},
      {"current_step", dispatch.order.current_step},
      {"current_node_id", dispatch.order.current_node_id},
      {"current_node_sequence_id",
       std::to_string(dispatch.order.current_node_sequence_id)},
      {"completed_steps", "0"},
      {"total_steps", std::to_string(dispatch.order.total_steps)},
  }};
  amr::SqlRow postgres_state_vehicle_row{{
      {"vehicle_id", dispatch.vehicle.vehicle_id},
      {"fleet_id", dispatch.vehicle.fleet_id},
      {"code", dispatch.vehicle.code},
      {"manufacturer", dispatch.vehicle.manufacturer},
      {"serial_number", dispatch.vehicle.serial_number},
      {"model", dispatch.vehicle.model},
      {"status", "EXECUTING"},
      {"connection_status", "ONLINE"},
      {"battery_level", std::to_string(dispatch.vehicle.battery_level)},
      {"floor_code", dispatch.vehicle.floor_code},
      {"x", std::to_string(dispatch.vehicle.x)},
      {"y", std::to_string(dispatch.vehicle.y)},
      {"yaw", std::to_string(dispatch.vehicle.yaw)},
      {"loaded", dispatch.vehicle.loaded ? "true" : "false"},
      {"current_order_id", dispatch.order.order_id},
  }};
  amr::SqlRow postgres_state_dispatch_row{{
      {"order_id", dispatch.order.order_id},
      {"external_order_id", dispatch.order.external_order_id},
      {"source_system", dispatch.order.source_system},
      {"pickup_location_code", dispatch.order.pickup_location_code},
      {"dropoff_location_code", dispatch.order.dropoff_location_code},
      {"priority", std::to_string(dispatch.order.priority)},
      {"status", "ASSIGNED"},
      {"assigned_vehicle_id", dispatch.vehicle.vehicle_id},
      {"current_step", dispatch.order.current_step},
      {"current_node_id", dispatch.order.current_node_id},
      {"current_node_sequence_id",
       std::to_string(dispatch.order.current_node_sequence_id)},
      {"completed_steps", "0"},
      {"total_steps", std::to_string(dispatch.order.total_steps)},
      {"segment_id", dispatch.route_segment.segment_id},
      {"rmf_task_id", ""},
      {"rmf_plan_id", ""},
      {"vda_order_id", dispatch.route_segment.vda_order_id},
      {"vda_order_update_id",
       std::to_string(dispatch.route_segment.order_update_id)},
      {"rmf_route_complete", "true"},
      {"publish_topic", dispatch.publish_topic},
      {"vda_order_json", dispatch.vda_order_json},
  }};
  std::vector<amr::SqlRow> postgres_state_node_rows;
  for (const auto& node : dispatch.route_segment.nodes) {
    postgres_state_node_rows.push_back(amr::SqlRow{{
        {"node_id", node.node_id},
        {"sequence_id", std::to_string(node.sequence_id)},
        {"x", std::to_string(node.x)},
        {"y", std::to_string(node.y)},
        {"theta", std::to_string(node.theta)},
        {"released", node.released ? "true" : "false"},
    }});
  }
  std::vector<amr::SqlRow> postgres_state_edge_rows;
  for (const auto& edge : dispatch.route_segment.edges) {
    postgres_state_edge_rows.push_back(amr::SqlRow{{
        {"edge_id", edge.edge_id},
        {"sequence_id", std::to_string(edge.sequence_id)},
        {"start_node_id", edge.start_node_id},
        {"end_node_id", edge.end_node_id},
        {"released", edge.released ? "true" : "false"},
        {"max_speed", std::to_string(edge.max_speed)},
    }});
  }
  sql->one_rows["transport_orders.find_by_public_id_for_update"] =
      postgres_state_assigned_order_row;
  sql->one_rows["route_segments.find_current_by_order_public_id"] =
      postgres_state_dispatch_row;
  sql->one_rows["vehicles.find_by_public_id"] = postgres_state_vehicle_row;
  sql->one_rows["vehicles.find_by_vda_identity"] =
      postgres_state_vehicle_row;
  sql->one_rows["vehicles.find_by_public_id_for_update"] =
      postgres_state_vehicle_row;
  sql->many_rows["route_nodes.find_by_segment_public_id"] =
      postgres_state_node_rows;
  sql->many_rows["route_edges.find_by_segment_public_id"] =
      postgres_state_edge_rows;

  const auto has_executed_statement =
      [&](const std::size_t from, const std::string& name) {
        for (auto index = from; index < sql->executed.size(); ++index) {
          if (sql->executed[index].name == name) {
            return true;
          }
        }
        return false;
      };
  const auto has_query_one_call =
      [&](const std::size_t from, const std::string& name) {
        for (auto index = from; index < sql->query_one_calls.size(); ++index) {
          if (sql->query_one_calls[index].name == name) {
            return true;
          }
        }
        return false;
      };

  amr::KernelEngine postgres_state_kernel(
      postgres_repositories,
      amr::FileVdaOrderPublisher("kernel-postgres-state-test-outbox"));
  const auto failed_state_execute_start = sql->executed.size();
  const auto failed_state_query_start = sql->query_one_calls.size();
  sql->fail_execute_name = "route_segments.upsert_current";
  bool postgres_state_apply_failed = false;
  try {
    postgres_state_kernel.apply_vda_state(state);
  } catch (const std::runtime_error&) {
    postgres_state_apply_failed = true;
  }
  sql->fail_execute_name.reset();
  assert(postgres_state_apply_failed);
  assert(sql->executed[failed_state_execute_start].name ==
         "transaction.begin");
  assert(has_executed_statement(failed_state_execute_start,
                                "transport_orders.upsert"));
  assert(has_executed_statement(failed_state_execute_start,
                                "route_segments.upsert_current"));
  assert(!has_executed_statement(failed_state_execute_start,
                                 "transaction.commit"));
  assert(sql->executed.back().name == "transaction.rollback");
  assert(has_query_one_call(
      failed_state_query_start,
      "transport_orders.find_by_public_id_for_update"));
  assert(has_query_one_call(failed_state_query_start,
                            "vehicles.find_by_public_id_for_update"));

  const auto applied_state_execute_start = sql->executed.size();
  const auto applied_state_query_start = sql->query_one_calls.size();
  const auto postgres_completed_state =
      postgres_state_kernel.apply_vda_state(state);
  assert(postgres_completed_state.has_value());
  assert(postgres_completed_state->status ==
         amr::TransportOrderStatus::Completed);
  assert(sql->executed[applied_state_execute_start].name ==
         "transaction.begin");
  assert(sql->executed.back().name == "transaction.commit");
  assert(has_executed_statement(applied_state_execute_start,
                                "transport_orders.upsert"));
  assert(has_executed_statement(applied_state_execute_start,
                                "route_segments.upsert_current"));
  assert(has_executed_statement(applied_state_execute_start,
                                "vehicles.upsert"));
  assert(has_executed_statement(applied_state_execute_start,
                                "task_steps.delete_by_order_public_id"));
  assert(has_query_one_call(
      applied_state_query_start,
      "transport_orders.find_by_public_id_for_update"));
  assert(has_query_one_call(applied_state_query_start,
                            "vehicles.find_by_public_id_for_update"));

  auto postgres_state_terminal_order_row =
      postgres_state_assigned_order_row;
  postgres_state_terminal_order_row.columns["status"] = "COMPLETED";
  postgres_state_terminal_order_row.columns["current_step"] = "COMPLETED";
  postgres_state_terminal_order_row.columns["current_node_id"] =
      state.last_node_id;
  postgres_state_terminal_order_row.columns["current_node_sequence_id"] =
      std::to_string(state.last_node_sequence_id);
  postgres_state_terminal_order_row.columns["completed_steps"] =
      std::to_string(dispatch.order.total_steps);
  auto postgres_state_terminal_dispatch_row = postgres_state_dispatch_row;
  postgres_state_terminal_dispatch_row.columns["status"] = "COMPLETED";
  postgres_state_terminal_dispatch_row.columns["current_step"] = "COMPLETED";
  postgres_state_terminal_dispatch_row.columns["current_node_id"] =
      state.last_node_id;
  postgres_state_terminal_dispatch_row.columns["current_node_sequence_id"] =
      std::to_string(state.last_node_sequence_id);
  postgres_state_terminal_dispatch_row.columns["completed_steps"] =
      std::to_string(dispatch.order.total_steps);
  auto postgres_state_idle_vehicle_row = postgres_state_vehicle_row;
  postgres_state_idle_vehicle_row.columns["status"] = "IDLE";
  postgres_state_idle_vehicle_row.columns["current_order_id"] = "";
  sql->one_rows["transport_orders.find_by_public_id_for_update"] =
      postgres_state_terminal_order_row;
  sql->one_rows["route_segments.find_current_by_order_public_id"] =
      postgres_state_terminal_dispatch_row;
  sql->one_rows["vehicles.find_by_public_id"] =
      postgres_state_idle_vehicle_row;
  sql->one_rows["vehicles.find_by_vda_identity"] =
      postgres_state_idle_vehicle_row;
  sql->one_rows["vehicles.find_by_public_id_for_update"] =
      postgres_state_idle_vehicle_row;

  const auto replay_state_execute_start = sql->executed.size();
  const auto replay_state_query_start = sql->query_one_calls.size();
  const auto postgres_terminal_replay =
      postgres_state_kernel.apply_vda_state(state);
  assert(postgres_terminal_replay.has_value());
  assert(postgres_terminal_replay->status ==
         amr::TransportOrderStatus::Completed);
  assert(sql->executed.size() == replay_state_execute_start + 2);
  assert(sql->executed[replay_state_execute_start].name ==
         "transaction.begin");
  assert(sql->executed.back().name == "transaction.commit");
  assert(has_query_one_call(
      replay_state_query_start,
      "transport_orders.find_by_public_id_for_update"));
  assert(has_query_one_call(replay_state_query_start,
                            "vehicles.find_by_public_id_for_update"));

  sql->one_rows["transport_orders.find_by_public_id_for_update"] =
      postgres_state_assigned_order_row;
  sql->one_rows["route_segments.find_current_by_order_public_id"] =
      postgres_state_dispatch_row;
  sql->one_rows["vehicles.find_by_public_id"] = postgres_state_vehicle_row;
  sql->one_rows["vehicles.find_by_vda_identity"] =
      postgres_state_vehicle_row;
  sql->one_rows["vehicles.find_by_public_id_for_update"] =
      postgres_state_vehicle_row;
  auto postgres_current_failure_state = state;
  postgres_current_failure_state.last_node_id = "N-PICK-01";
  postgres_current_failure_state.last_node_sequence_id = 2;
  postgres_current_failure_state.has_errors = true;
  postgres_current_failure_state.error_types = {"PICK_FAILED"};
  const auto current_failure_execute_start = sql->executed.size();
  const auto current_failure_query_start = sql->query_one_calls.size();
  const auto postgres_current_failure =
      postgres_state_kernel.handle_task_failure_recovery(
          postgres_current_failure_state);
  assert(postgres_current_failure.assessment.decision ==
         amr::TaskFailureDecision::RetrySameVehicle);
  assert(postgres_current_failure.order.has_value());
  assert(postgres_current_failure.order->status ==
         amr::TransportOrderStatus::Recovering);
  assert(!postgres_current_failure.reassign_outcome.has_value());
  assert(sql->executed[current_failure_execute_start].name ==
         "transaction.begin");
  assert(sql->executed.back().name == "transaction.commit");
  assert(has_executed_statement(current_failure_execute_start,
                                "transport_orders.upsert"));
  assert(has_executed_statement(current_failure_execute_start,
                                "route_segments.upsert_current"));
  assert(has_executed_statement(current_failure_execute_start,
                                "vehicles.upsert"));
  assert(has_executed_statement(current_failure_execute_start,
                                "task_steps.delete_by_order_public_id"));
  assert(has_query_one_call(
      current_failure_query_start,
      "transport_orders.find_by_public_id_for_update"));
  assert(has_query_one_call(current_failure_query_start,
                            "vehicles.find_by_public_id_for_update"));

  // Failure recovery must assess the locked state, not a prior unlocked
  // snapshot. A lock-time assignment mismatch is ignored without writes or
  // any stale reassign/manual branch.
  auto postgres_changed_assignment_row = postgres_state_assigned_order_row;
  postgres_changed_assignment_row.columns["assigned_vehicle_id"] =
      "sim_amr_002";
  sql->one_rows["transport_orders.find_by_public_id_for_update"] =
      postgres_changed_assignment_row;
  sql->one_rows["route_segments.find_current_by_order_public_id"] =
      postgres_state_dispatch_row;
  sql->one_rows["vehicles.find_by_public_id"] = postgres_state_vehicle_row;
  sql->one_rows["vehicles.find_by_vda_identity"] =
      postgres_state_vehicle_row;
  sql->one_rows["vehicles.find_by_public_id_for_update"] =
      postgres_state_vehicle_row;
  auto postgres_stale_failure_state = state;
  postgres_stale_failure_state.last_node_id = "N-PICK-01";
  postgres_stale_failure_state.last_node_sequence_id = 2;
  postgres_stale_failure_state.has_errors = true;
  postgres_stale_failure_state.error_types = {"VEHICLE_ERROR"};
  const auto stale_failure_execute_start = sql->executed.size();
  const auto stale_failure_query_start = sql->query_one_calls.size();
  const auto postgres_stale_failure =
      postgres_state_kernel.handle_task_failure_recovery(
          postgres_stale_failure_state);
  assert(postgres_stale_failure.assessment.decision ==
         amr::TaskFailureDecision::Ignored);
  assert(postgres_stale_failure.assessment.reason ==
         "TASK_FAILURE_STATE_NOT_CURRENT");
  assert(!postgres_stale_failure.reassign_outcome.has_value());
  assert(sql->executed.size() == stale_failure_execute_start + 2);
  assert(sql->executed[stale_failure_execute_start].name ==
         "transaction.begin");
  assert(sql->executed.back().name == "transaction.commit");
  assert(has_query_one_call(
      stale_failure_query_start,
      "transport_orders.find_by_public_id_for_update"));
  assert(has_query_one_call(stale_failure_query_start,
                            "vehicles.find_by_public_id_for_update"));
  assert(!has_query_one_call(stale_failure_query_start,
                             "transport_orders.find_by_public_id"));

#ifdef AMR_SCHEDULER_HAS_LIBPQ
  amr::LibpqConnectionConfig libpq_config;
  libpq_config.host = "localhost";
  libpq_config.port = 5432;
  libpq_config.database = "amr_scheduler";
  libpq_config.user = "amr";
  libpq_config.password = "amr_password";
  const auto connection_string = libpq_config.to_connection_string();
  assert(connection_string.find("host='localhost'") != std::string::npos);
  assert(connection_string.find("dbname='amr_scheduler'") != std::string::npos);
  assert(connection_string.find("user='amr'") != std::string::npos);
  assert(connection_string.find("connect_timeout=5") != std::string::npos);
#endif

  amr::KernelEngine kernel(amr::FileVdaOrderPublisher("kernel-test-outbox"));
  const auto created = kernel.create_order(
      {"WMS-TEST-001", "WMS", "PICK-01", "DROP-01", 70});
  const auto outcome = kernel.dispatch_order(created.order_id);
  assert(outcome.has_value());
  assert(outcome->dispatch.order.status == amr::TransportOrderStatus::Assigned);
  assert(outcome->publish.topic == "vda5050/v3/demo/sim-001/order");
  assert(std::filesystem::exists(outcome->publish.target));

  amr::MockVehicleRuntime kernel_mock_vehicle("demo", "sim-001");
  assert(kernel_mock_vehicle.accept_order_json(outcome->dispatch.vda_order_json));
  const auto first_kernel_state = kernel_mock_vehicle.advance();
  assert(first_kernel_state.has_value());
  const auto progress_from_kernel =
      kernel.apply_vda_state(*first_kernel_state);
  assert(progress_from_kernel.has_value());
  assert(progress_from_kernel->status == amr::TransportOrderStatus::Assigned);
  assert(progress_from_kernel->current_node_id == "N-PARK-01");
  assert(progress_from_kernel->completed_steps <
         progress_from_kernel->total_steps);
  const auto executing_vehicle = kernel.get_vehicle("sim_amr_001");
  assert(executing_vehicle.has_value());
  assert(executing_vehicle->status == amr::VehicleStatus::Executing);

  std::optional<amr::TransportOrder> completed_from_kernel =
      progress_from_kernel;
  while (const auto next_kernel_state = kernel_mock_vehicle.advance()) {
    completed_from_kernel = kernel.apply_vda_state(*next_kernel_state);
  }
  assert(completed_from_kernel.has_value());
  assert(completed_from_kernel->status == amr::TransportOrderStatus::Completed);
  assert(completed_from_kernel->current_node_id == "N-DROP-01");
  const auto idle_after_mock = kernel.get_vehicle("sim_amr_001");
  assert(idle_after_mock.has_value());
  assert(idle_after_mock->status == amr::VehicleStatus::Idle);

  amr::KernelEngine state_fencing_kernel(
      amr::FileVdaOrderPublisher("kernel-state-fencing-test-outbox"));
  auto state_fencing_spare = amr::make_demo_vehicle();
  state_fencing_spare.vehicle_id = "sim_amr_002";
  state_fencing_spare.code = "SIM-AMR-002";
  state_fencing_spare.serial_number = "sim-002";
  state_fencing_kernel.register_vehicle(state_fencing_spare);
  const auto state_fencing_order = state_fencing_kernel.create_order(
      {"WMS-TEST-STATE-FENCING-001", "WMS", "PICK-01", "DROP-01", 70});
  const auto state_fencing_dispatch =
      state_fencing_kernel.dispatch_order(state_fencing_order.order_id);
  assert(state_fencing_dispatch.has_value());
  assert(state_fencing_dispatch->dispatch.route_segment.nodes.size() >= 2);
  const auto state_fencing_final = amr::build_mock_completed_state(
      state_fencing_dispatch->dispatch.route_segment);

  const auto assert_state_fencing_unchanged = [&] {
    const auto current =
        state_fencing_kernel.get_order(state_fencing_order.order_id);
    assert(current.has_value());
    assert(current->status == amr::TransportOrderStatus::Assigned);
    assert(current->assigned_vehicle_id == "sim_amr_001");
    assert(current->current_node_id ==
           state_fencing_dispatch->dispatch.route_segment.nodes.front()
               .node_id);
    assert(current->completed_steps == 0);
    const auto assigned = state_fencing_kernel.get_vehicle("sim_amr_001");
    assert(assigned.has_value());
    assert(assigned->status == amr::VehicleStatus::Executing);
    assert(assigned->current_order_id == state_fencing_order.order_id);
    const auto spare = state_fencing_kernel.get_vehicle("sim_amr_002");
    assert(spare.has_value());
    assert(spare->status == amr::VehicleStatus::Idle);
    assert(spare->current_order_id.empty());
  };

  auto wrong_vehicle_state = state_fencing_final;
  wrong_vehicle_state.manufacturer = state_fencing_spare.manufacturer;
  wrong_vehicle_state.serial_number = state_fencing_spare.serial_number;
  assert(!state_fencing_kernel.apply_vda_state(wrong_vehicle_state));
  assert_state_fencing_unchanged();

  auto stale_update_state = state_fencing_final;
  stale_update_state.order_update_id =
      state_fencing_dispatch->dispatch.route_segment.order_update_id - 1;
  assert(!state_fencing_kernel.apply_vda_state(stale_update_state));
  assert_state_fencing_unchanged();

  auto future_update_state = state_fencing_final;
  future_update_state.order_update_id =
      state_fencing_dispatch->dispatch.route_segment.order_update_id + 1;
  assert(!state_fencing_kernel.apply_vda_state(future_update_state));
  assert_state_fencing_unchanged();

  auto unknown_node_state = state_fencing_final;
  unknown_node_state.last_node_id = "N-NOT-IN-CURRENT-ROUTE";
  assert(!state_fencing_kernel.apply_vda_state(unknown_node_state));
  assert_state_fencing_unchanged();

  auto wrong_vehicle_failure = wrong_vehicle_state;
  wrong_vehicle_failure.has_errors = true;
  wrong_vehicle_failure.error_types = {"VEHICLE_ERROR"};
  const auto rejected_wrong_vehicle_failure =
      state_fencing_kernel.handle_task_failure_recovery(
          wrong_vehicle_failure);
  assert(rejected_wrong_vehicle_failure.assessment.decision ==
         amr::TaskFailureDecision::Ignored);
  assert(rejected_wrong_vehicle_failure.assessment.reason ==
         "TASK_FAILURE_STATE_NOT_CURRENT");
  assert(!rejected_wrong_vehicle_failure.reassign_outcome.has_value());
  assert_state_fencing_unchanged();

  auto valid_progress_state = state_fencing_final;
  valid_progress_state.last_node_id =
      state_fencing_dispatch->dispatch.route_segment.nodes[1].node_id;
  valid_progress_state.last_node_sequence_id =
      state_fencing_dispatch->dispatch.route_segment.nodes[1].sequence_id;
  const auto valid_progress =
      state_fencing_kernel.apply_vda_state(valid_progress_state);
  assert(valid_progress.has_value());
  assert(valid_progress->status == amr::TransportOrderStatus::Assigned);
  assert(valid_progress->current_node_id == valid_progress_state.last_node_id);
  auto regressing_node_state = state_fencing_final;
  regressing_node_state.last_node_id =
      state_fencing_dispatch->dispatch.route_segment.nodes.front().node_id;
  regressing_node_state.last_node_sequence_id =
      state_fencing_dispatch->dispatch.route_segment.nodes.front().sequence_id;
  assert(!state_fencing_kernel.apply_vda_state(regressing_node_state));
  const auto after_regressing_state =
      state_fencing_kernel.get_order(state_fencing_order.order_id);
  assert(after_regressing_state.has_value());
  assert(after_regressing_state->current_node_id ==
         valid_progress_state.last_node_id);
  const auto valid_completion =
      state_fencing_kernel.apply_vda_state(state_fencing_final);
  assert(valid_completion.has_value());
  assert(valid_completion->status == amr::TransportOrderStatus::Completed);
  const auto released_after_valid_state =
      state_fencing_kernel.get_vehicle("sim_amr_001");
  assert(released_after_valid_state.has_value());
  assert(released_after_valid_state->status == amr::VehicleStatus::Idle);
  assert(released_after_valid_state->current_order_id.empty());

  amr::KernelEngine missing_dispatch_kernel(
      amr::FileVdaOrderPublisher("kernel-state-missing-dispatch-test-outbox"));
  const auto missing_dispatch_order = missing_dispatch_kernel.create_order(
      {"WMS-TEST-STATE-NO-DISPATCH-001", "WMS", "PICK-01", "DROP-01", 70});
  auto state_without_dispatch = state_fencing_final;
  state_without_dispatch.order_id = "vda_" + missing_dispatch_order.order_id;
  assert(!missing_dispatch_kernel.apply_vda_state(state_without_dispatch));
  const auto unchanged_without_dispatch =
      missing_dispatch_kernel.get_order(missing_dispatch_order.order_id);
  assert(unchanged_without_dispatch.has_value());
  assert(unchanged_without_dispatch->status ==
         amr::TransportOrderStatus::Accepted);
  const auto idle_without_dispatch =
      missing_dispatch_kernel.get_vehicle("sim_amr_001");
  assert(idle_without_dispatch.has_value());
  assert(idle_without_dispatch->status == amr::VehicleStatus::Idle);
  assert(idle_without_dispatch->current_order_id.empty());

  amr::KernelEngine gateway_kernel(
      amr::FileVdaOrderPublisher("kernel-gateway-test-outbox"));
  const auto gateway_order = gateway_kernel.create_order(
      {"WMS-TEST-GW-001", "WMS", "PICK-01", "DROP-01", 70});
  const auto gateway_outcome =
      gateway_kernel.dispatch_order(gateway_order.order_id);
  assert(gateway_outcome.has_value());
  const auto gateway_state =
      amr::build_mock_completed_state(gateway_outcome->dispatch.route_segment);
  const amr::Vda5050InboundMessage gateway_message{
      amr::Vda5050InboundChannel::State,
      gateway_outcome->dispatch.vehicle.manufacturer,
      gateway_outcome->dispatch.vehicle.serial_number,
      amr::vda_state_topic(gateway_outcome->dispatch.vehicle.manufacturer,
                           gateway_outcome->dispatch.vehicle.serial_number),
      amr::build_vda5050_state_json(gateway_state),
  };
  const auto gateway_apply =
      amr::apply_vda5050_inbound_to_kernel(gateway_kernel, gateway_message);
  assert(gateway_apply.applied);
  assert(gateway_apply.reason == "APPLIED");
  assert(gateway_apply.order.has_value());
  assert(gateway_apply.order->status == amr::TransportOrderStatus::Completed);
  assert(amr::kernel_inbound_state_result_to_json(gateway_apply)
             .find("\"applied\":true") != std::string::npos);

  const auto ignored_apply = amr::apply_vda5050_inbound_to_kernel(
      gateway_kernel,
      amr::Vda5050InboundMessage{
          amr::Vda5050InboundChannel::Connection,
          "demo",
          "sim-001",
          amr::vda_connection_topic("demo", "sim-001"),
          "{\"connectionState\":\"ONLINE\"}",
  });
  assert(!ignored_apply.applied);
  assert(ignored_apply.reason == "CONNECTION_ONLINE_WAIT_STATE_RECONCILE");
  assert(ignored_apply.vehicle.has_value());
  assert(ignored_apply.vehicle->connection_status ==
         amr::ConnectionStatus::Online);

  auto paused_http_repositories = amr::make_in_memory_repositories();
  paused_http_repositories.orders =
      std::make_shared<PausedOrderRepository>();
  amr::KernelHttpService paused_http_service{
      amr::KernelEngine(paused_http_repositories)};
  const auto paused_http_create = paused_http_service.handle_request(
      amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders",
          "{\"externalOrderId\":\"WMS-PAUSED-001\","
          "\"sourceSystem\":\"WMS\","
          "\"siteCode\":\"SITE_RUNTIME\","
          "\"pickupLocationCode\":\"PICK-01\","
          "\"dropoffLocationCode\":\"DROP-01\","
          "\"priority\":75}",
      });
  assert(paused_http_create.status == 409);
  assert(paused_http_create.body.find(
             "\"code\":\"SITE_ORDER_INTAKE_PAUSED\"") !=
         std::string::npos);

  amr::KernelHttpService http_service;
  const auto health = http_service.handle_request(
      amr::HttpRequest{"GET", "/healthz", ""});
  assert(health.status == 200);
  assert(health.body.find("\"service\":\"kernel-service-cpp\"") !=
         std::string::npos);
  const auto http_created = http_service.handle_request(amr::HttpRequest{
      "POST",
      "/api/v1/transport-orders",
      "{\"externalOrderId\":\"WMS-TEST-HTTP-001\","
      "\"sourceSystem\":\"WMS\","
      "\"siteCode\":\"SITE_RUNTIME\","
      "\"pickupLocationCode\":\"PICK-01\","
      "\"dropoffLocationCode\":\"DROP-01\","
      "\"priority\":75}",
  });
  assert(http_created.status == 202);
  assert(http_created.body.find("\"externalOrderId\":\"WMS-TEST-HTTP-001\"") !=
         std::string::npos);
  assert(http_created.body.find("\"status\":\"ACCEPTED\"") !=
         std::string::npos);
  assert(http_created.body.find("\"siteCode\":\"SITE_RUNTIME\"") !=
         std::string::npos);
  const auto http_order_id =
      find_json_string_field(http_created.body, "orderId");
  const auto http_dispatched = http_service.handle_request(amr::HttpRequest{
      "POST",
      "/api/v1/transport-orders/" + http_order_id + "/dispatch-dry-run",
      "",
  });
  assert(http_dispatched.status == 202);
  assert(http_dispatched.body.find("\"status\":\"ASSIGNED\"") !=
         std::string::npos);
  const auto http_future_state = http_service.handle_request(amr::HttpRequest{
      "POST",
      "/internal/v1/vda5050/state",
      "{\"manufacturer\":\"demo\","
      "\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_" + http_order_id + "\","
      "\"orderUpdateId\":2,"
      "\"lastNodeId\":\"N-DROP-01\",\"lastNodeSequenceId\":8,"
      "\"errors\":[]}",
  });
  assert(http_future_state.status == 409);
  assert(http_future_state.body.find(
             "\"code\":\"VDA5050_STATE_NOT_CURRENT\"") !=
         std::string::npos);
  const auto http_state_applied = http_service.handle_request(amr::HttpRequest{
      "POST",
      "/internal/v1/vda5050/state",
      "{\"manufacturer\":\"demo\","
      "\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_" + http_order_id + "\","
      "\"orderUpdateId\":1,"
      "\"lastNodeId\":\"N-DROP-01\",\"lastNodeSequenceId\":8,"
      "\"errors\":[]}",
  });
  assert(http_state_applied.status == 202);
  assert(http_state_applied.body.find("\"applied\":true") !=
         std::string::npos);
  assert(http_state_applied.body.find("\"status\":\"COMPLETED\"") !=
         std::string::npos);
  const auto http_orders = http_service.handle_request(
      amr::HttpRequest{"GET", "/api/v1/transport-orders", ""});
  assert(http_orders.status == 200);
  assert(http_orders.body.find("\"items\":[") != std::string::npos);
  const auto http_vehicles = http_service.handle_request(
      amr::HttpRequest{"GET", "/api/v1/vehicles", ""});
  assert(http_vehicles.status == 200);
  assert(http_vehicles.body.find("\"vehicleId\":\"sim_amr_001\"") !=
         std::string::npos);
  const auto http_missing = http_service.handle_request(
      amr::HttpRequest{"GET", "/api/v1/transport-orders/not-found", ""});
  assert(http_missing.status == 404);
  assert(http_missing.body.find("\"code\":\"ORDER_NOT_FOUND\"") !=
         std::string::npos);
  const auto http_cancel_created = http_service.handle_request(amr::HttpRequest{
      "POST",
      "/api/v1/transport-orders",
      "{\"externalOrderId\":\"WMS-TEST-HTTP-CANCEL-001\","
      "\"sourceSystem\":\"WMS\",\"pickupLocationCode\":\"PICK-01\","
      "\"dropoffLocationCode\":\"DROP-01\"}",
  });
  const auto http_cancel_order_id =
      find_json_string_field(http_cancel_created.body, "orderId");
  const auto http_canceled = http_service.handle_request(amr::HttpRequest{
      "POST",
      "/api/v1/transport-orders/" + http_cancel_order_id + "/cancel",
      "{}",
  });
  assert(http_canceled.status == 202);
  assert(http_canceled.body.find("\"order\":{") != std::string::npos);
  assert(http_canceled.body.find("\"status\":\"CANCELED\"") !=
         std::string::npos);
  assert(http_canceled.body.find("\"publish\":null") != std::string::npos);
  assert(http_canceled.body.find("\"actionId\":\"cancel_") !=
         std::string::npos);
  assert(http_canceled.body.find("\"idempotentReplay\":false") !=
         std::string::npos);
  const auto http_cancel_replay =
      http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders/" + http_cancel_order_id + "/cancel",
          "{}",
      });
  assert(http_cancel_replay.status == 202);
  assert(http_cancel_replay.body.find("\"idempotentReplay\":true") !=
         std::string::npos);
  const auto http_completed_cancel =
      http_service.handle_request(amr::HttpRequest{
          "POST", "/api/v1/transport-orders/" + http_order_id + "/cancel",
          "{}"});
  assert(http_completed_cancel.status == 409);
  assert(http_completed_cancel.body.find(
             "\"code\":\"ORDER_CANCEL_NOT_ALLOWED\"") !=
         std::string::npos);

  amr::KernelEngine rmf_http_kernel(
      amr::FileVdaOrderPublisher("kernel-rmf-http-test-outbox"));
  amr::KernelHttpService rmf_http_service(std::move(rmf_http_kernel));
  const auto rmf_http_created =
      rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders",
          "{\"externalOrderId\":\"WMS-TEST-HTTP-RMF-001\","
          "\"pickupLocationCode\":\"PICK-01\","
          "\"dropoffLocationCode\":\"DROP-01\",\"priority\":91}",
      });
  assert(rmf_http_created.status == 202);
  const auto rmf_http_order_id =
      find_json_string_field(rmf_http_created.body, "orderId");
  const auto rmf_http_dispatch =
      rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rmf_http_order_id +
              "/dispatch",
          "{\"requester\":\"mhs-kernel-smoke\","
          "\"fleetName\":\"sim_fleet\"}",
      });
  assert(rmf_http_dispatch.status == 202);
  assert(rmf_http_dispatch.body.find(
             "\"requestId\":\"rmf_req_" + rmf_http_order_id + "\"") !=
         std::string::npos);
  assert(rmf_http_dispatch.body.find("\"type\":\"dispatch_task_request\"") !=
         std::string::npos);
  assert(rmf_http_dispatch.body.find("\"priority\":91") !=
         std::string::npos);
  assert(rmf_http_dispatch.body.find(
             "\"requester\":\"mhs-kernel-smoke\"") !=
         std::string::npos);
  assert(rmf_http_dispatch.body.find("\"fleet_name\":\"sim_fleet\"") !=
         std::string::npos);
  const auto rmf_http_pending =
      rmf_http_service.handle_request(amr::HttpRequest{
          "GET",
          "/internal/v1/rmf/transport-orders/" + rmf_http_order_id +
              "/dispatch",
          "",
      });
  assert(rmf_http_pending.status == 200);
  assert(rmf_http_pending.body.find("\"phase\":\"PENDING\"") !=
         std::string::npos);

  const amr::RmfTaskRequest rmf_http_request{
      "rmf_req_" + rmf_http_order_id,
      rmf_http_order_id,
      amr::RmfTaskKind::PickupDropoff,
      "PICK-01",
      "DROP-01",
      91,
  };
  amr::InMemoryRmfTaskClient rmf_http_client;
  const auto rmf_http_submission =
      rmf_http_client.submit_task(rmf_http_request, {vehicle});
  const auto rmf_http_applied =
      rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rmf_http_order_id +
              "/submission",
          amr::rmf_task_submission_to_json(rmf_http_submission),
      });
  assert(rmf_http_applied.status == 202);
  assert(rmf_http_applied.body.find("\"status\":\"ASSIGNED\"") !=
         std::string::npos);
  assert(rmf_http_applied.body.find(
             "\"rmfTaskId\":\"" + rmf_http_submission.task_id + "\"") !=
         std::string::npos);
  assert(rmf_http_applied.body.find(
             "\"rmfPlanId\":\"" +
             rmf_http_submission.route_plan->plan_id + "\"") !=
         std::string::npos);
  const auto rmf_http_persisted =
      rmf_http_service.handle_request(amr::HttpRequest{
          "GET",
          "/internal/v1/rmf/transport-orders/" + rmf_http_order_id +
              "/dispatch",
          "",
      });
  assert(rmf_http_persisted.status == 200);
  assert(rmf_http_persisted.body.find("\"phase\":\"APPLIED\"") !=
         std::string::npos);
  assert(rmf_http_persisted.body.find(
             "\"rmfTaskId\":\"" + rmf_http_submission.task_id + "\"") !=
         std::string::npos);
  const auto missing_rmf_http_dispatch =
      rmf_http_service.handle_request(amr::HttpRequest{
          "GET",
          "/internal/v1/rmf/transport-orders/not-found/dispatch",
          "",
      });
  assert(missing_rmf_http_dispatch.status == 404);

  const auto rmf_http_duplicate =
      rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rmf_http_order_id +
              "/submission",
          amr::rmf_task_submission_to_json(rmf_http_submission),
      });
  assert(rmf_http_duplicate.status == 200);
  assert(rmf_http_duplicate.body.find("\"idempotentReplay\":true") !=
         std::string::npos);
  assert(rmf_http_duplicate.body.find(
             "\"rmfTaskId\":\"" + rmf_http_submission.task_id + "\"") !=
         std::string::npos);
  auto conflicting_rmf_http_submission = rmf_http_submission;
  conflicting_rmf_http_submission.route_plan->plan_id += "_conflict";
  const auto rmf_http_conflict =
      rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rmf_http_order_id +
              "/submission",
          amr::rmf_task_submission_to_json(conflicting_rmf_http_submission),
      });
  assert(rmf_http_conflict.status == 409);
  assert(rmf_http_conflict.body.find(
             "\"code\":\"RMF_SUBMISSION_CONFLICT\"") !=
         std::string::npos);
  const auto invalid_rmf_http_submission =
      rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rmf_http_order_id +
              "/submission",
          "{\"accepted\":true}",
      });
  assert(invalid_rmf_http_submission.status == 400);

  amr::KernelHttpService rejected_rmf_http_service;
  const auto rejected_rmf_http_created =
      rejected_rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders",
          "{\"externalOrderId\":\"WMS-TEST-HTTP-RMF-REJECT-001\","
          "\"pickupLocationCode\":\"PICK-01\","
          "\"dropoffLocationCode\":\"DROP-01\"}",
      });
  const auto rejected_rmf_http_order_id =
      find_json_string_field(rejected_rmf_http_created.body, "orderId");
  const auto rejected_rmf_http_dispatch =
      rejected_rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rejected_rmf_http_order_id +
              "/dispatch",
          "",
      });
  assert(rejected_rmf_http_dispatch.status == 202);
  const auto rejected_rmf_http_applied =
      rejected_rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rejected_rmf_http_order_id +
              "/submission",
          "{\"accepted\":false,\"taskId\":\"\",\"status\":\"FAILED\","
          "\"assignedVehicleId\":\"\",\"message\":\"no RMF bid\","
          "\"routePlan\":null}",
      });
  assert(rejected_rmf_http_applied.status == 202);
  assert(rejected_rmf_http_applied.body.find(
             "\"status\":\"MANUAL_REQUIRED\"") != std::string::npos);
  assert(rejected_rmf_http_applied.body.find(
             "\"currentStep\":\"no RMF bid\"") != std::string::npos);
  const auto rejected_rmf_http_replayed =
      rejected_rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rejected_rmf_http_order_id +
              "/submission",
          "{\"accepted\":false,\"taskId\":\"\",\"status\":\"FAILED\","
          "\"assignedVehicleId\":\"\",\"message\":\"no RMF bid\","
          "\"routePlan\":null}",
      });
  assert(rejected_rmf_http_replayed.status == 200);
  assert(rejected_rmf_http_replayed.body.find(
             "\"idempotentReplay\":true") != std::string::npos);
  const auto rejected_rmf_http_conflict =
      rejected_rmf_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/rmf/transport-orders/" + rejected_rmf_http_order_id +
              "/submission",
          "{\"accepted\":false,\"taskId\":\"\",\"status\":\"FAILED\","
          "\"assignedVehicleId\":\"\",\"message\":\"different failure\","
          "\"routePlan\":null}",
      });
  assert(rejected_rmf_http_conflict.status == 409);
  const auto rejected_rmf_http_persisted =
      rejected_rmf_http_service.handle_request(amr::HttpRequest{
          "GET",
          "/internal/v1/rmf/transport-orders/" +
              rejected_rmf_http_order_id + "/dispatch",
          "",
      });
  assert(rejected_rmf_http_persisted.status == 200);
  assert(rejected_rmf_http_persisted.body.find("\"phase\":\"REJECTED\"") !=
         std::string::npos);
  assert(rejected_rmf_http_persisted.body.find(
             "\"reasonCode\":\"RMF_TASK_REJECTED\"") !=
         std::string::npos);

  auto inconsistent_rmf_repositories = amr::make_in_memory_repositories();
  inconsistent_rmf_repositories.orders->save(order);
  inconsistent_rmf_repositories.dispatches->save_rmf_submission_receipt(
      order.order_id,
      amr::RmfSubmissionReceipt{amr::RmfSubmissionReceiptPhase::Applied,
                                rmf_submission, "", ""});
  amr::KernelHttpService inconsistent_rmf_http_service(amr::KernelEngine(
      inconsistent_rmf_repositories,
      amr::FileVdaOrderPublisher("kernel-inconsistent-rmf-test-outbox")));
  const auto inconsistent_rmf_dispatch =
      inconsistent_rmf_http_service.handle_request(amr::HttpRequest{
          "GET",
          "/internal/v1/rmf/transport-orders/" + order.order_id +
              "/dispatch",
          "",
      });
  assert(inconsistent_rmf_dispatch.status == 500);
  assert(inconsistent_rmf_dispatch.body.find(
             "\"code\":\"RMF_SUBMISSION_STATE_INCONSISTENT\"") !=
         std::string::npos);

  amr::KernelHttpService recovery_http_service;
  const auto recovery_created =
      recovery_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders",
          "{\"externalOrderId\":\"WMS-TEST-HTTP-RECOVERY-001\","
          "\"pickupLocationCode\":\"PICK-01\","
          "\"dropoffLocationCode\":\"DROP-01\"}",
      });
  assert(recovery_created.status == 202);
  const auto recovery_order_id =
      find_json_string_field(recovery_created.body, "orderId");
  const auto recovery_dispatched =
      recovery_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders/" + recovery_order_id +
              "/dispatch-dry-run",
          "",
      });
  assert(recovery_dispatched.status == 202);
  const auto heartbeat_unstable =
      recovery_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/recovery/vehicles/sim_amr_001/heartbeat-timeout",
          "{\"ageMs\":3000}",
      });
  assert(heartbeat_unstable.status == 202);
  assert(heartbeat_unstable.body.find("\"transition\":\"MARK_UNSTABLE\"") !=
         std::string::npos);
  assert(heartbeat_unstable.body.find("\"connectionStatus\":\"UNSTABLE\"") !=
         std::string::npos);
  const auto heartbeat_offline =
      recovery_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/recovery/vehicles/sim_amr_001/heartbeat-timeout",
          "{\"ageMs\":10000}",
      });
  assert(heartbeat_offline.status == 202);
  assert(heartbeat_offline.body.find("\"transition\":\"MARK_OFFLINE\"") !=
         std::string::npos);
  assert(heartbeat_offline.body.find("\"status\":\"RECOVERING\"") !=
         std::string::npos);

  const auto reconnect_state_apply =
      recovery_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/vda5050/state",
          "{\"manufacturer\":\"demo\","
          "\"serialNumber\":\"sim-001\","
          "\"orderId\":\"vda_" + recovery_order_id + "\","
          "\"orderUpdateId\":1,"
          "\"lastNodeId\":\"N-PICK-01\",\"lastNodeSequenceId\":2,"
          "\"errors\":[]}",
      });
  assert(reconnect_state_apply.status == 202);
  assert(reconnect_state_apply.body.find("\"reason\":\"RECONNECT_AUTO_RESUME\"") !=
         std::string::npos);
  assert(reconnect_state_apply.body.find("\"decision\":\"AUTO_RESUME\"") !=
         std::string::npos);
  assert(reconnect_state_apply.body.find("\"connectionStatus\":\"ONLINE\"") !=
         std::string::npos);

  amr::KernelHttpService connection_http_service;
  const auto connection_created =
      connection_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders",
          "{\"externalOrderId\":\"WMS-TEST-HTTP-CONNECTION-001\","
          "\"pickupLocationCode\":\"PICK-01\","
          "\"dropoffLocationCode\":\"DROP-01\"}",
      });
  assert(connection_created.status == 202);
  const auto connection_order_id =
      find_json_string_field(connection_created.body, "orderId");
  const auto connection_dispatched =
      connection_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders/" + connection_order_id +
              "/dispatch-dry-run",
          "",
      });
  assert(connection_dispatched.status == 202);
  const auto connection_offline =
      connection_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/vda5050/connection",
          "{\"manufacturer\":\"demo\","
          "\"serialNumber\":\"sim-001\","
          "\"connectionState\":\"CONNECTIONBROKEN\"}",
      });
  assert(connection_offline.status == 202);
  assert(connection_offline.body.find(
             "\"reason\":\"CONNECTION_OFFLINE_APPLIED\"") !=
         std::string::npos);
  assert(connection_offline.body.find("\"connectionStatus\":\"OFFLINE\"") !=
         std::string::npos);
  assert(connection_offline.body.find("\"status\":\"RECOVERING\"") !=
         std::string::npos);

  amr::KernelHttpService task_failure_http_service;
  const auto task_failure_http_created =
      task_failure_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders",
          "{\"externalOrderId\":\"WMS-TEST-HTTP-TASK-FAILURE-001\","
          "\"pickupLocationCode\":\"PICK-01\","
          "\"dropoffLocationCode\":\"DROP-01\"}",
      });
  assert(task_failure_http_created.status == 202);
  const auto task_failure_http_order_id =
      find_json_string_field(task_failure_http_created.body, "orderId");
  const auto task_failure_http_dispatched =
      task_failure_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders/" + task_failure_http_order_id +
              "/dispatch-dry-run",
          "",
      });
  assert(task_failure_http_dispatched.status == 202);
  const auto task_failure_http_applied =
      task_failure_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/vda5050/state",
          "{\"manufacturer\":\"demo\","
          "\"serialNumber\":\"sim-001\","
          "\"orderId\":\"vda_" + task_failure_http_order_id + "\","
          "\"orderUpdateId\":1,"
          "\"lastNodeId\":\"N-PICK-01\",\"lastNodeSequenceId\":2,"
          "\"errors\":[{\"errorType\":\"PICK_FAILED\"}]}",
      });
  assert(task_failure_http_applied.status == 202);
  assert(task_failure_http_applied.body.find("\"taskFailure\":") !=
         std::string::npos);
  assert(task_failure_http_applied.body.find(
             "\"decision\":\"RETRY_SAME_VEHICLE\"") != std::string::npos);
  assert(task_failure_http_applied.body.find("\"status\":\"RECOVERING\"") !=
         std::string::npos);

  amr::KernelEngine task_failure_reassign_http_kernel(
      amr::FileVdaOrderPublisher(
          "kernel-task-failure-reassign-http-test-outbox"));
  auto http_reassign_spare = amr::make_demo_vehicle();
  http_reassign_spare.vehicle_id = "sim_amr_002";
  http_reassign_spare.code = "SIM-AMR-002";
  http_reassign_spare.serial_number = "sim-002";
  task_failure_reassign_http_kernel.register_vehicle(http_reassign_spare);
  amr::KernelHttpService task_failure_reassign_http_service(
      std::move(task_failure_reassign_http_kernel));
  const auto task_failure_reassign_http_created =
      task_failure_reassign_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders",
          "{\"externalOrderId\":\"WMS-TEST-HTTP-TASK-FAILURE-REASSIGN-001\","
          "\"pickupLocationCode\":\"PICK-01\","
          "\"dropoffLocationCode\":\"DROP-01\"}",
      });
  assert(task_failure_reassign_http_created.status == 202);
  const auto task_failure_reassign_http_order_id =
      find_json_string_field(task_failure_reassign_http_created.body,
                             "orderId");
  const auto task_failure_reassign_http_dispatched =
      task_failure_reassign_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders/" + task_failure_reassign_http_order_id +
              "/dispatch-dry-run",
          "",
      });
  assert(task_failure_reassign_http_dispatched.status == 202);
  const auto task_failure_reassign_http_applied =
      task_failure_reassign_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/internal/v1/vda5050/state",
          "{\"manufacturer\":\"demo\","
          "\"serialNumber\":\"sim-001\","
          "\"orderId\":\"vda_" + task_failure_reassign_http_order_id + "\","
          "\"orderUpdateId\":1,"
          "\"lastNodeId\":\"N-PICK-01\",\"lastNodeSequenceId\":2,"
          "\"errors\":[{\"errorType\":\"VEHICLE_ERROR\"}]}",
      });
  assert(task_failure_reassign_http_applied.status == 202);
  assert(task_failure_reassign_http_applied.body.find("\"taskFailure\":") !=
         std::string::npos);
  assert(task_failure_reassign_http_applied.body.find("\"reassign\":") !=
         std::string::npos);
  assert(task_failure_reassign_http_applied.body.find(
             "\"decision\":\"REASSIGN_VEHICLE\"") != std::string::npos);
  assert(task_failure_reassign_http_applied.body.find(
             "\"assignedVehicleId\":\"sim_amr_002\"") != std::string::npos);

  amr::KernelRuntimeConfig runtime_config;
  runtime_config.storage_backend = "memory";
  runtime_config.vda_outbox_dir = "runtime-test-outbox";
  runtime_config.vda_topic_prefix = "factory/vda";
  assert(!runtime_config.uses_postgres());
  amr::KernelHttpService runtime_http_service(
      amr::make_kernel_engine(runtime_config));
  const auto runtime_created = runtime_http_service.handle_request(amr::HttpRequest{
      "POST",
      "/api/v1/transport-orders",
      "{\"externalOrderId\":\"WMS-TEST-RUNTIME-001\","
      "\"pickupLocationCode\":\"PICK-01\","
      "\"dropoffLocationCode\":\"DROP-01\"}",
  });
  assert(runtime_created.status == 202);
  const auto runtime_order_id =
      find_json_string_field(runtime_created.body, "orderId");
  const auto invalid_runtime_reassign =
      runtime_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders/" + runtime_order_id + "/reassign",
          "{}",
      });
  assert(invalid_runtime_reassign.status == 400);
  assert(invalid_runtime_reassign.body.find("VALIDATION_ERROR") !=
         std::string::npos);
  const auto runtime_dispatched =
      runtime_http_service.handle_request(amr::HttpRequest{
          "POST",
          "/api/v1/transport-orders/" + runtime_order_id +
              "/dispatch-dry-run",
          "",
      });
  assert(runtime_dispatched.status == 202);
  assert(runtime_dispatched.body.find("\"topic\":\"factory/vda/demo/sim-001/order\"") !=
         std::string::npos);
  assert(runtime_dispatched.body.find("runtime-test-outbox/") !=
         std::string::npos);
  auto invalid_runtime_config = runtime_config;
  invalid_runtime_config.storage_backend = "postgre";
  bool rejected_invalid_storage_backend = false;
  try {
    (void)amr::make_kernel_engine(invalid_runtime_config);
  } catch (const std::invalid_argument&) {
    rejected_invalid_storage_backend = true;
  }
  assert(rejected_invalid_storage_backend);

  amr::KernelEngine rmf_kernel(
      amr::FileVdaOrderPublisher("kernel-rmf-test-outbox"));
  amr::InMemoryRmfTaskClient kernel_rmf_client;
  const auto rmf_order = rmf_kernel.create_order(
      {"WMS-TEST-RMF-001", "WMS", "PICK-01", "DROP-01", 90});
  const auto rmf_outcome =
      rmf_kernel.dispatch_order_via_rmf(rmf_order.order_id, kernel_rmf_client);
  assert(rmf_outcome.has_value());
  assert(rmf_outcome->dispatch.order.status ==
         amr::TransportOrderStatus::Assigned);
  assert(rmf_outcome->dispatch.order.assigned_vehicle_id == "sim_amr_001");
  assert(rmf_outcome->dispatch.route_segment.edges[2].edge_id ==
         "E-LIFT-F1-LIFT-F2");
  assert(rmf_outcome->dispatch.vda_order_json.find(
             "\"actionId\":\"act_pick_") != std::string::npos);
  const auto completed_from_rmf_kernel = rmf_kernel.apply_vda_state(
      amr::build_mock_completed_state(rmf_outcome->dispatch.route_segment));
  assert(completed_from_rmf_kernel.has_value());
  assert(completed_from_rmf_kernel->status ==
         amr::TransportOrderStatus::Completed);

  amr::KernelEngine async_rmf_kernel(
      amr::FileVdaOrderPublisher("kernel-async-rmf-test-outbox"));
  const auto async_rmf_order = async_rmf_kernel.create_order(
      {"WMS-TEST-ASYNC-RMF-001", "WMS", "PICK-01", "DROP-01", 90});
  const auto async_request =
      async_rmf_kernel.begin_rmf_dispatch(async_rmf_order.order_id);
  assert(async_request.has_value());
  const auto async_dispatching =
      async_rmf_kernel.get_order(async_rmf_order.order_id);
  assert(async_dispatching.has_value());
  assert(async_dispatching->status == amr::TransportOrderStatus::Dispatching);
  const auto async_submission =
      rmf_client.submit_task(*async_request, async_rmf_kernel.list_vehicles());
  const auto async_outcome = async_rmf_kernel.apply_rmf_task_submission(
      async_rmf_order.order_id, async_submission);
  assert(async_outcome.has_value());
  assert(async_outcome->dispatch.rmf_task_id == async_submission.task_id);
  assert(async_outcome->dispatch.rmf_plan_id ==
         async_submission.route_plan->plan_id);
  const auto persisted_async_dispatch =
      async_rmf_kernel.get_dispatch_result(async_rmf_order.order_id);
  assert(persisted_async_dispatch.has_value());
  assert(persisted_async_dispatch->rmf_task_id == async_submission.task_id);
  assert(persisted_async_dispatch->rmf_plan_id ==
         async_submission.route_plan->plan_id);
  const auto completed_async_order = async_rmf_kernel.apply_vda_state(
      amr::build_mock_completed_state(async_outcome->dispatch.route_segment));
  assert(completed_async_order.has_value());
  assert(completed_async_order->status == amr::TransportOrderStatus::Completed);
  const auto completed_replay =
      async_rmf_kernel.apply_rmf_task_submission_result(
          async_rmf_order.order_id, async_submission);
  assert(completed_replay.status == amr::RmfSubmissionApplyStatus::Applied);
  assert(completed_replay.replayed);
  assert(completed_replay.outcome.has_value());
  const auto order_after_completed_replay =
      async_rmf_kernel.get_order(async_rmf_order.order_id);
  assert(order_after_completed_replay.has_value());
  assert(order_after_completed_replay->status ==
         amr::TransportOrderStatus::Completed);
  auto changed_route_submission = async_submission;
  changed_route_submission.route_plan->lanes.back().max_speed += 0.25;
  const auto changed_route_conflict =
      async_rmf_kernel.apply_rmf_task_submission_result(
          async_rmf_order.order_id, changed_route_submission);
  assert(changed_route_conflict.status ==
         amr::RmfSubmissionApplyStatus::Conflict);

  auto legacy_submission = async_submission;
  legacy_submission.route_plan->lanes.front().max_speed = 0.81236;
  auto legacy_dispatch = async_outcome->dispatch;
  legacy_dispatch.route_segment.edges.front().max_speed = 0.8124;
  auto legacy_rmf_repositories = amr::make_in_memory_repositories();
  legacy_rmf_repositories.orders->save(legacy_dispatch.order);
  legacy_rmf_repositories.vehicles->save(legacy_dispatch.vehicle);
  legacy_rmf_repositories.dispatches->save_task_steps(
      legacy_dispatch.order.order_id, legacy_dispatch.task_steps);
  legacy_rmf_repositories.dispatches->save_dispatch_result(legacy_dispatch);
  assert(!legacy_rmf_repositories.dispatches
              ->find_rmf_submission_receipt(legacy_dispatch.order.order_id)
              .has_value());
  amr::KernelEngine legacy_rmf_kernel(
      legacy_rmf_repositories,
      amr::FileVdaOrderPublisher("kernel-legacy-rmf-test-outbox"));
  const auto legacy_replay =
      legacy_rmf_kernel.apply_rmf_task_submission_result(
          legacy_dispatch.order.order_id, legacy_submission);
  assert(legacy_replay.status == amr::RmfSubmissionApplyStatus::Applied);
  assert(legacy_replay.replayed);
  assert(legacy_replay.outcome.has_value());
  const auto backfilled_legacy_receipt =
      legacy_rmf_repositories.dispatches->find_rmf_submission_receipt(
          legacy_dispatch.order.order_id);
  assert(backfilled_legacy_receipt.has_value());
  assert(backfilled_legacy_receipt->phase ==
         amr::RmfSubmissionReceiptPhase::Applied);

  const std::filesystem::path blocked_outbox =
      "kernel-publish-failure-test-blocker";
  std::filesystem::remove_all(blocked_outbox);
  {
    std::ofstream blocker(blocked_outbox);
    blocker << "not a directory";
  }
  auto publish_failure_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine publish_failure_kernel(
      publish_failure_repositories,
      amr::FileVdaOrderPublisher(blocked_outbox.string()));
  const auto publish_failure_order = publish_failure_kernel.create_order(
      {"WMS-TEST-RMF-PUBLISH-FAILURE-001", "WMS", "PICK-01", "DROP-01", 90});
  const auto publish_failure_request =
      publish_failure_kernel.begin_rmf_dispatch(publish_failure_order.order_id);
  assert(publish_failure_request.has_value());
  const auto publish_failure_submission = rmf_client.submit_task(
      *publish_failure_request, publish_failure_kernel.list_vehicles());
  bool publish_failed_after_commit = false;
  try {
    publish_failure_kernel.apply_rmf_task_submission_result(
        publish_failure_order.order_id, publish_failure_submission);
  } catch (const std::exception&) {
    publish_failed_after_commit = true;
  }
  assert(publish_failed_after_commit);
  assert(publish_failure_repositories.dispatches
             ->find_dispatch_result(publish_failure_order.order_id)
             .has_value());
  const auto committed_publish_receipt =
      publish_failure_repositories.dispatches->find_rmf_submission_receipt(
          publish_failure_order.order_id);
  assert(committed_publish_receipt.has_value());
  assert(committed_publish_receipt->phase ==
         amr::RmfSubmissionReceiptPhase::Applied);

  std::filesystem::remove(blocked_outbox);
  amr::KernelEngine recovered_publish_kernel(
      publish_failure_repositories,
      amr::FileVdaOrderPublisher("kernel-publish-recovery-test-outbox"));
  const auto recovered_publish =
      recovered_publish_kernel.apply_rmf_task_submission_result(
          publish_failure_order.order_id, publish_failure_submission);
  assert(recovered_publish.status == amr::RmfSubmissionApplyStatus::Applied);
  assert(recovered_publish.replayed);
  assert(recovered_publish.outcome.has_value());
  assert(std::filesystem::is_regular_file(
      recovered_publish.outcome->publish.target));

  amr::KernelEngine mismatched_rmf_kernel(
      amr::FileVdaOrderPublisher("kernel-mismatched-rmf-test-outbox"));
  const auto mismatched_order = mismatched_rmf_kernel.create_order(
      {"WMS-TEST-MISMATCHED-RMF-001", "WMS", "PICK-01", "DROP-01", 90});
  const auto mismatched_request =
      mismatched_rmf_kernel.begin_rmf_dispatch(mismatched_order.order_id);
  assert(mismatched_request.has_value());
  auto mismatched_submission = rmf_client.submit_task(
      *mismatched_request, mismatched_rmf_kernel.list_vehicles());
  mismatched_submission.route_plan->order_id = "to_wrong";
  assert(!mismatched_rmf_kernel.apply_rmf_task_submission(
      mismatched_order.order_id, mismatched_submission));
  const auto rejected_mismatch =
      mismatched_rmf_kernel.get_order(mismatched_order.order_id);
  assert(rejected_mismatch.has_value());
  assert(rejected_mismatch->status ==
         amr::TransportOrderStatus::ManualRequired);
  assert(rejected_mismatch->current_step == "RMF_ROUTE_IDENTITY_MISMATCH");

  amr::KernelEngine invalid_topology_rmf_kernel(
      amr::FileVdaOrderPublisher("kernel-invalid-topology-rmf-test-outbox"));
  const auto invalid_topology_order = invalid_topology_rmf_kernel.create_order(
      {"WMS-TEST-INVALID-TOPOLOGY-RMF-001", "WMS", "PICK-01", "DROP-01", 90});
  const auto invalid_topology_request =
      invalid_topology_rmf_kernel.begin_rmf_dispatch(
          invalid_topology_order.order_id);
  assert(invalid_topology_request.has_value());
  auto invalid_topology_submission = rmf_client.submit_task(
      *invalid_topology_request, invalid_topology_rmf_kernel.list_vehicles());
  invalid_topology_submission.route_plan->lanes.front().end_vda_node_id =
      "N-DROP-01";
  assert(!invalid_topology_rmf_kernel.apply_rmf_task_submission(
      invalid_topology_order.order_id, invalid_topology_submission));
  const auto rejected_topology =
      invalid_topology_rmf_kernel.get_order(invalid_topology_order.order_id);
  assert(rejected_topology.has_value());
  assert(rejected_topology->status ==
         amr::TransportOrderStatus::ManualRequired);
  assert(rejected_topology->current_step == "RMF_ROUTE_TOPOLOGY_INVALID");

  amr::KernelEngine rmf_failure_kernel(
      amr::FileVdaOrderPublisher("kernel-rmf-failure-test-outbox"));
  auto unavailable_vehicle = rmf_failure_kernel.get_vehicle("sim_amr_001");
  assert(unavailable_vehicle.has_value());
  unavailable_vehicle->status = amr::VehicleStatus::Offline;
  unavailable_vehicle->connection_status = amr::ConnectionStatus::Offline;
  rmf_failure_kernel.register_vehicle(*unavailable_vehicle);
  const auto rmf_failure_order = rmf_failure_kernel.create_order(
      {"WMS-TEST-RMF-FAIL-001", "WMS", "PICK-01", "DROP-01", 90});
  const auto rmf_failure_outcome = rmf_failure_kernel.dispatch_order_via_rmf(
      rmf_failure_order.order_id, kernel_rmf_client);
  assert(!rmf_failure_outcome.has_value());
  const auto manual_after_rmf_failure =
      rmf_failure_kernel.get_order(rmf_failure_order.order_id);
  assert(manual_after_rmf_failure.has_value());
  assert(manual_after_rmf_failure->status ==
         amr::TransportOrderStatus::ManualRequired);

  amr::KernelEngine control_kernel(
      amr::FileVdaOrderPublisher("kernel-control-test-outbox"));
  auto spare_vehicle = amr::make_demo_vehicle();
  spare_vehicle.vehicle_id = "sim_amr_002";
  spare_vehicle.code = "SIM-AMR-002";
  spare_vehicle.serial_number = "sim-002";
  control_kernel.register_vehicle(spare_vehicle);

  const auto control_order = control_kernel.create_order(
      {"WMS-TEST-CTRL-001", "WMS", "PICK-01", "DROP-01", 80});
  const auto control_outcome =
      control_kernel.dispatch_order(control_order.order_id);
  assert(control_outcome.has_value());

  const auto paused = control_kernel.pause_order(control_order.order_id);
  assert(paused.has_value());
  assert(paused->status == amr::TransportOrderStatus::Paused);
  const auto paused_vehicle = control_kernel.get_vehicle("sim_amr_001");
  assert(paused_vehicle.has_value());
  assert(paused_vehicle->status == amr::VehicleStatus::Paused);

  const auto resumed = control_kernel.resume_order(control_order.order_id);
  assert(resumed.has_value());
  assert(resumed->status == amr::TransportOrderStatus::Assigned);
  const auto resumed_vehicle = control_kernel.get_vehicle("sim_amr_001");
  assert(resumed_vehicle.has_value());
  assert(resumed_vehicle->status == amr::VehicleStatus::Executing);

  const auto assert_resume_requires_current_assigned_vehicle =
      [](const std::string& tag, const bool missing_assigned_vehicle) {
        auto repositories = amr::make_in_memory_repositories();
        amr::KernelEngine kernel(
            repositories,
            amr::FileVdaOrderPublisher(
                "kernel-resume-ownership-" + tag + "-outbox"),
            true);
        const auto order = kernel.create_order(
            {"WMS-TEST-RESUME-OWNERSHIP-" + tag, "WMS", "PICK-01",
             "DROP-01", 80});
        const auto dispatch =
            kernel.dispatch_order(order.order_id, "sim_amr_001");
        assert(dispatch.has_value());
        const auto paused_order = kernel.pause_order(order.order_id);
        assert(paused_order.has_value());
        assert(paused_order->status == amr::TransportOrderStatus::Paused);

        std::string expected_assigned_vehicle_id = "sim_amr_001";
        std::string expected_vehicle_order_id = order.order_id;
        if (missing_assigned_vehicle) {
          auto missing_vehicle_order =
              repositories.orders->find_by_id(order.order_id);
          assert(missing_vehicle_order.has_value());
          expected_assigned_vehicle_id = "sim_amr_missing_resume_vehicle";
          missing_vehicle_order->assigned_vehicle_id =
              expected_assigned_vehicle_id;
          repositories.orders->save(*missing_vehicle_order);
        } else {
          auto mismatched_vehicle =
              repositories.vehicles->find_by_id("sim_amr_001");
          assert(mismatched_vehicle.has_value());
          expected_vehicle_order_id = "to_other_resume_order";
          mismatched_vehicle->current_order_id = expected_vehicle_order_id;
          repositories.vehicles->save(*mismatched_vehicle);
        }

        const auto resume_result = kernel.resume_order(order.order_id);
        assert(resume_result.has_value());
        assert(resume_result->status ==
               amr::TransportOrderStatus::ManualRequired);
        assert(resume_result->assigned_vehicle_id ==
               expected_assigned_vehicle_id);
        const auto persisted_order = kernel.get_order(order.order_id);
        assert(persisted_order.has_value());
        assert(persisted_order->status ==
               amr::TransportOrderStatus::ManualRequired);
        assert(persisted_order->assigned_vehicle_id ==
               expected_assigned_vehicle_id);
        const auto persisted_dispatch =
            repositories.dispatches->find_dispatch_result(order.order_id);
        assert(persisted_dispatch.has_value());
        assert(persisted_dispatch->order.status ==
               amr::TransportOrderStatus::ManualRequired);
        assert(persisted_dispatch->order.assigned_vehicle_id ==
               expected_assigned_vehicle_id);
        const auto vehicle_after_resume =
            kernel.get_vehicle("sim_amr_001");
        assert(vehicle_after_resume.has_value());
        assert(vehicle_after_resume->status == amr::VehicleStatus::Paused);
        assert(vehicle_after_resume->current_order_id ==
               expected_vehicle_order_id);
      };
  assert_resume_requires_current_assigned_vehicle("MISSING", true);
  assert_resume_requires_current_assigned_vehicle("MISMATCH", false);

  const auto recovering =
      control_kernel.report_order_failure(control_order.order_id, "PATH_BLOCKED");
  assert(recovering.has_value());
  assert(recovering->status == amr::TransportOrderStatus::Recovering);

  const auto reassigned =
      control_kernel.reassign_order(control_order.order_id, "sim_amr_002");
  assert(reassigned.has_value());
  assert(reassigned->dispatch.order.assigned_vehicle_id == "sim_amr_002");
  const auto released_primary = control_kernel.get_vehicle("sim_amr_001");
  assert(released_primary.has_value());
  assert(released_primary->status == amr::VehicleStatus::Idle);

  const auto offline = control_kernel.report_vehicle_offline("sim_amr_002");
  assert(offline.has_value());
  assert(offline->status == amr::VehicleStatus::Offline);
  assert(offline->connection_status == amr::ConnectionStatus::Offline);
  const auto recovering_after_offline =
      control_kernel.get_order(control_order.order_id);
  assert(recovering_after_offline.has_value());
  assert(recovering_after_offline->status ==
         amr::TransportOrderStatus::Recovering);
  assert(recovering_after_offline->assigned_vehicle_id.empty());

  const auto reassigned_after_offline =
      control_kernel.reassign_order(control_order.order_id, "sim_amr_001");
  assert(reassigned_after_offline.has_value());
  assert(reassigned_after_offline->dispatch.order.assigned_vehicle_id ==
         "sim_amr_001");

  const auto canceled = control_kernel.cancel_order(control_order.order_id);
  assert(canceled.has_value());
  assert(canceled->status == amr::TransportOrderStatus::Canceled);
  assert(canceled->assigned_vehicle_id.empty());
  const auto vehicle_after_cancel = control_kernel.get_vehicle("sim_amr_001");
  assert(vehicle_after_cancel.has_value());
  assert(vehicle_after_cancel->status == amr::VehicleStatus::Idle);

  // Durable cancellation keeps an assignment until the exact VDA5050
  // cancelOrder acknowledgement reaches a terminal state.
  auto immediate_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine immediate_cancel_kernel(
      immediate_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-immediate-cancel-test-outbox"), true);
  const auto immediate_cancel_order = immediate_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-IMMEDIATE", "WMS", "PICK-01", "DROP-01", 80});
  const auto immediate_cancel =
      immediate_cancel_kernel.request_order_cancel(
          immediate_cancel_order.order_id);
  assert(immediate_cancel.status == amr::KernelCancelRequestStatus::Accepted);
  assert(immediate_cancel.order->status ==
         amr::TransportOrderStatus::Canceled);
  assert(!immediate_cancel.publish.has_value());
  assert(!immediate_cancel.action_id.empty());
  const auto immediate_cancel_replay =
      immediate_cancel_kernel.request_order_cancel(
          immediate_cancel_order.order_id);
  assert(immediate_cancel_replay.status ==
         amr::KernelCancelRequestStatus::Accepted);
  assert(immediate_cancel_replay.idempotent_replay);
  assert(immediate_cancel_replay.action_id == immediate_cancel.action_id);

  auto pending_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine pending_cancel_kernel(
      pending_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-pending-cancel-test-outbox"), true);
  const auto pending_cancel_order = pending_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-PENDING", "WMS", "PICK-01", "DROP-01", 80});
  assert(pending_cancel_kernel.dispatch_order(pending_cancel_order.order_id));
  auto pending_cancel_loaded_vehicle =
      pending_cancel_repositories.vehicles->find_by_id("sim_amr_001");
  assert(pending_cancel_loaded_vehicle.has_value());
  pending_cancel_loaded_vehicle->loaded = true;
  pending_cancel_repositories.vehicles->save(*pending_cancel_loaded_vehicle);
  const auto pending_cancel = pending_cancel_kernel.request_order_cancel(
      pending_cancel_order.order_id);
  assert(pending_cancel.status == amr::KernelCancelRequestStatus::Accepted);
  assert(pending_cancel.order->status == amr::TransportOrderStatus::Canceled);
  assert(!pending_cancel.publish.has_value());
  const auto pending_cancel_messages = pending_cancel_repositories.outbox->list();
  assert(pending_cancel_messages.size() == 1);
  assert(pending_cancel_messages.front().status ==
         amr::Vda5050OutboxStatus::Superseded);
  const auto pending_cancel_command =
      pending_cancel_repositories.control_commands->find_by_order_and_type(
          pending_cancel_order.order_id,
          amr::ControlCommandType::CancelOrder);
  assert(pending_cancel_command.has_value());
  assert(pending_cancel_command->status ==
         amr::ControlCommandStatus::Finished);
  const auto pending_cancel_vehicle =
      pending_cancel_kernel.get_vehicle("sim_amr_001");
  assert(pending_cancel_vehicle.has_value());
  assert(pending_cancel_vehicle->loaded);
  assert(pending_cancel_vehicle->status ==
         amr::VehicleStatus::ManualRequired);
  assert(pending_cancel_vehicle->current_order_id.empty());

  // Upgrading an already assigned aggregate without any transactional ORDER
  // history must not reinterpret missing evidence as proof that the vehicle
  // never received a command.
  const std::filesystem::path missing_history_file_outbox =
      "kernel-missing-outbox-history-test-outbox";
  std::filesystem::remove_all(missing_history_file_outbox);
  auto missing_history_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine legacy_missing_history_kernel(
      missing_history_repositories,
      amr::FileVdaOrderPublisher(missing_history_file_outbox.string()), false);
  auto missing_history_spare = amr::make_demo_vehicle();
  missing_history_spare.vehicle_id = "sim_amr_002";
  missing_history_spare.code = "SIM-AMR-002";
  missing_history_spare.serial_number = "sim-002";
  legacy_missing_history_kernel.register_vehicle(missing_history_spare);
  const auto missing_history_order =
      legacy_missing_history_kernel.create_order(
          {"WMS-TEST-DURABLE-CANCEL-MISSING-HISTORY", "WMS", "PICK-01",
           "DROP-01", 80});
  assert(legacy_missing_history_kernel.dispatch_order(
      missing_history_order.order_id));
  assert(missing_history_repositories.outbox->list().empty());
  amr::KernelEngine upgraded_missing_history_kernel(
      missing_history_repositories,
      amr::FileVdaOrderPublisher(missing_history_file_outbox.string()), true);
  const auto missing_history_cancel =
      upgraded_missing_history_kernel.request_order_cancel(
          missing_history_order.order_id);
  assert(missing_history_cancel.status ==
         amr::KernelCancelRequestStatus::Inconsistent);
  assert(missing_history_cancel.reason_code ==
         "VDA5050_OUTBOX_HISTORY_NOT_FOUND");
  assert(upgraded_missing_history_kernel
             .get_order(missing_history_order.order_id)
             ->status == amr::TransportOrderStatus::Assigned);
  assert(upgraded_missing_history_kernel.get_vehicle("sim_amr_001")
             ->current_order_id == missing_history_order.order_id);
  assert(!missing_history_repositories.control_commands
              ->find_by_order_and_type(
                  missing_history_order.order_id,
                  amr::ControlCommandType::CancelOrder)
              .has_value());
  assert(upgraded_missing_history_kernel
             .report_order_failure(missing_history_order.order_id,
                                   "REASSIGN_WITHOUT_OUTBOX_HISTORY")
             .has_value());
  assert(!upgraded_missing_history_kernel.reassign_order(
      missing_history_order.order_id, "sim_amr_002"));
  const auto missing_history_after_reassign =
      upgraded_missing_history_kernel.get_order(
          missing_history_order.order_id);
  assert(missing_history_after_reassign.has_value());
  assert(missing_history_after_reassign->status ==
         amr::TransportOrderStatus::Recovering);
  assert(missing_history_after_reassign->assigned_vehicle_id ==
         "sim_amr_001");
  assert(upgraded_missing_history_kernel.get_vehicle("sim_amr_001")
             ->current_order_id == missing_history_order.order_id);
  assert(upgraded_missing_history_kernel.get_vehicle("sim_amr_002")
             ->current_order_id.empty());
  assert(missing_history_repositories.outbox->list().empty());
  std::filesystem::remove_all(missing_history_file_outbox);

  auto in_flight_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine in_flight_cancel_kernel(
      in_flight_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-in-flight-cancel-test-outbox"), true);
  const auto in_flight_cancel_order = in_flight_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-IN-FLIGHT", "WMS", "PICK-01", "DROP-01", 80});
  assert(in_flight_cancel_kernel.dispatch_order(in_flight_cancel_order.order_id));
  const auto in_flight_claim =
      in_flight_cancel_repositories.outbox->claim_next("cancel-owner", 30);
  assert(in_flight_claim.has_value());
  const auto in_flight_cancel = in_flight_cancel_kernel.request_order_cancel(
      in_flight_cancel_order.order_id);
  assert(in_flight_cancel.status == amr::KernelCancelRequestStatus::Conflict);
  assert(in_flight_cancel.reason_code ==
         "VDA5050_OUTBOX_DELIVERY_UNCERTAIN");
  assert(in_flight_cancel_kernel.get_order(in_flight_cancel_order.order_id)
             ->status == amr::TransportOrderStatus::Assigned);
  assert(!in_flight_cancel_repositories.control_commands
              ->find_by_order_and_type(in_flight_cancel_order.order_id,
                                       amr::ControlCommandType::CancelOrder)
              .has_value());

  auto attempted_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine attempted_cancel_kernel(
      attempted_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-attempted-cancel-test-outbox"), true);
  const auto attempted_cancel_order = attempted_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-ATTEMPTED", "WMS", "PICK-01", "DROP-01", 80});
  assert(attempted_cancel_kernel.dispatch_order(
      attempted_cancel_order.order_id));
  const auto attempted_order_claim =
      attempted_cancel_repositories.outbox->claim_next(
          "attempted-cancel-owner", 30);
  assert(attempted_order_claim.has_value());
  const auto attempted_order_pending =
      attempted_cancel_repositories.outbox->mark_failed(
          attempted_order_claim->message_id, "attempted-cancel-owner",
          attempted_order_claim->claim_token, "PUBACK_TIMEOUT", 0, 3);
  assert(attempted_order_pending.has_value());
  assert(attempted_order_pending->status ==
         amr::Vda5050OutboxStatus::Pending);
  assert(attempted_order_pending->attempt_count == 1);
  const auto attempted_cancel = attempted_cancel_kernel.request_order_cancel(
      attempted_cancel_order.order_id);
  assert(attempted_cancel.status ==
         amr::KernelCancelRequestStatus::Conflict);
  assert(attempted_cancel.reason_code ==
         "VDA5050_OUTBOX_DELIVERY_UNCERTAIN");
  assert(attempted_cancel_kernel.get_order(attempted_cancel_order.order_id)
             ->status == amr::TransportOrderStatus::Assigned);
  assert(attempted_cancel_repositories.outbox
             ->find_by_id(attempted_order_pending->message_id)
             ->status == amr::Vda5050OutboxStatus::Pending);
  assert(!attempted_cancel_repositories.control_commands
              ->find_by_order_and_type(
                  attempted_cancel_order.order_id,
                  amr::ControlCommandType::CancelOrder)
              .has_value());

  auto durable_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine durable_cancel_kernel(
      durable_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-durable-cancel-test-outbox"), true);
  auto durable_cancel_spare = amr::make_demo_vehicle();
  durable_cancel_spare.vehicle_id = "sim_amr_cancel_spare";
  durable_cancel_spare.code = "SIM-AMR-CANCEL-SPARE";
  durable_cancel_spare.serial_number = "sim-cancel-spare";
  durable_cancel_kernel.register_vehicle(durable_cancel_spare);
  const auto durable_cancel_order = durable_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-FINISHED", "WMS", "PICK-01", "DROP-01", 80});
  const auto durable_cancel_dispatch =
      durable_cancel_kernel.dispatch_order(durable_cancel_order.order_id);
  assert(durable_cancel_dispatch.has_value());
  const auto durable_order_claim =
      durable_cancel_repositories.outbox->claim_next("cancel-publisher", 30);
  assert(durable_order_claim.has_value());
  assert(durable_cancel_repositories.outbox
             ->mark_published(durable_order_claim->message_id,
                              "cancel-publisher",
                              durable_order_claim->claim_token)
             .has_value());
  const auto durable_cancel = durable_cancel_kernel.request_order_cancel(
      durable_cancel_order.order_id);
  assert(durable_cancel.status == amr::KernelCancelRequestStatus::Accepted);
  assert(durable_cancel.order->status ==
         amr::TransportOrderStatus::CancelRequested);
  assert(durable_cancel.order->assigned_vehicle_id == "sim_amr_001");
  assert(durable_cancel.publish.has_value());
  assert(durable_cancel.publish->topic.find("/instantActions") !=
         std::string::npos);
  const auto durable_cancel_command =
      durable_cancel_repositories.control_commands->find_by_order_and_type(
          durable_cancel_order.order_id,
          amr::ControlCommandType::CancelOrder);
  assert(durable_cancel_command.has_value());
  assert(durable_cancel_command->status ==
         amr::ControlCommandStatus::Requested);
  auto durable_cancel_messages = durable_cancel_repositories.outbox->list();
  const auto durable_control_message = std::find_if(
      durable_cancel_messages.begin(), durable_cancel_messages.end(),
      [](const auto& message) {
        return message.message_type == "INSTANT_ACTION";
      });
  assert(durable_control_message != durable_cancel_messages.end());
  assert(durable_control_message->control_command_id ==
         durable_cancel_command->command_id);
  assert(durable_control_message->payload.find("\"actionType\":\"cancelOrder\"") !=
         std::string::npos);
  assert(durable_control_message->payload.find("\"blockingType\":\"NONE\"") !=
         std::string::npos);
  assert(durable_control_message->payload.find(
             "\"actionParameters\":[{\"key\":\"orderId\",\"value\":\"" +
             durable_cancel_command->vda_order_id + "\"}]") !=
         std::string::npos);
  assert(durable_control_message->payload.find("\"instantActions\"") ==
         std::string::npos);
  assert(durable_control_message->payload.find(durable_cancel.action_id) !=
         std::string::npos);
  assert(durable_cancel_repositories.outbox
      ->supersede_unpublished_for_order(durable_cancel_order.order_id));
  const auto control_after_order_supersede =
      durable_cancel_repositories.outbox->find_by_id(
          durable_control_message->message_id);
  assert(control_after_order_supersede.has_value());
  assert(control_after_order_supersede->status ==
         amr::Vda5050OutboxStatus::Pending);
  const auto durable_cancel_replay =
      durable_cancel_kernel.request_order_cancel(durable_cancel_order.order_id);
  assert(durable_cancel_replay.idempotent_replay);
  assert(durable_cancel_replay.action_id == durable_cancel.action_id);
  assert(durable_cancel_replay.publish->message_id ==
         durable_cancel.publish->message_id);
  const auto claimed_cancel_delivery =
      durable_cancel_repositories.outbox->claim_next(
          "cancel-control-publisher", 30);
  assert(claimed_cancel_delivery.has_value());
  assert(claimed_cancel_delivery->message_id ==
         durable_control_message->message_id);
  assert(claimed_cancel_delivery->status ==
         amr::Vda5050OutboxStatus::InFlight);

  // Once cancellation wins control ownership, parallel control and recovery
  // requests must be harmless no-ops until the matching vehicle ACK arrives.
  assert(durable_cancel_kernel.pause_order(durable_cancel_order.order_id)
             ->status == amr::TransportOrderStatus::CancelRequested);
  assert(durable_cancel_kernel
             .report_order_failure(durable_cancel_order.order_id,
                                   "SHOULD_NOT_OVERRIDE_CANCEL")
             ->status == amr::TransportOrderStatus::CancelRequested);
  assert(durable_cancel_kernel.pause_vehicle("sim_amr_001")->status ==
         amr::VehicleStatus::Executing);
  assert(durable_cancel_kernel.manual_release_vehicle("sim_amr_001")->status ==
         amr::VehicleStatus::Executing);
  assert(!durable_cancel_kernel.begin_rmf_dispatch(
      durable_cancel_order.order_id));
  assert(!durable_cancel_kernel.dispatch_order(
      durable_cancel_order.order_id, durable_cancel_spare.vehicle_id));

  auto no_ack_final_state = amr::build_mock_completed_state(
      durable_cancel_dispatch->dispatch.route_segment);
  assert(!durable_cancel_kernel.apply_vda_state(no_ack_final_state));
  assert(durable_cancel_kernel.get_order(durable_cancel_order.order_id)->status ==
         amr::TransportOrderStatus::CancelRequested);
  auto wrong_cancel_ack = no_ack_final_state;
  wrong_cancel_ack.instant_action_states = {
      {"wrong-action-id", "cancelOrder", "FINISHED"}};
  assert(!durable_cancel_kernel.apply_vda_state(wrong_cancel_ack));
  assert(durable_cancel_kernel.get_order(durable_cancel_order.order_id)->status ==
         amr::TransportOrderStatus::CancelRequested);
  auto wrong_cancel_type = no_ack_final_state;
  wrong_cancel_type.instant_action_states = {
      {durable_cancel.action_id, "startPause", "FINISHED"}};
  assert(!durable_cancel_kernel.apply_vda_state(wrong_cancel_type));
  assert(durable_cancel_kernel.get_order(durable_cancel_order.order_id)->status ==
         amr::TransportOrderStatus::CancelRequested);
  auto cancel_error_without_action = no_ack_final_state;
  cancel_error_without_action.has_errors = true;
  cancel_error_without_action.error_types = {"VEHICLE_ERROR"};
  const auto cancel_error_without_action_result =
      amr::apply_vda5050_inbound_to_kernel(
          durable_cancel_kernel,
          amr::Vda5050InboundMessage{
              amr::Vda5050InboundChannel::State,
              cancel_error_without_action.manufacturer,
              cancel_error_without_action.serial_number,
              amr::vda_state_topic(
                  cancel_error_without_action.manufacturer,
                  cancel_error_without_action.serial_number),
              amr::build_vda5050_state_json(cancel_error_without_action),
          });
  assert(cancel_error_without_action_result.applied);
  assert(cancel_error_without_action_result.task_failure_assessment.has_value());
  assert(cancel_error_without_action_result.task_failure_assessment->decision ==
         amr::TaskFailureDecision::ManualRequired);
  assert(cancel_error_without_action_result.reason ==
         "CANCEL_ACKNOWLEDGEMENT_PENDING");
  assert(cancel_error_without_action_result.order->status ==
         amr::TransportOrderStatus::CancelRequested);
  assert(cancel_error_without_action_result.vehicle->status ==
         amr::VehicleStatus::ManualRequired);
  auto inconsistent_cancel_order =
      durable_cancel_repositories.orders->find_by_id(
          durable_cancel_order.order_id);
  assert(inconsistent_cancel_order.has_value());
  inconsistent_cancel_order->status = amr::TransportOrderStatus::Assigned;
  inconsistent_cancel_order->current_step = "STALE_EXECUTION_STATE";
  durable_cancel_repositories.orders->save(*inconsistent_cancel_order);
  auto inconsistent_cancel_dispatch =
      durable_cancel_repositories.dispatches->find_dispatch_result(
          durable_cancel_order.order_id);
  assert(inconsistent_cancel_dispatch.has_value());
  inconsistent_cancel_dispatch->order = *inconsistent_cancel_order;
  durable_cancel_repositories.dispatches->save_dispatch_result(
      *inconsistent_cancel_dispatch);
  auto cancel_running = no_ack_final_state;
  cancel_running.instant_action_states = {
      {durable_cancel.action_id, "cancelOrder", "RUNNING"}};
  const auto cancel_still_pending =
      durable_cancel_kernel.apply_vda_state(cancel_running);
  assert(cancel_still_pending.has_value());
  assert(cancel_still_pending->status ==
         amr::TransportOrderStatus::CancelRequested);
  auto cancel_error_race = cancel_running;
  cancel_error_race.has_errors = true;
  cancel_error_race.error_types = {"VEHICLE_ERROR"};
  const auto cancel_error_while_running =
      durable_cancel_kernel.apply_vda_state(cancel_error_race);
  assert(cancel_error_while_running.has_value());
  assert(cancel_error_while_running->status ==
         amr::TransportOrderStatus::CancelRequested);
  const auto vehicle_after_cancel_error =
      durable_cancel_kernel.get_vehicle("sim_amr_001");
  assert(vehicle_after_cancel_error->status ==
         amr::VehicleStatus::ManualRequired);
  assert(vehicle_after_cancel_error->current_order_id ==
         durable_cancel_order.order_id);
  assert(!durable_cancel_kernel.reassign_order(
      durable_cancel_order.order_id, durable_cancel_spare.vehicle_id));

  const auto unstable_while_canceling =
      durable_cancel_kernel.mark_vehicle_unstable("sim_amr_001");
  assert(unstable_while_canceling->connection_status ==
         amr::ConnectionStatus::Unstable);
  assert(durable_cancel_kernel.get_order(durable_cancel_order.order_id)
             ->current_step == "CANCEL_REQUESTED");
  const auto offline_while_canceling =
      durable_cancel_kernel.report_vehicle_offline("sim_amr_001");
  assert(offline_while_canceling->status == amr::VehicleStatus::Offline);
  assert(offline_while_canceling->current_order_id ==
         durable_cancel_order.order_id);
  const auto cancel_order_while_offline =
      durable_cancel_kernel.get_order(durable_cancel_order.order_id);
  assert(cancel_order_while_offline->status ==
         amr::TransportOrderStatus::CancelRequested);
  assert(cancel_order_while_offline->assigned_vehicle_id == "sim_amr_001");

  const auto cancel_reconnect = amr::apply_vda5050_inbound_to_kernel(
      durable_cancel_kernel,
      amr::Vda5050InboundMessage{
          amr::Vda5050InboundChannel::State,
          no_ack_final_state.manufacturer,
          no_ack_final_state.serial_number,
          amr::vda_state_topic(no_ack_final_state.manufacturer,
                               no_ack_final_state.serial_number),
          amr::build_vda5050_state_json(no_ack_final_state),
      });
  assert(cancel_reconnect.applied);
  assert(cancel_reconnect.reason ==
         "RECONNECT_CANCEL_ACKNOWLEDGEMENT_PENDING");
  assert(cancel_reconnect.order->status ==
         amr::TransportOrderStatus::CancelRequested);
  assert(cancel_reconnect.vehicle->connection_status ==
         amr::ConnectionStatus::Online);

  // Go offline once more to prove a terminal action ACK bypasses generic
  // reconnect recovery and closes the cancel aggregate immediately.
  assert(durable_cancel_kernel.report_vehicle_offline("sim_amr_001"));
  auto cancel_finished = no_ack_final_state;
  cancel_finished.instant_action_states = {
      {durable_cancel.action_id, "", "FINISHED"}};
  const auto cancel_finished_inbound = amr::apply_vda5050_inbound_to_kernel(
      durable_cancel_kernel,
      amr::Vda5050InboundMessage{
          amr::Vda5050InboundChannel::State,
          cancel_finished.manufacturer,
          cancel_finished.serial_number,
          amr::vda_state_topic(cancel_finished.manufacturer,
                               cancel_finished.serial_number),
          amr::build_vda5050_state_json(cancel_finished),
      });
  assert(cancel_finished_inbound.applied);
  const auto canceled_after_ack =
      durable_cancel_kernel.get_order(durable_cancel_order.order_id);
  assert(canceled_after_ack.has_value());
  assert(canceled_after_ack->status == amr::TransportOrderStatus::Canceled);
  assert(canceled_after_ack->assigned_vehicle_id.empty());
  const auto durable_vehicle_after_cancel =
      durable_cancel_kernel.get_vehicle("sim_amr_001");
  assert(durable_vehicle_after_cancel->status == amr::VehicleStatus::Idle);
  assert(durable_vehicle_after_cancel->current_order_id.empty());

  // Once the durable command is terminal, a later error state without the
  // cancel action may quarantine the now-idle vehicle, but it must never
  // resurrect ownership of the canceled order.
  auto terminal_cancel_error_without_action = no_ack_final_state;
  terminal_cancel_error_without_action.has_errors = true;
  terminal_cancel_error_without_action.error_types = {"VEHICLE_ERROR"};
  terminal_cancel_error_without_action.instant_action_states.clear();
  const auto terminal_cancel_error_result =
      amr::apply_vda5050_inbound_to_kernel(
          durable_cancel_kernel,
          amr::Vda5050InboundMessage{
              amr::Vda5050InboundChannel::State,
              terminal_cancel_error_without_action.manufacturer,
              terminal_cancel_error_without_action.serial_number,
              amr::vda_state_topic(
                  terminal_cancel_error_without_action.manufacturer,
                  terminal_cancel_error_without_action.serial_number),
              amr::build_vda5050_state_json(
                  terminal_cancel_error_without_action),
          });
  assert(terminal_cancel_error_result.applied);
  assert(terminal_cancel_error_result.order.has_value());
  assert(terminal_cancel_error_result.order->status ==
         amr::TransportOrderStatus::Canceled);
  assert(terminal_cancel_error_result.order->assigned_vehicle_id.empty());
  assert(terminal_cancel_error_result.vehicle.has_value());
  assert(terminal_cancel_error_result.vehicle->status ==
         amr::VehicleStatus::ManualRequired);
  assert(terminal_cancel_error_result.vehicle->current_order_id.empty());
  const auto finished_command_after_error =
      durable_cancel_kernel.get_cancel_command(durable_cancel_order.order_id);
  assert(finished_command_after_error.has_value());
  assert(finished_command_after_error->status ==
         amr::ControlCommandStatus::Finished);
  const auto settled_cancel_delivery =
      durable_cancel_repositories.outbox->find_by_id(
          durable_control_message->message_id);
  assert(settled_cancel_delivery.has_value());
  assert(settled_cancel_delivery->status ==
         amr::Vda5050OutboxStatus::Superseded);
  assert(settled_cancel_delivery->claimed_by.empty());
  assert(settled_cancel_delivery->claim_token.empty());
  assert(!durable_cancel_repositories.outbox
              ->mark_published(claimed_cancel_delivery->message_id,
                               "cancel-control-publisher",
                               claimed_cancel_delivery->claim_token)
              .has_value());
  for (const auto& step : durable_cancel_repositories.dispatches
                              ->find_task_steps(durable_cancel_order.order_id)) {
    assert(step.status == "SKIPPED");
  }
  assert(durable_cancel_kernel.report_vehicle_offline("sim_amr_001"));
  const auto finished_cancel_replay =
      amr::apply_vda5050_inbound_to_kernel(
          durable_cancel_kernel,
          amr::Vda5050InboundMessage{
              amr::Vda5050InboundChannel::State,
              cancel_finished.manufacturer,
              cancel_finished.serial_number,
              amr::vda_state_topic(cancel_finished.manufacturer,
                                   cancel_finished.serial_number),
              amr::build_vda5050_state_json(cancel_finished),
          });
  assert(finished_cancel_replay.applied);
  assert(finished_cancel_replay.order->status ==
         amr::TransportOrderStatus::Canceled);
  assert(finished_cancel_replay.vehicle->connection_status ==
         amr::ConnectionStatus::Online);
  assert(finished_cancel_replay.vehicle->status ==
         amr::VehicleStatus::Idle);
  assert(finished_cancel_replay.vehicle->current_order_id.empty());

  const auto order_after_settled_cancel = durable_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-NEXT", "WMS", "PICK-01", "DROP-01", 80});
  const auto dispatch_after_settled_cancel =
      durable_cancel_kernel.dispatch_order(
          order_after_settled_cancel.order_id, "sim_amr_001");
  assert(dispatch_after_settled_cancel.has_value());
  const auto claim_after_settled_cancel =
      durable_cancel_repositories.outbox->claim_next(
          "post-cancel-publisher", 30);
  assert(claim_after_settled_cancel.has_value());
  assert(claim_after_settled_cancel->order_id ==
         order_after_settled_cancel.order_id);
  assert(claim_after_settled_cancel->message_type == "ORDER");
  assert(durable_cancel_repositories.outbox
             ->mark_published(claim_after_settled_cancel->message_id,
                              "post-cancel-publisher",
                              claim_after_settled_cancel->claim_token)
             .has_value());
  assert(durable_cancel_kernel.report_vehicle_offline("sim_amr_001"));
  amr::VdaState state_with_historical_cancel;
  state_with_historical_cancel.manufacturer = "demo";
  state_with_historical_cancel.serial_number = "sim-001";
  state_with_historical_cancel.order_id =
      dispatch_after_settled_cancel->dispatch.route_segment.vda_order_id;
  state_with_historical_cancel.order_update_id =
      dispatch_after_settled_cancel->dispatch.route_segment.order_update_id;
  state_with_historical_cancel.last_node_id =
      dispatch_after_settled_cancel->dispatch.route_segment.nodes.front()
          .node_id;
  state_with_historical_cancel.last_node_sequence_id =
      dispatch_after_settled_cancel->dispatch.route_segment.nodes.front()
          .sequence_id;
  state_with_historical_cancel.instant_action_states = {
      {durable_cancel.action_id, "", "FINISHED"}};
  const auto historical_cancel_reconnect =
      amr::apply_vda5050_inbound_to_kernel(
          durable_cancel_kernel,
          amr::Vda5050InboundMessage{
              amr::Vda5050InboundChannel::State,
              state_with_historical_cancel.manufacturer,
              state_with_historical_cancel.serial_number,
              amr::vda_state_topic(
                  state_with_historical_cancel.manufacturer,
                  state_with_historical_cancel.serial_number),
              amr::build_vda5050_state_json(
                  state_with_historical_cancel),
          });
  assert(historical_cancel_reconnect.applied);
  assert(historical_cancel_reconnect.vehicle->connection_status ==
         amr::ConnectionStatus::Online);
  assert(historical_cancel_reconnect.order->order_id ==
         order_after_settled_cancel.order_id);
  assert(historical_cancel_reconnect.order->status ==
         amr::TransportOrderStatus::Assigned);
  const auto second_cancel_same_vehicle =
      durable_cancel_kernel.request_order_cancel(
          order_after_settled_cancel.order_id);
  assert(second_cancel_same_vehicle.status ==
         amr::KernelCancelRequestStatus::Accepted);
  const auto second_cancel_command =
      durable_cancel_repositories.control_commands->find_by_order_and_type(
          order_after_settled_cancel.order_id,
          amr::ControlCommandType::CancelOrder);
  assert(second_cancel_command.has_value());
  assert(second_cancel_command->header_id ==
         durable_cancel_command->header_id + 1);

  auto failed_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine failed_cancel_kernel(
      failed_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-failed-cancel-test-outbox"), true);
  const auto failed_cancel_order = failed_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-FAILED", "WMS", "PICK-01", "DROP-01", 80});
  const auto failed_cancel_dispatch =
      failed_cancel_kernel.dispatch_order(failed_cancel_order.order_id);
  assert(failed_cancel_dispatch.has_value());
  const auto failed_order_claim =
      failed_cancel_repositories.outbox->claim_next("failed-cancel-publisher", 30);
  assert(failed_order_claim.has_value());
  assert(failed_cancel_repositories.outbox
             ->mark_published(failed_order_claim->message_id,
                              "failed-cancel-publisher",
                              failed_order_claim->claim_token)
             .has_value());
  const auto failed_cancel = failed_cancel_kernel.request_order_cancel(
      failed_cancel_order.order_id);
  auto cancel_failed_state = amr::build_mock_completed_state(
      failed_cancel_dispatch->dispatch.route_segment);
  cancel_failed_state.instant_action_states = {
      {failed_cancel.action_id, "cancelOrder", "FAILED"}};
  const auto manual_after_cancel_failure =
      failed_cancel_kernel.apply_vda_state(cancel_failed_state);
  assert(manual_after_cancel_failure.has_value());
  assert(manual_after_cancel_failure->status ==
         amr::TransportOrderStatus::ManualRequired);
  assert(manual_after_cancel_failure->assigned_vehicle_id == "sim_amr_001");
  assert(failed_cancel_kernel.get_vehicle("sim_amr_001")->status ==
         amr::VehicleStatus::ManualRequired);
  const auto failed_control_command =
      failed_cancel_repositories.control_commands->find_by_order_and_type(
          failed_cancel_order.order_id,
          amr::ControlCommandType::CancelOrder);
  assert(failed_control_command->status == amr::ControlCommandStatus::Failed);
  assert(failed_cancel_kernel.pause_order(failed_cancel_order.order_id)
             ->status == amr::TransportOrderStatus::ManualRequired);
  assert(failed_cancel_kernel
             .report_order_failure(failed_cancel_order.order_id,
                                   "SHOULD_NOT_OVERRIDE_FAILED_CANCEL")
             ->status == amr::TransportOrderStatus::ManualRequired);
  assert(failed_cancel_kernel.pause_vehicle("sim_amr_001")->status ==
         amr::VehicleStatus::ManualRequired);
  assert(failed_cancel_kernel.manual_release_vehicle("sim_amr_001")->status ==
         amr::VehicleStatus::ManualRequired);
  assert(!failed_cancel_kernel.reassign_order(
      failed_cancel_order.order_id, "sim_amr_cancel_spare"));
  const auto offline_after_cancel_failure =
      failed_cancel_kernel.report_vehicle_offline("sim_amr_001");
  assert(offline_after_cancel_failure->status == amr::VehicleStatus::Offline);
  assert(offline_after_cancel_failure->current_order_id ==
         failed_cancel_order.order_id);
  assert(failed_cancel_kernel.get_order(failed_cancel_order.order_id)->status ==
         amr::TransportOrderStatus::ManualRequired);
  assert(failed_cancel_kernel.get_order(failed_cancel_order.order_id)
             ->assigned_vehicle_id == "sim_amr_001");
  const auto failed_cancel_replay =
      amr::apply_vda5050_inbound_to_kernel(
          failed_cancel_kernel,
          amr::Vda5050InboundMessage{
              amr::Vda5050InboundChannel::State,
              cancel_failed_state.manufacturer,
              cancel_failed_state.serial_number,
              amr::vda_state_topic(cancel_failed_state.manufacturer,
                                   cancel_failed_state.serial_number),
              amr::build_vda5050_state_json(cancel_failed_state),
          });
  assert(failed_cancel_replay.applied);
  assert(failed_cancel_replay.vehicle->connection_status ==
         amr::ConnectionStatus::Online);
  assert(failed_cancel_replay.vehicle->status ==
         amr::VehicleStatus::ManualRequired);
  assert(failed_cancel_replay.vehicle->current_order_id ==
         failed_cancel_order.order_id);
  assert(failed_cancel_kernel.report_vehicle_offline("sim_amr_001"));
  cancel_failed_state.instant_action_states.front().action_status = "FINISHED";
  const auto late_finished_after_failed =
      amr::apply_vda5050_inbound_to_kernel(
          failed_cancel_kernel,
          amr::Vda5050InboundMessage{
              amr::Vda5050InboundChannel::State,
              cancel_failed_state.manufacturer,
              cancel_failed_state.serial_number,
              amr::vda_state_topic(cancel_failed_state.manufacturer,
                                   cancel_failed_state.serial_number),
              amr::build_vda5050_state_json(cancel_failed_state),
          });
  assert(!late_finished_after_failed.applied);
  assert(failed_cancel_kernel.get_order(failed_cancel_order.order_id)->status ==
         amr::TransportOrderStatus::ManualRequired);
  assert(failed_cancel_kernel.get_vehicle("sim_amr_001")->current_order_id ==
         failed_cancel_order.order_id);

  // A successful cancel acknowledgement proves that motion stopped, not that
  // material vanished from the vehicle. Preserve custody and fence dispatch.
  auto loaded_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine loaded_cancel_kernel(
      loaded_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-loaded-cancel-test-outbox"), true);
  const auto loaded_cancel_order = loaded_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-LOADED", "WMS", "PICK-01", "DROP-01", 80});
  const auto loaded_cancel_dispatch =
      loaded_cancel_kernel.dispatch_order(loaded_cancel_order.order_id);
  assert(loaded_cancel_dispatch.has_value());
  const auto loaded_order_claim =
      loaded_cancel_repositories.outbox->claim_next(
          "loaded-cancel-publisher", 30);
  assert(loaded_order_claim.has_value());
  assert(loaded_cancel_repositories.outbox
             ->mark_published(loaded_order_claim->message_id,
                              "loaded-cancel-publisher",
                              loaded_order_claim->claim_token)
             .has_value());
  auto loaded_cancel_vehicle =
      loaded_cancel_repositories.vehicles->find_by_id("sim_amr_001");
  assert(loaded_cancel_vehicle.has_value());
  loaded_cancel_vehicle->loaded = true;
  loaded_cancel_repositories.vehicles->save(*loaded_cancel_vehicle);
  const auto loaded_cancel = loaded_cancel_kernel.request_order_cancel(
      loaded_cancel_order.order_id);
  auto loaded_cancel_finished = amr::build_mock_completed_state(
      loaded_cancel_dispatch->dispatch.route_segment);
  loaded_cancel_finished.instant_action_states = {
      {loaded_cancel.action_id, "cancelOrder", "FINISHED"}};
  const auto loaded_canceled =
      loaded_cancel_kernel.apply_vda_state(loaded_cancel_finished);
  assert(loaded_canceled.has_value());
  assert(loaded_canceled->status == amr::TransportOrderStatus::Canceled);
  const auto vehicle_with_material =
      loaded_cancel_kernel.get_vehicle("sim_amr_001");
  assert(vehicle_with_material->loaded);
  assert(vehicle_with_material->status ==
         amr::VehicleStatus::ManualRequired);
  assert(vehicle_with_material->current_order_id.empty());
  auto incorrectly_idle_loaded_vehicle = *vehicle_with_material;
  incorrectly_idle_loaded_vehicle.status = amr::VehicleStatus::Idle;
  loaded_cancel_repositories.vehicles->save(
      incorrectly_idle_loaded_vehicle);
  const auto loaded_followup_order = loaded_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-LOADED-NEXT", "WMS", "PICK-01", "DROP-01", 80});
  assert(!loaded_cancel_kernel.dispatch_order(
      loaded_followup_order.order_id, "sim_amr_001"));

  // A terminal cancel action accompanied by vehicle errors also cannot make
  // the vehicle dispatchable merely because the cancel itself finished.
  auto errored_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine errored_cancel_kernel(
      errored_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-errored-cancel-test-outbox"), true);
  const auto errored_cancel_order = errored_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-ERROR", "WMS", "PICK-01", "DROP-01", 80});
  const auto errored_cancel_dispatch =
      errored_cancel_kernel.dispatch_order(errored_cancel_order.order_id);
  assert(errored_cancel_dispatch.has_value());
  const auto errored_order_claim =
      errored_cancel_repositories.outbox->claim_next(
          "errored-cancel-publisher", 30);
  assert(errored_order_claim.has_value());
  assert(errored_cancel_repositories.outbox
             ->mark_published(errored_order_claim->message_id,
                              "errored-cancel-publisher",
                              errored_order_claim->claim_token)
             .has_value());
  const auto errored_cancel = errored_cancel_kernel.request_order_cancel(
      errored_cancel_order.order_id);
  auto errored_cancel_finished = amr::build_mock_completed_state(
      errored_cancel_dispatch->dispatch.route_segment);
  errored_cancel_finished.has_errors = true;
  errored_cancel_finished.error_types = {"EMERGENCY_STOP"};
  errored_cancel_finished.instant_action_states = {
      {errored_cancel.action_id, "cancelOrder", "FINISHED"}};
  const auto errored_canceled =
      errored_cancel_kernel.apply_vda_state(errored_cancel_finished);
  assert(errored_canceled.has_value());
  assert(errored_canceled->status == amr::TransportOrderStatus::Canceled);
  assert(errored_cancel_kernel.get_vehicle("sim_amr_001")->status ==
         amr::VehicleStatus::ManualRequired);

  auto progressive_cancel_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine progressive_cancel_kernel(
      progressive_cancel_repositories,
      amr::FileVdaOrderPublisher("kernel-progressive-cancel-test-outbox"), true);
  const auto progressive_cancel_order = progressive_cancel_kernel.create_order(
      {"WMS-TEST-DURABLE-CANCEL-PROGRESSIVE", "WMS", "PICK-01", "DROP-01", 80});
  const auto progressive_dispatch =
      progressive_cancel_kernel.dispatch_order(progressive_cancel_order.order_id);
  assert(progressive_dispatch.has_value());
  const auto first_progressive_claim =
      progressive_cancel_repositories.outbox->claim_next(
          "progressive-cancel-publisher", 30);
  assert(first_progressive_claim.has_value());
  assert(progressive_cancel_repositories.outbox
             ->mark_published(first_progressive_claim->message_id,
                              "progressive-cancel-publisher",
                              first_progressive_claim->claim_token)
             .has_value());
  auto aggregate_update = progressive_dispatch->dispatch;
  aggregate_update.route_segment.order_update_id =
      first_progressive_claim->vda_order_update_id + 1;
  aggregate_update.route_segment.segment_id += "_update_2";
  aggregate_update.vda_order_json =
      amr::build_vda5050_order_json(aggregate_update.route_segment);
  progressive_cancel_repositories.dispatches->save_dispatch_result(
      aggregate_update);
  auto pending_aggregate_message = *first_progressive_claim;
  pending_aggregate_message.message_id.clear();
  pending_aggregate_message.enqueue_sequence = 0;
  pending_aggregate_message.deduplication_key =
      amr::vda5050_outbox_deduplication_key(aggregate_update.route_segment);
  pending_aggregate_message.route_segment_id =
      aggregate_update.route_segment.segment_id;
  pending_aggregate_message.vda_order_update_id =
      aggregate_update.route_segment.order_update_id;
  pending_aggregate_message.payload = aggregate_update.vda_order_json;
  pending_aggregate_message.status = amr::Vda5050OutboxStatus::Pending;
  pending_aggregate_message.attempt_count = 0;
  pending_aggregate_message.claimed_by.clear();
  pending_aggregate_message.claim_token.clear();
  progressive_cancel_repositories.outbox->enqueue_order(
      pending_aggregate_message);
  const auto progressive_cancel =
      progressive_cancel_kernel.request_order_cancel(
          progressive_cancel_order.order_id);
  assert(progressive_cancel.status ==
         amr::KernelCancelRequestStatus::Accepted);
  const auto progressive_command =
      progressive_cancel_repositories.control_commands->find_by_order_and_type(
          progressive_cancel_order.order_id,
          amr::ControlCommandType::CancelOrder);
  assert(progressive_command.has_value());
  assert(progressive_command->vda_order_update_id ==
         first_progressive_claim->vda_order_update_id);
  auto progressive_ack = amr::build_mock_completed_state(
      aggregate_update.route_segment);
  progressive_ack.order_update_id =
      first_progressive_claim->vda_order_update_id;
  progressive_ack.instant_action_states = {
      {progressive_cancel.action_id, "cancelOrder", "FINISHED"}};
  const auto progressive_canceled =
      progressive_cancel_kernel.apply_vda_state(progressive_ack);
  assert(progressive_canceled.has_value());
  assert(progressive_canceled->status ==
         amr::TransportOrderStatus::Canceled);

  // Every competing control/recovery entry point locks the order before it
  // mutates the aggregate. The one-shot hook commits a durable cancel at the
  // exact lock boundary; each operation must then observe cancel ownership.
  assert_cancel_wins_at_order_lock(
      "PAUSE-ORDER",
      [](amr::KernelEngine& kernel, const amr::TransportOrder& order,
         const amr::KernelDispatchOutcome&) {
        assert(kernel.pause_order(order.order_id).has_value());
      });
  assert_cancel_wins_at_order_lock(
      "RESUME-ORDER",
      [](amr::KernelEngine& kernel, const amr::TransportOrder& order,
         const amr::KernelDispatchOutcome&) {
        assert(!kernel.resume_order(order.order_id).has_value());
      },
      [](amr::KernelEngine& kernel, const amr::TransportOrder& order,
         const amr::KernelDispatchOutcome&) {
        assert(kernel.pause_order(order.order_id).has_value());
      });
  assert_cancel_wins_at_order_lock(
      "REPORT-FAILURE",
      [](amr::KernelEngine& kernel, const amr::TransportOrder& order,
         const amr::KernelDispatchOutcome&) {
        assert(kernel.report_order_failure(order.order_id, "PATH_BLOCKED")
                   .has_value());
      });
  assert_cancel_wins_at_order_lock(
      "BEGIN-RMF",
      [](amr::KernelEngine& kernel, const amr::TransportOrder& order,
         const amr::KernelDispatchOutcome&) {
        assert(!kernel.begin_rmf_dispatch(order.order_id).has_value());
      });
  assert_cancel_wins_at_order_lock(
      "PAUSE-VEHICLE",
      [](amr::KernelEngine& kernel, const amr::TransportOrder&,
         const amr::KernelDispatchOutcome& dispatch) {
        assert(kernel.pause_vehicle(dispatch.dispatch.vehicle.vehicle_id)
                   .has_value());
      });
  assert_cancel_wins_at_order_lock(
      "UNSTABLE-VEHICLE",
      [](amr::KernelEngine& kernel, const amr::TransportOrder&,
         const amr::KernelDispatchOutcome& dispatch) {
        const auto vehicle =
            kernel.mark_vehicle_unstable(dispatch.dispatch.vehicle.vehicle_id);
        assert(vehicle.has_value());
        assert(vehicle->connection_status == amr::ConnectionStatus::Unstable);
      });
  assert_cancel_wins_at_order_lock(
      "OFFLINE-VEHICLE",
      [](amr::KernelEngine& kernel, const amr::TransportOrder&,
         const amr::KernelDispatchOutcome& dispatch) {
        const auto vehicle =
            kernel.report_vehicle_offline(dispatch.dispatch.vehicle.vehicle_id);
        assert(vehicle.has_value());
        assert(vehicle->connection_status == amr::ConnectionStatus::Offline);
      });
  assert_cancel_wins_at_order_lock(
      "MANUAL-RELEASE",
      [](amr::KernelEngine& kernel, const amr::TransportOrder&,
         const amr::KernelDispatchOutcome& dispatch) {
        assert(kernel
                   .manual_release_vehicle(
                       dispatch.dispatch.vehicle.vehicle_id)
                   .has_value());
      });
  assert_cancel_wins_at_order_lock(
      "RECONNECT",
      [](amr::KernelEngine& kernel, const amr::TransportOrder&,
         const amr::KernelDispatchOutcome& dispatch) {
        const auto state =
            amr::build_mock_completed_state(dispatch.dispatch.route_segment);
        const auto outcome = kernel.reconcile_reconnected_vehicle(state);
        assert(outcome.assessment.decision ==
               amr::ReconnectDecision::AutoResume);
        assert(outcome.assessment.reason ==
               "RECONNECT_CANCEL_ACKNOWLEDGEMENT_PENDING");
      });
  assert_cancel_wins_at_order_lock(
      "RECONNECT-WRONG-VEHICLE",
      [](amr::KernelEngine& kernel, const amr::TransportOrder&,
         const amr::KernelDispatchOutcome& dispatch) {
        auto state =
            amr::build_mock_completed_state(dispatch.dispatch.route_segment);
        state.serial_number = "sim-cancel-race-spare";
        const auto outcome = kernel.reconcile_reconnected_vehicle(state);
        assert(outcome.assessment.decision == amr::ReconnectDecision::Ignored);
        assert(outcome.assessment.reason ==
               "RECONNECT_CANCEL_STATE_NOT_CURRENT");
        assert(kernel.get_vehicle("sim_amr_cancel_race_spare")
                   ->current_order_id.empty());
      },
      [](amr::KernelEngine& kernel, const amr::TransportOrder&,
         const amr::KernelDispatchOutcome&) {
        auto spare = amr::make_demo_vehicle();
        spare.vehicle_id = "sim_amr_cancel_race_spare";
        spare.code = "SIM-AMR-CANCEL-RACE-SPARE";
        spare.serial_number = "sim-cancel-race-spare";
        kernel.register_vehicle(spare);
      });
  assert_cancel_wins_at_order_lock(
      "REGISTER-VEHICLE",
      [](amr::KernelEngine& kernel, const amr::TransportOrder&,
         const amr::KernelDispatchOutcome& dispatch) {
        auto vehicle =
            kernel.get_vehicle(dispatch.dispatch.vehicle.vehicle_id);
        assert(vehicle.has_value());
        vehicle->status = amr::VehicleStatus::Idle;
        kernel.register_vehicle(*vehicle);
      });

  // The Gateway can optimistically observe no cancel command, then race with
  // a cancel commit while reconnect takes the order lock. A stable actionId in
  // that same state frame must be recognized after the refresh and settle the
  // cancel instead of being downgraded to acknowledgement-pending.
  auto gateway_cancel_race_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine gateway_cancel_race_setup(
      gateway_cancel_race_repositories,
      amr::FileVdaOrderPublisher("kernel-gateway-cancel-race-setup-outbox"),
      true);
  const auto gateway_cancel_race_order =
      gateway_cancel_race_setup.create_order(
          {"WMS-TEST-GATEWAY-CANCEL-RACE", "WMS", "PICK-01", "DROP-01",
           80});
  const auto gateway_cancel_race_dispatch =
      gateway_cancel_race_setup.dispatch_order(
          gateway_cancel_race_order.order_id, "sim_amr_001");
  assert(gateway_cancel_race_dispatch.has_value());
  const auto gateway_cancel_race_claim =
      gateway_cancel_race_repositories.outbox->claim_next(
          "gateway-cancel-race-publisher", 30);
  assert(gateway_cancel_race_claim.has_value());
  assert(gateway_cancel_race_repositories.outbox
             ->mark_published(gateway_cancel_race_claim->message_id,
                              "gateway-cancel-race-publisher",
                              gateway_cancel_race_claim->claim_token)
             .has_value());
  assert(gateway_cancel_race_setup.mark_vehicle_unstable("sim_amr_001"));

  const auto gateway_cancel_race_order_delegate =
      gateway_cancel_race_repositories.orders;
  const auto gateway_cancel_race_hooked_orders =
      std::make_shared<OneShotHookOrderRepository>(
          gateway_cancel_race_order_delegate);
  gateway_cancel_race_repositories.orders =
      gateway_cancel_race_hooked_orders;
  amr::KernelEngine gateway_cancel_race_cancel_kernel(
      gateway_cancel_race_repositories,
      amr::FileVdaOrderPublisher("kernel-gateway-cancel-race-cancel-outbox"),
      true);
  amr::KernelEngine gateway_cancel_race_gateway_kernel(
      gateway_cancel_race_repositories,
      amr::FileVdaOrderPublisher("kernel-gateway-cancel-race-gateway-outbox"),
      true);
  std::optional<amr::KernelCancelRequestResult> gateway_cancel_race_cancel;
  gateway_cancel_race_hooked_orders->arm([&] {
    gateway_cancel_race_cancel =
        gateway_cancel_race_cancel_kernel.request_order_cancel(
            gateway_cancel_race_order.order_id);
  });
  auto gateway_cancel_race_state = amr::build_mock_completed_state(
      gateway_cancel_race_dispatch->dispatch.route_segment);
  gateway_cancel_race_state.instant_action_states = {
      {"cancel_" + gateway_cancel_race_order.order_id, "cancelOrder",
       "FINISHED"}};
  const auto gateway_cancel_race_inbound =
      amr::apply_vda5050_inbound_to_kernel(
          gateway_cancel_race_gateway_kernel,
          amr::Vda5050InboundMessage{
              amr::Vda5050InboundChannel::State,
              gateway_cancel_race_state.manufacturer,
              gateway_cancel_race_state.serial_number,
              amr::vda_state_topic(gateway_cancel_race_state.manufacturer,
                                   gateway_cancel_race_state.serial_number),
              amr::build_vda5050_state_json(gateway_cancel_race_state),
          });
  assert(gateway_cancel_race_hooked_orders->hook_fired);
  assert(gateway_cancel_race_cancel.has_value());
  assert(gateway_cancel_race_cancel->status ==
         amr::KernelCancelRequestStatus::Accepted);
  assert(gateway_cancel_race_cancel->action_id ==
         gateway_cancel_race_state.instant_action_states.front().action_id);
  assert(gateway_cancel_race_inbound.applied);
  assert(gateway_cancel_race_inbound.reason == "APPLIED");
  assert(gateway_cancel_race_inbound.order.has_value());
  assert(gateway_cancel_race_inbound.order->status ==
         amr::TransportOrderStatus::Canceled);
  assert(gateway_cancel_race_inbound.order->assigned_vehicle_id.empty());
  assert(gateway_cancel_race_inbound.vehicle.has_value());
  assert(gateway_cancel_race_inbound.vehicle->connection_status ==
         amr::ConnectionStatus::Online);
  assert(gateway_cancel_race_inbound.vehicle->status ==
         amr::VehicleStatus::Idle);
  assert(gateway_cancel_race_inbound.vehicle->current_order_id.empty());
  const auto gateway_cancel_race_command =
      gateway_cancel_race_gateway_kernel.get_cancel_command(
          gateway_cancel_race_order.order_id);
  assert(gateway_cancel_race_command.has_value());
  assert(gateway_cancel_race_command->status ==
         amr::ControlCommandStatus::Finished);
  const auto gateway_cancel_race_persisted_dispatch =
      gateway_cancel_race_repositories.dispatches->find_dispatch_result(
          gateway_cancel_race_order.order_id);
  assert(gateway_cancel_race_persisted_dispatch.has_value());
  assert(gateway_cancel_race_persisted_dispatch->order.status ==
         amr::TransportOrderStatus::Canceled);
  assert(gateway_cancel_race_persisted_dispatch->order.assigned_vehicle_id
             .empty());

  // A vehicle association can change after the lock route is observed but
  // before the vehicle row is locked. Safety events must retry from a fresh
  // association instead of being swallowed by the first stale observation.
  auto association_retry_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine association_retry_setup(
      association_retry_repositories,
      amr::FileVdaOrderPublisher("kernel-vehicle-association-retry-outbox"),
      true);
  const auto association_retry_order = association_retry_setup.create_order(
      {"WMS-TEST-VEHICLE-ASSOCIATION-RETRY", "WMS", "PICK-01", "DROP-01",
       80});
  const auto association_retry_dispatch = association_retry_setup.dispatch_order(
      association_retry_order.order_id, "sim_amr_001");
  assert(association_retry_dispatch.has_value());
  const auto association_retry_vehicle_delegate =
      association_retry_repositories.vehicles;
  const auto association_retry_hooked_vehicles =
      std::make_shared<OneShotHookVehicleRepository>(
          association_retry_vehicle_delegate);
  association_retry_repositories.vehicles =
      association_retry_hooked_vehicles;
  amr::KernelEngine association_retry_kernel(
      association_retry_repositories,
      amr::FileVdaOrderPublisher(
          "kernel-vehicle-association-retry-operation-outbox"),
      true);
  association_retry_hooked_vehicles->arm_for_update([&] {
    auto moved_vehicle =
        association_retry_vehicle_delegate->find_by_id("sim_amr_001");
    assert(moved_vehicle.has_value());
    moved_vehicle->current_order_id.clear();
    association_retry_vehicle_delegate->save(*moved_vehicle);
  });
  const auto offline_after_association_retry =
      association_retry_kernel.report_vehicle_offline("sim_amr_001");
  assert(association_retry_hooked_vehicles->for_update_hook_fired);
  assert(offline_after_association_retry.has_value());
  assert(offline_after_association_retry->status ==
         amr::VehicleStatus::Offline);
  assert(offline_after_association_retry->connection_status ==
         amr::ConnectionStatus::Offline);
  assert(offline_after_association_retry->current_order_id.empty());
  const auto order_after_association_retry =
      association_retry_kernel.get_order(association_retry_order.order_id);
  assert(order_after_association_retry.has_value());
  assert(order_after_association_retry->status ==
         amr::TransportOrderStatus::Assigned);
  assert(order_after_association_retry->assigned_vehicle_id ==
         "sim_amr_001");
  assert(order_after_association_retry->current_step ==
         association_retry_dispatch->dispatch.order.current_step);
  const auto dispatch_after_association_retry =
      association_retry_repositories.dispatches->find_dispatch_result(
          association_retry_order.order_id);
  assert(dispatch_after_association_retry.has_value());
  assert(dispatch_after_association_retry->order.status ==
         amr::TransportOrderStatus::Assigned);
  assert(dispatch_after_association_retry->order.assigned_vehicle_id ==
         "sim_amr_001");

  // A one-sided vehicle.currentOrderId is not enough to grant ownership of an
  // unrelated order. Fail-closed controls leave both aggregates unchanged;
  // telemetry safety transitions still update the reporting vehicle only.
  auto stale_ownership_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine stale_ownership_kernel(
      stale_ownership_repositories,
      amr::FileVdaOrderPublisher("kernel-stale-vehicle-ownership-outbox"),
      true);
  auto stale_ownership_spare = amr::make_demo_vehicle();
  stale_ownership_spare.vehicle_id = "sim_amr_stale_owner_spare";
  stale_ownership_spare.code = "SIM-AMR-STALE-OWNER-SPARE";
  stale_ownership_spare.serial_number = "sim-stale-owner-spare";
  stale_ownership_kernel.register_vehicle(stale_ownership_spare);
  const auto stale_ownership_order = stale_ownership_kernel.create_order(
      {"WMS-TEST-STALE-VEHICLE-OWNERSHIP", "WMS", "PICK-01", "DROP-01",
       80});
  const auto stale_ownership_dispatch = stale_ownership_kernel.dispatch_order(
      stale_ownership_order.order_id, "sim_amr_001");
  assert(stale_ownership_dispatch.has_value());
  auto stale_owner_order = stale_ownership_repositories.orders->find_by_id(
      stale_ownership_order.order_id);
  assert(stale_owner_order.has_value());
  stale_owner_order->assigned_vehicle_id =
      stale_ownership_spare.vehicle_id;
  stale_ownership_repositories.orders->save(*stale_owner_order);
  auto stale_owner_dispatch =
      stale_ownership_repositories.dispatches->find_dispatch_result(
          stale_ownership_order.order_id);
  assert(stale_owner_dispatch.has_value());
  stale_owner_dispatch->order = *stale_owner_order;
  stale_ownership_repositories.dispatches->save_dispatch_result(
      *stale_owner_dispatch);

  const auto assert_stale_owner_order_unchanged = [&] {
    const auto current = stale_ownership_kernel.get_order(
        stale_ownership_order.order_id);
    assert(current.has_value());
    assert(current->status == stale_owner_order->status);
    assert(current->assigned_vehicle_id ==
           stale_owner_order->assigned_vehicle_id);
    assert(current->current_step == stale_owner_order->current_step);
    assert(current->current_node_id == stale_owner_order->current_node_id);
    assert(current->current_node_sequence_id ==
           stale_owner_order->current_node_sequence_id);
    assert(current->completed_steps == stale_owner_order->completed_steps);
    const auto persisted_dispatch =
        stale_ownership_repositories.dispatches->find_dispatch_result(
            stale_ownership_order.order_id);
    assert(persisted_dispatch.has_value());
    assert(persisted_dispatch->order.status == stale_owner_order->status);
    assert(persisted_dispatch->order.assigned_vehicle_id ==
           stale_owner_order->assigned_vehicle_id);
    assert(persisted_dispatch->order.current_step ==
           stale_owner_order->current_step);
    assert(persisted_dispatch->order.current_node_id ==
           stale_owner_order->current_node_id);
    assert(persisted_dispatch->order.current_node_sequence_id ==
           stale_owner_order->current_node_sequence_id);
  };
  const auto stale_owner_vehicle_before =
      stale_ownership_kernel.get_vehicle("sim_amr_001");
  assert(stale_owner_vehicle_before.has_value());
  assert(stale_owner_vehicle_before->current_order_id ==
         stale_ownership_order.order_id);
  assert(!stale_ownership_kernel.pause_vehicle("sim_amr_001"));
  assert_stale_owner_order_unchanged();
  const auto stale_owner_vehicle_after_pause =
      stale_ownership_kernel.get_vehicle("sim_amr_001");
  assert(stale_owner_vehicle_after_pause.has_value());
  assert(stale_owner_vehicle_after_pause->status ==
         stale_owner_vehicle_before->status);
  assert(stale_owner_vehicle_after_pause->connection_status ==
         stale_owner_vehicle_before->connection_status);
  assert(stale_owner_vehicle_after_pause->current_order_id ==
         stale_owner_vehicle_before->current_order_id);

  assert(!stale_ownership_kernel.manual_release_vehicle("sim_amr_001"));
  assert_stale_owner_order_unchanged();
  const auto stale_owner_vehicle_after_release =
      stale_ownership_kernel.get_vehicle("sim_amr_001");
  assert(stale_owner_vehicle_after_release.has_value());
  assert(stale_owner_vehicle_after_release->status ==
         stale_owner_vehicle_before->status);
  assert(stale_owner_vehicle_after_release->connection_status ==
         stale_owner_vehicle_before->connection_status);
  assert(stale_owner_vehicle_after_release->current_order_id ==
         stale_owner_vehicle_before->current_order_id);

  const auto stale_owner_unstable =
      stale_ownership_kernel.mark_vehicle_unstable("sim_amr_001");
  assert(stale_owner_unstable.has_value());
  assert(stale_owner_unstable->status == stale_owner_vehicle_before->status);
  assert(stale_owner_unstable->connection_status ==
         amr::ConnectionStatus::Unstable);
  assert(stale_owner_unstable->current_order_id ==
         stale_ownership_order.order_id);
  assert_stale_owner_order_unchanged();

  const auto stale_owner_offline =
      stale_ownership_kernel.report_vehicle_offline("sim_amr_001");
  assert(stale_owner_offline.has_value());
  assert(stale_owner_offline->status == amr::VehicleStatus::Offline);
  assert(stale_owner_offline->connection_status ==
         amr::ConnectionStatus::Offline);
  assert(stale_owner_offline->current_order_id ==
         stale_ownership_order.order_id);
  assert_stale_owner_order_unchanged();

  amr::KernelEngine task_failure_kernel(
      amr::FileVdaOrderPublisher("kernel-task-failure-test-outbox"));
  const auto task_failure_order = task_failure_kernel.create_order(
      {"WMS-TEST-TASK-FAILURE-001", "WMS", "PICK-01", "DROP-01", 80});
  const auto task_failure_outcome =
      task_failure_kernel.dispatch_order(task_failure_order.order_id);
  assert(task_failure_outcome.has_value());
  amr::VdaState task_failure_state;
  task_failure_state.manufacturer = "demo";
  task_failure_state.serial_number = "sim-001";
  task_failure_state.order_id =
      task_failure_outcome->dispatch.route_segment.vda_order_id;
  task_failure_state.order_update_id =
      task_failure_outcome->dispatch.route_segment.order_update_id;
  task_failure_state.last_node_id = "N-PICK-01";
  task_failure_state.last_node_sequence_id = 2;
  task_failure_state.has_errors = true;
  task_failure_state.error_types = {"PICK_FAILED"};
  const auto task_failure_apply =
      task_failure_kernel.apply_vda_state(task_failure_state);
  assert(task_failure_apply.has_value());
  assert(task_failure_apply->status == amr::TransportOrderStatus::Recovering);
  assert(task_failure_apply->current_step ==
         "TASK_FAILURE_PICK_FAILED_RETRY_SAME_VEHICLE");
  const auto task_failure_vehicle =
      task_failure_kernel.get_vehicle("sim_amr_001");
  assert(task_failure_vehicle.has_value());
  assert(task_failure_vehicle->status == amr::VehicleStatus::Executing);

  amr::KernelEngine task_failure_reassign_kernel(
      amr::FileVdaOrderPublisher("kernel-task-failure-reassign-test-outbox"));
  auto reassign_spare = amr::make_demo_vehicle();
  reassign_spare.vehicle_id = "sim_amr_002";
  reassign_spare.code = "SIM-AMR-002";
  reassign_spare.serial_number = "sim-002";
  task_failure_reassign_kernel.register_vehicle(reassign_spare);
  const auto reassign_failure_order =
      task_failure_reassign_kernel.create_order(
          {"WMS-TEST-TASK-FAILURE-REASSIGN-001", "WMS", "PICK-01", "DROP-01",
           80});
  const auto reassign_failure_outcome =
      task_failure_reassign_kernel.dispatch_order(
          reassign_failure_order.order_id);
  assert(reassign_failure_outcome.has_value());
  amr::VdaState reassign_failure_state;
  reassign_failure_state.manufacturer = "demo";
  reassign_failure_state.serial_number = "sim-001";
  reassign_failure_state.order_id =
      reassign_failure_outcome->dispatch.route_segment.vda_order_id;
  reassign_failure_state.order_update_id =
      reassign_failure_outcome->dispatch.route_segment.order_update_id;
  reassign_failure_state.last_node_id = "N-PICK-01";
  reassign_failure_state.last_node_sequence_id = 2;
  reassign_failure_state.has_errors = true;
  reassign_failure_state.error_types = {"VEHICLE_ERROR"};
  const auto reassign_recovery =
      task_failure_reassign_kernel.handle_task_failure_recovery(
          reassign_failure_state);
  assert(reassign_recovery.assessment.decision ==
         amr::TaskFailureDecision::ReassignVehicle);
  assert(reassign_recovery.reassign_outcome.has_value());
  assert(reassign_recovery.order.has_value());
  assert(reassign_recovery.order->status ==
         amr::TransportOrderStatus::Assigned);
  assert(reassign_recovery.order->assigned_vehicle_id == "sim_amr_002");
  const auto failed_primary_after_reassign =
      task_failure_reassign_kernel.get_vehicle("sim_amr_001");
  assert(failed_primary_after_reassign.has_value());
  assert(failed_primary_after_reassign->status == amr::VehicleStatus::Error);
  assert(failed_primary_after_reassign->current_order_id.empty());
  const auto spare_after_reassign =
      task_failure_reassign_kernel.get_vehicle("sim_amr_002");
  assert(spare_after_reassign.has_value());
  assert(spare_after_reassign->status == amr::VehicleStatus::Executing);
  assert(spare_after_reassign->current_order_id ==
         reassign_failure_order.order_id);

  amr::KernelEngine task_failure_no_spare_kernel(
      amr::FileVdaOrderPublisher("kernel-task-failure-no-spare-test-outbox"));
  const auto no_spare_order = task_failure_no_spare_kernel.create_order(
      {"WMS-TEST-TASK-FAILURE-NO-SPARE-001", "WMS", "PICK-01", "DROP-01",
       80});
  const auto no_spare_outcome =
      task_failure_no_spare_kernel.dispatch_order(no_spare_order.order_id);
  assert(no_spare_outcome.has_value());
  auto no_spare_state = reassign_failure_state;
  no_spare_state.order_id =
      no_spare_outcome->dispatch.route_segment.vda_order_id;
  no_spare_state.order_update_id =
      no_spare_outcome->dispatch.route_segment.order_update_id;
  const auto no_spare_recovery =
      task_failure_no_spare_kernel.handle_task_failure_recovery(
          no_spare_state);
  assert(no_spare_recovery.assessment.decision ==
         amr::TaskFailureDecision::ManualRequired);
  assert(no_spare_recovery.assessment.reason ==
         "TASK_FAILURE_REASSIGN_NO_AVAILABLE_VEHICLE");
  assert(!no_spare_recovery.reassign_outcome.has_value());
  assert(no_spare_recovery.order.has_value());
  assert(no_spare_recovery.order->status ==
         amr::TransportOrderStatus::ManualRequired);
  assert(no_spare_recovery.order->current_step ==
         "TASK_FAILURE_REASSIGN_NO_AVAILABLE_VEHICLE");

  // A cancel can commit after the error state transaction but before target
  // selection. The guarded reassign/manual phase must yield to that command.
  auto failure_cancel_race_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine failure_cancel_race_setup(
      failure_cancel_race_repositories,
      amr::FileVdaOrderPublisher("kernel-failure-cancel-race-outbox"), true);
  auto failure_cancel_race_spare = amr::make_demo_vehicle();
  failure_cancel_race_spare.vehicle_id = "sim_amr_failure_cancel_spare";
  failure_cancel_race_spare.code = "SIM-AMR-FAILURE-CANCEL-SPARE";
  failure_cancel_race_spare.serial_number = "sim-failure-cancel-spare";
  failure_cancel_race_setup.register_vehicle(failure_cancel_race_spare);
  const auto failure_cancel_race_order =
      failure_cancel_race_setup.create_order(
          {"WMS-TEST-TASK-FAILURE-CANCEL-RACE", "WMS", "PICK-01",
           "DROP-01", 80});
  const auto failure_cancel_race_dispatch =
      failure_cancel_race_setup.dispatch_order(
          failure_cancel_race_order.order_id);
  assert(failure_cancel_race_dispatch.has_value());
  const auto failure_cancel_race_claim =
      failure_cancel_race_repositories.outbox->claim_next(
          "failure-cancel-race-publisher", 30);
  assert(failure_cancel_race_claim.has_value());
  assert(failure_cancel_race_repositories.outbox
             ->mark_published(failure_cancel_race_claim->message_id,
                              "failure-cancel-race-publisher",
                              failure_cancel_race_claim->claim_token)
             .has_value());

  const auto failure_cancel_vehicle_delegate =
      failure_cancel_race_repositories.vehicles;
  const auto failure_cancel_hooked_vehicles =
      std::make_shared<OneShotHookVehicleRepository>(
          failure_cancel_vehicle_delegate);
  failure_cancel_race_repositories.vehicles =
      failure_cancel_hooked_vehicles;
  amr::KernelEngine failure_cancel_race_cancel_kernel(
      failure_cancel_race_repositories,
      amr::FileVdaOrderPublisher("kernel-failure-cancel-race-cancel"), true);
  amr::KernelEngine failure_cancel_race_recovery_kernel(
      failure_cancel_race_repositories,
      amr::FileVdaOrderPublisher("kernel-failure-cancel-race-recovery"), true);
  std::optional<amr::KernelCancelRequestResult>
      failure_cancel_race_cancel;
  failure_cancel_hooked_vehicles->arm_list([&] {
    failure_cancel_race_cancel =
        failure_cancel_race_cancel_kernel.request_order_cancel(
            failure_cancel_race_order.order_id);
  });
  amr::VdaState failure_cancel_race_state;
  failure_cancel_race_state.manufacturer = "demo";
  failure_cancel_race_state.serial_number = "sim-001";
  failure_cancel_race_state.order_id =
      failure_cancel_race_dispatch->dispatch.route_segment.vda_order_id;
  failure_cancel_race_state.order_update_id =
      failure_cancel_race_dispatch->dispatch.route_segment.order_update_id;
  failure_cancel_race_state.last_node_id = "N-PICK-01";
  failure_cancel_race_state.last_node_sequence_id = 2;
  failure_cancel_race_state.has_errors = true;
  failure_cancel_race_state.error_types = {"VEHICLE_ERROR"};
  const auto failure_cancel_race_recovery =
      failure_cancel_race_recovery_kernel.handle_task_failure_recovery(
          failure_cancel_race_state);
  assert(failure_cancel_hooked_vehicles->hook_fired);
  assert(failure_cancel_race_cancel.has_value());
  assert(failure_cancel_race_cancel->status ==
         amr::KernelCancelRequestStatus::Accepted);
  assert(failure_cancel_race_recovery.assessment.decision ==
         amr::TaskFailureDecision::Ignored);
  assert(failure_cancel_race_recovery.assessment.reason ==
         "TASK_FAILURE_CANCEL_PENDING");
  assert(!failure_cancel_race_recovery.reassign_outcome.has_value());
  const auto failure_cancel_race_final_order =
      failure_cancel_race_recovery_kernel.get_order(
          failure_cancel_race_order.order_id);
  assert(failure_cancel_race_final_order->status ==
         amr::TransportOrderStatus::CancelRequested);
  assert(failure_cancel_race_final_order->assigned_vehicle_id ==
         "sim_amr_001");
  assert(failure_cancel_race_recovery_kernel.get_vehicle("sim_amr_001")
             ->current_order_id == failure_cancel_race_order.order_id);
  assert(failure_cancel_race_recovery_kernel
             .get_vehicle(failure_cancel_race_spare.vehicle_id)
             ->current_order_id.empty());
  int failure_cancel_order_messages = 0;
  for (const auto& message : failure_cancel_race_repositories.outbox->list()) {
    if (message.order_id == failure_cancel_race_order.order_id &&
        message.message_type == "ORDER") {
      ++failure_cancel_order_messages;
    }
  }
  assert(failure_cancel_order_messages == 1);

  amr::KernelEngine task_failure_gateway_kernel(
      amr::FileVdaOrderPublisher("kernel-task-failure-gateway-test-outbox"));
  const auto task_failure_gateway_order =
      task_failure_gateway_kernel.create_order(
          {"WMS-TEST-TASK-FAILURE-GW-001", "WMS", "PICK-01", "DROP-01", 80});
  const auto task_failure_gateway_outcome =
      task_failure_gateway_kernel.dispatch_order(
          task_failure_gateway_order.order_id);
  assert(task_failure_gateway_outcome.has_value());
  const auto task_failure_gateway_apply =
      amr::apply_vda5050_inbound_to_kernel(
          task_failure_gateway_kernel,
          amr::Vda5050InboundMessage{
              amr::Vda5050InboundChannel::State,
              "demo",
              "sim-001",
              amr::vda_state_topic("demo", "sim-001"),
              "{\"manufacturer\":\"demo\","
              "\"serialNumber\":\"sim-001\","
              "\"orderId\":\"" +
                  task_failure_gateway_outcome->dispatch.route_segment
                      .vda_order_id +
                  "\","
              "\"orderUpdateId\":1,"
              "\"lastNodeId\":\"N-PICK-01\",\"lastNodeSequenceId\":2,"
              "\"errors\":[{\"errorType\":\"PICK_FAILED\"}]}",
          });
  assert(task_failure_gateway_apply.applied);
  assert(task_failure_gateway_apply.task_failure_assessment.has_value());
  assert(task_failure_gateway_apply.task_failure_assessment->decision ==
         amr::TaskFailureDecision::RetrySameVehicle);
  assert(task_failure_gateway_apply.order.has_value());
  assert(task_failure_gateway_apply.order->status ==
         amr::TransportOrderStatus::Recovering);
  assert(amr::kernel_inbound_state_result_to_json(task_failure_gateway_apply)
             .find("\"taskFailure\":") != std::string::npos);

  amr::KernelEngine reconnect_kernel(
      amr::FileVdaOrderPublisher("kernel-reconnect-test-outbox"));
  const auto reconnect_order = reconnect_kernel.create_order(
      {"WMS-TEST-RECONNECT-001", "WMS", "PICK-01", "DROP-01", 80});
  const auto reconnect_outcome =
      reconnect_kernel.dispatch_order(reconnect_order.order_id);
  assert(reconnect_outcome.has_value());

  const auto unstable_vehicle =
      reconnect_kernel.mark_vehicle_unstable("sim_amr_001");
  assert(unstable_vehicle.has_value());
  assert(unstable_vehicle->connection_status ==
         amr::ConnectionStatus::Unstable);
  const auto order_after_unstable =
      reconnect_kernel.get_order(reconnect_order.order_id);
  assert(order_after_unstable.has_value());
  assert(order_after_unstable->current_step == "VEHICLE_UNSTABLE");

  const auto offline_for_reconnect =
      reconnect_kernel.report_vehicle_offline("sim_amr_001");
  assert(offline_for_reconnect.has_value());
  assert(offline_for_reconnect->connection_status ==
         amr::ConnectionStatus::Offline);

  amr::VdaState reconnect_state;
  reconnect_state.manufacturer = "demo";
  reconnect_state.serial_number = "sim-001";
  reconnect_state.order_id =
      reconnect_outcome->dispatch.route_segment.vda_order_id;
  reconnect_state.order_update_id =
      reconnect_outcome->dispatch.route_segment.order_update_id;
  reconnect_state.last_node_id = "N-PICK-01";
  reconnect_state.last_node_sequence_id = 2;

  const auto reconnect_result =
      reconnect_kernel.reconcile_reconnected_vehicle(reconnect_state);
  assert(reconnect_result.assessment.decision ==
         amr::ReconnectDecision::AutoResume);
  assert(reconnect_result.order.has_value());
  assert(reconnect_result.order->status ==
         amr::TransportOrderStatus::Assigned);
  assert(reconnect_result.order->assigned_vehicle_id == "sim_amr_001");
  assert(reconnect_result.order->current_node_id == "N-PICK-01");
  assert(reconnect_result.order->current_node_sequence_id == 2);
  assert(reconnect_kernel.get_order(reconnect_order.order_id)
             ->current_node_sequence_id == 2);
  assert(reconnect_result.vehicle.has_value());
  assert(reconnect_result.vehicle->connection_status ==
         amr::ConnectionStatus::Online);
  assert(reconnect_result.vehicle->status == amr::VehicleStatus::Executing);

  amr::KernelEngine stale_reconnect_kernel(
      amr::FileVdaOrderPublisher("kernel-reconnect-stale-test-outbox"));
  const auto stale_order = stale_reconnect_kernel.create_order(
      {"WMS-TEST-RECONNECT-STALE-001", "WMS", "PICK-01", "DROP-01", 80});
  const auto stale_outcome =
      stale_reconnect_kernel.dispatch_order(stale_order.order_id);
  assert(stale_outcome.has_value());
  stale_reconnect_kernel.report_vehicle_offline("sim_amr_001");
  auto stale_state = reconnect_state;
  stale_state.order_id = stale_outcome->dispatch.route_segment.vda_order_id;
  stale_state.order_update_id = 0;
  const auto stale_result =
      stale_reconnect_kernel.reconcile_reconnected_vehicle(stale_state);
  assert(stale_result.assessment.decision ==
         amr::ReconnectDecision::ReissueOrderUpdate);
  assert(stale_result.order.has_value());
  assert(stale_result.order->status ==
         amr::TransportOrderStatus::Recovering);

  auto future_reconnect_update_state = reconnect_state;
  future_reconnect_update_state.order_update_id =
      reconnect_outcome->dispatch.route_segment.order_update_id + 1;
  const auto future_update_assessment = amr::assess_reconnected_vda_state(
      reconnect_outcome->dispatch.vehicle, reconnect_outcome->dispatch.order,
      reconnect_outcome->dispatch, future_reconnect_update_state);
  assert(future_update_assessment.decision ==
         amr::ReconnectDecision::ManualRequired);
  assert(future_update_assessment.reason == "RECONNECT_ORDER_UPDATE_AHEAD");

  auto behind_unknown_pair_state = reconnect_state;
  behind_unknown_pair_state.order_update_id = 0;
  behind_unknown_pair_state.last_node_id = "N-NOT-IN-ROUTE";
  behind_unknown_pair_state.last_node_sequence_id = 998;
  const auto behind_unknown_pair_assessment =
      amr::assess_reconnected_vda_state(
          reconnect_outcome->dispatch.vehicle,
          reconnect_outcome->dispatch.order, reconnect_outcome->dispatch,
          behind_unknown_pair_state);
  assert(behind_unknown_pair_assessment.decision ==
         amr::ReconnectDecision::ManualRequired);
  assert(behind_unknown_pair_assessment.reason ==
         "RECONNECT_NODE_NOT_IN_ROUTE");

  auto legacy_unique_order = reconnect_outcome->dispatch.order;
  legacy_unique_order.current_node_id = "N-PICK-01";
  legacy_unique_order.current_node_sequence_id = -1;
  const auto legacy_unique_state = amr::build_mock_completed_state(
      reconnect_outcome->dispatch.route_segment);
  const auto legacy_unique_assessment = amr::assess_reconnected_vda_state(
      reconnect_outcome->dispatch.vehicle, legacy_unique_order,
      reconnect_outcome->dispatch, legacy_unique_state);
  assert(legacy_unique_assessment.decision ==
         amr::ReconnectDecision::AutoResume);

  auto legacy_ambiguous_order =
      looping_final_applied.outcome->dispatch.order;
  legacy_ambiguous_order.current_node_id = looping_segment.nodes[1].node_id;
  legacy_ambiguous_order.current_node_sequence_id = -1;
  const auto legacy_ambiguous_state =
      amr::build_mock_completed_state(looping_segment);
  const auto legacy_ambiguous_assessment =
      amr::assess_reconnected_vda_state(
          looping_final_applied.outcome->dispatch.vehicle,
          legacy_ambiguous_order, looping_final_applied.outcome->dispatch,
          legacy_ambiguous_state);
  assert(legacy_ambiguous_assessment.decision ==
         amr::ReconnectDecision::ManualRequired);
  assert(legacy_ambiguous_assessment.reason ==
         "RECONNECT_CURRENT_NODE_AMBIGUOUS");

  const auto bad_node_assessment = amr::assess_reconnected_vda_state(
      reconnect_outcome->dispatch.vehicle, reconnect_outcome->dispatch.order,
      reconnect_outcome->dispatch, amr::VdaState{
                                      "demo",
                                      "sim-001",
                                      reconnect_outcome->dispatch.route_segment
                                          .vda_order_id,
                                      1,
                                      "N-NOT-IN-ROUTE",
                                      false,
                                  });
  assert(bad_node_assessment.decision ==
         amr::ReconnectDecision::ManualRequired);
  assert(bad_node_assessment.reason == "RECONNECT_NODE_NOT_IN_ROUTE");

  auto future_reconnect_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine future_reconnect_kernel(
      future_reconnect_repositories,
      amr::FileVdaOrderPublisher("kernel-reconnect-future-test-outbox"));
  const auto future_reconnect_order = future_reconnect_kernel.create_order(
      {"WMS-TEST-RECONNECT-FUTURE-001", "WMS", "PICK-01", "DROP-01", 80});
  const auto future_reconnect_dispatch =
      future_reconnect_kernel.dispatch_order(future_reconnect_order.order_id);
  assert(future_reconnect_dispatch.has_value());
  assert(future_reconnect_kernel.report_vehicle_offline("sim_amr_001"));
  auto future_reconnect_state = amr::build_mock_completed_state(
      future_reconnect_dispatch->dispatch.route_segment);
  future_reconnect_state.order_update_id += 1;
  const auto current_sequence_before_future =
      future_reconnect_kernel.get_order(future_reconnect_order.order_id)
          ->current_node_sequence_id;
  const auto future_reconnect_result =
      future_reconnect_kernel.reconcile_reconnected_vehicle(
          future_reconnect_state);
  assert(future_reconnect_result.assessment.decision ==
         amr::ReconnectDecision::ManualRequired);
  assert(future_reconnect_result.assessment.reason ==
         "RECONNECT_ORDER_UPDATE_AHEAD");
  assert(future_reconnect_result.order->current_node_sequence_id ==
         current_sequence_before_future);

  auto wrong_vehicle_repositories = amr::make_in_memory_repositories();
  amr::KernelEngine wrong_vehicle_kernel(
      wrong_vehicle_repositories,
      amr::FileVdaOrderPublisher("kernel-reconnect-wrong-vehicle-outbox"));
  auto wrong_vehicle_spare = amr::make_demo_vehicle();
  wrong_vehicle_spare.vehicle_id = "sim_amr_reconnect_wrong";
  wrong_vehicle_spare.code = "SIM-AMR-RECONNECT-WRONG";
  wrong_vehicle_spare.serial_number = "sim-reconnect-wrong";
  wrong_vehicle_kernel.register_vehicle(wrong_vehicle_spare);
  const auto wrong_vehicle_order = wrong_vehicle_kernel.create_order(
      {"WMS-TEST-RECONNECT-WRONG-VEHICLE", "WMS", "PICK-01", "DROP-01", 80});
  const auto wrong_vehicle_dispatch =
      wrong_vehicle_kernel.dispatch_order(wrong_vehicle_order.order_id);
  assert(wrong_vehicle_dispatch.has_value());
  auto wrong_reconnect_vehicle_state = amr::build_mock_completed_state(
      wrong_vehicle_dispatch->dispatch.route_segment);
  wrong_reconnect_vehicle_state.serial_number =
      wrong_vehicle_spare.serial_number;
  wrong_reconnect_vehicle_state.has_errors = true;
  wrong_reconnect_vehicle_state.error_types = {"VEHICLE_ERROR"};
  const auto wrong_vehicle_reconnect =
      wrong_vehicle_kernel.reconcile_reconnected_vehicle(
          wrong_reconnect_vehicle_state);
  assert(wrong_vehicle_reconnect.assessment.decision ==
         amr::ReconnectDecision::Ignored);
  assert(wrong_vehicle_reconnect.assessment.reason ==
         "RECONNECT_ASSIGNED_VEHICLE_MISMATCH");
  assert(wrong_vehicle_kernel.get_order(wrong_vehicle_order.order_id)->status ==
         amr::TransportOrderStatus::Assigned);
  assert(wrong_vehicle_kernel.get_vehicle(wrong_vehicle_spare.vehicle_id)
             ->current_order_id.empty());
  assert(wrong_vehicle_kernel.get_vehicle("sim_amr_001")->current_order_id ==
         wrong_vehicle_order.order_id);

  auto vehicle_order_mismatch_repositories =
      amr::make_in_memory_repositories();
  amr::KernelEngine vehicle_order_mismatch_kernel(
      vehicle_order_mismatch_repositories,
      amr::FileVdaOrderPublisher(
          "kernel-reconnect-vehicle-order-mismatch-outbox"));
  const auto vehicle_order_mismatch_order =
      vehicle_order_mismatch_kernel.create_order(
          {"WMS-TEST-RECONNECT-VEHICLE-ORDER-MISMATCH", "WMS", "PICK-01",
           "DROP-01", 80});
  const auto vehicle_order_mismatch_dispatch =
      vehicle_order_mismatch_kernel.dispatch_order(
          vehicle_order_mismatch_order.order_id);
  assert(vehicle_order_mismatch_dispatch.has_value());
  auto mismatched_vehicle =
      vehicle_order_mismatch_repositories.vehicles->find_by_id(
          "sim_amr_001");
  assert(mismatched_vehicle.has_value());
  mismatched_vehicle->current_order_id = "to_other_order";
  vehicle_order_mismatch_repositories.vehicles->save(*mismatched_vehicle);
  auto vehicle_order_mismatch_state = amr::build_mock_completed_state(
      vehicle_order_mismatch_dispatch->dispatch.route_segment);
  assert(!vehicle_order_mismatch_kernel.apply_vda_state(
      vehicle_order_mismatch_state));
  assert(vehicle_order_mismatch_kernel
             .get_order(vehicle_order_mismatch_order.order_id)
             ->status == amr::TransportOrderStatus::Assigned);
  assert(vehicle_order_mismatch_kernel
             .get_order(vehicle_order_mismatch_order.order_id)
             ->assigned_vehicle_id == "sim_amr_001");
  assert(vehicle_order_mismatch_kernel.get_vehicle("sim_amr_001")
             ->current_order_id == "to_other_order");
  vehicle_order_mismatch_state.has_errors = true;
  vehicle_order_mismatch_state.error_types = {"VEHICLE_ERROR"};
  const auto vehicle_order_mismatch_reconnect =
      vehicle_order_mismatch_kernel.reconcile_reconnected_vehicle(
          vehicle_order_mismatch_state);
  assert(vehicle_order_mismatch_reconnect.assessment.decision ==
         amr::ReconnectDecision::Ignored);
  assert(vehicle_order_mismatch_reconnect.assessment.reason ==
         "RECONNECT_VEHICLE_ORDER_MISMATCH");
  assert(vehicle_order_mismatch_kernel
             .get_order(vehicle_order_mismatch_order.order_id)
             ->status == amr::TransportOrderStatus::Assigned);
  assert(vehicle_order_mismatch_kernel.get_vehicle("sim_amr_001")
             ->current_order_id == "to_other_order");

  auto missing_reconnect_dispatch_repositories =
      amr::make_in_memory_repositories();
  amr::KernelEngine missing_reconnect_dispatch_kernel(
      missing_reconnect_dispatch_repositories,
      amr::FileVdaOrderPublisher("kernel-reconnect-missing-dispatch-outbox"));
  const auto missing_reconnect_dispatch_order =
      missing_reconnect_dispatch_kernel.create_order(
      {"WMS-TEST-RECONNECT-MISSING-DISPATCH", "WMS", "PICK-01", "DROP-01",
       80});
  amr::VdaState missing_dispatch_state;
  missing_dispatch_state.manufacturer = "demo";
  missing_dispatch_state.serial_number = "sim-001";
  missing_dispatch_state.order_id =
      "vda_" + missing_reconnect_dispatch_order.order_id;
  missing_dispatch_state.order_update_id = 1;
  missing_dispatch_state.last_node_id = "N-PICK-01";
  missing_dispatch_state.last_node_sequence_id = 2;
  const auto missing_dispatch_reconnect =
      missing_reconnect_dispatch_kernel.reconcile_reconnected_vehicle(
          missing_dispatch_state);
  assert(missing_dispatch_reconnect.assessment.decision ==
         amr::ReconnectDecision::Ignored);
  assert(missing_dispatch_reconnect.assessment.reason ==
         "RECONNECT_DISPATCH_NOT_FOUND");
  assert(missing_reconnect_dispatch_kernel
             .get_order(missing_reconnect_dispatch_order.order_id)
             ->status == amr::TransportOrderStatus::Accepted);
  assert(missing_reconnect_dispatch_kernel.get_vehicle("sim_amr_001")
             ->current_order_id.empty());

  amr::KernelEngine manual_kernel(
      amr::FileVdaOrderPublisher("kernel-manual-test-outbox"));
  const auto loaded_order = manual_kernel.create_order(
      {"WMS-TEST-MANUAL-001", "WMS", "PICK-01", "DROP-01", 80});
  const auto loaded_outcome = manual_kernel.dispatch_order(loaded_order.order_id);
  assert(loaded_outcome.has_value());
  auto loaded_vehicle = manual_kernel.get_vehicle("sim_amr_001");
  assert(loaded_vehicle.has_value());
  loaded_vehicle->loaded = true;
  manual_kernel.register_vehicle(*loaded_vehicle);

  const auto offline_loaded = manual_kernel.report_vehicle_offline("sim_amr_001");
  assert(offline_loaded.has_value());
  const auto manual_order = manual_kernel.get_order(loaded_order.order_id);
  assert(manual_order.has_value());
  assert(manual_order->status == amr::TransportOrderStatus::ManualRequired);

  amr::VdaState loaded_reconnect_state;
  loaded_reconnect_state.manufacturer = "demo";
  loaded_reconnect_state.serial_number = "sim-001";
  loaded_reconnect_state.order_id =
      loaded_outcome->dispatch.route_segment.vda_order_id;
  loaded_reconnect_state.order_update_id =
      loaded_outcome->dispatch.route_segment.order_update_id;
  loaded_reconnect_state.last_node_id = "N-PICK-01";
  loaded_reconnect_state.last_node_sequence_id = 2;
  const auto loaded_reconnect =
      manual_kernel.reconcile_reconnected_vehicle(loaded_reconnect_state);
  assert(loaded_reconnect.assessment.decision ==
         amr::ReconnectDecision::ManualRequired);
  assert(loaded_reconnect.assessment.reason ==
         "RECONNECT_LOAD_REQUIRES_MANUAL_CONFIRMATION");

  const auto released_loaded =
      manual_kernel.manual_release_vehicle("sim_amr_001");
  assert(released_loaded.has_value());
  assert(released_loaded->status == amr::VehicleStatus::Executing);
  const auto released_order = manual_kernel.get_order(loaded_order.order_id);
  assert(released_order.has_value());
  assert(released_order->status == amr::TransportOrderStatus::Assigned);

  return 0;
}
