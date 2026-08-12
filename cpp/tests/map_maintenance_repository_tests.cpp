#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "amr/map_compiler.hpp"
#include "amr/postgres_repository.hpp"

namespace {

constexpr const char* kSiteId =
    "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
constexpr const char* kWindowId =
    "11111111-2222-4333-8444-555555555555";
constexpr const char* kOtherWindowId =
    "22222222-3333-4444-8555-666666666666";
constexpr const char* kMapVersionId =
    "33333333-4444-4555-8666-777777777777";
constexpr const char* kCommandId =
    "44444444-5555-4666-8777-888888888888";
constexpr const char* kVerificationId =
    "66666666-7777-4888-8999-aaaaaaaaaaaa";
constexpr const char* kRequestSha =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr const char* kOtherRequestSha =
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
constexpr const char* kSourceSha =
    "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
constexpr const char* kManifestSha =
    "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";

void expect(const bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

amr::SqlRow row(
    std::initializer_list<std::pair<const std::string, std::string>> columns) {
  amr::SqlRow result;
  result.columns = columns;
  return result;
}

amr::SqlRow window_row(const bool closed = false,
                       const std::string& request_sha = {}) {
  auto result = row({
      {"window_id", kWindowId},
      {"site_code", "SITE_DEMO"},
      {"status", closed ? "CLOSED" : "OPEN"},
      {"opened_by", "operator"},
      {"open_reason", "scheduled rollout"},
      {"change_reference", "CHG-7"},
      {"opened_at", "2026-08-07T01:02:03.000000Z"},
      {"closed_by", closed ? "operator" : ""},
      {"close_reason", closed ? "three anchors verified" : ""},
      {"verification_reference", closed ? "RUNBOOK-7" : ""},
      {"closed_at", closed ? "2026-08-07T02:03:04.000000Z" : ""},
      {"admission_paused", closed ? "f" : "t"},
  });
  if (!request_sha.empty()) {
    result.columns["request_sha256"] = request_sha;
  }
  return result;
}

amr::SqlRow activation_command_row(
    const std::string& request_sha = kRequestSha) {
  return row({
      {"command_id", kCommandId},
      {"window_id", kWindowId},
      {"site_code", "SITE_DEMO"},
      {"operation", "ACTIVATE"},
      {"target_map_version_id", kMapVersionId},
      {"target_source_sha256", kSourceSha},
      {"target_manifest_sha256", kManifestSha},
      {"previous_map_version_id", ""},
      {"activation_event_id", "55555555-6666-4777-8888-999999999999"},
      {"activation_generation", "9"},
      {"executed_by", "operator"},
      {"reason", "approved rollout"},
      {"approval_reference", "CAB-42"},
      {"request_sha256", request_sha},
      {"runtime_changed", "t"},
      {"executed_at", "2026-08-07T04:05:06.000000Z"},
  });
}

amr::SqlRow runtime_verification_row(
    const std::string& request_sha = kRequestSha) {
  return row({
      {"verification_id", kVerificationId},
      {"window_id", kWindowId},
      {"activation_command_id", kCommandId},
      {"site_code", "SITE_DEMO"},
      {"expected_map_version_id", kMapVersionId},
      {"expected_source_sha256", kSourceSha},
      {"expected_manifest_sha256", kManifestSha},
      {"expected_activation_generation", "9"},
      {"observed_map_version_id", kMapVersionId},
      {"observed_map_version", "1.0.0"},
      {"observed_source_sha256", kSourceSha},
      {"observed_compiler_version", amr::kMapCompilerVersion},
      {"observed_manifest_sha256", kManifestSha},
      {"observed_activation_generation", "9"},
      {"map_service_instance_id", "map-service-primary"},
      {"verified_by", "operator"},
      {"reason", "three anchors verified"},
      {"adapter_evidence_reference", "RUNBOOK-ADAPTER-7"},
      {"request_sha256", request_sha},
      {"verified_at", "2026-08-07T05:06:07.000000Z"},
      {"freshness_max_age_seconds", "300"},
      {"fresh_until", "2026-08-07T05:11:07.000000Z"},
      {"fresh", "t"},
  });
}

class ScriptedSqlExecutor final : public amr::SqlExecutor {
 public:
  std::vector<amr::SqlStatement> transaction_calls;
  std::vector<amr::SqlStatement> execute_calls;
  std::vector<amr::SqlStatement> query_one_calls;
  std::vector<amr::SqlStatement> query_calls;
  std::map<std::string, amr::SqlRow> one_rows;
  std::map<std::string, std::vector<amr::SqlRow>> rows;

  void run_in_transaction(
      const std::function<void()>& operation) override {
    transaction_calls.push_back({"transaction.begin", "BEGIN", {}});
    try {
      operation();
      transaction_calls.push_back({"transaction.commit", "COMMIT", {}});
    } catch (...) {
      transaction_calls.push_back({"transaction.rollback", "ROLLBACK", {}});
      throw;
    }
  }

  void execute(const amr::SqlStatement& statement) override {
    execute_calls.push_back(statement);
  }

  std::optional<amr::SqlRow> query_one(
      const amr::SqlStatement& statement) override {
    query_one_calls.push_back(statement);
    const auto found = one_rows.find(statement.name);
    if (found == one_rows.end()) {
      return std::nullopt;
    }
    return found->second;
  }

  std::vector<amr::SqlRow> query(
      const amr::SqlStatement& statement) override {
    query_calls.push_back(statement);
    const auto found = rows.find(statement.name);
    if (found == rows.end()) {
      return {};
    }
    return found->second;
  }
};

bool called(const std::vector<amr::SqlStatement>& calls,
            const std::string& name) {
  for (const auto& call : calls) {
    if (call.name == name) {
      return true;
    }
  }
  return false;
}

const amr::SqlStatement& call(const std::vector<amr::SqlStatement>& calls,
                              const std::string& name) {
  for (const auto& candidate : calls) {
    if (candidate.name == name) {
      return candidate;
    }
  }
  throw std::runtime_error("missing SQL call: " + name);
}

template <typename Error, typename Operation>
void expect_throws(Operation operation, const std::string& context) {
  try {
    operation();
  } catch (const Error&) {
    return;
  }
  throw std::runtime_error(context);
}

std::shared_ptr<ScriptedSqlExecutor> base_transaction_sql() {
  auto sql = std::make_shared<ScriptedSqlExecutor>();
  sql->one_rows["maps.maintenance.lock_site"] =
      row({{"site_id", kSiteId}});
  return sql;
}

void test_open_success_replay_conflict_and_rollback() {
  {
    auto sql = base_transaction_sql();
    amr::PostgresMapRepository repository(sql);
    const std::string nul_reason("scheduled\0rollout", 17);
    expect_throws<std::invalid_argument>(
        [&] {
          repository.open_maintenance_window(
              "SITE_DEMO", "operator", nul_reason, "CHG-7", "open-key",
              kRequestSha);
        },
        "repository accepted an embedded NUL in maintenance audit text");
    expect(sql->transaction_calls.empty(),
           "invalid maintenance audit text entered a transaction");
  }

  {
    auto sql = base_transaction_sql();
    sql->one_rows["maps.maintenance.insert_window"] = window_row();
    amr::PostgresMapRepository repository(sql);
    const auto result = repository.open_maintenance_window(
        "SITE_DEMO", "operator", "scheduled rollout", "CHG-7",
        "open-key", kRequestSha);
    const auto& insert =
        call(sql->query_one_calls, "maps.maintenance.insert_window");
    expect(!result.idempotent_replay && result.admission_paused &&
               result.window.status == "OPEN" &&
               insert.params ==
                   std::vector<std::string>({
                       kSiteId, "operator", "scheduled rollout", "CHG-7",
                       "open-key", kRequestSha}) &&
               called(sql->transaction_calls, "transaction.commit"),
           "maintenance open did not atomically persist exact inputs");
  }

  {
    auto sql = base_transaction_sql();
    sql->one_rows["maps.maintenance.find_open_replay"] =
        window_row(true, kRequestSha);
    amr::PostgresMapRepository repository(sql);
    const auto result = repository.open_maintenance_window(
        "SITE_DEMO", "operator", "scheduled rollout", "CHG-7",
        "open-key", kRequestSha);
    expect(result.idempotent_replay && !result.admission_paused &&
               result.window.status == "CLOSED" &&
               result.window.verification_reference == "RUNBOOK-7" &&
               !called(sql->query_one_calls,
                       "maps.maintenance.lock_open_window") &&
               !called(sql->query_one_calls,
                       "maps.maintenance.insert_window"),
           "open replay did not return the current CLOSED window state");
  }

  {
    auto sql = base_transaction_sql();
    auto replay = window_row(true, kRequestSha);
    replay.columns["admission_paused"] = "t";
    sql->one_rows["maps.maintenance.find_open_replay"] = replay;
    amr::PostgresMapRepository repository(sql);
    const auto result = repository.open_maintenance_window(
        "SITE_DEMO", "operator", "scheduled rollout", "CHG-7",
        "open-key", kRequestSha);
    expect(result.idempotent_replay && result.admission_paused &&
               result.window.status == "CLOSED",
           "old open replay ignored a newer OPEN Site window");
  }

  {
    auto sql = base_transaction_sql();
    sql->one_rows["maps.maintenance.find_open_replay"] =
        window_row(false, kOtherRequestSha);
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceIdempotencyConflict>(
        [&] {
          repository.open_maintenance_window(
              "SITE_DEMO", "operator", "changed reason", "CHG-7",
              "open-key", kRequestSha);
        },
        "open idempotency drift was accepted");
    expect(called(sql->transaction_calls, "transaction.rollback") &&
               !called(sql->query_one_calls,
                       "maps.maintenance.insert_window"),
           "open idempotency conflict did not roll back");
  }

  {
    auto sql = base_transaction_sql();
    sql->one_rows["maps.maintenance.lock_open_window"] =
        row({{"window_id", kOtherWindowId}});
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceWindowConflict>(
        [&] {
          repository.open_maintenance_window(
              "SITE_DEMO", "operator", "scheduled rollout", "CHG-7",
              "new-key", kRequestSha);
        },
        "second OPEN window was accepted");
    expect(called(sql->transaction_calls, "transaction.rollback"),
           "second OPEN conflict did not roll back");
  }

  {
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceWindowNotFound>(
        [&] {
          repository.open_maintenance_window(
              "MISSING", "operator", "scheduled rollout", "CHG-7",
              "open-key", kRequestSha);
        },
        "open accepted an unknown Site");
    expect(called(sql->transaction_calls, "transaction.rollback"),
           "unknown Site open did not roll back");
  }
}

amr::MapActiveCatalogIdentity active_identity() {
  amr::MapActiveCatalogIdentity result;
  result.map_version_id = kMapVersionId;
  result.source_sha256 = kSourceSha;
  result.manifest_sha256 = kManifestSha;
  result.activation_generation = 9;
  return result;
}

amr::MapRuntimeVerificationRequest runtime_verification_request() {
  amr::MapRuntimeVerificationRequest request;
  request.window_id = kWindowId;
  request.activation_command_id = kCommandId;
  request.expected_active = active_identity();
  request.observed.site_code = "SITE_DEMO";
  request.observed.map_version_id = kMapVersionId;
  request.observed.version = "1.0.0";
  request.observed.source_sha256 = kSourceSha;
  request.observed.compiler_version = amr::kMapCompilerVersion;
  request.observed.manifest_sha256 = kManifestSha;
  request.observed.activation_generation = 9;
  request.map_service_instance_id = "map-service-primary";
  request.verified_by = "operator";
  request.reason = "three anchors verified";
  request.adapter_evidence_reference = "RUNBOOK-ADAPTER-7";
  request.idempotency_key = "verify-key";
  request.request_sha256 = kRequestSha;
  return request;
}

void prepare_runtime_verification_record(
    const std::shared_ptr<ScriptedSqlExecutor>& sql) {
  sql->one_rows["maps.runtime_verification.lock_site"] =
      row({{"site_id", kSiteId}});
  sql->one_rows["maps.runtime_verification.lock_window"] =
      row({{"window_id", kWindowId}, {"status", "OPEN"}});
  sql->one_rows["maps.runtime_verification.lock_active"] = row({
      {"site_code", "SITE_DEMO"},
      {"map_version_id", kMapVersionId},
      {"map_version", "1.0.0"},
      {"source_sha256", kSourceSha},
      {"compiler_version", amr::kMapCompilerVersion},
      {"manifest_sha256", kManifestSha},
      {"activation_generation", "9"},
  });
  sql->one_rows["maps.runtime_verification.lock_activation_command"] = row({
      {"command_id", kCommandId},
      {"window_id", kWindowId},
      {"map_version_id", kMapVersionId},
      {"source_sha256", kSourceSha},
      {"manifest_sha256", kManifestSha},
      {"activation_generation", "9"},
  });
  sql->one_rows["maps.runtime_verification.insert"] =
      runtime_verification_row();
}

void prepare_open_window_for_close(
    const std::shared_ptr<ScriptedSqlExecutor>& sql) {
  sql->one_rows["maps.maintenance.lock_window"] =
      row({{"window_id", kWindowId}, {"status", "OPEN"}});
  sql->one_rows["maps.maintenance.close_window"] = window_row(true);
}

void test_close_nullable_and_non_null_cas_and_replay() {
  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    amr::PostgresMapRepository repository(sql);
    const auto result = repository.close_maintenance_window(
        "SITE_DEMO", kWindowId, "operator", "three anchors verified",
        "RUNBOOK-7", std::nullopt, std::nullopt, "close-key", kRequestSha);
    const auto& close =
        call(sql->query_one_calls, "maps.maintenance.close_window");
    expect(!result.idempotent_replay && !result.admission_paused &&
               result.window.status == "CLOSED" &&
               result.window.verification_reference == "RUNBOOK-7" &&
               close.params ==
                   std::vector<std::string>({
                       kSiteId, kWindowId, "operator",
                       "three anchors verified", "RUNBOOK-7", "",
                       "close-key", kRequestSha}) &&
               close.sql.find("WITH close_clock AS MATERIALIZED") !=
                   std::string::npos &&
               close.sql.find("SELECT clock_timestamp() AS closed_at") !=
                   std::string::npos &&
               close.sql.find("closed_at = close_clock.closed_at") !=
                   std::string::npos &&
               close.sql.find("updated_at = close_clock.closed_at") !=
                   std::string::npos &&
               close.sql.find("closed_at = now()") == std::string::npos &&
               called(sql->transaction_calls, "transaction.commit"),
           "null ACTIVE close CAS did not commit the exact receipt");
  }

  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    sql->one_rows["maps.maintenance.lock_active"] = row({
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    amr::PostgresMapRepository repository(sql);
    const auto result = repository.close_maintenance_window(
        "SITE_DEMO", kWindowId, "operator", "three anchors verified",
        "RUNBOOK-7", std::nullopt, active_identity(), "close-key",
        kRequestSha);
    expect(result.window.status == "CLOSED" &&
               called(sql->transaction_calls, "transaction.commit"),
           "exact ACTIVE close CAS was rejected");
  }

  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    sql->one_rows["maps.maintenance.lock_active"] = row({
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "10"},
    });
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceRuntimePreconditionFailed>(
        [&] {
          repository.close_maintenance_window(
              "SITE_DEMO", kWindowId, "operator", "three anchors verified",
              "RUNBOOK-7", std::nullopt, active_identity(), "close-key",
              kRequestSha);
        },
        "stale ACTIVE generation was accepted");
    expect(called(sql->transaction_calls, "transaction.rollback") &&
               !called(sql->query_one_calls,
                       "maps.maintenance.close_window"),
           "stale ACTIVE close changed the window");
  }

