#pragma once

#include <optional>
#include <string>
#include <vector>

#include "amr/domain.hpp"

namespace amr {

struct MockVehicleNode {
  std::string node_id;
  int sequence_id{};
  double x{};
  double y{};
  double theta{};
};

struct MockVehicleOrder {
  std::string manufacturer;
  std::string serial_number;
  std::string order_id;
  int order_update_id{1};
  std::vector<MockVehicleNode> nodes;
  std::vector<std::string> node_ids;
};

struct MockVehicleInstantAction {
  std::string manufacturer;
  std::string serial_number;
  std::string action_type;
  std::string action_id;
  std::string target_order_id;
};

std::optional<MockVehicleOrder> parse_mock_vehicle_order_json(
    const std::string& payload);

std::optional<MockVehicleInstantAction>
parse_mock_vehicle_instant_actions_json(const std::string& payload);

class MockVehicleRuntime {
 public:
  MockVehicleRuntime(std::string manufacturer, std::string serial_number);

  // Exact logical redeliveries are accepted without restarting execution.
  // Conflicting payloads for the same order/update identity and stale updates
  // for the current order are rejected.
  bool accept_order_json(const std::string& payload);

  // The durable control owner is the Kernel. The mock accepts the mandatory
  // VDA5050 cancelOrder/startPause/stopPause instant actions, binds every
  // action identity to the active order/update, and replays FINISHED
  // acknowledgements without executing an action twice.
  bool accept_instant_actions_json(const std::string& payload);

  std::optional<VdaState> advance();

  bool has_active_order() const;
  bool is_completed() const;
  bool is_canceled() const;

  const std::optional<MockVehicleOrder>& active_order() const;

 private:
  struct AcceptedInstantAction {
    MockVehicleInstantAction action;
    std::string order_id;
    int order_update_id{};
  };

  VdaState current_state() const;

  std::string manufacturer_;
  std::string serial_number_;
  std::optional<MockVehicleOrder> active_order_;
  std::string active_order_payload_;
  std::size_t next_node_index_{0};
  std::string last_node_id_;
  int last_node_sequence_id_{};
  std::vector<AcceptedInstantAction> instant_action_history_;
  std::optional<std::size_t> pending_ack_index_;
  bool paused_{false};
  bool canceled_{false};
  bool completed_{false};
};

}  // namespace amr
