#include "amr/repository.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace amr {

namespace {

bool same_outbox_identity_and_payload(const Vda5050OutboxMessage& first,
                                      const Vda5050OutboxMessage& second) {
  return first.deduplication_key == second.deduplication_key &&
         first.order_id == second.order_id &&
         first.vehicle_id == second.vehicle_id &&
         first.route_segment_id == second.route_segment_id &&
         first.control_command_id == second.control_command_id &&
         first.message_type == second.message_type &&
         first.manufacturer == second.manufacturer &&
         first.serial_number == second.serial_number &&
         first.vda_order_id == second.vda_order_id &&
         first.vda_order_update_id == second.vda_order_update_id &&
         first.topic == second.topic && first.payload == second.payload &&
         first.qos == second.qos && first.retain == second.retain;
}

bool same_control_command_identity(const ControlCommand& first,
                                   const ControlCommand& second) {
  return first.command_id == second.command_id &&
         first.order_id == second.order_id &&
         first.vehicle_id == second.vehicle_id &&
         first.request_scope == second.request_scope &&
         first.type == second.type &&
         first.command_sequence == second.command_sequence &&
         first.action_id == second.action_id &&
         first.header_id == second.header_id &&
         first.vda_order_id == second.vda_order_id &&
         first.vda_order_update_id == second.vda_order_update_id &&
         first.idempotency_key == second.idempotency_key &&
         first.request_sha256 == second.request_sha256 &&
         first.reason == second.reason &&
         first.restore_order_status == second.restore_order_status &&
         first.restore_current_step == second.restore_current_step &&
         first.restore_vehicle_status == second.restore_vehicle_status;
}

bool is_lowercase_sha256(const std::string& value) {
  return value.size() == 64U &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           return (character >= '0' && character <= '9') ||
                  (character >= 'a' && character <= 'f');
         });
}

bool has_non_space_character(const std::string& value) {
  return value.find_first_not_of(' ') != std::string::npos;
}

bool is_valid_restore_pair(const ControlCommand& command) {
  const bool has_order = command.restore_order_status.has_value();
  const bool has_vehicle = command.restore_vehicle_status.has_value();
  const bool has_step = has_non_space_character(command.restore_current_step);
  if (command.type == ControlCommandType::CancelOrder) {
    return !has_order && !has_vehicle && command.restore_current_step.empty();
  }
  if (!has_order || !has_vehicle || !has_step) {
    return false;
  }
  return (*command.restore_order_status == TransportOrderStatus::Assigned &&
          *command.restore_vehicle_status == VehicleStatus::Executing) ||
         (*command.restore_order_status ==
              TransportOrderStatus::GoingToPickup &&
          *command.restore_vehicle_status == VehicleStatus::GoingToPickup) ||
         (*command.restore_order_status == TransportOrderStatus::Picking &&
          *command.restore_vehicle_status == VehicleStatus::Picking) ||
         (*command.restore_order_status ==
              TransportOrderStatus::GoingToDropoff &&
          *command.restore_vehicle_status == VehicleStatus::GoingToDropoff) ||
         (*command.restore_order_status == TransportOrderStatus::Dropping &&
          *command.restore_vehicle_status == VehicleStatus::Dropping);
}

void require_valid_control_command(const ControlCommand& command) {
  const bool reason_required =
      command.type == ControlCommandType::StartPause ||
      command.type == ControlCommandType::StopPause;
  const bool invalid_vehicle_scope =
      command.request_scope == ControlRequestScope::Vehicle &&
      (command.vehicle_id.empty() || !reason_required);
  if ((command.request_scope != ControlRequestScope::Order &&
       command.request_scope != ControlRequestScope::Vehicle) ||
      invalid_vehicle_scope ||
      command.command_id.empty() || command.order_id.empty() ||
      command.command_sequence <= 0 || command.action_id.empty() ||
      command.header_id <= 0 || command.vda_order_id.empty() ||
      command.vda_order_update_id < 0 || command.idempotency_key.empty() ||
      command.idempotency_key.size() > 128U ||
      !has_non_space_character(command.idempotency_key) ||
      !is_lowercase_sha256(command.request_sha256) ||
      command.reason.size() > 1024U ||
      (reason_required && !has_non_space_character(command.reason)) ||
      (!command.reason.empty() &&
       !has_non_space_character(command.reason)) ||
      command.restore_current_step.size() > 256U ||
      !is_valid_restore_pair(command)) {
    throw std::invalid_argument("control command is incomplete or invalid");
  }
  const bool terminal_reason_required =
      command.status == ControlCommandStatus::Failed ||
      command.status == ControlCommandStatus::Superseded;
  if ((terminal_reason_required &&
       !has_non_space_character(command.failure_reason)) ||
      (!terminal_reason_required && !command.failure_reason.empty())) {
    throw std::invalid_argument(
        "control command terminal reason does not match status");
  }
}

}  // namespace

