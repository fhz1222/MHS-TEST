#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "amr/map_authoring_http_service.hpp"

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr const char* kVersionId = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
constexpr const char* kActiveVersionId =
    "11111111-2222-4333-8444-555555555555";
constexpr const char* kPublishedVersionId =
    "22222222-3333-4444-8555-666666666666";
constexpr const char* kCompiledSourceSha =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr const char* kCompiledManifestSha =
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
constexpr const char* kImpactSha =
    "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

std::string source_map() {
  const auto path =
      fs::path(AMR_SOURCE_ROOT) / "examples/maps/mvp-simple-map.json";
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("failed to open source map fixture");
  }
  std::ostringstream payload;
  payload << input.rdbuf();
  return payload.str();
}

amr::MapAuthoringVersion version_record(const std::string& canonical_source) {
  amr::MapAuthoringVersion version;
  version.map_version_id = kVersionId;
  version.site_code = "SITE_DEMO";
  version.version = "0.1.0";
  version.name = "MVP Simple Map";
  version.status = "DRAFT";
  version.source_sha256 = amr::sha256_hex(canonical_source);
  version.canonical_source = canonical_source;
  version.source_available = !canonical_source.empty();
  version.created_by = "map-authoring-tests";
  version.created_at = "2026-08-05T08:00:00Z";
  return version;
}

amr::MapAuthoringReviewIdentity review_identity(
    const std::string& map_version_id = kVersionId,
    const std::string& status = "VALIDATED") {
  return {map_version_id,
          "SITE_DEMO",
          "0.2.0",
          "Reviewed Map",
          status,
          kCompiledSourceSha,
          amr::kMapCompilerVersion,
          kCompiledManifestSha};
}

amr::MapAuthoringCandidateReview candidate_review() {
  return {review_identity(),
          R"JSON({"schemaVersion":"mhs.ui-map/v1","mapVersion":"0.2.0"})JSON"};
}

amr::MapAuthoringImpactReview impact_review() {
  amr::MapAuthoringImpactReview review;
  review.policy = "mhs.map-impact/v1";
  review.level = amr::MapImpactLevel::Medium;
  review.impact_sha256 = kImpactSha;
  review.candidate = review_identity();
  review.baseline = amr::MapImpactBaseline{
      review_identity(kActiveVersionId, "ARCHIVED"), 7};
  review.current_published =
      review_identity(kPublishedVersionId, "PUBLISHED");
  review.publish_eligible = true;
  review.summary.floors = {1, 1, 0, 0, 0};
  review.summary.waypoints = {2, 3, 1, 0, 0};
  review.summary.source_lanes = {1, 2, 1, 0, 0};
  review.summary.directed_lanes = {2, 4, 2, 0, 0};
  review.summary.locations = {1, 1, 0, 0, 0};
  review.summary.projection.changed = false;
  review.changes.push_back(amr::MapImpactChange{
      "WAYPOINT", "wp-3", "ADDED", amr::MapImpactLevel::Medium, {}});
  review.total_changes = 1;
  review.changes_truncated = false;
  return review;
}

Json response_json(const amr::HttpResponse& response) {
  expect(response.content_type == "application/json",
         "authoring endpoint did not return JSON");
  return Json::parse(response.body);
}

amr::HttpRequest post_request(const std::string& body,
                              const std::string& source_sha256,
                              const std::string& content_type =
                                  "application/json") {
  amr::HttpRequest request{"POST", "/api/v1/maps/versions", body};
  if (!content_type.empty()) {
    request.headers["content-type"] = content_type;
  }
  if (!source_sha256.empty()) {
    request.headers["x-map-source-sha256"] = source_sha256;
  }
  return request;
}

amr::MapAuthoringOperations empty_operations() {
  amr::MapAuthoringOperations operations;
  operations.persist_draft =
      [](const amr::UnifiedMap&, const std::string&, const std::string&) {
        return amr::MapImportResult{kVersionId, "DRAFT", false};
      };
  operations.list_versions = [] {
    return std::vector<amr::MapAuthoringVersion>{};
  };
  operations.find_version = [](const std::string&) {
    return std::optional<amr::MapAuthoringVersion>{};
  };
  operations.compile_version = [](const std::string& id,
                                  const std::string& sha) {
    return amr::MapAuthoringCompileReceipt{
        id, "SITE_DEMO", "0.1.0", "MVP Simple Map", "VALIDATED", sha,
        amr::kMapCompilerVersion, std::string(64U, 'a'), false};
  };
  operations.review_candidate =
      [](const std::string&, const std::string&, const std::string&) {
        return candidate_review();
      };
  operations.review_impact =
      [](const std::string&, const std::string&, const std::string&) {
        return impact_review();
      };
  operations.publish_version =
      [](const std::string&, const std::string&, const std::string&,
         const amr::MapAuthoringPublishConfirmation&) {
        return amr::MapAuthoringPublishReceipt{
            review_identity(kVersionId, "PUBLISHED"), kImpactSha, false,
            amr::MapImpactBaseline{
                review_identity(kActiveVersionId, "ARCHIVED"), 7}};
      };
  return operations;
}

