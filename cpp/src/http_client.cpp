#include "amr/http_client.hpp"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace amr {

namespace {

using MonotonicClock = std::chrono::steady_clock;
using RequestDeadline = MonotonicClock::time_point;

class SocketHandle {
 public:
  explicit SocketHandle(const int fd) : fd_(fd) {}
  ~SocketHandle() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  SocketHandle(const SocketHandle&) = delete;
  SocketHandle& operator=(const SocketHandle&) = delete;
  int get() const { return fd_; }
  int release() {
    const auto fd = fd_;
    fd_ = -1;
    return fd;
  }

 private:
  int fd_;
};

class AddressInfoHandle {
 public:
  explicit AddressInfoHandle(addrinfo* addresses) : addresses_(addresses) {}
  ~AddressInfoHandle() {
    if (addresses_) {
      ::freeaddrinfo(addresses_);
    }
  }
  AddressInfoHandle(const AddressInfoHandle&) = delete;
  AddressInfoHandle& operator=(const AddressInfoHandle&) = delete;
  addrinfo* get() const { return addresses_; }

 private:
  addrinfo* addresses_;
};

std::string lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](const unsigned char ch) {
                   return static_cast<char>(std::tolower(ch));
                 });
  return value;
}

std::string trim(std::string value) {
  while (!value.empty() &&
         std::isspace(static_cast<unsigned char>(value.front()))) {
    value.erase(value.begin());
  }
  while (!value.empty() &&
         std::isspace(static_cast<unsigned char>(value.back()))) {
    value.pop_back();
  }
  return value;
}

int parse_port(const std::string& value) {
  if (value.empty() ||
      !std::all_of(value.begin(), value.end(), [](const unsigned char ch) {
        return std::isdigit(ch) != 0;
      })) {
    throw std::invalid_argument("HTTP base URL has an invalid port");
  }
  const auto port = std::stoi(value);
  if (port < 1 || port > 65535) {
    throw std::invalid_argument("HTTP base URL port is outside 1..65535");
  }
  return port;
}

[[noreturn]] void throw_timeout(const char* phase) {
  throw std::runtime_error(std::string("HTTP request timed out while ") + phase);
}

void require_time_remaining(const RequestDeadline deadline,
                            const char* phase) {
  if (MonotonicClock::now() >= deadline) {
    throw_timeout(phase);
  }
}

int poll_timeout_milliseconds(const RequestDeadline deadline,
                              const char* phase) {
  const auto now = MonotonicClock::now();
  if (now >= deadline) {
    throw_timeout(phase);
  }
  const auto remaining =
      std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count();
  return static_cast<int>(
      std::min<std::int64_t>(remaining, std::numeric_limits<int>::max()));
}

short wait_for_socket(const int fd, const short events,
                      const RequestDeadline deadline, const char* phase) {
  while (true) {
    pollfd descriptor{};
    descriptor.fd = fd;
    descriptor.events = events;
    const auto result =
        ::poll(&descriptor, 1, poll_timeout_milliseconds(deadline, phase));
    if (result > 0) {
      if ((descriptor.revents & POLLNVAL) != 0) {
        throw std::runtime_error("HTTP socket became invalid");
      }
      return descriptor.revents;
    }
    if (result == 0) {
      throw_timeout(phase);
    }
    if (errno != EINTR) {
      throw std::runtime_error(std::string("failed to wait for HTTP socket: ") +
                               std::strerror(errno));
    }
  }
}

void set_nonblocking(const int fd) {
  const auto flags = ::fcntl(fd, F_GETFL, 0);
  if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    throw std::runtime_error(std::string("failed to configure HTTP socket: ") +
                             std::strerror(errno));
  }
}

bool connect_before(const int fd, const sockaddr* address,
                    const socklen_t address_length,
                    const RequestDeadline deadline) {
  require_time_remaining(deadline, "connecting");
  if (::connect(fd, address, address_length) == 0) {
    return true;
  }
  if (errno == EISCONN) {
    return true;
  }
  if (errno != EINPROGRESS && errno != EALREADY && errno != EWOULDBLOCK &&
      errno != EINTR) {
    return false;
  }

  static_cast<void>(wait_for_socket(fd, POLLOUT, deadline, "connecting"));
  int socket_error = 0;
  socklen_t error_length = sizeof(socket_error);
  if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &error_length) < 0) {
    throw std::runtime_error(std::string("failed to inspect HTTP connection: ") +
                             std::strerror(errno));
  }
  return socket_error == 0;
}