std::string to_string(const Vda5050OutboxStatus status) {
  switch (status) {
    case Vda5050OutboxStatus::Pending:
      return "PENDING";
    case Vda5050OutboxStatus::InFlight:
      return "IN_FLIGHT";
    case Vda5050OutboxStatus::Published:
      return "PUBLISHED";
    case Vda5050OutboxStatus::Failed:
      return "FAILED";
    case Vda5050OutboxStatus::Superseded:
      return "SUPERSEDED";
  }
  return "FAILED";
}

std::string vda5050_outbox_deduplication_key(
    const RouteSegment& segment) {
  return segment.manufacturer + "/" + segment.serial_number + "/ORDER/" +
         segment.vda_order_id + "/" +
         std::to_string(segment.order_update_id);
}

void InMemoryOrderRepository::save(const TransportOrder& order) {
  orders_[order.order_id] = order;
}

std::optional<TransportOrder> InMemoryOrderRepository::find_by_id(
    const std::string& order_id) const {
  const auto found = orders_.find(order_id);
  if (found == orders_.end()) {
    return std::nullopt;
  }
  return found->second;
}

std::optional<TransportOrder> InMemoryOrderRepository::find_by_id_for_update(
    const std::string& order_id) {
  return find_by_id(order_id);
}

std::vector<TransportOrder> InMemoryOrderRepository::list() const {
  std::vector<TransportOrder> result;
  result.reserve(orders_.size());
  for (const auto& item : orders_) {
    result.push_back(item.second);
  }
  return result;
}

void InMemoryVehicleRepository::save(const Vehicle& vehicle) {
  vehicles_[vehicle.vehicle_id] = vehicle;
}

std::optional<Vehicle> InMemoryVehicleRepository::find_by_id(
    const std::string& vehicle_id) const {
  const auto found = vehicles_.find(vehicle_id);
  if (found == vehicles_.end()) {
    return std::nullopt;
  }
  return found->second;
}

std::optional<Vehicle> InMemoryVehicleRepository::find_by_id_for_update(
    const std::string& vehicle_id) {
  return find_by_id(vehicle_id);
}

std::optional<Vehicle> InMemoryVehicleRepository::find_by_vda_identity(
    const std::string& manufacturer, const std::string& serial_number) const {
  for (const auto& item : vehicles_) {
    const auto& vehicle = item.second;
    if (vehicle.manufacturer == manufacturer &&
        vehicle.serial_number == serial_number) {
      return vehicle;
    }
  }
  return std::nullopt;
}

std::vector<Vehicle> InMemoryVehicleRepository::list() const {
  std::vector<Vehicle> result;
  result.reserve(vehicles_.size());
  for (const auto& item : vehicles_) {
    result.push_back(item.second);
  }
  return result;
}

void InMemoryDispatchRepository::save_task_steps(
    const std::string& order_id, const std::vector<TaskStep>& task_steps) {
  task_steps_[order_id] = task_steps;
}

std::vector<TaskStep> InMemoryDispatchRepository::find_task_steps(
    const std::string& order_id) const {
  const auto found = task_steps_.find(order_id);
  if (found == task_steps_.end()) {
    return {};
  }
  return found->second;
}

void InMemoryDispatchRepository::save_dispatch_result(
    const DispatchResult& dispatch_result) {
  dispatch_results_[dispatch_result.order.order_id] = dispatch_result;
}

