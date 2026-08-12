#include "amr/http_server.hpp"

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace amr {

std::string http_reason_phrase(const int status) {
  switch (status) {
    case 200:
      return "OK";
    case 201:
      return "Created";
    case 202:
      return "Accepted";
    case 400:
      return "Bad Request";
    case 401:
      return "Unauthorized";
    case 403:
      return "Forbidden";
    case 404:
      return "Not Found";
    case 409:
      return "Conflict";
    case 412:
      return "Precondition Failed";
    case 405:
      return "Method Not Allowed";
    case 413:
      return "Payload Too Large";
    case 415:
      return "Unsupported Media Type";
    case 422:
      return "Unprocessable Content";
    case 431:
      return "Request Header Fields Too Large";
    case 500:
      return "Internal Server Error";
    case 501:
      return "Not Implemented";
    case 503:
      return "Service Unavailable";
    default:
      return "OK";
  }
}

namespace {

constexpr std::size_t kMaxHeaderBytes = 64U * 1024U;
constexpr std::size_t kMaxBodyBytes = 4U * 1024U * 1024U;
constexpr auto kSocketTimeout = std::chrono::seconds(5);

using SteadyClock = std::chrono::steady_clock;
using IoDeadline = SteadyClock::time_point;

class PayloadTooLargeError : public std::runtime_error {
 public:
  PayloadTooLargeError() : std::runtime_error("HTTP payload is too large") {}
};

std::string trim_trailing_cr(const std::string& value) {
  if (!value.empty() && value.back() == '\r') {
    return value.substr(0, value.size() - 1);
  }
  return value;
}

std::string lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return value;
}

std::string trim_ascii_whitespace(const std::string& value) {
  const auto first = std::find_if_not(value.begin(), value.end(), [](char ch) {
    return ch == ' ' || ch == '\t';
  });
  const auto last = std::find_if_not(value.rbegin(), value.rend(), [](char ch) {
                      return ch == ' ' || ch == '\t';
                    }).base();
  if (first >= last) {
    return {};
  }
  return std::string(first, last);
}

bool send_all(const int fd, const std::string& data) {
  const auto deadline = SteadyClock::now() + kSocketTimeout;
  std::size_t sent = 0;
  while (sent < data.size()) {
    const auto now = SteadyClock::now();
    if (now >= deadline) {
      return false;
    }
    const auto remaining = deadline - now;
    const auto remaining_milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(remaining);
    const auto rounded_milliseconds =
        remaining_milliseconds +
        (remaining_milliseconds < remaining ? std::chrono::milliseconds(1)
                                             : std::chrono::milliseconds(0));
    const auto timeout = static_cast<int>(std::min<std::int64_t>(
        rounded_milliseconds.count(), std::numeric_limits<int>::max()));
    pollfd descriptor{fd, POLLOUT, 0};
    const auto ready = ::poll(&descriptor, 1, timeout);
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    if (ready <= 0 || (descriptor.revents & POLLNVAL) != 0) {
      return false;
    }
    const auto written = ::send(fd, data.data() + sent, data.size() - sent,
                                MSG_DONTWAIT | MSG_NOSIGNAL);
    if (written < 0 &&
        (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
      continue;
    }
    if (written <= 0) {
      return false;
    }
    sent += static_cast<std::size_t>(written);
  }
  return true;
}

ssize_t receive_before(const int fd, char* const buffer,
                       const std::size_t buffer_size,
                       const IoDeadline deadline) {
  while (true) {
    const auto now = SteadyClock::now();
    if (now >= deadline) {
      return -1;
    }
    const auto remaining = deadline - now;
    const auto remaining_milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(remaining);
    const auto rounded_milliseconds =
        remaining_milliseconds +
        (remaining_milliseconds < remaining ? std::chrono::milliseconds(1)
                                             : std::chrono::milliseconds(0));
    const auto timeout = static_cast<int>(std::min<std::int64_t>(
        rounded_milliseconds.count(), std::numeric_limits<int>::max()));
    pollfd descriptor{fd, POLLIN, 0};
    const auto ready = ::poll(&descriptor, 1, timeout);
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    if (ready <= 0 || (descriptor.revents & POLLNVAL) != 0) {
      return -1;
    }
    const auto received =
        ::recv(fd, buffer, buffer_size, MSG_DONTWAIT);
    if (received < 0 &&
        (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
      continue;
    }
    return received;
  }
}

bool valid_http_token(const std::string& value) {
  if (value.empty()) {
    return false;
  }
  return std::all_of(value.begin(), value.end(), [](const char character) {
    return (character >= '0' && character <= '9') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= 'a' && character <= 'z') || character == '!' ||
           character == '#' ||
           character == '$' || character == '%' || character == '&' ||
           character == '\'' || character == '*' || character == '+' ||
           character == '-' || character == '.' || character == '^' ||
           character == '_' || character == '`' || character == '|' ||
           character == '~';
  });
}

bool valid_header_value(const std::string& value) {
  return std::all_of(value.begin(), value.end(), [](const char character) {
    const auto byte = static_cast<unsigned char>(character);
    return character == '\t' || (byte >= 0x20U && byte != 0x7fU);
  });
}

bool valid_request_target(const std::string& value) {
  return !value.empty() && value.front() == '/' &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           const auto byte = static_cast<unsigned char>(character);
           return byte >= 0x21U && byte <= 0x7eU && character != '#';
         });
}

