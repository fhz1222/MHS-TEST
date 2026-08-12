#include "amr/vda5050.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <set>
#include <sstream>
#include <vector>

#include "amr/json.hpp"

namespace amr {

namespace {

std::string action_to_json(const Action& action) {
  std::ostringstream out;
  out << "{"
      << "\"actionType\":" << quote(action.action_type) << ","
      << "\"actionId\":" << quote(action.action_id) << ","
      << "\"blockingType\":" << quote(action.blocking_type)
      << "}";
  return out.str();
}

std::optional<std::size_t> find_key_value_start(const std::string& payload,
                                                const std::string& key) {
  const auto key_token = quote(key);
  auto key_position = payload.find(key_token);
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

bool is_object_key_position(const std::string& payload,
                            const std::size_t quote_index) {
  auto index = quote_index;
  while (index > 0U &&
         std::isspace(static_cast<unsigned char>(payload[index - 1U]))) {
    --index;
  }
  return index > 0U &&
         (payload[index - 1U] == '{' || payload[index - 1U] == ',');
}

std::optional<std::size_t> find_top_level_key_value_start(
    const std::string& payload, const std::string& key) {
  const auto key_token = quote(key);
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (std::size_t index = 0; index < payload.size(); ++index) {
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
      if (depth == 1 && is_object_key_position(payload, index) &&
          payload.compare(index, key_token.size(), key_token) == 0) {
        auto colon = index + key_token.size();
        while (colon < payload.size() &&
               std::isspace(static_cast<unsigned char>(payload[colon]))) {
          ++colon;
        }
        if (colon >= payload.size() || payload[colon] != ':') {
          return std::nullopt;
        }
        ++colon;
        while (colon < payload.size() &&
               std::isspace(static_cast<unsigned char>(payload[colon]))) {
          ++colon;
        }
        return colon < payload.size()
                   ? std::optional<std::size_t>{colon}
                   : std::nullopt;
      }
      in_string = true;
    } else if (ch == '{' || ch == '[') {
      ++depth;
    } else if (ch == '}' || ch == ']') {
      --depth;
      if (depth < 0) {
        return std::nullopt;
      }
    }
  }
  return std::nullopt;
}

std::optional<std::size_t> find_unique_top_level_key_value_start(
    const std::string& payload, const std::string& key) {
  const auto key_token = quote(key);
  std::optional<std::size_t> result;
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (std::size_t index = 0; index < payload.size(); ++index) {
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
      if (depth == 1 && is_object_key_position(payload, index) &&
          payload.compare(index, key_token.size(), key_token) == 0) {
        auto colon = index + key_token.size();
        while (colon < payload.size() &&
               std::isspace(static_cast<unsigned char>(payload[colon]))) {
          ++colon;
        }
        if (colon >= payload.size() || payload[colon] != ':') {
          return std::nullopt;
        }
        ++colon;
        while (colon < payload.size() &&
               std::isspace(static_cast<unsigned char>(payload[colon]))) {
          ++colon;
        }
        if (colon >= payload.size() || result) {
          return std::nullopt;
        }
        result = colon;
      }
      in_string = true;
    } else if (ch == '{' || ch == '[') {
      ++depth;
    } else if (ch == '}' || ch == ']') {
      --depth;
      if (depth < 0) {
        return std::nullopt;
      }
    }
  }
  return depth == 0 && !in_string ? result : std::nullopt;
}

std::size_t count_top_level_keys(const std::string& payload,
                                 const std::string& key) {
  const auto key_token = quote(key);
  std::size_t count = 0;
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (std::size_t index = 0; index < payload.size(); ++index) {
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
      if (depth == 1 && is_object_key_position(payload, index) &&
          payload.compare(index, key_token.size(), key_token) == 0) {
        ++count;
      }
      in_string = true;
    } else if (ch == '{' || ch == '[') {
      ++depth;
    } else if (ch == '}' || ch == ']') {
      --depth;
    }
  }
  return count;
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

std::optional<std::string> parse_top_level_string_field(
    const std::string& payload, const std::string& key) {
  const auto start = find_top_level_key_value_start(payload, key);
  return start ? parse_json_string_at(payload, *start) : std::nullopt;
}

std::optional<int> parse_top_level_int_field(
    const std::string& payload, const std::string& key) {
  const auto start = find_unique_top_level_key_value_start(payload, key);
  if (!start) {
    return std::nullopt;
  }
  if (payload[*start] == '-') {
    return std::nullopt;
  }

  std::size_t digits_start = *start;
  std::size_t end = digits_start;
  while (end < payload.size() &&
         std::isdigit(static_cast<unsigned char>(payload[end]))) {
    ++end;
  }
  if (end == digits_start ||
      (payload[digits_start] == '0' && end > digits_start + 1)) {
    return std::nullopt;
  }
  auto delimiter = end;
  while (delimiter < payload.size() &&
         std::isspace(static_cast<unsigned char>(payload[delimiter]))) {
    ++delimiter;
  }
  if (delimiter < payload.size() && payload[delimiter] != ',' &&
      payload[delimiter] != '}' && payload[delimiter] != ']') {
    return std::nullopt;
  }

  try {
    return std::stoi(payload.substr(*start, end - *start));
  } catch (const std::invalid_argument&) {
    return std::nullopt;
  } catch (const std::out_of_range&) {
    return std::nullopt;
  }
}

struct OptionalTopLevelBoolean {
  bool valid{true};
  std::optional<bool> value;
};

OptionalTopLevelBoolean parse_optional_top_level_boolean(
    const std::string& payload, const std::string& key) {
  // Absence is distinct from false because startPause/stopPause terminal
  // acknowledgements require the linked VDA5050 paused fact to be present.
  const auto key_count = count_top_level_keys(payload, key);
  if (key_count == 0U) {
    return {};
  }
  if (key_count != 1U) {
    return {false, std::nullopt};
  }

  const auto start = find_unique_top_level_key_value_start(payload, key);
  if (!start) {
    return {false, std::nullopt};
  }

  bool value = false;
  std::size_t end = *start;
  if (payload.compare(*start, 4U, "true") == 0) {
    value = true;
    end += 4U;
  } else if (payload.compare(*start, 5U, "false") == 0) {
    end += 5U;
  } else {
    return {false, std::nullopt};
  }

  while (end < payload.size() &&
         std::isspace(static_cast<unsigned char>(payload[end]))) {
    ++end;
  }
  if (end < payload.size() && payload[end] != ',' && payload[end] != '}') {
    return {false, std::nullopt};
  }
  return {true, value};
}

std::optional<std::string> parse_string_field(const std::string& payload,
                                              const std::string& key) {
  const auto start = find_key_value_start(payload, key);
  if (!start) {
    return std::nullopt;
  }
  return parse_json_string_at(payload, *start);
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

std::optional<bool> has_non_empty_array_field(const std::string& payload,
                                              const std::string& key) {
  const auto start = find_key_value_start(payload, key);
  if (!start || *start >= payload.size() || payload[*start] != '[') {
    return std::nullopt;
  }

  std::size_t index = *start + 1;
  while (index < payload.size()) {
    if (std::isspace(static_cast<unsigned char>(payload[index]))) {
      ++index;
      continue;
    }
    return payload[index] != ']';
  }

  return std::nullopt;
}

std::vector<std::string> parse_string_fields(const std::string& payload,
                                             const std::string& key) {
  std::vector<std::string> values;
  const auto key_token = quote(key);
  auto key_position = payload.find(key_token);
  while (key_position != std::string::npos) {
    auto colon_position = payload.find(':', key_position + key_token.size());
    if (colon_position == std::string::npos) {
      break;
    }
    std::size_t value_position = colon_position + 1;
    while (value_position < payload.size() &&
           std::isspace(static_cast<unsigned char>(payload[value_position]))) {
      ++value_position;
    }
    if (const auto value = parse_json_string_at(payload, value_position)) {
      values.push_back(*value);
    }
    key_position = payload.find(key_token, key_position + key_token.size());
  }
  return values;
}

std::optional<std::vector<std::string>> parse_object_array_field(
    const std::string& payload, const std::string& key) {
  const auto start = find_top_level_key_value_start(payload, key);
  if (!start || *start >= payload.size() || payload[*start] != '[') {
    return std::nullopt;
  }

  std::vector<std::string> objects;
  std::size_t index = *start + 1;
  while (index < payload.size()) {
    while (index < payload.size() &&
           std::isspace(static_cast<unsigned char>(payload[index]))) {
      ++index;
    }
    if (index < payload.size() && payload[index] == ']') {
      return objects;
    }
    if (index >= payload.size() || payload[index] != '{') {
      return std::nullopt;
    }

    const auto object_start = index;
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (; index < payload.size(); ++index) {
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
      } else if (ch == '{') {
        ++depth;
      } else if (ch == '}') {
        --depth;
        if (depth == 0) {
          ++index;
          objects.push_back(payload.substr(object_start,
                                           index - object_start));
          break;
        }
      }
    }
    if (depth != 0 || in_string) {
      return std::nullopt;
    }
    while (index < payload.size() &&
           std::isspace(static_cast<unsigned char>(payload[index]))) {
      ++index;
    }
    if (index < payload.size() && payload[index] == ',') {
      ++index;
      auto next = index;
      while (next < payload.size() &&
             std::isspace(static_cast<unsigned char>(payload[next]))) {
        ++next;
      }
      if (next >= payload.size() || payload[next] == ']') {
        return std::nullopt;
      }
      continue;
    }
    if (index < payload.size() && payload[index] == ']') {
      return objects;
    }
    return std::nullopt;
  }
  return std::nullopt;
}

bool is_known_action_status(const std::string& status) {
  static const std::set<std::string> statuses{
      "WAITING", "INITIALIZING", "RUNNING", "PAUSED", "FINISHED",
      "FAILED", "RETRIABLE"};
  return statuses.find(status) != statuses.end();
}

std::optional<std::vector<VdaActionState>> parse_instant_action_states(
    const std::string& payload) {
  if (!find_top_level_key_value_start(payload, "instantActionStates")) {
    return std::vector<VdaActionState>{};
  }
  const auto objects = parse_object_array_field(payload,
                                                "instantActionStates");
  if (!objects) {
    return std::nullopt;
  }
  std::vector<VdaActionState> states;
  for (const auto& object : *objects) {
    const auto action_id =
        parse_top_level_string_field(object, "actionId");
    const auto action_type =
        parse_top_level_string_field(object, "actionType");
    const auto action_status =
        parse_top_level_string_field(object, "actionStatus");
    if (!action_id || action_id->empty() ||
        (action_type && action_type->empty()) || !action_status ||
        !is_known_action_status(*action_status)) {
      return std::nullopt;
    }
    const auto duplicate = std::find_if(
        states.begin(), states.end(), [&](const VdaActionState& state) {
          return state.action_id == *action_id;
        });
    if (duplicate != states.end()) {
      return std::nullopt;
    }
    states.push_back(VdaActionState{*action_id, action_type.value_or(""),
                                    *action_status});
  }
  return states;
}

}  // namespace