std::optional<DispatchResult> InMemoryDispatchRepository::find_dispatch_result(
    const std::string& order_id) const {
  const auto found = dispatch_results_.find(order_id);
  if (found == dispatch_results_.end()) {
    return std::nullopt;
  }
  return found->second;
}

void InMemoryDispatchRepository::save_rmf_submission_receipt(
    const std::string& order_id, const RmfSubmissionReceipt& receipt) {
  rmf_submission_receipts_[order_id] = receipt;
}

std::optional<RmfSubmissionReceipt>
InMemoryDispatchRepository::find_rmf_submission_receipt(
    const std::string& order_id) const {
  const auto found = rmf_submission_receipts_.find(order_id);
  if (found == rmf_submission_receipts_.end()) {
    return std::nullopt;
  }
  return found->second;
}

void InMemoryDispatchRepository::save_rmf_navigation_intent_receipt(
    const std::string& order_id,
    const RmfNavigationIntentReceipt& receipt) {
  rmf_navigation_intent_receipts_[order_id][receipt.intent.intent_id] = receipt;
}

std::optional<RmfNavigationIntentReceipt>
InMemoryDispatchRepository::find_rmf_navigation_intent_receipt(
    const std::string& order_id, const std::string& intent_id) const {
  const auto order_found = rmf_navigation_intent_receipts_.find(order_id);
  if (order_found == rmf_navigation_intent_receipts_.end()) {
    return std::nullopt;
  }
  const auto found = order_found->second.find(intent_id);
  if (found == order_found->second.end()) {
    return std::nullopt;
  }
  return found->second;
}

std::optional<RmfNavigationIntentReceipt>
InMemoryDispatchRepository::find_latest_rmf_navigation_intent_receipt(
    const std::string& order_id) const {
  const auto found = rmf_navigation_intent_receipts_.find(order_id);
  if (found == rmf_navigation_intent_receipts_.end() || found->second.empty()) {
    return std::nullopt;
  }
  const auto latest = std::max_element(
      found->second.begin(), found->second.end(), [](const auto& left,
                                                     const auto& right) {
        return left.second.intent.navigation_sequence <
               right.second.intent.navigation_sequence;
      });
  return latest->second;
}

void InlineTransactionRunner::run_in_transaction(
    const std::function<void()>& operation) {
  operation();
}

int InMemoryControlCommandRepository::next_header_id_for_vehicle(
    const std::string& vehicle_id) const {
  if (vehicle_id.empty()) {
    throw std::invalid_argument(
        "control header allocation requires vehicle id");
  }
  int highest_header_id = 0;
  for (const auto& item : commands_by_id_) {
    if (item.second.vehicle_id == vehicle_id) {
      highest_header_id =
          std::max(highest_header_id, item.second.header_id);
    }
  }
  return highest_header_id + 1;
}

long long InMemoryControlCommandRepository::next_sequence_for_order(
    const std::string& order_id) const {
  if (order_id.empty()) {
    throw std::invalid_argument(
        "control sequence allocation requires order id");
  }
  long long highest_sequence = 0;
  for (const auto& item : commands_by_id_) {
    if (item.second.order_id == order_id) {
      highest_sequence =
          std::max(highest_sequence, item.second.command_sequence);
    }
  }
  return highest_sequence + 1;
}

void InMemoryControlCommandRepository::save(
    const ControlCommand& command) {
  require_valid_control_command(command);
  const auto existing = commands_by_id_.find(command.command_id);
  if (existing != commands_by_id_.end()) {
    if (!same_control_command_identity(existing->second, command) ||
        (existing->second.status != ControlCommandStatus::Requested &&
         (command.status != existing->second.status ||
          existing->second.failure_reason != command.failure_reason))) {
      throw std::runtime_error(
          "control command conflicts with persisted identity or status");
    }
    existing->second = command;
    return;
  }
  for (const auto& item : commands_by_id_) {
    const auto& persisted = item.second;
    if (persisted.action_id == command.action_id ||
        (persisted.order_id == command.order_id &&
         persisted.command_sequence == command.command_sequence) ||
        (persisted.order_id == command.order_id &&
         persisted.idempotency_key == command.idempotency_key) ||
        (command.request_scope == ControlRequestScope::Vehicle &&
         persisted.request_scope == ControlRequestScope::Vehicle &&
         !command.vehicle_id.empty() &&
         persisted.vehicle_id == command.vehicle_id &&
         persisted.idempotency_key == command.idempotency_key) ||
        (command.type == ControlCommandType::CancelOrder &&
         persisted.order_id == command.order_id &&
         persisted.type == ControlCommandType::CancelOrder) ||
        (!command.vehicle_id.empty() &&
         persisted.vehicle_id == command.vehicle_id &&
         persisted.header_id == command.header_id)) {
      throw std::runtime_error(
          "control command identity conflicts with persisted command");
    }
  }
  commands_by_id_.emplace(command.command_id, command);
}

