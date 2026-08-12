#include "amr/mock_vehicle_runtime.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "amr/json.hpp"

namespace amr {

namespace {

std::optional<std::size_t> find_key_value_start(const std::string& payload,
                                                const std::string& key,
                                                const std::size_t from = 0) {
  const auto key_token = quote(key);
  auto key_position = payload.find(key_token, from);
  while (key_position != std::string::npos) {
    auto colon_position = payload.find(':', key_position + key_token.size());
    if (colon_position == std::string::npos) {
      return std::nullopt;
    }
    for (auto index = colon_position + 1; index < payload.size(); ++index) {
      if (!std::isspace(static_cast<unsigned char>(payload[index]))) {
        return index;
      }
    }
    key_position = payload.find(key_token, key_position + key_token.size());
  }
  return std::nullopt;
}

std::optional<std::string> parse_json_string_at(const std::string& payload,
                                                std::size_t index) {
  if (index >= payload.size() || payload[index] != '"') {
    return std::nullopt;
  }

  std::ostringstream out;
  ++index;
  while (index < payload.size()) {
    const char ch = payload[index++];
    if (ch == '"') {
      return out.str();
    }
    if (ch != '\\') {
      out << ch;
      continue;
    }
    if (index >= payload.size()) {
      return std::nullopt;
    }

    const char escaped = payload[index++];
    switch (escaped) {
      case '"':
      case '\\':
      case '/':
        out << escaped;
        break;
      case 'b':
        out << '\b';
        break;
      case 'f':
        out << '\f';
        break;
      case 'n':
        out << '\n';
        break;
      case 'r':
        out << '\r';
        break;
      case 't':
        out << '\t';
        break;
      case 'u':
        if (index + 4 > payload.size()) {
          return std::nullopt;
        }
        out << "\\u" << payload.substr(index, 4);
        index += 4;
        break;
      default:
        return std::nullopt;
    }
  }

  return std::nullopt;
}

std::optional<std::string> parse_string_field(const std::string& payload,
                                              const std::string& key) {
  const auto start = find_key_value_start(payload, key);
  if (!start) {
    return std::nullopt;
  }
  return parse_json_string_at(payload, *start);
}

std::optional<std::size_t> find_unique_direct_field_start(
    const std::string& object, const std::string& key) {
  std::size_t root_start = 0;
  while (root_start < object.size() &&
         std::isspace(static_cast<unsigned char>(object[root_start]))) {
    ++root_start;
  }
  if (root_start >= object.size() || object[root_start] != '{') {
    return std::nullopt;
  }

  std::optional<std::size_t> result;
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (std::size_t index = 0; index < object.size(); ++index) {
    const char ch = object[index];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }
    if (ch == '{' || ch == '[') {
      ++depth;
      continue;
    }
    if (ch == '}' || ch == ']') {
      --depth;
      continue;
    }
    if (ch != '"') {
      continue;
    }

    const auto key_begin = index + 1;
    bool key_escaped = false;
    for (++index; index < object.size(); ++index) {
      if (key_escaped) {
        key_escaped = false;
      } else if (object[index] == '\\') {
        key_escaped = true;
      } else if (object[index] == '"') {
        break;
      }
    }
    if (index >= object.size() || depth != 1 || key_escaped ||
        object.substr(key_begin, index - key_begin) != key) {
      continue;
    }

    auto colon = index + 1;
    while (colon < object.size() &&
           std::isspace(static_cast<unsigned char>(object[colon]))) {
      ++colon;
    }
    if (colon >= object.size() || object[colon] != ':') {
      continue;
    }
    auto value = colon + 1;
    while (value < object.size() &&
           std::isspace(static_cast<unsigned char>(object[value]))) {
      ++value;
    }
    if (result) {
      return std::nullopt;
    }
    result = value;
  }
  return result;
}

std::size_t count_json_object_keys(const std::string& payload,
                                   const std::string& key) {
  std::size_t count = 0;
  bool in_string = false;
  bool escaped = false;
  for (std::size_t index = 0; index < payload.size(); ++index) {
    if (payload[index] != '"') {
      continue;
    }
    const auto begin = index + 1;
    in_string = true;
    escaped = false;
    for (++index; index < payload.size(); ++index) {
      if (escaped) {
        escaped = false;
      } else if (payload[index] == '\\') {
        escaped = true;
      } else if (payload[index] == '"') {
        in_string = false;
        break;
      }
    }
    if (in_string || escaped ||
        payload.substr(begin, index - begin) != key) {
      continue;
    }
    auto colon = index + 1;
    while (colon < payload.size() &&
           std::isspace(static_cast<unsigned char>(payload[colon]))) {
      ++colon;
    }
    if (colon < payload.size() && payload[colon] == ':') {
      ++count;
    }
  }
  return count;
}

std::optional<std::size_t> matching_container_end(
    const std::string& payload, const std::size_t start, const char open,
    const char close) {
  if (start >= payload.size() || payload[start] != open) {
    return std::nullopt;
  }
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (auto index = start; index < payload.size(); ++index) {
    const char ch = payload[index];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }
    if (ch == '"') {
      in_string = true;
    } else if (ch == open) {
      ++depth;
    } else if (ch == close) {
      --depth;
      if (depth == 0) {
        return index;
      }
    }
  }
  return std::nullopt;
}

