#include "amr/map_compiler.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace amr {

namespace {

using Json = nlohmann::json;

constexpr const char* kMapSchemaVersion = "mhs.map/v1";
constexpr std::size_t kMaxJsonDepth = 32U;
constexpr std::size_t kMaxJsonEvents = 250000U;
constexpr std::size_t kMaxFloors = 256U;
constexpr std::size_t kMaxWaypoints = 20000U;
constexpr std::size_t kMaxLanes = 40000U;
constexpr std::size_t kMaxLocations = 20000U;
constexpr std::size_t kMaxPropertiesBytes = 64U * 1024U;
constexpr std::size_t kMaxTotalPropertiesBytes = 1024U * 1024U;
constexpr std::size_t kMaxValidationIssues = 256U;
constexpr std::size_t kMaxCanonicalSourceBytes = 4U * 1024U * 1024U;
constexpr const char* kIssueLimitCode = "ISSUE_LIMIT_EXCEEDED";

class JsonComplexityError final : public std::runtime_error {
 public:
  JsonComplexityError(std::string code, std::string message)
      : std::runtime_error(std::move(message)), code_(std::move(code)) {}

  const std::string& code() const noexcept { return code_; }

 private:
  std::string code_;
};

MapValidationIssue issue_limit_exceeded() {
  return MapValidationIssue{
      kIssueLimitCode, "/", MapIssueSeverity::Error,
      "validation stopped after reaching the 256 issue limit"};
}

bool issue_limit_reached(const std::vector<MapValidationIssue>& issues) {
  return std::any_of(issues.begin(), issues.end(), [](const auto& issue) {
    return issue.code == kIssueLimitCode;
  });
}

void add_issue(std::vector<MapValidationIssue>& issues, std::string code,
               std::string path, const MapIssueSeverity severity,
               std::string message) {
  if (issue_limit_reached(issues)) {
    return;
  }
  if (issues.size() >= kMaxValidationIssues - 1U) {
    issues.push_back(issue_limit_exceeded());
    return;
  }
  issues.push_back(MapValidationIssue{std::move(code), std::move(path), severity,
                                      std::move(message)});
}

bool has_errors(const std::vector<MapValidationIssue>& issues) {
  return std::any_of(issues.begin(), issues.end(), [](const auto& issue) {
    return issue.severity == MapIssueSeverity::Error;
  });
}

void sort_and_deduplicate_issues(std::vector<MapValidationIssue>& issues) {
  const bool limit_reached = issue_limit_reached(issues) ||
                             issues.size() > kMaxValidationIssues;
  issues.erase(std::remove_if(issues.begin(), issues.end(), [](const auto& issue) {
                 return issue.code == kIssueLimitCode;
               }),
               issues.end());
  std::sort(issues.begin(), issues.end(), [](const auto& left, const auto& right) {
    return std::tie(left.path, left.code, left.severity, left.message) <
           std::tie(right.path, right.code, right.severity, right.message);
  });
  issues.erase(std::unique(issues.begin(), issues.end(),
                           [](const auto& left, const auto& right) {
                             return left.code == right.code &&
                                    left.path == right.path &&
                                    left.severity == right.severity &&
                                    left.message == right.message;
                           }),
               issues.end());
  if (limit_reached) {
    if (issues.size() >= kMaxValidationIssues) {
      issues.resize(kMaxValidationIssues - 1U);
    }
    issues.push_back(issue_limit_exceeded());
  }
}

std::string trim_copy(const std::string& value) {
  const auto first = std::find_if_not(value.begin(), value.end(), [](char ch) {
    return std::isspace(static_cast<unsigned char>(ch));
  });
  const auto last = std::find_if_not(value.rbegin(), value.rend(), [](char ch) {
                      return std::isspace(static_cast<unsigned char>(ch));
                    }).base();
  if (first >= last) {
    return {};
  }
  return std::string(first, last);
}

bool valid_identifier(const std::string& value) {
  if (value.empty()) {
    return false;
  }
  return std::all_of(value.begin(), value.end(), [](const char ch) {
    const auto byte = static_cast<unsigned char>(ch);
    return std::isalnum(byte) || ch == '-' || ch == '_' || ch == '.' ||
           ch == ':';
  });
}

void check_required_text(const std::string& value, const std::string& path,
                         std::vector<MapValidationIssue>& issues) {
  if (trim_copy(value).empty()) {
    add_issue(issues, "EMPTY_VALUE", path, MapIssueSeverity::Error,
              "value must not be empty");
  }
}

std::string json_pointer(const std::string& parent, const std::string& key) {
  return parent + "/" + key;
}

bool check_object_shape(const Json& value, const std::string& path,
                        const std::set<std::string>& required,
                        const std::set<std::string>& allowed,
                        std::vector<MapValidationIssue>& issues) {
  if (!value.is_object()) {
    add_issue(issues, path.empty() ? "ROOT_NOT_OBJECT" : "TYPE_MISMATCH",
              path.empty() ? "/" : path, MapIssueSeverity::Error,
              "expected an object");
    return false;
  }
  for (const auto& key : required) {
    if (!value.contains(key)) {
      add_issue(issues, "MISSING_FIELD", json_pointer(path, key),
                MapIssueSeverity::Error, "required field is missing");
    }
  }
  for (auto iterator = value.begin(); iterator != value.end(); ++iterator) {
    if (allowed.count(iterator.key()) == 0) {
      add_issue(issues, "UNKNOWN_FIELD", json_pointer(path, iterator.key()),
                MapIssueSeverity::Error, "field is not part of mhs.map/v1");
    }
  }
  return true;
}

std::string read_string(const Json& object, const std::string& key,
                        const std::string& path,
                        std::vector<MapValidationIssue>& issues,
                        const bool required = true) {
  if (!object.is_object() || !object.contains(key)) {
    return {};
  }
  const auto& value = object.at(key);
  if (!value.is_string()) {
    add_issue(issues, "TYPE_MISMATCH", json_pointer(path, key),
              MapIssueSeverity::Error, "expected a string");
    return {};
  }
  auto result = value.get<std::string>();
  if (required && trim_copy(result).empty()) {
    add_issue(issues, "EMPTY_VALUE", json_pointer(path, key),
              MapIssueSeverity::Error, "value must not be empty");
  }
  return result;
}

std::optional<std::string> read_nullable_string(
    const Json& object, const std::string& key, const std::string& path,
    std::vector<MapValidationIssue>& issues) {
  if (!object.is_object() || !object.contains(key) || object.at(key).is_null()) {
    return std::nullopt;
  }
  if (!object.at(key).is_string()) {
    add_issue(issues, "TYPE_MISMATCH", json_pointer(path, key),
              MapIssueSeverity::Error, "expected a string or null");
    return std::nullopt;
  }
  const auto value = object.at(key).get<std::string>();
  if (trim_copy(value).empty()) {
    add_issue(issues, "EMPTY_VALUE", json_pointer(path, key),
              MapIssueSeverity::Error, "value must not be empty");
    return std::nullopt;
  }
  return value;
}

double read_number(const Json& object, const std::string& key,
                   const std::string& path,
                   std::vector<MapValidationIssue>& issues) {
  if (!object.is_object() || !object.contains(key)) {
    return 0.0;
  }
  const auto& value = object.at(key);
  if (!value.is_number()) {
    add_issue(issues, "TYPE_MISMATCH", json_pointer(path, key),
              MapIssueSeverity::Error, "expected a number");
    return 0.0;
  }
  const auto result = value.get<double>();
  if (!std::isfinite(result)) {
    add_issue(issues, "NON_FINITE_NUMBER", json_pointer(path, key),
              MapIssueSeverity::Error, "number must be finite");
    return 0.0;
  }
  return result;
}

std::optional<double> read_optional_number(
    const Json& object, const std::string& key, const std::string& path,
    std::vector<MapValidationIssue>& issues) {
  if (!object.is_object() || !object.contains(key) || object.at(key).is_null()) {
    return std::nullopt;
  }
  const auto& value = object.at(key);
  if (!value.is_number()) {
    add_issue(issues, "TYPE_MISMATCH", json_pointer(path, key),
              MapIssueSeverity::Error, "expected a number");
    return std::nullopt;
  }
  const auto result = value.get<double>();
  if (!std::isfinite(result)) {
    add_issue(issues, "NON_FINITE_NUMBER", json_pointer(path, key),
              MapIssueSeverity::Error, "number must be finite");
    return std::nullopt;
  }
  return result;
}

bool read_bool(const Json& object, const std::string& key,
               const std::string& path,
               std::vector<MapValidationIssue>& issues,
               const bool fallback) {
  if (!object.is_object() || !object.contains(key)) {
    return fallback;
  }
  if (!object.at(key).is_boolean()) {
    add_issue(issues, "TYPE_MISMATCH", json_pointer(path, key),
              MapIssueSeverity::Error, "expected a boolean");
    return fallback;
  }
  return object.at(key).get<bool>();
}

std::string read_properties(const Json& object, const std::string& path,
                            std::vector<MapValidationIssue>& issues) {
  if (!object.is_object() || !object.contains("properties")) {
    return "{}";
  }
  if (!object.at("properties").is_object()) {
    add_issue(issues, "TYPE_MISMATCH", json_pointer(path, "properties"),
              MapIssueSeverity::Error, "expected an object");
    return "{}";
  }
  return object.at("properties").dump();
}

void check_identifier(const std::string& value, const std::string& path,
                      std::vector<MapValidationIssue>& issues) {
  if (!value.empty() && !valid_identifier(value)) {
    add_issue(issues, "INVALID_IDENTIFIER", path, MapIssueSeverity::Error,
              "identifier may only contain letters, digits, '.', ':', '_' or '-'");
  }
}

Json parse_strict_json(const std::string& payload, bool& duplicate_key) {
  std::map<int, std::set<std::string>> keys_by_depth;
  std::size_t event_count = 0U;
  return Json::parse(
      payload,
      [&](const int depth, const Json::parse_event_t event, Json& parsed) {
        ++event_count;
        if (event_count > kMaxJsonEvents) {
          throw JsonComplexityError(
              "JSON_EVENT_LIMIT_EXCEEDED",
              "JSON input exceeds the 250000 parse-event limit");
        }
        if (depth < 0 || static_cast<std::size_t>(depth) > kMaxJsonDepth) {
          throw JsonComplexityError(
              "JSON_DEPTH_LIMIT_EXCEEDED",
              "JSON input exceeds the maximum depth of 32");
        }
        if (event == Json::parse_event_t::object_start) {
          keys_by_depth[depth + 1].clear();
        } else if (event == Json::parse_event_t::key) {
          const auto key = parsed.get<std::string>();
          if (!keys_by_depth[depth].insert(key).second) {
            duplicate_key = true;
          }
        } else if (event == Json::parse_event_t::object_end) {
          keys_by_depth.erase(depth + 1);
        }
        return true;
      },
      true, false);
}

Json properties_json(const std::string& payload) {
  try {
    bool duplicate_key = false;
    auto parsed = parse_strict_json(payload, duplicate_key);
    if (!parsed.is_object() || duplicate_key) {
      throw std::invalid_argument("map properties must be a JSON object");
    }
    return parsed;
  } catch (const JsonComplexityError&) {
    throw std::invalid_argument("map properties exceed JSON complexity limits");
  } catch (const Json::exception&) {
    throw std::invalid_argument("map properties must be valid JSON objects");
  }
}

struct PropertiesBudget {
  std::size_t total_bytes{};
};

bool check_properties(const std::string& payload, const std::string& path,
                      std::vector<MapValidationIssue>& issues,
                      PropertiesBudget& budget) {
  if (payload.size() > kMaxPropertiesBytes) {
    add_issue(issues, "PROPERTIES_SIZE_LIMIT_EXCEEDED", path,
              MapIssueSeverity::Error,
              "properties must not exceed 64 KiB");
    return false;
  }
  try {
    bool duplicate_key = false;
    const auto parsed = parse_strict_json(payload, duplicate_key);
    if (!parsed.is_object() || duplicate_key) {
      add_issue(issues, "INVALID_PROPERTIES", path,
                MapIssueSeverity::Error,
                "properties must be a JSON object without duplicate keys");
      return true;
    }
    const auto serialized_size = parsed.dump().size();
    bool within_limits = true;
    if (serialized_size > kMaxPropertiesBytes) {
      add_issue(issues, "PROPERTIES_SIZE_LIMIT_EXCEEDED", path,
                MapIssueSeverity::Error,
                "properties must not exceed 64 KiB");
      within_limits = false;
    }
    if (serialized_size > kMaxTotalPropertiesBytes ||
        budget.total_bytes > kMaxTotalPropertiesBytes - serialized_size) {
      add_issue(issues, "PROPERTIES_TOTAL_SIZE_LIMIT_EXCEEDED", "/",
                MapIssueSeverity::Error,
                "all properties must not exceed 1 MiB in total");
      return false;
    }
    budget.total_bytes += serialized_size;
    return within_limits;
  } catch (const JsonComplexityError& error) {
    add_issue(issues, error.code(), path, MapIssueSeverity::Error,
              error.what());
    return false;
  } catch (const Json::exception&) {
    add_issue(issues, "INVALID_PROPERTIES", path, MapIssueSeverity::Error,
              "properties must be a valid JSON object");
    return true;
  }
}

double decimal_factor(const unsigned scale) {
  switch (scale) {
    case 4U:
      return 10000.0;
    case 6U:
      return 1000000.0;
    default:
      throw std::invalid_argument("unsupported map decimal scale");
  }
}

double normalize_decimal(const double value, const unsigned scale) {
  if (!std::isfinite(value)) {
    throw std::invalid_argument("cannot normalize a non-finite map number");
  }
  const auto factor = decimal_factor(scale);
  const auto scaled = value * factor;
  if (!std::isfinite(scaled)) {
    throw std::invalid_argument("map number exceeds the normalization range");
  }
  const auto normalized = std::round(scaled) / factor;
  return normalized == 0.0 ? 0.0 : normalized;
}

void check_decimal_contract(const double value, const unsigned scale,
                            const double exclusive_absolute_limit,
                            const std::string& path,
                            std::vector<MapValidationIssue>& issues) {
  if (!std::isfinite(value)) {
    return;
  }
  if (std::abs(value) >= exclusive_absolute_limit) {
    add_issue(issues, "NUMBER_OUT_OF_RANGE", path, MapIssueSeverity::Error,
              "number exceeds the persistent map range");
    return;
  }
  const auto normalized = normalize_decimal(value, scale);
  const auto tolerance = std::numeric_limits<double>::epsilon() *
                         std::max(1.0, std::abs(value)) * 16.0;
  if (std::abs(value - normalized) > tolerance) {
    add_issue(issues, "NUMBER_PRECISION_LOSS", path,
              MapIssueSeverity::Error,
              "number has more fractional digits than the map contract");
  }
}

UnifiedMap normalize_unified_map(UnifiedMap map) {
  for (auto& floor : map.floors) {
    floor.elevation = normalize_decimal(floor.elevation, 4U);
  }
  for (auto& waypoint : map.waypoints) {
    waypoint.x = normalize_decimal(waypoint.x, 4U);
    waypoint.y = normalize_decimal(waypoint.y, 4U);
    waypoint.yaw = normalize_decimal(waypoint.yaw, 6U);
    waypoint.properties_json = properties_json(waypoint.properties_json).dump();
  }
  for (auto& lane : map.lanes) {
    lane.length = normalize_decimal(lane.length, 4U);
    if (lane.speed_limit) {
      lane.speed_limit = normalize_decimal(*lane.speed_limit, 4U);
    }
    lane.properties_json = properties_json(lane.properties_json).dump();
  }
  for (auto& location : map.locations) {
    location.properties_json = properties_json(location.properties_json).dump();
  }
  return map;
}

std::string format_number(const double value) {
  if (!std::isfinite(value)) {
    throw std::invalid_argument("cannot serialize a non-finite map number");
  }
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::fixed << std::setprecision(6) << value;
  auto text = out.str();
  while (text.size() > 2 && text.back() == '0') {
    text.pop_back();
  }
  if (!text.empty() && text.back() == '.') {
    text.push_back('0');
  }
  if (text == "-0.0") {
    return "0.0";
  }
  return text;
}

std::string yaml_quote(const std::string& value) {
  return Json(value).dump();
}

std::string xml_escape(const std::string& value) {
  std::ostringstream out;
  for (const auto ch : value) {
    switch (ch) {
      case '&':
        out << "&amp;";
        break;
      case '<':
        out << "&lt;";
        break;
      case '>':
        out << "&gt;";
        break;
      case '\"':
        out << "&quot;";
        break;
      case '\'':
        out << "&apos;";
        break;
      default:
        out << ch;
    }
  }
  return out.str();
}

std::string safe_name(std::string value) {
  for (auto& ch : value) {
    const auto byte = static_cast<unsigned char>(ch);
    if (!std::isalnum(byte) && ch != '_') {
      ch = '_';
    } else {
      ch = static_cast<char>(std::tolower(byte));
    }
  }
  while (!value.empty() && value.front() == '_') {
    value.erase(value.begin());
  }
  return value.empty() ? "map" : value;
}

std::string hex_identity(const std::string& value) {
  constexpr char digits[] = "0123456789abcdef";
  std::string encoded;
  encoded.reserve(value.size() * 2U);
  for (const auto character : value) {
    const auto byte = static_cast<unsigned char>(character);
    encoded.push_back(digits[(byte >> 4U) & 0x0fU]);
    encoded.push_back(digits[byte & 0x0fU]);
  }
  return encoded.empty() ? "00" : encoded;
}

std::string sdf_model_name(const std::string& prefix,
                           const std::string& identity) {
  return prefix + safe_name(identity) + "__" + hex_identity(identity);
}

struct ProjectedWaypoint {
  MapWaypointSpec source;
  double projected_x{};
  double projected_y{};
};

struct DirectedLane {
  std::string from;
  std::string to;
  double length{};
  std::optional<double> speed_limit;
  std::string type;
  std::string vda_edge_id;
  std::string rmf_lane_name;
  std::string properties_json{"{}"};
};

std::vector<DirectedLane> normalize_lanes(const UnifiedMap& map) {
  std::vector<DirectedLane> directed;
  for (const auto& lane : map.lanes) {
    directed.push_back(DirectedLane{
        lane.from_waypoint_code, lane.to_waypoint_code, lane.length,
        lane.speed_limit, lane.type, lane.vda_edge_id, lane.rmf_lane_name,
        lane.properties_json});
    if (lane.direction == "TWO_WAY") {
      directed.push_back(DirectedLane{
          lane.to_waypoint_code, lane.from_waypoint_code, lane.length,
          lane.speed_limit, lane.type, lane.reverse_vda_edge_id,
          lane.reverse_rmf_lane_name, lane.properties_json});
    }
  }
  std::sort(directed.begin(), directed.end(), [](const auto& left,
                                                 const auto& right) {
    return std::tie(left.from, left.to, left.vda_edge_id,
                    left.rmf_lane_name) <
           std::tie(right.from, right.to, right.vda_edge_id,
                    right.rmf_lane_name);
  });
  return directed;
}

std::map<std::string, ProjectedWaypoint> project_waypoints(
    const UnifiedMap& map, const MapCompileOptions& options) {
  std::map<std::string, double> elevation_by_floor;
  double minimum_elevation = std::numeric_limits<double>::infinity();
  for (const auto& floor : map.floors) {
    elevation_by_floor[floor.code] = floor.elevation;
    minimum_elevation = std::min(minimum_elevation, floor.elevation);
  }
  if (!std::isfinite(minimum_elevation)) {
    minimum_elevation = 0.0;
  }

  std::map<std::string, ProjectedWaypoint> projected;
  for (const auto& waypoint : map.waypoints) {
    const auto elevation = elevation_by_floor.at(waypoint.floor_code);
    const auto projected_y =
        waypoint.y + (elevation - minimum_elevation) *
                         options.floor_elevation_y_scale;
    if (!std::isfinite(projected_y) ||
        std::abs(projected_y) >= 100000000.0) {
      throw std::invalid_argument(
          "map projection exceeds the supported coordinate range");
    }
    projected.emplace(
        waypoint.code,
        ProjectedWaypoint{waypoint, waypoint.x,
                          normalize_decimal(projected_y, 6U)});
  }
  return projected;
}

std::string compiler_option_value(const std::string& configured,
                                  const std::string& fallback) {
  return configured.empty() ? fallback : configured;
}

bool check_collection_limit(const std::size_t size, const std::size_t limit,
                            const std::string& path,
                            std::vector<MapValidationIssue>& issues) {
  if (size <= limit) {
    return true;
  }
  add_issue(issues, "COLLECTION_LIMIT_EXCEEDED", path,
            MapIssueSeverity::Error,
            "collection exceeds its map complexity limit of " +
                std::to_string(limit));
  return false;
}

bool check_source_resource_limits(
    const Json& root, std::vector<MapValidationIssue>& issues) {
  bool collections_within_limits = true;
  const auto check_array = [&](const char* const key, const std::size_t limit) {
    if (root.contains(key) && root.at(key).is_array()) {
      collections_within_limits =
          check_collection_limit(root.at(key).size(), limit,
                                 "/" + std::string(key), issues) &&
          collections_within_limits;
    }
  };
  check_array("floors", kMaxFloors);
  check_array("waypoints", kMaxWaypoints);
  check_array("lanes", kMaxLanes);
  check_array("locations", kMaxLocations);
  if (!collections_within_limits || issue_limit_reached(issues)) {
    return false;
  }

  PropertiesBudget budget;
  for (const auto* const key : {"waypoints", "lanes", "locations"}) {
    if (!root.contains(key) || !root.at(key).is_array()) {
      continue;
    }
    const auto& values = root.at(key);
    for (std::size_t index = 0U; index < values.size(); ++index) {
      const auto& value = values.at(index);
      if (!value.is_object() || !value.contains("properties") ||
          !value.at("properties").is_object()) {
        continue;
      }
      const auto path = "/" + std::string(key) + "/" +
                        std::to_string(index) + "/properties";
      if (!check_properties(value.at("properties").dump(), path, issues,
                            budget) ||
          issue_limit_reached(issues)) {
        return false;
      }
    }
  }
  return !issue_limit_reached(issues);
}

bool check_map_resource_limits(const UnifiedMap& map,
                               std::vector<MapValidationIssue>& issues) {
  bool collections_within_limits = true;
  collections_within_limits =
      check_collection_limit(map.floors.size(), kMaxFloors, "/floors",
                             issues) &&
      collections_within_limits;
  collections_within_limits =
      check_collection_limit(map.waypoints.size(), kMaxWaypoints,
                             "/waypoints", issues) &&
      collections_within_limits;
  collections_within_limits =
      check_collection_limit(map.lanes.size(), kMaxLanes, "/lanes", issues) &&
      collections_within_limits;
  collections_within_limits =
      check_collection_limit(map.locations.size(), kMaxLocations,
                             "/locations", issues) &&
      collections_within_limits;
  if (!collections_within_limits || issue_limit_reached(issues)) {
    return false;
  }

  PropertiesBudget budget;
  for (std::size_t index = 0U; index < map.waypoints.size(); ++index) {
    if (!check_properties(map.waypoints[index].properties_json,
                          "/waypoints/" + std::to_string(index) +
                              "/properties",
                          issues, budget) ||
        issue_limit_reached(issues)) {
      return false;
    }
  }
  for (std::size_t index = 0U; index < map.lanes.size(); ++index) {
    if (!check_properties(map.lanes[index].properties_json,
                          "/lanes/" + std::to_string(index) + "/properties",
                          issues, budget) ||
        issue_limit_reached(issues)) {
      return false;
    }
  }
  for (std::size_t index = 0U; index < map.locations.size(); ++index) {
    if (!check_properties(map.locations[index].properties_json,
                          "/locations/" + std::to_string(index) +
                              "/properties",
                          issues, budget) ||
        issue_limit_reached(issues)) {
      return false;
    }
  }
  return !issue_limit_reached(issues);
}

}  // namespace

