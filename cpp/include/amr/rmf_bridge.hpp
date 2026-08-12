#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "amr/domain.hpp"

namespace amr {

enum class RmfTaskKind {
  PickupDropoff,
  Move,
  Charge,
  Wait,
};

enum class RmfTaskStatus {
  Submitted,
  Awarded,
  Executing,
  Completed,
  Failed,
  Canceled,
};

struct RmfTaskRequest {
  std::string request_id;
  std::string order_id;
  RmfTaskKind kind{RmfTaskKind::PickupDropoff};
  std::string pickup_location_code;
  std::string dropoff_location_code;
  int priority{50};
};

struct RmfWaypointPlan {
  std::string waypoint_name;
  std::string vda_node_id;
  std::string location_code;
  std::string floor_code{"F1"};
  double x{};
  double y{};
  double yaw{};
  std::string map_id{"default"};
};

struct RmfLanePlan {
  std::string lane_name;
  std::string vda_edge_id;
  std::string start_vda_node_id;
  std::string end_vda_node_id;
  double max_speed{1.0};
};

struct RmfRoutePlan {
  std::string plan_id;
  std::string task_id;
  std::string order_id;
  std::string fleet_id;
  std::string vehicle_id;
  std::vector<RmfWaypointPlan> waypoints;
  std::vector<RmfLanePlan> lanes;
  std::string site_code;
  std::string map_version;
  std::string source_sha256;
  std::string manifest_sha256;
  long long activation_generation{};
};

struct RmfTaskSubmission {
  bool accepted{false};
  std::string task_id;
  RmfTaskStatus status{RmfTaskStatus::Failed};
  std::string assigned_vehicle_id;
  std::string message;
  std::optional<RmfRoutePlan> route_plan;
};

// A single EasyFullControl navigation command. The adapter supplies both the
// fragment that must be sent to the vehicle and the aggregate route known so
// far. Kernel owns VDA5050 identity allocation, payload construction and
// durable delivery.
struct RmfNavigationIntent {
  std::string intent_id;
  int navigation_sequence{};
  bool route_complete{false};
  RmfRoutePlan fragment_route;
  RmfRoutePlan aggregate_route;
};

class RmfTaskClient {
 public:
  virtual ~RmfTaskClient() = default;

  virtual RmfTaskSubmission submit_task(
      const RmfTaskRequest& request,
      const std::vector<Vehicle>& candidate_vehicles) = 0;
  virtual bool cancel_task(const std::string& task_id) = 0;
};

class InMemoryRmfTaskClient final : public RmfTaskClient {
 public:
  RmfTaskSubmission submit_task(
      const RmfTaskRequest& request,
      const std::vector<Vehicle>& candidate_vehicles) override;
  bool cancel_task(const std::string& task_id) override;

  const std::vector<std::string>& canceled_task_ids() const;

 private:
  std::vector<std::string> canceled_task_ids_;
};

RmfTaskRequest build_rmf_task_request(const TransportOrder& order);

std::string build_rmf_dispatch_api_request_json(
    const RmfTaskRequest& request, std::int64_t unix_millis_request_time,
    const std::string& requester = "mhs-kernel",
    const std::string& fleet_name = "");

std::string rmf_task_request_to_json(const RmfTaskRequest& request);

std::string rmf_route_plan_to_json(const RmfRoutePlan& plan);

std::optional<RmfRoutePlan> parse_rmf_route_plan_json(
    const std::string& payload);

std::optional<RmfTaskSubmission> parse_rmf_task_submission_json(
    const std::string& payload);

std::optional<RmfNavigationIntent> parse_rmf_navigation_intent_json(
    const std::string& payload);

RouteSegment convert_rmf_plan_to_route_segment(
    const RmfRoutePlan& plan, const TransportOrder& order,
    const Vehicle& vehicle);

std::string to_string(RmfTaskKind kind);
std::string to_string(RmfTaskStatus status);
std::string rmf_task_submission_to_json(const RmfTaskSubmission& submission);

std::string rmf_navigation_intent_to_json(
    const RmfNavigationIntent& intent);

}  // namespace amr
