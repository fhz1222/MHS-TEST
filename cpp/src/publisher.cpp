#include "amr/publisher.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <sstream>
#include <system_error>
#include <utility>

#include <unistd.h>

#include "amr/vda5050.hpp"

namespace amr {

namespace {

std::atomic<std::uint64_t> temporary_file_sequence{0};

std::filesystem::path temporary_outbox_path(
    const std::filesystem::path& target) {
  return target.string() + ".tmp." + std::to_string(::getpid()) + "." +
         std::to_string(temporary_file_sequence.fetch_add(1));
}

void remove_if_present(const std::filesystem::path& path) {
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
}

}  // namespace

std::string safe_filename(const std::string& raw) {
  std::string result;
  result.reserve(raw.size());
  for (const char ch : raw) {
    const bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' ||
                         ch == '-';
    result.push_back(allowed ? ch : '_');
  }
  return result;
}

std::string shell_quote(const std::string& value) {
  std::string result = "'";
  for (const char ch : value) {
    if (ch == '\'') {
      result += "'\\''";
    } else {
      result.push_back(ch);
    }
  }
  result += "'";
  return result;
}

FileVdaOrderPublisher::FileVdaOrderPublisher(std::string outbox_dir,
                                             std::string topic_prefix)
    : outbox_dir_(std::move(outbox_dir)), topic_prefix_(std::move(topic_prefix)) {}

PublishResult FileVdaOrderPublisher::publish_order(
    const RouteSegment& segment, const std::string& vda_order_json) const {
  std::filesystem::create_directories(outbox_dir_);

  const auto filename =
      safe_filename(segment.order_id + "-" + segment.vda_order_id + "-" +
                    std::to_string(segment.order_update_id) + ".json");
  const auto target = std::filesystem::path(outbox_dir_) / filename;
  const auto temporary = temporary_outbox_path(target);

  std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("failed to open VDA5050 outbox file: " +
                             temporary.string());
  }
  out << vda_order_json << '\n';
  out.flush();
  if (!out) {
    out.close();
    remove_if_present(temporary);
    throw std::runtime_error("failed to flush VDA5050 outbox file: " +
                             temporary.string());
  }
  out.close();
  if (!out) {
    remove_if_present(temporary);
    throw std::runtime_error("failed to close VDA5050 outbox file: " +
                             temporary.string());
  }

  std::error_code rename_error;
  std::filesystem::rename(temporary, target, rename_error);
  if (rename_error) {
    remove_if_present(temporary);
    throw std::runtime_error("failed to publish VDA5050 outbox file: " +
                             target.string() + ": " +
                             rename_error.message());
  }

  return PublishResult{
      "file",
      topic_for(segment),
      target.string(),
      "",
      "PUBLISHED",
  };
}

std::string FileVdaOrderPublisher::topic_for(
    const RouteSegment& segment) const {
  return vda_order_topic(segment, topic_prefix_);
}

MqttCliVdaOrderPublisher::MqttCliVdaOrderPublisher(MqttClientConfig config,
                                                   std::string executable,
                                                   const int command_timeout_seconds)
    : config_(std::move(config)),
      executable_(std::move(executable)),
      command_timeout_seconds_(command_timeout_seconds) {
  if (command_timeout_seconds_ < 1) {
    throw std::invalid_argument("MQTT CLI publish timeout must be positive");
  }
}

std::string MqttCliVdaOrderPublisher::build_command(
    const RouteSegment& segment, const std::string& vda_order_json) const {
  return build_message_command(vda_order_topic(segment, config_.topic_prefix),
                               vda_order_json, config_.qos,
                               config_.retain);
}

std::string MqttCliVdaOrderPublisher::build_message_command(
    const std::string& topic, const std::string& payload, const int qos,
    const bool retain) const {
  std::ostringstream command;
  command << "timeout --signal=TERM --kill-after=1s "
          << command_timeout_seconds_ << "s " << shell_quote(executable_)
          << " -h " << shell_quote(config_.host)
          << " -p " << config_.port
          << " -t " << shell_quote(topic)
          << " -q " << qos
          << " -i " << shell_quote(config_.client_id);

  if (retain) {
    command << " -r";
  }
  if (!config_.username.empty()) {
    command << " -u " << shell_quote(config_.username);
  }
  if (!config_.password.empty()) {
    command << " -P " << shell_quote(config_.password);
  }

  command << " -m " << shell_quote(payload);
  return command.str();
}

PublishResult MqttCliVdaOrderPublisher::publish_order(
    const RouteSegment& segment, const std::string& vda_order_json) const {
  return publish_message(vda_order_topic(segment, config_.topic_prefix),
                         vda_order_json, config_.qos, config_.retain);
}

PublishResult MqttCliVdaOrderPublisher::publish_message(
    const std::string& topic, const std::string& payload, const int qos,
    const bool retain) const {
  const auto command = build_message_command(topic, payload, qos, retain);
  const int code = std::system(command.c_str());
  if (code != 0) {
    throw std::runtime_error("mosquitto_pub command failed with code " +
                             std::to_string(code));
  }
  return PublishResult{
      "mqtt-cli",
      topic,
      config_.host + ":" + std::to_string(config_.port),
      "",
      "BROKER_ACKNOWLEDGED",
  };
}

}  // namespace amr