bool MapValidationResult::valid() const {
  return !has_errors(issues);
}

bool MapParseResult::valid() const {
  return map.has_value() && validation.valid();
}

MapParseResult parse_and_validate_unified_map_json(const std::string& payload) {
  MapParseResult result;
  bool duplicate_key = false;
  Json root;
  try {
    root = parse_strict_json(payload, duplicate_key);
  } catch (const JsonComplexityError& error) {
    add_issue(result.validation.issues, error.code(), "/",
              MapIssueSeverity::Error, error.what());
    return result;
  } catch (const Json::exception& error) {
    add_issue(result.validation.issues, "INVALID_JSON", "/",
              MapIssueSeverity::Error, error.what());
    return result;
  }
  if (duplicate_key) {
    add_issue(result.validation.issues, "DUPLICATE_JSON_KEY", "/",
              MapIssueSeverity::Error,
              "JSON objects must not contain duplicate keys");
  }

  if (!check_object_shape(
          root, "",
          {"schemaVersion", "site", "mapVersion", "floors", "waypoints",
           "lanes", "locations"},
          {"schemaVersion", "site", "mapVersion", "floors", "waypoints",
           "lanes", "locations"},
          result.validation.issues)) {
    sort_and_deduplicate_issues(result.validation.issues);
    return result;
  }

  UnifiedMap map;
  map.schema_version =
      read_string(root, "schemaVersion", "", result.validation.issues);

  if (root.contains("site") &&
      check_object_shape(root.at("site"), "/site",
                         {"code", "name", "timezone"},
                         {"code", "name", "timezone"},
                         result.validation.issues)) {
    const auto& site = root.at("site");
    map.site.code = read_string(site, "code", "/site",
                                result.validation.issues);
    map.site.name = read_string(site, "name", "/site",
                                result.validation.issues);
    map.site.timezone = read_string(site, "timezone", "/site",
                                    result.validation.issues);
  }

  if (root.contains("mapVersion") &&
      check_object_shape(root.at("mapVersion"), "/mapVersion",
                         {"version", "name"},
                         {"version", "name", "baseVersion"},
                         result.validation.issues)) {
    const auto& version = root.at("mapVersion");
    map.map_version.version = read_string(
        version, "version", "/mapVersion", result.validation.issues);
    map.map_version.name = read_string(
        version, "name", "/mapVersion", result.validation.issues);
    map.map_version.base_version = read_nullable_string(
        version, "baseVersion", "/mapVersion", result.validation.issues);
  }
  if (!check_source_resource_limits(root, result.validation.issues)) {
    sort_and_deduplicate_issues(result.validation.issues);
    result.map = std::move(map);
    return result;
  }

  const auto parse_array = [&](const std::string& key,
                               const auto& parse_element) {
    if (!root.contains(key)) {
      return;
    }
    const auto& values = root.at(key);
    if (!values.is_array()) {
      add_issue(result.validation.issues, "TYPE_MISMATCH", "/" + key,
                MapIssueSeverity::Error, "expected an array");
      return;
    }
    for (std::size_t index = 0;
         index < values.size() &&
         !issue_limit_reached(result.validation.issues);
         ++index) {
      parse_element(values.at(index),
                    "/" + key + "/" + std::to_string(index));
    }
  };

  parse_array("floors", [&](const Json& value, const std::string& path) {
    if (!check_object_shape(value, path, {"code", "name", "elevation"},
                            {"code", "name", "elevation"},
                            result.validation.issues)) {
      return;
    }
    map.floors.push_back(MapFloorSpec{
        read_string(value, "code", path, result.validation.issues),
        read_string(value, "name", path, result.validation.issues),
        read_number(value, "elevation", path, result.validation.issues)});
  });

  parse_array("waypoints", [&](const Json& value, const std::string& path) {
    const std::set<std::string> required{
        "code", "floorCode", "x", "y", "yaw", "type", "vdaNodeId",
        "rmfWaypointName"};
    auto allowed = required;
    allowed.insert("properties");
    if (!check_object_shape(value, path, required, allowed,
                            result.validation.issues)) {
      return;
    }
    map.waypoints.push_back(MapWaypointSpec{
        read_string(value, "code", path, result.validation.issues),
        read_string(value, "floorCode", path, result.validation.issues),
        read_number(value, "x", path, result.validation.issues),
        read_number(value, "y", path, result.validation.issues),
        read_number(value, "yaw", path, result.validation.issues),
        read_string(value, "type", path, result.validation.issues),
        read_string(value, "vdaNodeId", path, result.validation.issues),
        read_string(value, "rmfWaypointName", path,
                    result.validation.issues),
        read_properties(value, path, result.validation.issues)});
  });

  parse_array("lanes", [&](const Json& value, const std::string& path) {
    const std::set<std::string> required{
        "from", "to", "direction", "length", "type", "vdaEdgeId",
        "rmfLaneName"};
    auto allowed = required;
    allowed.insert("speedLimit");
    allowed.insert("reverseVdaEdgeId");
    allowed.insert("reverseRmfLaneName");
    allowed.insert("properties");
    if (!check_object_shape(value, path, required, allowed,
                            result.validation.issues)) {
      return;
    }
    MapLaneSpec lane;
    lane.from_waypoint_code =
        read_string(value, "from", path, result.validation.issues);
    lane.to_waypoint_code =
        read_string(value, "to", path, result.validation.issues);
    lane.direction =
        read_string(value, "direction", path, result.validation.issues);
    lane.length = read_number(value, "length", path, result.validation.issues);
    lane.speed_limit = read_optional_number(
        value, "speedLimit", path, result.validation.issues);
    lane.type = read_string(value, "type", path, result.validation.issues);
    lane.vda_edge_id =
        read_string(value, "vdaEdgeId", path, result.validation.issues);
    lane.rmf_lane_name =
        read_string(value, "rmfLaneName", path, result.validation.issues);
    lane.reverse_vda_edge_id = read_string(
        value, "reverseVdaEdgeId", path, result.validation.issues, false);
    lane.reverse_rmf_lane_name = read_string(
        value, "reverseRmfLaneName", path, result.validation.issues, false);
    lane.properties_json =
        read_properties(value, path, result.validation.issues);
    if (lane.direction == "TWO_WAY") {
      if (!value.contains("reverseVdaEdgeId")) {
        add_issue(result.validation.issues, "MISSING_FIELD",
                  path + "/reverseVdaEdgeId", MapIssueSeverity::Error,
                  "TWO_WAY lane requires an explicit reverse VDA edge ID");
      }
      if (!value.contains("reverseRmfLaneName")) {
        add_issue(result.validation.issues, "MISSING_FIELD",
                  path + "/reverseRmfLaneName", MapIssueSeverity::Error,
                  "TWO_WAY lane requires an explicit reverse RMF lane name");
      }
      if (trim_copy(lane.reverse_vda_edge_id).empty()) {
        add_issue(result.validation.issues, "EMPTY_VALUE",
                  path + "/reverseVdaEdgeId", MapIssueSeverity::Error,
                  "reverse VDA edge ID must not be empty");
      }
      if (trim_copy(lane.reverse_rmf_lane_name).empty()) {
        add_issue(result.validation.issues, "EMPTY_VALUE",
                  path + "/reverseRmfLaneName", MapIssueSeverity::Error,
                  "reverse RMF lane name must not be empty");
      }
    } else if (!lane.reverse_vda_edge_id.empty() ||
               !lane.reverse_rmf_lane_name.empty()) {
      add_issue(result.validation.issues, "UNEXPECTED_REVERSE_ID", path,
                MapIssueSeverity::Error,
                "ONE_WAY lane must not define reverse identifiers");
    }
    map.lanes.push_back(std::move(lane));
  });

  parse_array("locations", [&](const Json& value, const std::string& path) {
    const std::set<std::string> required{"code", "name", "type",
                                         "waypointCode", "enabled"};
    auto allowed = required;
    allowed.insert("properties");
    if (!check_object_shape(value, path, required, allowed,
                            result.validation.issues)) {
      return;
    }
    map.locations.push_back(MapLocationSpec{
        read_string(value, "code", path, result.validation.issues),
        read_string(value, "name", path, result.validation.issues),
        read_string(value, "type", path, result.validation.issues),
        read_string(value, "waypointCode", path, result.validation.issues),
        read_bool(value, "enabled", path, result.validation.issues, true),
        read_properties(value, path, result.validation.issues)});
  });

  if (!issue_limit_reached(result.validation.issues)) {
    const auto semantic = validate_unified_map(map);
    for (const auto& issue : semantic.issues) {
      add_issue(result.validation.issues, issue.code, issue.path,
                issue.severity, issue.message);
    }
  }
  sort_and_deduplicate_issues(result.validation.issues);
  if (result.validation.valid()) {
    map = normalize_unified_map(std::move(map));
    result.canonical_source_json = canonical_unified_map_json(map);
    if (result.canonical_source_json.size() > kMaxCanonicalSourceBytes) {
      add_issue(result.validation.issues, "CANONICAL_SOURCE_TOO_LARGE", "/",
                MapIssueSeverity::Error,
                "canonical map source must not exceed 4 MiB");
      result.canonical_source_json.clear();
      sort_and_deduplicate_issues(result.validation.issues);
    }
  }
  result.map = std::move(map);
  return result;
}

