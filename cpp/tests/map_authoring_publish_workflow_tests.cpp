#include <functional>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "amr/map_authoring_publish_workflow.hpp"

namespace {

constexpr const char* kCandidateId =
    "11111111-2222-4333-8444-555555555555";
constexpr const char* kActiveId =
    "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

amr::MapVersionMetadata candidate_metadata(const std::string& status) {
  amr::MapVersionMetadata value;
  value.map_version_id = kCandidateId;
  value.site_code = "SITE_DEMO";
  value.version = "0.2.0";
  value.name = "Candidate";
  value.status = status;
  value.source_sha256 = std::string(64U, 'a');
  value.compiler_version = amr::kMapCompilerVersion;
  value.manifest_sha256 = std::string(64U, 'b');
  value.artifacts = {"/artifacts/rmf", "/artifacts/vda", "/artifacts/ui",
                     "/artifacts/gazebo", "/artifacts/manifest"};
  return value;
}

amr::MapAuthoringReviewIdentity review_identity(
    const amr::MapVersionMetadata& value) {
  return {value.map_version_id, value.site_code, value.version, value.name,
          value.status, value.source_sha256, value.compiler_version,
          value.manifest_sha256};
}

amr::MapVersionMetadata active_metadata() {
  auto value = candidate_metadata("ARCHIVED");
  value.map_version_id = kActiveId;
  value.version = "0.1.0";
  value.name = "Active";
  value.source_sha256 = std::string(64U, 'c');
  value.manifest_sha256 = std::string(64U, 'd');
  return value;
}

amr::MapActiveCatalogIdentity expected_active() {
  const auto active = active_metadata();
  amr::MapActiveCatalogIdentity value;
  value.map_version_id = active.map_version_id;
  value.source_sha256 = active.source_sha256;
  value.manifest_sha256 = active.manifest_sha256;
  value.activation_generation = 7;
  return value;
}

amr::MapCatalogIdentity expected_published() {
  const auto active = active_metadata();
  return {active.map_version_id, active.source_sha256,
          active.manifest_sha256};
}

amr::MapAuthoringImpactReview impact_review() {
  const auto candidate = candidate_metadata("VALIDATED");
  const auto active = active_metadata();
  amr::MapAuthoringImpactReview review;
  review.policy = "mhs.map-impact/v1";
  review.level = amr::MapImpactLevel::Medium;
  review.impact_sha256 = std::string(64U, 'e');
  review.candidate = review_identity(candidate);
  review.baseline = amr::MapImpactBaseline{review_identity(active), 7};
  review.current_published = review_identity(active);
  review.publish_eligible = true;
  return review;
}

amr::MapAuthoringPublishOperations operations_for(
    amr::MapVersionMetadata& candidate, int& impact_calls,
    int& publish_calls) {
  amr::MapAuthoringPublishOperations operations;
  operations.find_candidate = [&candidate](const std::string& id) {
    return id == candidate.map_version_id
               ? std::optional<amr::MapVersionMetadata>{candidate}
               : std::nullopt;
  };
  operations.review_candidate =
      [&candidate](const std::string&, const std::string&,
                   const std::string&) {
        return amr::MapAuthoringCandidateReview{review_identity(candidate),
                                                "{}"};
      };
  operations.review_impact =
      [&impact_calls](const std::string&, const std::string&,
                      const std::string&) {
        ++impact_calls;
        return impact_review();
      };
  operations.publish_candidate =
      [&candidate, &publish_calls](
          const amr::MapBundleIdentity& target,
          const std::optional<amr::MapActiveCatalogIdentity>&,
          const std::optional<amr::MapCatalogIdentity>&) {
        ++publish_calls;
        expect(target.map_version_id == candidate.map_version_id &&
                   target.manifest_sha256 == candidate.manifest_sha256,
               "publish workflow lost strict candidate identity");
        if (candidate.status == "PUBLISHED") {
          return amr::MapImportResult{candidate.map_version_id, "PUBLISHED",
                                      true};
        }
        candidate.status = "PUBLISHED";
        return amr::MapImportResult{candidate.map_version_id, "PUBLISHED",
                                    false};
      };
  operations.find_active = [] {
    amr::MapRuntimeState runtime;
    runtime.active = active_metadata();
    runtime.generation = 7;
    return std::optional<amr::MapRuntimeState>{runtime};
  };
  return operations;
}

amr::MapAuthoringPublishConfirmation confirmation() {
  return {std::string(64U, 'e'), expected_active(), expected_published()};
}

void test_publishes_only_the_confirmed_impact_snapshot() {
  auto candidate = candidate_metadata("VALIDATED");
  int impact_calls = 0;
  int publish_calls = 0;
  const amr::MapAuthoringPublishWorkflow workflow(
      operations_for(candidate, impact_calls, publish_calls));
  const auto receipt = workflow.publish(
      kCandidateId, std::string(64U, 'a'), std::string(64U, 'b'),
      confirmation());
  expect(receipt.candidate.status == "PUBLISHED" &&
             receipt.impact_sha256 == std::string(64U, 'e') &&
             !receipt.idempotent_replay && receipt.active &&
             receipt.active->generation == 7 && impact_calls == 1 &&
             publish_calls == 1,
         "publish workflow did not bind publication to reviewed impact");
}

void test_rejects_stale_impact_and_runtime_or_catalog_fences() {
  {
    auto candidate = candidate_metadata("VALIDATED");
    int impact_calls = 0;
    int publish_calls = 0;
    const amr::MapAuthoringPublishWorkflow workflow(
        operations_for(candidate, impact_calls, publish_calls));
    auto stale = confirmation();
    stale.impact_sha256 = std::string(64U, 'f');
    bool rejected = false;
    try {
      static_cast<void>(workflow.publish(
          kCandidateId, std::string(64U, 'a'), std::string(64U, 'b'), stale));
    } catch (const amr::MapAuthoringImpactStale&) {
      rejected = true;
    }
    expect(rejected && publish_calls == 0,
           "stale impact hash reached catalog publication");
  }
  {
    auto candidate = candidate_metadata("VALIDATED");
    int impact_calls = 0;
    int publish_calls = 0;
    const amr::MapAuthoringPublishWorkflow workflow(
        operations_for(candidate, impact_calls, publish_calls));
    auto stale = confirmation();
    stale.expected_active->activation_generation = 8;
    bool rejected = false;
    try {
      static_cast<void>(workflow.publish(
          kCandidateId, std::string(64U, 'a'), std::string(64U, 'b'), stale));
    } catch (const amr::MapAuthoringRuntimePreconditionFailed&) {
      rejected = true;
    }
    expect(rejected && publish_calls == 0,
           "stale ACTIVE generation reached catalog publication");
  }
  {
    auto candidate = candidate_metadata("VALIDATED");
    int impact_calls = 0;
    int publish_calls = 0;
    const amr::MapAuthoringPublishWorkflow workflow(
        operations_for(candidate, impact_calls, publish_calls));
    auto stale = confirmation();
    stale.expected_published->manifest_sha256 = std::string(64U, '0');
    bool rejected = false;
    try {
      static_cast<void>(workflow.publish(
          kCandidateId, std::string(64U, 'a'), std::string(64U, 'b'), stale));
    } catch (const amr::MapAuthoringCatalogPreconditionFailed&) {
      rejected = true;
    }
    expect(rejected && publish_calls == 0,
           "stale PUBLISHED identity reached catalog publication");
  }
}

void test_exact_published_replay_skips_impact_and_cas() {
  auto candidate = candidate_metadata("PUBLISHED");
  int impact_calls = 0;
  int publish_calls = 0;
  auto operations = operations_for(candidate, impact_calls, publish_calls);
  operations.review_impact =
      [&impact_calls](const std::string&, const std::string&,
                      const std::string&) -> amr::MapAuthoringImpactReview {
    ++impact_calls;
    throw std::runtime_error("impact must not run for exact replay");
  };
  const amr::MapAuthoringPublishWorkflow workflow(std::move(operations));
  auto stale = confirmation();
  stale.expected_active->activation_generation = 999;
  const auto receipt = workflow.publish(
      kCandidateId, std::string(64U, 'a'), std::string(64U, 'b'), stale);
  expect(receipt.idempotent_replay && impact_calls == 0 && publish_calls == 1,
         "exact PUBLISHED replay was blocked by stale impact/CAS state");
}

void test_rejects_archived_candidate() {
  auto candidate = candidate_metadata("ARCHIVED");
  int impact_calls = 0;
  int publish_calls = 0;
  const amr::MapAuthoringPublishWorkflow workflow(
      operations_for(candidate, impact_calls, publish_calls));
  bool rejected = false;
  try {
    static_cast<void>(workflow.publish(
        kCandidateId, std::string(64U, 'a'), std::string(64U, 'b'),
        confirmation()));
  } catch (const amr::MapAuthoringPublishNotValidated&) {
    rejected = true;
  }
  expect(rejected && impact_calls == 0 && publish_calls == 0,
         "ARCHIVED candidate was republished");
}

void test_rejects_artifact_uri_drift_around_strict_review() {
  auto candidate = candidate_metadata("PUBLISHED");
  int impact_calls = 0;
  int publish_calls = 0;
  auto operations = operations_for(candidate, impact_calls, publish_calls);
  int reads = 0;
  operations.find_candidate = [&candidate, &reads](const std::string&) {
    ++reads;
    auto snapshot = candidate;
    if (reads > 1) {
      snapshot.artifacts.ui = "/tampered/ui-map.json";
    }
    return std::optional<amr::MapVersionMetadata>{snapshot};
  };
  const amr::MapAuthoringPublishWorkflow workflow(std::move(operations));
  bool rejected = false;
  try {
    static_cast<void>(workflow.publish(
        kCandidateId, std::string(64U, 'a'), std::string(64U, 'b'),
        confirmation()));
  } catch (const amr::MapAuthoringReviewSnapshotDrift&) {
    rejected = true;
  }
  expect(rejected && publish_calls == 0,
         "artifact URI drift bypassed exact replay strict review");
}

}  // namespace

int run_map_authoring_publish_workflow_tests() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"confirmed impact publication",
       test_publishes_only_the_confirmed_impact_snapshot},
      {"stale impact and CAS fences",
       test_rejects_stale_impact_and_runtime_or_catalog_fences},
      {"exact PUBLISHED replay",
       test_exact_published_replay_skips_impact_and_cas},
      {"ARCHIVED publication rejection", test_rejects_archived_candidate},
      {"artifact URI snapshot drift",
       test_rejects_artifact_uri_drift_around_strict_review},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_authoring_publish_workflow_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map authoring publish workflow test failed: "
              << error.what() << '\n';
    return 1;
  }
  std::cout << tests.size()
            << " map authoring publish workflow tests passed\n";
  return 0;
}
