#include <chrono>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "amr/map_authoring_compile_workflow.hpp"
#include "amr/runtime_map.hpp"

namespace {

namespace fs = std::filesystem;

constexpr const char* kVersionId =
    "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";

void expect(bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

std::string fixture_source() {
  std::ifstream input(fs::path(AMR_SOURCE_ROOT) /
                      "examples/maps/mvp-simple-map.json",
                      std::ios::binary);
  if (!input) {
    throw std::runtime_error("cannot open map source fixture");
  }
  std::ostringstream payload;
  payload << input.rdbuf();
  return payload.str();
}

fs::path temporary_root(const std::string& role) {
  const auto root = fs::temp_directory_path() /
                    ("mhs-map-authoring-" + role + "-" +
                     std::to_string(
                         std::chrono::steady_clock::now()
                             .time_since_epoch()
                             .count()));
  fs::create_directory(root);
  return fs::canonical(root);
}

amr::MapAuthoringVersion persisted_version(const std::string& canonical) {
  amr::MapAuthoringVersion version;
  version.map_version_id = kVersionId;
  version.site_code = "SITE_DEMO";
  version.version = "0.1.0";
  version.name = "MVP simple topology";
  version.status = "DRAFT";
  version.source_sha256 = amr::sha256_hex(canonical);
  version.canonical_source = canonical;
  version.source_available = true;
  return version;
}

void test_compiles_persisted_source_and_replays_exact_artifacts() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(fixture_source());
  expect(parsed.valid(), "fixture is invalid");
  const auto persisted = persisted_version(parsed.canonical_source_json);
  const auto root = temporary_root("workflow");
  try {
    const amr::MapArtifactStore store(root);
    int transitions = 0;
    amr::MapArtifactUris first_uris;
    amr::MapAuthoringCompileOperations operations;
    operations.find_version = [persisted](const std::string& id) {
      return id == kVersionId
                 ? std::optional<amr::MapAuthoringVersion>{persisted}
                 : std::nullopt;
    };
    operations.mark_validated =
        [&](const std::string& id, const std::string& sha,
            const amr::MapArtifactUris& uris) {
          ++transitions;
          expect(id == kVersionId && sha == persisted.source_sha256,
                 "workflow lost persisted identity");
          if (transitions == 1) {
            first_uris = uris;
          } else {
            expect(uris.manifest == first_uris.manifest,
                   "artifact replay changed deterministic URI");
          }
          return amr::MapImportResult{kVersionId, "VALIDATED",
                                      transitions > 1};
        };
    const amr::MapAuthoringCompileWorkflow workflow("SITE_DEMO", store,
                                                     operations);

    const auto first = workflow.compile(kVersionId, persisted.source_sha256);
    const auto replay = workflow.compile(kVersionId, persisted.source_sha256);
    expect(first.status == "VALIDATED" && !first.idempotent_replay &&
               replay.idempotent_replay &&
               first.manifest_sha256 == replay.manifest_sha256 &&
               first.name == persisted.name,
           "compile workflow receipt is not idempotent and complete");
    const auto bundle = amr::load_runtime_map_bundle(first_uris.manifest);
    expect(bundle.source_sha256 == persisted.source_sha256 &&
               bundle.site_code == persisted.site_code &&
               bundle.map_version == persisted.version,
           "strict runtime bundle verification lost source identity");
  } catch (...) {
    fs::remove_all(root);
    throw;
  }
  fs::remove_all(root);
}

void test_store_fails_closed_on_conflict_and_symlink_parent() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(fixture_source());
  expect(parsed.valid(), "fixture is invalid");
  const auto artifacts = amr::compile_unified_map(*parsed.map);
  const auto sha = amr::sha256_hex(parsed.canonical_source_json);
  const auto root = temporary_root("store");
  const auto outside = temporary_root("outside");
  try {
    const amr::MapArtifactStore store(root);
    const auto first = store.publish(kVersionId, sha, artifacts);
    const auto replay = store.publish(kVersionId, sha, artifacts);
    expect(!first.idempotent_replay && replay.idempotent_replay,
           "artifact store did not distinguish first write from replay");

    auto different = artifacts;
    different.ui_map_json += "\n";
    bool conflict = false;
    try {
      static_cast<void>(store.publish(kVersionId, sha, different));
    } catch (const amr::MapArtifactConflict&) {
      conflict = true;
    }
    expect(conflict, "artifact store accepted different existing content");

    const std::string second_id =
        "11111111-2222-4333-8444-555555555555";
    fs::create_directory_symlink(outside, root / second_id);
    bool symlink_rejected = false;
    try {
      static_cast<void>(store.publish(second_id, sha, artifacts));
    } catch (const amr::MapArtifactConflict&) {
      symlink_rejected = true;
    }
    expect(symlink_rejected && fs::is_empty(outside),
           "artifact store followed a symlink parent before rejecting it");

    const std::string concurrent_id =
        "22222222-3333-4444-8555-666666666666";
    std::atomic<int> first_writes{0};
    std::atomic<int> replays{0};
    std::atomic<int> failures{0};
    const auto publish = [&] {
      try {
        const auto result = store.publish(concurrent_id, sha, artifacts);
        (result.idempotent_replay ? replays : first_writes).fetch_add(1);
      } catch (...) {
        failures.fetch_add(1);
      }
    };
    std::thread left(publish);
    std::thread right(publish);
    left.join();
    right.join();
    expect(first_writes == 1 && replays == 1 && failures == 0,
           "concurrent identical writers did not converge to one exact directory");
  } catch (...) {
    fs::remove_all(root);
    fs::remove_all(outside);
    throw;
  }
  fs::remove_all(root);
  fs::remove_all(outside);
}

