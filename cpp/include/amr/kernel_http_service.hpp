#pragma once

#include "amr/http_server.hpp"
#include "amr/kernel.hpp"

namespace amr {

class KernelHttpService {
 public:
  KernelHttpService();
  explicit KernelHttpService(KernelEngine kernel);

  HttpResponse handle_request(const HttpRequest& request);

 private:
  KernelEngine kernel_;
};

}  // namespace amr