std::optional<std::string> parse_unique_direct_string_field(
    const std::string& object, const std::string& key) {
  const auto start = find_unique_direct_field_start(object, key);
  return start ? parse_json_string_at(object, *start) : std::nullopt;
}

std::optional<int> parse_int_field(const std::string& payload,
                                   const std::string& key) {
  const auto start = find_key_value_start(payload, key);
  if (!start) {
    return std::nullopt;
  }

  std::size_t end = *start;
  if (end < payload.size() && payload[end] == '-') {
    ++end;
  }
  while (end < payload.size() &&
         std::isdigit(static_cast<unsigned char>(payload[end]))) {
    ++end;
  }
  if (end == *start || (payload[*start] == '-' && end == *start + 1)) {
    return std::nullopt;
  }

  return std::stoi(payload.substr(*start, end - *start));
}

std::optional<int> parse_unique_direct_int_field(
    const std::string& object, const std::string& key) {
  const auto start = find_unique_direct_field_start(object, key);
  if (!start) {
    return std::nullopt;
  }
  if (object[*start] == '-') {
    return std::nullopt;
  }

  std::size_t digits_start = *start;
  std::size_t end = digits_start;
  while (end < object.size() &&
         std::isdigit(static_cast<unsigned char>(object[end]))) {
    ++end;
  }
  if (end == digits_start ||
      (object[digits_start] == '0' && end > digits_start + 1)) {
    return std::nullopt;
  }
  auto delimiter = end;
  while (delimiter < object.size() &&
         std::isspace(static_cast<unsigned char>(object[delimiter]))) {
    ++delimiter;
  }
  if (delimiter < object.size() && object[delimiter] != ',' &&
      object[delimiter] != '}' && object[delimiter] != ']') {
    return std::nullopt;
  }

  try {
    return std::stoi(object.substr(*start, end - *start));
  } catch (const std::invalid_argument&) {
    return std::nullopt;
  } catch (const std::out_of_range&) {
    return std::nullopt;
  }
}

std::optional<double> parse_double_field(const std::string& payload,
                                         const std::string& key,
                                         const std::size_t from = 0) {
  const auto start = find_key_value_start(payload, key, from);
  if (!start) {
    return std::nullopt;
  }

  std::size_t end = *start;
  while (end < payload.size()) {
    const char ch = payload[end];
    if (!std::isdigit(static_cast<unsigned char>(ch)) && ch != '-' &&
        ch != '+' && ch != '.' && ch != 'e' && ch != 'E') {
      break;
    }
    ++end;
  }
  if (end == *start) {
    return std::nullopt;
  }

  try {
    return std::stod(payload.substr(*start, end - *start));
  } catch (const std::invalid_argument&) {
    return std::nullopt;
  } catch (const std::out_of_range&) {
    return std::nullopt;
  }
}

std::optional<std::vector<MockVehicleNode>> parse_nodes(
    const std::string& payload) {
  std::vector<MockVehicleNode> nodes;
  const auto nodes_start = find_unique_direct_field_start(payload, "nodes");
  if (!nodes_start || *nodes_start >= payload.size() ||
      payload[*nodes_start] != '[') {
    return std::nullopt;
  }

  std::size_t index = *nodes_start + 1;
  bool first = true;
  while (true) {
    while (index < payload.size() &&
           std::isspace(static_cast<unsigned char>(payload[index]))) {
      ++index;
    }
    if (index >= payload.size()) {
      return std::nullopt;
    }
    if (payload[index] == ']') {
      return nodes;
    }
    if (!first) {
      if (payload[index] != ',') {
        return std::nullopt;
      }
      ++index;
      while (index < payload.size() &&
             std::isspace(static_cast<unsigned char>(payload[index]))) {
        ++index;
      }
    }
    if (index >= payload.size() || payload[index] != '{') {
      return std::nullopt;
    }
    const auto object_end =
        matching_container_end(payload, index, '{', '}');
    if (!object_end) {
      return std::nullopt;
    }
    const auto node_object =
        payload.substr(index, *object_end - index + 1);
    const auto node_id =
        parse_unique_direct_string_field(node_object, "nodeId");
    const auto sequence_id =
        parse_unique_direct_int_field(node_object, "sequenceId");
    if (!node_id || node_id->empty() || !sequence_id || *sequence_id < 0) {
      return std::nullopt;
    }

    MockVehicleNode node;
    node.node_id = *node_id;
    node.sequence_id = *sequence_id;
    node.x = parse_double_field(node_object, "x").value_or(0.0);
    node.y = parse_double_field(node_object, "y").value_or(0.0);
    node.theta =
        parse_double_field(node_object, "theta").value_or(0.0);
    nodes.push_back(node);
    index = *object_end + 1;
    first = false;
  }
}