MapValidationResult validate_unified_map(const UnifiedMap& map) {
  MapValidationResult result;
  auto& issues = result.issues;
  if (!check_map_resource_limits(map, issues)) {
    sort_and_deduplicate_issues(issues);
    return result;
  }

  check_required_text(map.schema_version, "/schemaVersion", issues);
  check_required_text(map.site.code, "/site/code", issues);
  check_required_text(map.site.name, "/site/name", issues);
  check_required_text(map.site.timezone, "/site/timezone", issues);
  check_required_text(map.map_version.version, "/mapVersion/version", issues);
  check_required_text(map.map_version.name, "/mapVersion/name", issues);
  if (map.schema_version != kMapSchemaVersion) {
    add_issue(issues, "UNSUPPORTED_SCHEMA_VERSION", "/schemaVersion",
              MapIssueSeverity::Error,
              "supported schemaVersion is mhs.map/v1");
  }
  check_identifier(map.site.code, "/site/code", issues);
  check_identifier(map.map_version.version, "/mapVersion/version", issues);
  if (map.map_version.base_version) {
    check_required_text(*map.map_version.base_version,
                        "/mapVersion/baseVersion", issues);
    check_identifier(*map.map_version.base_version, "/mapVersion/baseVersion",
                     issues);
    if (*map.map_version.base_version == map.map_version.version) {
      add_issue(issues, "BASE_VERSION_SELF_REFERENCE",
                "/mapVersion/baseVersion", MapIssueSeverity::Error,
                "baseVersion must differ from version");
    }
  }

  if (map.floors.empty()) {
    add_issue(issues, "EMPTY_COLLECTION", "/floors", MapIssueSeverity::Error,
              "at least one floor is required");
  }
  if (map.waypoints.empty()) {
    add_issue(issues, "EMPTY_COLLECTION", "/waypoints",
              MapIssueSeverity::Error, "at least one waypoint is required");
  }
  if (map.lanes.empty()) {
    add_issue(issues, "EMPTY_COLLECTION", "/lanes", MapIssueSeverity::Error,
              "at least one lane is required");
  }

  std::unordered_map<std::string, std::size_t> floor_index;
  for (std::size_t index = 0;
       index < map.floors.size() && !issue_limit_reached(issues); ++index) {
    const auto& floor = map.floors[index];
    const auto path = "/floors/" + std::to_string(index);
    check_required_text(floor.code, path + "/code", issues);
    check_required_text(floor.name, path + "/name", issues);
    check_identifier(floor.code, path + "/code", issues);
    if (!std::isfinite(floor.elevation)) {
      add_issue(issues, "NON_FINITE_NUMBER", path + "/elevation",
                MapIssueSeverity::Error, "elevation must be finite");
    }
    check_decimal_contract(floor.elevation, 4U, 100000000.0,
                           path + "/elevation", issues);
    if (!floor.code.empty() &&
        !floor_index.emplace(floor.code, index).second) {
      add_issue(issues, "DUPLICATE_FLOOR_CODE", path + "/code",
                MapIssueSeverity::Error, "floor code must be unique");
    }
  }
  if (issue_limit_reached(issues)) {
    sort_and_deduplicate_issues(issues);
    return result;
  }

  const std::set<std::string> waypoint_types{
      "NORMAL", "LOCATION", "CHARGER", "PARKING", "LIFT", "DOOR",
      "WAITING"};
  std::unordered_map<std::string, std::size_t> waypoint_index;
  std::unordered_map<std::string, std::size_t> node_id_index;
  std::unordered_map<std::string, std::size_t> rmf_waypoint_index;
  std::vector<std::size_t> parking_indices;
  for (std::size_t index = 0;
       index < map.waypoints.size() && !issue_limit_reached(issues); ++index) {
    const auto& waypoint = map.waypoints[index];
    const auto path = "/waypoints/" + std::to_string(index);
    check_required_text(waypoint.code, path + "/code", issues);
    check_required_text(waypoint.floor_code, path + "/floorCode", issues);
    check_required_text(waypoint.type, path + "/type", issues);
    check_required_text(waypoint.vda_node_id, path + "/vdaNodeId", issues);
    check_required_text(waypoint.rmf_waypoint_name,
                        path + "/rmfWaypointName", issues);
    check_identifier(waypoint.code, path + "/code", issues);
    check_identifier(waypoint.floor_code, path + "/floorCode", issues);
    check_identifier(waypoint.vda_node_id, path + "/vdaNodeId", issues);
    check_identifier(waypoint.rmf_waypoint_name,
                     path + "/rmfWaypointName", issues);
    if (!std::isfinite(waypoint.x) || !std::isfinite(waypoint.y) ||
        !std::isfinite(waypoint.yaw)) {
      add_issue(issues, "NON_FINITE_NUMBER", path,
                MapIssueSeverity::Error,
                "waypoint coordinates and yaw must be finite");
    }
    check_decimal_contract(waypoint.x, 4U, 100000000.0, path + "/x",
                           issues);
    check_decimal_contract(waypoint.y, 4U, 100000000.0, path + "/y",
                           issues);
    check_decimal_contract(waypoint.yaw, 6U, 1000000.0, path + "/yaw",
                           issues);
    if (waypoint_types.count(waypoint.type) == 0) {
      add_issue(issues, "INVALID_ENUM", path + "/type",
                MapIssueSeverity::Error, "unknown waypoint type");
    }
    if (floor_index.count(waypoint.floor_code) == 0) {
      add_issue(issues, "UNKNOWN_FLOOR", path + "/floorCode",
                MapIssueSeverity::Error,
                "waypoint references an unknown floor");
    }
    if (!waypoint.code.empty() &&
        !waypoint_index.emplace(waypoint.code, index).second) {
      add_issue(issues, "DUPLICATE_WAYPOINT_CODE", path + "/code",
                MapIssueSeverity::Error, "waypoint code must be unique");
    }
    if (!waypoint.vda_node_id.empty() &&
        !node_id_index.emplace(waypoint.vda_node_id, index).second) {
      add_issue(issues, "DUPLICATE_VDA_NODE_ID", path + "/vdaNodeId",
                MapIssueSeverity::Error, "VDA node ID must be unique");
    }
    if (!waypoint.rmf_waypoint_name.empty() &&
        !rmf_waypoint_index.emplace(waypoint.rmf_waypoint_name, index).second) {
      add_issue(issues, "DUPLICATE_RMF_WAYPOINT_NAME",
                path + "/rmfWaypointName", MapIssueSeverity::Error,
                "RMF waypoint name must be unique");
    }
    if (waypoint.type == "PARKING") {
      parking_indices.push_back(index);
    }
  }
  if (parking_indices.empty()) {
    add_issue(issues, "MISSING_PARKING_WAYPOINT", "/waypoints",
              MapIssueSeverity::Error,
              "at least one PARKING waypoint is required");
  }
  if (issue_limit_reached(issues)) {
    sort_and_deduplicate_issues(issues);
    return result;
  }

  const std::set<std::string> lane_directions{"ONE_WAY", "TWO_WAY"};
  const std::set<std::string> lane_types{"NORMAL", "NARROW", "INTERSECTION",
                                         "LIFT", "DOOR"};
  std::unordered_map<std::string, std::size_t> edge_id_index;
  std::unordered_map<std::string, std::size_t> rmf_lane_index;
  std::map<std::pair<std::string, std::string>, std::size_t>
      directed_endpoint_index;
  std::vector<std::vector<std::size_t>> directed_adjacency(map.waypoints.size());
  std::vector<std::vector<std::size_t>> undirected_adjacency(map.waypoints.size());
  for (std::size_t index = 0;
       index < map.lanes.size() && !issue_limit_reached(issues); ++index) {
    const auto& lane = map.lanes[index];
    const auto path = "/lanes/" + std::to_string(index);
    check_required_text(lane.from_waypoint_code, path + "/from", issues);
    check_required_text(lane.to_waypoint_code, path + "/to", issues);
    check_required_text(lane.direction, path + "/direction", issues);
    check_required_text(lane.type, path + "/type", issues);
    check_required_text(lane.vda_edge_id, path + "/vdaEdgeId", issues);
    check_required_text(lane.rmf_lane_name, path + "/rmfLaneName", issues);
    check_identifier(lane.from_waypoint_code, path + "/from", issues);
    check_identifier(lane.to_waypoint_code, path + "/to", issues);
    check_identifier(lane.vda_edge_id, path + "/vdaEdgeId", issues);
    check_identifier(lane.rmf_lane_name, path + "/rmfLaneName", issues);
    if (!lane.reverse_vda_edge_id.empty()) {
      check_identifier(lane.reverse_vda_edge_id,
                       path + "/reverseVdaEdgeId", issues);
    }
    if (!lane.reverse_rmf_lane_name.empty()) {
      check_identifier(lane.reverse_rmf_lane_name,
                       path + "/reverseRmfLaneName", issues);
    }
    if (lane.direction == "TWO_WAY") {
      check_required_text(lane.reverse_vda_edge_id,
                          path + "/reverseVdaEdgeId", issues);
      check_required_text(lane.reverse_rmf_lane_name,
                          path + "/reverseRmfLaneName", issues);
    } else if (lane.direction == "ONE_WAY") {
      if (!lane.reverse_vda_edge_id.empty()) {
        add_issue(issues, "UNEXPECTED_REVERSE_ID",
                  path + "/reverseVdaEdgeId", MapIssueSeverity::Error,
                  "ONE_WAY lane must not define a reverse VDA edge ID");
      }
      if (!lane.reverse_rmf_lane_name.empty()) {
        add_issue(issues, "UNEXPECTED_REVERSE_ID",
                  path + "/reverseRmfLaneName", MapIssueSeverity::Error,
                  "ONE_WAY lane must not define a reverse RMF lane name");
      }
    }
    if (lane_directions.count(lane.direction) == 0) {
      add_issue(issues, "INVALID_ENUM", path + "/direction",
                MapIssueSeverity::Error, "unknown lane direction");
    }
    if (lane_types.count(lane.type) == 0) {
      add_issue(issues, "INVALID_ENUM", path + "/type",
                MapIssueSeverity::Error, "unknown lane type");
    }
    if (!std::isfinite(lane.length) || lane.length <= 0.0) {
      add_issue(issues, "NUMBER_OUT_OF_RANGE", path + "/length",
                MapIssueSeverity::Error, "lane length must be greater than zero");
    }
    check_decimal_contract(lane.length, 4U, 100000000.0,
                           path + "/length", issues);
    if (lane.speed_limit &&
        (!std::isfinite(*lane.speed_limit) || *lane.speed_limit <= 0.0)) {
      add_issue(issues, "NUMBER_OUT_OF_RANGE", path + "/speedLimit",
                MapIssueSeverity::Error,
                "speedLimit must be greater than zero");
    }
    if (lane.speed_limit) {
      check_decimal_contract(*lane.speed_limit, 4U, 10000.0,
                             path + "/speedLimit", issues);
    }
    if (lane.from_waypoint_code == lane.to_waypoint_code &&
        !lane.from_waypoint_code.empty()) {
      add_issue(issues, "LANE_SELF_LOOP", path, MapIssueSeverity::Error,
                "lane endpoints must differ");
    }

    const auto from = waypoint_index.find(lane.from_waypoint_code);
    const auto to = waypoint_index.find(lane.to_waypoint_code);
    if (from == waypoint_index.end()) {
      add_issue(issues, "UNKNOWN_WAYPOINT", path + "/from",
                MapIssueSeverity::Error,
                "lane start references an unknown waypoint");
    }
    if (to == waypoint_index.end()) {
      add_issue(issues, "UNKNOWN_WAYPOINT", path + "/to",
                MapIssueSeverity::Error,
                "lane end references an unknown waypoint");
    }

    const auto insert_edge_identity = [&](const std::string& edge_id,
                                          const std::string& edge_path) {
      if (!edge_id.empty() &&
          !edge_id_index.emplace(edge_id, index).second) {
        add_issue(issues, "DUPLICATE_VDA_EDGE_ID", edge_path,
                  MapIssueSeverity::Error, "VDA edge ID must be unique");
      }
    };
    const auto insert_lane_identity = [&](const std::string& lane_name,
                                          const std::string& lane_path) {
      if (!lane_name.empty() &&
          !rmf_lane_index.emplace(lane_name, index).second) {
        add_issue(issues, "DUPLICATE_RMF_LANE_NAME", lane_path,
                  MapIssueSeverity::Error, "RMF lane name must be unique");
      }
    };
    insert_edge_identity(lane.vda_edge_id, path + "/vdaEdgeId");
    insert_lane_identity(lane.rmf_lane_name, path + "/rmfLaneName");
    if (lane.direction == "TWO_WAY") {
      insert_edge_identity(lane.reverse_vda_edge_id,
                           path + "/reverseVdaEdgeId");
      insert_lane_identity(lane.reverse_rmf_lane_name,
                           path + "/reverseRmfLaneName");
    }

    if (from != waypoint_index.end() && to != waypoint_index.end() &&
        from->second != to->second) {
      const auto register_directed_endpoint =
          [&](const std::string& from_code, const std::string& to_code) {
            if (!directed_endpoint_index
                     .emplace(std::make_pair(from_code, to_code), index)
                     .second) {
              add_issue(issues, "DUPLICATE_DIRECTED_LANE_ENDPOINT", path,
                        MapIssueSeverity::Error,
                        "only one directed lane may connect the same ordered "
                        "waypoint pair");
            }
          };
      register_directed_endpoint(lane.from_waypoint_code,
                                 lane.to_waypoint_code);
      if (lane.direction == "TWO_WAY") {
        register_directed_endpoint(lane.to_waypoint_code,
                                   lane.from_waypoint_code);
      }
      const auto& from_waypoint = map.waypoints[from->second];
      const auto& to_waypoint = map.waypoints[to->second];
      const bool cross_floor =
          from_waypoint.floor_code != to_waypoint.floor_code;
      if (cross_floor && lane.type != "LIFT") {
        add_issue(issues, "CROSS_FLOOR_LANE_REQUIRES_LIFT", path + "/type",
                  MapIssueSeverity::Error,
                  "a lane crossing floors must have type LIFT");
      }
      if (cross_floor && lane.type == "LIFT" &&
          (from_waypoint.type != "LIFT" || to_waypoint.type != "LIFT")) {
        add_issue(issues, "LIFT_LANE_REQUIRES_LIFT_ENDPOINTS", path,
                  MapIssueSeverity::Error,
                  "a cross-floor LIFT lane requires LIFT waypoints");
      }
      if (!cross_floor && lane.type != "LIFT") {
        const auto geometric_length =
            std::hypot(to_waypoint.x - from_waypoint.x,
                       to_waypoint.y - from_waypoint.y);
        const auto tolerance = std::max(0.25, geometric_length * 0.10);
        if (std::isfinite(lane.length) && lane.length > 0.0 &&
            std::abs(lane.length - geometric_length) > tolerance) {
          add_issue(issues, "LANE_LENGTH_MISMATCH", path + "/length",
                    MapIssueSeverity::Warning,
                    "declared lane length differs from waypoint geometry");
        }
      }
      directed_adjacency[from->second].push_back(to->second);
      undirected_adjacency[from->second].push_back(to->second);
      undirected_adjacency[to->second].push_back(from->second);
      if (lane.direction == "TWO_WAY") {
        directed_adjacency[to->second].push_back(from->second);
      }
    }
  }
  if (issue_limit_reached(issues)) {
    sort_and_deduplicate_issues(issues);
    return result;
  }

  const std::set<std::string> location_types{
      "PICKUP", "DROPOFF", "WORKSTATION", "STORAGE", "CHARGER",
      "PARKING"};
  std::unordered_map<std::string, std::size_t> location_index;
  std::unordered_map<std::size_t, std::size_t>
      enabled_location_by_waypoint;
  std::vector<std::size_t> enabled_location_waypoints;
  for (std::size_t index = 0;
       index < map.locations.size() && !issue_limit_reached(issues); ++index) {
    const auto& location = map.locations[index];
    const auto path = "/locations/" + std::to_string(index);
    check_required_text(location.code, path + "/code", issues);
    check_required_text(location.name, path + "/name", issues);
    check_required_text(location.type, path + "/type", issues);
    check_required_text(location.waypoint_code, path + "/waypointCode",
                        issues);
    check_identifier(location.code, path + "/code", issues);
    check_identifier(location.waypoint_code, path + "/waypointCode", issues);
    if (location_types.count(location.type) == 0) {
      add_issue(issues, "INVALID_ENUM", path + "/type",
                MapIssueSeverity::Error, "unknown location type");
    }
    if (!location.code.empty() &&
        !location_index.emplace(location.code, index).second) {
      add_issue(issues, "DUPLICATE_LOCATION_CODE", path + "/code",
                MapIssueSeverity::Error, "location code must be unique");
    }
    const auto waypoint = waypoint_index.find(location.waypoint_code);
    if (waypoint == waypoint_index.end()) {
      add_issue(issues, "UNKNOWN_WAYPOINT", path + "/waypointCode",
                MapIssueSeverity::Error,
                "location references an unknown waypoint");
      continue;
    }
    const auto& waypoint_type = map.waypoints[waypoint->second].type;
    if ((location.type == "CHARGER" && waypoint_type != "CHARGER") ||
        (location.type == "PARKING" && waypoint_type != "PARKING")) {
      add_issue(issues, "LOCATION_WAYPOINT_TYPE_MISMATCH", path,
                MapIssueSeverity::Error,
                "location type is incompatible with its waypoint type");
    }
    if (location.enabled) {
      if (!enabled_location_by_waypoint
               .emplace(waypoint->second, index)
               .second) {
        add_issue(issues, "DUPLICATE_ENABLED_WAYPOINT_LOCATION",
                  path + "/waypointCode", MapIssueSeverity::Error,
                  "a waypoint may expose at most one enabled business "
                  "location");
      }
      enabled_location_waypoints.push_back(waypoint->second);
    }
  }
  if (issue_limit_reached(issues)) {
    sort_and_deduplicate_issues(issues);
    return result;
  }

  if (!map.waypoints.empty()) {
    std::vector<bool> visited(map.waypoints.size(), false);
    std::queue<std::size_t> pending;
    pending.push(0);
    visited[0] = true;
    while (!pending.empty()) {
      const auto current = pending.front();
      pending.pop();
      for (const auto next : undirected_adjacency[current]) {
        if (!visited[next]) {
          visited[next] = true;
          pending.push(next);
        }
      }
    }
    if (std::any_of(visited.begin(), visited.end(),
                    [](const bool value) { return !value; })) {
      add_issue(issues, "DISCONNECTED_GRAPH", "/waypoints",
                MapIssueSeverity::Error,
                "all waypoints must belong to one connected component");
    }
  }

  if (!parking_indices.empty() && !map.waypoints.empty()) {
    std::vector<bool> reachable(map.waypoints.size(), false);
    std::queue<std::size_t> pending;
    for (const auto parking : parking_indices) {
      reachable[parking] = true;
      pending.push(parking);
    }
    while (!pending.empty()) {
      const auto current = pending.front();
      pending.pop();
      for (const auto next : directed_adjacency[current]) {
        if (!reachable[next]) {
          reachable[next] = true;
          pending.push(next);
        }
      }
    }
    for (std::size_t index = 0; index < enabled_location_waypoints.size();
         ++index) {
      if (!reachable[enabled_location_waypoints[index]]) {
        add_issue(issues, "UNREACHABLE_LOCATION", "/locations",
                  MapIssueSeverity::Error,
                  "an enabled location is unreachable from every parking point");
        break;
      }
    }
  }

  if (!has_errors(issues) &&
      canonical_unified_map_json(map).size() > kMaxCanonicalSourceBytes) {
    add_issue(issues, "CANONICAL_SOURCE_TOO_LARGE", "/",
              MapIssueSeverity::Error,
              "canonical map source must not exceed 4 MiB");
  }
  sort_and_deduplicate_issues(issues);
  return result;
}