  {
    auto sql = base_transaction_sql();
    auto replay_row = window_row(true, kRequestSha);
    replay_row.columns["admission_paused"] = "t";
    sql->one_rows["maps.maintenance.find_close_replay"] = replay_row;
    amr::PostgresMapRepository repository(sql);
    const auto replay = repository.close_maintenance_window(
        "SITE_DEMO", kWindowId, "operator", "three anchors verified",
        "RUNBOOK-7", std::nullopt, active_identity(), "close-key",
        kRequestSha);
    expect(replay.idempotent_replay && replay.admission_paused &&
               replay.window.status == "CLOSED" &&
               !called(sql->query_one_calls,
                       "maps.maintenance.lock_window") &&
               !called(sql->query_one_calls,
                       "maps.maintenance.lock_active"),
           "exact close replay did not return before mutable-state CAS");
  }

  {
    auto sql = base_transaction_sql();
    auto replay = window_row(true, kRequestSha);
    replay.columns["window_id"] = kOtherWindowId;
    sql->one_rows["maps.maintenance.find_close_replay"] = replay;
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceIdempotencyConflict>(
        [&] {
          repository.close_maintenance_window(
              "SITE_DEMO", kWindowId, "operator", "three anchors verified",
              "RUNBOOK-7", std::nullopt, active_identity(), "close-key",
              kRequestSha);
        },
        "close key reused for another window was accepted");
    expect(called(sql->transaction_calls, "transaction.rollback"),
           "close replay conflict did not roll back");
  }

