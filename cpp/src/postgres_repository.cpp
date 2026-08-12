#include "amr/postgres_repository.hpp"

#include <sstream>
#include <stdexcept>
#include <utility>

#include "amr/json.hpp"
#include "amr/vda5050.hpp"

namespace amr {

namespace {

std::string int_text(const int value) {
  return std::to_string(value);
}

std::string double_text(const double value) {
  std::ostringstream out;
  out << value;
  return out.str();
}

std::string bool_text(const bool value) {
  return value ? "true" : "false";
}

int parse_int(const std::string& value, const int fallback = 0) {
  if (value.empty()) {
    return fallback;
  }
  return std::stoi(value);
}

long long parse_long_long(const std::string& value,
                          const long long fallback = 0) {
  if (value.empty()) {
    return fallback;
  }
  return std::stoll(value);
}

double parse_double(const std::string& value, const double fallback = 0.0) {
  if (value.empty()) {
    return fallback;
  }
  return std::stod(value);
}

bool parse_bool(const std::string& value) {
  return value == "true" || value == "t" || value == "1" || value == "TRUE";
}

bool is_lowercase_sha256(const std::string& value) {
  if (value.size() != 64U) {
    return false;
  }
  for (const char character : value) {
    if (!((character >= '0' && character <= '9') ||
          (character >= 'a' && character <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool has_non_space_character(const std::string& value) {
  return value.find_first_not_of(' ') != std::string::npos;
}

bool is_valid_control_restore_pair(const ControlCommand& command) {
  const bool has_order = command.restore_order_status.has_value();
  const bool has_vehicle = command.restore_vehicle_status.has_value();
  const bool has_step = has_non_space_character(command.restore_current_step);
  if (command.type == ControlCommandType::CancelOrder) {
    return !has_order && !has_vehicle && command.restore_current_step.empty();
  }
  if (!has_order || !has_vehicle || !has_step) {
    return false;
  }
  return (*command.restore_order_status == TransportOrderStatus::Assigned &&
          *command.restore_vehicle_status == VehicleStatus::Executing) ||
         (*command.restore_order_status ==
              TransportOrderStatus::GoingToPickup &&
          *command.restore_vehicle_status == VehicleStatus::GoingToPickup) ||
         (*command.restore_order_status == TransportOrderStatus::Picking &&
          *command.restore_vehicle_status == VehicleStatus::Picking) ||
         (*command.restore_order_status ==
              TransportOrderStatus::GoingToDropoff &&
          *command.restore_vehicle_status == VehicleStatus::GoingToDropoff) ||
         (*command.restore_order_status == TransportOrderStatus::Dropping &&
          *command.restore_vehicle_status == VehicleStatus::Dropping);
}

void require_valid_control_command(const ControlCommand& command) {
  const bool reason_required =
      command.type == ControlCommandType::StartPause ||
      command.type == ControlCommandType::StopPause;
  const bool invalid_vehicle_scope =
      command.request_scope == ControlRequestScope::Vehicle &&
      (command.vehicle_id.empty() || !reason_required);
  if ((command.request_scope != ControlRequestScope::Order &&
       command.request_scope != ControlRequestScope::Vehicle) ||
      invalid_vehicle_scope ||
      command.command_id.empty() || command.order_id.empty() ||
      command.command_sequence <= 0 || command.action_id.empty() ||
      command.header_id <= 0 || command.vda_order_id.empty() ||
      command.vda_order_update_id < 0 || command.idempotency_key.empty() ||
      command.idempotency_key.size() > 128U ||
      !has_non_space_character(command.idempotency_key) ||
      !is_lowercase_sha256(command.request_sha256) ||
      command.reason.size() > 1024U ||
      (reason_required && !has_non_space_character(command.reason)) ||
      (!command.reason.empty() &&
       !has_non_space_character(command.reason)) ||
      command.restore_current_step.size() > 256U ||
      !is_valid_control_restore_pair(command)) {
    throw std::invalid_argument("control command is incomplete or invalid");
  }
  const bool terminal_reason_required =
      command.status == ControlCommandStatus::Failed ||
      command.status == ControlCommandStatus::Superseded;
  if ((terminal_reason_required &&
       !has_non_space_character(command.failure_reason)) ||
      (!terminal_reason_required && !command.failure_reason.empty())) {
    throw std::invalid_argument(
        "control command terminal reason does not match status");
  }
}

void require_consistent_order_map_identity(const TransportOrder& order) {
  const bool has_runtime_identity =
      !order.map_version.empty() || !order.source_sha256.empty() ||
      !order.manifest_sha256.empty() || order.activation_generation != 0;
  if (!has_runtime_identity) {
    return;
  }
  if (order.site_code.empty() || order.map_version.empty() ||
      !is_lowercase_sha256(order.source_sha256) ||
      !is_lowercase_sha256(order.manifest_sha256) ||
      order.activation_generation <= 0) {
    throw std::invalid_argument(
        "transport order runtime map identity must include site, version, "
        "source SHA-256, manifest SHA-256 and positive generation");
  }
}

void require_consistent_dispatch_map_identity(
    const DispatchResult& dispatch_result) {
  const auto& order = dispatch_result.order;
  const auto& route = dispatch_result.route_segment;
  const bool order_has_runtime_identity =
      !order.map_version.empty() || !order.source_sha256.empty() ||
      !order.manifest_sha256.empty() || order.activation_generation != 0;
  const bool route_has_runtime_identity =
      !route.site_code.empty() || !route.map_version.empty() ||
      !route.source_sha256.empty() || !route.manifest_sha256.empty() ||
      route.activation_generation != 0;
  if (!order_has_runtime_identity && !route_has_runtime_identity) {
    return;
  }
  require_consistent_order_map_identity(order);
  if (!route_has_runtime_identity || route.site_code != order.site_code ||
      route.map_version != order.map_version ||
      route.source_sha256 != order.source_sha256 ||
      route.manifest_sha256 != order.manifest_sha256 ||
      route.activation_generation != order.activation_generation) {
    throw std::invalid_argument(
        "route runtime map identity must exactly match its transport order");
  }
}

TransportOrderStatus parse_order_status(const std::string& value) {
  if (value == "CREATED") {
    return TransportOrderStatus::Created;
  }
  if (value == "DISPATCHING") {
    return TransportOrderStatus::Dispatching;
  }
  if (value == "ASSIGNED") {
    return TransportOrderStatus::Assigned;
  }
  if (value == "GOING_TO_PICKUP") {
    return TransportOrderStatus::GoingToPickup;
  }
  if (value == "PICKING") {
    return TransportOrderStatus::Picking;
  }
  if (value == "GOING_TO_DROPOFF") {
    return TransportOrderStatus::GoingToDropoff;
  }
  if (value == "DROPPING") {
    return TransportOrderStatus::Dropping;
  }
  if (value == "COMPLETED") {
    return TransportOrderStatus::Completed;
  }
  if (value == "PAUSED") {
    return TransportOrderStatus::Paused;
  }
  if (value == "PAUSE_REQUESTED") {
    return TransportOrderStatus::PauseRequested;
  }
  if (value == "RESUME_REQUESTED") {
    return TransportOrderStatus::ResumeRequested;
  }
  if (value == "CANCEL_REQUESTED") {
    return TransportOrderStatus::CancelRequested;
  }
  if (value == "CANCELED") {
    return TransportOrderStatus::Canceled;
  }
  if (value == "FAILED") {
    return TransportOrderStatus::Failed;
  }
  if (value == "RECOVERING") {
    return TransportOrderStatus::Recovering;
  }
  if (value == "MANUAL_REQUIRED") {
    return TransportOrderStatus::ManualRequired;
  }
  if (value == "ACCEPTED") {
    return TransportOrderStatus::Accepted;
  }
  throw std::runtime_error("invalid transport order status: " + value);
}

VehicleStatus parse_vehicle_status(const std::string& value) {
  if (value == "EXECUTING") {
    return VehicleStatus::Executing;
  }
  if (value == "GOING_TO_PICKUP") {
    return VehicleStatus::GoingToPickup;
  }
  if (value == "PICKING") {
    return VehicleStatus::Picking;
  }
  if (value == "GOING_TO_DROPOFF") {
    return VehicleStatus::GoingToDropoff;
  }
  if (value == "DROPPING") {
    return VehicleStatus::Dropping;
  }
  if (value == "CHARGING") {
    return VehicleStatus::Charging;
  }
  if (value == "PAUSED") {
    return VehicleStatus::Paused;
  }
  if (value == "OFFLINE") {
    return VehicleStatus::Offline;
  }
  if (value == "ERROR") {
    return VehicleStatus::Error;
  }
  if (value == "MAINTENANCE") {
    return VehicleStatus::Maintenance;
  }
  if (value == "MANUAL_REQUIRED") {
    return VehicleStatus::ManualRequired;
  }
  if (value == "IDLE") {
    return VehicleStatus::Idle;
  }
  throw std::runtime_error("invalid vehicle status: " + value);
}

ConnectionStatus parse_connection_status(const std::string& value) {
  if (value == "ONLINE") {
    return ConnectionStatus::Online;
  }
  if (value == "UNSTABLE") {
    return ConnectionStatus::Unstable;
  }
  if (value == "OFFLINE") {
    return ConnectionStatus::Offline;
  }
  throw std::runtime_error("invalid connection status: " + value);
}

std::string actions_to_json(const std::vector<Action>& actions) {
  std::ostringstream out;
  out << "[";
  for (std::size_t index = 0; index < actions.size(); ++index) {
    if (index > 0) {
      out << ",";
    }
    const auto& action = actions[index];
    out << "{"
        << "\"actionType\":" << quote(action.action_type) << ","
        << "\"actionId\":" << quote(action.action_id) << ","
        << "\"blockingType\":" << quote(action.blocking_type)
        << "}";
  }
  out << "]";
  return out.str();
}

std::shared_ptr<SqlExecutor> require_executor(
    std::shared_ptr<SqlExecutor> executor) {
  if (!executor) {
    throw std::invalid_argument("SqlExecutor is required");
  }
  return executor;
}

TransportOrder order_from_row(const SqlRow& row) {
  TransportOrder order;
  order.order_id = row.get("order_id", row.get("public_id"));
  order.external_order_id = row.get("external_order_id");
  order.source_system = row.get("source_system", "WMS");
  order.pickup_location_code = row.get("pickup_location_code");
  order.dropoff_location_code = row.get("dropoff_location_code");
  order.priority = parse_int(row.get("priority"), 50);
  order.status = parse_order_status(row.get("status", "ACCEPTED"));
  order.assigned_vehicle_id =
      row.get("assigned_vehicle_id", row.get("assigned_vehicle_public_id"));
  order.current_step = row.get("current_step");
  order.current_node_id = row.get("current_node_id");
  order.current_node_sequence_id =
      parse_int(row.get("current_node_sequence_id"), -1);
  order.completed_steps = parse_int(row.get("completed_steps"));
  order.total_steps = parse_int(row.get("total_steps"));
  order.site_code = row.get("site_code");
  order.map_version = row.get("map_version");
  order.pickup_rmf_waypoint_name =
      row.get("pickup_rmf_waypoint_name");
  order.dropoff_rmf_waypoint_name =
      row.get("dropoff_rmf_waypoint_name");
  order.source_sha256 = row.get("source_sha256");
  order.manifest_sha256 = row.get("manifest_sha256");
  if (!row.get("activation_generation").empty()) {
    order.activation_generation =
        std::stoll(row.get("activation_generation"));
  }
  return order;
}

Vehicle vehicle_from_row(const SqlRow& row) {
  Vehicle vehicle;
  vehicle.vehicle_id = row.get("vehicle_id", row.get("public_id"));
  vehicle.fleet_id = row.get("fleet_id", row.get("fleet_public_id"));
  vehicle.code = row.get("code");
  vehicle.manufacturer = row.get("manufacturer");
  vehicle.serial_number = row.get("serial_number");
  vehicle.model = row.get("model");
  vehicle.status = parse_vehicle_status(row.get("status", "OFFLINE"));
  vehicle.connection_status =
      parse_connection_status(row.get("connection_status", "OFFLINE"));
  vehicle.battery_level = parse_double(row.get("battery_level"), 0.0);
  vehicle.floor_code = row.get("floor_code");
  vehicle.x = parse_double(row.get("x"));
  vehicle.y = parse_double(row.get("y"));
  vehicle.yaw = parse_double(row.get("yaw"));
  vehicle.loaded = parse_bool(row.get("loaded"));
  vehicle.current_order_id =
      row.get("current_order_id", row.get("current_order_public_id"));
  return vehicle;
}

TaskStep task_step_from_row(const SqlRow& row) {
  TaskStep step;
  step.step_id = row.get("step_id", row.get("public_id"));
  step.order_id = row.get("order_id", row.get("order_public_id"));
  step.sequence = parse_int(row.get("sequence"));
  step.type = row.get("type");
  step.status = row.get("status", "PENDING");
  step.target_location_code = row.get("target_location_code");
  step.action_name = row.get("action_name");
  return step;
}

RouteNode route_node_from_row(const SqlRow& row) {
  RouteNode node;
  node.node_id = row.get("node_id", row.get("vda_node_id"));
  node.sequence_id = parse_int(row.get("sequence_id", row.get("sequence")));
  node.x = parse_double(row.get("x"));
  node.y = parse_double(row.get("y"));
  node.theta = parse_double(row.get("theta", row.get("yaw")));
  node.released = parse_bool(row.get("released", "false"));
  node.map_id = row.get("map_id", "default");
  node.location_code = row.get("location_code");
  return node;
}

RouteEdge route_edge_from_row(const SqlRow& row) {
  RouteEdge edge;
  edge.edge_id = row.get("edge_id", row.get("vda_edge_id"));
  edge.sequence_id = parse_int(row.get("sequence_id", row.get("sequence")));
  edge.start_node_id = row.get("start_node_id");
  edge.end_node_id = row.get("end_node_id");
  edge.released = parse_bool(row.get("released", "false"));
  edge.max_speed = parse_double(row.get("max_speed"), 1.0);
  return edge;
}

Vda5050OutboxStatus parse_outbox_status(const std::string& value) {
  if (value == "PENDING") {
    return Vda5050OutboxStatus::Pending;
  }
  if (value == "IN_FLIGHT") {
    return Vda5050OutboxStatus::InFlight;
  }
  if (value == "PUBLISHED") {
    return Vda5050OutboxStatus::Published;
  }
  if (value == "FAILED") {
    return Vda5050OutboxStatus::Failed;
  }
  if (value == "SUPERSEDED") {
    return Vda5050OutboxStatus::Superseded;
  }
  throw std::runtime_error("invalid VDA5050 outbox status: " + value);
}

Vda5050OutboxMessage outbox_message_from_row(const SqlRow& row) {
  Vda5050OutboxMessage message;
  message.message_id = row.get("message_id", row.get("id"));
  if (!row.get("enqueue_sequence").empty()) {
    message.enqueue_sequence = std::stoll(row.get("enqueue_sequence"));
  }
  message.deduplication_key = row.get("deduplication_key");
  message.order_id = row.get("order_id");
  message.vehicle_id = row.get("vehicle_id");
  message.route_segment_id = row.get("route_segment_id");
  message.control_command_id = row.get("control_command_id");
  message.message_type = row.get("message_type", "ORDER");
  message.manufacturer = row.get("manufacturer");
  message.serial_number = row.get("serial_number");
  message.vda_order_id = row.get("vda_order_id");
  message.vda_order_update_id =
      parse_int(row.get("vda_order_update_id"), 1);
  message.topic = row.get("topic");
  message.payload = row.get("payload");
  message.qos = parse_int(row.get("qos"), 1);
  message.retain = parse_bool(row.get("retain"));
  message.status = parse_outbox_status(row.get("status"));
  message.attempt_count = parse_int(row.get("attempt_count"));
  message.claim_token = row.get("claim_token");
  message.claimed_by = row.get("claimed_by");
  message.last_error = row.get("last_error");
  return message;
}

ControlCommandType parse_control_command_type(const std::string& value) {
  if (value == "CANCEL_ORDER") {
    return ControlCommandType::CancelOrder;
  }
  if (value == "START_PAUSE") {
    return ControlCommandType::StartPause;
  }
  if (value == "STOP_PAUSE") {
    return ControlCommandType::StopPause;
  }
  throw std::runtime_error("invalid control command type: " + value);
}

ControlRequestScope parse_control_request_scope(const std::string& value) {
  if (value == "ORDER") {
    return ControlRequestScope::Order;
  }
  if (value == "VEHICLE") {
    return ControlRequestScope::Vehicle;
  }
  throw std::runtime_error("invalid control request scope: " + value);
}

ControlCommandStatus parse_control_command_status(const std::string& value) {
  if (value == "REQUESTED") {
    return ControlCommandStatus::Requested;
  }
  if (value == "FINISHED") {
    return ControlCommandStatus::Finished;
  }
  if (value == "FAILED") {
    return ControlCommandStatus::Failed;
  }
  if (value == "SUPERSEDED") {
    return ControlCommandStatus::Superseded;
  }
  throw std::runtime_error("invalid control command status: " + value);
}

ControlCommand control_command_from_row(const SqlRow& row) {
  ControlCommand command;
  command.command_id = row.get("command_id", row.get("public_id"));
  command.order_id = row.get("order_id");
  command.vehicle_id = row.get("vehicle_id");
  command.request_scope =
      parse_control_request_scope(row.get("request_scope"));
  command.type = parse_control_command_type(row.get("command_type"));
  command.command_sequence =
      parse_long_long(row.get("command_sequence"), 1);
  command.action_id = row.get("action_id");
  command.header_id = parse_int(row.get("header_id"), 1);
  command.vda_order_id = row.get("vda_order_id");
  command.vda_order_update_id =
      parse_int(row.get("vda_order_update_id"), 1);
  command.idempotency_key = row.get("idempotency_key");
  command.request_sha256 = row.get("request_sha256");
  command.reason = row.get("reason");
  if (!row.get("restore_order_status").empty()) {
    command.restore_order_status =
        parse_order_status(row.get("restore_order_status"));
  }
  command.restore_current_step = row.get("restore_current_step");
  if (!row.get("restore_vehicle_status").empty()) {
    command.restore_vehicle_status =
        parse_vehicle_status(row.get("restore_vehicle_status"));
  }
  command.status = parse_control_command_status(row.get("status"));
  command.failure_reason = row.get("failure_reason");
  return command;
}

RmfNavigationIntentReceipt navigation_intent_receipt_from_row(
    const SqlRow& row) {
  const auto intent =
      parse_rmf_navigation_intent_json(row.get("intent_json"));
  if (!intent) {
    throw std::runtime_error("invalid persisted RMF navigation intent receipt");
  }
  const auto update_id = parse_int(row.get("vda_order_update_id"), 0);
  if (update_id <= 0) {
    throw std::runtime_error(
        "invalid persisted RMF navigation intent update id");
  }
  return RmfNavigationIntentReceipt{*intent, update_id};
}

const char* kOrderSelect = R"SQL(
SELECT
  o.public_id AS order_id,
  o.external_order_id,
  o.source_system::text AS source_system,
  pickup.code AS pickup_location_code,
  dropoff.code AS dropoff_location_code,
  o.priority::text AS priority,
  o.status::text AS status,
  COALESCE(vehicle.public_id, '') AS assigned_vehicle_id,
  COALESCE(o.current_step, '') AS current_step,
  COALESCE(o.current_node_id, '') AS current_node_id,
  COALESCE(o.current_node_sequence_id, -1)::text AS current_node_sequence_id,
  o.completed_steps::text AS completed_steps,
  o.total_steps::text AS total_steps,
  COALESCE(site.code, '') AS site_code,
  COALESCE(order_map.version, '') AS map_version,
  COALESCE(pickup_waypoint.rmf_waypoint_name, '') AS pickup_rmf_waypoint_name,
  COALESCE(dropoff_waypoint.rmf_waypoint_name, '') AS dropoff_rmf_waypoint_name,
  COALESCE(order_map.source_sha256::text, '') AS source_sha256,
  COALESCE(order_map.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(o.map_activation_generation, 0)::text AS activation_generation
FROM transport_orders o
JOIN locations pickup ON pickup.id = o.pickup_location_id
JOIN locations dropoff ON dropoff.id = o.dropoff_location_id
LEFT JOIN map_versions order_map ON order_map.id = o.map_version_id
LEFT JOIN sites site ON site.id = order_map.site_id
LEFT JOIN waypoints pickup_waypoint ON pickup_waypoint.id = pickup.waypoint_id
LEFT JOIN waypoints dropoff_waypoint ON dropoff_waypoint.id = dropoff.waypoint_id
LEFT JOIN vehicles vehicle ON vehicle.id = o.assigned_vehicle_id
)SQL";

const char* kVehicleSelect = R"SQL(
SELECT
  v.public_id AS vehicle_id,
  fleet.public_id AS fleet_id,
  v.code,
  v.manufacturer,
  v.serial_number,
  v.model,
  v.status::text AS status,
  v.connection_status::text AS connection_status,
  COALESCE(v.battery_level::text, '') AS battery_level,
  COALESCE(floor.code, '') AS floor_code,
  COALESCE(v.x::text, '') AS x,
  COALESCE(v.y::text, '') AS y,
  COALESCE(v.yaw::text, '') AS yaw,
  v.loaded::text AS loaded,
  COALESCE(current_order.public_id, '') AS current_order_id
FROM vehicles v
JOIN fleets fleet ON fleet.id = v.fleet_id
LEFT JOIN floors floor ON floor.id = v.floor_id
LEFT JOIN transport_orders current_order ON current_order.id = v.current_order_id
)SQL";

const char* kOutboxSelectColumns = R"SQL(
SELECT
  outbox.id::text AS message_id,
  outbox.enqueue_sequence::text AS enqueue_sequence,
  outbox.deduplication_key,
  order_row.public_id AS order_id,
  vehicle.public_id AS vehicle_id,
  COALESCE(segment.public_id, '') AS route_segment_id,
  COALESCE(control_row.public_id, '') AS control_command_id,
  outbox.message_type,
  vehicle.manufacturer,
  vehicle.serial_number,
  outbox.vda_order_id,
  outbox.vda_order_update_id::text AS vda_order_update_id,
  outbox.topic,
  outbox.payload::text AS payload,
  outbox.qos::text AS qos,
  outbox.retain::text AS retain,
  outbox.status,
  outbox.attempt_count::text AS attempt_count,
  COALESCE(outbox.claim_token::text, '') AS claim_token,
  COALESCE(outbox.claimed_by, '') AS claimed_by,
  COALESCE(outbox.last_error, '') AS last_error
)SQL";

const char* kOutboxSelectJoins = R"SQL(
JOIN transport_orders order_row ON order_row.id = outbox.order_id
JOIN vehicles vehicle ON vehicle.id = outbox.vehicle_id
LEFT JOIN route_segments segment ON segment.id = outbox.route_segment_id
LEFT JOIN control_commands control_row
  ON control_row.id = outbox.control_command_id
)SQL";

std::string outbox_select_from(const std::string& source) {
  return std::string(kOutboxSelectColumns) + "FROM " + source +
         " outbox\n" + kOutboxSelectJoins;
}

const std::string kOutboxSelect = outbox_select_from("vda5050_outbox");

const char* kControlCommandSelect = R"SQL(
SELECT
  control_row.public_id AS command_id,
  order_row.public_id AS order_id,
  COALESCE(vehicle.public_id, '') AS vehicle_id,
  control_row.request_scope,
  control_row.command_type,
  control_row.command_sequence::text AS command_sequence,
  control_row.action_id,
  control_row.header_id::text AS header_id,
  control_row.vda_order_id,
  control_row.vda_order_update_id::text AS vda_order_update_id,
  control_row.idempotency_key,
  control_row.request_sha256::text AS request_sha256,
  COALESCE(control_row.reason, '') AS reason,
  COALESCE(control_row.restore_order_status::text, '') AS restore_order_status,
  COALESCE(control_row.restore_current_step, '') AS restore_current_step,
  COALESCE(control_row.restore_vehicle_status::text, '') AS restore_vehicle_status,
  control_row.status,
  COALESCE(control_row.failure_reason, '') AS failure_reason
FROM control_commands control_row
JOIN transport_orders order_row ON order_row.id = control_row.order_id
LEFT JOIN vehicles vehicle ON vehicle.id = control_row.vehicle_id
)SQL";

}  // namespace

std::string SqlRow::get(const std::string& name,
                        const std::string& fallback) const {
  const auto found = columns.find(name);
  if (found == columns.end()) {
    return fallback;
  }
  return found->second;
}

PostgresOrderRepository::PostgresOrderRepository(
    std::shared_ptr<SqlExecutor> executor)
    : executor_(require_executor(std::move(executor))) {}

void PostgresOrderRepository::save(const TransportOrder& order) {
  require_consistent_order_map_identity(order);
  try {
    executor_->execute({
      "transport_orders.upsert",
      R"SQL(
WITH selected_map AS (
  SELECT
    map.id,
    runtime.active_map_version_id IS NOT NULL AS runtime_active,
    COALESCE(runtime.generation, 0) AS active_generation
  FROM map_versions map
  JOIN sites site ON site.id = map.site_id
  LEFT JOIN site_map_runtime runtime
    ON runtime.site_id = site.id
   AND runtime.active_map_version_id = map.id
  WHERE
    (
      NULLIF($14, '') IS NOT NULL
      AND NULLIF($15, '') IS NOT NULL
      AND site.code = $14
      AND map.version = $15
      AND map.source_sha256::text = $16
      AND map.manifest_sha256::text = $17
    )
    OR (
      NULLIF($15, '') IS NULL
      AND (NULLIF($14, '') IS NULL OR site.code = $14)
      AND (
        runtime.active_map_version_id = map.id
        OR (
          NOT EXISTS (
            SELECT 1 FROM site_map_runtime any_runtime
            WHERE any_runtime.site_id = site.id
          )
          AND map.status = 'PUBLISHED'
        )
      )
    )
  ORDER BY runtime_active DESC, map.published_at DESC NULLS LAST,
           map.created_at DESC
  LIMIT 1
)
INSERT INTO transport_orders (
  public_id,
  external_order_id,
  source_system,
  pickup_location_id,
  dropoff_location_id,
  priority,
  status,
  assigned_vehicle_id,
  current_step,
  current_node_id,
  current_node_sequence_id,
  completed_steps,
  total_steps,
  map_version_id,
  map_activation_generation,
  accepted_at,
  assigned_at,
  completed_at,
  updated_at
) SELECT
  $1,
  $2,
  $3::source_system,
  pickup.id,
  dropoff.id,
  $6::integer,
  $7::transport_order_status,
  (SELECT id FROM vehicles WHERE public_id = NULLIF($8, '')),
  NULLIF($9, ''),
  NULLIF($10, ''),
  $11::integer,
  $12::integer,
  $13::integer,
  CASE
    WHEN selected_map.runtime_active OR NULLIF($15, '') IS NOT NULL
      THEN selected_map.id
    ELSE NULL
  END,
  CASE
    WHEN NULLIF($15, '') IS NOT NULL THEN $18::bigint
    WHEN selected_map.runtime_active THEN selected_map.active_generation
    ELSE NULL
  END,
  CASE WHEN $7 IN ('ACCEPTED', 'DISPATCHING', 'ASSIGNED') THEN now() ELSE NULL END,
  CASE WHEN $7 IN ('ASSIGNED') THEN now() ELSE NULL END,
  CASE WHEN $7 IN ('COMPLETED') THEN now() ELSE NULL END,
  now()
FROM (VALUES (1)) AS required(singleton)
LEFT JOIN selected_map ON true
LEFT JOIN locations pickup
  ON pickup.map_version_id = selected_map.id AND pickup.code = $4
LEFT JOIN locations dropoff
  ON dropoff.map_version_id = selected_map.id AND dropoff.code = $5
ON CONFLICT (public_id) DO UPDATE SET
  external_order_id = EXCLUDED.external_order_id,
  source_system = EXCLUDED.source_system,
  priority = EXCLUDED.priority,
  status = EXCLUDED.status,
  assigned_vehicle_id = EXCLUDED.assigned_vehicle_id,
  current_step = EXCLUDED.current_step,
  current_node_id = EXCLUDED.current_node_id,
  current_node_sequence_id = EXCLUDED.current_node_sequence_id,
  completed_steps = EXCLUDED.completed_steps,
  total_steps = EXCLUDED.total_steps,
  assigned_at = COALESCE(transport_orders.assigned_at, EXCLUDED.assigned_at),
  completed_at = COALESCE(transport_orders.completed_at, EXCLUDED.completed_at),
  updated_at = now()
)SQL",
      {
          order.order_id,
          order.external_order_id,
          order.source_system,
          order.pickup_location_code,
          order.dropoff_location_code,
          int_text(order.priority),
          to_string(order.status),
          order.assigned_vehicle_id,
          order.current_step,
          order.current_node_id,
          int_text(order.current_node_sequence_id),
          int_text(order.completed_steps),
          int_text(order.total_steps),
          order.site_code,
          order.map_version,
          order.source_sha256,
          order.manifest_sha256,
          std::to_string(order.activation_generation),
      },
    });
  } catch (const std::runtime_error& error) {
    if (std::string(error.what()).find("SITE_ORDER_INTAKE_PAUSED") !=
        std::string::npos) {
      throw SiteOrderIntakePaused(
          "Site order intake is paused for map maintenance");
    }
    throw;
  }
}

std::optional<TransportOrder> PostgresOrderRepository::find_by_id(
    const std::string& order_id) const {
  const auto row = executor_->query_one({
      "transport_orders.find_by_public_id",
      std::string(kOrderSelect) + "WHERE o.public_id = $1",
      {order_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return order_from_row(*row);
}

std::optional<TransportOrder> PostgresOrderRepository::find_by_id_for_update(
    const std::string& order_id) {
  const auto row = executor_->query_one({
      "transport_orders.find_by_public_id_for_update",
      std::string(kOrderSelect) + "WHERE o.public_id = $1 FOR UPDATE OF o",
      {order_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return order_from_row(*row);
}

std::vector<TransportOrder> PostgresOrderRepository::list() const {
  const auto rows = executor_->query({
      "transport_orders.list",
      std::string(kOrderSelect) + "ORDER BY o.created_at DESC",
      {},
  });
  std::vector<TransportOrder> orders;
  orders.reserve(rows.size());
  for (const auto& row : rows) {
    orders.push_back(order_from_row(row));
  }
  return orders;
}

PostgresVehicleRepository::PostgresVehicleRepository(
    std::shared_ptr<SqlExecutor> executor)
    : executor_(require_executor(std::move(executor))) {}

void PostgresVehicleRepository::save(const Vehicle& vehicle) {
  executor_->execute({
      "vehicles.upsert",
      R"SQL(
INSERT INTO vehicles (
  public_id,
  fleet_id,
  code,
  manufacturer,
  serial_number,
  model,
  status,
  connection_status,
  battery_level,
  floor_id,
  x,
  y,
  yaw,
  loaded,
  current_order_id,
  rmf_robot_name,
  last_seen_at,
  updated_at
) VALUES (
  $1,
  (SELECT id FROM fleets WHERE public_id = $2),
  $3,
  $4,
  $5,
  $6,
  $7::vehicle_status,
  $8::connection_status,
  $9::numeric,
  (SELECT id FROM floors WHERE code = NULLIF($10, '') ORDER BY created_at DESC LIMIT 1),
  $11::numeric,
  $12::numeric,
  $13::numeric,
  $14::boolean,
  (SELECT id FROM transport_orders WHERE public_id = NULLIF($15, '')),
  $3,
  now(),
  now()
)
ON CONFLICT (public_id) DO UPDATE SET
  fleet_id = EXCLUDED.fleet_id,
  code = EXCLUDED.code,
  manufacturer = EXCLUDED.manufacturer,
  serial_number = EXCLUDED.serial_number,
  model = EXCLUDED.model,
  status = EXCLUDED.status,
  connection_status = EXCLUDED.connection_status,
  battery_level = EXCLUDED.battery_level,
  floor_id = EXCLUDED.floor_id,
  x = EXCLUDED.x,
  y = EXCLUDED.y,
  yaw = EXCLUDED.yaw,
  loaded = EXCLUDED.loaded,
  current_order_id = EXCLUDED.current_order_id,
  rmf_robot_name = EXCLUDED.rmf_robot_name,
  last_seen_at = EXCLUDED.last_seen_at,
  updated_at = now()
)SQL",
      {
          vehicle.vehicle_id,
          vehicle.fleet_id,
          vehicle.code,
          vehicle.manufacturer,
          vehicle.serial_number,
          vehicle.model,
          to_string(vehicle.status),
          to_string(vehicle.connection_status),
          double_text(vehicle.battery_level),
          vehicle.floor_code,
          double_text(vehicle.x),
          double_text(vehicle.y),
          double_text(vehicle.yaw),
          bool_text(vehicle.loaded),
          vehicle.current_order_id,
      },
  });
}

std::optional<Vehicle> PostgresVehicleRepository::find_by_id(
    const std::string& vehicle_id) const {
  const auto row = executor_->query_one({
      "vehicles.find_by_public_id",
      std::string(kVehicleSelect) + "WHERE v.public_id = $1",
      {vehicle_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return vehicle_from_row(*row);
}

std::optional<Vehicle> PostgresVehicleRepository::find_by_id_for_update(
    const std::string& vehicle_id) {
  const auto row = executor_->query_one({
      "vehicles.find_by_public_id_for_update",
      std::string(kVehicleSelect) + "WHERE v.public_id = $1 FOR UPDATE OF v",
      {vehicle_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return vehicle_from_row(*row);
}

std::optional<Vehicle> PostgresVehicleRepository::find_by_vda_identity(
    const std::string& manufacturer, const std::string& serial_number) const {
  const auto row = executor_->query_one({
      "vehicles.find_by_vda_identity",
      std::string(kVehicleSelect) +
          "WHERE v.manufacturer = $1 AND v.serial_number = $2",
      {manufacturer, serial_number},
  });
  if (!row) {
    return std::nullopt;
  }
  return vehicle_from_row(*row);
}

std::vector<Vehicle> PostgresVehicleRepository::list() const {
  const auto rows = executor_->query({
      "vehicles.list",
      std::string(kVehicleSelect) + "ORDER BY v.code",
      {},
  });
  std::vector<Vehicle> vehicles;
  vehicles.reserve(rows.size());
  for (const auto& row : rows) {
    vehicles.push_back(vehicle_from_row(row));
  }
  return vehicles;
}

PostgresDispatchRepository::PostgresDispatchRepository(
    std::shared_ptr<SqlExecutor> executor)
    : executor_(require_executor(std::move(executor))) {}

void PostgresDispatchRepository::save_task_steps(
    const std::string& order_id, const std::vector<TaskStep>& task_steps) {
  executor_->execute({
      "task_steps.delete_by_order_public_id",
      R"SQL(
DELETE FROM task_steps
WHERE order_id = (SELECT id FROM transport_orders WHERE public_id = $1)
)SQL",
      {order_id},
  });

  for (const auto& step : task_steps) {
    executor_->execute({
        "task_steps.insert",
        R"SQL(
INSERT INTO task_steps (
  public_id,
  order_id,
  sequence,
  type,
  target_location_id,
  action_name,
  status,
  updated_at
) VALUES (
  $1,
  (SELECT id FROM transport_orders WHERE public_id = $2),
  $3::integer,
  $4::task_step_type,
  (
    SELECT location.id
    FROM locations location
    JOIN map_versions map ON map.id = location.map_version_id
    JOIN transport_orders target_order ON target_order.public_id = $2
    WHERE location.code = NULLIF($5, '')
      AND (
        location.map_version_id = target_order.map_version_id
        OR (
          target_order.map_version_id IS NULL
          AND map.status = 'PUBLISHED'
        )
      )
    ORDER BY map.published_at DESC NULLS LAST, map.created_at DESC
    LIMIT 1
  ),
  NULLIF($6, ''),
  $7::task_step_status,
  now()
)
)SQL",
        {
            step.step_id,
            order_id,
            int_text(step.sequence),
            step.type,
            step.target_location_code,
            step.action_name,
            step.status,
        },
    });
  }
}

std::vector<TaskStep> PostgresDispatchRepository::find_task_steps(
    const std::string& order_id) const {
  const auto rows = executor_->query({
      "task_steps.find_by_order_public_id",
      R"SQL(
SELECT
  step.public_id AS step_id,
  order_row.public_id AS order_id,
  step.sequence::text AS sequence,
  step.type::text AS type,
  step.status::text AS status,
  COALESCE(location.code, '') AS target_location_code,
  COALESCE(step.action_name, '') AS action_name
FROM task_steps step
JOIN transport_orders order_row ON order_row.id = step.order_id
LEFT JOIN locations location ON location.id = step.target_location_id
WHERE order_row.public_id = $1
ORDER BY step.sequence
)SQL",
      {order_id},
  });

  std::vector<TaskStep> steps;
  steps.reserve(rows.size());
  for (const auto& row : rows) {
    steps.push_back(task_step_from_row(row));
  }
  return steps;
}

void PostgresDispatchRepository::save_dispatch_result(
    const DispatchResult& dispatch_result) {
  require_consistent_dispatch_map_identity(dispatch_result);
  executor_->execute({
      "route_segments.upsert_current",
      R"SQL(
WITH pinned_order AS (
  SELECT orders.id AS order_id, orders.map_version_id
  FROM transport_orders orders
  LEFT JOIN map_versions map ON map.id = orders.map_version_id
  WHERE orders.public_id = $2
    AND (
      (
        orders.map_version_id IS NULL
        AND NULLIF($11, '') IS NULL
        AND NULLIF($12, '0') IS NULL
      )
      OR (
        orders.map_version_id IS NOT NULL
        AND map.manifest_sha256::text = $11
        AND orders.map_activation_generation = $12::bigint
      )
    )
)
INSERT INTO route_segments (
  public_id,
  order_id,
  vehicle_id,
  sequence,
  status,
  rmf_task_id,
  rmf_plan_id,
  vda_order_id,
  vda_order_update_id,
  rmf_route_complete,
  publish_topic,
  vda_order_payload,
  map_version_id,
  map_manifest_sha256,
  map_activation_generation,
  released_at,
  updated_at
) VALUES (
  $1,
  (SELECT order_id FROM pinned_order),
  (SELECT id FROM vehicles WHERE public_id = $3),
  1,
  'RELEASED',
  $4,
  $5,
  $6,
  $7::integer,
  $8::boolean,
  $9,
  $10::jsonb,
  (SELECT map_version_id FROM pinned_order),
  NULLIF($11, ''),
  NULLIF($12, '0')::bigint,
  now(),
  now()
)
ON CONFLICT (order_id, sequence) DO UPDATE SET
  public_id = EXCLUDED.public_id,
  vehicle_id = EXCLUDED.vehicle_id,
  status = EXCLUDED.status,
  rmf_task_id = EXCLUDED.rmf_task_id,
  rmf_plan_id = EXCLUDED.rmf_plan_id,
  vda_order_id = EXCLUDED.vda_order_id,
  vda_order_update_id = EXCLUDED.vda_order_update_id,
  rmf_route_complete = EXCLUDED.rmf_route_complete,
  publish_topic = EXCLUDED.publish_topic,
  vda_order_payload = EXCLUDED.vda_order_payload,
  map_version_id = EXCLUDED.map_version_id,
  map_manifest_sha256 = EXCLUDED.map_manifest_sha256,
  map_activation_generation = EXCLUDED.map_activation_generation,
  released_at = COALESCE(route_segments.released_at, EXCLUDED.released_at),
  updated_at = now()
)SQL",
      {
          dispatch_result.route_segment.segment_id,
          dispatch_result.order.order_id,
          dispatch_result.vehicle.vehicle_id,
          dispatch_result.rmf_task_id,
          dispatch_result.rmf_plan_id,
          dispatch_result.route_segment.vda_order_id,
          int_text(dispatch_result.route_segment.order_update_id),
          bool_text(dispatch_result.route_segment.completes_order),
          dispatch_result.publish_topic,
          dispatch_result.vda_order_json,
          dispatch_result.route_segment.manifest_sha256,
          std::to_string(dispatch_result.route_segment.activation_generation),
      },
  });

  executor_->execute({
      "route_nodes.delete_by_segment_public_id",
      R"SQL(
DELETE FROM route_nodes
WHERE segment_id = (SELECT id FROM route_segments WHERE public_id = $1)
)SQL",
      {dispatch_result.route_segment.segment_id},
  });

  for (const auto& node : dispatch_result.route_segment.nodes) {
    executor_->execute({
        "route_nodes.insert",
        R"SQL(
INSERT INTO route_nodes (
  segment_id,
  sequence,
  waypoint_id,
  vda_node_id,
  released,
  action_payload
) VALUES (
  (SELECT id FROM route_segments WHERE public_id = $1),
  $2::integer,
  (
    SELECT waypoint.id
    FROM waypoints waypoint
    JOIN map_versions map ON map.id = waypoint.map_version_id
    JOIN sites site ON site.id = map.site_id
    JOIN floors floor ON floor.id = waypoint.floor_id
    JOIN route_segments target_segment ON target_segment.public_id = $1
    WHERE waypoint.vda_node_id = $3
      AND (
        map.id = target_segment.map_version_id
        OR (
          target_segment.map_version_id IS NULL
          AND map.status = 'PUBLISHED'
        )
      )
      AND (
        $6 = 'default'
        OR site.code || '/' || map.version || '/' || floor.code = $6
      )
      AND (
        target_segment.map_version_id IS NULL
        OR $7 = waypoint.code
        OR EXISTS (
          SELECT 1
          FROM locations location
          WHERE location.map_version_id = map.id
            AND location.waypoint_id = waypoint.id
            AND location.code = $7
            AND location.enabled
        )
      )
    ORDER BY map.published_at DESC NULLS LAST, map.created_at DESC
    LIMIT 1
  ),
  $3,
  $4::boolean,
  $5::jsonb
)
)SQL",
        {
            dispatch_result.route_segment.segment_id,
            int_text(node.sequence_id),
            node.node_id,
            bool_text(node.released),
            actions_to_json(node.actions),
            node.map_id,
            node.location_code,
        },
    });
  }

  executor_->execute({
      "route_edges.delete_by_segment_public_id",
      R"SQL(
DELETE FROM route_edges
WHERE segment_id = (SELECT id FROM route_segments WHERE public_id = $1)
)SQL",
      {dispatch_result.route_segment.segment_id},
  });

  for (const auto& edge : dispatch_result.route_segment.edges) {
    executor_->execute({
        "route_edges.insert",
        R"SQL(
INSERT INTO route_edges (
  segment_id,
  sequence,
  lane_id,
  vda_edge_id,
  released,
  max_speed
) VALUES (
  (SELECT id FROM route_segments WHERE public_id = $1),
  $2::integer,
  (
    SELECT lane.id
    FROM lanes lane
    JOIN map_versions map ON map.id = lane.map_version_id
    JOIN waypoints start_waypoint ON start_waypoint.id = lane.from_waypoint_id
    JOIN waypoints end_waypoint ON end_waypoint.id = lane.to_waypoint_id
    JOIN route_segments target_segment ON target_segment.public_id = $1
    WHERE lane.vda_edge_id = $3
      AND (
        map.id = target_segment.map_version_id
        OR (
          target_segment.map_version_id IS NULL
          AND map.status = 'PUBLISHED'
        )
      )
      AND (
        target_segment.map_version_id IS NULL
        OR (
          start_waypoint.vda_node_id = $6
          AND end_waypoint.vda_node_id = $7
        )
      )
      AND (
        target_segment.map_version_id IS NULL
        OR lane.speed_limit IS NULL
        OR abs(lane.speed_limit - $5::numeric) <= 0.00005
      )
    ORDER BY map.published_at DESC NULLS LAST, map.created_at DESC
    LIMIT 1
  ),
  $3,
  $4::boolean,
  $5::numeric
)
)SQL",
        {
            dispatch_result.route_segment.segment_id,
            int_text(edge.sequence_id),
            edge.edge_id,
            bool_text(edge.released),
            double_text(edge.max_speed),
            edge.start_node_id,
            edge.end_node_id,
        },
    });
  }
}

std::optional<DispatchResult> PostgresDispatchRepository::find_dispatch_result(
    const std::string& order_id) const {
  const auto row = executor_->query_one({
      "route_segments.find_current_by_order_public_id",
      R"SQL(
SELECT
  o.public_id AS order_id,
  o.external_order_id,
  o.source_system::text AS source_system,
  pickup.code AS pickup_location_code,
  dropoff.code AS dropoff_location_code,
  o.priority::text AS priority,
  o.status::text AS status,
  COALESCE(assigned_vehicle.public_id, route_vehicle.public_id, '') AS assigned_vehicle_id,
  COALESCE(o.current_step, '') AS current_step,
  COALESCE(o.current_node_id, '') AS current_node_id,
  COALESCE(o.current_node_sequence_id, -1)::text AS current_node_sequence_id,
  o.completed_steps::text AS completed_steps,
  o.total_steps::text AS total_steps,
  COALESCE(order_site.code, '') AS site_code,
  COALESCE(order_map.version, '') AS map_version,
  COALESCE(pickup_waypoint.rmf_waypoint_name, '') AS pickup_rmf_waypoint_name,
  COALESCE(dropoff_waypoint.rmf_waypoint_name, '') AS dropoff_rmf_waypoint_name,
  COALESCE(order_map.source_sha256::text, '') AS source_sha256,
  COALESCE(order_map.manifest_sha256::text, '') AS manifest_sha256,
  COALESCE(o.map_activation_generation, 0)::text AS activation_generation,
  segment.public_id AS segment_id,
  COALESCE(segment.rmf_task_id, '') AS rmf_task_id,
  COALESCE(segment.rmf_plan_id, '') AS rmf_plan_id,
  segment.vda_order_id,
  segment.vda_order_update_id::text AS vda_order_update_id,
  segment.rmf_route_complete::text AS rmf_route_complete,
  COALESCE(segment.publish_topic, '') AS publish_topic,
  COALESCE(segment.vda_order_payload::text, '') AS vda_order_json,
  COALESCE(segment.map_manifest_sha256::text, '') AS segment_manifest_sha256,
  COALESCE(segment.map_activation_generation, 0)::text
    AS segment_activation_generation
FROM transport_orders o
JOIN locations pickup ON pickup.id = o.pickup_location_id
JOIN locations dropoff ON dropoff.id = o.dropoff_location_id
LEFT JOIN waypoints pickup_waypoint ON pickup_waypoint.id = pickup.waypoint_id
LEFT JOIN waypoints dropoff_waypoint ON dropoff_waypoint.id = dropoff.waypoint_id
LEFT JOIN map_versions order_map ON order_map.id = o.map_version_id
LEFT JOIN sites order_site ON order_site.id = order_map.site_id
JOIN route_segments segment ON segment.order_id = o.id
JOIN vehicles route_vehicle ON route_vehicle.id = segment.vehicle_id
LEFT JOIN vehicles assigned_vehicle ON assigned_vehicle.id = o.assigned_vehicle_id
WHERE o.public_id = $1
ORDER BY segment.sequence DESC
LIMIT 1
)SQL",
      {order_id},
  });
  if (!row) {
    return std::nullopt;
  }

  DispatchResult result;
  result.order = order_from_row(*row);

  const auto vehicle_row = executor_->query_one({
      "vehicles.find_by_public_id",
      std::string(kVehicleSelect) + "WHERE v.public_id = $1",
      {row->get("assigned_vehicle_id")},
  });
  if (vehicle_row) {
    result.vehicle = vehicle_from_row(*vehicle_row);
  }

  result.task_steps = find_task_steps(order_id);
  result.rmf_task_id = row->get("rmf_task_id");
  result.rmf_plan_id = row->get("rmf_plan_id");
  result.route_segment.segment_id = row->get("segment_id");
  result.route_segment.order_id = result.order.order_id;
  result.route_segment.vehicle_id = result.vehicle.vehicle_id;
  result.route_segment.manufacturer = result.vehicle.manufacturer;
  result.route_segment.serial_number = result.vehicle.serial_number;
  result.route_segment.vda_order_id = row->get("vda_order_id");
  result.route_segment.order_update_id =
      parse_int(row->get("vda_order_update_id"), 1);
  result.route_segment.completes_order =
      parse_bool(row->get("rmf_route_complete", "true"));
  result.route_segment.site_code = result.order.site_code;
  result.route_segment.map_version = result.order.map_version;
  result.route_segment.source_sha256 = result.order.source_sha256;
  result.route_segment.manifest_sha256 =
      row->get("segment_manifest_sha256", result.order.manifest_sha256);
  if (!row->get("segment_activation_generation").empty()) {
    result.route_segment.activation_generation =
        std::stoll(row->get("segment_activation_generation"));
  }
  result.publish_topic = row->get("publish_topic");
  result.vda_order_json = row->get("vda_order_json");

  const auto node_rows = executor_->query({
      "route_nodes.find_by_segment_public_id",
      R"SQL(
SELECT
  node.vda_node_id AS node_id,
  node.sequence::text AS sequence_id,
  waypoint.x::text AS x,
  waypoint.y::text AS y,
  waypoint.yaw::text AS theta,
  node.released::text AS released,
  COALESCE(
    (
      SELECT location.code
      FROM locations location
      WHERE location.map_version_id = map.id
        AND location.waypoint_id = waypoint.id
        AND location.enabled
      ORDER BY location.code
      LIMIT 1
    ),
    waypoint.code
  ) AS location_code,
  CASE
    WHEN segment.map_version_id IS NULL THEN 'default'
    ELSE site.code || '/' || map.version || '/' || floor.code
  END AS map_id
FROM route_nodes node
JOIN route_segments segment ON segment.id = node.segment_id
JOIN waypoints waypoint ON waypoint.id = node.waypoint_id
JOIN map_versions map ON map.id = waypoint.map_version_id
JOIN sites site ON site.id = map.site_id
JOIN floors floor ON floor.id = waypoint.floor_id
WHERE segment.public_id = $1
ORDER BY node.sequence
)SQL",
      {result.route_segment.segment_id},
  });
  for (const auto& node_row : node_rows) {
    result.route_segment.nodes.push_back(route_node_from_row(node_row));
  }

  const auto edge_rows = executor_->query({
      "route_edges.find_by_segment_public_id",
      R"SQL(
SELECT
  edge.vda_edge_id AS edge_id,
  edge.sequence::text AS sequence_id,
  start_node.vda_node_id AS start_node_id,
  end_node.vda_node_id AS end_node_id,
  edge.released::text AS released,
  COALESCE(edge.max_speed::text, '1') AS max_speed
FROM route_edges edge
JOIN route_segments segment ON segment.id = edge.segment_id
JOIN lanes lane ON lane.id = edge.lane_id
JOIN waypoints start_node ON start_node.id = lane.from_waypoint_id
JOIN waypoints end_node ON end_node.id = lane.to_waypoint_id
WHERE segment.public_id = $1
ORDER BY edge.sequence
)SQL",
      {result.route_segment.segment_id},
  });
  for (const auto& edge_row : edge_rows) {
    result.route_segment.edges.push_back(route_edge_from_row(edge_row));
  }

  if (result.vda_order_json.empty() && !result.route_segment.nodes.empty()) {
    result.vda_order_json = build_vda5050_order_json(result.route_segment);
  }
  if (result.publish_topic.empty() && !result.route_segment.vehicle_id.empty()) {
    result.publish_topic = vda_order_topic(result.route_segment);
  }

  return result;
}

void PostgresDispatchRepository::save_rmf_submission_receipt(
    const std::string& order_id, const RmfSubmissionReceipt& receipt) {
  const auto phase = receipt.phase == RmfSubmissionReceiptPhase::Applied
                         ? "APPLIED"
                         : "REJECTED";
  const auto payload =
      "{\"phase\":" + quote(phase) +
      ",\"submission\":" + rmf_task_submission_to_json(receipt.submission) +
      ",\"reasonCode\":" + quote(receipt.reason_code) +
      ",\"reasonMessage\":" + quote(receipt.reason_message) + "}";
  executor_->execute({
      "order_events.insert_rmf_submission_result",
      R"SQL(
INSERT INTO order_events (order_id, type, payload)
VALUES (
  (SELECT id FROM transport_orders WHERE public_id = $1),
  'RMF_SUBMISSION_RESULT',
  $2::jsonb
)
)SQL",
      {order_id, payload},
  });
}

