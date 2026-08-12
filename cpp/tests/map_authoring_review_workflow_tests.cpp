#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "amr/map_authoring_review_workflow.hpp"

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <typename Exception, typename Operation>
void expect_throws(Operation operation, const std::string& message) {
  try {
    operation();
  } catch (const Exception&) {
    return;
  }
  throw std::runtime_error(message);
}

std::string read_file(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("cannot open fixture " + path.string());
  }
  std::ostringstream payload;
  payload << input.rdbuf();
  return payload.str();
}

Json fixture_source() {
  return Json::parse(read_file(fs::path(AMR_SOURCE_ROOT) /
                               "examples/maps/mvp-simple-map.json"));
}

fs::path temporary_root(const std::string& role) {
  const auto root = fs::temp_directory_path() /
                    ("mhs-map-review-" + role + "-" +
                     std::to_string(std::chrono::steady_clock::now()
                                        .time_since_epoch()
                                        .count()));
  fs::create_directory(root);
  return fs::canonical(root);
}

amr::MapVersionMetadata publish_bundle(
    const amr::MapArtifactStore& store, const std::string& id,
    const Json& source, const std::string& status = "VALIDATED") {
  const auto parsed = amr::parse_and_validate_unified_map_json(source.dump());
  if (!parsed.valid() || !parsed.map) {
    throw std::runtime_error("generated review fixture is invalid: " +
                             amr::map_validation_result_json(parsed.validation));
  }
  const auto artifacts = amr::compile_unified_map(*parsed.map);
  const auto source_sha = amr::sha256_hex(parsed.canonical_source_json);
  const auto publication = store.publish(id, source_sha, artifacts);
  amr::MapVersionMetadata metadata;
  metadata.map_version_id = id;
  metadata.site_code = parsed.map->site.code;
  metadata.version = parsed.map->map_version.version;
  metadata.name = parsed.map->map_version.name;
  metadata.status = status;
  metadata.source_sha256 = source_sha;
  metadata.compiler_version = amr::kMapCompilerVersion;
  metadata.manifest_sha256 = publication.manifest_sha256;
  metadata.artifacts = publication.uris;
  return metadata;
}

amr::MapAuthoringReviewOperations stable_operations(
    amr::MapVersionMetadata candidate,
    std::optional<amr::MapRuntimeState> active = std::nullopt,
    std::optional<amr::MapVersionMetadata> published = std::nullopt) {
  amr::MapAuthoringReviewOperations operations;
  operations.find_candidate =
      [candidate = std::move(candidate)](const std::string& id) {
        return id == candidate.map_version_id
                   ? std::optional<amr::MapVersionMetadata>{candidate}
                   : std::nullopt;
      };
  operations.find_active = [active] { return active; };
  operations.find_current_published = [published] { return published; };
  return operations;
}

amr::MapAuthoringImpactReview run_impact(
    const amr::MapArtifactStore& store,
    const amr::MapVersionMetadata& candidate,
    const std::optional<amr::MapRuntimeState>& active,
    const std::optional<amr::MapVersionMetadata>& published = std::nullopt) {
  const amr::MapAuthoringReviewWorkflow workflow(
      "SITE_DEMO", store,
      stable_operations(candidate, active, published));
  return workflow.impact(candidate.map_version_id, candidate.source_sha256,
                         candidate.manifest_sha256);
}

const amr::MapImpactChange* find_change(
    const amr::MapAuthoringImpactReview& impact,
    const std::string& entity_type, const std::string& entity_id) {
  const auto found =
      std::find_if(impact.changes.begin(), impact.changes.end(),
                   [&](const auto& change) {
                     return change.entity_type == entity_type &&
                            change.entity_id == entity_id;
                   });
  return found == impact.changes.end() ? nullptr : &*found;
}

bool same_changes(const std::vector<amr::MapImpactChange>& left,
                  const std::vector<amr::MapImpactChange>& right) {
  return left.size() == right.size() &&
         std::equal(left.begin(), left.end(), right.begin(),
                    [](const auto& lhs, const auto& rhs) {
                      return lhs.entity_type == rhs.entity_type &&
                             lhs.entity_id == rhs.entity_id &&
                             lhs.change_type == rhs.change_type &&
                             lhs.level == rhs.level &&
                             lhs.fields == rhs.fields;
                    });
}

