#include <iostream>
#include <stdexcept>
#include <string>

#include "amr/kernel_http_service.hpp"

namespace {

std::string order_id_from_response(const std::string& response) {
  constexpr const char* token = "\"orderId\":\"";
  const auto begin = response.find(token);
  if (begin == std::string::npos) {
    throw std::runtime_error("created response omitted orderId");
  }
  const auto value_begin = begin + std::char_traits<char>::length(token);
  const auto value_end = response.find('"', value_begin);
  if (value_end == std::string::npos) {
    throw std::runtime_error("created response has an invalid orderId");
  }
  return response.substr(value_begin, value_end - value_begin);
}

}  // namespace

int main() {
  amr::KernelHttpService service;

  const auto health = service.handle_request(
      amr::HttpRequest{"GET", "/healthz", ""});
  const auto created = service.handle_request(amr::HttpRequest{
      "POST",
      "/api/v1/transport-orders",
      "{\"externalOrderId\":\"WMS-HTTP-20260802-0001\","
      "\"sourceSystem\":\"WMS\","
      "\"pickupLocationCode\":\"PICK-01\","
      "\"dropoffLocationCode\":\"DROP-01\","
      "\"priority\":80}",
  });
  const auto orders = service.handle_request(
      amr::HttpRequest{"GET", "/api/v1/transport-orders", ""});
  const auto vehicles = service.handle_request(
      amr::HttpRequest{"GET", "/api/v1/vehicles", ""});
  const auto order_id = order_id_from_response(created.body);
  const auto dispatched = service.handle_request(amr::HttpRequest{
      "POST", "/api/v1/transport-orders/" + order_id + "/dispatch-dry-run",
      ""});
  const auto state_applied = service.handle_request(amr::HttpRequest{
      "POST",
      "/internal/v1/vda5050/state",
      "{\"manufacturer\":\"demo\","
      "\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_" + order_id + "\","
      "\"orderUpdateId\":1,"
      "\"lastNodeId\":\"N-DROP-01\",\"lastNodeSequenceId\":8,"
      "\"errors\":[]}",
  });

  std::cout << "{"
            << "\"health\":" << health.body << ","
            << "\"created\":" << created.body << ","
            << "\"orders\":" << orders.body << ","
            << "\"vehicles\":" << vehicles.body << ","
            << "\"dispatched\":" << dispatched.body << ","
            << "\"stateApplied\":" << state_applied.body << "}"
            << std::endl;
  return 0;
}
