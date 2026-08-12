#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "amr/domain.hpp"
#include "amr/rmf_bridge.hpp"

namespace amr {

class SiteOrderIntakePaused : public std::runtime_error {
 public:
  explicit SiteOrderIntakePaused(const std::string& message)
      : std::runtime_error(message) {}
};

enum class RmfSubmissionReceiptPhase {
  Applied,
  Rejected,
};

struct RmfSubmissionReceipt {
  RmfSubmissionReceiptPhase phase{RmfSubmissionReceiptPhase::Rejected};
  RmfTaskSubmission submission;
  std::string reason_code;
  std::string reason_message;
};

struct RmfNavigationIntentReceipt {
  RmfNavigationIntent intent;
  int vda_order_update_id{1};
};

enum class Vda5050OutboxStatus {
  Pending,
  InFlight,
  Published,
  Failed,
  Superseded,
};

struct Vda5050OutboxMessage {
  std::string message_id;
  long long enqueue_sequence{};
  std::string deduplication_key;
  std::string order_id;
  std::string vehicle_id;
  std::string route_segment_id;
  std::string control_command_id;
  std::string message_type{"ORDER"};
  std::string manufacturer;
  std::string serial_number;
  std::string vda_order_id;
  int vda_order_update_id{1};
  std::string topic;
  std::string payload;
  int qos{1};
  bool retain{false};
  Vda5050OutboxStatus status{Vda5050OutboxStatus::Pending};
  int attempt_count{};
  std::string claim_token;
  std::string claimed_by;
  std::string last_error;
};

std::string to_string(Vda5050OutboxStatus status);

std::string vda5050_outbox_deduplication_key(
    const RouteSegment& segment);

class OrderRepository {
 public:
  virtual ~OrderRepository() = default;

  virtual void save(const TransportOrder& order) = 0;
  virtual std::optional<TransportOrder> find_by_id(
      const std::string& order_id) const = 0;
  virtual std::optional<TransportOrder> find_by_id_for_update(
      const std::string& order_id) = 0;
  virtual std::vector<TransportOrder> list() const = 0;
};

class VehicleRepository {
 public:
  virtual ~VehicleRepository() = default;

  virtual void save(const Vehicle& vehicle) = 0;
  virtual std::optional<Vehicle> find_by_id(
      const std::string& vehicle_id) const = 0;
  virtual std::optional<Vehicle> find_by_id_for_update(
      const std::string& vehicle_id) = 0;
  virtual std::optional<Vehicle> find_by_vda_identity(
      const std::string& manufacturer, const std::string& serial_number) const = 0;
  virtual std::vector<Vehicle> list() const = 0;
};

class DispatchRepository {
 public:
  virtual ~DispatchRepository() = default;

  virtual void save_task_steps(const std::string& order_id,
                               const std::vector<TaskStep>& task_steps) = 0;
  virtual std::vector<TaskStep> find_task_steps(
      const std::string& order_id) const = 0;
  virtual void save_dispatch_result(const DispatchResult& dispatch_result) = 0;
  virtual std::optional<DispatchResult> find_dispatch_result(
      const std::string& order_id) const = 0;
  virtual void save_rmf_submission_receipt(
      const std::string& order_id,
      const RmfSubmissionReceipt& receipt) = 0;
  virtual std::optional<RmfSubmissionReceipt> find_rmf_submission_receipt(
      const std::string& order_id) const = 0;
  virtual void save_rmf_navigation_intent_receipt(
      const std::string& order_id,
      const RmfNavigationIntentReceipt& receipt) = 0;
  virtual std::optional<RmfNavigationIntentReceipt>
  find_rmf_navigation_intent_receipt(
      const std::string& order_id, const std::string& intent_id) const = 0;
  virtual std::optional<RmfNavigationIntentReceipt>
  find_latest_rmf_navigation_intent_receipt(
      const std::string& order_id) const = 0;
};

class Vda5050OutboxRepository {
 public:
  virtual ~Vda5050OutboxRepository() = default;

