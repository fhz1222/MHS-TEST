#include "amr/vda5050_outbox.hpp"

#include <algorithm>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "amr/json.hpp"

namespace amr {

MqttSessionOutboxTransport::MqttSessionOutboxTransport(
    std::shared_ptr<MqttSession> session, std::string target)
    : session_(std::move(session)), target_(std::move(target)) {
  if (!session_) {
    throw std::invalid_argument("MQTT outbox transport requires a session");
  }
}

PublishResult MqttSessionOutboxTransport::publish(
    const Vda5050OutboxMessage& message) {
  if (message.qos < 1) {
    throw std::invalid_argument("VDA5050 order outbox requires MQTT QoS 1+");
  }
  if (!session_->is_connected()) {
    session_->connect();
  }
  session_->publish(
      MqttMessage{message.topic, message.payload, message.qos, message.retain});
  return PublishResult{"mqtt-session",
                       message.topic,
                       target_,
                       message.message_id,
                       "BROKER_ACKNOWLEDGED"};
}

MqttCliOutboxTransport::MqttCliOutboxTransport(MqttClientConfig config,
                                               std::string executable,
                                               const int command_timeout_seconds)
    : publisher_(std::move(config), std::move(executable),
                 command_timeout_seconds) {}

PublishResult MqttCliOutboxTransport::publish(
    const Vda5050OutboxMessage& message) {
  if (message.qos < 1) {
    throw std::invalid_argument("VDA5050 order outbox requires MQTT QoS 1+");
  }
  auto result = publisher_.publish_message(
      message.topic, message.payload, message.qos, message.retain);
  result.message_id = message.message_id;
  result.delivery_phase = "BROKER_ACKNOWLEDGED";
  return result;
}

std::string to_string(const Vda5050OutboxWorkerStatus status) {
  switch (status) {
    case Vda5050OutboxWorkerStatus::NoMessage:
      return "NO_MESSAGE";
    case Vda5050OutboxWorkerStatus::Published:
      return "PUBLISHED";
    case Vda5050OutboxWorkerStatus::RetryScheduled:
      return "RETRY_SCHEDULED";
    case Vda5050OutboxWorkerStatus::Failed:
      return "FAILED";
    case Vda5050OutboxWorkerStatus::OwnershipLost:
      return "OWNERSHIP_LOST";
  }
  return "FAILED";
}

std::string vda5050_outbox_message_to_json(
    const Vda5050OutboxMessage& message) {
  std::ostringstream out;
  out << "{"
      << "\"messageId\":" << quote(message.message_id) << ","
      << "\"enqueueSequence\":" << message.enqueue_sequence << ","
      << "\"deduplicationKey\":" << quote(message.deduplication_key)
      << ","
      << "\"orderId\":" << quote(message.order_id) << ","
      << "\"vehicleId\":" << quote(message.vehicle_id) << ","
      << "\"routeSegmentId\":"
      << (message.route_segment_id.empty() ? "null"
                                           : quote(message.route_segment_id))
      << ","
      << "\"controlCommandId\":"
      << (message.control_command_id.empty()
              ? "null"
              : quote(message.control_command_id))
      << ","
      << "\"messageType\":" << quote(message.message_type) << ","
      << "\"vdaOrderId\":" << quote(message.vda_order_id) << ","
      << "\"vdaOrderUpdateId\":" << message.vda_order_update_id << ","
      << "\"topic\":" << quote(message.topic) << ","
      << "\"qos\":" << message.qos << ","
      << "\"retain\":" << bool_json(message.retain) << ","
      << "\"status\":" << quote(to_string(message.status)) << ","
      << "\"attemptCount\":" << message.attempt_count << ","
      << "\"claimToken\":" << quote(message.claim_token) << ","
      << "\"claimedBy\":" << quote(message.claimed_by) << ","
      << "\"lastError\":" << quote(message.last_error)
      << "}";
  return out.str();
}

std::string vda5050_outbox_worker_result_to_json(
    const Vda5050OutboxWorkerResult& result) {
  std::ostringstream out;
  out << "{\"status\":" << quote(to_string(result.status));
  if (result.message) {
    out << ",\"message\":"
        << vda5050_outbox_message_to_json(*result.message);
  }
  if (result.publish) {
    out << ",\"publish\":{"
        << "\"mode\":" << quote(result.publish->mode) << ","
        << "\"topic\":" << quote(result.publish->topic) << ","
        << "\"target\":" << quote(result.publish->target) << ","
        << "\"messageId\":" << quote(result.publish->message_id) << ","
        << "\"deliveryPhase\":"
        << quote(result.publish->delivery_phase) << "}";
  }
  if (!result.error.empty()) {
    out << ",\"error\":" << quote(result.error);
  }
  out << "}";
  return out.str();
}

Vda5050OutboxWorker::Vda5050OutboxWorker(
    std::shared_ptr<Vda5050OutboxRepository> repository,
    std::shared_ptr<Vda5050OutboxTransport> transport,
    Vda5050OutboxWorkerConfig config)
    : repository_(std::move(repository)),
      transport_(std::move(transport)),
      config_(std::move(config)) {
  if (!repository_ || !transport_) {
    throw std::invalid_argument(
        "VDA5050 outbox worker requires repository and transport");
  }
  if (config_.worker_id.empty() || config_.lease_seconds < 1 ||
      config_.retry_base_seconds < 0 || config_.retry_max_seconds < 0 ||
      config_.retry_max_seconds < config_.retry_base_seconds ||
      config_.max_attempts < 1) {
    throw std::invalid_argument("invalid VDA5050 outbox worker config");
  }
}

int Vda5050OutboxWorker::retry_delay_seconds(
    const int attempt_count) const {
  long long delay = config_.retry_base_seconds;
  for (int attempt = 1; attempt < attempt_count; ++attempt) {
    delay = std::min<long long>(
        delay * 2,
        std::max(config_.retry_base_seconds, config_.retry_max_seconds));
  }
  return static_cast<int>(std::min<long long>(
      delay, std::numeric_limits<int>::max()));
}

Vda5050OutboxWorkerResult Vda5050OutboxWorker::run_once() {
  const auto claimed =
      repository_->claim_next(config_.worker_id, config_.lease_seconds);
  if (!claimed) {
    return {Vda5050OutboxWorkerStatus::NoMessage, std::nullopt, std::nullopt,
            ""};
  }

  try {
    const auto publish = transport_->publish(*claimed);
    const auto published = repository_->mark_published(
        claimed->message_id, config_.worker_id, claimed->claim_token);
    if (!published) {
      return {Vda5050OutboxWorkerStatus::OwnershipLost, claimed, publish,
              "outbox claim expired before broker acknowledgement was saved"};
    }
    return {Vda5050OutboxWorkerStatus::Published, published, publish, ""};
  } catch (const std::exception& error) {
    const auto failed = repository_->mark_failed(
        claimed->message_id, config_.worker_id, claimed->claim_token,
        error.what(), retry_delay_seconds(claimed->attempt_count),
        config_.max_attempts);
    if (!failed) {
      return {Vda5050OutboxWorkerStatus::OwnershipLost, claimed, std::nullopt,
              error.what()};
    }
    return {
        failed->status == Vda5050OutboxStatus::Failed
            ? Vda5050OutboxWorkerStatus::Failed
            : Vda5050OutboxWorkerStatus::RetryScheduled,
        failed,
        std::nullopt,
        error.what(),
    };
  }
}

std::vector<Vda5050OutboxWorkerResult> Vda5050OutboxWorker::drain(
    const std::size_t max_messages) {
  std::vector<Vda5050OutboxWorkerResult> results;
  results.reserve(max_messages);
  for (std::size_t index = 0; index < max_messages; ++index) {
    auto result = run_once();
    results.push_back(result);
    if (result.status == Vda5050OutboxWorkerStatus::NoMessage) {
      break;
    }
  }
  return results;
}

}  // namespace amr