void test_candidate_get_returns_fenced_identity_and_ui_model() {
  const auto root = temporary_root("candidate");
  try {
    const amr::MapArtifactStore store(root);
    const auto metadata = publish_bundle(
        store, "11111111-1111-4111-8111-111111111111", fixture_source());
    int candidate_reads = 0;
    amr::MapAuthoringReviewOperations operations;
    operations.find_candidate = [&](const std::string&) {
      ++candidate_reads;
      return std::optional<amr::MapVersionMetadata>{metadata};
    };
    operations.find_active = []() -> std::optional<amr::MapRuntimeState> {
      throw std::runtime_error("candidate GET must not read active state");
    };
    operations.find_current_published =
        []() -> std::optional<amr::MapVersionMetadata> {
      throw std::runtime_error("candidate GET must not read published state");
    };
    const amr::MapAuthoringReviewWorkflow workflow("SITE_DEMO", store,
                                                    operations);
    const auto result = workflow.candidate(
        metadata.map_version_id, metadata.source_sha256,
        metadata.manifest_sha256);
    const auto ui = Json::parse(result.ui_map_json);
    expect(candidate_reads == 2 &&
               result.candidate.map_version_id == metadata.map_version_id &&
               result.candidate.name == metadata.name &&
               result.candidate.manifest_sha256 == metadata.manifest_sha256 &&
               ui.at("schemaVersion") == "mhs.ui-map/v1" &&
               ui.at("waypoints").size() == 6,
           "candidate GET lost identity, double-read fence, or UI model");
  } catch (...) {
    fs::remove_all(root);
    throw;
  }
  fs::remove_all(root);
}

void test_candidate_failure_classes_and_exact_artifact_root() {
  const auto root = temporary_root("boundaries");
  const auto outside = temporary_root("outside");
  try {
    const amr::MapArtifactStore store(root);
    const amr::MapArtifactStore outside_store(outside);
    const auto metadata = publish_bundle(
        store, "22222222-2222-4222-8222-222222222222", fixture_source());
    const amr::MapAuthoringReviewWorkflow good(
        "SITE_DEMO", store, stable_operations(metadata));
    expect_throws<amr::MapAuthoringReviewSourcePreconditionFailed>(
        [&] {
          static_cast<void>(good.candidate(metadata.map_version_id,
                                           std::string(64U, '0'),
                                           metadata.manifest_sha256));
        },
        "source precondition was not classified");
    expect_throws<amr::MapAuthoringReviewManifestPreconditionFailed>(
        [&] {
          static_cast<void>(good.candidate(metadata.map_version_id,
                                           metadata.source_sha256,
                                           std::string(64U, '0')));
        },
        "manifest precondition was not classified");

    auto draft = metadata;
    draft.status = "DRAFT";
    const amr::MapAuthoringReviewWorkflow uncompiled(
        "SITE_DEMO", store, stable_operations(draft));
    expect_throws<amr::MapAuthoringReviewNotCompiled>(
        [&] {
          static_cast<void>(uncompiled.candidate(
              draft.map_version_id, draft.source_sha256,
              draft.manifest_sha256));
        },
        "DRAFT candidate was not classified as uncompiled");

    auto missing_operations = stable_operations(metadata);
    missing_operations.find_candidate =
        [](const std::string&) -> std::optional<amr::MapVersionMetadata> {
      return std::nullopt;
    };
    const amr::MapAuthoringReviewWorkflow missing(
        "SITE_DEMO", store, std::move(missing_operations));
    expect_throws<amr::MapAuthoringReviewNotFound>(
        [&] {
          static_cast<void>(missing.candidate(
              metadata.map_version_id, metadata.source_sha256,
              metadata.manifest_sha256));
        },
        "missing candidate was not classified");

    const auto wrong_root = publish_bundle(
        outside_store, "33333333-3333-4333-8333-333333333333",
        fixture_source());
    const amr::MapAuthoringReviewWorkflow escaped(
        "SITE_DEMO", store, stable_operations(wrong_root));
    expect_throws<amr::MapAuthoringReviewArtifactIntegrity>(
        [&] {
          static_cast<void>(escaped.candidate(
              wrong_root.map_version_id, wrong_root.source_sha256,
              wrong_root.manifest_sha256));
        },
        "valid bundle outside configured artifact root was accepted");

    auto legacy_active = wrong_root;
    legacy_active.status = "PUBLISHED";
    legacy_active.name.clear();
    const auto legacy_impact = run_impact(
        store, metadata,
        amr::MapRuntimeState{legacy_active, std::nullopt, 2}, legacy_active);
    expect(legacy_impact.level == amr::MapImpactLevel::None &&
               legacy_impact.baseline &&
               legacy_impact.baseline->identity.map_version_id ==
                   legacy_active.map_version_id &&
               legacy_impact.baseline->identity.name.empty(),
           "strict legacy ACTIVE with an empty name outside D2 root could not be reviewed");

    const auto tampered = publish_bundle(
        store, "34343434-3434-4343-8343-343434343434", fixture_source());
    {
      std::ofstream output(tampered.artifacts.ui,
                           std::ios::binary | std::ios::app);
      output << ' ';
    }
    const amr::MapAuthoringReviewWorkflow corrupt(
        "SITE_DEMO", store, stable_operations(tampered));
    expect_throws<amr::MapAuthoringReviewArtifactIntegrity>(
        [&] {
          static_cast<void>(corrupt.candidate(
              tampered.map_version_id, tampered.source_sha256,
              tampered.manifest_sha256));
        },
        "strict bundle content tampering was accepted");
  } catch (...) {
    fs::remove_all(root);
    fs::remove_all(outside);
    throw;
  }
  fs::remove_all(root);
  fs::remove_all(outside);
}