std::string canonical_unified_map_json(const UnifiedMap& input_map) {
  const auto map = normalize_unified_map(input_map);
  Json root;
  root["schemaVersion"] = map.schema_version;
  root["site"] = {{"code", map.site.code},
                  {"name", map.site.name},
                  {"timezone", map.site.timezone}};
  root["mapVersion"] = {{"name", map.map_version.name},
                        {"version", map.map_version.version}};
  if (map.map_version.base_version) {
    root["mapVersion"]["baseVersion"] = *map.map_version.base_version;
  }

  auto floors = map.floors;
  std::sort(floors.begin(), floors.end(), [](const auto& left, const auto& right) {
    return left.code < right.code;
  });
  root["floors"] = Json::array();
  for (const auto& floor : floors) {
    root["floors"].push_back({{"code", floor.code},
                              {"elevation", floor.elevation},
                              {"name", floor.name}});
  }

  auto waypoints = map.waypoints;
  std::sort(waypoints.begin(), waypoints.end(),
            [](const auto& left, const auto& right) {
              return left.code < right.code;
            });
  root["waypoints"] = Json::array();
  for (const auto& waypoint : waypoints) {
    root["waypoints"].push_back(
        {{"code", waypoint.code},
         {"floorCode", waypoint.floor_code},
         {"properties", properties_json(waypoint.properties_json)},
         {"rmfWaypointName", waypoint.rmf_waypoint_name},
         {"type", waypoint.type},
         {"vdaNodeId", waypoint.vda_node_id},
         {"x", waypoint.x},
         {"y", waypoint.y},
         {"yaw", waypoint.yaw}});
  }

  auto lanes = map.lanes;
  std::sort(lanes.begin(), lanes.end(), [](const auto& left, const auto& right) {
    return std::tie(left.from_waypoint_code, left.to_waypoint_code,
                    left.vda_edge_id) <
           std::tie(right.from_waypoint_code, right.to_waypoint_code,
                    right.vda_edge_id);
  });
  root["lanes"] = Json::array();
  for (const auto& lane : lanes) {
    Json value{{"direction", lane.direction},
               {"from", lane.from_waypoint_code},
               {"length", lane.length},
               {"properties", properties_json(lane.properties_json)},
               {"rmfLaneName", lane.rmf_lane_name},
               {"to", lane.to_waypoint_code},
               {"type", lane.type},
               {"vdaEdgeId", lane.vda_edge_id}};
    if (lane.speed_limit) {
      value["speedLimit"] = *lane.speed_limit;
    }
    if (lane.direction == "TWO_WAY") {
      value["reverseRmfLaneName"] = lane.reverse_rmf_lane_name;
      value["reverseVdaEdgeId"] = lane.reverse_vda_edge_id;
    }
    root["lanes"].push_back(std::move(value));
  }

  auto locations = map.locations;
  std::sort(locations.begin(), locations.end(),
            [](const auto& left, const auto& right) {
              return left.code < right.code;
            });
  root["locations"] = Json::array();
  for (const auto& location : locations) {
    root["locations"].push_back(
        {{"code", location.code},
         {"enabled", location.enabled},
         {"name", location.name},
         {"properties", properties_json(location.properties_json)},
         {"type", location.type},
         {"waypointCode", location.waypoint_code}});
  }
  return root.dump();
}