std::string vda_order_topic(const RouteSegment& segment,
                            const std::string& topic_prefix) {
  return topic_prefix + "/" + segment.manufacturer + "/" + segment.serial_number +
         "/order";
}

std::string build_vda5050_order_json(const RouteSegment& segment) {
  std::ostringstream out;
  out << "{"
      << "\"headerId\":" << segment.order_update_id << ","
      << "\"timestamp\":\"1970-01-01T00:00:00Z\","
      << "\"version\":\"3.0.0\","
      << "\"manufacturer\":" << quote(segment.manufacturer) << ","
      << "\"serialNumber\":" << quote(segment.serial_number) << ","
      << "\"orderId\":" << quote(segment.vda_order_id) << ","
      << "\"orderUpdateId\":" << segment.order_update_id << ","
      << "\"nodes\":[";

  for (std::size_t i = 0; i < segment.nodes.size(); ++i) {
    const auto& node = segment.nodes[i];
    if (i > 0) {
      out << ",";
    }
    out << "{"
        << "\"nodeId\":" << quote(node.node_id) << ","
        << "\"sequenceId\":" << node.sequence_id << ","
        << "\"released\":" << bool_json(node.released) << ","
        << "\"nodePosition\":{"
        << "\"x\":" << node.x << ","
        << "\"y\":" << node.y << ","
        << "\"theta\":" << node.theta << ","
        << "\"mapId\":" << quote(node.map_id)
        << "},"
        << "\"actions\":[";
    for (std::size_t j = 0; j < node.actions.size(); ++j) {
      if (j > 0) {
        out << ",";
      }
      out << action_to_json(node.actions[j]);
    }
    out << "]"
        << "}";
  }

  out << "],\"edges\":[";
  for (std::size_t i = 0; i < segment.edges.size(); ++i) {
    const auto& edge = segment.edges[i];
    if (i > 0) {
      out << ",";
    }
    out << "{"
        << "\"edgeId\":" << quote(edge.edge_id) << ","
        << "\"sequenceId\":" << edge.sequence_id << ","
        << "\"startNodeId\":" << quote(edge.start_node_id) << ","
        << "\"endNodeId\":" << quote(edge.end_node_id) << ","
        << "\"released\":" << bool_json(edge.released) << ","
        << "\"actions\":[],"
        << "\"maxSpeed\":" << edge.max_speed
        << "}";
  }

  out << "]}";
  return out.str();
}