  {
    auto sql = base_transaction_sql();
    sql->one_rows["maps.maintenance.lock_window"] =
        row({{"window_id", kWindowId}, {"status", "CLOSED"}});
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceWindowConflict>(
        [&] {
          repository.close_maintenance_window(
              "SITE_DEMO", kWindowId, "operator", "already closed",
              "RUNBOOK-7", std::nullopt, std::nullopt, "new-key",
              kRequestSha);
        },
        "non-replay close accepted a CLOSED window");
  }
}

void test_window_blocker_and_activation_event_reads() {
  auto sql = std::make_shared<ScriptedSqlExecutor>();
  sql->one_rows["maps.maintenance.find_open"] = window_row();
  sql->rows["maps.maintenance.list_windows"] =
      {window_row(), window_row(true)};
  sql->one_rows["maps.maintenance.find_blockers"] = row({
      {"non_terminal_orders", "2"},
      {"pending_outbox", "1"},
      {"in_flight_outbox", "0"},
      {"failed_outbox", "3"},
      {"starting_simulations", "1"},
      {"running_simulations", "4"},
      {"observed_at", "2026-08-07T03:04:05.000000Z"},
  });
  sql->rows["maps.maintenance.list_activation_events"] = {row({
      {"activation_event_id", "44444444-5555-4666-8777-888888888888"},
      {"site_code", "SITE_DEMO"},
      {"operation", "ROLLBACK"},
      {"mode", "MAINTENANCE_WINDOW"},
      {"target_map_version_id", kMapVersionId},
      {"target_map_version", "1.0.0"},
      {"previous_map_version_id", ""},
      {"generation", "10"},
      {"source_sha256", kSourceSha},
      {"compiler_version", amr::kMapCompilerVersion},
      {"manifest_sha256", kManifestSha},
      {"activated_by", "cli-operator"},
      {"reason", "verified rollback"},
      {"created_at", "2026-08-07T02:03:04.000000Z"},
  })};
  amr::PostgresMapRepository repository(sql);

  const auto open = repository.find_open_maintenance_window("SITE_DEMO");
  const auto windows =
      repository.list_maintenance_windows("SITE_DEMO", 37U);
  const auto blockers = repository.find_maintenance_blockers("SITE_DEMO");
  const auto events = repository.list_activation_events("SITE_DEMO", 42U);
  expect(open && open->window_id == kWindowId && windows.size() == 2U &&
             windows.at(1).status == "CLOSED" && !blockers.clear() &&
             blockers.non_terminal_orders == 2 &&
             blockers.failed_outbox == 3 &&
             blockers.running_simulations == 4 && events.size() == 1U &&
             events.at(0).operation == "ROLLBACK" &&
             events.at(0).generation == 10 &&
             call(sql->query_calls, "maps.maintenance.list_windows")
                     .params.at(1) == "37" &&
             call(sql->query_calls,
                  "maps.maintenance.list_activation_events")
                     .params.at(1) == "42",
         "maintenance read models or list limits were parsed incorrectly");
  expect(call(sql->query_one_calls, "maps.maintenance.find_blockers")
                 .sql.find("'FAILED'") != std::string::npos &&
             call(sql->query_one_calls, "maps.maintenance.find_blockers")
                 .sql.find("'STARTING'") != std::string::npos &&
             call(sql->query_one_calls, "maps.maintenance.find_blockers")
                 .sql.find("'RUNNING'") != std::string::npos,
         "blocker query lost required order/outbox/simulation states");
  expect(call(sql->query_one_calls, "maps.maintenance.find_blockers")
                 .sql.find("pinned_map.site_id =") != std::string::npos &&
             call(sql->query_one_calls, "maps.maintenance.find_blockers")
                     .sql.find("pickup_map.site_id =") !=
                 std::string::npos &&
             call(sql->query_one_calls, "maps.maintenance.find_blockers")
                     .sql.find("dropoff_map.site_id =") !=
                 std::string::npos &&
             call(sql->query_one_calls, "maps.maintenance.find_blockers")
                     .sql.find("COALESCE(pinned_map.site_id") ==
                 std::string::npos,
         "cross-Site blocker lookup does not consider all map sources");

  expect_throws<std::invalid_argument>(
      [&] { repository.list_maintenance_windows("SITE_DEMO", 0U); },
      "window list accepted a zero limit");
  expect_throws<std::invalid_argument>(
      [&] { repository.list_activation_events("SITE_DEMO", 101U); },
      "activation event list accepted an excessive limit");

  auto invalid_sql = std::make_shared<ScriptedSqlExecutor>();
  invalid_sql->one_rows["maps.maintenance.find_blockers"] = row({
      {"non_terminal_orders", "-1"},
      {"pending_outbox", "0"},
      {"in_flight_outbox", "0"},
      {"failed_outbox", "0"},
      {"starting_simulations", "0"},
      {"running_simulations", "0"},
      {"observed_at", "2026-08-07T03:04:05.000000Z"},
  });
  amr::PostgresMapRepository invalid_repository(invalid_sql);
  expect_throws<std::runtime_error>(
      [&] { invalid_repository.find_maintenance_blockers("SITE_DEMO"); },
      "negative blocker count was accepted");
}