  virtual Vda5050OutboxMessage enqueue_order(
      const Vda5050OutboxMessage& message) = 0;
  virtual Vda5050OutboxMessage enqueue_control_command(
      const Vda5050OutboxMessage& message) {
    return enqueue_order(message);
  }
  virtual std::optional<Vda5050OutboxMessage> find_by_deduplication_key(
      const std::string& deduplication_key) const = 0;
  virtual std::optional<Vda5050OutboxMessage> find_by_id(
      const std::string& message_id) const = 0;
  virtual std::optional<Vda5050OutboxMessage> find_by_control_command_id(
      const std::string& control_command_id) const = 0;
  virtual int next_order_update_id(
      const std::string& vda_order_id) const = 0;
  virtual bool supersede_unpublished_for_order(
      const std::string& order_id) = 0;
  virtual bool supersede_unattempted_control_delivery(
      const std::string& control_command_id) = 0;
  virtual std::optional<Vda5050OutboxMessage>
  find_latest_published_order_for_order(
      const std::string& order_id) const = 0;
  virtual std::optional<Vda5050OutboxMessage> claim_next(
      const std::string& worker_id, int lease_seconds) = 0;
  virtual std::optional<Vda5050OutboxMessage> mark_published(
      const std::string& message_id, const std::string& worker_id,
      const std::string& claim_token) = 0;
  virtual std::optional<Vda5050OutboxMessage> settle_control_delivery(
      const std::string& control_command_id) = 0;
  virtual std::optional<Vda5050OutboxMessage> mark_failed(
      const std::string& message_id, const std::string& worker_id,
      const std::string& claim_token, const std::string& error,
      int retry_delay_seconds, int max_attempts) = 0;
  virtual std::optional<Vda5050OutboxMessage> requeue_failed(
      const std::string& message_id) = 0;
  virtual std::vector<Vda5050OutboxMessage> list() const = 0;
};

class ControlCommandRepository {
 public:
  virtual ~ControlCommandRepository() = default;

  virtual int next_header_id_for_vehicle(
      const std::string& vehicle_id) const = 0;
  virtual long long next_sequence_for_order(
      const std::string& order_id) const = 0;
  virtual void save(const ControlCommand& command) = 0;
  virtual std::optional<ControlCommand> find_latest_by_order(
      const std::string& order_id) const = 0;
  virtual std::optional<ControlCommand> find_by_order_and_type(
      const std::string& order_id, ControlCommandType type) const = 0;
  virtual std::optional<ControlCommand> find_by_order_and_idempotency(
      const std::string& order_id,
      const std::string& idempotency_key) const = 0;
  virtual std::optional<ControlCommand> find_by_vehicle_and_idempotency(
      const std::string& vehicle_id,
      const std::string& idempotency_key) const = 0;
  virtual std::optional<ControlCommand> find_by_id(
      const std::string& command_id) const = 0;
  virtual std::optional<ControlCommand> find_by_action_id(
      const std::string& action_id) const = 0;
};

class TransactionRunner {
 public:
  virtual ~TransactionRunner() = default;

  virtual void run_in_transaction(
      const std::function<void()>& operation) = 0;
};

struct RepositorySet {
  std::shared_ptr<OrderRepository> orders;
  std::shared_ptr<VehicleRepository> vehicles;
  std::shared_ptr<DispatchRepository> dispatches;
  std::shared_ptr<Vda5050OutboxRepository> outbox;
  std::shared_ptr<ControlCommandRepository> control_commands;
  std::shared_ptr<TransactionRunner> transactions;
};

class InMemoryOrderRepository final : public OrderRepository {
 public:
  void save(const TransportOrder& order) override;
  std::optional<TransportOrder> find_by_id(
      const std::string& order_id) const override;
  std::optional<TransportOrder> find_by_id_for_update(
      const std::string& order_id) override;
  std::vector<TransportOrder> list() const override;

 private:
  std::map<std::string, TransportOrder> orders_;
};

class InMemoryVehicleRepository final : public VehicleRepository {
 public:
  void save(const Vehicle& vehicle) override;
  std::optional<Vehicle> find_by_id(
      const std::string& vehicle_id) const override;
  std::optional<Vehicle> find_by_id_for_update(
      const std::string& vehicle_id) override;
  std::optional<Vehicle> find_by_vda_identity(
      const std::string& manufacturer,
      const std::string& serial_number) const override;
  std::vector<Vehicle> list() const override;