void test_persists_valid_canonical_source_and_exact_replay() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(source_map());
  expect(parsed.valid(), "source fixture is invalid");
  const auto source_sha = amr::sha256_hex(parsed.canonical_source_json);
  int calls = 0;
  auto operations = empty_operations();
  operations.persist_draft =
      [&](const amr::UnifiedMap& map, const std::string& canonical_source,
          const std::string& source_sha256) {
        ++calls;
        expect(map.site.code == "SITE_DEMO" &&
                   map.map_version.version == "0.1.0",
               "persist callback lost map identity");
        expect(canonical_source == parsed.canonical_source_json &&
                   source_sha256 == source_sha,
               "persist callback did not receive canonical source identity");
        return amr::MapImportResult{
            kVersionId, calls == 3 ? "PUBLISHED" : "DRAFT", calls > 1};
      };
  const amr::MapAuthoringHttpService service("SITE_DEMO", operations);

  const auto first = service.handle_request(
      post_request(parsed.canonical_source_json, source_sha));
  const auto first_data = response_json(first).at("data");
  expect(first.status == 201 && first_data.at("status") == "DRAFT" &&
             first_data.at("sourceSha256") == source_sha &&
             first_data.at("idempotentReplay") == false &&
             first_data.at("mapVersionId") == kVersionId,
         "first persisted draft response is incomplete");

  const auto replay = service.handle_request(
      post_request(parsed.canonical_source_json, source_sha,
                   "Application/JSON; charset=\"UTF-8\""));
  expect(replay.status == 200 &&
             response_json(replay).at("data").at("idempotentReplay") == true &&
             calls == 2,
         "exact draft replay was not idempotent");

  const auto advanced_replay = service.handle_request(
      post_request(parsed.canonical_source_json, source_sha));
  const auto advanced_data = response_json(advanced_replay).at("data");
  expect(advanced_replay.status == 200 &&
             advanced_data.at("idempotentReplay") == true &&
             advanced_data.at("status") == "PUBLISHED" && calls == 3,
         "exact replay did not preserve an advanced lifecycle status");
}

void test_rejects_invalid_cross_site_and_stale_identity() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(source_map());
  expect(parsed.valid(), "source fixture is invalid");
  const auto source_sha = amr::sha256_hex(parsed.canonical_source_json);
  int persist_calls = 0;
  auto operations = empty_operations();
  operations.persist_draft =
      [&](const amr::UnifiedMap&, const std::string&, const std::string&) {
        ++persist_calls;
        return amr::MapImportResult{kVersionId, "DRAFT", false};
      };
  const amr::MapAuthoringHttpService service("SITE_DEMO", operations);

  const auto invalid = service.handle_request(post_request("{}", source_sha));
  expect(invalid.status == 422 &&
             response_json(invalid).at("error").at("code") ==
                 "MAP_SOURCE_INVALID" &&
             response_json(invalid)
                 .at("error")
                 .at("details")
                 .at("issues")
                 .is_array(),
         "invalid source did not return stable validation details");

  auto cross_site = Json::parse(parsed.canonical_source_json);
  cross_site.at("site").at("code") = "OTHER_SITE";
  const auto cross_parsed = amr::parse_and_validate_unified_map_json(
      cross_site.dump());
  const auto cross_sha = amr::sha256_hex(cross_parsed.canonical_source_json);
  const auto cross = service.handle_request(
      post_request(cross_parsed.canonical_source_json, cross_sha));
  const auto cross_json = response_json(cross);
  bool found_scope_issue = false;
  for (const auto& issue :
       cross_json.at("error").at("details").at("issues")) {
    found_scope_issue = found_scope_issue ||
                        issue.at("code") == "SITE_SCOPE_MISMATCH";
  }
  expect(cross.status == 422 && found_scope_issue,
         "cross-Site source was not fenced as a domain issue: " +
             std::to_string(cross.status) + " " + cross.body);

  const auto stale = service.handle_request(
      post_request(parsed.canonical_source_json, std::string(64U, '0')));
  expect(stale.status == 412 &&
             response_json(stale).at("error").at("code") ==
                 "SOURCE_IDENTITY_MISMATCH",
         "stale source identity was accepted");
  const auto missing_identity =
      service.handle_request(post_request(parsed.canonical_source_json, ""));
  expect(missing_identity.status == 400 && persist_calls == 0,
         "missing source identity reached persistence");
}