void test_activation_command_durable_replay_precedes_mutable_state() {
  auto sql = std::make_shared<ScriptedSqlExecutor>();
  sql->one_rows["maps.activation_command.find_durable_replay"] =
      activation_command_row();
  amr::PostgresMapRepository repository(sql);
  const auto replay = repository.find_activation_command_replay(
      "SITE_DEMO", "execute-key", kRequestSha);
  expect(replay && replay->idempotent_replay && replay->runtime_changed &&
             replay->window_id == kWindowId &&
             replay->target.map_version_id == kMapVersionId &&
             replay->activation_generation == 9 &&
             replay->approval_reference == "CAB-42" &&
             sql->transaction_calls.empty(),
         "durable activation command was not replayed before mutable state");

  expect_throws<amr::MapMaintenanceIdempotencyConflict>(
      [&] {
        static_cast<void>(repository.find_activation_command_replay(
            "SITE_DEMO", "execute-key", kOtherRequestSha));
      },
      "durable activation command accepted idempotency request drift");

  auto missing_sql = std::make_shared<ScriptedSqlExecutor>();
  amr::PostgresMapRepository missing_repository(missing_sql);
  expect(!missing_repository.find_activation_command_replay(
             "SITE_DEMO", "new-key", kRequestSha),
         "missing activation command replay did not return nullopt");
}

