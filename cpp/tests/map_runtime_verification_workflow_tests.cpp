#include <nlohmann/json.hpp>

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "amr/map_runtime_verification_workflow.hpp"

namespace {

using Json = nlohmann::json;
using Failure = amr::MapRuntimeVerificationProbeFailure;

constexpr const char* kMapVersionId =
    "11111111-2222-4333-8444-555555555555";

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

amr::MapRuntimeState expected_runtime() {
  amr::MapVersionMetadata active;
  active.map_version_id = kMapVersionId;
  active.site_code = "SITE_DEMO";
  active.version = "0.2.0";
  active.status = "PUBLISHED";
  active.source_sha256 = std::string(64U, 'a');
  active.compiler_version = amr::kMapCompilerVersion;
  active.manifest_sha256 = std::string(64U, 'b');
  return amr::MapRuntimeState{std::move(active), std::nullopt, 8};
}

Json runtime_data(const amr::MapRuntimeState& runtime) {
  return Json{{"mapVersionId", runtime.active.map_version_id},
              {"siteCode", runtime.active.site_code},
              {"mapVersion", runtime.active.version},
              {"status", runtime.active.status},
              {"sourceSha256", runtime.active.source_sha256},
              {"compilerVersion", runtime.active.compiler_version},
              {"manifestSha256", runtime.active.manifest_sha256},
              {"activationGeneration", runtime.generation},
              {"uiMapUrl", "/api/v1/maps/current/ui-map"}};
}

amr::HttpClientResponse success_response(Json data) {
  return amr::HttpClientResponse{
      200,
      Json{{"success", true},
           {"data", std::move(data)},
           {"error", nullptr},
           {"requestId", "req_map_cpp"}}
          .dump(),
      {}};
}

std::pair<amr::HttpClientResponse, amr::HttpClientResponse> responses(
    const amr::MapRuntimeState& runtime) {
  auto current = runtime_data(runtime);
  auto health = current;
  health["service"] = "map-service";
  health["health"] = "ok";
  health["activeMapLoaded"] = true;
  return {success_response(std::move(health)),
          success_response(std::move(current))};
}

void mutate_data(amr::HttpClientResponse& response,
                 const std::function<void(Json&)>& mutation) {
  auto body = Json::parse(response.body);
  mutation(body.at("data"));
  response.body = body.dump();
}

template <typename Operation>
void expect_failure(Operation operation, const Failure expected_failure,
                    const std::string& reason) {
  try {
    operation();
  } catch (const amr::MapRuntimeVerificationProbeFailed& error) {
    expect(error.failure() == expected_failure,
           reason + " returned the wrong stable failure");
    expect(std::string(error.code()) ==
               amr::map_runtime_verification_probe_failure_code(
                   expected_failure),
           reason + " returned an inconsistent error code");
    return;
  } catch (const std::exception& error) {
    throw std::runtime_error(reason + " escaped as a non-probe failure: " +
                             error.what());
  }
  throw std::runtime_error("probe accepted " + reason);
}

void test_accepts_exact_real_map_service_shape() {
  const auto expected = expected_runtime();
  const auto [health, current] = responses(expected);
  const amr::MapRuntimeVerificationWorkflow workflow;
  const auto observed =
      workflow.verify(expected, "map-service-SITE_DEMO-01", health, current);
  expect(observed.site_code == expected.active.site_code &&
             observed.map_version_id == expected.active.map_version_id &&
             observed.version == expected.active.version &&
             observed.source_sha256 == expected.active.source_sha256 &&
             observed.compiler_version == expected.active.compiler_version &&
             observed.manifest_sha256 == expected.active.manifest_sha256 &&
             observed.activation_generation == expected.generation,
         "valid probe lost the exact loaded runtime identity");
}

void test_rejects_malformed_non_200_and_non_exact_envelopes() {
  const auto expected = expected_runtime();
  const amr::MapRuntimeVerificationWorkflow workflow;

  {
    auto [health, current] = responses(expected);
    health.status = 503;
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::UnexpectedHttpStatus, "non-200 health response");
  }
  {
    auto [health, current] = responses(expected);
    health.body = "{definitely-not-json";
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::MalformedResponse, "malformed health JSON");
  }
  {
    auto [health, current] = responses(expected);
    auto envelope = Json::parse(current.body);
    envelope["unknown"] = true;
    current.body = envelope.dump();
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::InvalidEnvelope, "unknown success-envelope field");
  }
  {
    auto [health, current] = responses(expected);
    mutate_data(current, [](Json& data) { data["unknown"] = true; });
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::InvalidEnvelope, "unknown current data field");
  }
  {
    auto [health, current] = responses(expected);
    current.body.insert(1U, "\"success\":false,");
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::MalformedResponse, "duplicate JSON key");
  }
}

