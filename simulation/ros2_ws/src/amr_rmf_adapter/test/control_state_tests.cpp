#include <deque>
#include <string>

#include <gtest/gtest.h>

#include "amr_rmf_adapter/control_state.hpp"

namespace {

amr::RmfWaypointPlan waypoint(const std::string& name, const double yaw) {
  return amr::RmfWaypointPlan{
      name, "N-" + name, name, "F1", 0.0, 0.0, yaw};
}

TEST(ControlAckBuffer, KeepsOneShotAckUntilActionIdentityIsKnown) {
  std::deque<std::string> queue{
      R"({"instantActionStates":[{"actionId":"act-cancel","actionStatus":"FINISHED"}]})"};
  const auto original_payload = queue.front();

  const auto before_probe =
      amr_rmf_adapter::take_buffered_control_ack(queue, "");
  EXPECT_FALSE(before_probe.has_value());
  ASSERT_EQ(queue.size(), 1U);
  EXPECT_EQ(queue.front(), original_payload);

  const auto after_probe =
      amr_rmf_adapter::take_buffered_control_ack(queue, "act-cancel");
  ASSERT_TRUE(after_probe.has_value());
  EXPECT_EQ(*after_probe, original_payload);
  EXPECT_TRUE(queue.empty());
}

TEST(ControlAckBuffer, AppliesOnlyTheStableCancelActionIdentity) {
  amr::VdaState state;
  state.instant_action_states.push_back(
      {"act-other", "cancelOrder", "FINISHED"});
  state.instant_action_states.push_back(
      {"act-cancel", "cancelOrder", "FINISHED"});

  EXPECT_EQ(amr_rmf_adapter::classify_control_ack_identity(state, ""),
            amr_rmf_adapter::ControlAckIdentityMatch::AwaitingActionIdentity);
  EXPECT_EQ(
      amr_rmf_adapter::classify_control_ack_identity(state, "act-cancel"),
      amr_rmf_adapter::ControlAckIdentityMatch::Match);
  EXPECT_EQ(amr_rmf_adapter::classify_control_ack_identity(state, "missing"),
            amr_rmf_adapter::ControlAckIdentityMatch::Mismatch);
}

TEST(TerminalPosition, UsesNodeAndSequenceToResolveRepeatedWaypoints) {
  amr::RmfRoutePlan route;
  route.waypoints = {
      waypoint("DROP", 0.1),
      waypoint("PICK", 0.2),
      waypoint("DROP", 0.3),
  };

  const auto pickup = amr_rmf_adapter::retained_route_waypoint_index(
      route, "N-PICK", 2);
  ASSERT_TRUE(pickup.has_value());
  EXPECT_EQ(*pickup, 1U);

  const auto second_drop = amr_rmf_adapter::retained_route_waypoint_index(
      route, "N-DROP", 4);
  ASSERT_TRUE(second_drop.has_value());
  EXPECT_EQ(*second_drop, 2U);

  EXPECT_FALSE(amr_rmf_adapter::retained_route_waypoint_index(
                   route, "N-DROP", 2)
                   .has_value());
  EXPECT_FALSE(amr_rmf_adapter::retained_route_waypoint_index(
                   route, "N-DROP", 3)
                   .has_value());
  EXPECT_FALSE(amr_rmf_adapter::retained_route_waypoint_index(
                   route, "N-UNKNOWN", 0)
                   .has_value());
}

TEST(TerminalPosition, ResolvesBusinessFloorThroughRuntimeProjection) {
  amr::RuntimeMapNode mapped;
  mapped.code = "LIFT-F2";
  mapped.floor_code = "F2";
  mapped.map_id = "SITE_DEMO/0.1.0/F2";
  mapped.vda_node_id = "N-LIFT-F2";
  mapped.rmf_waypoint_name = "LIFT-F2";

  const amr::RmfWaypointPlan retained{
      "LIFT-F2",
      "N-LIFT-F2",
      "LIFT-F2",
      "F2",
      10.0,
      1.0,
      0.0,
      "SITE_DEMO/0.1.0/F2",
  };

  EXPECT_TRUE(amr_rmf_adapter::terminal_waypoint_matches_runtime_mapping(
      retained, mapped, "LIFT-F2", "mvp_simple", "mvp_simple"));
  EXPECT_FALSE(amr_rmf_adapter::terminal_waypoint_matches_runtime_mapping(
      retained, mapped, "LIFT-F2", "F2", "mvp_simple"));

  mapped.floor_code = "F1";
  EXPECT_FALSE(amr_rmf_adapter::terminal_waypoint_matches_runtime_mapping(
      retained, mapped, "LIFT-F2", "mvp_simple", "mvp_simple"));
  mapped.floor_code = "F2";

  auto inconsistent = retained;
  inconsistent.vda_node_id = "N-OTHER";
  EXPECT_FALSE(amr_rmf_adapter::terminal_waypoint_matches_runtime_mapping(
      inconsistent, mapped, "LIFT-F2", "mvp_simple", "mvp_simple"));
  inconsistent = retained;
  inconsistent.location_code = "OTHER";
  EXPECT_FALSE(amr_rmf_adapter::terminal_waypoint_matches_runtime_mapping(
      inconsistent, mapped, "LIFT-F2", "mvp_simple", "mvp_simple"));
  inconsistent = retained;
  inconsistent.map_id = "SITE_DEMO/0.1.0/F1";
  EXPECT_FALSE(amr_rmf_adapter::terminal_waypoint_matches_runtime_mapping(
      inconsistent, mapped, "LIFT-F2", "mvp_simple", "mvp_simple"));
}

TEST(TerminalPosition, DecommissionsUnresolvedOrManualTerminalState) {
  using amr_rmf_adapter::TerminalControlEffect;
  EXPECT_EQ(amr_rmf_adapter::terminal_control_effect("CANCELED", true),
            TerminalControlEffect::UpdatePositionThenRelease);
  EXPECT_EQ(amr_rmf_adapter::terminal_control_effect("CANCELED", false),
            TerminalControlEffect::DecommissionThenRelease);
  EXPECT_EQ(
      amr_rmf_adapter::terminal_control_effect("MANUAL_REQUIRED", true),
      TerminalControlEffect::DecommissionThenRelease);
}

}  // namespace