HttpRequest parse_http_request(const std::string& raw) {
  const auto header_end = raw.find("\r\n\r\n");
  if (header_end == std::string::npos) {
    throw std::invalid_argument("invalid HTTP request");
  }
  const auto raw_headers = raw.substr(0, header_end);
  for (std::size_t index = 0U; index < raw_headers.size(); ++index) {
    if ((raw_headers[index] == '\r' &&
         (index + 1U >= raw_headers.size() ||
          raw_headers[index + 1U] != '\n')) ||
        (raw_headers[index] == '\n' &&
         (index == 0U || raw_headers[index - 1U] != '\r'))) {
      throw std::invalid_argument("HTTP lines must use CRLF");
    }
  }

  std::istringstream stream(raw_headers);
  std::string request_line;
  std::getline(stream, request_line);
  request_line = trim_trailing_cr(request_line);

  HttpRequest request;
  const auto first_space = request_line.find(' ');
  if (first_space == std::string::npos) {
    throw std::invalid_argument("invalid HTTP request line");
  }
  const auto second_space = request_line.find(' ', first_space + 1U);
  if (second_space == std::string::npos ||
      request_line.find(' ', second_space + 1U) != std::string::npos) {
    throw std::invalid_argument("invalid HTTP request line");
  }
  request.method = request_line.substr(0U, first_space);
  const auto target = request_line.substr(
      first_space + 1U, second_space - first_space - 1U);
  const auto version = request_line.substr(second_space + 1U);
  if (!valid_http_token(request.method) ||
      !valid_request_target(target) || version != "HTTP/1.1") {
    throw std::invalid_argument("invalid HTTP request line");
  }
  const auto query_start = target.find('?');
  request.path = target.substr(0, query_start);
  if (query_start != std::string::npos) {
    request.query = target.substr(query_start + 1);
  }

  std::string header_line;
  while (std::getline(stream, header_line)) {
    header_line = trim_trailing_cr(header_line);
    const auto colon = header_line.find(':');
    if (colon == std::string::npos || colon == 0U) {
      throw std::invalid_argument("invalid HTTP header");
    }
    const auto name = header_line.substr(0, colon);
    if (!valid_http_token(name)) {
      throw std::invalid_argument("invalid HTTP header name");
    }
    const auto raw_value = header_line.substr(colon + 1U);
    if (!valid_header_value(raw_value)) {
      throw std::invalid_argument("invalid HTTP header value");
    }
    const auto value = trim_ascii_whitespace(raw_value);
    if (!request.headers.emplace(lower(name), value).second) {
      throw std::invalid_argument("invalid or duplicate HTTP header");
    }
  }
  const auto host = request.headers.find("host");
  if (host == request.headers.end() || host->second.empty()) {
    throw std::invalid_argument("HTTP/1.1 requires one non-empty Host header");
  }

  request.body = raw.substr(header_end + 4);
  return request;
}

std::string build_http_response(const HttpResponse& response) {
  std::ostringstream out;
  out << "HTTP/1.1 " << response.status << " "
      << http_reason_phrase(response.status) << "\r\n"
      << "Content-Type: " << response.content_type << "\r\n"
      << "Content-Length: " << response.body.size() << "\r\n"
      << "Connection: close\r\n\r\n"
      << response.body;
  return out.str();
}

struct RequestFraming {
  std::size_t content_length{};
};

RequestFraming request_framing_from_headers(const std::string& raw) {
  const auto header_end = raw.find("\r\n\r\n");
  if (header_end == std::string::npos) {
    throw std::invalid_argument("HTTP headers are incomplete");
  }

  const auto request = parse_http_request(raw.substr(0, header_end + 4U));
  RequestFraming framing;
  if (request.headers.count("transfer-encoding") != 0U) {
    throw std::invalid_argument("Transfer-Encoding is not supported");
  }
  const auto content_length = request.headers.find("content-length");
  if (content_length != request.headers.end()) {
    const auto& value = content_length->second;
    if (value.empty()) {
      throw std::invalid_argument("Content-Length must not be empty");
    }
    std::size_t parsed = 0U;
    for (const auto character : value) {
      if (character < '0' || character > '9') {
        throw std::invalid_argument(
            "Content-Length must be a non-negative integer");
      }
      const auto digit = static_cast<std::size_t>(character - '0');
      if (parsed > (kMaxBodyBytes - digit) / 10U) {
        throw PayloadTooLargeError();
      }
      parsed = parsed * 10U + digit;
    }
    framing.content_length = parsed;
  }
  return framing;
}