void test_runtime_verification_record_replay_and_current_reads() {
  {
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    prepare_runtime_verification_record(sql);
    amr::PostgresMapRepository repository(sql);
    const auto result = repository.record_runtime_verification(
        "SITE_DEMO", runtime_verification_request());
    const auto& insert =
        call(sql->query_one_calls, "maps.runtime_verification.insert");
    expect(!result.idempotent_replay &&
               result.verification_id == kVerificationId &&
               result.activation_command_id == kCommandId &&
               result.expected_active.activation_generation == 9 &&
               result.observed.version == "1.0.0" &&
               result.observed.compiler_version ==
                   amr::kMapCompilerVersion &&
               result.map_service_instance_id == "map-service-primary" &&
               result.adapter_evidence_reference == "RUNBOOK-ADAPTER-7" &&
               insert.params ==
                   std::vector<std::string>({
                       kSiteId,
                       kWindowId,
                       kCommandId,
                       kMapVersionId,
                       kSourceSha,
                       kManifestSha,
                       "9",
                       kMapVersionId,
                       "1.0.0",
                       kSourceSha,
                       amr::kMapCompilerVersion,
                       kManifestSha,
                       "9",
                       "map-service-primary",
                       "operator",
                       "three anchors verified",
                       "RUNBOOK-ADAPTER-7",
                       "verify-key",
                       kRequestSha,
                       "300"}) &&
               called(sql->transaction_calls, "transaction.commit"),
           "runtime verification did not persist the exact durable receipt");
  }

  {
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    sql->one_rows["maps.runtime_verification.lock_site"] =
        row({{"site_id", kSiteId}});
    sql->one_rows["maps.runtime_verification.find_replay"] =
        runtime_verification_row();
    sql->one_rows["maps.runtime_verification.find_replay"]
        .columns["fresh"] = "f";
    amr::PostgresMapRepository repository(sql);
    const auto replay = repository.record_runtime_verification(
        "SITE_DEMO", runtime_verification_request());
    expect(replay.idempotent_replay && !replay.fresh &&
               replay.verification_id == kVerificationId &&
               !called(sql->query_one_calls,
                       "maps.runtime_verification.lock_window") &&
               !called(sql->query_one_calls,
                       "maps.runtime_verification.lock_active") &&
               !called(sql->query_one_calls,
                       "maps.runtime_verification.insert"),
           "runtime verification replay consulted mutable runtime state");
  }

  {
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    sql->one_rows["maps.runtime_verification.lock_site"] =
        row({{"site_id", kSiteId}});
    sql->one_rows["maps.runtime_verification.find_replay"] =
        runtime_verification_row(kOtherRequestSha);
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceIdempotencyConflict>(
        [&] {
          static_cast<void>(repository.record_runtime_verification(
              "SITE_DEMO", runtime_verification_request()));
        },
        "runtime verification record accepted idempotency drift");
    expect(called(sql->transaction_calls, "transaction.rollback") &&
               !called(sql->query_one_calls,
                       "maps.runtime_verification.lock_window"),
           "runtime verification idempotency drift consulted mutable state");
  }

  {
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    sql->one_rows["maps.runtime_verification.find_durable_replay"] =
        runtime_verification_row();
    sql->one_rows["maps.runtime_verification.find_current"] =
        runtime_verification_row();
    sql->one_rows["maps.activation_command.find_current"] =
        activation_command_row();
    sql->one_rows["maps.activation_command.find_latest_in_window"] =
        activation_command_row();
    amr::PostgresMapRepository repository(sql);
    const auto replay = repository.find_runtime_verification_replay(
        "SITE_DEMO", "verify-key", kRequestSha);
    const auto current =
        repository.find_current_runtime_verification("SITE_DEMO");
    const auto command = repository.find_current_activation_command(
        "SITE_DEMO", kWindowId);
    const auto latest_command = repository.find_latest_activation_command(
        "SITE_DEMO", kWindowId);
    expect(replay && replay->idempotent_replay && replay->fresh && current &&
               !current->idempotent_replay && current->fresh &&
               current->freshness_max_age_seconds == 300 &&
               current->fresh_until ==
                   "2026-08-07T05:11:07.000000Z" && command &&
               command->command_id == kCommandId &&
               command->activation_generation == 9 &&
               latest_command &&
               latest_command->command_id == kCommandId &&
               latest_command->activation_generation == 9 &&
               call(sql->query_one_calls,
                    "maps.runtime_verification.find_current")
                       .sql.find("runtime.generation =") !=
                   std::string::npos &&
               call(sql->query_one_calls,
                    "maps.activation_command.find_current")
                       .sql.find("runtime.generation =") !=
                   std::string::npos &&
               call(sql->query_one_calls,
                    "maps.activation_command.find_latest_in_window")
                       .sql.find("JOIN site_map_runtime") ==
                   std::string::npos &&
               sql->transaction_calls.empty(),
           "current and latest command/verification reads lost their distinct fences");

    expect_throws<amr::MapMaintenanceIdempotencyConflict>(
        [&] {
          static_cast<void>(repository.find_runtime_verification_replay(
              "SITE_DEMO", "verify-key", kOtherRequestSha));
        },
        "runtime verification durable replay accepted request drift");
  }
}