void test_rejects_old_or_non_integer_generation_and_invalid_inputs() {
  const auto expected = expected_runtime();
  const amr::MapRuntimeVerificationWorkflow workflow;
  {
    auto [health, current] = responses(expected);
    mutate_data(health,
                [](Json& data) { data["activationGeneration"] = 7; });
    mutate_data(current,
                [](Json& data) { data["activationGeneration"] = 7; });
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::ExpectedIdentityMismatch, "old activation generation");
  }
  {
    auto [health, current] = responses(expected);
    mutate_data(health,
                [](Json& data) { data["activationGeneration"] = 8.0; });
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::InvalidObservedIdentity, "floating activation generation");
  }
  {
    auto invalid_expected = expected;
    invalid_expected.generation = 0;
    const auto [health, current] = responses(expected);
    expect_failure(
        [&] {
          workflow.verify(invalid_expected, "instance-01", health, current);
        },
        Failure::InvalidExpectedRuntime, "non-positive expected generation");
    expect_failure(
        [&] { workflow.verify(expected, "", health, current); },
        Failure::InvalidMapServiceInstance, "empty Map Service instance ID");
  }
}

void test_rejects_sha_site_and_uuid_drift() {
  const auto expected = expected_runtime();
  const amr::MapRuntimeVerificationWorkflow workflow;
  const auto verify_both = [&](const std::function<void(Json&)>& mutation,
                               const Failure failure,
                               const std::string& reason) {
    auto [health, current] = responses(expected);
    mutate_data(health, mutation);
    mutate_data(current, mutation);
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        failure, reason);
  };

  verify_both(
      [](Json& data) { data["sourceSha256"] = std::string(64U, 'A'); },
      Failure::InvalidObservedIdentity, "uppercase source SHA");
  verify_both(
      [](Json& data) { data["manifestSha256"] = std::string(64U, 'c'); },
      Failure::ExpectedIdentityMismatch, "manifest SHA drift");
  verify_both([](Json& data) { data["siteCode"] = "SITE_OTHER"; },
              Failure::ExpectedIdentityMismatch, "cross-Site identity");
  verify_both(
      [](Json& data) {
        data["mapVersionId"] = "AAAAAAAA-BBBB-4CCC-8DDD-EEEEEEEEEEEE";
      },
      Failure::InvalidObservedIdentity, "uppercase UUID");
  verify_both(
      [](Json& data) {
        data["mapVersionId"] = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
      },
      Failure::ExpectedIdentityMismatch, "map version UUID drift");
}

void test_rejects_unhealthy_and_cross_endpoint_identity() {
  const auto expected = expected_runtime();
  const amr::MapRuntimeVerificationWorkflow workflow;
  {
    auto [health, current] = responses(expected);
    mutate_data(health, [](Json& data) {
      data["health"] = "degraded";
      data["activeMapLoaded"] = false;
    });
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::MapServiceUnhealthy, "unhealthy Map Service");
  }
  {
    auto [health, current] = responses(expected);
    mutate_data(current, [](Json& data) {
      data["sourceSha256"] = std::string(64U, 'c');
    });
    expect_failure(
        [&] { workflow.verify(expected, "instance-01", health, current); },
        Failure::EndpointIdentityMismatch,
        "health/current identity disagreement");
  }
}

void test_failure_does_not_echo_untrusted_response() {
  const auto expected = expected_runtime();
  auto [health, current] = responses(expected);
  const std::string secret = "secret-body-value";
  health.body = secret;
  const amr::MapRuntimeVerificationWorkflow workflow;
  try {
    workflow.verify(expected, "instance-01", health, current);
  } catch (const amr::MapRuntimeVerificationProbeFailed& error) {
    const std::string message = error.what();
    expect(message.find(secret) == std::string::npos &&
               message.find("/healthz") == std::string::npos &&
               message.find("/api/v1/maps/current") == std::string::npos,
           "probe failure leaked body or endpoint details");
    return;
  }
  throw std::runtime_error("malformed secret body was accepted");
}

}  // namespace

int main() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"exact real Map Service shape",
       test_accepts_exact_real_map_service_shape},
      {"strict response and envelope parsing",
       test_rejects_malformed_non_200_and_non_exact_envelopes},
      {"strict generation and input validation",
       test_rejects_old_or_non_integer_generation_and_invalid_inputs},
      {"SHA Site and UUID mismatch", test_rejects_sha_site_and_uuid_drift},
      {"health and cross-endpoint mismatch",
       test_rejects_unhealthy_and_cross_endpoint_identity},
      {"safe failure details", test_failure_does_not_echo_untrusted_response},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_runtime_verification_workflow_tests::" << name
                << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map runtime verification workflow test failed: "
              << error.what() << '\n';
    return 1;
  }
  std::cout << tests.size()
            << " map runtime verification workflow tests passed\n";
  return 0;
}