bool equivalent_order_semantics(const MockVehicleOrder& left,
                                const MockVehicleOrder& right) {
  if (left.manufacturer != right.manufacturer ||
      left.serial_number != right.serial_number ||
      left.order_id != right.order_id ||
      left.order_update_id != right.order_update_id ||
      left.nodes.size() != right.nodes.size()) {
    return false;
  }

  for (std::size_t index = 0; index < left.nodes.size(); ++index) {
    const auto& left_node = left.nodes[index];
    const auto& right_node = right.nodes[index];
    if (left_node.node_id != right_node.node_id ||
        left_node.sequence_id != right_node.sequence_id ||
        left_node.x != right_node.x || left_node.y != right_node.y ||
        left_node.theta != right_node.theta) {
      return false;
    }
  }
  return true;
}

std::string normalize_json_payload(const std::string& payload) {
  std::string normalized;
  normalized.reserve(payload.size());
  bool in_string = false;
  bool escaped = false;
  for (const char ch : payload) {
    if (in_string) {
      normalized.push_back(ch);
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }

    if (ch == '"') {
      in_string = true;
      normalized.push_back(ch);
    } else if (!std::isspace(static_cast<unsigned char>(ch))) {
      normalized.push_back(ch);
    }
  }
  return normalized;
}

}  // namespace

std::optional<MockVehicleOrder> parse_mock_vehicle_order_json(
    const std::string& payload) {
  const auto manufacturer = parse_string_field(payload, "manufacturer");
  const auto serial_number = parse_string_field(payload, "serialNumber");
  const auto order_id = parse_string_field(payload, "orderId");
  const auto order_update_id = parse_int_field(payload, "orderUpdateId");
  const auto nodes = parse_nodes(payload);
  if (!manufacturer || !serial_number || !order_id || !order_update_id ||
      !nodes || nodes->empty()) {
    return std::nullopt;
  }

  MockVehicleOrder order;
  order.manufacturer = *manufacturer;
  order.serial_number = *serial_number;
  order.order_id = *order_id;
  order.order_update_id = *order_update_id;
  order.nodes = *nodes;
  for (const auto& node : order.nodes) {
    order.node_ids.push_back(node.node_id);
  }
  return order;
}

