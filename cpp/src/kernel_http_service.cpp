#include "amr/kernel_http_service.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "amr/dispatch.hpp"
#include "amr/json.hpp"
#include "amr/kernel_gateway_bridge.hpp"
#include "amr/vda5050_outbox.hpp"

namespace amr {

namespace {

using Json = nlohmann::json;

std::vector<std::string> split_path(const std::string& path) {
  std::vector<std::string> parts;
  std::stringstream stream(path);
  std::string part;
  while (std::getline(stream, part, '/')) {
    if (!part.empty()) {
      parts.push_back(part);
    }
  }
  return parts;
}

std::optional<std::size_t> field_value_start(const std::string& payload,
                                             const std::string& key) {
  const auto key_token = quote(key);
  const auto key_position = payload.find(key_token);
  if (key_position == std::string::npos) {
    return std::nullopt;
  }
  const auto colon_position = payload.find(':', key_position + key_token.size());
  if (colon_position == std::string::npos) {
    return std::nullopt;
  }
  for (auto index = colon_position + 1; index < payload.size(); ++index) {
    if (!std::isspace(static_cast<unsigned char>(payload[index]))) {
      return index;
    }
  }
  return std::nullopt;
}

std::optional<std::string> json_string_field(const std::string& payload,
                                             const std::string& key) {
  const auto start = field_value_start(payload, key);
  if (!start || *start >= payload.size() || payload[*start] != '"') {
    return std::nullopt;
  }
  std::ostringstream out;
  for (auto index = *start + 1; index < payload.size(); ++index) {
    const char ch = payload[index];
    if (ch == '"') {
      return out.str();
    }
    if (ch == '\\' && index + 1 < payload.size()) {
      out << payload[index + 1];
      ++index;
      continue;
    }
    out << ch;
  }
  return std::nullopt;
}

std::optional<std::string> request_header(const HttpRequest& request,
                                          const std::string& expected_name) {
  for (const auto& header : request.headers) {
    std::string normalized;
    normalized.reserve(header.first.size());
    for (const auto character : header.first) {
      normalized.push_back(static_cast<char>(
          std::tolower(static_cast<unsigned char>(character))));
    }
    if (normalized == expected_name) {
      return header.second;
    }
  }
  return std::nullopt;
}

bool is_visible_ascii_token(const std::string& value) {
  return !value.empty() && value.size() <= 128U &&
         std::all_of(value.begin(), value.end(), [](const char character) {
           const auto byte = static_cast<unsigned char>(character);
           return byte >= 0x21U && byte <= 0x7eU;
         });
}

bool is_valid_control_reason(const std::string& value) {
  return !value.empty() && value.size() <= 1024U &&
         std::any_of(value.begin(), value.end(), [](const char character) {
           return character != ' ';
         }) &&
         std::none_of(value.begin(), value.end(), [](const char character) {
           const auto byte = static_cast<unsigned char>(character);
           return byte < 0x20U || byte == 0x7fU;
         });
}

struct ParsedOrderControlRequest {
  std::optional<OrderControlRequest> request;
  std::string error_code;
  std::string error_message;
};

ParsedOrderControlRequest parse_order_control_request(
    const HttpRequest& request) {
  const auto idempotency_key =
      request_header(request, "idempotency-key");
  if (!idempotency_key || !is_visible_ascii_token(*idempotency_key)) {
    return {std::nullopt,
            idempotency_key ? "VALIDATION_ERROR"
                            : "IDEMPOTENCY_KEY_REQUIRED",
            idempotency_key
                ? "Idempotency-Key must contain 1-128 visible ASCII characters"
                : "Idempotency-Key header is required"};
  }
  try {
    bool duplicate_key = false;
    std::vector<std::set<std::string>> object_keys;
    const auto body = Json::parse(
        request.body,
        [&](const int, const Json::parse_event_t event, Json& value) {
          if (event == Json::parse_event_t::object_start) {
            object_keys.emplace_back();
          } else if (event == Json::parse_event_t::key) {
            if (object_keys.empty() ||
                !object_keys.back().insert(value.get<std::string>()).second) {
              duplicate_key = true;
            }
          } else if (event == Json::parse_event_t::object_end) {
            if (object_keys.empty()) {
              duplicate_key = true;
            } else {
              object_keys.pop_back();
            }
          }
          return true;
        },
        true, false);
    if (duplicate_key || !object_keys.empty()) {
      return {std::nullopt, "VALIDATION_ERROR",
              "Request body must not contain duplicate JSON keys"};
    }
    if (!body.is_object() || body.size() != 1U ||
        !body.contains("reason") || !body.at("reason").is_string()) {
      return {std::nullopt, "VALIDATION_ERROR",
              "Request body must be exactly {\"reason\": string}"};
    }
    const auto reason = body.at("reason").get<std::string>();
    if (!is_valid_control_reason(reason)) {
      return {std::nullopt, "VALIDATION_ERROR",
              "reason must contain 1-1024 non-control bytes and not be blank"};
    }
    return {OrderControlRequest{*idempotency_key, reason, ""}, "", ""};
  } catch (const nlohmann::json::exception&) {
    return {std::nullopt, "VALIDATION_ERROR",
            "Request body must be valid JSON"};
  }
}

std::optional<int> json_int_field(const std::string& payload,
                                  const std::string& key) {
  const auto start = field_value_start(payload, key);
  if (!start) {
    return std::nullopt;
  }
  std::size_t end = *start;
  while (end < payload.size() &&
         (std::isdigit(static_cast<unsigned char>(payload[end])) ||
          payload[end] == '-')) {
    ++end;
  }
  if (end == *start) {
    return std::nullopt;
  }
  return std::stoi(payload.substr(*start, end - *start));
}

HttpResponse json_response(const int status, const std::string& body) {
  HttpResponse response;
  response.status = status;
  response.body = body;
  return response;
}

std::string success_envelope(const std::string& data_json) {
  return "{\"success\":true,\"data\":" + data_json +
         ",\"error\":null,\"requestId\":\"req_cpp\"}";
}

std::string error_envelope(const std::string& code,
                           const std::string& message) {
  return "{\"success\":false,\"data\":null,\"error\":{\"code\":" +
         quote(code) + ",\"message\":" + quote(message) +
         "},\"requestId\":\"req_cpp\"}";
}

std::string vehicle_to_json(const Vehicle& vehicle) {
  std::ostringstream out;
  out << "{"
      << "\"vehicleId\":" << quote(vehicle.vehicle_id) << ","
      << "\"fleetId\":" << quote(vehicle.fleet_id) << ","
      << "\"code\":" << quote(vehicle.code) << ","
      << "\"manufacturer\":" << quote(vehicle.manufacturer) << ","
      << "\"serialNumber\":" << quote(vehicle.serial_number) << ","
      << "\"model\":" << quote(vehicle.model) << ","
      << "\"status\":" << quote(to_string(vehicle.status)) << ","
      << "\"connectionStatus\":" << quote(to_string(vehicle.connection_status))
      << ","
      << "\"batteryLevel\":" << vehicle.battery_level << ","
      << "\"floorCode\":" << quote(vehicle.floor_code) << ","
      << "\"x\":" << vehicle.x << ","
      << "\"y\":" << vehicle.y << ","
      << "\"yaw\":" << vehicle.yaw << ","
      << "\"loaded\":" << bool_json(vehicle.loaded) << ","
      << "\"currentOrderId\":" << quote(vehicle.current_order_id)
      << "}";
  return out.str();
}

std::string kernel_heartbeat_outcome_to_json(
    const KernelHeartbeatOutcome& outcome) {
  std::ostringstream out;
  out << "{"
      << "\"assessment\":"
      << vehicle_heartbeat_assessment_to_json(outcome.assessment);
  if (outcome.vehicle) {
    out << ",\"vehicle\":" << vehicle_to_json(*outcome.vehicle);
  }
  if (outcome.order) {
    out << ",\"order\":" << transport_order_to_json(*outcome.order);
  }
  out << "}";
  return out.str();
}

std::string order_list_to_json(const std::vector<TransportOrder>& orders) {
  std::ostringstream out;
  out << "{\"items\":[";
  for (std::size_t index = 0; index < orders.size(); ++index) {
    if (index > 0) {
      out << ",";
    }
    out << transport_order_to_json(orders[index]);
  }
  out << "]}";
  return out.str();
}

std::string vehicle_list_to_json(const std::vector<Vehicle>& vehicles) {
  std::ostringstream out;
  out << "{\"items\":[";
  for (std::size_t index = 0; index < vehicles.size(); ++index) {
    if (index > 0) {
      out << ",";
    }
    out << vehicle_to_json(vehicles[index]);
  }
  out << "]}";
  return out.str();
}

CreateTransportOrderRequest parse_create_order_request(
    const std::string& body) {
  CreateTransportOrderRequest request;
  request.external_order_id =
      json_string_field(body, "externalOrderId").value_or("");
  request.source_system = json_string_field(body, "sourceSystem").value_or("WMS");
  request.pickup_location_code =
      json_string_field(body, "pickupLocationCode").value_or("");
  request.dropoff_location_code =
      json_string_field(body, "dropoffLocationCode").value_or("");
  request.priority = json_int_field(body, "priority").value_or(50);
  request.site_code = json_string_field(body, "siteCode").value_or("");

  if (request.external_order_id.empty() ||
      request.pickup_location_code.empty() ||
      request.dropoff_location_code.empty()) {
    throw std::invalid_argument(
        "externalOrderId, pickupLocationCode and dropoffLocationCode are required");
  }
  return request;
}

std::string rmf_dispatch_request_to_json(const RmfTaskRequest& request,
                                         const std::string& requester,
                                         const std::string& fleet_name) {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  const auto unix_millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                               now)
                               .count();
  std::ostringstream out;
  out << "{"
      << "\"request\":" << rmf_task_request_to_json(request) << ","
      << "\"apiRequest\":"
      << build_rmf_dispatch_api_request_json(request, unix_millis, requester,
                                             fleet_name)
      << "}";
  return out.str();
}

std::string rmf_submission_result_to_json(
    const RmfTaskSubmission& submission,
    const std::optional<TransportOrder>& order, const bool replayed,
    const std::string& reason_code, const std::string& reason_message) {
  std::ostringstream out;
  out << "{\"submission\":" << rmf_task_submission_to_json(submission)
      << ",\"idempotentReplay\":" << bool_json(replayed)
      << ",\"reasonCode\":" << quote(reason_code)
      << ",\"reasonMessage\":" << quote(reason_message);
  if (order) {
    out << ",\"order\":" << transport_order_to_json(*order);
  }
  out << "}";
  return out.str();
}

}  // namespace

