#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "amr/http_client.hpp"

namespace {

using Clock = std::chrono::steady_clock;

void require(const bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class FileDescriptor {
 public:
  explicit FileDescriptor(const int value = -1) : value_(value) {}
  ~FileDescriptor() {
    if (value_ >= 0) {
      ::close(value_);
    }
  }
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  int get() const { return value_; }

 private:
  int value_;
};

class LoopbackListener {
 public:
  LoopbackListener() : socket_(::socket(AF_INET, SOCK_STREAM, 0)) {
    if (socket_.get() < 0) {
      throw std::runtime_error(std::string("failed to create test listener: ") +
                               std::strerror(errno));
    }
    int enabled = 1;
    if (::setsockopt(socket_.get(), SOL_SOCKET, SO_REUSEADDR, &enabled,
                     sizeof(enabled)) < 0) {
      throw std::runtime_error("failed to configure test listener");
    }
    int receive_buffer_bytes = 4096;
    if (::setsockopt(socket_.get(), SOL_SOCKET, SO_RCVBUF,
                     &receive_buffer_bytes, sizeof(receive_buffer_bytes)) < 0) {
      throw std::runtime_error("failed to limit test listener receive buffer");
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = 0;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(socket_.get(), reinterpret_cast<sockaddr*>(&address),
               sizeof(address)) < 0 ||
        ::listen(socket_.get(), 1) < 0) {
      throw std::runtime_error("failed to bind test listener");
    }

    socklen_t address_size = sizeof(address);
    if (::getsockname(socket_.get(), reinterpret_cast<sockaddr*>(&address),
                      &address_size) < 0) {
      throw std::runtime_error("failed to read test listener address");
    }
    port_ = ntohs(address.sin_port);
  }

  int accept_before_test_timeout() const {
    pollfd descriptor{};
    descriptor.fd = socket_.get();
    descriptor.events = POLLIN;
    const auto result = ::poll(&descriptor, 1, 2000);
    if (result <= 0) {
      throw std::runtime_error("test listener timed out waiting for a client");
    }
    const auto client = ::accept(socket_.get(), nullptr, nullptr);
    if (client < 0) {
      throw std::runtime_error("test listener failed to accept a client");
    }
    return client;
  }

  int port() const { return port_; }

 private:
  FileDescriptor socket_;
  int port_{};
};

std::string read_request(const int client) {
  std::string request;
  char buffer[1024];
  std::size_t expected_size = std::string::npos;
  while (expected_size == std::string::npos || request.size() < expected_size) {
    pollfd descriptor{};
    descriptor.fd = client;
    descriptor.events = POLLIN;
    if (::poll(&descriptor, 1, 2000) <= 0) {
      throw std::runtime_error("test server timed out reading request");
    }
    const auto received = ::recv(client, buffer, sizeof(buffer), 0);
    if (received <= 0) {
      throw std::runtime_error("test server failed to read request");
    }
    request.append(buffer, static_cast<std::size_t>(received));
    if (request.size() > 16U * 1024U) {
      throw std::runtime_error("test request exceeded expected size");
    }
    const auto header_end = request.find("\r\n\r\n");
    if (header_end == std::string::npos) {
      continue;
    }
    expected_size = header_end + 4U;
    const auto length_start = request.find("Content-Length: ");
    if (length_start != std::string::npos && length_start < header_end) {
      const auto value_start = length_start + std::strlen("Content-Length: ");
      const auto value_end = request.find("\r\n", value_start);
      expected_size += static_cast<std::size_t>(
          std::stoul(request.substr(value_start, value_end - value_start)));
    }
  }
  return request;
}

void send_complete(const int client, const std::string& response) {
  std::size_t sent = 0;
  while (sent < response.size()) {
    const auto written = ::send(client, response.data() + sent,
                                response.size() - sent, MSG_NOSIGNAL);
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written <= 0) {
      throw std::runtime_error(std::string("test server send failed: ") +
                               std::strerror(errno));
    }
    sent += static_cast<std::size_t>(written);
  }
}

std::string loopback_url(const int port, const std::string& base_path = "") {
  return "http://127.0.0.1:" + std::to_string(port) + base_path;
}

void test_nonblocking_connect_send_and_receive() {
  LoopbackListener listener;
  std::string observed_request;
  std::exception_ptr server_failure;
  std::thread server([&] {
    try {
      FileDescriptor client(listener.accept_before_test_timeout());
      observed_request = read_request(client.get());
      send_complete(client.get(),
                    "HTTP/1.1 201 Created\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: 11\r\n"
                    "Connection: close\r\n\r\n"
                    "{\"ok\":true}");
    } catch (...) {
      server_failure = std::current_exception();
    }
  });

  std::optional<amr::HttpClientResponse> response;
  std::exception_ptr client_failure;
  try {
    amr::SimpleHttpClient client(loopback_url(listener.port(), "/internal/"),
                                 1000, 4096);
    response = client.post_json("/probe", "{\"request\":true}");
  } catch (...) {
    client_failure = std::current_exception();
  }
  server.join();
  if (server_failure) {
    std::rethrow_exception(server_failure);
  }
  if (client_failure) {
    std::rethrow_exception(client_failure);
  }

  require(response.has_value(), "fast HTTP request returned no response");
  require(response->status == 201, "fast HTTP request returned wrong status");
  require(response->body == "{\"ok\":true}",
          "fast HTTP request returned wrong body");
  require(response->headers.at("content-type") == "application/json",
          "fast HTTP request returned wrong content type");
  require(observed_request.find("POST /internal/probe HTTP/1.1\r\n") == 0,
          "HTTP client did not preserve the configured base path");
  require(observed_request.find("Content-Length: 16\r\n") !=
              std::string::npos,
          "HTTP client sent the wrong content length");
  require(observed_request.find("\r\n\r\n{\"request\":true}") !=
              std::string::npos,
          "HTTP client did not send the complete request body");
}

void test_slow_drip_uses_one_absolute_deadline() {
  LoopbackListener listener;
  std::exception_ptr server_failure;
  std::thread server([&] {
    try {
      FileDescriptor client(listener.accept_before_test_timeout());
      static_cast<void>(read_request(client.get()));
      const std::string response =
          "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
      for (const char byte : response) {
        const auto written = ::send(client.get(), &byte, 1, MSG_NOSIGNAL);
        if (written <= 0) {
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
    } catch (...) {
      server_failure = std::current_exception();
    }
  });

  const auto started = Clock::now();
  std::string failure_message;
  try {
    amr::SimpleHttpClient client(loopback_url(listener.port()), 160, 4096);
    static_cast<void>(client.get("/slow"));
  } catch (const std::runtime_error& error) {
    failure_message = error.what();
  }
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() -
                                                            started);
  server.join();
  if (server_failure) {
    std::rethrow_exception(server_failure);
  }

  require(failure_message.find("HTTP request timed out") != std::string::npos,
          "slow drip response did not hit the request deadline");
  require(elapsed >= std::chrono::milliseconds(80),
          "slow drip deadline fired implausibly early");
  require(elapsed < std::chrono::milliseconds(800),
          "slow drip extended the absolute request deadline");
}

void test_stalled_peer_cannot_extend_request_send_deadline() {
  LoopbackListener listener;
  std::exception_ptr server_failure;
  std::thread server([&] {
    try {
      FileDescriptor client(listener.accept_before_test_timeout());
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    } catch (...) {
      server_failure = std::current_exception();
    }
  });

  const auto started = Clock::now();
  std::string failure_message;
  try {
    amr::SimpleHttpClient client(loopback_url(listener.port()), 160, 4096);
    static_cast<void>(client.post_json("/blocked", std::string(8U * 1024U * 1024U,
                                                               'x')));
  } catch (const std::runtime_error& error) {
    failure_message = error.what();
  }
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() -
                                                            started);
  server.join();
  if (server_failure) {
    std::rethrow_exception(server_failure);
  }

  require(failure_message == "HTTP request timed out while sending request",
          "stalled peer did not hit the request send deadline");
  require(elapsed >= std::chrono::milliseconds(80),
          "request send deadline fired implausibly early");
  require(elapsed < std::chrono::milliseconds(800),
          "stalled peer extended the absolute request send deadline");
}

void test_response_limit_is_preserved() {
  LoopbackListener listener;
  std::exception_ptr server_failure;
  std::thread server([&] {
    try {
      FileDescriptor client(listener.accept_before_test_timeout());
      static_cast<void>(read_request(client.get()));
      send_complete(client.get(),
                    "HTTP/1.1 200 OK\r\nContent-Length: 128\r\n"
                    "Connection: close\r\n\r\n" +
                        std::string(128, 'x'));
    } catch (...) {
      server_failure = std::current_exception();
    }
  });

  std::string failure_message;
  try {
    amr::SimpleHttpClient client(loopback_url(listener.port()), 1000, 64);
    static_cast<void>(client.get("/oversized"));
  } catch (const std::runtime_error& error) {
    failure_message = error.what();
  }
  server.join();
  if (server_failure) {
    std::rethrow_exception(server_failure);
  }
  require(failure_message == "HTTP response exceeded the configured limit",
          "HTTP response limit was not enforced");
}

}  // namespace

int main() {
  test_nonblocking_connect_send_and_receive();
  test_slow_drip_uses_one_absolute_deadline();
  test_stalled_peer_cannot_extend_request_send_deadline();
  test_response_limit_is_preserved();
  return 0;
}