void test_impact_ignores_identity_envelope_and_is_deterministic() {
  const auto root = temporary_root("none");
  try {
    const amr::MapArtifactStore store(root);
    auto baseline_source = fixture_source();
    auto candidate_source = baseline_source;
    candidate_source["mapVersion"]["version"] = "0.2.0";
    candidate_source["mapVersion"]["name"] = "Envelope-only successor";
    auto baseline = publish_bundle(
        store, "44444444-4444-4444-8444-444444444444", baseline_source,
        "PUBLISHED");
    const auto candidate = publish_bundle(
        store, "55555555-5555-4555-8555-555555555555", candidate_source);
    const amr::MapRuntimeState active{baseline, std::nullopt, 9};

    const auto first = run_impact(store, candidate, active, baseline);
    const auto replay = run_impact(store, candidate, active, baseline);
    expect(first.policy == "mhs.map-impact/v1" &&
               first.level == amr::MapImpactLevel::None &&
               std::string(amr::map_impact_level_name(first.level)) == "NONE" &&
               first.changes.empty() && first.total_changes == 0 &&
               !first.changes_truncated && first.publish_eligible &&
               first.baseline && first.baseline->generation == 9 &&
               first.current_published &&
               first.impact_sha256 == replay.impact_sha256 &&
               first.summary.floors.before == 2 &&
               first.summary.floors.after == 2 &&
               !first.summary.projection.changed,
           "identity envelope polluted deterministic semantic impact");

    auto published_candidate = candidate;
    published_candidate.status = "PUBLISHED";
    auto archived_baseline = baseline;
    archived_baseline.status = "ARCHIVED";
    const auto read_only = run_impact(
        store, published_candidate,
        amr::MapRuntimeState{archived_baseline, std::nullopt, 10},
        published_candidate);
    expect(!read_only.publish_eligible,
           "already-PUBLISHED candidate was marked publish eligible");
  } catch (...) {
    fs::remove_all(root);
    throw;
  }
  fs::remove_all(root);
}