std::optional<MockVehicleInstantAction>
parse_mock_vehicle_instant_actions_json(const std::string& payload) {
  const auto manufacturer =
      parse_unique_direct_string_field(payload, "manufacturer");
  const auto serial_number =
      parse_unique_direct_string_field(payload, "serialNumber");
  const auto actions = find_unique_direct_field_start(payload, "actions");
  if (!manufacturer || !serial_number || !actions ||
      *actions >= payload.size() || payload[*actions] != '[' ||
      count_json_object_keys(payload, "actionType") != 1 ||
      count_json_object_keys(payload, "actionId") != 1 ||
      count_json_object_keys(payload, "blockingType") != 1) {
    return std::nullopt;
  }

  auto object_start = *actions + 1;
  while (object_start < payload.size() &&
         std::isspace(static_cast<unsigned char>(payload[object_start]))) {
    ++object_start;
  }
  if (object_start >= payload.size() || payload[object_start] != '{') {
    return std::nullopt;
  }
  const auto object_end =
      matching_container_end(payload, object_start, '{', '}');
  if (!object_end) {
    return std::nullopt;
  }
  auto array_end = *object_end + 1;
  while (array_end < payload.size() &&
         std::isspace(static_cast<unsigned char>(payload[array_end]))) {
    ++array_end;
  }
  // Only one action object is accepted. This also rejects an empty array,
  // trailing comma, or a second/conflicting action object.
  if (array_end >= payload.size() || payload[array_end] != ']') {
    return std::nullopt;
  }

  const auto action_object =
      payload.substr(object_start, *object_end - object_start + 1);
  const auto action_type =
      parse_unique_direct_string_field(action_object, "actionType");
  const auto action_id =
      parse_unique_direct_string_field(action_object, "actionId");
  const auto blocking_type =
      parse_unique_direct_string_field(action_object, "blockingType");
  if (!action_type || !action_id || action_id->empty() ||
      !blocking_type || *blocking_type != "NONE") {
    return std::nullopt;
  }

  if (*action_type == "startPause" || *action_type == "stopPause") {
    // VDA5050 defines both pause actions without parameters. In particular,
    // they must not inherit cancelOrder's target orderId parameter.
    if (count_json_object_keys(payload, "actionParameters") != 0U) {
      return std::nullopt;
    }
    return MockVehicleInstantAction{
        *manufacturer,
        *serial_number,
        *action_type,
        *action_id,
        "",
    };
  }

  if (*action_type != "cancelOrder" ||
      count_json_object_keys(payload, "actionParameters") != 1U) {
    return std::nullopt;
  }

  const auto parameters =
      find_unique_direct_field_start(action_object, "actionParameters");
  if (!parameters || *parameters >= action_object.size() ||
      action_object[*parameters] != '[') {
    return std::nullopt;
  }

  auto parameter_start = *parameters + 1;
  while (parameter_start < action_object.size() &&
         std::isspace(
             static_cast<unsigned char>(action_object[parameter_start]))) {
    ++parameter_start;
  }
  if (parameter_start >= action_object.size() ||
      action_object[parameter_start] != '{') {
    return std::nullopt;
  }
  const auto parameter_end =
      matching_container_end(action_object, parameter_start, '{', '}');
  if (!parameter_end) {
    return std::nullopt;
  }
  auto parameters_end = *parameter_end + 1;
  while (parameters_end < action_object.size() &&
         std::isspace(
             static_cast<unsigned char>(action_object[parameters_end]))) {
    ++parameters_end;
  }
  if (parameters_end >= action_object.size() ||
      action_object[parameters_end] != ']') {
    return std::nullopt;
  }
  const auto parameter_object = action_object.substr(
      parameter_start, *parameter_end - parameter_start + 1);
  const auto parameter_key =
      parse_unique_direct_string_field(parameter_object, "key");
  const auto target_order_id =
      parse_unique_direct_string_field(parameter_object, "value");
  if (!parameter_key || *parameter_key != "orderId" ||
      !target_order_id || target_order_id->empty()) {
    return std::nullopt;
  }
  return MockVehicleInstantAction{
      *manufacturer,
      *serial_number,
      *action_type,
      *action_id,
      *target_order_id,
  };
}

MockVehicleRuntime::MockVehicleRuntime(std::string manufacturer,
                                       std::string serial_number)
    : manufacturer_(std::move(manufacturer)),
      serial_number_(std::move(serial_number)) {}

bool MockVehicleRuntime::accept_order_json(const std::string& payload) {
  const auto parsed = parse_mock_vehicle_order_json(payload);
  if (!parsed || parsed->manufacturer != manufacturer_ ||
      parsed->serial_number != serial_number_) {
    return false;
  }

  if (active_order_ && parsed->order_id == active_order_->order_id) {
    if (parsed->order_update_id < active_order_->order_update_id) {
      return false;
    }
    if (parsed->order_update_id == active_order_->order_update_id) {
      return equivalent_order_semantics(*active_order_, *parsed) &&
             active_order_payload_ == normalize_json_payload(payload);
    }
  }

  // Do not replace the order identity while a control acknowledgement still
  // belongs to it. Exact ORDER redelivery returned above remains harmless.
  if (pending_ack_index_) {
    return false;
  }

  active_order_ = *parsed;
  active_order_payload_ = normalize_json_payload(payload);
  next_node_index_ = 0;
  last_node_id_ = active_order_->node_ids.front();
  last_node_sequence_id_ = active_order_->nodes.front().sequence_id;
  canceled_ = false;
  completed_ = false;
  return true;
}