void test_lists_and_reopens_exact_persisted_source() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(source_map());
  expect(parsed.valid(), "source fixture is invalid");
  const auto full_record = version_record(parsed.canonical_source_json);
  auto summary_record = full_record;
  summary_record.canonical_source.clear();
  summary_record.source_available = true;

  auto operations = empty_operations();
  operations.list_versions = [summary_record] {
    return std::vector<amr::MapAuthoringVersion>{summary_record};
  };
  operations.find_version = [full_record](const std::string& identifier) {
    return identifier == kVersionId
               ? std::optional<amr::MapAuthoringVersion>{full_record}
               : std::nullopt;
  };
  const amr::MapAuthoringHttpService service("SITE_DEMO", operations);

  const auto list = service.handle_request(
      amr::HttpRequest{"GET", "/api/v1/maps/versions", ""});
  const auto items = response_json(list).at("data").at("items");
  expect(list.status == 200 && items.size() == 1U &&
             items.at(0).at("sourceAvailable") == true &&
             items.at(0).at("compilerVersion").is_null() &&
             items.at(0).at("manifestSha256").is_null() &&
             !items.at(0).contains("canonicalSource"),
         "catalog did not return a lightweight source-availability summary");

  const auto source = service.handle_request(amr::HttpRequest{
      "GET", std::string("/api/v1/maps/versions/") + kVersionId + "/source",
      ""});
  const auto source_data = response_json(source).at("data");
  expect(source.status == 200 &&
             source_data.at("canonicalSource") == parsed.canonical_source_json &&
             source_data.at("sourceSha256") ==
                 amr::sha256_hex(parsed.canonical_source_json),
         "persisted canonical source was not returned byte-for-byte");

  const auto uppercase_source = service.handle_request(amr::HttpRequest{
      "GET",
      "/api/v1/maps/versions/AAAAAAAA-BBBB-4CCC-8DDD-EEEEEEEEEEEE/source",
      ""});
  expect(uppercase_source.status == 200 &&
             response_json(uppercase_source).at("data").at("mapVersionId") ==
                 kVersionId,
         "uppercase UUID route was not normalized before lookup");

  const auto missing = service.handle_request(amr::HttpRequest{
      "GET",
      "/api/v1/maps/versions/11111111-2222-4333-8444-555555555555/source",
      ""});
  expect(missing.status == 404,
         "missing configured-Site map version did not return 404");
}

void test_fails_closed_at_authoring_boundaries() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(source_map());
  expect(parsed.valid(), "source fixture is invalid");
  const auto record = version_record(parsed.canonical_source_json);
  auto legacy = record;
  legacy.canonical_source.clear();
  legacy.source_available = false;

  auto operations = empty_operations();
  operations.persist_draft =
      [](const amr::UnifiedMap&, const std::string&, const std::string&)
          -> amr::MapImportResult {
        throw amr::MapAuthoringConflict("test conflict");
      };
  operations.find_version = [legacy](const std::string&) {
    return std::optional<amr::MapAuthoringVersion>{legacy};
  };
  const amr::MapAuthoringHttpService service("SITE_DEMO", operations);

  const auto source_sha = amr::sha256_hex(parsed.canonical_source_json);
  const auto conflict = service.handle_request(
      post_request(parsed.canonical_source_json, source_sha));
  expect(conflict.status == 409 &&
             response_json(conflict).at("error").at("code") ==
                 "MAP_VERSION_CONFLICT",
         "persistence conflict leaked or was misclassified");
  expect(service.handle_request(
             post_request(parsed.canonical_source_json, source_sha,
                          "text/plain"))
             .status == 415,
         "authoring endpoint accepted a non-JSON content type");
  expect(service.handle_request(amr::HttpRequest{
             "PUT", "/api/v1/maps/versions", ""})
             .status == 405,
         "version collection accepted an unsupported method");

  const auto unavailable = service.handle_request(amr::HttpRequest{
      "GET", std::string("/api/v1/maps/versions/") + kVersionId + "/source",
      ""});
  expect(unavailable.status == 409 &&
             response_json(unavailable).at("error").at("code") ==
                 "MAP_SOURCE_BYTES_UNAVAILABLE",
         "legacy source without exact canonical bytes did not fail closed");

  for (const auto& path : {
           "/api/v1/maps/activate",
           "/api/v1/maps/rollback",
       }) {
    expect(service.handle_request(amr::HttpRequest{"POST", path, ""}).status ==
               404,
           "authoring service exposed a forbidden lifecycle route: " +
               std::string(path));
  }
}