void test_policy_classifies_soft_medium_and_hard_changes() {
  const auto root = temporary_root("levels");
  try {
    const amr::MapArtifactStore store(root);
    const auto original = fixture_source();
    auto baseline = publish_bundle(
        store, "66666666-6666-4666-8666-666666666666", original,
        "PUBLISHED");
    const amr::MapRuntimeState active{baseline, std::nullopt, 3};

    auto soft_source = original;
    soft_source["mapVersion"]["version"] = "0.2.1";
    soft_source["locations"][0]["name"] = "Renamed pickup";
    const auto soft_candidate = publish_bundle(
        store, "77777777-7777-4777-8777-777777777777", soft_source);
    const auto soft = run_impact(store, soft_candidate, active, baseline);
    const auto* location = find_change(soft, "LOCATION", "PICK-01");
    expect(soft.level == amr::MapImpactLevel::Soft && location != nullptr &&
               location->change_type == "MODIFIED" &&
               location->level == amr::MapImpactLevel::Soft &&
               location->fields == std::vector<std::string>{"name"},
           "cosmetic location change was not SOFT");

    auto medium_source = original;
    medium_source["mapVersion"]["version"] = "0.2.2";
    medium_source["lanes"][0]["speedLimit"] = 0.9;
    const auto medium_candidate = publish_bundle(
        store, "88888888-8888-4888-8888-888888888888", medium_source);
    const auto medium = run_impact(store, medium_candidate, active, baseline);
    expect(medium.level == amr::MapImpactLevel::Medium &&
               medium.summary.source_lanes.modified == 1 &&
               medium.summary.directed_lanes.modified == 2,
           "lane operating-parameter change was not MEDIUM");

    auto geometry_source = original;
    geometry_source["mapVersion"]["version"] = "0.2.3";
    geometry_source["waypoints"][0]["x"] = 1.0;
    const auto geometry_candidate = publish_bundle(
        store, "89898989-8989-4898-8989-898989898989", geometry_source);
    const auto geometry =
        run_impact(store, geometry_candidate, active, baseline);
    const auto* waypoint = find_change(geometry, "WAYPOINT", "PARK-01");
    expect(geometry.level == amr::MapImpactLevel::Medium &&
               waypoint != nullptr &&
               waypoint->level == amr::MapImpactLevel::Medium &&
               std::find(waypoint->fields.begin(), waypoint->fields.end(),
                         "x") != waypoint->fields.end(),
           "waypoint coordinate change was not MEDIUM");

    auto properties_source = original;
    properties_source["mapVersion"]["version"] = "0.2.4";
    properties_source["locations"][0]["properties"]["displayHint"] =
        "north";
    const auto properties_candidate = publish_bundle(
        store, "90909090-9090-4909-8909-909090909090", properties_source);
    const auto properties =
        run_impact(store, properties_candidate, active, baseline);
    const auto* location_properties =
        find_change(properties, "LOCATION", "PICK-01");
    expect(properties.level == amr::MapImpactLevel::Medium &&
               location_properties != nullptr &&
               location_properties->fields ==
                   std::vector<std::string>{"properties"},
           "entity properties change was not MEDIUM");

    auto elevation_source = original;
    elevation_source["mapVersion"]["version"] = "0.2.5";
    elevation_source["floors"][1]["elevation"] = 1.5;
    const auto elevation_candidate = publish_bundle(
        store, "91919191-9191-4919-8919-919191919191", elevation_source);
    const auto elevation =
        run_impact(store, elevation_candidate, active, baseline);
    const auto* floor = find_change(elevation, "FLOOR", "F2");
    expect(elevation.level == amr::MapImpactLevel::Hard && floor != nullptr &&
               floor->level == amr::MapImpactLevel::Hard &&
               floor->fields == std::vector<std::string>{"elevation"},
           "floor elevation change was not HARD");

    auto hard_source = original;
    hard_source["mapVersion"]["version"] = "0.2.6";
    hard_source["locations"][0]["enabled"] = false;
    const auto hard_candidate = publish_bundle(
        store, "99999999-9999-4999-8999-999999999999", hard_source);
    const auto hard = run_impact(store, hard_candidate, active, baseline);
    const auto* disabled = find_change(hard, "LOCATION", "PICK-01");
    expect(hard.level == amr::MapImpactLevel::Hard && disabled != nullptr &&
               disabled->level == amr::MapImpactLevel::Hard &&
               disabled->fields == std::vector<std::string>{"enabled"},
           "location disable was not HARD");
  } catch (...) {
    fs::remove_all(root);
    throw;
  }
  fs::remove_all(root);
}

Json large_source(const std::string& version, const double tail_x) {
  auto source = fixture_source();
  source["mapVersion"]["version"] = version;
  std::string previous = "CHARGE-01";
  for (std::size_t index = 0; index < 140U; ++index) {
    std::ostringstream suffix;
    suffix << std::setw(3) << std::setfill('0') << index;
    const auto code = "EXTRA-" + suffix.str();
    const double x = index == 139U ? tail_x : 20.0 + index;
    source["waypoints"].push_back(
        Json{{"code", code},
             {"floorCode", "F1"},
             {"properties", Json::object()},
             {"rmfWaypointName", code},
             {"type", "NORMAL"},
             {"vdaNodeId", "N-" + code},
             {"x", x},
             {"y", 10.0},
             {"yaw", 0.0}});
    source["lanes"].push_back(
        Json{{"direction", "ONE_WAY"},
             {"from", previous},
             {"length", 1.0},
             {"properties", Json::object()},
             {"rmfLaneName", previous + "_to_" + code},
             {"speedLimit", 1.0},
             {"to", code},
             {"type", "NORMAL"},
             {"vdaEdgeId", "E-" + previous + "-" + code}});
    previous = code;
  }
  return source;
}

