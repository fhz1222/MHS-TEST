#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "amr/mqtt_session.hpp"
#include "amr/publisher.hpp"
#include "amr/repository.hpp"

namespace amr {

class Vda5050OutboxTransport {
 public:
  virtual ~Vda5050OutboxTransport() = default;

  virtual PublishResult publish(
      const Vda5050OutboxMessage& message) = 0;
};

class MqttSessionOutboxTransport final : public Vda5050OutboxTransport {
 public:
  explicit MqttSessionOutboxTransport(std::shared_ptr<MqttSession> session,
                                      std::string target = "mqtt-session");

  PublishResult publish(const Vda5050OutboxMessage& message) override;

 private:
  std::shared_ptr<MqttSession> session_;
  std::string target_;
};

class MqttCliOutboxTransport final : public Vda5050OutboxTransport {
 public:
  explicit MqttCliOutboxTransport(
      MqttClientConfig config = MqttClientConfig{},
      std::string executable = "mosquitto_pub",
      int command_timeout_seconds = 5);

  PublishResult publish(const Vda5050OutboxMessage& message) override;

 private:
  MqttCliVdaOrderPublisher publisher_;
};

enum class Vda5050OutboxWorkerStatus {
  NoMessage,
  Published,
  RetryScheduled,
  Failed,
  OwnershipLost,
};

struct Vda5050OutboxWorkerConfig {
  std::string worker_id{"vda5050-outbox-worker"};
  int lease_seconds{30};
  int retry_base_seconds{1};
  int retry_max_seconds{60};
  int max_attempts{8};
};

struct Vda5050OutboxWorkerResult {
  Vda5050OutboxWorkerStatus status{Vda5050OutboxWorkerStatus::NoMessage};
  std::optional<Vda5050OutboxMessage> message;
  std::optional<PublishResult> publish;
  std::string error;
};

std::string to_string(Vda5050OutboxWorkerStatus status);

std::string vda5050_outbox_message_to_json(
    const Vda5050OutboxMessage& message);

std::string vda5050_outbox_worker_result_to_json(
    const Vda5050OutboxWorkerResult& result);

class Vda5050OutboxWorker {
 public:
  Vda5050OutboxWorker(
      std::shared_ptr<Vda5050OutboxRepository> repository,
      std::shared_ptr<Vda5050OutboxTransport> transport,
      Vda5050OutboxWorkerConfig config = Vda5050OutboxWorkerConfig{});

  Vda5050OutboxWorkerResult run_once();

  std::vector<Vda5050OutboxWorkerResult> drain(std::size_t max_messages);

 private:
  int retry_delay_seconds(int attempt_count) const;

  std::shared_ptr<Vda5050OutboxRepository> repository_;
  std::shared_ptr<Vda5050OutboxTransport> transport_;
  Vda5050OutboxWorkerConfig config_;
};

}  // namespace amr