std::optional<ControlCommand>
InMemoryControlCommandRepository::find_latest_by_order(
    const std::string& order_id) const {
  std::optional<ControlCommand> latest;
  for (const auto& item : commands_by_id_) {
    const auto& command = item.second;
    if (command.order_id == order_id &&
        (!latest || command.command_sequence > latest->command_sequence)) {
      latest = command;
    }
  }
  return latest;
}

std::optional<ControlCommand>
InMemoryControlCommandRepository::find_by_order_and_type(
    const std::string& order_id, const ControlCommandType type) const {
  std::optional<ControlCommand> latest;
  for (const auto& item : commands_by_id_) {
    const auto& command = item.second;
    if (command.order_id == order_id && command.type == type &&
        (!latest || command.command_sequence > latest->command_sequence)) {
      latest = command;
    }
  }
  return latest;
}

std::optional<ControlCommand>
InMemoryControlCommandRepository::find_by_order_and_idempotency(
    const std::string& order_id, const std::string& idempotency_key) const {
  const auto found = std::find_if(
      commands_by_id_.begin(), commands_by_id_.end(), [&](const auto& item) {
        return item.second.order_id == order_id &&
               item.second.idempotency_key == idempotency_key;
      });
  return found == commands_by_id_.end()
             ? std::optional<ControlCommand>{}
             : std::optional<ControlCommand>{found->second};
}

std::optional<ControlCommand>
InMemoryControlCommandRepository::find_by_vehicle_and_idempotency(
    const std::string& vehicle_id, const std::string& idempotency_key) const {
  const auto found = std::find_if(
      commands_by_id_.begin(), commands_by_id_.end(), [&](const auto& item) {
        return item.second.request_scope == ControlRequestScope::Vehicle &&
               item.second.vehicle_id == vehicle_id &&
               item.second.idempotency_key == idempotency_key;
      });
  return found == commands_by_id_.end()
             ? std::optional<ControlCommand>{}
             : std::optional<ControlCommand>{found->second};
}

std::optional<ControlCommand> InMemoryControlCommandRepository::find_by_id(
    const std::string& command_id) const {
  const auto found = commands_by_id_.find(command_id);
  return found == commands_by_id_.end()
             ? std::optional<ControlCommand>{}
             : std::optional<ControlCommand>{found->second};
}

std::optional<ControlCommand>
InMemoryControlCommandRepository::find_by_action_id(
    const std::string& action_id) const {
  const auto found = std::find_if(
      commands_by_id_.begin(), commands_by_id_.end(),
      [&](const auto& item) { return item.second.action_id == action_id; });
  return found == commands_by_id_.end()
             ? std::optional<ControlCommand>{}
             : std::optional<ControlCommand>{found->second};
}

