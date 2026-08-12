#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace amr {

enum class TransportOrderStatus {
  Created,
  Accepted,
  Dispatching,
  Assigned,
  GoingToPickup,
  Picking,
  GoingToDropoff,
  Dropping,
  Completed,
  PauseRequested,
  Paused,
  ResumeRequested,
  CancelRequested,
  Canceled,
  Failed,
  Recovering,
  ManualRequired,
};

enum class VehicleStatus {
  Idle,
  Executing,
  GoingToPickup,
  Picking,
  GoingToDropoff,
  Dropping,
  Charging,
  Paused,
  Offline,
  Error,
  Maintenance,
  ManualRequired,
};

enum class ConnectionStatus {
  Online,
  Unstable,
  Offline,
};

struct Action {
  std::string action_type;
  std::string action_id;
  std::string blocking_type{"HARD"};
};

struct TaskStep {
  std::string step_id;
  std::string order_id;
  int sequence{};
  std::string type;
  std::string status{"PENDING"};
  std::string target_location_code;
  std::string action_name;
};

struct TransportOrder {
  std::string order_id;
  std::string external_order_id;
  std::string source_system;
  std::string pickup_location_code;
  std::string dropoff_location_code;
  int priority{50};
  TransportOrderStatus status{TransportOrderStatus::Accepted};
  std::string assigned_vehicle_id;
  std::string current_step;
  std::string current_node_id;
  int completed_steps{0};
  int total_steps{0};
  int current_node_sequence_id{-1};
  // PostgreSQL-backed orders are pinned to the map version that resolved their
  // pickup/dropoff locations. The RMF names may intentionally differ from the
  // business location codes and must therefore travel as explicit metadata.
  std::string site_code;
  std::string map_version;
  std::string pickup_rmf_waypoint_name;
  std::string dropoff_rmf_waypoint_name;
  std::string source_sha256;
  std::string manifest_sha256;
  long long activation_generation{};
};

struct Vehicle {
  std::string vehicle_id;
  std::string fleet_id;
  std::string code;
  std::string manufacturer;
  std::string serial_number;
  std::string model;
  VehicleStatus status{VehicleStatus::Offline};
  ConnectionStatus connection_status{ConnectionStatus::Offline};
  double battery_level{90.0};
  std::string floor_code{"F1"};
  double x{0.0};
  double y{0.0};
  double yaw{0.0};
  bool loaded{false};
  std::string current_order_id;
};

struct RouteNode {
  std::string node_id;
  int sequence_id{};
  double x{};
  double y{};
  double theta{};
  bool released{true};
  std::vector<Action> actions;
  std::string map_id{"default"};
  // Runtime-map routes retain the submitted business location (or waypoint
  // code for transit nodes) so persistence can validate the binding.
  std::string location_code;
};

struct RouteEdge {
  std::string edge_id;
  int sequence_id{};
  std::string start_node_id;
  std::string end_node_id;
  bool released{true};
  double max_speed{1.0};
};

struct RouteSegment {
  std::string segment_id;
  std::string order_id;
  std::string vehicle_id;
  std::string manufacturer;
  std::string serial_number;
  std::string vda_order_id;
  int order_update_id{1};
  // Progressive RMF execution can release several VDA5050 order updates for
  // one business order. Only the final fragment is allowed to complete and
  // release the transport order when its last node is reached.
  bool completes_order{true};
  std::vector<RouteNode> nodes;
  std::vector<RouteEdge> edges;
  // Empty identity fields preserve legacy in-memory fixtures. Runtime-map
  // routes populate the complete tuple and Kernel persists it with the route.
  std::string site_code;
  std::string map_version;
  std::string source_sha256;
  std::string manifest_sha256;
  long long activation_generation{};
};

struct VdaActionState {
  std::string action_id;
  std::string action_type;
  std::string action_status;
};

struct VdaState {
  std::string manufacturer;
  std::string serial_number;
  std::string order_id;
  int order_update_id{1};
  std::string last_node_id;
  bool has_errors{false};
  std::vector<std::string> error_types;
  std::vector<VdaActionState> instant_action_states;
  int last_node_sequence_id{};
  // VDA5050 startPause/stopPause terminal acknowledgement is only complete
  // when the linked top-level paused state is present and agrees with the
  // action. Absence must never be interpreted as false.
  std::optional<bool> paused;
};

enum class ControlCommandType {
  CancelOrder,
  StartPause,
  StopPause,
};

enum class ControlRequestScope {
  Order,
  Vehicle,
};

enum class ControlCommandStatus {
  Requested,
  Finished,
  Failed,
  Superseded,
};

struct ControlCommand {
  std::string command_id;
  std::string order_id;
  std::string vehicle_id;
  ControlRequestScope request_scope{ControlRequestScope::Order};
  ControlCommandType type{ControlCommandType::CancelOrder};
  long long command_sequence{1};
  std::string action_id;
  int header_id{1};
  std::string vda_order_id;
  int vda_order_update_id{1};
  std::string idempotency_key;
  std::string request_sha256;
  std::string reason;
  std::optional<TransportOrderStatus> restore_order_status;
  std::string restore_current_step;
  std::optional<VehicleStatus> restore_vehicle_status;
  ControlCommandStatus status{ControlCommandStatus::Requested};
  std::string failure_reason;
};

struct DispatchResult {
  TransportOrder order;
  Vehicle vehicle;
  std::vector<TaskStep> task_steps;
  std::string rmf_task_id;
  std::string rmf_plan_id;
  RouteSegment route_segment;
  std::string vda_order_json;
  std::string publish_topic;
};

std::string to_string(TransportOrderStatus status);
std::string to_string(VehicleStatus status);
std::string to_string(ConnectionStatus status);
std::string to_string(ControlCommandType type);
std::string to_string(ControlRequestScope scope);
std::string to_string(ControlCommandStatus status);

std::string make_id(const std::string& prefix);

}  // namespace amr