KernelHttpService::KernelHttpService() = default;

KernelHttpService::KernelHttpService(KernelEngine kernel)
    : kernel_(std::move(kernel)) {}

HttpResponse KernelHttpService::handle_request(const HttpRequest& request) {
  const auto parts = split_path(request.path);

  if (request.method == "GET" && request.path == "/healthz") {
    return json_response(
        200,
        success_envelope("{\"status\":\"ok\",\"service\":\"kernel-service-cpp\"}"));
  }

  if (request.method == "POST" && request.path == "/internal/v1/vda5050/state") {
    const auto result = apply_vda5050_inbound_to_kernel(
        kernel_, Vda5050InboundMessage{
                     Vda5050InboundChannel::State,
                     "",
                     "",
                     request.path,
                     request.body,
                 });
    if (result.applied) {
      return json_response(
          202, success_envelope(kernel_inbound_state_result_to_json(result)));
    }
    if (result.reason == "INVALID_VDA5050_STATE") {
      return json_response(400, error_envelope("INVALID_VDA5050_STATE",
                                               "Invalid VDA5050 state payload"));
    }
    if (result.reason == "ORDER_NOT_FOUND") {
      return json_response(404, error_envelope("ORDER_NOT_FOUND",
                                               "VDA5050 state order not found"));
    }
    if (result.reason == "VDA5050_STATE_NOT_CURRENT" ||
        result.reason == "TASK_FAILURE_STATE_NOT_CURRENT" ||
        result.reason == "VDA5050_CONTROL_ACK_INCONSISTENT") {
      const auto code =
          result.reason == "VDA5050_CONTROL_ACK_INCONSISTENT"
              ? "VDA5050_CONTROL_ACK_INCONSISTENT"
              : "VDA5050_STATE_NOT_CURRENT";
      return json_response(
          409, error_envelope(
                   code,
                   result.reason == "VDA5050_CONTROL_ACK_INCONSISTENT"
                       ? "Terminal pause control acknowledgement conflicts "
                         "with the linked paused state"
                       : "VDA5050 state does not match current dispatch"));
    }
    return json_response(400, error_envelope(result.reason, "State not applied"));
  }

  if (request.method == "POST" &&
      request.path == "/internal/v1/vda5050/connection") {
    const auto manufacturer =
        json_string_field(request.body, "manufacturer").value_or("");
    const auto serial_number =
        json_string_field(request.body, "serialNumber").value_or("");
    if (manufacturer.empty() || serial_number.empty()) {
      return json_response(400, error_envelope(
                                    "VALIDATION_ERROR",
                                    "manufacturer and serialNumber are required"));
    }

    const auto result = apply_vda5050_inbound_to_kernel(
        kernel_, Vda5050InboundMessage{
                     Vda5050InboundChannel::Connection,
                     manufacturer,
                     serial_number,
                     request.path,
                     request.body,
                 });
    if (result.reason == "INVALID_VDA5050_CONNECTION") {
      return json_response(400, error_envelope(
                                    "INVALID_VDA5050_CONNECTION",
                                    "Invalid VDA5050 connection payload"));
    }
    if (result.reason == "VEHICLE_NOT_FOUND") {
      return json_response(404, error_envelope("VEHICLE_NOT_FOUND",
                                               "VDA5050 vehicle not found"));
    }
    return json_response(
        202, success_envelope(kernel_inbound_state_result_to_json(result)));
  }

  if (request.method == "POST" && parts.size() == 6 &&
      parts[0] == "internal" && parts[1] == "v1" && parts[2] == "rmf" &&
      parts[3] == "transport-orders" && parts[5] == "dispatch") {
    const auto rmf_request = kernel_.begin_rmf_dispatch(parts[4]);
    if (!rmf_request) {
      if (!kernel_.get_order(parts[4])) {
        return json_response(
            404, error_envelope("ORDER_NOT_FOUND", "Transport order not found"));
      }
      return json_response(
          409, error_envelope("RMF_DISPATCH_NOT_ALLOWED",
                              "Transport order cannot begin RMF dispatch"));
    }
    const auto requester =
        json_string_field(request.body, "requester").value_or("mhs-kernel");
    const auto fleet_name =
        json_string_field(request.body, "fleetName").value_or("");
    return json_response(
        202, success_envelope(rmf_dispatch_request_to_json(
                 *rmf_request, requester, fleet_name)));
  }

  if (request.method == "GET" && parts.size() == 6 &&
      parts[0] == "internal" && parts[1] == "v1" && parts[2] == "rmf" &&
      parts[3] == "transport-orders" && parts[5] == "dispatch") {
    const auto snapshot = kernel_.get_rmf_dispatch_snapshot(parts[4]);
    if (!snapshot.order) {
      return json_response(
          404, error_envelope("ORDER_NOT_FOUND", "Transport order not found"));
    }
    const auto& order = snapshot.order;
    const auto& dispatch = snapshot.dispatch;
    const auto& receipt = snapshot.receipt;
    const auto& outbox = snapshot.outbox;
    if (receipt &&
        ((receipt->phase == RmfSubmissionReceiptPhase::Applied && !dispatch) ||
         (receipt->phase == RmfSubmissionReceiptPhase::Rejected && dispatch))) {
      return json_response(
          500,
          error_envelope("RMF_SUBMISSION_STATE_INCONSISTENT",
                         "RMF receipt and dispatch result are inconsistent"));
    }
    if (kernel_.transactional_outbox_enabled() && dispatch && !outbox) {
      return json_response(
          500,
          error_envelope("VDA5050_OUTBOX_STATE_INCONSISTENT",
                         "Persisted dispatch has no VDA5050 outbox message"));
    }
    if (!dispatch) {
      const auto phase = order->status == TransportOrderStatus::ManualRequired
                             ? "REJECTED"
                             : "PENDING";
      if (receipt && receipt->phase == RmfSubmissionReceiptPhase::Rejected) {
        return json_response(
            200,
            success_envelope(
                "{\"phase\":\"REJECTED\",\"result\":" +
                rmf_submission_result_to_json(
                    receipt->submission, order, false, receipt->reason_code,
                    receipt->reason_message) +
                "}"));
      }
      return json_response(
          200, success_envelope("{\"phase\":" + quote(phase) +
                                ",\"order\":" +
                                transport_order_to_json(*order) + "}"));
    }
    auto data = "{\"phase\":\"APPLIED\",\"dispatch\":" +
                dispatch_result_to_json(*dispatch);
    if (outbox) {
      data += ",\"delivery\":" +
              vda5050_outbox_message_to_json(*outbox);
    }
    data += "}";
    return json_response(200, success_envelope(data));
  }

  if (request.method == "POST" && parts.size() == 6 &&
      parts[0] == "internal" && parts[1] == "v1" && parts[2] == "rmf" &&
      parts[3] == "transport-orders" && parts[5] == "submission") {
    const auto submission = parse_rmf_task_submission_json(request.body);
    if (!submission) {
      return json_response(
          400, error_envelope("INVALID_RMF_TASK_SUBMISSION",
                              "Invalid RMF task submission payload"));
    }

    const auto result =
        kernel_.apply_rmf_task_submission_result(parts[4], *submission);
    if (result.status == RmfSubmissionApplyStatus::Applied && result.outcome) {
      return json_response(
          result.replayed ? 200 : 202,
          success_envelope(kernel_dispatch_outcome_to_json(*result.outcome)));
    }
    if (result.status == RmfSubmissionApplyStatus::Rejected) {
      return json_response(
          result.replayed ? 200 : 202,
          success_envelope(rmf_submission_result_to_json(
              *submission, result.order, result.replayed, result.reason_code,
              result.reason_message)));
    }
    if (result.status == RmfSubmissionApplyStatus::NotFound) {
      return json_response(
          404, error_envelope("ORDER_NOT_FOUND", "Transport order not found"));
    }
    if (result.status == RmfSubmissionApplyStatus::Conflict) {
      return json_response(
          409, error_envelope(result.reason_code, result.reason_message));
    }
    if (result.status == RmfSubmissionApplyStatus::Inconsistent) {
      return json_response(
          500, error_envelope(result.reason_code, result.reason_message));
    }
    return json_response(
        409, error_envelope(result.reason_code, result.reason_message));
  }

  if (request.method == "POST" && parts.size() == 6 &&
      parts[0] == "internal" && parts[1] == "v1" && parts[2] == "rmf" &&
      parts[3] == "transport-orders" &&
      parts[5] == "navigation-intents") {
    const auto intent = parse_rmf_navigation_intent_json(request.body);
    if (!intent) {
      return json_response(
          400, error_envelope("INVALID_RMF_NAVIGATION_INTENT",
                              "Invalid RMF navigation intent payload"));
    }
    const auto result =
        kernel_.apply_rmf_navigation_intent_result(parts[4], *intent);
    if (result.status == RmfSubmissionApplyStatus::Applied && result.outcome) {
      return json_response(
          result.replayed ? 200 : 202,
          success_envelope(kernel_dispatch_outcome_to_json(*result.outcome)));
    }
    if (result.status == RmfSubmissionApplyStatus::NotFound) {
      return json_response(
          404, error_envelope(result.reason_code, result.reason_message));
    }
    if (result.status == RmfSubmissionApplyStatus::Inconsistent) {
      return json_response(
          500, error_envelope(result.reason_code, result.reason_message));
    }
    return json_response(
        409, error_envelope(result.reason_code, result.reason_message));
  }

  if (request.method == "POST" && parts.size() == 6 &&
      parts[0] == "internal" && parts[1] == "v1" &&
      parts[2] == "recovery" && parts[3] == "vehicles" &&
      parts[5] == "heartbeat-timeout") {
    const auto age_ms = json_int_field(request.body, "ageMs");
    if (!age_ms || *age_ms < 0) {
      return json_response(400, error_envelope(
                                    "VALIDATION_ERROR",
                                    "ageMs must be a non-negative integer"));
    }

    const auto outcome = kernel_.handle_vehicle_heartbeat_timeout(
        parts[4], std::chrono::milliseconds(*age_ms));
    if (!outcome.vehicle) {
      return json_response(404,
                           error_envelope("VEHICLE_NOT_FOUND",
                                          "Vehicle not found"));
    }
    return json_response(202,
                         success_envelope(
                             kernel_heartbeat_outcome_to_json(outcome)));
  }

  if (request.method == "GET" && request.path == "/api/v1/transport-orders") {
    return json_response(200,
                         success_envelope(order_list_to_json(kernel_.list_orders())));
  }

  if (request.method == "POST" && request.path == "/api/v1/transport-orders") {
    try {
      const auto order = kernel_.create_order(parse_create_order_request(request.body));
      return json_response(202, success_envelope(transport_order_to_json(order)));
    } catch (const SiteOrderIntakePaused& exc) {
      return json_response(
          409, error_envelope("SITE_ORDER_INTAKE_PAUSED", exc.what()));
    } catch (const std::exception& exc) {
      return json_response(400, error_envelope("VALIDATION_ERROR", exc.what()));
    }
  }

  if (request.method == "GET" && parts.size() == 4 && parts[0] == "api" &&
      parts[1] == "v1" && parts[2] == "transport-orders") {
    const auto order = kernel_.get_order(parts[3]);
    if (!order) {
      return json_response(
          404, error_envelope("ORDER_NOT_FOUND", "Transport order not found"));
    }
    return json_response(200, success_envelope(transport_order_to_json(*order)));
  }

  if (request.method == "GET" && parts.size() == 6 && parts[0] == "api" &&
      parts[1] == "v1" && parts[2] == "transport-orders" &&
      parts[4] == "control-commands") {
    const auto result =
        kernel_.get_order_control_command(parts[3], parts[5]);
    if (result.status == KernelOrderControlRequestStatus::Accepted) {
      return json_response(
          200, success_envelope(
                   kernel_order_control_request_result_to_json(result, false)));
    }
    const int status =
        result.status == KernelOrderControlRequestStatus::NotFound ? 404 : 409;
    return json_response(
        status,
        error_envelope(result.reason_code.empty()
                           ? "ORDER_CONTROL_COMMAND_NOT_FOUND"
                           : result.reason_code,
                       result.reason_message.empty()
                           ? "Order control command not found"
                           : result.reason_message));
  }

  if (request.method == "POST" && parts.size() == 5 && parts[0] == "api" &&
      parts[1] == "v1" && parts[2] == "transport-orders") {
    const auto& order_id = parts[3];
    const auto& action = parts[4];
    if (action == "dispatch-dry-run") {
      const auto outcome = kernel_.dispatch_order(order_id);
      if (!outcome) {
        return json_response(404, error_envelope("ORDER_NOT_FOUND",
                                                 "Transport order not found"));
      }
      return json_response(202, success_envelope(kernel_dispatch_outcome_to_json(*outcome)));
    }
    if (action == "cancel") {
      const auto result = kernel_.request_order_cancel(order_id);
      if (result.status == KernelCancelRequestStatus::Accepted) {
        return json_response(
            202,
            success_envelope(kernel_cancel_request_result_to_json(result)));
      }
      const int status =
          result.status == KernelCancelRequestStatus::NotFound ? 404 : 409;
      return json_response(
          status,
          error_envelope(
              result.reason_code.empty() ? "ORDER_CANCEL_NOT_ALLOWED"
                                         : result.reason_code,
              result.reason_message.empty()
                  ? "Transport order cannot be canceled"
                  : result.reason_message));
    }
    if (action == "pause") {
      const auto parsed = parse_order_control_request(request);
      if (!parsed.request) {
        return json_response(
            400, error_envelope(parsed.error_code, parsed.error_message));
      }
      const auto result =
          kernel_.request_order_pause(order_id, *parsed.request);
      if (result.status == KernelOrderControlRequestStatus::Accepted) {
        return json_response(
            result.idempotent_replay ? 200 : 202,
            success_envelope(
                kernel_order_control_request_result_to_json(result)));
      }
      const int status =
          result.status == KernelOrderControlRequestStatus::NotFound ? 404
                                                                     : 409;
      return json_response(
          status,
          error_envelope(result.reason_code.empty()
                             ? "ORDER_PAUSE_NOT_ALLOWED"
                             : result.reason_code,
                         result.reason_message.empty()
                             ? "Transport order cannot be paused"
                             : result.reason_message));
    }
    if (action == "resume") {
      const auto parsed = parse_order_control_request(request);
      if (!parsed.request) {
        return json_response(
            400, error_envelope(parsed.error_code, parsed.error_message));
      }
      const auto result =
          kernel_.request_order_resume(order_id, *parsed.request);
      if (result.status == KernelOrderControlRequestStatus::Accepted) {
        return json_response(
            result.idempotent_replay ? 200 : 202,
            success_envelope(
                kernel_order_control_request_result_to_json(result)));
      }
      const int status =
          result.status == KernelOrderControlRequestStatus::NotFound ? 404
                                                                     : 409;
      return json_response(
          status,
          error_envelope(result.reason_code.empty()
                             ? "ORDER_RESUME_NOT_ALLOWED"
                             : result.reason_code,
                         result.reason_message.empty()
                             ? "Transport order cannot be resumed"
                             : result.reason_message));
    }
    if (action == "reassign") {
      const auto vehicle_id = json_string_field(request.body, "vehicleId");
      if (!vehicle_id || vehicle_id->empty()) {
        return json_response(
            400,
            error_envelope("VALIDATION_ERROR",
                           "vehicleId is required for reassignment"));
      }
      const auto outcome = kernel_.reassign_order(order_id, *vehicle_id);
      if (!outcome) {
        if (!kernel_.get_order(order_id)) {
          return json_response(
              404,
              error_envelope("ORDER_NOT_FOUND", "Transport order not found"));
        }
        return json_response(
            409,
            error_envelope(
                "ORDER_REASSIGN_NOT_ALLOWED",
                "Transport order cannot be reassigned while the target is unavailable or an outbox command is in flight"));
      }
      return json_response(202, success_envelope(kernel_dispatch_outcome_to_json(*outcome)));
    }
  }

  if (request.method == "PATCH" && parts.size() == 5 && parts[0] == "api" &&
      parts[1] == "v1" && parts[2] == "transport-orders" &&
      parts[4] == "priority") {
    return json_response(501, error_envelope("NOT_IMPLEMENTED",
                                             "Priority update is not implemented in C++ PoC"));
  }

  if (request.method == "GET" && request.path == "/api/v1/vehicles") {
    return json_response(200,
                         success_envelope(vehicle_list_to_json(kernel_.list_vehicles())));
  }

  if (request.method == "GET" && parts.size() == 4 && parts[0] == "api" &&
      parts[1] == "v1" && parts[2] == "vehicles") {
    const auto vehicle = kernel_.get_vehicle(parts[3]);
    if (!vehicle) {
      return json_response(404,
                           error_envelope("VEHICLE_NOT_FOUND", "Vehicle not found"));
    }
    return json_response(200, success_envelope(vehicle_to_json(*vehicle)));
  }

  if (request.method == "POST" && parts.size() == 5 && parts[0] == "api" &&
      parts[1] == "v1" && parts[2] == "vehicles" &&
      (parts[4] == "pause" || parts[4] == "resume")) {
    const auto parsed = parse_order_control_request(request);
    if (!parsed.request) {
      return json_response(
          400, error_envelope(parsed.error_code, parsed.error_message));
    }
    const bool pause = parts[4] == "pause";
    const auto result =
        pause ? kernel_.request_vehicle_pause(parts[3], *parsed.request)
              : kernel_.request_vehicle_resume(parts[3], *parsed.request);
    if (result.status == KernelOrderControlRequestStatus::Accepted) {
      return json_response(
          result.idempotent_replay ? 200 : 202,
          success_envelope(
              kernel_order_control_request_result_to_json(result)));
    }
    const int status =
        result.status == KernelOrderControlRequestStatus::NotFound ? 404 : 409;
    return json_response(
        status,
        error_envelope(
            result.reason_code.empty()
                ? (pause ? "VEHICLE_PAUSE_NOT_ALLOWED"
                         : "VEHICLE_RESUME_NOT_ALLOWED")
                : result.reason_code,
            result.reason_message.empty()
                ? (pause ? "Vehicle's active transport order cannot be paused"
                         : "Vehicle's active transport order cannot be resumed")
                : result.reason_message));
  }

  if (request.method == "POST" && parts.size() == 5 && parts[0] == "api" &&
      parts[1] == "v1" && parts[2] == "vehicles" && parts[4] == "release") {
    const auto vehicle = kernel_.manual_release_vehicle(parts[3]);
    if (!vehicle) {
      return json_response(404,
                           error_envelope("VEHICLE_NOT_FOUND", "Vehicle not found"));
    }
    return json_response(202, success_envelope(vehicle_to_json(*vehicle)));
  }

  return json_response(404, error_envelope("NOT_FOUND", "Route not found"));
}

}  // namespace amr