Vda5050OutboxMessage InMemoryVda5050OutboxRepository::enqueue_order(
    const Vda5050OutboxMessage& message) {
  if (message.deduplication_key.empty() || message.order_id.empty() ||
      message.vehicle_id.empty() || message.vda_order_id.empty() ||
      message.topic.empty() || message.payload.empty() || message.qos < 1) {
    throw std::invalid_argument("VDA5050 outbox message is incomplete");
  }
  if (message.message_type != "ORDER" &&
      message.message_type != "INSTANT_ACTION") {
    throw std::invalid_argument("unsupported VDA5050 outbox message type");
  }
  if ((message.message_type == "ORDER" &&
       !message.control_command_id.empty()) ||
      (message.message_type == "INSTANT_ACTION" &&
       (message.control_command_id.empty() ||
        !message.route_segment_id.empty()))) {
    throw std::invalid_argument(
        "VDA5050 outbox message has an invalid command linkage");
  }

  const auto existing_id =
      id_by_deduplication_key_.find(message.deduplication_key);
  if (existing_id != id_by_deduplication_key_.end()) {
    const auto& existing = messages_by_id_.at(existing_id->second).message;
    if (!same_outbox_identity_and_payload(existing, message)) {
      throw std::runtime_error(
          "VDA5050 outbox delivery key conflicts with persisted payload");
    }
    return existing;
  }

  const auto existing_identity = std::find_if(
      messages_by_id_.begin(), messages_by_id_.end(), [&](const auto& item) {
        const auto& existing = item.second.message;
        if (existing.message_type != message.message_type) {
          return false;
        }
        if (message.message_type == "INSTANT_ACTION") {
          return existing.control_command_id == message.control_command_id;
        }
        return existing.vehicle_id == message.vehicle_id &&
               existing.vda_order_id == message.vda_order_id &&
               existing.vda_order_update_id == message.vda_order_update_id;
      });
  if (existing_identity != messages_by_id_.end()) {
    const auto& existing = existing_identity->second.message;
    if (!same_outbox_identity_and_payload(existing, message)) {
      throw std::runtime_error(
          "VDA5050 outbox delivery identity conflicts with persisted payload");
    }
    return existing;
  }

  auto persisted = message;
  if (persisted.message_id.empty()) {
    persisted.message_id = make_id("outbox");
  }
  persisted.enqueue_sequence = next_enqueue_sequence_++;
  persisted.status = Vda5050OutboxStatus::Pending;
  persisted.attempt_count = 0;
  persisted.claim_token.clear();
  persisted.claimed_by.clear();
  persisted.last_error.clear();
  const auto now = std::chrono::steady_clock::now();
  messages_by_id_[persisted.message_id] = StoredMessage{
      persisted,
      now,
      std::chrono::steady_clock::time_point{},
  };
  id_by_deduplication_key_[persisted.deduplication_key] =
      persisted.message_id;
  return persisted;
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::find_by_deduplication_key(
    const std::string& deduplication_key) const {
  const auto found = id_by_deduplication_key_.find(deduplication_key);
  if (found == id_by_deduplication_key_.end()) {
    return std::nullopt;
  }
  return find_by_id(found->second);
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::find_by_id(
    const std::string& message_id) const {
  const auto found = messages_by_id_.find(message_id);
  if (found == messages_by_id_.end()) {
    return std::nullopt;
  }
  return found->second.message;
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::find_by_control_command_id(
    const std::string& control_command_id) const {
  const auto found = std::find_if(
      messages_by_id_.begin(), messages_by_id_.end(), [&](const auto& item) {
        return item.second.message.message_type == "INSTANT_ACTION" &&
               item.second.message.control_command_id == control_command_id;
      });
  return found == messages_by_id_.end()
             ? std::optional<Vda5050OutboxMessage>{}
             : std::optional<Vda5050OutboxMessage>{found->second.message};
}

int InMemoryVda5050OutboxRepository::next_order_update_id(
    const std::string& vda_order_id) const {
  if (vda_order_id.empty()) {
    throw std::invalid_argument("VDA5050 order id is required");
  }
  int highest_update_id = 0;
  for (const auto& item : messages_by_id_) {
    const auto& message = item.second.message;
    if (message.message_type == "ORDER" &&
        message.vda_order_id == vda_order_id) {
      highest_update_id =
          std::max(highest_update_id, message.vda_order_update_id);
    }
  }
  return highest_update_id + 1;
}

bool InMemoryVda5050OutboxRepository::supersede_unpublished_for_order(
    const std::string& order_id) {
  if (order_id.empty()) {
    throw std::invalid_argument("outbox supersede requires order id");
  }
  const auto delivery_uncertain = std::any_of(
      messages_by_id_.begin(), messages_by_id_.end(), [&](const auto& item) {
        const auto& message = item.second.message;
        return message.order_id == order_id &&
               message.message_type == "ORDER" &&
               (message.status == Vda5050OutboxStatus::InFlight ||
                ((message.status == Vda5050OutboxStatus::Pending ||
                  message.status == Vda5050OutboxStatus::Failed) &&
                 (message.attempt_count > 0 ||
                  !message.last_error.empty())));
      });
  if (delivery_uncertain) {
    return false;
  }
  for (auto& item : messages_by_id_) {
    auto& stored = item.second;
    auto& message = stored.message;
    if (message.order_id != order_id || message.message_type != "ORDER" ||
        message.attempt_count != 0 || !message.last_error.empty() ||
        (message.status != Vda5050OutboxStatus::Pending &&
         message.status != Vda5050OutboxStatus::Failed)) {
      continue;
    }
    message.status = Vda5050OutboxStatus::Superseded;
    message.claimed_by.clear();
    message.claim_token.clear();
    stored.lease_expires_at = std::chrono::steady_clock::time_point{};
  }
  return true;
}

bool InMemoryVda5050OutboxRepository::
    supersede_unattempted_control_delivery(
        const std::string& control_command_id) {
  if (control_command_id.empty()) {
    throw std::invalid_argument(
        "control outbox supersede requires control command id");
  }
  const auto found = std::find_if(
      messages_by_id_.begin(), messages_by_id_.end(),
      [&](const auto& item) {
        return item.second.message.message_type == "INSTANT_ACTION" &&
               item.second.message.control_command_id == control_command_id;
      });
  if (found == messages_by_id_.end()) {
    return false;
  }

  auto& stored = found->second;
  auto& message = stored.message;
  if ((message.status != Vda5050OutboxStatus::Pending &&
       message.status != Vda5050OutboxStatus::Failed) ||
      message.attempt_count != 0 || !message.last_error.empty()) {
    return false;
  }
  message.status = Vda5050OutboxStatus::Superseded;
  message.claimed_by.clear();
  message.claim_token.clear();
  message.last_error.clear();
  stored.lease_expires_at = std::chrono::steady_clock::time_point{};
  return true;
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::find_latest_published_order_for_order(
    const std::string& order_id) const {
  std::optional<Vda5050OutboxMessage> latest;
  for (const auto& item : messages_by_id_) {
    const auto& message = item.second.message;
    if (message.order_id == order_id && message.message_type == "ORDER" &&
        message.status == Vda5050OutboxStatus::Published &&
        (!latest || message.enqueue_sequence > latest->enqueue_sequence)) {
      latest = message;
    }
  }
  return latest;
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::claim_next(
    const std::string& worker_id, const int lease_seconds) {
  if (worker_id.empty() || lease_seconds < 0) {
    throw std::invalid_argument("outbox claim requires worker and lease");
  }

  const auto now = std::chrono::steady_clock::now();
  StoredMessage* candidate = nullptr;
  for (auto& item : messages_by_id_) {
    auto& stored = item.second;
    const bool ready =
        (stored.message.status == Vda5050OutboxStatus::Pending &&
         stored.available_at <= now) ||
        (stored.message.status == Vda5050OutboxStatus::InFlight &&
         stored.lease_expires_at <= now);
    if (!ready) {
      continue;
    }

    const bool earlier_unpublished = std::any_of(
        messages_by_id_.begin(), messages_by_id_.end(),
        [&](const auto& other_item) {
          const auto& other = other_item.second.message;
          return other.vehicle_id == stored.message.vehicle_id &&
                 other.enqueue_sequence < stored.message.enqueue_sequence &&
                 other.status != Vda5050OutboxStatus::Published &&
                 other.status != Vda5050OutboxStatus::Superseded;
        });
    if (earlier_unpublished) {
      continue;
    }
    if (candidate == nullptr ||
        stored.message.enqueue_sequence <
            candidate->message.enqueue_sequence) {
      candidate = &stored;
    }
  }

  if (candidate == nullptr) {
    return std::nullopt;
  }
  candidate->message.status = Vda5050OutboxStatus::InFlight;
  candidate->message.attempt_count += 1;
  candidate->message.claimed_by = worker_id;
  candidate->message.claim_token = make_id("claim");
  candidate->lease_expires_at =
      now + std::chrono::seconds(lease_seconds);
  return candidate->message;
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::mark_published(
    const std::string& message_id, const std::string& worker_id,
    const std::string& claim_token) {
  const auto found = messages_by_id_.find(message_id);
  if (found == messages_by_id_.end()) {
    return std::nullopt;
  }
  auto& message = found->second.message;
  if (message.status != Vda5050OutboxStatus::InFlight ||
      message.claimed_by != worker_id || message.claim_token != claim_token) {
    return std::nullopt;
  }
  message.status = Vda5050OutboxStatus::Published;
  message.claimed_by.clear();
  message.claim_token.clear();
  message.last_error.clear();
  found->second.lease_expires_at = std::chrono::steady_clock::time_point{};
  return message;
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::settle_control_delivery(
    const std::string& control_command_id) {
  if (control_command_id.empty()) {
    throw std::invalid_argument(
        "control outbox settlement requires control command id");
  }
  const auto found = std::find_if(
      messages_by_id_.begin(), messages_by_id_.end(),
      [&](const auto& item) {
        return item.second.message.message_type == "INSTANT_ACTION" &&
               item.second.message.control_command_id == control_command_id;
      });
  if (found == messages_by_id_.end()) {
    return std::nullopt;
  }

  auto& stored = found->second;
  auto& message = stored.message;
  if (message.status != Vda5050OutboxStatus::Published) {
    message.status = Vda5050OutboxStatus::Superseded;
  }
  message.claimed_by.clear();
  message.claim_token.clear();
  message.last_error.clear();
  stored.lease_expires_at = std::chrono::steady_clock::time_point{};
  return message;
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::mark_failed(
    const std::string& message_id, const std::string& worker_id,
    const std::string& claim_token, const std::string& error,
    const int retry_delay_seconds, const int max_attempts) {
  const auto found = messages_by_id_.find(message_id);
  if (found == messages_by_id_.end()) {
    return std::nullopt;
  }
  auto& stored = found->second;
  auto& message = stored.message;
  if (message.status != Vda5050OutboxStatus::InFlight ||
      message.claimed_by != worker_id || message.claim_token != claim_token) {
    return std::nullopt;
  }
  message.status = message.attempt_count >= std::max(1, max_attempts)
                       ? Vda5050OutboxStatus::Failed
                       : Vda5050OutboxStatus::Pending;
  message.last_error = error;
  message.claimed_by.clear();
  message.claim_token.clear();
  stored.available_at = std::chrono::steady_clock::now() +
                        std::chrono::seconds(std::max(0, retry_delay_seconds));
  stored.lease_expires_at = std::chrono::steady_clock::time_point{};
  return message;
}

std::optional<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::requeue_failed(
    const std::string& message_id) {
  const auto found = messages_by_id_.find(message_id);
  if (found == messages_by_id_.end() ||
      found->second.message.status != Vda5050OutboxStatus::Failed) {
    return std::nullopt;
  }
  auto& stored = found->second;
  stored.message.status = Vda5050OutboxStatus::Pending;
  stored.message.attempt_count = 0;
  stored.message.claimed_by.clear();
  stored.message.claim_token.clear();
  stored.available_at = std::chrono::steady_clock::now();
  stored.lease_expires_at = std::chrono::steady_clock::time_point{};
  return stored.message;
}

std::vector<Vda5050OutboxMessage>
InMemoryVda5050OutboxRepository::list() const {
  std::vector<Vda5050OutboxMessage> result;
  result.reserve(messages_by_id_.size());
  for (const auto& item : messages_by_id_) {
    result.push_back(item.second.message);
  }
  std::sort(result.begin(), result.end(),
            [](const auto& first, const auto& second) {
              return first.enqueue_sequence < second.enqueue_sequence;
            });
  return result;
}

RepositorySet make_in_memory_repositories() {
  return RepositorySet{
      std::make_shared<InMemoryOrderRepository>(),
      std::make_shared<InMemoryVehicleRepository>(),
      std::make_shared<InMemoryDispatchRepository>(),
      std::make_shared<InMemoryVda5050OutboxRepository>(),
      std::make_shared<InMemoryControlCommandRepository>(),
      std::make_shared<InlineTransactionRunner>(),
  };
}

}  // namespace amr