 private:
  std::map<std::string, Vehicle> vehicles_;
};

class InMemoryDispatchRepository final : public DispatchRepository {
 public:
  void save_task_steps(const std::string& order_id,
                       const std::vector<TaskStep>& task_steps) override;
  std::vector<TaskStep> find_task_steps(
      const std::string& order_id) const override;
  void save_dispatch_result(const DispatchResult& dispatch_result) override;
  std::optional<DispatchResult> find_dispatch_result(
      const std::string& order_id) const override;
  void save_rmf_submission_receipt(
      const std::string& order_id,
      const RmfSubmissionReceipt& receipt) override;
  std::optional<RmfSubmissionReceipt> find_rmf_submission_receipt(
      const std::string& order_id) const override;
  void save_rmf_navigation_intent_receipt(
      const std::string& order_id,
      const RmfNavigationIntentReceipt& receipt) override;
  std::optional<RmfNavigationIntentReceipt>
  find_rmf_navigation_intent_receipt(
      const std::string& order_id, const std::string& intent_id) const override;
  std::optional<RmfNavigationIntentReceipt>
  find_latest_rmf_navigation_intent_receipt(
      const std::string& order_id) const override;

 private:
  std::map<std::string, std::vector<TaskStep>> task_steps_;
  std::map<std::string, DispatchResult> dispatch_results_;
  std::map<std::string, RmfSubmissionReceipt> rmf_submission_receipts_;
  std::map<std::string, std::map<std::string, RmfNavigationIntentReceipt>>
      rmf_navigation_intent_receipts_;
};

class InlineTransactionRunner final : public TransactionRunner {
 public:
  void run_in_transaction(
      const std::function<void()>& operation) override;
};

class InMemoryControlCommandRepository final
    : public ControlCommandRepository {
 public:
  int next_header_id_for_vehicle(
      const std::string& vehicle_id) const override;
  long long next_sequence_for_order(
      const std::string& order_id) const override;
  void save(const ControlCommand& command) override;
  std::optional<ControlCommand> find_latest_by_order(
      const std::string& order_id) const override;
  std::optional<ControlCommand> find_by_order_and_type(
      const std::string& order_id, ControlCommandType type) const override;
  std::optional<ControlCommand> find_by_order_and_idempotency(
      const std::string& order_id,
      const std::string& idempotency_key) const override;
  std::optional<ControlCommand> find_by_vehicle_and_idempotency(
      const std::string& vehicle_id,
      const std::string& idempotency_key) const override;
  std::optional<ControlCommand> find_by_id(
      const std::string& command_id) const override;
  std::optional<ControlCommand> find_by_action_id(
      const std::string& action_id) const override;

 private:
  std::map<std::string, ControlCommand> commands_by_id_;
};

class InMemoryVda5050OutboxRepository final
    : public Vda5050OutboxRepository {
 public:
  Vda5050OutboxMessage enqueue_order(
      const Vda5050OutboxMessage& message) override;
  std::optional<Vda5050OutboxMessage> find_by_deduplication_key(
      const std::string& deduplication_key) const override;
  std::optional<Vda5050OutboxMessage> find_by_id(
      const std::string& message_id) const override;
  std::optional<Vda5050OutboxMessage> find_by_control_command_id(
      const std::string& control_command_id) const override;
  int next_order_update_id(
      const std::string& vda_order_id) const override;
  bool supersede_unpublished_for_order(
      const std::string& order_id) override;
  bool supersede_unattempted_control_delivery(
      const std::string& control_command_id) override;
  std::optional<Vda5050OutboxMessage>
  find_latest_published_order_for_order(
      const std::string& order_id) const override;
  std::optional<Vda5050OutboxMessage> claim_next(
      const std::string& worker_id, int lease_seconds) override;
  std::optional<Vda5050OutboxMessage> mark_published(
      const std::string& message_id, const std::string& worker_id,
      const std::string& claim_token) override;
  std::optional<Vda5050OutboxMessage> settle_control_delivery(
      const std::string& control_command_id) override;
  std::optional<Vda5050OutboxMessage> mark_failed(
      const std::string& message_id, const std::string& worker_id,
      const std::string& claim_token, const std::string& error,
      int retry_delay_seconds, int max_attempts) override;
  std::optional<Vda5050OutboxMessage> requeue_failed(
      const std::string& message_id) override;
  std::vector<Vda5050OutboxMessage> list() const override;

 private:
  struct StoredMessage {
    Vda5050OutboxMessage message;
    std::chrono::steady_clock::time_point available_at;
    std::chrono::steady_clock::time_point lease_expires_at;
  };

  std::map<std::string, StoredMessage> messages_by_id_;
  std::map<std::string, std::string> id_by_deduplication_key_;
  long long next_enqueue_sequence_{1};
};

RepositorySet make_in_memory_repositories();

}  // namespace amr
