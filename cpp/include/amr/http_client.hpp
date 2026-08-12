#pragma once

#include <cstddef>
#include <map>
#include <string>

namespace amr {

struct HttpClientResponse {
  int status{};
  std::string body;
  std::map<std::string, std::string> headers;
};

// A small dependency-free HTTP/1.1 client for internal, plain-HTTP service
// calls. It intentionally supports Connection: close only; TLS belongs at the
// deployment ingress rather than in this process-to-process adapter. timeout_ms
// is one monotonic deadline shared by address resolution, every connect
// candidate, request transmission and response reception. The platform's
// synchronous hostname resolver cannot be interrupted portably; its result is
// still rejected when it returns after the deadline, while numeric hosts bypass
// DNS entirely.
class SimpleHttpClient {
 public:
  explicit SimpleHttpClient(std::string base_url, int timeout_ms = 3000,
                            std::size_t max_response_bytes =
                                8U * 1024U * 1024U);

  HttpClientResponse get(const std::string& path) const;
  HttpClientResponse post_json(const std::string& path,
                               const std::string& body) const;

 private:
  HttpClientResponse request(const std::string& method,
                             const std::string& path,
                             const std::string& body) const;

  std::string host_;
  std::string host_header_;
  std::string base_path_;
  int port_{80};
  int timeout_ms_{3000};
  std::size_t max_response_bytes_{8U * 1024U * 1024U};
};

}  // namespace amr