void test_compiles_persisted_draft_with_stable_error_mapping() {
  const auto parsed =
      amr::parse_and_validate_unified_map_json(source_map());
  expect(parsed.valid(), "source fixture is invalid");
  const auto source_sha = amr::sha256_hex(parsed.canonical_source_json);
  auto operations = empty_operations();
  int calls = 0;
  operations.compile_version = [&](const std::string& identifier,
                                   const std::string& expected_sha) {
    ++calls;
    expect(identifier == kVersionId && expected_sha == source_sha,
           "compile route lost normalized persisted identity");
    return amr::MapAuthoringCompileReceipt{
        kVersionId, "SITE_DEMO", "0.1.0", "MVP Simple Map",
        calls == 1 ? "VALIDATED" : "PUBLISHED", source_sha,
        amr::kMapCompilerVersion, std::string(64U, 'a'), calls > 1};
  };
  const amr::MapAuthoringHttpService service("SITE_DEMO", operations);
  const auto path = std::string("/api/v1/maps/versions/") + kVersionId +
                    "/compile";
  amr::HttpRequest request{"POST", path, ""};
  request.headers["x-map-source-sha256"] = source_sha;
  const auto compiled = service.handle_request(request);
  const auto data = response_json(compiled).at("data");
  expect(compiled.status == 200 && data.at("status") == "VALIDATED" &&
             data.at("mapName") == "MVP Simple Map" &&
             data.at("compilerVersion") == amr::kMapCompilerVersion &&
             !data.contains("manifestArtifactUri") && calls == 1,
         "compile receipt is incomplete or leaks an absolute URI");

  request.path =
      "/api/v1/maps/versions/AAAAAAAA-BBBB-4CCC-8DDD-EEEEEEEEEEEE/compile";
  const auto replay = service.handle_request(request);
  expect(replay.status == 200 &&
             response_json(replay).at("data").at("status") == "PUBLISHED" &&
             response_json(replay).at("data").at("idempotentReplay") == true,
         "compile replay did not normalize UUID and preserve lifecycle");

  auto failures = empty_operations();
  failures.compile_version = [](const std::string&, const std::string&)
      -> amr::MapAuthoringCompileReceipt {
    throw amr::MapAuthoringSourceUnavailable("legacy");
  };
  const amr::MapAuthoringHttpService failing("SITE_DEMO", failures);
  request.path = path;
  expect(failing.handle_request(request).status == 409,
         "source-unavailable compile did not return 409");
  failures.compile_version = [](const std::string&, const std::string&)
      -> amr::MapAuthoringCompileReceipt {
    amr::MapValidationResult validation;
    validation.issues.push_back(amr::MapValidationIssue{
        "REQUIRED_FIELD", "/site", amr::MapIssueSeverity::Error,
        "site is required"});
    throw amr::MapAuthoringPersistedSourceInvalid("invalid",
                                                   std::move(validation));
  };
  const amr::MapAuthoringHttpService invalid_source("SITE_DEMO", failures);
  const auto invalid_response = invalid_source.handle_request(request);
  expect(invalid_response.status == 422 &&
             response_json(invalid_response)
                     .at("error")
                     .at("details")
                     .at("issues")
                     .at(0)
                     .at("code") == "REQUIRED_FIELD",
         "persisted invalid source did not return stable validation issues");
  request.body = "{}";
  expect(failing.handle_request(request).status == 400,
         "compile route accepted a request body");
  request.body.clear();
  request.headers.clear();
  expect(failing.handle_request(request).status == 400,
         "compile route accepted a missing source precondition");
  expect(failing.handle_request(
             amr::HttpRequest{"GET", path, ""})
             .status == 405,
         "compile resource accepted GET");
}