std::optional<RmfSubmissionReceipt>
PostgresDispatchRepository::find_rmf_submission_receipt(
    const std::string& order_id) const {
  const auto row = executor_->query_one({
      "order_events.find_latest_rmf_submission_result",
      R"SQL(
SELECT
  COALESCE(event.payload ->> 'phase', '') AS phase,
  COALESCE((event.payload -> 'submission')::text, '') AS submission_json,
  COALESCE(event.payload ->> 'reasonCode', '') AS reason_code,
  COALESCE(event.payload ->> 'reasonMessage', '') AS reason_message
FROM order_events event
JOIN transport_orders order_row ON order_row.id = event.order_id
WHERE order_row.public_id = $1
  AND event.type = 'RMF_SUBMISSION_RESULT'
ORDER BY event.created_at DESC, event.id DESC
LIMIT 1
)SQL",
      {order_id},
  });
  if (!row) {
    return std::nullopt;
  }

  const auto submission =
      parse_rmf_task_submission_json(row->get("submission_json"));
  if (!submission) {
    throw std::runtime_error("invalid persisted RMF submission receipt");
  }
  const auto phase = row->get("phase");
  if (phase != "APPLIED" && phase != "REJECTED") {
    throw std::runtime_error("invalid persisted RMF submission receipt phase");
  }
  return RmfSubmissionReceipt{
      phase == "APPLIED" ? RmfSubmissionReceiptPhase::Applied
                         : RmfSubmissionReceiptPhase::Rejected,
      *submission,
      row->get("reason_code"),
      row->get("reason_message"),
  };
}