VdaState build_mock_completed_state(const RouteSegment& segment) {
  VdaState state;
  state.manufacturer = segment.manufacturer;
  state.serial_number = segment.serial_number;
  state.order_id = segment.vda_order_id;
  state.order_update_id = segment.order_update_id;
  if (!segment.nodes.empty()) {
    state.last_node_id = segment.nodes.back().node_id;
    state.last_node_sequence_id = segment.nodes.back().sequence_id;
  }
  state.paused = false;
  return state;
}

std::string build_vda5050_state_json(const VdaState& state) {
  std::ostringstream out;
  out << "{"
      << "\"headerId\":" << state.order_update_id + 1 << ","
      << "\"timestamp\":\"1970-01-01T00:00:01Z\","
      << "\"version\":\"3.0.0\","
      << "\"manufacturer\":" << quote(state.manufacturer) << ","
      << "\"serialNumber\":" << quote(state.serial_number) << ","
      << "\"orderId\":" << quote(state.order_id) << ","
      << "\"orderUpdateId\":" << state.order_update_id << ","
      << "\"lastNodeId\":" << quote(state.last_node_id) << ","
      << "\"lastNodeSequenceId\":" << state.last_node_sequence_id << ",";
  if (state.paused.has_value()) {
    out << "\"paused\":" << bool_json(*state.paused) << ",";
  }
  out
      << "\"nodeStates\":[],"
      << "\"edgeStates\":[],"
      << "\"actionStates\":[],"
      << "\"instantActionStates\":[";
  for (std::size_t index = 0;
       index < state.instant_action_states.size(); ++index) {
    if (index > 0) {
      out << ",";
    }
    const auto& action_state = state.instant_action_states[index];
    out << "{"
        << "\"actionId\":" << quote(action_state.action_id);
    if (!action_state.action_type.empty()) {
      out << ",\"actionType\":" << quote(action_state.action_type);
    }
    out << ",\"actionStatus\":" << quote(action_state.action_status)
        << "}";
  }
  out << "],"
      << "\"batteryState\":{\"batteryCharge\":90,\"charging\":false},"
      << "\"errors\":[";

  const auto& error_types = state.error_types;
  if (state.has_errors && error_types.empty()) {
    out << "{\"errorType\":\"UNKNOWN_VDA_ERROR\"}";
  } else {
    for (std::size_t index = 0; index < error_types.size(); ++index) {
      if (index > 0) {
        out << ",";
      }
      out << "{\"errorType\":" << quote(error_types[index]) << "}";
    }
  }

  out << "]}";
  return out.str();
}