void test_reviews_compiled_candidate_and_active_impact() {
  auto operations = empty_operations();
  int candidate_calls = 0;
  int impact_calls = 0;
  operations.review_candidate =
      [&](const std::string& identifier, const std::string& source_sha256,
          const std::string& manifest_sha256) {
        ++candidate_calls;
        expect(identifier == kVersionId &&
                   source_sha256 == kCompiledSourceSha &&
                   manifest_sha256 == kCompiledManifestSha,
               "candidate UI-map callback lost immutable identity");
        return candidate_review();
      };
  operations.review_impact =
      [&](const std::string& identifier, const std::string& source_sha256,
          const std::string& manifest_sha256) {
        ++impact_calls;
        expect(identifier == kVersionId &&
                   source_sha256 == kCompiledSourceSha &&
                   manifest_sha256 == kCompiledManifestSha,
               "candidate impact callback lost immutable identity");
        return impact_review();
      };
  const amr::MapAuthoringHttpService service("SITE_DEMO", operations);

  amr::HttpRequest request{
      "GET",
      "/api/v1/maps/versions/AAAAAAAA-BBBB-4CCC-8DDD-EEEEEEEEEEEE/ui-map",
      ""};
  request.headers["X-Map-Source-Sha256"] = kCompiledSourceSha;
  request.headers["X-Map-Manifest-Sha256"] = kCompiledManifestSha;
  const auto ui_response = service.handle_request(request);
  const auto ui = response_json(ui_response).at("data");
  expect(ui_response.status == 200 && candidate_calls == 1 &&
             ui.at("candidate").size() == 8U &&
             ui.at("candidate").at("mapVersionId") == kVersionId &&
             ui.at("candidate").at("status") == "VALIDATED" &&
             ui.at("uiMap").at("schemaVersion") == "mhs.ui-map/v1" &&
             !ui.at("candidate").contains("uiArtifactUri"),
         "candidate UI-map response violated the review contract");

  request.path = std::string("/api/v1/maps/versions/") + kVersionId +
                 "/impact";
  const auto impact_response = service.handle_request(request);
  const auto impact = response_json(impact_response).at("data");
  expect(impact_response.status == 200 && impact_calls == 1 &&
             impact.at("policyVersion") == "mhs.map-impact/v1" &&
             impact.at("level") == "MEDIUM" &&
             impact.at("candidate").at("mapVersionId") == kVersionId &&
             impact.at("baseline").at("mapVersionId") ==
                 kActiveVersionId &&
             impact.at("baseline").at("activationGeneration") == 7 &&
             impact.at("currentPublished").at("mapVersionId") ==
                 kPublishedVersionId &&
             impact.at("summary").at("waypoints").at("added") == 1 &&
             impact.at("summary").at("sourceLanes").at("after") == 2 &&
             impact.at("summary").at("projection").at("changed") == false &&
             impact.at("totalChanges") == 1 &&
             impact.at("changes").at(0).at("entityType") == "WAYPOINT" &&
             impact.at("changesTruncated") == false &&
             impact.at("impactSha256") == kImpactSha &&
             impact.at("publishEligible") == true,
         "candidate impact response violated the frozen schema");

  request.query = "baseMapVersionId=11111111-2222-4333-8444-555555555555";
  expect(service.handle_request(request).status == 400 && impact_calls == 1,
         "impact route accepted an unsupported explicit baseline");
  request.query.clear();
  request.headers.erase("X-Map-Manifest-Sha256");
  const auto missing_manifest = service.handle_request(request);
  expect(missing_manifest.status == 400 &&
             response_json(missing_manifest).at("error").at("code") ==
                 "MANIFEST_IDENTITY_REQUIRED" &&
             impact_calls == 1,
         "impact route accepted a missing manifest identity");

  auto source_failure_operations = empty_operations();
  source_failure_operations.review_candidate =
      [](const std::string&, const std::string&, const std::string&)
      -> amr::MapAuthoringCandidateReview {
    throw amr::MapAuthoringReviewSourcePreconditionFailed("source mismatch");
  };
  const amr::MapAuthoringHttpService source_failure(
      "SITE_DEMO", source_failure_operations);
  request.path = std::string("/api/v1/maps/versions/") + kVersionId +
                 "/ui-map";
  request.headers["X-Map-Manifest-Sha256"] = kCompiledManifestSha;
  const auto source_mismatch = source_failure.handle_request(request);
  expect(source_mismatch.status == 412 &&
             response_json(source_mismatch).at("error").at("code") ==
                 "SOURCE_IDENTITY_MISMATCH",
         "candidate source mismatch was misclassified");

  auto manifest_failure_operations = empty_operations();
  manifest_failure_operations.review_candidate =
      [](const std::string&, const std::string&, const std::string&)
      -> amr::MapAuthoringCandidateReview {
    throw amr::MapAuthoringReviewManifestPreconditionFailed(
        "opaque failure text");
  };
  const amr::MapAuthoringHttpService manifest_failure(
      "SITE_DEMO", manifest_failure_operations);
  const auto manifest_mismatch = manifest_failure.handle_request(request);
  expect(manifest_mismatch.status == 412 &&
             response_json(manifest_mismatch).at("error").at("code") ==
                 "MANIFEST_IDENTITY_MISMATCH",
         "candidate manifest mismatch depended on exception text");
}

