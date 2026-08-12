#pragma once

#include <functional>
#include <map>
#include <string>

namespace amr {

struct HttpRequest {
  std::string method;
  std::string path;
  std::string body;
  std::map<std::string, std::string> headers;
  std::string query;
};

struct HttpResponse {
  int status{200};
  std::string content_type{"application/json"};
  std::string body;
};

using HttpHandler = std::function<HttpResponse(const HttpRequest&)>;

std::string http_reason_phrase(int status);

class SimpleHttpServer {
 public:
  SimpleHttpServer(std::string host, int port, HttpHandler handler);

  void serve_forever() const;

 private:
  std::string host_;
  int port_{};
  HttpHandler handler_;
};

}  // namespace amr