std::optional<VdaState> parse_vda5050_state_json(
    const std::string& payload) {
  VdaState state;

  const auto manufacturer = parse_string_field(payload, "manufacturer");
  const auto serial_number = parse_string_field(payload, "serialNumber");
  const auto order_id = parse_string_field(payload, "orderId");
  const auto order_update_id = parse_int_field(payload, "orderUpdateId");
  const auto last_node_sequence_id =
      parse_top_level_int_field(payload, "lastNodeSequenceId");
  const auto paused =
      parse_optional_top_level_boolean(payload, "paused");
  if (!manufacturer || !serial_number || !order_id || !order_update_id ||
      !last_node_sequence_id || *last_node_sequence_id < 0 || !paused.valid) {
    return std::nullopt;
  }

  state.manufacturer = *manufacturer;
  state.serial_number = *serial_number;
  state.order_id = *order_id;
  state.order_update_id = *order_update_id;
  state.last_node_sequence_id = *last_node_sequence_id;
  if (const auto last_node_id = parse_string_field(payload, "lastNodeId")) {
    state.last_node_id = *last_node_id;
  }
  state.paused = paused.value;
  state.has_errors =
      has_non_empty_array_field(payload, "errors").value_or(false);
  state.error_types = parse_string_fields(payload, "errorType");
  const auto instant_action_states = parse_instant_action_states(payload);
  if (!instant_action_states) {
    return std::nullopt;
  }
  state.instant_action_states = *instant_action_states;

  return state;
}

std::optional<ConnectionStatus> parse_vda5050_connection_json(
    const std::string& payload) {
  const auto connection_state =
      parse_string_field(payload, "connectionState");
  if (!connection_state) {
    return std::nullopt;
  }

  if (*connection_state == "ONLINE") {
    return ConnectionStatus::Online;
  }
  if (*connection_state == "OFFLINE" ||
      *connection_state == "CONNECTIONBROKEN") {
    return ConnectionStatus::Offline;
  }
  if (*connection_state == "UNSTABLE") {
    return ConnectionStatus::Unstable;
  }

  return std::nullopt;
}

}  // namespace amr