std::string map_validation_result_json(const MapValidationResult& result) {
  Json payload;
  payload["valid"] = result.valid();
  payload["issues"] = Json::array();
  for (const auto& issue : result.issues) {
    payload["issues"].push_back(
        {{"code", issue.code},
         {"message", issue.message},
         {"path", issue.path},
         {"severity", issue.severity == MapIssueSeverity::Error ? "ERROR"
                                                                  : "WARNING"}});
  }
  return payload.dump();
}

MapArtifactSet compile_unified_map(const UnifiedMap& input_map,
                                   const MapCompileOptions& options) {
  const auto validation = validate_unified_map(input_map);
  if (!validation.valid()) {
    const auto& issue = *std::find_if(
        validation.issues.begin(), validation.issues.end(),
        [](const auto& value) {
          return value.severity == MapIssueSeverity::Error;
        });
    throw std::invalid_argument("map validation failed: " + issue.code + " " +
                                issue.path);
  }
  if (!std::isfinite(options.floor_elevation_y_scale) ||
      options.floor_elevation_y_scale < 0.0) {
    throw std::invalid_argument(
        "floor_elevation_y_scale must be finite and non-negative");
  }

  const auto map = normalize_unified_map(input_map);

  const auto building_name =
      compiler_option_value(options.rmf_building_name, map.site.code);
  const auto level_name = compiler_option_value(
      options.rmf_level_name, safe_name(map.site.code + "_logical"));
  const auto world_name = compiler_option_value(
      options.gazebo_world_name,
      safe_name(map.site.code + "_" + map.map_version.version));
  const auto source_json = canonical_unified_map_json(map);
  const auto source_sha = sha256_hex(source_json);
  const auto projected = project_waypoints(map, options);
  const auto directed_lanes = normalize_lanes(map);

  std::vector<const ProjectedWaypoint*> ordered_waypoints;
  ordered_waypoints.reserve(projected.size());
  for (const auto& [code, waypoint] : projected) {
    static_cast<void>(code);
    ordered_waypoints.push_back(&waypoint);
  }
  std::sort(ordered_waypoints.begin(), ordered_waypoints.end(),
            [](const auto* left, const auto* right) {
              return std::tie(left->source.rmf_waypoint_name,
                              left->source.code) <
                     std::tie(right->source.rmf_waypoint_name,
                              right->source.code);
            });
  std::map<std::string, std::size_t> vertex_index_by_code;
  for (std::size_t index = 0; index < ordered_waypoints.size(); ++index) {
    vertex_index_by_code[ordered_waypoints[index]->source.code] = index;
  }

  MapArtifactSet artifacts;
  std::ostringstream rmf;
  rmf.imbue(std::locale::classic());
  rmf << "building_name: " << yaml_quote(building_name) << "\n"
      << "levels:\n"
      << "  " << yaml_quote(level_name) << ":\n"
      << "    vertices:\n";
  for (const auto* waypoint : ordered_waypoints) {
    rmf << "      - [" << format_number(waypoint->projected_x) << ", "
        << format_number(waypoint->projected_y) << ", {name: "
        << yaml_quote(waypoint->source.rmf_waypoint_name);
    if (waypoint->source.type == "CHARGER") {
      rmf << ", is_charger: true";
    }
    if (waypoint->source.type == "PARKING" ||
        waypoint->source.type == "CHARGER") {
      rmf << ", is_parking_spot: true";
    }
    if (waypoint->source.type == "LOCATION" ||
        waypoint->source.type == "WAITING" ||
        waypoint->source.type == "LIFT" ||
        waypoint->source.type == "DOOR") {
      rmf << ", is_holding_point: true";
    }
    rmf << "}]\n";
  }
  rmf << "    lanes:\n";
  for (const auto& lane : directed_lanes) {
    rmf << "      - [" << vertex_index_by_code.at(lane.from) << ", "
        << vertex_index_by_code.at(lane.to) << ", {";
    if (lane.speed_limit) {
      rmf << "speed_limit: " << format_number(*lane.speed_limit);
    }
    rmf << "}]\n";
  }
  artifacts.rmf_nav_graph_yaml = rmf.str();

  Json vda;
  vda["schemaVersion"] = "mhs.vda5050-map/v1";
  vda["compilerVersion"] = kMapCompilerVersion;
  vda["siteCode"] = map.site.code;
  vda["mapVersion"] = map.map_version.version;
  vda["sourceSha256"] = source_sha;
  vda["projection"] = {
      {"floorElevationYScale", options.floor_elevation_y_scale},
      {"mode", "LOGICAL_FLATTENED_ELEVATION_Y"},
      {"rmfLevelName", level_name}};
  vda["nodes"] = Json::array();
  std::map<std::string, std::string> node_id_by_code;
  for (const auto* waypoint : ordered_waypoints) {
    const auto& source = waypoint->source;
    node_id_by_code[source.code] = source.vda_node_id;
    vda["nodes"].push_back(
        {{"code", source.code},
         {"floorCode", source.floor_code},
         {"mapId", map.site.code + "/" + map.map_version.version + "/" +
                       source.floor_code},
         {"nodeId", source.vda_node_id},
         {"projectedPosition",
          {{"theta", source.yaw},
           {"x", waypoint->projected_x},
           {"y", waypoint->projected_y}}},
         {"properties", properties_json(source.properties_json)},
         {"rmfWaypointName", source.rmf_waypoint_name},
         {"sourcePosition",
          {{"theta", source.yaw}, {"x", source.x}, {"y", source.y}}},
         {"type", source.type}});
  }
  vda["locations"] = Json::array();
  auto vda_locations = map.locations;
  std::sort(vda_locations.begin(), vda_locations.end(),
            [](const auto& left, const auto& right) {
              return left.code < right.code;
            });
  for (const auto& location : vda_locations) {
    const auto waypoint = projected.at(location.waypoint_code).source;
    vda["locations"].push_back(
        {{"code", location.code},
         {"enabled", location.enabled},
         {"name", location.name},
         {"properties", properties_json(location.properties_json)},
         {"rmfWaypointName", waypoint.rmf_waypoint_name},
         {"type", location.type},
         {"vdaNodeId", waypoint.vda_node_id},
         {"waypointCode", location.waypoint_code}});
  }
  vda["edges"] = Json::array();
  for (const auto& lane : directed_lanes) {
    Json edge{{"direction", "ONE_WAY"},
              {"edgeId", lane.vda_edge_id},
              {"endNodeId", node_id_by_code.at(lane.to)},
              {"fromWaypointCode", lane.from},
              {"length", lane.length},
              {"properties", properties_json(lane.properties_json)},
              {"rmfLaneName", lane.rmf_lane_name},
              {"startNodeId", node_id_by_code.at(lane.from)},
              {"toWaypointCode", lane.to},
              {"type", lane.type}};
    if (lane.speed_limit) {
      edge["maxSpeed"] = *lane.speed_limit;
    }
    vda["edges"].push_back(std::move(edge));
  }
  artifacts.vda5050_mapping_json = vda.dump(2) + "\n";

  Json ui;
  ui["schemaVersion"] = "mhs.ui-map/v1";
  ui["compilerVersion"] = kMapCompilerVersion;
  ui["site"] = {{"code", map.site.code},
                {"name", map.site.name},
                {"timezone", map.site.timezone}};
  ui["mapVersion"] = map.map_version.version;
  ui["sourceSha256"] = source_sha;
  ui["floors"] = Json::array();
  auto floors = map.floors;
  std::sort(floors.begin(), floors.end(), [](const auto& left, const auto& right) {
    return left.code < right.code;
  });
  for (const auto& floor : floors) {
    ui["floors"].push_back({{"code", floor.code},
                            {"elevation", floor.elevation},
                            {"name", floor.name}});
  }
  ui["waypoints"] = Json::array();
  for (const auto* waypoint : ordered_waypoints) {
    const auto& source = waypoint->source;
    ui["waypoints"].push_back(
        {{"code", source.code},
         {"floorCode", source.floor_code},
         {"nodeId", source.vda_node_id},
         {"projectedX", waypoint->projected_x},
         {"projectedY", waypoint->projected_y},
         {"properties", properties_json(source.properties_json)},
         {"rmfWaypointName", source.rmf_waypoint_name},
         {"type", source.type},
         {"x", source.x},
         {"y", source.y},
         {"yaw", source.yaw}});
  }
  ui["sourceLanes"] = Json::array();
  auto source_lanes = map.lanes;
  std::sort(source_lanes.begin(), source_lanes.end(),
            [](const auto& left, const auto& right) {
              return std::tie(left.from_waypoint_code, left.to_waypoint_code,
                              left.vda_edge_id) <
                     std::tie(right.from_waypoint_code, right.to_waypoint_code,
                              right.vda_edge_id);
            });
  for (const auto& lane : source_lanes) {
    Json value{{"direction", lane.direction},
               {"from", lane.from_waypoint_code},
               {"length", lane.length},
               {"properties", properties_json(lane.properties_json)},
               {"to", lane.to_waypoint_code},
               {"type", lane.type},
               {"vdaEdgeId", lane.vda_edge_id}};
    if (lane.speed_limit) {
      value["speedLimit"] = *lane.speed_limit;
    }
    if (lane.direction == "TWO_WAY") {
      value["reverseVdaEdgeId"] = lane.reverse_vda_edge_id;
    }
    ui["sourceLanes"].push_back(std::move(value));
  }
  ui["directedLanes"] = Json::array();
  for (const auto& lane : directed_lanes) {
    Json value{{"edgeId", lane.vda_edge_id},
               {"from", lane.from},
               {"rmfLaneName", lane.rmf_lane_name},
               {"to", lane.to},
               {"type", lane.type}};
    if (lane.speed_limit) {
      value["speedLimit"] = *lane.speed_limit;
    }
    ui["directedLanes"].push_back(std::move(value));
  }
  ui["locations"] = Json::array();
  auto locations = map.locations;
  std::sort(locations.begin(), locations.end(),
            [](const auto& left, const auto& right) {
              return left.code < right.code;
            });
  for (const auto& location : locations) {
    ui["locations"].push_back(
        {{"code", location.code},
         {"enabled", location.enabled},
         {"name", location.name},
         {"properties", properties_json(location.properties_json)},
         {"type", location.type},
         {"waypointCode", location.waypoint_code}});
  }
  artifacts.ui_map_json = ui.dump(2) + "\n";

  double minimum_x = std::numeric_limits<double>::infinity();
  double maximum_x = -std::numeric_limits<double>::infinity();
  double minimum_y = std::numeric_limits<double>::infinity();
  double maximum_y = -std::numeric_limits<double>::infinity();
  for (const auto& [code, waypoint] : projected) {
    static_cast<void>(code);
    minimum_x = std::min(minimum_x, waypoint.projected_x);
    maximum_x = std::max(maximum_x, waypoint.projected_x);
    minimum_y = std::min(minimum_y, waypoint.projected_y);
    maximum_y = std::max(maximum_y, waypoint.projected_y);
  }
  const auto center_x = (minimum_x + maximum_x) / 2.0;
  const auto center_y = (minimum_y + maximum_y) / 2.0;
  const auto size_x = std::max(5.0, maximum_x - minimum_x + 4.0);
  const auto size_y = std::max(5.0, maximum_y - minimum_y + 4.0);

  std::ostringstream sdf;
  sdf.imbue(std::locale::classic());
  sdf << "<?xml version=\"1.0\"?>\n"
      << "<sdf version=\"1.9\">\n"
      << "  <world name=\"" << xml_escape(world_name) << "\">\n"
      << "    <plugin filename=\"gz-sim-physics-system\" "
         "name=\"gz::sim::systems::Physics\"/>\n"
      << "    <plugin filename=\"gz-sim-user-commands-system\" "
         "name=\"gz::sim::systems::UserCommands\"/>\n"
      << "    <plugin filename=\"gz-sim-scene-broadcaster-system\" "
         "name=\"gz::sim::systems::SceneBroadcaster\"/>\n"
      << "    <gravity>0 0 -9.8</gravity>\n"
      << "    <light name=\"sun\" type=\"directional\"><pose>0 0 8 0 0 "
         "0</pose><direction>-0.5 0.2 -1.0</direction></light>\n"
      << "    <model name=\"floor\"><static>true</static><pose>"
      << format_number(center_x) << " " << format_number(center_y)
      << " 0 0 0 0</pose><link name=\"floor_link\">"
         "<collision name=\"floor_collision\"><geometry><box><size>"
      << format_number(size_x) << " " << format_number(size_y)
      << " 0.05</size></box></geometry></collision>"
         "<visual name=\"floor_visual\"><geometry><box><size>"
      << format_number(size_x) << " " << format_number(size_y)
      << " 0.05</size></box></geometry><material><ambient>0.62 0.64 0.62 "
         "1</ambient><diffuse>0.62 0.64 0.62 1</diffuse></material>"
         "</visual></link></model>\n";
  for (const auto& lane : source_lanes) {
    const auto& from = projected.at(lane.from_waypoint_code);
    const auto& to = projected.at(lane.to_waypoint_code);
    const auto dx = to.projected_x - from.projected_x;
    const auto dy = to.projected_y - from.projected_y;
    const auto visual_length = std::max(0.05, std::hypot(dx, dy));
    const auto yaw = std::atan2(dy, dx);
    sdf << "    <model name=\""
        << sdf_model_name("lane_", lane.vda_edge_id)
        << "\"><static>true</static><pose>"
        << format_number((from.projected_x + to.projected_x) / 2.0) << " "
        << format_number((from.projected_y + to.projected_y) / 2.0)
        << " 0.04 0 0 " << format_number(yaw)
        << "</pose><link name=\"link\"><visual name=\"visual\"><geometry>"
           "<box><size>"
        << format_number(visual_length)
        << " 0.12 0.02</size></box></geometry><material><ambient>0.13 0.18 "
           "0.22 1</ambient><diffuse>0.13 0.18 0.22 1</diffuse></material>"
           "</visual></link></model>\n";
  }
  for (const auto* waypoint : ordered_waypoints) {
    const auto& source = waypoint->source;
    const auto color = source.type == "CHARGER"
                           ? "0.18 0.55 0.90 1"
                           : source.type == "PARKING"
                                 ? "0.20 0.38 0.88 1"
                                 : source.type == "LIFT"
                                       ? "0.54 0.31 0.82 1"
                                       : "0.10 0.58 0.38 1";
    sdf << "    <model name=\""
        << sdf_model_name("station_", source.code)
        << "\"><static>true</static><pose>"
        << format_number(waypoint->projected_x) << " "
        << format_number(waypoint->projected_y)
        << " 0.08 0 0 0</pose><link name=\"link\"><visual name=\"visual\">"
           "<geometry><cylinder><radius>0.28</radius><length>0.08</length>"
           "</cylinder></geometry><material><ambient>"
        << color << "</ambient><diffuse>" << color
        << "</diffuse></material></visual></link></model>\n";
  }
  sdf << "  </world>\n</sdf>\n";
  artifacts.gazebo_world_sdf = sdf.str();

  Json manifest;
  manifest["schemaVersion"] = "mhs.map-artifacts/v1";
  manifest["compilerVersion"] = kMapCompilerVersion;
  manifest["siteCode"] = map.site.code;
  manifest["mapVersion"] = map.map_version.version;
  manifest["sourceSchemaVersion"] = map.schema_version;
  manifest["sourceSha256"] = source_sha;
  manifest["projection"] = {
      {"floorElevationYScale", options.floor_elevation_y_scale},
      {"mode", "LOGICAL_FLATTENED_ELEVATION_Y"},
      {"rmfBuildingName", building_name},
      {"rmfLevelName", level_name},
      {"gazeboWorldName", world_name}};
  manifest["counts"] = {{"directedLanes", directed_lanes.size()},
                         {"floors", map.floors.size()},
                         {"locations", map.locations.size()},
                         {"sourceLanes", map.lanes.size()},
                         {"waypoints", map.waypoints.size()}};
  manifest["artifacts"] =
      Json::array({{{"mediaType", "application/yaml"},
                    {"path", "rmf-nav-graph.yaml"},
                    {"role", "RMF_NAV_GRAPH"},
                    {"sha256", sha256_hex(artifacts.rmf_nav_graph_yaml)}},
                   {{"mediaType", "application/json"},
                    {"path", "vda5050-map.json"},
                    {"role", "VDA5050_MAPPING"},
                    {"sha256", sha256_hex(artifacts.vda5050_mapping_json)}},
                   {{"mediaType", "application/json"},
                    {"path", "ui-map.json"},
                    {"role", "UI_MAP"},
                    {"sha256", sha256_hex(artifacts.ui_map_json)}},
                   {{"mediaType", "application/xml"},
                    {"path", "gazebo-world.sdf"},
                    {"role", "GAZEBO_WORLD"},
                    {"sha256", sha256_hex(artifacts.gazebo_world_sdf)}}});
  artifacts.manifest_json = manifest.dump(2) + "\n";
  return artifacts;
}

}  // namespace amr