bool MockVehicleRuntime::accept_instant_actions_json(
    const std::string& payload) {
  const auto parsed = parse_mock_vehicle_instant_actions_json(payload);
  if (!parsed || parsed->manufacturer != manufacturer_ ||
      parsed->serial_number != serial_number_ || !active_order_) {
    return false;
  }

  const bool cancel = parsed->action_type == "cancelOrder";
  const bool start_pause = parsed->action_type == "startPause";
  const bool stop_pause = parsed->action_type == "stopPause";
  if ((!cancel && !start_pause && !stop_pause) ||
      (cancel && parsed->target_order_id != active_order_->order_id) ||
      (!cancel && !parsed->target_order_id.empty()) ||
      (canceled_ && !cancel)) {
    return false;
  }

  const auto existing = std::find_if(
      instant_action_history_.begin(), instant_action_history_.end(),
      [&](const AcceptedInstantAction& accepted) {
        return accepted.action.action_id == parsed->action_id;
      });
  if (existing != instant_action_history_.end()) {
    const bool exact_replay =
        existing->action.manufacturer == parsed->manufacturer &&
        existing->action.serial_number == parsed->serial_number &&
        existing->action.action_type == parsed->action_type &&
        existing->action.target_order_id == parsed->target_order_id &&
        existing->order_id == active_order_->order_id &&
        existing->order_update_id == active_order_->order_update_id;
    if (!exact_replay) {
      return false;
    }
    const auto replay_index = static_cast<std::size_t>(
        std::distance(instant_action_history_.begin(), existing));
    if (pending_ack_index_ && *pending_ack_index_ != replay_index) {
      return false;
    }
    pending_ack_index_ = replay_index;
    return true;
  }

  // cancelOrder is the safety-priority exception: it may supersede an
  // unreported pause/resume acknowledgement. The next state contains both
  // terminal action states and the cancel ACK, so no executed action vanishes
  // from the wire. Other controls remain serialized until their ACK is sent.
  if (pending_ack_index_ && !cancel) {
    return false;
  }

  if (cancel) {
    // Preserve the stable cancel identity rule: a second cancel action for the
    // same order/update conflicts even if it has another actionId.
    const auto conflicting_cancel = std::find_if(
        instant_action_history_.begin(), instant_action_history_.end(),
        [&](const AcceptedInstantAction& accepted) {
          return accepted.action.action_type == "cancelOrder" &&
                 accepted.order_id == active_order_->order_id &&
                 accepted.order_update_id == active_order_->order_update_id;
        });
    if (conflicting_cancel != instant_action_history_.end()) {
      return false;
    }
  }

  instant_action_history_.push_back(AcceptedInstantAction{
      *parsed, active_order_->order_id, active_order_->order_update_id});
  pending_ack_index_ = instant_action_history_.size() - 1U;
  if (cancel) {
    canceled_ = true;
  } else if (start_pause) {
    paused_ = true;
  } else {
    paused_ = false;
  }
  return true;
}

VdaState MockVehicleRuntime::current_state() const {
  VdaState state;
  state.manufacturer = active_order_->manufacturer;
  state.serial_number = active_order_->serial_number;
  state.order_id = active_order_->order_id;
  state.order_update_id = active_order_->order_update_id;
  state.last_node_id = last_node_id_.empty()
                           ? active_order_->node_ids.front()
                           : last_node_id_;
  state.last_node_sequence_id =
      last_node_id_.empty() ? active_order_->nodes.front().sequence_id
                            : last_node_sequence_id_;
  state.paused = paused_;
  for (const auto& accepted : instant_action_history_) {
    state.instant_action_states.push_back(VdaActionState{
        accepted.action.action_id, accepted.action.action_type, "FINISHED"});
  }
  return state;
}

std::optional<VdaState> MockVehicleRuntime::advance() {
  if (!active_order_) {
    return std::nullopt;
  }

  if (pending_ack_index_) {
    const auto acknowledged =
        instant_action_history_.at(*pending_ack_index_).action.action_type;
    pending_ack_index_.reset();
    auto state = current_state();
    if (acknowledged == "cancelOrder") {
      completed_ = true;
    }
    return state;
  }

  if (completed_ || canceled_ || paused_) {
    return std::nullopt;
  }
  if (next_node_index_ >= active_order_->node_ids.size()) {
    completed_ = true;
    return std::nullopt;
  }

  auto state = current_state();
  const auto& current_node = active_order_->nodes[next_node_index_];
  state.last_node_id = current_node.node_id;
  state.last_node_sequence_id = current_node.sequence_id;
  last_node_id_ = state.last_node_id;
  last_node_sequence_id_ = state.last_node_sequence_id;

  if (next_node_index_ + 1 >= active_order_->node_ids.size()) {
    completed_ = true;
  } else {
    ++next_node_index_;
  }

  return state;
}

bool MockVehicleRuntime::has_active_order() const {
  return active_order_.has_value() && !completed_;
}

bool MockVehicleRuntime::is_completed() const {
  return active_order_.has_value() && completed_;
}

bool MockVehicleRuntime::is_canceled() const {
  return active_order_.has_value() && canceled_ && completed_;
}

const std::optional<MockVehicleOrder>& MockVehicleRuntime::active_order() const {
  return active_order_;
}

}  // namespace amr