void PostgresDispatchRepository::save_rmf_navigation_intent_receipt(
    const std::string& order_id,
    const RmfNavigationIntentReceipt& receipt) {
  const auto payload =
      "{\"intent\":" + rmf_navigation_intent_to_json(receipt.intent) +
      ",\"vdaOrderUpdateId\":" +
      std::to_string(receipt.vda_order_update_id) + "}";
  executor_->execute({
      "order_events.insert_rmf_navigation_intent",
      R"SQL(
INSERT INTO order_events (order_id, type, payload)
VALUES (
  (SELECT id FROM transport_orders WHERE public_id = $1),
  'RMF_NAVIGATION_INTENT',
  $2::jsonb
)
)SQL",
      {order_id, payload},
  });
}

std::optional<RmfNavigationIntentReceipt>
PostgresDispatchRepository::find_rmf_navigation_intent_receipt(
    const std::string& order_id, const std::string& intent_id) const {
  const auto row = executor_->query_one({
      "order_events.find_rmf_navigation_intent",
      R"SQL(
SELECT
  (event.payload -> 'intent')::text AS intent_json,
  COALESCE(event.payload ->> 'vdaOrderUpdateId', '') AS vda_order_update_id
FROM order_events event
JOIN transport_orders order_row ON order_row.id = event.order_id
WHERE order_row.public_id = $1
  AND event.type = 'RMF_NAVIGATION_INTENT'
  AND event.payload -> 'intent' ->> 'intentId' = $2
ORDER BY event.created_at DESC, event.id DESC
LIMIT 1
)SQL",
      {order_id, intent_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return navigation_intent_receipt_from_row(*row);
}

std::optional<RmfNavigationIntentReceipt>
PostgresDispatchRepository::find_latest_rmf_navigation_intent_receipt(
    const std::string& order_id) const {
  const auto row = executor_->query_one({
      "order_events.find_latest_rmf_navigation_intent",
      R"SQL(
SELECT
  (event.payload -> 'intent')::text AS intent_json,
  COALESCE(event.payload ->> 'vdaOrderUpdateId', '') AS vda_order_update_id
FROM order_events event
JOIN transport_orders order_row ON order_row.id = event.order_id
WHERE order_row.public_id = $1
  AND event.type = 'RMF_NAVIGATION_INTENT'
ORDER BY (event.payload -> 'intent' ->> 'navigationSequence')::integer DESC,
         event.created_at DESC,
         event.id DESC
LIMIT 1
)SQL",
      {order_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return navigation_intent_receipt_from_row(*row);
}

PostgresVda5050OutboxRepository::PostgresVda5050OutboxRepository(
    std::shared_ptr<SqlExecutor> executor)
    : executor_(require_executor(std::move(executor))) {}

PostgresControlCommandRepository::PostgresControlCommandRepository(
    std::shared_ptr<SqlExecutor> executor)
    : executor_(require_executor(std::move(executor))) {}

int PostgresControlCommandRepository::next_header_id_for_vehicle(
    const std::string& vehicle_id) const {
  if (vehicle_id.empty()) {
    throw std::invalid_argument(
        "control header allocation requires vehicle id");
  }
  const auto row = executor_->query_one({
      "control_commands.next_header_id_for_vehicle",
      R"SQL(
SELECT (COALESCE(MAX(control_row.header_id), 0) + 1)::text AS next_header_id
FROM control_commands control_row
JOIN vehicles vehicle_row ON vehicle_row.id = control_row.vehicle_id
WHERE vehicle_row.public_id = $1
)SQL",
      {vehicle_id},
  });
  if (!row) {
    throw std::runtime_error("failed to allocate control header id");
  }
  return parse_int(row->get("next_header_id"), 1);
}

long long PostgresControlCommandRepository::next_sequence_for_order(
    const std::string& order_id) const {
  if (order_id.empty()) {
    throw std::invalid_argument(
        "control sequence allocation requires order id");
  }
  const auto row = executor_->query_one({
      "control_commands.next_sequence_for_order",
      R"SQL(
SELECT (COALESCE(MAX(control_row.command_sequence), 0) + 1)::text
         AS next_command_sequence
FROM control_commands control_row
JOIN transport_orders order_row ON order_row.id = control_row.order_id
WHERE order_row.public_id = $1
)SQL",
      {order_id},
  });
  if (!row) {
    throw std::runtime_error("failed to allocate control command sequence");
  }
  return parse_long_long(row->get("next_command_sequence"), 1);
}

void PostgresControlCommandRepository::save(
    const ControlCommand& command) {
  require_valid_control_command(command);
  const auto row = executor_->query_one({
      "control_commands.save",
      R"SQL(
INSERT INTO control_commands (
  public_id,
  order_id,
  vehicle_id,
  request_scope,
  command_type,
  command_sequence,
  action_id,
  header_id,
  vda_order_id,
  vda_order_update_id,
  idempotency_key,
  request_sha256,
  reason,
  restore_order_status,
  restore_current_step,
  restore_vehicle_status,
  status,
  failure_reason
) VALUES (
  $1,
  (SELECT id FROM transport_orders WHERE public_id = $2),
  (SELECT id FROM vehicles WHERE public_id = NULLIF($3, '')),
  $4,
  $5,
  $6::bigint,
  $7,
  $8::integer,
  $9,
  $10::integer,
  $11,
  $12,
  NULLIF($13, ''),
  NULLIF($14, '')::transport_order_status,
  NULLIF($15, ''),
  NULLIF($16, '')::vehicle_status,
  $17,
  NULLIF($18, '')
)
ON CONFLICT (public_id) DO UPDATE
SET status = EXCLUDED.status,
    failure_reason = EXCLUDED.failure_reason,
    updated_at = now()
WHERE control_commands.order_id = EXCLUDED.order_id
  AND control_commands.vehicle_id IS NOT DISTINCT FROM EXCLUDED.vehicle_id
  AND control_commands.request_scope = EXCLUDED.request_scope
  AND control_commands.command_type = EXCLUDED.command_type
  AND control_commands.command_sequence = EXCLUDED.command_sequence
  AND control_commands.action_id = EXCLUDED.action_id
  AND control_commands.header_id = EXCLUDED.header_id
  AND control_commands.vda_order_id = EXCLUDED.vda_order_id
  AND control_commands.vda_order_update_id = EXCLUDED.vda_order_update_id
  AND control_commands.idempotency_key = EXCLUDED.idempotency_key
  AND control_commands.request_sha256 = EXCLUDED.request_sha256
  AND control_commands.reason IS NOT DISTINCT FROM EXCLUDED.reason
  AND control_commands.restore_order_status IS NOT DISTINCT FROM
      EXCLUDED.restore_order_status
  AND control_commands.restore_current_step IS NOT DISTINCT FROM
      EXCLUDED.restore_current_step
  AND control_commands.restore_vehicle_status IS NOT DISTINCT FROM
      EXCLUDED.restore_vehicle_status
  AND (
    (control_commands.status = 'REQUESTED'
     AND EXCLUDED.status IN (
       'REQUESTED', 'FAILED', 'FINISHED', 'SUPERSEDED'
     ))
    OR (control_commands.status IN (
          'FAILED', 'FINISHED', 'SUPERSEDED'
        )
        AND control_commands.status = EXCLUDED.status
        AND control_commands.failure_reason IS NOT DISTINCT FROM
            EXCLUDED.failure_reason)
  )
RETURNING public_id AS command_id
)SQL",
      {
          command.command_id,
          command.order_id,
          command.vehicle_id,
          to_string(command.request_scope),
          to_string(command.type),
          std::to_string(command.command_sequence),
          command.action_id,
          int_text(command.header_id),
          command.vda_order_id,
          int_text(command.vda_order_update_id),
          command.idempotency_key,
          command.request_sha256,
          command.reason,
          command.restore_order_status
              ? to_string(*command.restore_order_status)
              : "",
          command.restore_current_step,
          command.restore_vehicle_status
              ? to_string(*command.restore_vehicle_status)
              : "",
          to_string(command.status),
          command.failure_reason,
      },
  });
  if (!row) {
    throw std::runtime_error(
        "control command conflicts with persisted identity or status");
  }
}

std::optional<ControlCommand>
PostgresControlCommandRepository::find_latest_by_order(
    const std::string& order_id) const {
  const auto row = executor_->query_one({
      "control_commands.find_latest_by_order",
      std::string(kControlCommandSelect) + R"SQL(
WHERE order_row.public_id = $1
ORDER BY control_row.command_sequence DESC
LIMIT 1
)SQL",
      {order_id},
  });
  return row ? std::optional<ControlCommand>{control_command_from_row(*row)}
             : std::optional<ControlCommand>{};
}