void test_workflow_rejects_unavailable_stale_and_invalid_source() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(fixture_source());
  auto persisted = persisted_version(parsed.canonical_source_json);
  const auto root = temporary_root("boundaries");
  try {
    const amr::MapArtifactStore store(root);
    amr::MapAuthoringCompileOperations operations;
    operations.find_version = [&persisted](const std::string&) {
      return std::optional<amr::MapAuthoringVersion>{persisted};
    };
    operations.mark_validated =
        [](const std::string&, const std::string&,
           const amr::MapArtifactUris&) -> amr::MapImportResult {
      throw std::runtime_error("transition must not run");
    };
    const amr::MapAuthoringCompileWorkflow workflow("SITE_DEMO", store,
                                                     operations);

    bool stale = false;
    try {
      static_cast<void>(workflow.compile(kVersionId, std::string(64U, '0')));
    } catch (const amr::MapAuthoringPreconditionFailed&) {
      stale = true;
    }
    persisted.source_available = false;
    persisted.canonical_source.clear();
    bool unavailable = false;
    try {
      static_cast<void>(workflow.compile(kVersionId, persisted.source_sha256));
    } catch (const amr::MapAuthoringSourceUnavailable&) {
      unavailable = true;
    }
    persisted.source_available = true;
    persisted.canonical_source = "{}";
    persisted.source_sha256 = amr::sha256_hex(persisted.canonical_source);
    bool invalid = false;
    try {
      static_cast<void>(workflow.compile(kVersionId, persisted.source_sha256));
    } catch (const amr::MapAuthoringPersistedSourceInvalid&) {
      invalid = true;
    }
    expect(stale && unavailable && invalid,
           "workflow did not classify source boundary failures");
  } catch (...) {
    fs::remove_all(root);
    throw;
  }
  fs::remove_all(root);
}

void test_transition_failure_leaves_replayable_artifacts() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(fixture_source());
  const auto persisted = persisted_version(parsed.canonical_source_json);
  const auto root = temporary_root("transition-retry");
  try {
    const amr::MapArtifactStore store(root);
    int attempts = 0;
    std::string manifest_path;
    amr::MapAuthoringCompileOperations operations;
    operations.find_version = [persisted](const std::string&) {
      return std::optional<amr::MapAuthoringVersion>{persisted};
    };
    operations.mark_validated =
        [&](const std::string&, const std::string&,
            const amr::MapArtifactUris& uris) {
          ++attempts;
          manifest_path = uris.manifest;
          if (attempts == 1) {
            throw std::runtime_error("injected database failure");
          }
          return amr::MapImportResult{kVersionId, "VALIDATED", false};
        };
    const amr::MapAuthoringCompileWorkflow workflow("SITE_DEMO", store,
                                                     operations);
    bool failed = false;
    try {
      static_cast<void>(workflow.compile(kVersionId, persisted.source_sha256));
    } catch (const std::runtime_error&) {
      failed = true;
    }
    expect(failed && fs::is_regular_file(manifest_path),
           "database failure removed already-published exact artifacts");
    const auto recovered =
        workflow.compile(kVersionId, persisted.source_sha256);
    expect(recovered.status == "VALIDATED" && attempts == 2,
           "retry did not reuse artifacts and finish the DB transition");
  } catch (...) {
    fs::remove_all(root);
    throw;
  }
  fs::remove_all(root);
}

}  // namespace

int run_map_authoring_compile_workflow_tests() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"compile and exact replay",
       test_compiles_persisted_source_and_replays_exact_artifacts},
      {"artifact conflict and symlink fence",
       test_store_fails_closed_on_conflict_and_symlink_parent},
      {"persisted source boundaries",
       test_workflow_rejects_unavailable_stale_and_invalid_source},
      {"database transition retry",
       test_transition_failure_leaves_replayable_artifacts},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_authoring_compile_workflow_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map authoring compile workflow test failed: " << error.what()
              << '\n';
    return 1;
  }
  std::cout << tests.size()
            << " map authoring compile workflow tests passed\n";
  return 0;
}