void test_publishes_with_strict_confirmation_and_stable_errors() {
  const Json confirmation{
      {"impactSha256", kImpactSha},
      {"expectedActive",
       {{"mapVersionId", kActiveVersionId},
        {"sourceSha256", kCompiledSourceSha},
        {"manifestSha256", kCompiledManifestSha},
        {"activationGeneration", 7}}},
      {"expectedPublished",
       {{"mapVersionId", kPublishedVersionId},
        {"sourceSha256", kCompiledSourceSha},
        {"manifestSha256", kCompiledManifestSha}}}};
  auto operations = empty_operations();
  int publish_calls = 0;
  operations.publish_version =
      [&](const std::string& identifier, const std::string& source_sha256,
          const std::string& manifest_sha256,
          const amr::MapAuthoringPublishConfirmation& parsed) {
        ++publish_calls;
        expect(identifier == kVersionId &&
                   source_sha256 == kCompiledSourceSha &&
                   manifest_sha256 == kCompiledManifestSha &&
                   parsed.impact_sha256 == kImpactSha &&
                   parsed.expected_active &&
                   parsed.expected_active->map_version_id ==
                       kActiveVersionId &&
                   parsed.expected_active->activation_generation == 7 &&
                   parsed.expected_published &&
                   parsed.expected_published->map_version_id ==
                       kPublishedVersionId,
               "publish callback lost confirmation fences");
        return amr::MapAuthoringPublishReceipt{
            review_identity(kVersionId, "PUBLISHED"), kImpactSha, false,
            amr::MapImpactBaseline{
                review_identity(kActiveVersionId, "ARCHIVED"), 7}};
      };
  const amr::MapAuthoringHttpService service("SITE_DEMO", operations);

  const auto path = std::string("/api/v1/maps/versions/") + kVersionId +
                    "/publish";
  amr::HttpRequest request{"POST", path, confirmation.dump()};
  request.headers["content-type"] = "application/json; charset=utf-8";
  request.headers["x-map-source-sha256"] = kCompiledSourceSha;
  request.headers["x-map-manifest-sha256"] = kCompiledManifestSha;
  const auto response = service.handle_request(request);
  const auto receipt = response_json(response).at("data");
  expect(response.status == 200 && publish_calls == 1 &&
             receipt.at("candidate").at("status") == "PUBLISHED" &&
             receipt.at("impactSha256") == kImpactSha &&
             receipt.at("idempotentReplay") == false &&
             receipt.at("runtimeChanged") == false &&
             receipt.at("active").at("mapVersionId") == kActiveVersionId &&
             receipt.at("active").at("activationGeneration") == 7 &&
             !receipt.contains("publishedAt") &&
             !receipt.at("candidate").contains("manifestArtifactUri"),
         "publish receipt violated the frozen schema");

  auto unknown_field = confirmation;
  unknown_field["reason"] = "not part of the frozen request";
  request.body = unknown_field.dump();
  const auto unknown = service.handle_request(request);
  expect(unknown.status == 400 && publish_calls == 1 &&
             response_json(unknown).at("error").at("code") ==
                 "PUBLISH_CONFIRMATION_REQUIRED",
         "publish accepted an unknown confirmation field");

  request.body =
      std::string("{\"impactSha256\":\"") + kImpactSha +
      "\",\"impactSha256\":\"" + kImpactSha +
      "\",\"expectedActive\":null,\"expectedPublished\":null}";
  expect(service.handle_request(request).status == 400 &&
             publish_calls == 1,
         "publish accepted duplicate JSON keys");

  request.body = confirmation.dump();
  request.headers["content-type"] = "text/plain";
  expect(service.handle_request(request).status == 415 && publish_calls == 1,
         "publish accepted a non-JSON content type");
  request.headers["content-type"] = "application/json";
  request.body.assign(16U * 1024U + 1U, 'x');
  expect(service.handle_request(request).status == 413 && publish_calls == 1,
         "publish accepted a confirmation larger than 16 KiB");
  request.body = confirmation.dump();
  request.headers.erase("x-map-source-sha256");
  const auto missing_source = service.handle_request(request);
  expect(missing_source.status == 400 && publish_calls == 1 &&
             response_json(missing_source).at("error").at("code") ==
                 "SOURCE_IDENTITY_REQUIRED",
         "publish accepted a missing source identity");

  request.headers["x-map-source-sha256"] = kCompiledSourceSha;
  const auto expect_publish_error =
      [&](const std::function<void()>& failure, const int status,
          const std::string& code) {
        auto failed_operations = empty_operations();
        failed_operations.publish_version =
            [failure](const std::string&, const std::string&,
                      const std::string&,
                      const amr::MapAuthoringPublishConfirmation&)
            -> amr::MapAuthoringPublishReceipt {
          failure();
          throw std::runtime_error("failure callback unexpectedly returned");
        };
        const amr::MapAuthoringHttpService failed_service(
            "SITE_DEMO", failed_operations);
        const auto failed = failed_service.handle_request(request);
        expect(failed.status == status &&
                   response_json(failed).at("error").at("code") == code,
               "publish failure mapping changed for " + code + ": " +
                   std::to_string(failed.status) + " " + failed.body);
      };

  expect_publish_error(
      [] { throw amr::MapAuthoringReviewNotFound("missing"); }, 404,
      "MAP_VERSION_NOT_FOUND");
  expect_publish_error(
      [] { throw amr::MapAuthoringReviewNotCompiled("draft"); }, 409,
      "MAP_VERSION_NOT_COMPILED");
  expect_publish_error(
      [] { throw amr::MapAuthoringImpactStale("stale"); }, 412,
      "MAP_IMPACT_STALE");
  expect_publish_error(
      [] { throw amr::MapAuthoringRuntimePreconditionFailed("active"); },
      412, "MAP_RUNTIME_PRECONDITION_FAILED");
  expect_publish_error(
      [] { throw amr::MapAuthoringCatalogPreconditionFailed("published"); },
      412, "MAP_CATALOG_PRECONDITION_FAILED");
  expect_publish_error(
      [] { throw amr::MapAuthoringPublishNotValidated("archived"); }, 409,
      "MAP_VERSION_NOT_VALIDATED");
  expect_publish_error(
      [] { throw amr::MapAuthoringPublicationConflict("race"); }, 409,
      "MAP_PUBLICATION_CONFLICT");
  expect_publish_error(
      [] { throw amr::MapAuthoringReviewSnapshotDrift("drift"); }, 409,
      "MAP_SNAPSHOT_CHANGED");
  expect_publish_error(
      [] { throw amr::MapAuthoringReviewArtifactIntegrity("corrupt"); }, 500,
      "MAP_ARTIFACT_INTEGRITY_ERROR");
}

}  // namespace

int main() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"persist canonical source and replay",
       test_persists_valid_canonical_source_and_exact_replay},
      {"invalid, cross-Site, and stale identity fences",
       test_rejects_invalid_cross_site_and_stale_identity},
      {"catalog and exact source reopen",
       test_lists_and_reopens_exact_persisted_source},
      {"authoring lifecycle boundaries",
       test_fails_closed_at_authoring_boundaries},
      {"persisted source compilation",
       test_compiles_persisted_draft_with_stable_error_mapping},
      {"compiled candidate and ACTIVE impact review",
       test_reviews_compiled_candidate_and_active_impact},
      {"strict publication confirmation and errors",
       test_publishes_with_strict_confirmation_and_stable_errors},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_authoring_http_service_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map authoring HTTP service test failed: " << error.what()
              << '\n';
    return 1;
  }
  std::cout << tests.size() << " map authoring HTTP service tests passed\n";
  return 0;
}