std::optional<ControlCommand>
PostgresControlCommandRepository::find_by_order_and_type(
    const std::string& order_id, const ControlCommandType type) const {
  const auto row = executor_->query_one({
      "control_commands.find_by_order_and_type",
      std::string(kControlCommandSelect) + R"SQL(
WHERE order_row.public_id = $1 AND control_row.command_type = $2
ORDER BY control_row.command_sequence DESC
LIMIT 1
)SQL",
      {order_id, to_string(type)},
  });
  return row ? std::optional<ControlCommand>{control_command_from_row(*row)}
             : std::optional<ControlCommand>{};
}

std::optional<ControlCommand>
PostgresControlCommandRepository::find_by_order_and_idempotency(
    const std::string& order_id, const std::string& idempotency_key) const {
  const auto row = executor_->query_one({
      "control_commands.find_by_order_and_idempotency",
      std::string(kControlCommandSelect) + R"SQL(
WHERE order_row.public_id = $1 AND control_row.idempotency_key = $2
)SQL",
      {order_id, idempotency_key},
  });
  return row ? std::optional<ControlCommand>{control_command_from_row(*row)}
             : std::optional<ControlCommand>{};
}

std::optional<ControlCommand>
PostgresControlCommandRepository::find_by_vehicle_and_idempotency(
    const std::string& vehicle_id, const std::string& idempotency_key) const {
  const auto row = executor_->query_one({
      "control_commands.find_by_vehicle_and_idempotency",
      std::string(kControlCommandSelect) + R"SQL(
WHERE vehicle.public_id = $1
  AND control_row.request_scope = 'VEHICLE'
  AND control_row.idempotency_key = $2
)SQL",
      {vehicle_id, idempotency_key},
  });
  return row ? std::optional<ControlCommand>{control_command_from_row(*row)}
             : std::optional<ControlCommand>{};
}