void test_absent_baseline_caps_changes_but_hashes_full_review() {
  const auto root = temporary_root("cap");
  try {
    const amr::MapArtifactStore store(root);
    const auto left_candidate = publish_bundle(
        store, "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa",
        large_source("1.0.0", 159.0));
    const auto right_candidate = publish_bundle(
        store, "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb",
        large_source("1.0.1", 160.0));
    const auto left = run_impact(store, left_candidate, std::nullopt);
    const auto right = run_impact(store, right_candidate, std::nullopt);
    expect(!left.baseline && left.level == amr::MapImpactLevel::Medium &&
               left.summary.projection.changed &&
               left.total_changes >
                   amr::MapAuthoringReviewWorkflow::kMaxExternalChanges &&
               left.changes.size() ==
                   amr::MapAuthoringReviewWorkflow::kMaxExternalChanges &&
               left.changes_truncated &&
               same_changes(left.changes, right.changes) &&
               left.impact_sha256 != right.impact_sha256,
           "external change cap or full-review impact SHA is incorrect");
    for (std::size_t index = 1; index < left.changes.size(); ++index) {
      const auto& previous = left.changes[index - 1U];
      const auto& current = left.changes[index];
      expect(std::tie(previous.entity_type, previous.entity_id,
                      previous.change_type, previous.fields) <=
                 std::tie(current.entity_type, current.entity_id,
                          current.change_type, current.fields),
             "externally returned changes are not stably sorted");
    }
  } catch (...) {
    fs::remove_all(root);
    throw;
  }
  fs::remove_all(root);
}

void test_double_read_detects_candidate_and_runtime_drift() {
  const auto root = temporary_root("drift");
  try {
    const amr::MapArtifactStore store(root);
    auto baseline = publish_bundle(
        store, "cccccccc-cccc-4ccc-8ccc-cccccccccccc", fixture_source(),
        "PUBLISHED");
    auto source = fixture_source();
    source["mapVersion"]["version"] = "0.3.0";
    const auto candidate = publish_bundle(
        store, "dddddddd-dddd-4ddd-8ddd-dddddddddddd", source);

    int candidate_reads = 0;
    auto candidate_drift = candidate;
    candidate_drift.name += " changed";
    auto operations = stable_operations(candidate);
    operations.find_candidate = [&](const std::string&) {
      ++candidate_reads;
      return std::optional<amr::MapVersionMetadata>{
          candidate_reads == 1 ? candidate : candidate_drift};
    };
    const amr::MapAuthoringReviewWorkflow candidate_workflow(
        "SITE_DEMO", store, std::move(operations));
    expect_throws<amr::MapAuthoringReviewSnapshotDrift>(
        [&] {
          static_cast<void>(candidate_workflow.candidate(
              candidate.map_version_id, candidate.source_sha256,
              candidate.manifest_sha256));
        },
        "candidate double-read drift was accepted");

    int active_reads = 0;
    amr::MapAuthoringReviewOperations runtime_operations;
    runtime_operations.find_candidate = [candidate](const std::string&) {
      return std::optional<amr::MapVersionMetadata>{candidate};
    };
    runtime_operations.find_active = [&] {
      ++active_reads;
      return std::optional<amr::MapRuntimeState>{amr::MapRuntimeState{
          baseline, std::nullopt, active_reads == 1 ? 4 : 5}};
    };
    runtime_operations.find_current_published = [baseline] {
      return std::optional<amr::MapVersionMetadata>{baseline};
    };
    const amr::MapAuthoringReviewWorkflow runtime_workflow(
        "SITE_DEMO", store, std::move(runtime_operations));
    expect_throws<amr::MapAuthoringReviewSnapshotDrift>(
        [&] {
          static_cast<void>(runtime_workflow.impact(
              candidate.map_version_id, candidate.source_sha256,
              candidate.manifest_sha256));
        },
        "active generation double-read drift was accepted");
  } catch (...) {
    fs::remove_all(root);
    throw;
  }
  fs::remove_all(root);
}

}  // namespace

int run_map_authoring_review_workflow_tests() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"candidate identity and UI model",
       test_candidate_get_returns_fenced_identity_and_ui_model},
      {"candidate failure boundaries",
       test_candidate_failure_classes_and_exact_artifact_root},
      {"identity envelope and determinism",
       test_impact_ignores_identity_envelope_and_is_deterministic},
      {"impact policy levels",
       test_policy_classifies_soft_medium_and_hard_changes},
      {"full review hash and external cap",
       test_absent_baseline_caps_changes_but_hashes_full_review},
      {"double-read snapshot drift",
       test_double_read_detects_candidate_and_runtime_drift},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_authoring_review_workflow_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map authoring review workflow test failed: " << error.what()
              << '\n';
    return 1;
  }
  std::cout << tests.size()
            << " map authoring review workflow tests passed\n";
  return 0;
}