HttpResponse bad_request_response() {
  return HttpResponse{
      400,
      "application/json",
      "{\"success\":false,\"data\":null,"
      "\"error\":{\"code\":\"BAD_REQUEST\","
      "\"message\":\"Invalid HTTP request\"},"
      "\"requestId\":\"req_cpp\"}",
  };
}

HttpResponse internal_error_response() {
  return HttpResponse{
      500,
      "application/json",
      "{\"success\":false,\"data\":null,"
      "\"error\":{\"code\":\"INTERNAL_ERROR\","
      "\"message\":\"Request processing failed\"},"
      "\"requestId\":\"req_cpp\"}",
  };
}

HttpResponse header_too_large_response() {
  return HttpResponse{
      431,
      "application/json",
      "{\"success\":false,\"data\":null,"
      "\"error\":{\"code\":\"REQUEST_HEADER_FIELDS_TOO_LARGE\","
      "\"message\":\"HTTP request headers exceed 64 KiB\"},"
      "\"requestId\":\"req_cpp\"}",
  };
}

HttpResponse payload_too_large_response() {
  return HttpResponse{
      413,
      "application/json",
      "{\"success\":false,\"data\":null,"
      "\"error\":{\"code\":\"PAYLOAD_TOO_LARGE\","
      "\"message\":\"HTTP request body exceeds 4 MiB\"},"
      "\"requestId\":\"req_cpp\"}",
  };
}

void handle_client(const int client_fd, const HttpHandler& handler) {
  const auto read_deadline = SteadyClock::now() + kSocketTimeout;
  std::string raw;
  char buffer[4096];
  std::size_t header_end = std::string::npos;
  while (header_end == std::string::npos) {
    const auto received =
        receive_before(client_fd, buffer, sizeof(buffer), read_deadline);
    if (received <= 0) {
      return;
    }
    raw.append(buffer, static_cast<std::size_t>(received));
    header_end = raw.find("\r\n\r\n");
    if ((header_end == std::string::npos && raw.size() >= kMaxHeaderBytes) ||
        (header_end != std::string::npos &&
         header_end + 4U > kMaxHeaderBytes)) {
      send_all(client_fd, build_http_response(header_too_large_response()));
      return;
    }
  }

  RequestFraming framing;
  try {
    framing = request_framing_from_headers(raw);
  } catch (const PayloadTooLargeError&) {
    send_all(client_fd, build_http_response(payload_too_large_response()));
    return;
  } catch (const std::invalid_argument&) {
    send_all(client_fd, build_http_response(bad_request_response()));
    return;
  }
  const auto request_size = header_end + 4U + framing.content_length;
  raw.reserve(request_size);
  while (raw.size() < request_size) {
    const auto received =
        receive_before(client_fd, buffer, sizeof(buffer), read_deadline);
    if (received <= 0) {
      return;
    }
    raw.append(buffer, static_cast<std::size_t>(received));
  }
  raw.resize(request_size);

  HttpResponse response;
  try {
    response = handler(parse_http_request(raw));
  } catch (const std::invalid_argument&) {
    response = bad_request_response();
  } catch (const std::out_of_range&) {
    response = bad_request_response();
  } catch (const std::exception& error) {
    std::cerr << "HTTP request handler failed: " << error.what() << std::endl;
    response = internal_error_response();
  }

  send_all(client_fd, build_http_response(response));
}

}  // namespace

SimpleHttpServer::SimpleHttpServer(std::string host, const int port,
                                   HttpHandler handler)
    : host_(std::move(host)), port_(port), handler_(std::move(handler)) {
  if (!handler_) {
    throw std::invalid_argument("HTTP handler is required");
  }
}

void SimpleHttpServer::serve_forever() const {
  const int server_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd < 0) {
    throw std::runtime_error(std::string("socket failed: ") + std::strerror(errno));
  }

  int enabled = 1;
  ::setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<uint16_t>(port_));
  if (host_.empty() || host_ == "0.0.0.0") {
    address.sin_addr.s_addr = INADDR_ANY;
  } else if (::inet_pton(AF_INET, host_.c_str(), &address.sin_addr) != 1) {
    ::close(server_fd);
    throw std::runtime_error("only IPv4 literal host binding is supported");
  }

  if (::bind(server_fd, reinterpret_cast<sockaddr*>(&address),
             sizeof(address)) < 0) {
    ::close(server_fd);
    throw std::runtime_error(std::string("bind failed: ") + std::strerror(errno));
  }

  if (::listen(server_fd, 32) < 0) {
    ::close(server_fd);
    throw std::runtime_error(std::string("listen failed: ") + std::strerror(errno));
  }

  while (true) {
    const int client_fd = ::accept(server_fd, nullptr, nullptr);
    if (client_fd < 0) {
      continue;
    }
    handle_client(client_fd, handler_);
    ::close(client_fd);
  }
}

}  // namespace amr