std::optional<ControlCommand> PostgresControlCommandRepository::find_by_id(
    const std::string& command_id) const {
  const auto row = executor_->query_one({
      "control_commands.find_by_id",
      std::string(kControlCommandSelect) +
          "WHERE control_row.public_id = $1",
      {command_id},
  });
  return row ? std::optional<ControlCommand>{control_command_from_row(*row)}
             : std::optional<ControlCommand>{};
}

std::optional<ControlCommand>
PostgresControlCommandRepository::find_by_action_id(
    const std::string& action_id) const {
  const auto row = executor_->query_one({
      "control_commands.find_by_action_id",
      std::string(kControlCommandSelect) + "WHERE control_row.action_id = $1",
      {action_id},
  });
  return row ? std::optional<ControlCommand>{control_command_from_row(*row)}
             : std::optional<ControlCommand>{};
}

Vda5050OutboxMessage PostgresVda5050OutboxRepository::enqueue_order(
    const Vda5050OutboxMessage& message) {
  if (message.deduplication_key.empty() || message.order_id.empty() ||
      message.vehicle_id.empty() || message.vda_order_id.empty() ||
      message.topic.empty() || message.payload.empty() || message.qos < 1) {
    throw std::invalid_argument("VDA5050 outbox message is incomplete");
  }
  if (message.message_type != "ORDER" &&
      message.message_type != "INSTANT_ACTION") {
    throw std::invalid_argument("unsupported VDA5050 outbox message type");
  }
  if ((message.message_type == "ORDER" &&
       !message.control_command_id.empty()) ||
      (message.message_type == "INSTANT_ACTION" &&
       (message.control_command_id.empty() ||
        !message.route_segment_id.empty()))) {
    throw std::invalid_argument(
        "VDA5050 outbox message has an invalid command linkage");
  }

  const auto sql = std::string(R"SQL(
WITH persisted AS (
  INSERT INTO vda5050_outbox (
    deduplication_key,
    order_id,
    vehicle_id,
    route_segment_id,
    control_command_id,
    message_type,
    vda_order_id,
    vda_order_update_id,
    topic,
    payload,
    qos,
    retain
  ) VALUES (
    $1,
    (SELECT id FROM transport_orders WHERE public_id = $2),
    (SELECT id FROM vehicles WHERE public_id = $3),
    (SELECT id FROM route_segments WHERE public_id = NULLIF($4, '')),
    (SELECT id FROM control_commands WHERE public_id = NULLIF($5, '')),
    $6,
    $7,
    $8::integer,
    $9,
    $10::jsonb,
    $11::smallint,
    $12::boolean
  )
  ON CONFLICT (deduplication_key)
  DO UPDATE SET deduplication_key = EXCLUDED.deduplication_key
  WHERE vda5050_outbox.order_id = EXCLUDED.order_id
    AND vda5050_outbox.vehicle_id = EXCLUDED.vehicle_id
    AND vda5050_outbox.route_segment_id IS NOT DISTINCT FROM EXCLUDED.route_segment_id
    AND vda5050_outbox.control_command_id IS NOT DISTINCT FROM EXCLUDED.control_command_id
    AND vda5050_outbox.message_type = EXCLUDED.message_type
    AND vda5050_outbox.vda_order_id = EXCLUDED.vda_order_id
    AND vda5050_outbox.vda_order_update_id = EXCLUDED.vda_order_update_id
    AND vda5050_outbox.topic = EXCLUDED.topic
    AND vda5050_outbox.payload = EXCLUDED.payload
    AND vda5050_outbox.qos = EXCLUDED.qos
    AND vda5050_outbox.retain = EXCLUDED.retain
  RETURNING *
)
)SQL") + outbox_select_from("persisted");
  const auto row = executor_->query_one({
      "vda5050_outbox.enqueue_order",
      sql,
      {
          message.deduplication_key,
          message.order_id,
          message.vehicle_id,
          message.route_segment_id,
          message.control_command_id,
          message.message_type,
          message.vda_order_id,
          int_text(message.vda_order_update_id),
          message.topic,
          message.payload,
          int_text(message.qos),
          bool_text(message.retain),
      },
  });
  if (!row) {
    throw std::runtime_error(
        "VDA5050 outbox delivery key conflicts with persisted payload");
  }
  return outbox_message_from_row(*row);
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::find_by_deduplication_key(
    const std::string& deduplication_key) const {
  const auto row = executor_->query_one({
      "vda5050_outbox.find_by_deduplication_key",
      kOutboxSelect + "WHERE outbox.deduplication_key = $1",
      {deduplication_key},
  });
  if (!row) {
    return std::nullopt;
  }
  return outbox_message_from_row(*row);
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::find_by_id(
    const std::string& message_id) const {
  const auto row = executor_->query_one({
      "vda5050_outbox.find_by_id",
      kOutboxSelect + "WHERE outbox.id = $1::uuid",
      {message_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return outbox_message_from_row(*row);
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::find_by_control_command_id(
    const std::string& control_command_id) const {
  const auto row = executor_->query_one({
      "vda5050_outbox.find_by_control_command_id",
      kOutboxSelect + R"SQL(
WHERE control_row.public_id = $1
  AND outbox.message_type = 'INSTANT_ACTION'
)SQL",
      {control_command_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return outbox_message_from_row(*row);
}

int PostgresVda5050OutboxRepository::next_order_update_id(
    const std::string& vda_order_id) const {
  if (vda_order_id.empty()) {
    throw std::invalid_argument("VDA5050 order id is required");
  }
  const auto row = executor_->query_one({
      "vda5050_outbox.next_order_update_id",
      R"SQL(
SELECT (COALESCE(MAX(version.vda_order_update_id), 0) + 1)::text
         AS next_order_update_id
FROM (
  SELECT vda_order_update_id
  FROM vda5050_outbox
  WHERE message_type = 'ORDER'
    AND vda_order_id = $1
  UNION ALL
  SELECT vda_order_update_id
  FROM route_segments
  WHERE vda_order_id = $1
) version
)SQL",
      {vda_order_id},
  });
  if (!row) {
    throw std::runtime_error("failed to allocate VDA5050 order update id");
  }
  return parse_int(row->get("next_order_update_id"), 1);
}

bool PostgresVda5050OutboxRepository::supersede_unpublished_for_order(
    const std::string& order_id) {
  if (order_id.empty()) {
    throw std::invalid_argument("outbox supersede requires order id");
  }
  const auto row = executor_->query_one({
      "vda5050_outbox.supersede_unpublished_for_order",
      R"SQL(
WITH locked AS MATERIALIZED (
  SELECT outbox.id, outbox.status, outbox.attempt_count, outbox.last_error
  FROM vda5050_outbox outbox
  JOIN transport_orders order_row ON order_row.id = outbox.order_id
  WHERE order_row.public_id = $1
    AND outbox.message_type = 'ORDER'
    AND outbox.status IN ('PENDING', 'IN_FLIGHT', 'FAILED')
  FOR UPDATE OF outbox
), decision AS (
  SELECT NOT EXISTS (
    SELECT 1
    FROM locked
    WHERE status = 'IN_FLIGHT'
       OR attempt_count > 0
       OR last_error IS NOT NULL
  ) AS allowed
), superseded AS (
  UPDATE vda5050_outbox outbox_row
  SET status = 'SUPERSEDED',
      claim_token = NULL,
      claimed_by = NULL,
      claimed_at = NULL,
      lease_expires_at = NULL,
      updated_at = now()
  FROM decision
  WHERE decision.allowed
    AND outbox_row.id IN (
      SELECT id FROM locked WHERE status IN ('PENDING', 'FAILED')
        AND attempt_count = 0
        AND last_error IS NULL
    )
  RETURNING outbox_row.id
)
SELECT decision.allowed::text AS allowed
FROM decision
)SQL",
      {order_id},
  });
  return row && parse_bool(row->get("allowed"));
}

bool PostgresVda5050OutboxRepository::
    supersede_unattempted_control_delivery(
        const std::string& control_command_id) {
  if (control_command_id.empty()) {
    throw std::invalid_argument(
        "control outbox supersede requires control command id");
  }
  const auto row = executor_->query_one({
      "vda5050_outbox.supersede_unattempted_control_delivery",
      R"SQL(
WITH superseded AS (
  UPDATE vda5050_outbox outbox_row
  SET status = 'SUPERSEDED',
      claim_token = NULL,
      claimed_by = NULL,
      claimed_at = NULL,
      lease_expires_at = NULL,
      last_error = NULL,
      updated_at = now()
  WHERE outbox_row.control_command_id = (
      SELECT control_row.id
      FROM control_commands control_row
      WHERE control_row.public_id = $1
    )
    AND outbox_row.message_type = 'INSTANT_ACTION'
    AND outbox_row.status IN ('PENDING', 'FAILED')
    AND outbox_row.attempt_count = 0
    AND (outbox_row.last_error IS NULL OR outbox_row.last_error = '')
  RETURNING outbox_row.id
)
SELECT EXISTS (SELECT 1 FROM superseded)::text AS superseded
)SQL",
      {control_command_id},
  });
  return row && parse_bool(row->get("superseded"));
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::find_latest_published_order_for_order(
    const std::string& order_id) const {
  if (order_id.empty()) {
    throw std::invalid_argument("published outbox lookup requires order id");
  }
  const auto row = executor_->query_one({
      "vda5050_outbox.find_latest_published_order_for_order",
      kOutboxSelect +
          R"SQL(
WHERE order_row.public_id = $1
  AND outbox.message_type = 'ORDER'
  AND outbox.status = 'PUBLISHED'
ORDER BY outbox.enqueue_sequence DESC
LIMIT 1
)SQL",
      {order_id},
  });
  return row ? std::optional<Vda5050OutboxMessage>{
                   outbox_message_from_row(*row)}
             : std::optional<Vda5050OutboxMessage>{};
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::claim_next(
    const std::string& worker_id, const int lease_seconds) {
  if (worker_id.empty() || lease_seconds < 0) {
    throw std::invalid_argument("outbox claim requires worker and lease");
  }
  const auto sql = std::string(R"SQL(
WITH candidate AS (
  SELECT candidate.id
  FROM vda5050_outbox candidate
  WHERE (
      (candidate.status = 'PENDING' AND candidate.available_at <= now())
      OR
      (candidate.status = 'IN_FLIGHT' AND candidate.lease_expires_at <= now())
    )
    AND NOT EXISTS (
      SELECT 1
      FROM vda5050_outbox earlier
      WHERE earlier.vehicle_id = candidate.vehicle_id
        AND earlier.enqueue_sequence < candidate.enqueue_sequence
        AND earlier.status NOT IN ('PUBLISHED', 'SUPERSEDED')
    )
  ORDER BY candidate.enqueue_sequence
  FOR UPDATE SKIP LOCKED
  LIMIT 1
), claimed AS (
  UPDATE vda5050_outbox outbox_row
  SET status = 'IN_FLIGHT',
      attempt_count = outbox_row.attempt_count + 1,
      claim_token = gen_random_uuid(),
      claimed_by = $1,
      claimed_at = now(),
      lease_expires_at = now() + GREATEST($2::integer, 0) * interval '1 second',
      updated_at = now()
  FROM candidate
  WHERE outbox_row.id = candidate.id
  RETURNING outbox_row.*
)
)SQL") + outbox_select_from("claimed");
  const auto row = executor_->query_one({
      "vda5050_outbox.claim_next",
      sql,
      {worker_id, int_text(lease_seconds)},
  });
  if (!row) {
    return std::nullopt;
  }
  return outbox_message_from_row(*row);
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::mark_published(
    const std::string& message_id, const std::string& worker_id,
    const std::string& claim_token) {
  const auto sql = std::string(R"SQL(
WITH published AS (
  UPDATE vda5050_outbox outbox_row
  SET status = 'PUBLISHED',
      claim_token = NULL,
      claimed_by = NULL,
      claimed_at = NULL,
      lease_expires_at = NULL,
      published_at = now(),
      last_error = NULL,
      updated_at = now()
  WHERE outbox_row.id = $1::uuid
    AND outbox_row.status = 'IN_FLIGHT'
    AND outbox_row.claimed_by = $2
    AND outbox_row.claim_token = $3::uuid
  RETURNING outbox_row.*
)
)SQL") + outbox_select_from("published");
  const auto row = executor_->query_one({
      "vda5050_outbox.mark_published",
      sql,
      {message_id, worker_id, claim_token},
  });
  if (!row) {
    return std::nullopt;
  }
  return outbox_message_from_row(*row);
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::settle_control_delivery(
    const std::string& control_command_id) {
  if (control_command_id.empty()) {
    throw std::invalid_argument(
        "control outbox settlement requires control command id");
  }
  const auto sql = std::string(R"SQL(
WITH settled AS (
  UPDATE vda5050_outbox outbox_row
  SET status = CASE
        WHEN outbox_row.status = 'PUBLISHED' THEN 'PUBLISHED'
        ELSE 'SUPERSEDED'
      END,
      claim_token = NULL,
      claimed_by = NULL,
      claimed_at = NULL,
      lease_expires_at = NULL,
      last_error = NULL,
      updated_at = now()
  WHERE outbox_row.control_command_id = (
      SELECT control_row.id
      FROM control_commands control_row
      WHERE control_row.public_id = $1
    )
    AND outbox_row.message_type = 'INSTANT_ACTION'
    AND outbox_row.status IN (
      'PENDING', 'IN_FLIGHT', 'FAILED', 'PUBLISHED', 'SUPERSEDED'
    )
  RETURNING outbox_row.*
)
)SQL") + outbox_select_from("settled");
  const auto row = executor_->query_one({
      "vda5050_outbox.settle_control_delivery",
      sql,
      {control_command_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return outbox_message_from_row(*row);
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::mark_failed(
    const std::string& message_id, const std::string& worker_id,
    const std::string& claim_token, const std::string& error,
    const int retry_delay_seconds, const int max_attempts) {
  const auto sql = std::string(R"SQL(
WITH failed AS (
  UPDATE vda5050_outbox outbox_row
  SET status = CASE
        WHEN outbox_row.attempt_count >= GREATEST($6::integer, 1)
          THEN 'FAILED'
        ELSE 'PENDING'
      END,
      available_at = CASE
        WHEN outbox_row.attempt_count >= GREATEST($6::integer, 1)
          THEN outbox_row.available_at
        ELSE now() + GREATEST($5::integer, 0) * interval '1 second'
      END,
      claim_token = NULL,
      claimed_by = NULL,
      claimed_at = NULL,
      lease_expires_at = NULL,
      last_error = left($4, 2000),
      updated_at = now()
  WHERE outbox_row.id = $1::uuid
    AND outbox_row.status = 'IN_FLIGHT'
    AND outbox_row.claimed_by = $2
    AND outbox_row.claim_token = $3::uuid
  RETURNING outbox_row.*
)
)SQL") + outbox_select_from("failed");
  const auto row = executor_->query_one({
      "vda5050_outbox.mark_failed",
      sql,
      {message_id, worker_id, claim_token, error,
       int_text(retry_delay_seconds), int_text(max_attempts)},
  });
  if (!row) {
    return std::nullopt;
  }
  return outbox_message_from_row(*row);
}

std::optional<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::requeue_failed(
    const std::string& message_id) {
  const auto sql = std::string(R"SQL(
WITH requeued AS (
  UPDATE vda5050_outbox outbox_row
  SET status = 'PENDING',
      attempt_count = 0,
      available_at = now(),
      claim_token = NULL,
      claimed_by = NULL,
      claimed_at = NULL,
      lease_expires_at = NULL,
      updated_at = now()
  WHERE outbox_row.id = $1::uuid
    AND outbox_row.status = 'FAILED'
  RETURNING outbox_row.*
)
)SQL") + outbox_select_from("requeued");
  const auto row = executor_->query_one({
      "vda5050_outbox.requeue_failed",
      sql,
      {message_id},
  });
  if (!row) {
    return std::nullopt;
  }
  return outbox_message_from_row(*row);
}

std::vector<Vda5050OutboxMessage>
PostgresVda5050OutboxRepository::list() const {
  const auto rows = executor_->query({
      "vda5050_outbox.list",
      kOutboxSelect + "ORDER BY outbox.enqueue_sequence",
      {},
  });
  std::vector<Vda5050OutboxMessage> messages;
  messages.reserve(rows.size());
  for (const auto& row : rows) {
    messages.push_back(outbox_message_from_row(row));
  }
  return messages;
}

RepositorySet make_postgres_repositories(
    std::shared_ptr<SqlExecutor> executor) {
  auto shared_executor = require_executor(std::move(executor));
  return RepositorySet{
      std::make_shared<PostgresOrderRepository>(shared_executor),
      std::make_shared<PostgresVehicleRepository>(shared_executor),
      std::make_shared<PostgresDispatchRepository>(shared_executor),
      std::make_shared<PostgresVda5050OutboxRepository>(shared_executor),
      std::make_shared<PostgresControlCommandRepository>(shared_executor),
      shared_executor,
  };
}

}  // namespace amr
