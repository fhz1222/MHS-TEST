#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "amr/repository.hpp"

namespace amr {

struct SqlStatement {
  std::string name;
  std::string sql;
  std::vector<std::string> params;
};

struct SqlRow {
  std::map<std::string, std::string> columns;

  std::string get(const std::string& name,
                  const std::string& fallback = "") const;
};

class SqlExecutor : public TransactionRunner {
 public:
  virtual ~SqlExecutor() = default;

  virtual void execute(const SqlStatement& statement) = 0;
  virtual std::optional<SqlRow> query_one(const SqlStatement& statement) = 0;
  virtual std::vector<SqlRow> query(const SqlStatement& statement) = 0;
};

class PostgresOrderRepository final : public OrderRepository {
 public:
  explicit PostgresOrderRepository(std::shared_ptr<SqlExecutor> executor);

  void save(const TransportOrder& order) override;
  std::optional<TransportOrder> find_by_id(
      const std::string& order_id) const override;
  std::optional<TransportOrder> find_by_id_for_update(
      const std::string& order_id) override;
  std::vector<TransportOrder> list() const override;

 private:
  std::shared_ptr<SqlExecutor> executor_;
};

class PostgresVehicleRepository final : public VehicleRepository {
 public:
  explicit PostgresVehicleRepository(std::shared_ptr<SqlExecutor> executor);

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
  std::shared_ptr<SqlExecutor> executor_;
};

class PostgresDispatchRepository final : public DispatchRepository {
 public:
  explicit PostgresDispatchRepository(std::shared_ptr<SqlExecutor> executor);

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
  std::shared_ptr<SqlExecutor> executor_;
};

class PostgresVda5050OutboxRepository final
    : public Vda5050OutboxRepository {
 public:
  explicit PostgresVda5050OutboxRepository(
      std::shared_ptr<SqlExecutor> executor);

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
  std::shared_ptr<SqlExecutor> executor_;
};

class PostgresControlCommandRepository final
    : public ControlCommandRepository {
 public:
  explicit PostgresControlCommandRepository(
      std::shared_ptr<SqlExecutor> executor);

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
  std::shared_ptr<SqlExecutor> executor_;
};

RepositorySet make_postgres_repositories(
    std::shared_ptr<SqlExecutor> executor);

}  // namespace amr