void test_runtime_verification_history_and_exact_read() {
  auto sql = std::make_shared<ScriptedSqlExecutor>();
  auto newest = runtime_verification_row();
  newest.columns["verification_id"] =
      "77777777-8888-4999-8aaa-bbbbbbbbbbbb";
  newest.columns["verified_at"] = "2026-08-07T06:06:07.000000Z";
  newest.columns["fresh_until"] = "2026-08-07T06:11:07.000000Z";
  newest.columns["fresh"] = "f";
  sql->rows["maps.runtime_verification.list"] =
      {newest, runtime_verification_row()};
  sql->one_rows["maps.runtime_verification.find_by_id"] =
      runtime_verification_row();
  amr::PostgresMapRepository repository(sql);

  const auto history =
      repository.list_runtime_verifications("SITE_DEMO", 17U);
  const auto exact = repository.find_runtime_verification_by_id(
      "SITE_DEMO", kVerificationId);
  const auto& list_call =
      call(sql->query_calls, "maps.runtime_verification.list");
  const auto& exact_call =
      call(sql->query_one_calls, "maps.runtime_verification.find_by_id");
  expect(history.size() == 2U &&
             history.at(0).verification_id ==
                 "77777777-8888-4999-8aaa-bbbbbbbbbbbb" &&
             !history.at(0).fresh && history.at(1).fresh && exact &&
             exact->verification_id == kVerificationId && exact->fresh &&
             list_call.params ==
                 std::vector<std::string>({"SITE_DEMO", "17"}) &&
             exact_call.params ==
                 std::vector<std::string>({"SITE_DEMO", kVerificationId}) &&
             list_call.sql.find("WHERE site.code = $1") !=
                 std::string::npos &&
             list_call.sql.find(
                 "ORDER BY verification.verified_at DESC, verification.id DESC") !=
                 std::string::npos &&
             list_call.sql.find("fresh_until > clock_timestamp()") !=
                 std::string::npos &&
             list_call.sql.find("fresh_until >= clock_timestamp()") ==
                 std::string::npos &&
             exact_call.sql.find(
                 "WHERE site.code = $1 AND verification.id = $2::uuid") !=
                 std::string::npos,
         "runtime verification history/detail lost ordering, freshness, or Site isolation");

  expect_throws<std::invalid_argument>(
      [&] { repository.list_runtime_verifications("SITE_DEMO", 0U); },
      "runtime verification history accepted a zero limit");
  expect_throws<std::invalid_argument>(
      [&] { repository.list_runtime_verifications("SITE_DEMO", 101U); },
      "runtime verification history accepted an excessive limit");

  auto missing_sql = std::make_shared<ScriptedSqlExecutor>();
  amr::PostgresMapRepository missing_repository(missing_sql);
  expect(!missing_repository.find_runtime_verification_by_id(
             "SITE_DEMO", kVerificationId),
         "missing runtime verification detail did not return nullopt");

  auto malformed_sql = std::make_shared<ScriptedSqlExecutor>();
  auto malformed = runtime_verification_row();
  malformed.columns["freshness_max_age_seconds"] = "29";
  malformed_sql->rows["maps.runtime_verification.list"] = {malformed};
  amr::PostgresMapRepository malformed_repository(malformed_sql);
  expect_throws<std::runtime_error>(
      [&] {
        static_cast<void>(malformed_repository.list_runtime_verifications(
            "SITE_DEMO", 1U));
      },
      "runtime verification history accepted an invalid database freshness policy");
}