void send_all_before(const int fd, const std::string& data,
                     const RequestDeadline deadline) {
  std::size_t sent = 0;
  while (sent < data.size()) {
    require_time_remaining(deadline, "sending request");
    const auto written =
        ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
    if (written > 0) {
      sent += static_cast<std::size_t>(written);
      continue;
    }
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      static_cast<void>(
          wait_for_socket(fd, POLLOUT, deadline, "sending request"));
      continue;
    }
    throw std::runtime_error(std::string("failed to send HTTP request: ") +
                             (written == 0 ? "connection closed"
                                           : std::strerror(errno)));
  }
}

bool is_numeric_host(const std::string& host) {
  in_addr ipv4{};
  in6_addr ipv6{};
  return ::inet_pton(AF_INET, host.c_str(), &ipv4) == 1 ||
         ::inet_pton(AF_INET6, host.c_str(), &ipv6) == 1;
}

HttpClientResponse parse_response(const std::string& raw) {
  const auto header_end = raw.find("\r\n\r\n");
  if (header_end == std::string::npos) {
    throw std::runtime_error("HTTP peer returned an invalid response");
  }

  std::istringstream headers(raw.substr(0, header_end));
  std::string status_line;
  std::getline(headers, status_line);
  if (!status_line.empty() && status_line.back() == '\r') {
    status_line.pop_back();
  }
  std::istringstream status_stream(status_line);
  std::string http_version;
  HttpClientResponse response;
  status_stream >> http_version >> response.status;
  if (http_version.rfind("HTTP/", 0) != 0 || response.status < 100 ||
      response.status > 599) {
    throw std::runtime_error("HTTP peer returned an invalid status line");
  }

  std::string line;
  while (std::getline(headers, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    const auto colon = line.find(':');
    if (colon == std::string::npos) {
      continue;
    }
    response.headers[lower(trim(line.substr(0, colon)))] =
        trim(line.substr(colon + 1));
  }
  response.body = raw.substr(header_end + 4);

  const auto content_length = response.headers.find("content-length");
  if (content_length != response.headers.end()) {
    const auto expected = static_cast<std::size_t>(
        std::stoull(content_length->second));
    if (response.body.size() != expected) {
      throw std::runtime_error("HTTP peer returned a truncated body");
    }
  }
  return response;
}

}  // namespace

SimpleHttpClient::SimpleHttpClient(std::string base_url, const int timeout_ms,
                                   const std::size_t max_response_bytes)
    : timeout_ms_(timeout_ms), max_response_bytes_(max_response_bytes) {
  constexpr const char* kScheme = "http://";
  if (base_url.rfind(kScheme, 0) != 0) {
    throw std::invalid_argument(
        "HTTP base URL must use plain http:// for the internal service");
  }
  if (timeout_ms_ <= 0) {
    throw std::invalid_argument("HTTP timeout must be positive");
  }
  if (max_response_bytes_ == 0U ||
      max_response_bytes_ > 8U * 1024U * 1024U) {
    throw std::invalid_argument(
        "HTTP response limit must be between 1 byte and 8 MiB");
  }

  const auto authority_start = std::char_traits<char>::length(kScheme);
  const auto path_start = base_url.find('/', authority_start);
  const auto authority = base_url.substr(
      authority_start,
      path_start == std::string::npos ? std::string::npos
                                      : path_start - authority_start);
  base_path_ =
      path_start == std::string::npos ? "" : base_url.substr(path_start);
  while (base_path_.size() > 1 && base_path_.back() == '/') {
    base_path_.pop_back();
  }
  if (base_path_ == "/") {
    base_path_.clear();
  }

  if (authority.empty() || authority.find('@') != std::string::npos) {
    throw std::invalid_argument("HTTP base URL has an invalid authority");
  }
  if (authority.front() == '[') {
    const auto closing = authority.find(']');
    if (closing == std::string::npos) {
      throw std::invalid_argument("HTTP base URL has an invalid IPv6 host");
    }
    host_ = authority.substr(1, closing - 1);
    host_header_ = authority.substr(0, closing + 1);
    if (closing + 1 < authority.size()) {
      if (authority[closing + 1] != ':') {
        throw std::invalid_argument("HTTP base URL has an invalid authority");
      }
      port_ = parse_port(authority.substr(closing + 2));
    }
  } else {
    const auto colon = authority.rfind(':');
    if (colon != std::string::npos) {
      host_ = authority.substr(0, colon);
      port_ = parse_port(authority.substr(colon + 1));
    } else {
      host_ = authority;
    }
    host_header_ = host_;
  }
  if (host_.empty()) {
    throw std::invalid_argument("HTTP base URL host is required");
  }
  if (port_ != 80) {
    host_header_ += ":" + std::to_string(port_);
  }
}

