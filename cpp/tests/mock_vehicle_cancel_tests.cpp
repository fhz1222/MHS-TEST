#include <cassert>
#include <iostream>
#include <string>

#include "amr/mock_vehicle_runtime.hpp"
#include "amr/ros2_gazebo_mock_vehicle_adapter.hpp"
#include "amr/vda5050.hpp"

namespace {

std::string order_payload(const std::string& order_id,
                          const int order_update_id,
                          const std::string& first_node,
                          const std::string& final_node) {
  return "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
         "\"orderId\":\"" +
         order_id + "\",\"orderUpdateId\":" +
         std::to_string(order_update_id) +
         ",\"nodes\":[{\"nodeId\":\"" + first_node +
         "\",\"sequenceId\":0"
         ",\"nodePosition\":{\"x\":0,\"y\":0,\"theta\":0}},"
         "{\"nodeId\":\"" + final_node +
         "\",\"sequenceId\":2"
         ",\"nodePosition\":{\"x\":1,\"y\":0,\"theta\":0}}]}";
}

std::string cancel_payload(const std::string& action_id,
                           const std::string& order_id = "vda_order_a") {
  return "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
         "\"actions\":[{\"actionId\":\"" + action_id +
         "\",\"actionType\":\"cancelOrder\",\"blockingType\":\"NONE\","
         "\"actionParameters\":[{\"key\":\"orderId\",\"value\":\"" +
         order_id + "\"}]}]}";
}

std::string pause_payload(const std::string& action_type,
                          const std::string& action_id) {
  return "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
         "\"actions\":[{\"actionId\":\"" +
         action_id + "\",\"actionType\":\"" + action_type +
         "\",\"blockingType\":\"NONE\"}]}";
}

std::string three_node_order_payload(const std::string& order_id,
                                     const int order_update_id) {
  return "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
         "\"orderId\":\"" +
         order_id + "\",\"orderUpdateId\":" +
         std::to_string(order_update_id) +
         ",\"nodes\":[{\"nodeId\":\"N-0\",\"sequenceId\":0,"
         "\"nodePosition\":{\"x\":0,\"y\":0,\"theta\":0}},"
         "{\"nodeId\":\"N-1\",\"sequenceId\":2,"
         "\"nodePosition\":{\"x\":1,\"y\":0,\"theta\":0}},"
         "{\"nodeId\":\"N-2\",\"sequenceId\":4,"
         "\"nodePosition\":{\"x\":2,\"y\":0,\"theta\":0}}]}";
}

}  // namespace