void test_runtime_verification_preconditions_and_close_gate() {
  for (const auto invalid_freshness : {29, 3601}) {
    auto request = runtime_verification_request();
    request.freshness_max_age_seconds = invalid_freshness;
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    amr::PostgresMapRepository repository(sql);
    expect_throws<std::invalid_argument>(
        [&] {
          static_cast<void>(repository.record_runtime_verification(
              "SITE_DEMO", request));
        },
        "runtime verification accepted a client-controlled freshness policy outside server bounds");
    expect(sql->transaction_calls.empty(),
           "invalid runtime verification freshness entered a transaction");
  }

  {
    auto request = runtime_verification_request();
    request.observed.activation_generation = 8;
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceRuntimePreconditionFailed>(
        [&] {
          static_cast<void>(repository.record_runtime_verification(
              "SITE_DEMO", request));
        },
        "runtime verification accepted an observed generation mismatch");
    expect(sql->transaction_calls.empty(),
           "invalid observed identity entered a transaction");
  }

  {
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    prepare_runtime_verification_record(sql);
    sql->one_rows["maps.runtime_verification.lock_active"].columns
        ["activation_generation"] = "10";
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceRuntimePreconditionFailed>(
        [&] {
          static_cast<void>(repository.record_runtime_verification(
              "SITE_DEMO", runtime_verification_request()));
        },
        "runtime verification accepted ACTIVE drift after the probe");
    expect(called(sql->transaction_calls, "transaction.rollback") &&
               !called(sql->query_one_calls,
                       "maps.runtime_verification.insert"),
           "ACTIVE drift persisted a runtime verification receipt");
  }

  {
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    prepare_runtime_verification_record(sql);
    sql->one_rows["maps.runtime_verification.lock_window"].columns["status"] =
        "CLOSED";
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceRuntimePreconditionFailed>(
        [&] {
          static_cast<void>(repository.record_runtime_verification(
              "SITE_DEMO", runtime_verification_request()));
        },
        "runtime verification accepted a closed maintenance window");
    expect(!called(sql->query_one_calls,
                   "maps.runtime_verification.lock_active"),
           "closed-window verification continued to runtime checks");
  }

  {
    auto sql = std::make_shared<ScriptedSqlExecutor>();
    prepare_runtime_verification_record(sql);
    sql->one_rows["maps.runtime_verification.lock_activation_command"]
        .columns["window_id"] = kOtherWindowId;
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceRuntimePreconditionFailed>(
        [&] {
          static_cast<void>(repository.record_runtime_verification(
              "SITE_DEMO", runtime_verification_request()));
        },
        "runtime verification accepted a command from another window");
  }

  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    sql->one_rows["maps.maintenance.lock_active"] = row({
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_latest_activation_command"] = row({
        {"command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceRuntimePreconditionFailed>(
        [&] {
          static_cast<void>(repository.close_maintenance_window(
              "SITE_DEMO", kWindowId, "operator",
              "three anchors verified", "RUNBOOK-7", std::nullopt,
              active_identity(), "close-key", kRequestSha));
        },
        "HTTP activation window closed without a durable verification");
    expect(!called(sql->query_one_calls, "maps.maintenance.close_window"),
           "missing verification changed the maintenance window");
  }

  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    auto closed = window_row(true);
    closed.columns["runtime_verification_id"] = kVerificationId;
    sql->one_rows["maps.maintenance.close_window"] = closed;
    sql->one_rows["maps.maintenance.lock_active"] = row({
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_latest_activation_command"] = row({
        {"command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_runtime_verification"] = row({
        {"verification_id", kVerificationId},
        {"activation_command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
        {"fresh", "t"},
    });
    amr::PostgresMapRepository repository(sql);
    const auto result = repository.close_maintenance_window(
        "SITE_DEMO", kWindowId, "operator", "three anchors verified",
        "RUNBOOK-7", std::string(kVerificationId), active_identity(),
        "close-key", kRequestSha);
    const auto& close =
        call(sql->query_one_calls, "maps.maintenance.close_window");
    expect(result.window.status == "CLOSED" &&
               result.window.runtime_verification_id == kVerificationId &&
               close.params.at(5) == kVerificationId &&
               close.sql.find(
                   "verification.id = NULLIF($6, '')::uuid") !=
                   std::string::npos &&
               close.sql.find(
                   "verification.fresh_until > close_clock.closed_at") !=
                   std::string::npos &&
               called(sql->transaction_calls, "transaction.commit"),
           "matching runtime verification did not authorize close");
  }

  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    sql->one_rows.erase("maps.maintenance.close_window");
    sql->one_rows["maps.maintenance.lock_active"] = row({
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_latest_activation_command"] = row({
        {"command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_runtime_verification"] = row({
        {"verification_id", kVerificationId},
        {"activation_command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
        {"fresh", "t"},
    });
    sql->one_rows["maps.maintenance.find_expired_after_close_gate"] = row({
        {"verification_id", kVerificationId},
        {"expired", "t"},
    });
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapRuntimeVerificationExpired>(
        [&] {
          static_cast<void>(repository.close_maintenance_window(
              "SITE_DEMO", kWindowId, "operator",
              "three anchors verified", "RUNBOOK-7",
              std::string(kVerificationId), active_identity(), "close-key",
              kRequestSha));
        },
        "runtime verification that expired at the atomic close gate authorized close");
    expect(called(sql->query_one_calls, "maps.maintenance.close_window") &&
               called(sql->query_one_calls,
                      "maps.maintenance.find_expired_after_close_gate") &&
               called(sql->transaction_calls, "transaction.rollback"),
           "atomic close expiry was not distinguished from a lost precondition");
  }

  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    sql->one_rows.erase("maps.maintenance.close_window");
    sql->one_rows["maps.maintenance.lock_active"] = row({
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_latest_activation_command"] = row({
        {"command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_runtime_verification"] = row({
        {"verification_id", kVerificationId},
        {"activation_command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
        {"fresh", "t"},
    });
    sql->one_rows["maps.maintenance.find_expired_after_close_gate"] = row({
        {"verification_id", kVerificationId},
        {"expired", "f"},
    });
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceWindowConflict>(
        [&] {
          static_cast<void>(repository.close_maintenance_window(
              "SITE_DEMO", kWindowId, "operator",
              "three anchors verified", "RUNBOOK-7",
              std::string(kVerificationId), active_identity(), "close-key",
              kRequestSha));
        },
        "fresh atomic close failure was mislabeled as receipt expiry");
    expect(called(sql->query_one_calls,
                  "maps.maintenance.find_expired_after_close_gate") &&
               called(sql->transaction_calls, "transaction.rollback"),
           "lost close precondition did not remain distinct from expiry");
  }

  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    sql->one_rows["maps.maintenance.lock_active"] = row({
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_latest_activation_command"] = row({
        {"command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    sql->one_rows["maps.maintenance.lock_runtime_verification"] = row({
        {"verification_id", kVerificationId},
        {"activation_command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
        {"fresh", "f"},
    });
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapRuntimeVerificationExpired>(
        [&] {
          static_cast<void>(repository.close_maintenance_window(
              "SITE_DEMO", kWindowId, "operator",
              "three anchors verified", "RUNBOOK-7",
              std::string(kVerificationId), active_identity(), "close-key",
              kRequestSha));
        },
        "expired runtime verification authorized maintenance close");
    const auto& verification_call = call(
        sql->query_one_calls,
        "maps.maintenance.lock_runtime_verification");
    expect(!called(sql->query_one_calls, "maps.maintenance.close_window") &&
               called(sql->transaction_calls, "transaction.rollback") &&
               verification_call.sql.find(
                   "fresh_until > clock_timestamp()") !=
                   std::string::npos &&
               verification_call.sql.find(
                   "fresh_until >= clock_timestamp()") ==
                   std::string::npos,
           "expired runtime verification close was not atomically rejected at the strict deadline");
  }

  {
    auto sql = base_transaction_sql();
    prepare_open_window_for_close(sql);
    auto generation_ten = active_identity();
    generation_ten.activation_generation = 10;
    sql->one_rows["maps.maintenance.lock_active"] = row({
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "10"},
    });
    sql->one_rows["maps.maintenance.lock_latest_activation_command"] = row({
        {"command_id", "77777777-8888-4999-8aaa-bbbbbbbbbbbb"},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "10"},
    });
    sql->one_rows["maps.maintenance.lock_runtime_verification"] = row({
        {"verification_id", kVerificationId},
        {"activation_command_id", kCommandId},
        {"map_version_id", kMapVersionId},
        {"source_sha256", kSourceSha},
        {"manifest_sha256", kManifestSha},
        {"activation_generation", "9"},
    });
    amr::PostgresMapRepository repository(sql);
    expect_throws<amr::MapMaintenanceRuntimePreconditionFailed>(
        [&] {
          static_cast<void>(repository.close_maintenance_window(
              "SITE_DEMO", kWindowId, "operator",
              "rollback anchors verified", "RUNBOOK-8",
              std::string(kVerificationId), generation_ten, "close-key",
              kRequestSha));
        },
        "old verification authorized close after a new runtime generation");
    expect(!called(sql->query_one_calls, "maps.maintenance.close_window"),
           "stale runtime verification changed the maintenance window");
  }
}

}  // namespace

int main() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"open success, replay, conflict, and rollback",
       test_open_success_replay_conflict_and_rollback},
      {"close nullable/non-null CAS and replay",
       test_close_nullable_and_non_null_cas_and_replay},
      {"window, blocker, and activation event reads",
       test_window_blocker_and_activation_event_reads},
      {"activation command durable replay preflight",
       test_activation_command_durable_replay_precedes_mutable_state},
      {"runtime verification record, replay, and current reads",
       test_runtime_verification_record_replay_and_current_reads},
      {"runtime verification history and exact read",
       test_runtime_verification_history_and_exact_read},
      {"runtime verification preconditions and close gate",
       test_runtime_verification_preconditions_and_close_gate},
  };
  try {
    for (const auto& [name, test] : tests) {
      test();
      std::cout << "ok map_maintenance_repository_tests::" << name << '\n';
    }
  } catch (const std::exception& error) {
    std::cerr << "map maintenance repository test failed: " << error.what()
              << '\n';
    return 1;
  }
  std::cout << tests.size() << " map maintenance repository tests passed\n";
  return 0;
}