HttpClientResponse SimpleHttpClient::get(const std::string& path) const {
  return request("GET", path, "");
}

HttpClientResponse SimpleHttpClient::post_json(
    const std::string& path, const std::string& body) const {
  return request("POST", path, body);
}

HttpClientResponse SimpleHttpClient::request(
    const std::string& method, const std::string& path,
    const std::string& body) const {
  if (path.empty() || path.front() != '/') {
    throw std::invalid_argument("HTTP request path must start with /");
  }

  const auto deadline =
      MonotonicClock::now() + std::chrono::milliseconds(timeout_ms_);

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICSERV;
  if (is_numeric_host(host_)) {
    hints.ai_flags |= AI_NUMERICHOST;
  }
  addrinfo* resolved = nullptr;
  const auto port_text = std::to_string(port_);
  const auto resolve_status =
      ::getaddrinfo(host_.c_str(), port_text.c_str(), &hints, &resolved);
  AddressInfoHandle addresses(resolved);
  require_time_remaining(deadline, "resolving HTTP peer");
  if (resolve_status != 0) {
    throw std::runtime_error(std::string("failed to resolve HTTP peer: ") +
                             ::gai_strerror(resolve_status));
  }

  int connected_fd = -1;
  for (auto* address = addresses.get(); address; address = address->ai_next) {
    require_time_remaining(deadline, "connecting");
    const int fd =
        ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
    if (fd < 0) {
      continue;
    }
    SocketHandle candidate(fd);
    set_nonblocking(candidate.get());
    if (connect_before(candidate.get(), address->ai_addr,
                       static_cast<socklen_t>(address->ai_addrlen), deadline)) {
      connected_fd = candidate.release();
      break;
    }
  }
  if (connected_fd < 0) {
    throw std::runtime_error("failed to connect to HTTP peer");
  }
  SocketHandle socket(connected_fd);

  const auto target = base_path_ + path;
  std::ostringstream request_stream;
  request_stream << method << " " << target << " HTTP/1.1\r\n"
                 << "Host: " << host_header_ << "\r\n"
                 << "Accept: application/json\r\n"
                 << "Connection: close\r\n";
  if (method == "POST") {
    request_stream << "Content-Type: application/json\r\n"
                   << "Content-Length: " << body.size() << "\r\n";
  }
  request_stream << "\r\n" << body;
  send_all_before(socket.get(), request_stream.str(), deadline);

  std::string raw;
  char buffer[4096];
  while (true) {
    require_time_remaining(deadline, "reading response");
    const auto received = ::recv(socket.get(), buffer, sizeof(buffer), 0);
    if (received > 0) {
      raw.append(buffer, static_cast<std::size_t>(received));
      if (raw.size() > max_response_bytes_) {
        throw std::runtime_error(
            "HTTP response exceeded the configured limit");
      }
      continue;
    }
    if (received == 0) {
      break;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      static_cast<void>(
          wait_for_socket(socket.get(), POLLIN, deadline, "reading response"));
      continue;
    }
    throw std::runtime_error(std::string("failed to read HTTP response: ") +
                             std::strerror(errno));
  }
  require_time_remaining(deadline, "reading response");
  auto response = parse_response(raw);
  require_time_remaining(deadline, "parsing response");
  return response;
}

}  // namespace amr