int main() {
  assert(!amr::parse_mock_vehicle_order_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"orderId\":\"missing_sequence\",\"orderUpdateId\":1,"
      "\"nodes\":[{\"nodeId\":\"N-0\"}]}"));

  amr::MockVehicleRuntime vehicle("demo", "sim-001");
  assert(vehicle.accept_order_json(
      order_payload("vda_order_a", 7, "N-START", "N-END")));

  const auto progress = vehicle.advance();
  assert(progress);
  assert(progress->last_node_id == "N-START");
  assert(progress->last_node_sequence_id == 0);
  assert(progress->paused.has_value());
  assert(!*progress->paused);
  assert(progress->instant_action_states.empty());
  const auto progress_json = amr::build_vda5050_state_json(*progress);
  assert(progress_json.find("\"lastNodeSequenceId\":0") !=
         std::string::npos);
  assert(progress_json.find("\"paused\":false") != std::string::npos);
  const auto parsed_progress = amr::parse_vda5050_state_json(progress_json);
  assert(parsed_progress);
  assert(parsed_progress->last_node_sequence_id == 0);
  assert(parsed_progress->paused.has_value());
  assert(!*parsed_progress->paused);

  amr::VdaState paused_state = *progress;
  paused_state.paused = true;
  const auto paused_state_json = amr::build_vda5050_state_json(paused_state);
  assert(paused_state_json.find("\"paused\":true") != std::string::npos);
  const auto parsed_paused_state =
      amr::parse_vda5050_state_json(paused_state_json);
  assert(parsed_paused_state && parsed_paused_state->paused.has_value());
  assert(*parsed_paused_state->paused);

  amr::VdaState state_without_paused = *progress;
  state_without_paused.paused.reset();
  const auto state_without_paused_json =
      amr::build_vda5050_state_json(state_without_paused);
  assert(state_without_paused_json.find("\"paused\"") == std::string::npos);
  const auto parsed_state_without_paused =
      amr::parse_vda5050_state_json(state_without_paused_json);
  assert(parsed_state_without_paused);
  assert(!parsed_state_without_paused->paused.has_value());

  const std::string state_prefix =
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_order_a\",\"orderUpdateId\":7,"
      "\"lastNodeId\":\"N-START\",\"lastNodeSequenceId\":0,";
  assert(!amr::parse_vda5050_state_json(
      state_prefix + "\"paused\":\"false\"}"));
  assert(!amr::parse_vda5050_state_json(
      state_prefix + "\"paused\":0}"));
  assert(!amr::parse_vda5050_state_json(
      state_prefix + "\"paused\":null}"));
  assert(!amr::parse_vda5050_state_json(
      state_prefix + "\"paused\" true}"));
  assert(!amr::parse_vda5050_state_json(
      state_prefix + "\"paused\":false,\"paused\":true}"));
  const auto nested_paused = amr::parse_vda5050_state_json(
      state_prefix + "\"diagnostic\":{\"paused\":true}}");
  assert(nested_paused);
  assert(!nested_paused->paused.has_value());
  const auto paused_text_value = amr::parse_vda5050_state_json(
      state_prefix + "\"diagnostic\":\"paused\"}");
  assert(paused_text_value);
  assert(!paused_text_value->paused.has_value());
  const auto paused_with_same_text_value = amr::parse_vda5050_state_json(
      state_prefix + "\"diagnostic\":\"paused\",\"paused\":false}");
  assert(paused_with_same_text_value);
  assert(paused_with_same_text_value->paused.has_value());
  assert(!*paused_with_same_text_value->paused);
  assert(!amr::parse_vda5050_state_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_order_a\",\"orderUpdateId\":7,"
      "\"lastNodeId\":\"N-START\"}"));
  assert(!amr::parse_vda5050_state_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_order_a\",\"orderUpdateId\":7,"
      "\"lastNodeId\":\"N-START\",\"lastNodeSequenceId\":-1}"));
  assert(!amr::parse_vda5050_state_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"orderId\":\"vda_order_a\",\"orderUpdateId\":7,"
      "\"lastNodeId\":\"N-START\",\"lastNodeSequenceId\":0,"
      "\"lastNodeSequenceId\":2}"));

  const auto cancel = cancel_payload("cancel-action-stable");
  const auto parsed = amr::parse_mock_vehicle_instant_actions_json(cancel);
  assert(parsed);
  assert(parsed->action_id == "cancel-action-stable");
  assert(parsed->action_type == "cancelOrder");
  assert(parsed->target_order_id == "vda_order_a");
  assert(amr::parse_mock_vehicle_instant_actions_json(
      "  \n" + cancel + "\n  "));
  assert(vehicle.accept_instant_actions_json(cancel));

  const auto acknowledged = vehicle.advance();
  assert(acknowledged);
  assert(acknowledged->order_id == "vda_order_a");
  assert(acknowledged->order_update_id == 7);
  assert(acknowledged->last_node_id == "N-START");
  assert(acknowledged->last_node_sequence_id == 0);
  assert(acknowledged->paused.has_value());
  assert(!*acknowledged->paused);
  assert(acknowledged->instant_action_states.size() == 1);
  assert(acknowledged->instant_action_states.front().action_id ==
         "cancel-action-stable");
  assert(acknowledged->instant_action_states.front().action_type ==
         "cancelOrder");
  assert(acknowledged->instant_action_states.front().action_status ==
         "FINISHED");
  assert(vehicle.is_canceled());

  // At-least-once delivery replays the same ACK without route advancement.
  assert(vehicle.accept_instant_actions_json(cancel));
  const auto replayed_ack = vehicle.advance();
  assert(replayed_ack);
  assert(replayed_ack->last_node_id == "N-START");
  assert(replayed_ack->last_node_sequence_id == 0);
  assert(replayed_ack->paused.has_value());
  assert(!*replayed_ack->paused);
  assert(replayed_ack->instant_action_states.size() == 1);
  assert(replayed_ack->instant_action_states.front().action_id ==
         "cancel-action-stable");

  // A cancel may arrive between RMF fragments, after the mock has locally
  // completed the retained VDA update. It must still emit the ACK.
  amr::MockVehicleRuntime boundary_vehicle("demo", "sim-001");
  assert(boundary_vehicle.accept_order_json(
      order_payload("vda_boundary", 3, "N-B0", "N-B1")));
  assert(boundary_vehicle.advance());
  assert(boundary_vehicle.advance());
  assert(boundary_vehicle.is_completed());
  assert(boundary_vehicle.accept_instant_actions_json(
      cancel_payload("cancel-at-boundary", "vda_boundary")));
  const auto boundary_ack = boundary_vehicle.advance();
  assert(boundary_ack);
  assert(boundary_ack->order_update_id == 3);
  assert(boundary_ack->last_node_id == "N-B1");
  assert(boundary_ack->last_node_sequence_id == 2);
  assert(boundary_ack->paused.has_value());
  assert(!*boundary_ack->paused);
  assert(boundary_ack->instant_action_states.size() == 1);
  assert(boundary_ack->instant_action_states.front().action_id ==
         "cancel-at-boundary");

  // Once a later order is active, the old action identity is fenced and must
  // never cancel it.
  assert(vehicle.accept_order_json(
      order_payload("vda_order_b", 1, "N-NEW", "N-NEW-END")));
  assert(!vehicle.accept_instant_actions_json(cancel));
  const auto new_progress = vehicle.advance();
  assert(new_progress);
  assert(new_progress->order_id == "vda_order_b");
  assert(new_progress->last_node_id == "N-NEW");
  assert(new_progress->last_node_sequence_id == 0);
  assert(new_progress->paused.has_value());
  assert(!*new_progress->paused);
  assert(new_progress->instant_action_states.size() == 1);
  assert(new_progress->instant_action_states.front().action_id ==
         "cancel-action-stable");

  const auto new_cancel = cancel_payload("cancel-action-new", "vda_order_b");
  assert(vehicle.accept_instant_actions_json(new_cancel));
  assert(!vehicle.accept_instant_actions_json(
      cancel_payload("cancel-action-conflict", "vda_order_b")));
  assert(!vehicle.accept_instant_actions_json(
      cancel_payload("cancel-action-wrong-order", "vda_order_stale")));

  const auto parsed_start_pause =
      amr::parse_mock_vehicle_instant_actions_json(
          pause_payload("startPause", "pause-parser-start"));
  assert(parsed_start_pause);
  assert(parsed_start_pause->action_type == "startPause");
  assert(parsed_start_pause->target_order_id.empty());
  const auto parsed_stop_pause =
      amr::parse_mock_vehicle_instant_actions_json(
          pause_payload("stopPause", "pause-parser-stop"));
  assert(parsed_stop_pause);
  assert(parsed_stop_pause->action_type == "stopPause");
  assert(parsed_stop_pause->target_order_id.empty());

  // Pause is a vehicle fact, but every action identity remains fenced to the
  // order/update active when it was accepted. Multiple cycles resume at the
  // exact retained route node and never execute an action replay twice.
  amr::MockVehicleRuntime pause_vehicle("demo", "sim-001");
  assert(pause_vehicle.accept_order_json(
      three_node_order_payload("vda_pause", 11)));
  const auto before_pause = pause_vehicle.advance();
  assert(before_pause);
  assert(before_pause->last_node_sequence_id == 0);
  assert(before_pause->paused.has_value() && !*before_pause->paused);

  const auto start_pause_1 = pause_payload("startPause", "pause-start-1");
  assert(pause_vehicle.accept_instant_actions_json(start_pause_1));
  const auto start_ack_1 = pause_vehicle.advance();
  assert(start_ack_1);
  assert(start_ack_1->last_node_sequence_id == 0);
  assert(start_ack_1->paused.has_value() && *start_ack_1->paused);
  assert(start_ack_1->instant_action_states.size() == 1);
  assert(start_ack_1->instant_action_states.back().action_id ==
         "pause-start-1");
  assert(start_ack_1->instant_action_states.back().action_type ==
         "startPause");
  assert(start_ack_1->instant_action_states.back().action_status ==
         "FINISHED");
  assert(!pause_vehicle.advance());

  assert(pause_vehicle.accept_instant_actions_json(start_pause_1));
  const auto replayed_start_ack = pause_vehicle.advance();
  assert(replayed_start_ack);
  assert(replayed_start_ack->last_node_sequence_id == 0);
  assert(replayed_start_ack->paused.has_value() &&
         *replayed_start_ack->paused);
  assert(replayed_start_ack->instant_action_states.size() == 1);
  assert(!pause_vehicle.accept_instant_actions_json(
      pause_payload("stopPause", "pause-start-1")));

  const auto stop_pause_1 = pause_payload("stopPause", "pause-stop-1");
  assert(pause_vehicle.accept_instant_actions_json(stop_pause_1));
  const auto stop_ack_1 = pause_vehicle.advance();
  assert(stop_ack_1);
  assert(stop_ack_1->last_node_sequence_id == 0);
  assert(stop_ack_1->paused.has_value() && !*stop_ack_1->paused);
  assert(stop_ack_1->instant_action_states.size() == 2);
  assert(stop_ack_1->instant_action_states.back().action_type ==
         "stopPause");
  assert(stop_ack_1->instant_action_states.back().action_status ==
         "FINISHED");

  const auto after_resume_1 = pause_vehicle.advance();
  assert(after_resume_1);
  assert(after_resume_1->last_node_sequence_id == 2);
  assert(after_resume_1->paused.has_value() && !*after_resume_1->paused);

  assert(pause_vehicle.accept_instant_actions_json(
      pause_payload("startPause", "pause-start-2")));
  const auto start_ack_2 = pause_vehicle.advance();
  assert(start_ack_2);
  assert(start_ack_2->last_node_sequence_id == 2);
  assert(start_ack_2->paused.has_value() && *start_ack_2->paused);
  assert(start_ack_2->instant_action_states.size() == 3);
  assert(!pause_vehicle.advance());

  assert(pause_vehicle.accept_instant_actions_json(
      pause_payload("stopPause", "pause-stop-2")));
  const auto stop_ack_2 = pause_vehicle.advance();
  assert(stop_ack_2);
  assert(stop_ack_2->last_node_sequence_id == 2);
  assert(stop_ack_2->paused.has_value() && !*stop_ack_2->paused);
  assert(stop_ack_2->instant_action_states.size() == 4);

  const auto after_resume_2 = pause_vehicle.advance();
  assert(after_resume_2);
  assert(after_resume_2->last_node_sequence_id == 4);
  assert(after_resume_2->paused.has_value() && !*after_resume_2->paused);
  assert(pause_vehicle.is_completed());

  // cancelOrder remains valid while paused; its terminal ACK reports the
  // linked paused fact instead of fabricating an implicit resume.
  amr::MockVehicleRuntime paused_cancel_vehicle("demo", "sim-001");
  assert(paused_cancel_vehicle.accept_order_json(
      three_node_order_payload("vda_paused_cancel", 2)));
  assert(paused_cancel_vehicle.advance());
  assert(paused_cancel_vehicle.accept_instant_actions_json(
      pause_payload("startPause", "paused-before-cancel")));
  const auto paused_before_cancel = paused_cancel_vehicle.advance();
  assert(paused_before_cancel && paused_before_cancel->paused.has_value());
  assert(*paused_before_cancel->paused);
  assert(paused_cancel_vehicle.accept_instant_actions_json(
      cancel_payload("cancel-while-paused", "vda_paused_cancel")));
  const auto paused_cancel_ack = paused_cancel_vehicle.advance();
  assert(paused_cancel_ack);
  assert(paused_cancel_ack->last_node_sequence_id == 0);
  assert(paused_cancel_ack->paused.has_value() && *paused_cancel_ack->paused);
  assert(paused_cancel_ack->instant_action_states.size() == 2);
  assert(paused_cancel_ack->instant_action_states.back().action_type ==
         "cancelOrder");
  assert(paused_cancel_ack->instant_action_states.back().action_status ==
         "FINISHED");
  assert(paused_cancel_vehicle.is_canceled());

  // A safety cancel can overtake an unreported pause ACK. One state reports
  // both executed controls as FINISHED and fences all later pause/resume work.
  amr::MockVehicleRuntime superseded_pause_vehicle("demo", "sim-001");
  assert(superseded_pause_vehicle.accept_order_json(
      three_node_order_payload("vda_superseded_pause", 1)));
  assert(superseded_pause_vehicle.advance());
  assert(superseded_pause_vehicle.accept_instant_actions_json(
      pause_payload("startPause", "pause-overtaken-by-cancel")));
  assert(superseded_pause_vehicle.accept_instant_actions_json(
      cancel_payload("cancel-overtakes-pause", "vda_superseded_pause")));
  const auto superseding_cancel_ack = superseded_pause_vehicle.advance();
  assert(superseding_cancel_ack);
  assert(superseding_cancel_ack->last_node_sequence_id == 0);
  assert(superseding_cancel_ack->paused.has_value() &&
         *superseding_cancel_ack->paused);
  assert(superseding_cancel_ack->instant_action_states.size() == 2);
  assert(superseding_cancel_ack->instant_action_states.front().action_type ==
         "startPause");
  assert(superseding_cancel_ack->instant_action_states.back().action_type ==
         "cancelOrder");
  assert(superseded_pause_vehicle.is_canceled());
  assert(!superseded_pause_vehicle.accept_instant_actions_json(
      pause_payload("stopPause", "resume-after-cancel")));

  // nodeId may repeat in a VDA route. Pose lookup must use the sequence as
  // part of the node identity instead of snapping back to the first match.
  amr::Ros2GazeboMockVehicleAdapter loop_adapter(
      amr::Ros2GazeboMockVehicleConfig{});
  assert(loop_adapter.accept_order_json(
      order_payload("vda_loop", 1, "N-LOOP", "N-LOOP")));
  const auto loop_start = loop_adapter.tick();
  assert(loop_start);
  assert(loop_start->state.last_node_sequence_id == 0);
  assert(loop_start->pose.x == 0.0);
  const auto loop_end = loop_adapter.tick();
  assert(loop_end);
  assert(loop_end->state.last_node_sequence_id == 2);
  assert(loop_end->pose.x == 1.0);

  // Parsing is object-scoped: empty/multiple arrays and action fields outside
  // the sole actions object cannot be mistaken for a valid command.
  assert(!amr::parse_mock_vehicle_instant_actions_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"actions\":[]}"));
  assert(!amr::parse_mock_vehicle_instant_actions_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"actions\":[{\"actionId\":\"a\","
      "\"actionType\":\"cancelOrder\",\"blockingType\":\"NONE\"},"
      "{\"actionId\":\"b\",\"actionType\":\"cancelOrder\","
      "\"blockingType\":\"NONE\"}]}"));
  assert(!amr::parse_mock_vehicle_instant_actions_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"actionType\":\"cancelOrder\",\"actionId\":\"outside\","
      "\"actions\":[{\"actionId\":\"inside\","
      "\"actionType\":\"pauseOrder\",\"blockingType\":\"NONE\","
      "\"actionParameters\":[{\"key\":\"orderId\","
      "\"value\":\"vda_order_a\"}]}]}"));
  assert(!amr::parse_mock_vehicle_instant_actions_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"actions\":[{\"actionId\":\"hard\","
      "\"actionType\":\"cancelOrder\",\"blockingType\":\"HARD\","
      "\"actionParameters\":[{\"key\":\"orderId\","
      "\"value\":\"vda_order_a\"}]}]}"));
  assert(!amr::parse_mock_vehicle_instant_actions_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"actions\":[{\"actionId\":\"cancel-no-parameters\","
      "\"actionType\":\"cancelOrder\",\"blockingType\":\"NONE\"}]}"));
  assert(!amr::parse_mock_vehicle_instant_actions_json(
      "{\"manufacturer\":\"demo\",\"serialNumber\":\"sim-001\","
      "\"actions\":[{\"actionId\":\"parameterized-pause\","
      "\"actionType\":\"startPause\",\"blockingType\":\"NONE\","
      "\"actionParameters\":[]}]}"));
  assert(!amr::parse_mock_vehicle_instant_actions_json(
      pause_payload("pauseOrder", "unsupported-pause")));

  std::cout << "mock vehicle durable control tests passed\n";
  return 0;
}
