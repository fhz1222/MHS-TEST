from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
from pathlib import Path
from typing import Any

import run_map_postgres_smoke as shared


ROOT = Path(__file__).resolve().parents[1]
MAP_COMPILER = ROOT / "build/cpp/amr_map_compiler"
MAP_SERVICE = ROOT / "build/cpp/amr_map_service"
MAP_ACTIVATION_SERVICE = ROOT / "build/cpp/amr_map_activation_service"
KERNEL_SERVICE = ROOT / "build/cpp/amr_kernel_service"
SOURCE_MAP = ROOT / "examples/maps/mvp-simple-map.json"


def stop_service(process: subprocess.Popen[str] | None) -> None:
    if process is None:
        return
    if process.poll() is None:
        process.terminate()
        try:
            process.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate(timeout=5)
        return
    process.communicate(timeout=1)


def start_service(
    binary: Path,
    environment: dict[str, str],
    port: int,
) -> tuple[subprocess.Popen[str], str]:
    process = subprocess.Popen(
        [str(binary)],
        cwd=ROOT,
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    base_url = f"http://127.0.0.1:{port}"
    deadline = time.monotonic() + 15
    last_error: Exception | None = None
    while time.monotonic() < deadline:
        if process.poll() is not None:
            stdout, stderr = process.communicate(timeout=1)
            raise RuntimeError(
                f"{binary.name} exited before becoming healthy\n"
                f"stdout:\n{stdout}\nstderr:\n{stderr}"
            )
        try:
            status, envelope = shared.request_json(base_url, "/healthz")
            if status == 200 and envelope.get("success") is True:
                return process, base_url
        except (OSError, ValueError, urllib.error.URLError) as error:
            last_error = error
        time.sleep(0.2)
    stop_service(process)
    raise RuntimeError(f"{binary.name} did not become healthy: {last_error}")


def request_control(
    base_url: str,
    path: str,
    *,
    token: str | None = None,
    method: str = "GET",
    payload: dict[str, Any] | None = None,
    idempotency_key: str | None = None,
) -> tuple[int, dict[str, Any]]:
    headers: dict[str, str] = {}
    if token is not None:
        headers["Authorization"] = f"Bearer {token}"
    if idempotency_key is not None:
        headers["Idempotency-Key"] = idempotency_key
    return shared.request_json(
        base_url,
        path,
        method=method,
        body=(
            json.dumps(payload, separators=(",", ":"))
            if payload is not None
            else None
        ),
        extra_headers=headers,
    )


def require_error(
    status: int,
    envelope: dict[str, Any],
    expected_status: int,
    expected_code: str,
    step: str,
) -> None:
    shared.require(
        status == expected_status
        and envelope.get("success") is False
        and envelope.get("error", {}).get("code") == expected_code,
        f"{step} returned an unexpected error: status={status} "
        f"envelope={envelope}",
    )


def require_success(
    status: int,
    envelope: dict[str, Any],
    expected_status: int,
    step: str,
) -> dict[str, Any]:
    data = envelope.get("data")
    shared.require(
        status == expected_status
        and envelope.get("success") is True
        and isinstance(data, dict),
        f"{step} failed: status={status} envelope={envelope}",
    )
    return data


def import_publish(
    source_path: Path,
    artifact_path: Path,
    environment: dict[str, str],
    site_code: str,
    version: str,
) -> dict[str, Any]:
    _, imported = shared.run_compiler(
        [
            "import",
            str(source_path),
            "--output-dir",
            str(artifact_path),
            "--created-by",
            "map-activation-postgres-smoke",
        ],
        environment,
        f"import map {version}",
    )
    assert imported is not None
    shared.require(
        imported.get("status") == "VALIDATED"
        and isinstance(imported.get("mapVersionId"), str),
        f"map {version} was not imported as VALIDATED",
    )
    shared.assert_artifacts(artifact_path)
    _, published = shared.run_compiler(
        ["publish", "--site", site_code, "--version", version],
        environment,
        f"publish map {version}",
    )
    assert published is not None
    shared.require(
        published.get("status") == "PUBLISHED",
        f"map {version} was not published",
    )
    return imported


def activate(
    manifest_path: Path,
    environment: dict[str, str],
    reason: str,
) -> dict[str, Any]:
    _, result = shared.run_compiler(
        [
            "activate",
            str(manifest_path),
            "--actor",
            "map-activation-postgres-smoke",
            "--reason",
            reason,
        ],
        environment,
        reason,
    )
    assert result is not None
    shared.require(
        result.get("operation") == "ACTIVATE"
        and result.get("idempotentReplay") is False,
        f"{reason} did not create an activation event",
    )
    return result


def make_version_source(
    original: dict[str, Any],
    version: str,
    name: str,
    base_version: str,
    output: Path,
) -> None:
    payload = json.loads(json.dumps(original))
    payload["mapVersion"] = {
        "version": version,
        "name": name,
        "baseVersion": base_version,
    }
    shared.write_json(output, payload)


def map_control_invariant(site_code: str) -> tuple[str, str]:
    runtime = shared.psql_scalar(
        "SELECT concat_ws('|', runtime.active_map_version_id::text, "
        "COALESCE(runtime.previous_map_version_id::text, ''), "
        "runtime.generation::text, runtime.manifest_sha256::text, "
        "(SELECT count(*)::text FROM map_activation_events event "
        " WHERE event.site_id = runtime.site_id)) "
        "FROM site_map_runtime runtime JOIN sites site ON site.id = runtime.site_id "
        f"WHERE site.code = {shared.sql_literal(site_code)};"
    )
    catalog = shared.psql_scalar(
        "SELECT string_agg(map.id::text || ':' || map.status::text || ':' || "
        "COALESCE(map.published_at::text, ''), ',' ORDER BY map.id) "
        "FROM map_versions map JOIN sites site ON site.id = map.site_id "
        f"WHERE site.code = {shared.sql_literal(site_code)};"
    )
    return runtime, catalog


def runtime_verification_count(site_code: str) -> int:
    return int(
        shared.psql_scalar(
            "SELECT count(*) FROM map_runtime_verifications verification "
            "JOIN sites site ON site.id = verification.site_id "
            f"WHERE site.code = {shared.sql_literal(site_code)};"
        )
    )


def require_psql_rejected(
    statement: str, constraint_name: str, step: str
) -> None:
    completed = shared.run(
        shared.psql_arguments(
            "-v", "ON_ERROR_STOP=1", "-c", statement
        ),
        timeout=60,
        check=False,
    )
    shared.require(
        completed.returncode != 0 and constraint_name in completed.stdout,
        f"{step} was not rejected by {constraint_name}: "
        f"exit={completed.returncode} output={completed.stdout}",
    )


def catalog_fence(identity: dict[str, Any]) -> dict[str, Any]:
    fence = {
        key: identity.get(key)
        for key in ("mapVersionId", "sourceSha256", "manifestSha256")
    }
    shared.require(
        isinstance(fence["mapVersionId"], str)
        and isinstance(fence["sourceSha256"], str)
        and len(fence["sourceSha256"]) == 64
        and isinstance(fence["manifestSha256"], str)
        and len(fence["manifestSha256"]) == 64,
        f"catalog identity cannot form a strict fence: {identity}",
    )
    return fence


def active_fence(identity: dict[str, Any]) -> dict[str, Any]:
    fence = {
        **catalog_fence(identity),
        "activationGeneration": identity.get("activationGeneration"),
    }
    shared.require(
        isinstance(fence["activationGeneration"], int)
        and fence["activationGeneration"] > 0,
        f"ACTIVE identity cannot form a generation fence: {identity}",
    )
    return fence


def assert_no_artifact_location(payload: Any, artifact_root: Path) -> None:
    serialized = json.dumps(payload, ensure_ascii=False)
    shared.require(
        str(artifact_root) not in serialized
        and "manifest_artifact_uri" not in serialized.lower()
        and "ui_artifact_uri" not in serialized.lower()
        and "artifacturi" not in serialized.lower(),
        "control-plane response leaked an artifact location",
    )


def assert_psql_rejected(sql: str, marker: str, step: str) -> None:
    completed = shared.run(
        shared.psql_arguments("-v", "ON_ERROR_STOP=1", "-c", sql),
        timeout=30,
        check=False,
    )
    if completed.stdout:
        print(completed.stdout, end="", flush=True)
    shared.require(
        completed.returncode != 0 and marker in completed.stdout,
        f"{step} was not rejected with {marker}",
    )


def create_order(
    kernel_url: str,
    external_order_id: str,
    site_code: str,
) -> tuple[int, dict[str, Any]]:
    return shared.request_json(
        kernel_url,
        "/api/v1/transport-orders",
        method="POST",
        body=json.dumps(
            {
                "externalOrderId": external_order_id,
                "sourceSystem": "MANUAL",
                "pickupLocationCode": "PICK-01",
                "dropoffLocationCode": "DROP-01",
                "priority": 50,
                "siteCode": site_code,
            },
            separators=(",", ":"),
        ),
    )


def verify_concurrent_order_gate_and_activation(
    site_code: str,
    manifest_path: Path,
    environment: dict[str, str],
) -> None:
    public_id = "ord_map_activation_lock_order"
    external_order_id = "MAP-ACTIVATION-LOCK-ORDER"
    shared.psql(
        f"""
CREATE OR REPLACE FUNCTION map_activation_smoke_delay_order()
RETURNS trigger
LANGUAGE plpgsql AS $$
BEGIN
  IF NEW.public_id = {shared.sql_literal(public_id)} THEN
    PERFORM pg_sleep(1.5);
  END IF;
  RETURN NEW;
END;
$$;
CREATE TRIGGER map_activation_smoke_delay_order_trigger
BEFORE INSERT ON transport_orders
FOR EACH ROW EXECUTE FUNCTION map_activation_smoke_delay_order();
"""
    )
    insert_sql = f"""
SET application_name = 'map_activation_gate_writer';
SET lock_timeout = '5s';
SET deadlock_timeout = '200ms';
INSERT INTO transport_orders (
  public_id,
  external_order_id,
  source_system,
  pickup_location_id,
  dropoff_location_id,
  status
)
SELECT
  {shared.sql_literal(public_id)},
  {shared.sql_literal(external_order_id)},
  'MANUAL',
  pickup.id,
  dropoff.id,
  'CREATED'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN locations pickup
  ON pickup.map_version_id = map.id
JOIN locations dropoff
  ON dropoff.map_version_id = map.id
WHERE site.code = {shared.sql_literal(site_code)}
  AND map.status = 'PUBLISHED'
  AND pickup.code = 'PICK-01'
  AND dropoff.code = 'DROP-01';
"""
    writer = subprocess.Popen(
        shared.psql_arguments("-v", "ON_ERROR_STOP=1", "-c", insert_sql),
        cwd=ROOT,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    writer_output = ""
    try:
        deadline = time.monotonic() + 5
        writer_in_trigger = False
        while time.monotonic() < deadline:
            if writer.poll() is not None:
                break
            if (
                shared.psql_scalar(
                    "SELECT count(*) FROM pg_stat_activity "
                    "WHERE datname = current_database() "
                    "AND application_name = 'map_activation_gate_writer' "
                    "AND state = 'active' "
                    "AND wait_event_type = 'Timeout' "
                    "AND wait_event = 'PgSleep';"
                )
                == "1"
            ):
                writer_in_trigger = True
                break
            time.sleep(0.05)
        shared.require(
            writer.poll() is None and writer_in_trigger,
            "concurrent order writer never reached the delayed trigger",
        )
        activation_environment = environment.copy()
        activation_environment["PGAPPNAME"] = "map_activation_lock_order"
        activation_environment["PGOPTIONS"] = (
            "-c lock_timeout=5s -c deadlock_timeout=200ms"
        )
        started_at = time.monotonic()
        _, replay = shared.run_compiler(
            [
                "activate",
                str(manifest_path),
                "--actor",
                "map-activation-lock-order-smoke",
                "--reason",
                "verify table-before-site lock order",
            ],
            activation_environment,
            "concurrent activation after gated order drain",
        )
        elapsed = time.monotonic() - started_at
        writer_output, _ = writer.communicate(timeout=10)
        shared.require(
            writer.returncode != 0
            and "SITE_ORDER_INTAKE_PAUSED" in writer_output,
            "concurrent order writer bypassed the durable Site gate: "
            + writer_output,
        )
        shared.require(
            replay is not None
            and replay.get("idempotentReplay") is False
            and replay.get("operation") == "ACTIVATE"
            and replay.get("runtime", {}).get("active", {}).get("siteCode")
            == site_code
            and elapsed < 8,
            "activation did not complete after the concurrent writer drained",
        )
        shared.require(
            "deadlock detected" not in writer_output.lower(),
            "the real PostgreSQL lock-order regression deadlocked",
        )
        shared.require(
            shared.psql_scalar(
                "SELECT count(*) FROM transport_orders WHERE public_id = "
                f"{shared.sql_literal(public_id)};"
            )
            == "0",
            "the rejected concurrent order left a database row",
        )
    finally:
        if writer.poll() is None:
            writer.terminate()
            try:
                writer.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                writer.kill()
                writer.communicate(timeout=5)
        shared.psql(
            "DROP TRIGGER IF EXISTS map_activation_smoke_delay_order_trigger "
            "ON transport_orders; "
            "DROP FUNCTION IF EXISTS map_activation_smoke_delay_order();"
        )


def main() -> int:
    required_files = (
        MAP_COMPILER,
        MAP_SERVICE,
        MAP_ACTIVATION_SERVICE,
        KERNEL_SERVICE,
        SOURCE_MAP,
    )
    missing = [str(path.relative_to(ROOT)) for path in required_files if not path.is_file()]
    if missing:
        print(
            "missing build inputs; run `make cpp-build` first: " + ", ".join(missing),
            file=sys.stderr,
        )
        return 2
    if shutil.which("docker") is None:
        print("docker is required for map-activation-postgres-smoke", file=sys.stderr)
        return 2

    running_before = set(
        shared.run(
            shared.compose("ps", "--status", "running", "--services"),
            timeout=30,
        ).stdout.split()
    )
    shared.configure_postgres_port(running_before)
    started_here = "postgres" not in running_before
    temporary_database_created = False
    cleanup_errors: list[str] = []
    activation_process: subprocess.Popen[str] | None = None
    secondary_activation_process: subprocess.Popen[str] | None = None
    map_service_process: subprocess.Popen[str] | None = None
    kernel_process: subprocess.Popen[str] | None = None
    summary: dict[str, Any] | None = None

    with tempfile.TemporaryDirectory(prefix="mhs-map-activation-") as temporary_text:
        temporary = Path(temporary_text)
        try:
            shared.run(shared.compose("up", "-d", "postgres"), timeout=180)
            postgres_port = int(os.environ["POSTGRES_PORT"])
            shared.wait_for_tcp("127.0.0.1", postgres_port, 60)
            shared.wait_for_admin_postgres()

            shared.TARGET_DATABASE = (
                f"amr_map_activation_{os.getpid()}_{int(time.time() * 1000)}"
            )
            shared.psql(
                f'CREATE DATABASE "{shared.TARGET_DATABASE}";',
                database=shared.admin_database(),
            )
            temporary_database_created = True
            shared.psql(
                "CREATE TABLE map_runtime_verifications ("
                "id uuid PRIMARY KEY, site_id uuid NOT NULL, "
                "verified_at timestamptz NOT NULL); "
                "INSERT INTO map_runtime_verifications "
                "(id, site_id, verified_at) VALUES ("
                "'66666666-7777-4888-8999-aaaaaaaaaaaa'::uuid, "
                "'aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee'::uuid, "
                "'2026-08-07T05:06:07Z'::timestamptz);"
            )
            shared.psql_file(
                "/migrations/011-map-runtime-verification-freshness.sql"
            )
            legacy_freshness_after_first_migration = shared.psql_scalar(
                "SELECT concat_ws('|', freshness_max_age_seconds::text, "
                "(fresh_until = verified_at + interval '300 seconds')::text, "
                "extract(epoch FROM fresh_until)::text) "
                "FROM map_runtime_verifications WHERE id = "
                "'66666666-7777-4888-8999-aaaaaaaaaaaa'::uuid;"
            )
            shared.psql_file(
                "/migrations/011-map-runtime-verification-freshness.sql"
            )
            legacy_freshness_after_second_migration = shared.psql_scalar(
                "SELECT concat_ws('|', freshness_max_age_seconds::text, "
                "(fresh_until = verified_at + interval '300 seconds')::text, "
                "extract(epoch FROM fresh_until)::text) "
                "FROM map_runtime_verifications WHERE id = "
                "'66666666-7777-4888-8999-aaaaaaaaaaaa'::uuid;"
            )
            shared.require(
                legacy_freshness_after_first_migration.startswith("300|true|")
                and legacy_freshness_after_second_migration
                == legacy_freshness_after_first_migration,
                "migration 011 did not backfill a legacy receipt from its "
                "original verified_at or moved the deadline on replay",
            )
            shared.psql("DROP TABLE map_runtime_verifications;")
            shared.psql_file("/docker-entrypoint-initdb.d/001-schema.sql")
            for migration in (
                "/migrations/003-map-compiler.sql",
                "/migrations/004-map-runtime-activation.sql",
                "/migrations/005-map-authoring-source.sql",
                "/migrations/006-map-maintenance-window.sql",
                "/migrations/006-map-maintenance-window.sql",
                "/migrations/007-map-activation-command.sql",
                "/migrations/007-map-activation-command.sql",
                "/migrations/008-map-runtime-verification.sql",
                "/migrations/008-map-runtime-verification.sql",
                "/migrations/011-map-runtime-verification-freshness.sql",
                "/migrations/011-map-runtime-verification-freshness.sql",
            ):
                shared.psql_file(migration)
            shared.require(
                shared.psql_scalar(
                    "SELECT concat_ws('|', "
                    "to_regclass('map_maintenance_windows')::text, "
                    "count(*)::text) FROM pg_trigger "
                    "WHERE NOT tgisinternal AND tgname LIKE '%maintenance%gate%' "
                    "AND tgrelid IN ('transport_orders'::regclass, "
                    "'simulations'::regclass);"
                )
                == "map_maintenance_windows|2",
                "maintenance migration did not install its table and admission triggers",
            )
            active_fence_constraint = shared.psql_scalar(
                "SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                "WHERE conrelid = 'map_activation_commands'::regclass "
                "AND conname = "
                "'map_activation_commands_expected_active_pair_check';"
            )
            published_fence_constraint = shared.psql_scalar(
                "SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                "WHERE conrelid = 'map_activation_commands'::regclass "
                "AND conname = "
                "'map_activation_commands_expected_published_pair_check';"
            )
            for required_column in (
                "expected_active_map_version_id IS NOT NULL",
                "expected_active_source_sha256 IS NOT NULL",
                "expected_active_manifest_sha256 IS NOT NULL",
                "expected_activation_generation IS NOT NULL",
            ):
                shared.require(
                    required_column in active_fence_constraint,
                    "activation command ACTIVE fence constraint permits a partial tuple",
                )
            for required_column in (
                "expected_published_map_version_id IS NOT NULL",
                "expected_published_source_sha256 IS NOT NULL",
                "expected_published_manifest_sha256 IS NOT NULL",
            ):
                shared.require(
                    required_column in published_fence_constraint,
                    "activation command PUBLISHED fence constraint permits a partial tuple",
                )

            verification_command_fk = shared.psql_scalar(
                "SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                "WHERE conrelid = 'map_runtime_verifications'::regclass "
                "AND contype = 'f' AND conname = "
                "'map_runtime_verifications_command_target_fk';"
            )
            verification_observed_fk = shared.psql_scalar(
                "SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                "WHERE conrelid = 'map_runtime_verifications'::regclass "
                "AND contype = 'f' AND conname = "
                "'map_runtime_verifications_observed_map_identity_fk';"
            )
            for required_fragment in (
                "site_id, maintenance_window_id, activation_command_id, "
                "expected_map_version_id, expected_source_sha256, "
                "expected_manifest_sha256, expected_activation_generation",
                "site_id, maintenance_window_id, id, target_map_version_id, "
                "target_source_sha256, target_manifest_sha256, "
                "activation_generation",
            ):
                shared.require(
                    required_fragment in verification_command_fk,
                    "runtime verification expected tuple is not fully bound "
                    "to its activation command",
                )
            for required_fragment in (
                "site_id, observed_map_version_id, observed_map_version, "
                "observed_source_sha256, observed_compiler_version, "
                "observed_manifest_sha256",
                "site_id, id, version, source_sha256, compiler_version, "
                "manifest_sha256",
            ):
                shared.require(
                    required_fragment in verification_observed_fk,
                    "runtime verification observed tuple is not fully bound "
                    "to the Site map catalog",
                )
            freshness_policy_constraint = shared.psql_scalar(
                "SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                "WHERE conrelid = 'map_runtime_verifications'::regclass "
                "AND conname = "
                "'map_runtime_verifications_freshness_max_age_check';"
            )
            freshness_deadline_constraint = shared.psql_scalar(
                "SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                "WHERE conrelid = 'map_runtime_verifications'::regclass "
                "AND conname = "
                "'map_runtime_verifications_freshness_deadline_check';"
            )
            freshness_history_index = shared.psql_scalar(
                "SELECT pg_get_indexdef(indexrelid) FROM pg_index "
                "WHERE indexrelid = "
                "'map_runtime_verifications_site_history_idx'::regclass;"
            )
            shared.require(
                "freshness_max_age_seconds >= 30" in freshness_policy_constraint
                and "freshness_max_age_seconds <= 3600"
                in freshness_policy_constraint
                and "fresh_until" in freshness_deadline_constraint
                and "verified_at" in freshness_deadline_constraint
                and "make_interval" in freshness_deadline_constraint
                and "site_id" in freshness_history_index
                and "verified_at DESC" in freshness_history_index
                and "id DESC" in freshness_history_index,
                "runtime verification freshness schema is incomplete",
            )

            environment = shared.compiler_environment(postgres_port)
            original = json.loads(SOURCE_MAP.read_text(encoding="utf-8"))
            site_code = str(original["site"]["code"])
            version_one = str(original["mapVersion"]["version"])
            version_two = "0.2.0"
            version_three = "0.3.0"
            source_two = temporary / "map-v2.json"
            source_three = temporary / "map-v3.json"
            artifacts_one = temporary / "artifacts-v1"
            artifacts_two = temporary / "artifacts-v2"
            artifacts_three = temporary / "artifacts-v3"
            make_version_source(
                original,
                version_two,
                "Maintenance readiness v2",
                version_one,
                source_two,
            )
            make_version_source(
                original,
                version_three,
                "Maintenance readiness v3",
                version_two,
                source_three,
            )

            imported_one = import_publish(
                SOURCE_MAP, artifacts_one, environment, site_code, version_one
            )
            fixture_window_id = shared.open_maintenance_window(
                site_code,
                "map-activation-fixture-open",
                actor="map-activation-postgres-smoke",
            )
            activation_one = activate(
                artifacts_one / "manifest.json",
                environment,
                "establish generation one",
            )
            imported_two = import_publish(
                source_two, artifacts_two, environment, site_code, version_two
            )
            activation_two = activate(
                artifacts_two / "manifest.json",
                environment,
                "establish generation two and rollback target",
            )
            imported_three = import_publish(
                source_three,
                artifacts_three,
                environment,
                site_code,
                version_three,
            )
            shared.close_maintenance_window(
                fixture_window_id,
                "map-activation-fixture-close",
                actor="map-activation-postgres-smoke",
            )
            shared.psql(
                "DELETE FROM map_maintenance_windows WHERE id = "
                f"{shared.sql_literal(fixture_window_id)}::uuid;"
            )
            shared.require(
                shared.psql_scalar(
                    "SELECT count(*) FROM map_maintenance_windows;"
                )
                == "0",
                "fixture maintenance window leaked into the API history",
            )
            no_window_replay, _ = shared.run_compiler(
                [
                    "activate",
                    str(artifacts_two / "manifest.json"),
                    "--actor",
                    "map-activation-postgres-smoke",
                ],
                environment,
                "exact activation replay without a maintenance window",
                expect_success=False,
            )
            shared.require(
                "requires an open maintenance window" in no_window_replay.stdout,
                "exact activation replay bypassed the durable window precondition",
            )

            peer_site_code = "SITE_MAINTENANCE_PEER"
            peer_version = "1.0.0"
            peer_source = temporary / "map-peer.json"
            peer_artifacts = temporary / "artifacts-peer"
            peer_payload = json.loads(json.dumps(original))
            peer_payload["site"] = {
                **peer_payload["site"],
                "code": peer_site_code,
                "name": "Maintenance Peer Site",
            }
            peer_payload["mapVersion"] = {
                "version": peer_version,
                "name": "Cross-Site blocker fixture",
            }
            shared.write_json(peer_source, peer_payload)
            imported_peer = import_publish(
                peer_source,
                peer_artifacts,
                environment,
                peer_site_code,
                peer_version,
            )
            shared.require(
                activation_one.get("runtime", {}).get("generation") == 1
                and activation_two.get("runtime", {}).get("generation") == 2
                and activation_two.get("runtime", {}).get("active", {}).get(
                    "mapVersionId"
                )
                == imported_two.get("mapVersionId")
                and activation_two.get("runtime", {}).get("previous", {}).get(
                    "mapVersionId"
                )
                == imported_one.get("mapVersionId"),
                "map fixture did not establish active and rollback identities",
            )
            invariant_before = map_control_invariant(site_code)

            reader_token = "map-readiness-reader-token"
            operator_token = "map-readiness-operator-token"
            executor_token = "map-activation-executor-token"
            verifier_token = "map-runtime-verifier-token"
            auth_config = {
                "principals": [
                    {
                        "subject": "map-readiness-reader",
                        "tokenSha256": hashlib.sha256(
                            reader_token.encode("utf-8")
                        ).hexdigest(),
                        "permissions": ["map.maintenance.read"],
                    },
                    {
                        "subject": "map-maintenance-operator",
                        "tokenSha256": hashlib.sha256(
                            operator_token.encode("utf-8")
                        ).hexdigest(),
                        "permissions": [
                            "map.maintenance.read",
                            "map.maintenance.operate",
                        ],
                    },
                    {
                        "subject": "map-activation-executor",
                        "tokenSha256": hashlib.sha256(
                            executor_token.encode("utf-8")
                        ).hexdigest(),
                        "permissions": ["map.activation.execute"],
                    },
                    {
                        "subject": "map-runtime-verifier",
                        "tokenSha256": hashlib.sha256(
                            verifier_token.encode("utf-8")
                        ).hexdigest(),
                        "permissions": ["map.runtime.verify"],
                    },
                ]
            }
            map_service_port = shared.available_host_port(18084)
            map_service_environment = environment.copy()
            map_service_environment.update(
                {
                    "MAP_SITE_CODE": site_code,
                    "MAP_SERVICE_HOST": "127.0.0.1",
                    "MAP_SERVICE_PORT": str(map_service_port),
                }
            )
            map_service_process, map_service_url = start_service(
                MAP_SERVICE, map_service_environment, map_service_port
            )
            activation_port = shared.available_host_port(18086)
            activation_environment = environment.copy()
            activation_environment.update(
                {
                    "MAP_SITE_CODE": site_code,
                    "MAP_ACTIVATION_SERVICE_HOST": "127.0.0.1",
                    "MAP_ACTIVATION_SERVICE_PORT": str(activation_port),
                    "MAP_ACTIVATION_AUTH_CONFIG_JSON": json.dumps(
                        auth_config, separators=(",", ":")
                    ),
                    "MAP_RUNTIME_MAP_SERVICE_BASE_URL": map_service_url,
                    "MAP_RUNTIME_MAP_SERVICE_INSTANCE_ID":
                        "map-service-primary",
                    "MAP_RUNTIME_VERIFICATION_TIMEOUT_MS": "1000",
                    "MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS": "300",
                }
            )
            activation_process, activation_url = start_service(
                MAP_ACTIVATION_SERVICE,
                activation_environment,
                activation_port,
            )

            unauthenticated_status, unauthenticated = request_control(
                activation_url, "/api/v1/map-runtime/maintenance"
            )
            require_error(
                unauthenticated_status,
                unauthenticated,
                401,
                "AUTHENTICATION_REQUIRED",
                "unauthenticated maintenance read",
            )
            invalid_status, invalid_auth = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token="not-a-principal",
            )
            require_error(
                invalid_status,
                invalid_auth,
                401,
                "AUTHENTICATION_REQUIRED",
                "unknown bearer token",
            )
            forbidden_status, forbidden = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=reader_token,
                method="POST",
                payload={
                    "reason": "reader must not pause admission",
                    "changeReference": "CHG-DENIED",
                },
                idempotency_key="reader-forbidden-window",
            )
            require_error(
                forbidden_status,
                forbidden,
                403,
                "PERMISSION_DENIED",
                "read-only principal write",
            )
            initial_status, initial = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            initial_data = require_success(
                initial_status, initial, 200, "initial maintenance snapshot"
            )
            shared.require(
                initial_data.get("siteCode") == site_code
                and initial_data.get("principal") == "map-readiness-reader"
                and initial_data.get("window") is None
                and initial_data.get("runtimeReloadRequired") is False
                and initial_data.get("runtimeVerification", {}).get("required")
                is False
                and initial_data.get("runtimeVerification", {}).get("satisfied")
                is False
                and initial_data.get("runtimeVerification", {}).get("status")
                == "NOT_REQUIRED"
                and initial_data.get("runtimeVerification", {}).get("fresh")
                is False
                and initial_data.get("runtimeReverificationRequired") is False
                and initial_data.get("onlineRolloutPerformed") is False
                and initial_data.get("active", {}).get("mapVersionId")
                == imported_two.get("mapVersionId")
                and initial_data.get("previous", {}).get("mapVersionId")
                == imported_one.get("mapVersionId")
                and initial_data.get("currentPublished", {}).get("mapVersionId")
                == imported_three.get("mapVersionId"),
                f"initial readiness identities are wrong: {initial_data}",
            )
            assert_no_artifact_location(initial_data, temporary)

            cross_site_order_id = "ord_map_maintenance_cross_site"
            shared.psql(
                f"""
INSERT INTO transport_orders (
  public_id,
  external_order_id,
  source_system,
  map_version_id,
  map_activation_generation,
  pickup_location_id,
  dropoff_location_id,
  status
)
SELECT
  {shared.sql_literal(cross_site_order_id)},
  'MAP-MAINTENANCE-CROSS-SITE',
  'MANUAL',
  pinned.id,
  runtime.generation,
  pickup.id,
  dropoff.id,
  'CREATED'
FROM map_versions pinned
JOIN sites pinned_site ON pinned_site.id = pinned.site_id
JOIN site_map_runtime runtime
  ON runtime.site_id = pinned.site_id
  AND runtime.active_map_version_id = pinned.id
CROSS JOIN locations pickup
JOIN map_versions endpoint_map ON endpoint_map.id = pickup.map_version_id
JOIN sites endpoint_site ON endpoint_site.id = endpoint_map.site_id
JOIN locations dropoff ON dropoff.map_version_id = endpoint_map.id
WHERE pinned_site.code = {shared.sql_literal(site_code)}
  AND pinned.version = {shared.sql_literal(version_two)}
  AND endpoint_site.code = {shared.sql_literal(peer_site_code)}
  AND endpoint_map.version = {shared.sql_literal(peer_version)}
  AND pickup.code = 'PICK-01'
  AND dropoff.code = 'DROP-01';
"""
            )
            cross_primary_status, cross_primary = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            cross_primary_data = require_success(
                cross_primary_status,
                cross_primary,
                200,
                "pinned-Site cross-Site blocker readiness",
            )
            peer_port = shared.available_host_port(18087)
            peer_environment = activation_environment.copy()
            peer_environment.update(
                {
                    "MAP_SITE_CODE": peer_site_code,
                    "MAP_ACTIVATION_SERVICE_PORT": str(peer_port),
                }
            )
            secondary_activation_process, peer_url = start_service(
                MAP_ACTIVATION_SERVICE,
                peer_environment,
                peer_port,
            )
            cross_peer_status, cross_peer = request_control(
                peer_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            cross_peer_data = require_success(
                cross_peer_status,
                cross_peer,
                200,
                "endpoint-Site cross-Site blocker readiness",
            )
            shared.require(
                cross_primary_data.get("blockers", {}).get("nonTerminalOrders")
                == 1
                and cross_peer_data.get("blockers", {}).get("nonTerminalOrders")
                == 1
                and cross_primary_data.get("blockers", {}).get("clear") is False
                and cross_peer_data.get("blockers", {}).get("clear") is False,
                "cross-Site order was not reported against both related Sites",
            )
            shared.psql(
                "UPDATE transport_orders SET status = 'COMPLETED', "
                "completed_at = now() WHERE public_id = "
                f"{shared.sql_literal(cross_site_order_id)};"
            )
            cross_clear_status, cross_clear = request_control(
                peer_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            cross_clear_data = require_success(
                cross_clear_status,
                cross_clear,
                200,
                "cross-Site blocker drain",
            )
            shared.require(
                cross_clear_data.get("blockers", {}).get("clear") is True,
                "cross-Site order remained a blocker after completion",
            )
            stop_service(secondary_activation_process)
            secondary_activation_process = None

            missing_key_status, missing_key = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload={
                    "reason": "planned map maintenance",
                    "changeReference": "CHG-P5AF1",
                },
            )
            require_error(
                missing_key_status,
                missing_key,
                400,
                "IDEMPOTENCY_KEY_REQUIRED",
                "open without idempotency key",
            )
            invalid_body_status, invalid_body = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload={
                    "reason": "planned map maintenance",
                    "changeReference": "CHG-P5AF1",
                    "actor": "forged-client-actor",
                },
                idempotency_key="open-invalid-body",
            )
            require_error(
                invalid_body_status,
                invalid_body,
                400,
                "VALIDATION_ERROR",
                "open with unknown actor field",
            )

            kernel_port = shared.available_host_port(18080)
            shared.psql(
                "INSERT INTO fleets (public_id, name, vendor, rmf_fleet_name) "
                "VALUES ('sim_fleet', 'Simulation Fleet', 'demo', 'sim_fleet') "
                "ON CONFLICT (public_id) DO UPDATE SET "
                "name = EXCLUDED.name, vendor = EXCLUDED.vendor, "
                "rmf_fleet_name = EXCLUDED.rmf_fleet_name, updated_at = now();"
            )
            kernel_environment = environment.copy()
            kernel_environment.update(
                {
                    "SERVICE_HOST": "127.0.0.1",
                    "SERVICE_PORT": str(kernel_port),
                    "AMR_STORAGE_BACKEND": "postgres",
                    "VDA5050_OUTBOX_DIR": str(temporary / "kernel-outbox"),
                }
            )
            kernel_process, kernel_url = start_service(
                KERNEL_SERVICE, kernel_environment, kernel_port
            )
            existing_status, existing_order = create_order(
                kernel_url,
                f"PRE-WINDOW-{int(time.time() * 1000)}",
                site_code,
            )
            existing_data = require_success(
                existing_status, existing_order, 202, "pre-window order admission"
            )
            existing_order_id = str(existing_data.get("orderId") or "")
            shared.require(existing_order_id != "", "pre-window order has no identity")

            open_payload = {
                "reason": "planned map maintenance",
                "changeReference": "CHG-P5AF1",
            }
            open_key = "open-map-maintenance-p5af1"
            open_status, opened = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload=open_payload,
                idempotency_key=open_key,
            )
            opened_data = require_success(
                open_status, opened, 201, "open maintenance window"
            )
            window = opened_data.get("window", {})
            window_id = str(window.get("windowId") or "")
            shared.require(
                window_id
                and window.get("status") == "OPEN"
                and window.get("openedBy") == "map-maintenance-operator"
                and opened_data.get("idempotentReplay") is False
                and opened_data.get("admissionPaused") is True,
                f"open receipt is incomplete: {opened_data}",
            )

            stop_service(activation_process)
            activation_process = None
            control_down_order_status, control_down_order = create_order(
                kernel_url,
                f"DURING-CONTROL-DOWN-{int(time.time() * 1000)}",
                site_code,
            )
            require_error(
                control_down_order_status,
                control_down_order,
                409,
                "SITE_ORDER_INTAKE_PAUSED",
                "order admission while the control service is down",
            )
            shared.require(
                shared.psql_scalar(
                    "SELECT count(*) FROM transport_orders WHERE external_order_id "
                    "LIKE 'DURING-CONTROL-DOWN-%';"
                )
                == "0",
                "service-independent admission gate left an order row",
            )
            activation_port = shared.available_host_port(18086)
            activation_environment["MAP_ACTIVATION_SERVICE_PORT"] = str(
                activation_port
            )
            activation_process, activation_url = start_service(
                MAP_ACTIVATION_SERVICE,
                activation_environment,
                activation_port,
            )
            replay_status, replayed = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload=open_payload,
                idempotency_key=open_key,
            )
            replayed_data = require_success(
                replay_status, replayed, 200, "replay persisted window open"
            )
            shared.require(
                replayed_data.get("idempotentReplay") is True
                and replayed_data.get("window", {}).get("windowId") == window_id,
                "open replay did not return the durable window identity",
            )
            drift_status, drift = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload={**open_payload, "reason": "payload drift"},
                idempotency_key=open_key,
            )
            require_error(
                drift_status,
                drift,
                409,
                "IDEMPOTENCY_KEY_CONFLICT",
                "open idempotency payload drift",
            )
            second_open_status, second_open = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload=open_payload,
                idempotency_key="open-second-window-conflict",
            )
            require_error(
                second_open_status,
                second_open,
                409,
                "MAP_MAINTENANCE_WINDOW_CONFLICT",
                "second concurrent maintenance window",
            )

            blocked_order_status, blocked_order = create_order(
                kernel_url,
                f"DURING-WINDOW-{int(time.time() * 1000)}",
                site_code,
            )
            require_error(
                blocked_order_status,
                blocked_order,
                409,
                "SITE_ORDER_INTAKE_PAUSED",
                "kernel order admission during maintenance",
            )
            shared.require(
                shared.psql_scalar(
                    "SELECT count(*) FROM transport_orders WHERE external_order_id "
                    "LIKE 'DURING-WINDOW-%';"
                )
                == "0",
                "blocked HTTP order left a database row",
            )

            created_simulation_id = shared.psql_scalar(
                "INSERT INTO simulations (map_version_id, scenario_name, "
                "vehicle_count, status) SELECT runtime.active_map_version_id, "
                "'maintenance gate existing simulation', 1, 'CREATED' "
                "FROM site_map_runtime runtime JOIN sites site "
                "ON site.id = runtime.site_id WHERE site.code = "
                f"{shared.sql_literal(site_code)} RETURNING id::text;"
            )
            shared.require(created_simulation_id != "", "failed to seed CREATED simulation")
            assert_psql_rejected(
                "UPDATE simulations SET status = 'RUNNING', started_at = now() "
                f"WHERE id = {shared.sql_literal(created_simulation_id)}::uuid;",
                "SITE_SIMULATION_ADMISSION_PAUSED",
                "existing simulation start during maintenance",
            )
            assert_psql_rejected(
                "INSERT INTO simulations (map_version_id, scenario_name, "
                "vehicle_count, status) SELECT runtime.active_map_version_id, "
                "'maintenance gate new running simulation', 1, 'STARTING' "
                "FROM site_map_runtime runtime JOIN sites site "
                "ON site.id = runtime.site_id WHERE site.code = "
                f"{shared.sql_literal(site_code)};",
                "SITE_SIMULATION_ADMISSION_PAUSED",
                "new simulation start during maintenance",
            )

            blocked_snapshot_status, blocked_snapshot = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=operator_token,
            )
            blocked_snapshot_data = require_success(
                blocked_snapshot_status,
                blocked_snapshot,
                200,
                "blocked maintenance snapshot",
            )
            blockers = blocked_snapshot_data.get("blockers", {})
            shared.require(
                blocked_snapshot_data.get("window", {}).get("windowId") == window_id
                and blockers.get("nonTerminalOrders") == 1
                and blockers.get("startingSimulations") == 0
                and blockers.get("runningSimulations") == 0
                and blockers.get("clear") is False
                and blocked_snapshot_data.get("actions", {})
                .get("activate", {})
                .get("eligible")
                is False,
                f"readiness blockers are wrong: {blocked_snapshot_data}",
            )

            shared.psql(
                "UPDATE transport_orders SET status = 'COMPLETED', completed_at = now() "
                f"WHERE public_id = {shared.sql_literal(existing_order_id)};"
            )
            ready_status, ready = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=operator_token,
            )
            ready_data = require_success(
                ready_status, ready, 200, "clear maintenance readiness"
            )
            actions = ready_data.get("actions", {})
            shared.require(
                ready_data.get("blockers", {}).get("clear") is True
                and actions.get("activate", {}).get("target", {}).get(
                    "mapVersionId"
                )
                == imported_three.get("mapVersionId")
                and actions.get("activate", {}).get("artifactReady") is True
                and actions.get("activate", {}).get("eligible") is True
                and actions.get("rollback", {}).get("target", {}).get(
                    "mapVersionId"
                )
                == imported_one.get("mapVersionId")
                and actions.get("rollback", {}).get("artifactReady") is True
                and actions.get("rollback", {}).get("eligible") is True,
                f"ready action diagnostics are wrong: {ready_data}",
            )
            assert_no_artifact_location(ready_data, temporary)
            peer_concurrent_window_id = shared.open_maintenance_window(
                peer_site_code,
                "map-activation-peer-concurrent-open",
                actor="map-activation-postgres-smoke",
            )
            verify_concurrent_order_gate_and_activation(
                peer_site_code,
                peer_artifacts / "manifest.json",
                environment,
            )
            shared.close_maintenance_window(
                peer_concurrent_window_id,
                "map-activation-peer-concurrent-close",
                actor="map-activation-postgres-smoke",
            )

            ui_map_path = artifacts_three / "ui-map.json"
            ui_map_bytes = ui_map_path.read_bytes()
            ui_map_path.write_bytes(ui_map_bytes + b"\n")
            tampered_status, tampered = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=operator_token,
            )
            tampered_data = require_success(
                tampered_status, tampered, 200, "tampered artifact readiness"
            )
            shared.require(
                tampered_data.get("actions", {})
                .get("activate", {})
                .get("artifactReady")
                is False
                and tampered_data.get("actions", {})
                .get("activate", {})
                .get("eligible")
                is False
                and "ARTIFACT_INTEGRITY_FAILED"
                in tampered_data.get("actions", {})
                .get("activate", {})
                .get("reasons", [])
                and tampered_data.get("actions", {})
                .get("rollback", {})
                .get("artifactReady")
                is True,
                "tampered candidate bundle was reported ready",
            )
            assert_no_artifact_location(tampered_data, temporary)
            ui_map_path.write_bytes(ui_map_bytes)

            active = ready_data.get("active", {})
            expected_active = {
                key: active.get(key)
                for key in (
                    "mapVersionId",
                    "sourceSha256",
                    "manifestSha256",
                    "activationGeneration",
                )
            }
            stale_expected = dict(expected_active)
            stale_expected["activationGeneration"] = int(
                stale_expected["activationGeneration"]
            ) + 1
            close_path = (
                f"/api/v1/map-runtime/maintenance-windows/{window_id}/close"
            )
            stale_close_status, stale_close = request_control(
                activation_url,
                close_path,
                token=operator_token,
                method="POST",
                payload={
                    "reason": "maintenance verification complete",
                    "verificationReference": "VERIFY-P5AF1",
                    "runtimeVerificationId": None,
                    "expectedActive": stale_expected,
                },
                idempotency_key="close-stale-runtime-fence",
            )
            require_error(
                stale_close_status,
                stale_close,
                412,
                "MAP_RUNTIME_PRECONDITION_FAILED",
                "close with stale active runtime",
            )
            close_payload = {
                "reason": "maintenance verification complete",
                "verificationReference": "VERIFY-P5AF1",
                "runtimeVerificationId": None,
                "expectedActive": expected_active,
            }
            close_key = "close-map-maintenance-p5af1"
            close_status, closed = request_control(
                activation_url,
                close_path,
                token=operator_token,
                method="POST",
                payload=close_payload,
                idempotency_key=close_key,
            )
            closed_data = require_success(
                close_status, closed, 200, "close maintenance window"
            )
            shared.require(
                closed_data.get("window", {}).get("status") == "CLOSED"
                and closed_data.get("window", {}).get("closedBy")
                == "map-maintenance-operator"
                and closed_data.get("window", {}).get("verificationReference")
                == "VERIFY-P5AF1"
                and closed_data.get("idempotentReplay") is False
                and closed_data.get("admissionPaused") is False,
                f"close receipt is incomplete: {closed_data}",
            )
            close_replay_status, close_replay = request_control(
                activation_url,
                close_path,
                token=operator_token,
                method="POST",
                payload=close_payload,
                idempotency_key=close_key,
            )
            close_replay_data = require_success(
                close_replay_status,
                close_replay,
                200,
                "replay maintenance close",
            )
            shared.require(
                close_replay_data.get("idempotentReplay") is True
                and close_replay_data.get("window", {}).get("windowId")
                == window_id,
                "close replay lost the durable window identity",
            )
            close_drift_status, close_drift = request_control(
                activation_url,
                close_path,
                token=operator_token,
                method="POST",
                payload={**close_payload, "reason": "close payload drift"},
                idempotency_key=close_key,
            )
            require_error(
                close_drift_status,
                close_drift,
                409,
                "IDEMPOTENCY_KEY_CONFLICT",
                "close idempotency payload drift",
            )

            late_open_replay_status, late_open_replay = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload=open_payload,
                idempotency_key=open_key,
            )
            late_open_replay_data = require_success(
                late_open_replay_status,
                late_open_replay,
                200,
                "replay open after the durable window was closed",
            )
            shared.require(
                late_open_replay_data.get("idempotentReplay") is True
                and late_open_replay_data.get("admissionPaused") is False
                and late_open_replay_data.get("window", {}).get("windowId")
                == window_id
                and late_open_replay_data.get("window", {}).get("status")
                == "CLOSED",
                "late open replay did not expose the window's durable CLOSED state",
            )

            followup_open_payload = {
                "reason": "verify historical replay gate semantics",
                "changeReference": "CHG-P5AF1-REPLAY",
            }
            followup_open_key = "open-map-maintenance-followup"
            followup_open_status, followup_open = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload=followup_open_payload,
                idempotency_key=followup_open_key,
            )
            followup_open_data = require_success(
                followup_open_status,
                followup_open,
                201,
                "open follow-up maintenance window",
            )
            followup_window_id = str(
                followup_open_data.get("window", {}).get("windowId") or ""
            )
            shared.require(
                followup_window_id
                and followup_open_data.get("admissionPaused") is True,
                "follow-up maintenance window did not pause Site admission",
            )
            historical_open_status, historical_open = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows",
                token=operator_token,
                method="POST",
                payload=open_payload,
                idempotency_key=open_key,
            )
            historical_open_data = require_success(
                historical_open_status,
                historical_open,
                200,
                "historical open replay under a later window",
            )
            historical_close_status, historical_close = request_control(
                activation_url,
                close_path,
                token=operator_token,
                method="POST",
                payload=close_payload,
                idempotency_key=close_key,
            )
            historical_close_data = require_success(
                historical_close_status,
                historical_close,
                200,
                "historical close replay under a later window",
            )
            shared.require(
                historical_open_data.get("window", {}).get("status") == "CLOSED"
                and historical_open_data.get("admissionPaused") is True
                and historical_close_data.get("window", {}).get("status")
                == "CLOSED"
                and historical_close_data.get("admissionPaused") is True,
                "historical receipts did not report the current Site admission gate",
            )

            execution_snapshot_status, execution_snapshot = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            execution_snapshot_data = require_success(
                execution_snapshot_status,
                execution_snapshot,
                200,
                "pre-execution maintenance snapshot",
            )
            activation_target = catalog_fence(
                execution_snapshot_data.get("actions", {})
                .get("activate", {})
                .get("target", {})
            )
            activation_expected_active = active_fence(
                execution_snapshot_data.get("active", {})
            )
            activation_expected_published = catalog_fence(
                execution_snapshot_data.get("currentPublished", {})
            )
            shared.require(
                execution_snapshot_data.get("window", {}).get("windowId")
                == followup_window_id
                and execution_snapshot_data.get("blockers", {}).get("clear") is True
                and execution_snapshot_data.get("actions", {})
                .get("activate", {})
                .get("eligible")
                is True
                and activation_target["mapVersionId"]
                == imported_three.get("mapVersionId"),
                f"follow-up window was not ready for approved execution: "
                f"{execution_snapshot_data}",
            )
            activation_command_path = (
                "/api/v1/map-runtime/maintenance-windows/"
                f"{followup_window_id}/activation-commands"
            )
            activation_command_payload = {
                "operation": "ACTIVATE",
                "target": activation_target,
                "expectedActive": activation_expected_active,
                "expectedPublished": activation_expected_published,
                "approvalReference": "CAB-P5AF2A-ACTIVATE",
                "reason": "execute approved HTTP map activation",
            }
            forbidden_execute_status, forbidden_execute = request_control(
                activation_url,
                activation_command_path,
                token=operator_token,
                method="POST",
                payload=activation_command_payload,
                idempotency_key="execute-forbidden-maintenance-operator",
            )
            require_error(
                forbidden_execute_status,
                forbidden_execute,
                403,
                "PERMISSION_DENIED",
                "maintenance operator without map.activation.execute",
            )
            missing_execute_key_status, missing_execute_key = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload=activation_command_payload,
            )
            require_error(
                missing_execute_key_status,
                missing_execute_key,
                400,
                "IDEMPOTENCY_KEY_REQUIRED",
                "activation command without idempotency key",
            )

            activation_command_key = "execute-approved-map-v3"
            execute_status, executed = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload=activation_command_payload,
                idempotency_key=activation_command_key,
            )
            executed_data = require_success(
                execute_status, executed, 201, "execute approved map activation"
            )
            expected_receipt_fields = {
                "commandId",
                "windowId",
                "siteCode",
                "operation",
                "target",
                "previousMapVersionId",
                "activationEventId",
                "activationGeneration",
                "executedBy",
                "reason",
                "approvalReference",
                "executedAt",
                "idempotentReplay",
                "runtimeChanged",
                "runtimeReloadRequired",
                "onlineRolloutPerformed",
            }
            shared.require(
                set(executed_data) == expected_receipt_fields
                and executed_data.get("windowId") == followup_window_id
                and executed_data.get("siteCode") == site_code
                and executed_data.get("operation") == "ACTIVATE"
                and executed_data.get("target") == activation_target
                and executed_data.get("previousMapVersionId")
                == imported_two.get("mapVersionId")
                and executed_data.get("activationGeneration") == 3
                and executed_data.get("executedBy") == "map-activation-executor"
                and executed_data.get("reason")
                == activation_command_payload["reason"]
                and executed_data.get("approvalReference")
                == activation_command_payload["approvalReference"]
                and executed_data.get("idempotentReplay") is False
                and executed_data.get("runtimeChanged") is True
                and executed_data.get("runtimeReloadRequired") is True
                and executed_data.get("onlineRolloutPerformed") is False,
                f"approved ACTIVATE receipt is incomplete: {executed_data}",
            )
            assert_no_artifact_location(executed_data, temporary)

            activation_command_id = executed_data.get("commandId")
            shared.require(
                isinstance(activation_command_id, str)
                and len(activation_command_id) == 36,
                "approved ACTIVATE receipt has no durable command ID",
            )
            mixed_mode_invariant = map_control_invariant(site_code)
            mixed_mode_cli, _ = shared.run_compiler(
                [
                    "rollback",
                    str(artifacts_two / "manifest.json"),
                    "--actor",
                    "map-activation-postgres-smoke",
                    "--reason",
                    "mixed CLI rollback after HTTP activation command",
                ],
                environment,
                "direct CLI rollback after HTTP activation command",
                expect_success=False,
            )
            shared.require(
                "direct CLI map activation is disabled"
                in mixed_mode_cli.stdout
                and map_control_invariant(site_code) == mixed_mode_invariant
                and shared.psql_scalar(
                    "SELECT count(*) FROM map_activation_commands command "
                    "JOIN sites site ON site.id = command.site_id "
                    f"WHERE site.code = {shared.sql_literal(site_code)};"
                )
                == "1",
                "direct CLI rollback crossed the HTTP activation command boundary",
            )

            command_literal = shared.sql_literal(activation_command_id)
            require_psql_rejected(
                "INSERT INTO map_runtime_verifications ("
                "site_id, maintenance_window_id, activation_command_id, "
                "expected_map_version_id, expected_source_sha256, "
                "expected_manifest_sha256, expected_activation_generation, "
                "observed_map_version_id, observed_map_version, "
                "observed_source_sha256, observed_compiler_version, "
                "observed_manifest_sha256, observed_activation_generation, "
                "map_service_instance_id, verified_by, reason, "
                "adapter_evidence_reference, idempotency_key, request_sha256) "
                "SELECT command.site_id, command.maintenance_window_id, "
                "command.id, command.target_map_version_id, "
                "command.target_source_sha256, command.target_manifest_sha256, "
                "command.activation_generation + 1, "
                "command.target_map_version_id, map.version, "
                "command.target_source_sha256, map.compiler_version, "
                "command.target_manifest_sha256, "
                "command.activation_generation + 1, "
                "'forged-map-service', 'forged-writer', "
                "'forged command generation', 'FORGED-COMMAND-TUPLE', "
                "'forged-command-tuple', repeat('a', 64) "
                "FROM map_activation_commands command "
                "JOIN map_versions map ON map.site_id = command.site_id "
                "AND map.id = command.target_map_version_id "
                f"WHERE command.id = {command_literal}::uuid;",
                "map_runtime_verifications_command_target_fk",
                "runtime verification with a forged command generation",
            )
            require_psql_rejected(
                "INSERT INTO map_runtime_verifications ("
                "site_id, maintenance_window_id, activation_command_id, "
                "expected_map_version_id, expected_source_sha256, "
                "expected_manifest_sha256, expected_activation_generation, "
                "observed_map_version_id, observed_map_version, "
                "observed_source_sha256, observed_compiler_version, "
                "observed_manifest_sha256, observed_activation_generation, "
                "map_service_instance_id, verified_by, reason, "
                "adapter_evidence_reference, idempotency_key, request_sha256) "
                "SELECT command.site_id, command.maintenance_window_id, "
                "command.id, command.target_map_version_id, "
                "command.target_source_sha256, command.target_manifest_sha256, "
                "command.activation_generation, command.target_map_version_id, "
                "map.version || '-forged', command.target_source_sha256, "
                "map.compiler_version, command.target_manifest_sha256, "
                "command.activation_generation, 'forged-map-service', "
                "'forged-writer', 'forged observed version', "
                "'FORGED-OBSERVED-TUPLE', 'forged-observed-tuple', "
                "repeat('b', 64) "
                "FROM map_activation_commands command "
                "JOIN map_versions map ON map.site_id = command.site_id "
                "AND map.id = command.target_map_version_id "
                f"WHERE command.id = {command_literal}::uuid;",
                "map_runtime_verifications_observed_map_identity_fk",
                "runtime verification with forged observed map metadata",
            )
            shared.require(
                runtime_verification_count(site_code) == 0,
                "rejected forged runtime verification leaked into the ledger",
            )

            stop_service(activation_process)
            activation_process = None
            activation_port = shared.available_host_port(18086)
            activation_environment["MAP_ACTIVATION_SERVICE_PORT"] = str(
                activation_port
            )
            activation_process, activation_url = start_service(
                MAP_ACTIVATION_SERVICE,
                activation_environment,
                activation_port,
            )
            replay_command_status, replay_command = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload=activation_command_payload,
                idempotency_key=activation_command_key,
            )
            replay_command_data = require_success(
                replay_command_status,
                replay_command,
                200,
                "replay approved activation after service restart",
            )
            shared.require(
                replay_command_data.get("idempotentReplay") is True
                and all(
                    replay_command_data.get(field) == executed_data.get(field)
                    for field in expected_receipt_fields - {"idempotentReplay"}
                ),
                "durable ACTIVATE replay changed its original receipt",
            )
            drift_command_status, drift_command = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload={
                    **activation_command_payload,
                    "reason": "same key with changed execution reason",
                },
                idempotency_key=activation_command_key,
            )
            require_error(
                drift_command_status,
                drift_command,
                409,
                "IDEMPOTENCY_KEY_CONFLICT",
                "activation command idempotency payload drift",
            )

            active_v3_status, active_v3_snapshot = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            active_v3_data = require_success(
                active_v3_status,
                active_v3_snapshot,
                200,
                "post-ACTIVATE maintenance snapshot",
            )
            active_v3 = active_fence(active_v3_data.get("active", {}))
            published_v3 = catalog_fence(
                active_v3_data.get("currentPublished", {})
            )
            shared.require(
                active_v3["mapVersionId"] == imported_three.get("mapVersionId")
                and active_v3["activationGeneration"] == 3
                and published_v3 == activation_target
                and active_v3_data.get("actions", {})
                .get("activate", {})
                .get("eligible")
                is False
                and "TARGET_ALREADY_ACTIVE"
                in active_v3_data.get("actions", {})
                .get("activate", {})
                .get("reasons", []),
                f"ACTIVATE did not expose the new desired runtime: {active_v3_data}",
            )
            runtime_verification_path = (
                "/api/v1/map-runtime/maintenance-windows/"
                f"{followup_window_id}/runtime-verifications"
            )
            verification_one_payload = {
                "activationCommandId": executed_data.get("commandId"),
                "expectedActive": active_v3,
                "adapterEvidenceReference": "RUNBOOK-ADAPTER-GEN-3",
                "reason": "verify generation three runtime reload",
            }
            verifier_read_status, verifier_read = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=verifier_token,
            )
            require_error(
                verifier_read_status,
                verifier_read,
                403,
                "PERMISSION_DENIED",
                "verify-only principal maintenance read",
            )
            verifier_execute_status, verifier_execute = request_control(
                activation_url,
                activation_command_path,
                token=verifier_token,
                method="POST",
                payload=activation_command_payload,
                idempotency_key="verify-only-forbidden-execute",
            )
            require_error(
                verifier_execute_status,
                verifier_execute,
                403,
                "PERMISSION_DENIED",
                "verify-only principal activation execute",
            )
            reader_verify_status, reader_verify = request_control(
                activation_url,
                runtime_verification_path,
                token=reader_token,
                method="POST",
                payload=verification_one_payload,
                idempotency_key="read-only-forbidden-verify",
            )
            require_error(
                reader_verify_status,
                reader_verify,
                403,
                "PERMISSION_DENIED",
                "read-only principal runtime verification",
            )
            executor_verify_status, executor_verify = request_control(
                activation_url,
                runtime_verification_path,
                token=executor_token,
                method="POST",
                payload=verification_one_payload,
                idempotency_key="execute-only-forbidden-verify",
            )
            require_error(
                executor_verify_status,
                executor_verify,
                403,
                "PERMISSION_DENIED",
                "execute-only principal runtime verification",
            )
            operator_verify_status, operator_verify = request_control(
                activation_url,
                runtime_verification_path,
                token=operator_token,
                method="POST",
                payload=verification_one_payload,
                idempotency_key="operate-only-forbidden-verify",
            )
            require_error(
                operator_verify_status,
                operator_verify,
                403,
                "PERMISSION_DENIED",
                "maintenance operator runtime verification",
            )
            shared.require(
                runtime_verification_count(site_code) == 0,
                "permission checks created a runtime verification row",
            )

            verification_one_key = "verify-runtime-generation-three"
            stale_probe_status, stale_probe = request_control(
                activation_url,
                runtime_verification_path,
                token=verifier_token,
                method="POST",
                payload=verification_one_payload,
                idempotency_key=verification_one_key,
            )
            require_error(
                stale_probe_status,
                stale_probe,
                412,
                "MAP_RUNTIME_VERIFICATION_FAILED",
                "generation-three verification against stale Map Service",
            )
            shared.require(
                runtime_verification_count(site_code) == 0,
                "failed stale Map Service probe persisted a verification row",
            )

            stop_service(map_service_process)
            map_service_process = None
            map_service_process, map_service_url = start_service(
                MAP_SERVICE, map_service_environment, map_service_port
            )
            shared.require(
                map_service_url
                == activation_environment["MAP_RUNTIME_MAP_SERVICE_BASE_URL"],
                "Map Service restart changed the fixed verification target",
            )
            verification_one_status, verification_one = request_control(
                activation_url,
                runtime_verification_path,
                token=verifier_token,
                method="POST",
                payload=verification_one_payload,
                idempotency_key=verification_one_key,
            )
            verification_one_data = require_success(
                verification_one_status,
                verification_one,
                201,
                "record generation-three runtime verification",
            )
            expected_verification_fields = {
                "verificationId",
                "windowId",
                "activationCommandId",
                "siteCode",
                "expectedActive",
                "observedMapService",
                "mapServiceInstanceId",
                "verifiedBy",
                "reason",
                "adapterEvidenceReference",
                "verifiedAt",
                "freshnessMaxAgeSeconds",
                "freshUntil",
                "fresh",
                "idempotentReplay",
                "mapServiceVerifiedBySystem",
                "manifestPathVerifiedBy",
                "adapterEvidenceKind",
                "adapterVerifiedBySystem",
                "adapterAckCollected",
                "runtimeReloadRequired",
                "onlineRolloutPerformed",
            }
            verification_one_id = str(
                verification_one_data.get("verificationId") or ""
            )
            observed_one = verification_one_data.get("observedMapService", {})
            shared.require(
                set(verification_one_data) == expected_verification_fields
                and verification_one_id
                and verification_one_data.get("windowId") == followup_window_id
                and verification_one_data.get("activationCommandId")
                == executed_data.get("commandId")
                and verification_one_data.get("siteCode") == site_code
                and verification_one_data.get("expectedActive") == active_v3
                and observed_one.get("mapVersionId")
                == imported_three.get("mapVersionId")
                and observed_one.get("mapVersion") == version_three
                and observed_one.get("sourceSha256")
                == active_v3["sourceSha256"]
                and isinstance(observed_one.get("compilerVersion"), str)
                and bool(observed_one.get("compilerVersion"))
                and observed_one.get("manifestSha256")
                == active_v3["manifestSha256"]
                and observed_one.get("activationGeneration") == 3
                and verification_one_data.get("mapServiceInstanceId")
                == "map-service-primary"
                and verification_one_data.get("verifiedBy")
                == "map-runtime-verifier"
                and verification_one_data.get("reason")
                == verification_one_payload["reason"]
                and verification_one_data.get("adapterEvidenceReference")
                == verification_one_payload["adapterEvidenceReference"]
                and isinstance(verification_one_data.get("verifiedAt"), str)
                and bool(verification_one_data.get("verifiedAt"))
                and verification_one_data.get("freshnessMaxAgeSeconds") == 300
                and isinstance(verification_one_data.get("freshUntil"), str)
                and bool(verification_one_data.get("freshUntil"))
                and verification_one_data.get("fresh") is True
                and verification_one_data.get("idempotentReplay") is False
                and verification_one_data.get("mapServiceVerifiedBySystem")
                is True
                and verification_one_data.get("manifestPathVerifiedBy")
                == "MAP_SERVICE_DB_BUNDLE_LOAD"
                and verification_one_data.get("adapterEvidenceKind")
                == "EXTERNAL_REFERENCE"
                and verification_one_data.get("adapterVerifiedBySystem")
                is False
                and verification_one_data.get("adapterAckCollected") is False
                and verification_one_data.get("runtimeReloadRequired") is False
                and verification_one_data.get("onlineRolloutPerformed") is False,
                f"generation-three verification receipt is incomplete: "
                f"{verification_one_data}",
            )
            assert_no_artifact_location(verification_one_data, temporary)
            verified_snapshot_status, verified_snapshot = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            verified_snapshot_data = require_success(
                verified_snapshot_status,
                verified_snapshot,
                200,
                "generation-three verified maintenance snapshot",
            )
            verified_state = verified_snapshot_data.get(
                "runtimeVerification", {}
            )
            shared.require(
                verified_state.get("required") is True
                and verified_state.get("satisfied") is True
                and verified_state.get("status") == "FRESH"
                and verified_state.get("verificationId") == verification_one_id
                and verified_state.get("activationCommandId")
                == executed_data.get("commandId")
                and verified_state.get("mapServiceEvidence") == "LIVE_PROBE"
                and verified_state.get("adapterEvidence")
                == "EXTERNAL_REFERENCE"
                and verified_state.get("adapterAckCollected") is False
                and verified_state.get("verifiedAt")
                == verification_one_data.get("verifiedAt")
                and verified_state.get("freshnessMaxAgeSeconds") == 300
                and verified_state.get("freshUntil")
                == verification_one_data.get("freshUntil")
                and verified_state.get("fresh") is True
                and verified_snapshot_data.get("runtimeReloadRequired") is False
                and verified_snapshot_data.get("runtimeReverificationRequired")
                is False
                and verified_snapshot_data.get("onlineRolloutPerformed") is False,
                f"generation-three verification was not reflected in snapshot: "
                f"{verified_snapshot_data}",
            )
            verification_one_replay_status, verification_one_replay = (
                request_control(
                    activation_url,
                    runtime_verification_path,
                    token=verifier_token,
                    method="POST",
                    payload=verification_one_payload,
                    idempotency_key=verification_one_key,
                )
            )
            verification_one_replay_data = require_success(
                verification_one_replay_status,
                verification_one_replay,
                200,
                "replay generation-three runtime verification",
            )
            shared.require(
                verification_one_replay_data.get("idempotentReplay") is True
                and all(
                    verification_one_replay_data.get(field)
                    == verification_one_data.get(field)
                    for field in expected_verification_fields
                    - {"idempotentReplay"}
                )
                and runtime_verification_count(site_code) == 1,
                "generation-three verification replay changed its receipt or row count",
            )
            stale_runtime_status, stale_runtime = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload={
                    **activation_command_payload,
                    "expectedPublished": published_v3,
                    "approvalReference": "CAB-P5AF2A-STALE-ACTIVE",
                },
                idempotency_key="execute-stale-active-fence",
            )
            require_error(
                stale_runtime_status,
                stale_runtime,
                412,
                "MAP_RUNTIME_PRECONDITION_FAILED",
                "activation command with stale ACTIVE fence",
            )
            already_active_status, already_active = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload={
                    **activation_command_payload,
                    "expectedActive": active_v3,
                    "expectedPublished": published_v3,
                    "approvalReference": "CAB-P5AF2A-ALREADY-ACTIVE",
                },
                idempotency_key="execute-new-key-already-active",
            )
            require_error(
                already_active_status,
                already_active,
                409,
                "MAP_ACTIVATION_COMMAND_CONFLICT",
                "new activation command targeting the ACTIVE map",
            )

            rollback_target = catalog_fence(
                active_v3_data.get("actions", {})
                .get("rollback", {})
                .get("target", {})
            )
            rollback_payload = {
                "operation": "ROLLBACK",
                "target": rollback_target,
                "expectedActive": active_v3,
                "expectedPublished": published_v3,
                "approvalReference": "CAB-P5AF2A-ROLLBACK",
                "reason": "execute approved HTTP map rollback",
            }
            rollback_key = "execute-approved-map-rollback-v2"
            rollback_status, rolled_back = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload=rollback_payload,
                idempotency_key=rollback_key,
            )
            rollback_data = require_success(
                rollback_status, rolled_back, 201, "execute approved map rollback"
            )
            shared.require(
                set(rollback_data) == expected_receipt_fields
                and rollback_data.get("operation") == "ROLLBACK"
                and rollback_data.get("target") == rollback_target
                and rollback_data.get("previousMapVersionId")
                == imported_three.get("mapVersionId")
                and rollback_data.get("activationGeneration") == 4
                and rollback_data.get("executedBy") == "map-activation-executor"
                and rollback_data.get("approvalReference")
                == rollback_payload["approvalReference"]
                and rollback_data.get("idempotentReplay") is False
                and rollback_data.get("runtimeChanged") is True
                and rollback_data.get("runtimeReloadRequired") is True
                and rollback_data.get("onlineRolloutPerformed") is False,
                f"approved ROLLBACK receipt is incomplete: {rollback_data}",
            )
            rollback_replay_status, rollback_replay = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload=rollback_payload,
                idempotency_key=rollback_key,
            )
            rollback_replay_data = require_success(
                rollback_replay_status,
                rollback_replay,
                200,
                "replay approved map rollback",
            )
            shared.require(
                rollback_replay_data.get("idempotentReplay") is True
                and all(
                    rollback_replay_data.get(field) == rollback_data.get(field)
                    for field in expected_receipt_fields - {"idempotentReplay"}
                ),
                "durable ROLLBACK replay changed its original receipt",
            )
            late_activation_replay_status, late_activation_replay = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload=activation_command_payload,
                idempotency_key=activation_command_key,
            )
            late_activation_replay_data = require_success(
                late_activation_replay_status,
                late_activation_replay,
                200,
                "replay activation after later runtime mutation",
            )
            shared.require(
                late_activation_replay_data.get("idempotentReplay") is True
                and late_activation_replay_data.get("commandId")
                == executed_data.get("commandId")
                and late_activation_replay_data.get("activationGeneration") == 3,
                "historical ACTIVATE replay followed the newer runtime state",
            )
            final_snapshot_status, final_snapshot = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            final_snapshot_data = require_success(
                final_snapshot_status,
                final_snapshot,
                200,
                "post-ROLLBACK maintenance snapshot",
            )
            final_expected_active = active_fence(
                final_snapshot_data.get("active", {})
            )
            shared.require(
                final_expected_active["mapVersionId"]
                == imported_two.get("mapVersionId")
                and final_expected_active["activationGeneration"] == 4
                and final_snapshot_data.get("previous", {}).get("mapVersionId")
                == imported_three.get("mapVersionId")
                and final_snapshot_data.get("currentPublished", {}).get(
                    "mapVersionId"
                )
                == imported_two.get("mapVersionId"),
                f"ROLLBACK did not restore the approved runtime: {final_snapshot_data}",
            )
            rollback_verification_state = final_snapshot_data.get(
                "runtimeVerification", {}
            )
            shared.require(
                rollback_verification_state.get("required") is True
                and rollback_verification_state.get("satisfied") is False
                and rollback_verification_state.get("status")
                == "RELOAD_REQUIRED"
                and rollback_verification_state.get("verificationId") is None
                and rollback_verification_state.get("activationCommandId")
                == rollback_data.get("commandId")
                and rollback_verification_state.get("mapServiceEvidence") is None
                and rollback_verification_state.get("adapterEvidence") is None
                and rollback_verification_state.get("adapterAckCollected")
                is False
                and rollback_verification_state.get("verifiedAt") is None
                and rollback_verification_state.get("freshnessMaxAgeSeconds")
                is None
                and rollback_verification_state.get("freshUntil") is None
                and rollback_verification_state.get("fresh") is False
                and final_snapshot_data.get("runtimeReloadRequired") is True
                and final_snapshot_data.get("runtimeReverificationRequired")
                is False
                and final_snapshot_data.get("onlineRolloutPerformed") is False,
                "ROLLBACK incorrectly reused the generation-three verification",
            )
            followup_close_path = (
                "/api/v1/map-runtime/maintenance-windows/"
                f"{followup_window_id}/close"
            )
            missing_verification_close_payload = {
                "reason": "rollback verification is still missing",
                "verificationReference": "VERIFY-P5AF2B-MISSING",
                "runtimeVerificationId": None,
                "expectedActive": final_expected_active,
            }
            missing_verification_close_status, missing_verification_close = (
                request_control(
                    activation_url,
                    followup_close_path,
                    token=operator_token,
                    method="POST",
                    payload=missing_verification_close_payload,
                    idempotency_key="close-followup-missing-verification",
                )
            )
            require_error(
                missing_verification_close_status,
                missing_verification_close,
                412,
                "MAP_RUNTIME_PRECONDITION_FAILED",
                "close after rollback without current runtime verification",
            )
            stale_verification_close_payload = {
                **missing_verification_close_payload,
                "reason": "old activation verification must be stale",
                "verificationReference": "VERIFY-P5AF2B-STALE",
                "runtimeVerificationId": verification_one_id,
            }
            stale_verification_close_status, stale_verification_close = (
                request_control(
                    activation_url,
                    followup_close_path,
                    token=operator_token,
                    method="POST",
                    payload=stale_verification_close_payload,
                    idempotency_key="close-followup-stale-verification",
                )
            )
            require_error(
                stale_verification_close_status,
                stale_verification_close,
                412,
                "MAP_RUNTIME_PRECONDITION_FAILED",
                "close after rollback with generation-three verification",
            )

            verification_two_payload = {
                "activationCommandId": rollback_data.get("commandId"),
                "expectedActive": final_expected_active,
                "adapterEvidenceReference": "RUNBOOK-ADAPTER-GEN-4",
                "reason": "verify generation four rollback reload",
            }
            verification_two_key = "verify-runtime-generation-four"
            stale_rollback_probe_status, stale_rollback_probe = request_control(
                activation_url,
                runtime_verification_path,
                token=verifier_token,
                method="POST",
                payload=verification_two_payload,
                idempotency_key=verification_two_key,
            )
            require_error(
                stale_rollback_probe_status,
                stale_rollback_probe,
                412,
                "MAP_RUNTIME_VERIFICATION_FAILED",
                "generation-four verification against generation-three instance",
            )
            shared.require(
                runtime_verification_count(site_code) == 1,
                "failed rollback probe persisted a second verification row",
            )

            stop_service(map_service_process)
            map_service_process = None
            map_service_process, map_service_url = start_service(
                MAP_SERVICE, map_service_environment, map_service_port
            )
            shared.require(
                map_service_url
                == activation_environment["MAP_RUNTIME_MAP_SERVICE_BASE_URL"],
                "rollback Map Service restart changed the fixed target",
            )
            verification_two_status, verification_two = request_control(
                activation_url,
                runtime_verification_path,
                token=verifier_token,
                method="POST",
                payload=verification_two_payload,
                idempotency_key=verification_two_key,
            )
            verification_two_data = require_success(
                verification_two_status,
                verification_two,
                201,
                "record generation-four runtime verification",
            )
            verification_two_id = str(
                verification_two_data.get("verificationId") or ""
            )
            observed_two = verification_two_data.get("observedMapService", {})
            shared.require(
                set(verification_two_data) == expected_verification_fields
                and verification_two_id
                and verification_two_id != verification_one_id
                and verification_two_data.get("windowId") == followup_window_id
                and verification_two_data.get("activationCommandId")
                == rollback_data.get("commandId")
                and verification_two_data.get("siteCode") == site_code
                and verification_two_data.get("expectedActive")
                == final_expected_active
                and observed_two.get("mapVersionId")
                == imported_two.get("mapVersionId")
                and observed_two.get("mapVersion") == version_two
                and observed_two.get("sourceSha256")
                == final_expected_active["sourceSha256"]
                and isinstance(observed_two.get("compilerVersion"), str)
                and bool(observed_two.get("compilerVersion"))
                and observed_two.get("manifestSha256")
                == final_expected_active["manifestSha256"]
                and observed_two.get("activationGeneration") == 4
                and verification_two_data.get("mapServiceInstanceId")
                == "map-service-primary"
                and verification_two_data.get("verifiedBy")
                == "map-runtime-verifier"
                and verification_two_data.get("reason")
                == verification_two_payload["reason"]
                and verification_two_data.get("adapterEvidenceReference")
                == verification_two_payload["adapterEvidenceReference"]
                and isinstance(verification_two_data.get("verifiedAt"), str)
                and bool(verification_two_data.get("verifiedAt"))
                and verification_two_data.get("freshnessMaxAgeSeconds") == 300
                and isinstance(verification_two_data.get("freshUntil"), str)
                and bool(verification_two_data.get("freshUntil"))
                and verification_two_data.get("fresh") is True
                and verification_two_data.get("idempotentReplay") is False
                and verification_two_data.get("mapServiceVerifiedBySystem")
                is True
                and verification_two_data.get("manifestPathVerifiedBy")
                == "MAP_SERVICE_DB_BUNDLE_LOAD"
                and verification_two_data.get("adapterEvidenceKind")
                == "EXTERNAL_REFERENCE"
                and verification_two_data.get("adapterVerifiedBySystem")
                is False
                and verification_two_data.get("adapterAckCollected") is False
                and verification_two_data.get("runtimeReloadRequired") is False
                and verification_two_data.get("onlineRolloutPerformed") is False
                and runtime_verification_count(site_code) == 2,
                f"generation-four verification receipt is incomplete: "
                f"{verification_two_data}",
            )
            assert_no_artifact_location(verification_two_data, temporary)
            verified_rollback_status, verified_rollback = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            verified_rollback_data = require_success(
                verified_rollback_status,
                verified_rollback,
                200,
                "generation-four verified maintenance snapshot",
            )
            verified_rollback_state = verified_rollback_data.get(
                "runtimeVerification", {}
            )
            shared.require(
                verified_rollback_state.get("required") is True
                and verified_rollback_state.get("satisfied") is True
                and verified_rollback_state.get("status") == "FRESH"
                and verified_rollback_state.get("verificationId")
                == verification_two_id
                and verified_rollback_state.get("activationCommandId")
                == rollback_data.get("commandId")
                and verified_rollback_state.get("freshnessMaxAgeSeconds") == 300
                and verified_rollback_state.get("freshUntil")
                == verification_two_data.get("freshUntil")
                and verified_rollback_state.get("fresh") is True
                and verified_rollback_data.get("runtimeReloadRequired") is False
                and verified_rollback_data.get("runtimeReverificationRequired")
                is False,
                "generation-four verification was not reflected in snapshot",
            )

            verification_audit_path = (
                "/api/v1/map-runtime/runtime-verifications?limit=10"
            )
            unauthenticated_audit_status, unauthenticated_audit = request_control(
                activation_url,
                verification_audit_path,
            )
            require_error(
                unauthenticated_audit_status,
                unauthenticated_audit,
                401,
                "AUTHENTICATION_REQUIRED",
                "unauthenticated runtime verification audit list",
            )
            verifier_audit_status, verifier_audit = request_control(
                activation_url,
                verification_audit_path,
                token=verifier_token,
            )
            require_error(
                verifier_audit_status,
                verifier_audit,
                403,
                "PERMISSION_DENIED",
                "verify-only runtime verification audit list",
            )
            invalid_audit_limit_status, invalid_audit_limit = request_control(
                activation_url,
                "/api/v1/map-runtime/runtime-verifications?limit=0",
                token=reader_token,
            )
            require_error(
                invalid_audit_limit_status,
                invalid_audit_limit,
                400,
                "VALIDATION_ERROR",
                "runtime verification audit invalid limit",
            )
            audit_status, audit = request_control(
                activation_url,
                verification_audit_path,
                token=reader_token,
            )
            audit_data = require_success(
                audit_status,
                audit,
                200,
                "runtime verification audit list",
            )
            audit_items = audit_data.get("items", [])
            expected_audit_fields = expected_verification_fields - {
                "idempotentReplay"
            }
            shared.require(
                len(audit_items) == 2
                and set(audit_items[0]) == expected_audit_fields
                and set(audit_items[1]) == expected_audit_fields
                and audit_items[0].get("verificationId") == verification_two_id
                and audit_items[0].get("fresh") is True
                and "idempotencyKey" not in audit_items[0]
                and "requestSha256" not in audit_items[0]
                and "probeUrl" not in audit_items[0]
                and "rawProbe" not in audit_items[0],
                f"runtime verification audit list is unsafe or unordered: {audit_data}",
            )
            verification_audit_detail_path = (
                "/api/v1/map-runtime/runtime-verifications/"
                f"{verification_two_id}"
            )
            audit_detail_status, audit_detail = request_control(
                activation_url,
                verification_audit_detail_path,
                token=reader_token,
            )
            audit_detail_data = require_success(
                audit_detail_status,
                audit_detail,
                200,
                "runtime verification audit detail",
            )
            shared.require(
                audit_detail_data == audit_items[0]
                and set(audit_detail_data) == expected_audit_fields,
                "runtime verification audit detail changed the durable receipt",
            )
            missing_audit_status, missing_audit = request_control(
                activation_url,
                "/api/v1/map-runtime/runtime-verifications/"
                "99999999-aaaa-4bbb-8ccc-dddddddddddd",
                token=reader_token,
            )
            require_error(
                missing_audit_status,
                missing_audit,
                404,
                "MAP_RUNTIME_VERIFICATION_NOT_FOUND",
                "runtime verification audit missing detail",
            )
            assert_no_artifact_location(audit_data, temporary)
            assert_no_artifact_location(audit_detail_data, temporary)

            shared.psql(
                "WITH expired AS (SELECT clock_timestamp() - "
                "interval '301 seconds' AS verified_at) "
                "UPDATE map_runtime_verifications verification SET "
                "verified_at = expired.verified_at, "
                "freshness_max_age_seconds = 300, "
                "fresh_until = expired.verified_at + interval '300 seconds' "
                "FROM expired WHERE verification.id = "
                f"{shared.sql_literal(verification_two_id)}::uuid;"
            )
            expired_snapshot_status, expired_snapshot = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance",
                token=reader_token,
            )
            expired_snapshot_data = require_success(
                expired_snapshot_status,
                expired_snapshot,
                200,
                "expired runtime verification maintenance snapshot",
            )
            expired_verification_state = expired_snapshot_data.get(
                "runtimeVerification", {}
            )
            shared.require(
                expired_verification_state.get("status") == "EXPIRED"
                and expired_verification_state.get("required") is True
                and expired_verification_state.get("satisfied") is False
                and expired_verification_state.get("verificationId")
                == verification_two_id
                and expired_verification_state.get("fresh") is False
                and expired_snapshot_data.get("runtimeReloadRequired") is False
                and expired_snapshot_data.get("runtimeReverificationRequired")
                is True,
                f"expired verification was not exposed fail closed: "
                f"{expired_snapshot_data}",
            )

            expired_close_payload = {
                "reason": "reject expired runtime verification",
                "verificationReference": "VERIFY-P5AF2C-EXPIRED",
                "runtimeVerificationId": verification_two_id,
                "expectedActive": final_expected_active,
            }
            expired_close_status, expired_close = request_control(
                activation_url,
                followup_close_path,
                token=operator_token,
                method="POST",
                payload=expired_close_payload,
                idempotency_key="close-followup-expired-verification",
            )
            require_error(
                expired_close_status,
                expired_close,
                412,
                "MAP_RUNTIME_VERIFICATION_EXPIRED",
                "close with expired runtime verification",
            )
            shared.require(
                shared.psql_scalar(
                    "SELECT concat_ws('|', status::text, "
                    "runtime_verification_id::text) "
                    "FROM map_maintenance_windows WHERE id = "
                    f"{shared.sql_literal(followup_window_id)}::uuid;"
                )
                == "OPEN",
                "expired Close changed the window or Site admission",
            )

            stop_service(map_service_process)
            map_service_process = None
            expired_verification_replay_status, expired_verification_replay = (
                request_control(
                    activation_url,
                    runtime_verification_path,
                    token=verifier_token,
                    method="POST",
                    payload=verification_two_payload,
                    idempotency_key=verification_two_key,
                )
            )
            expired_verification_replay_data = require_success(
                expired_verification_replay_status,
                expired_verification_replay,
                200,
                "replay expired runtime verification with target offline",
            )
            shared.require(
                expired_verification_replay_data.get("idempotentReplay") is True
                and expired_verification_replay_data.get("verificationId")
                == verification_two_id
                and expired_verification_replay_data.get("fresh") is False
                and runtime_verification_count(site_code) == 2,
                "expired verification replay renewed or re-probed the receipt",
            )

            map_service_process, map_service_url = start_service(
                MAP_SERVICE, map_service_environment, map_service_port
            )
            shared.require(
                map_service_url
                == activation_environment["MAP_RUNTIME_MAP_SERVICE_BASE_URL"],
                "reverification Map Service restart changed the fixed target",
            )
            verification_three_key = "reverify-runtime-generation-four"
            verification_three_status, verification_three = request_control(
                activation_url,
                runtime_verification_path,
                token=verifier_token,
                method="POST",
                payload=verification_two_payload,
                idempotency_key=verification_three_key,
            )
            verification_three_data = require_success(
                verification_three_status,
                verification_three,
                201,
                "reverify generation-four runtime",
            )
            verification_three_id = str(
                verification_three_data.get("verificationId") or ""
            )
            shared.require(
                verification_three_id
                and verification_three_id != verification_two_id
                and verification_three_data.get("fresh") is True
                and verification_three_data.get("idempotentReplay") is False
                and runtime_verification_count(site_code) == 3,
                f"reverification did not create a new fresh receipt: "
                f"{verification_three_data}",
            )

            wrong_verification_id = "99999999-aaaa-4bbb-8ccc-dddddddddddd"
            wrong_verification_close_payload = {
                "reason": "reject an unknown runtime verification",
                "verificationReference": "VERIFY-P5AF2B-WRONG",
                "runtimeVerificationId": wrong_verification_id,
                "expectedActive": final_expected_active,
            }
            wrong_verification_close_status, wrong_verification_close = (
                request_control(
                    activation_url,
                    followup_close_path,
                    token=operator_token,
                    method="POST",
                    payload=wrong_verification_close_payload,
                    idempotency_key="close-followup-wrong-verification",
                )
            )
            require_error(
                wrong_verification_close_status,
                wrong_verification_close,
                412,
                "MAP_RUNTIME_PRECONDITION_FAILED",
                "close with unknown current-generation verification",
            )
            stale_after_verified_status, stale_after_verified = request_control(
                activation_url,
                followup_close_path,
                token=operator_token,
                method="POST",
                payload=stale_verification_close_payload,
                idempotency_key="close-followup-stale-after-verified",
            )
            require_error(
                stale_after_verified_status,
                stale_after_verified,
                412,
                "MAP_RUNTIME_PRECONDITION_FAILED",
                "close with old verification after current verification exists",
            )
            followup_close_payload = {
                "reason": "historical replay verification complete",
                "verificationReference": "VERIFY-P5AF2B-ROLLBACK",
                "runtimeVerificationId": verification_three_id,
                "expectedActive": final_expected_active,
            }
            followup_close_status, followup_close = request_control(
                activation_url,
                followup_close_path,
                token=operator_token,
                method="POST",
                payload=followup_close_payload,
                idempotency_key="close-map-maintenance-followup",
            )
            followup_close_data = require_success(
                followup_close_status,
                followup_close,
                200,
                "close follow-up maintenance window",
            )
            shared.require(
                followup_close_data.get("window", {}).get("status") == "CLOSED"
                and followup_close_data.get("window", {}).get(
                    "runtimeVerificationId"
                )
                == verification_three_id
                and followup_close_data.get("admissionPaused") is False,
                "follow-up close did not resume Site admission",
            )

            shared.psql(
                "WITH expired AS (SELECT clock_timestamp() - "
                "interval '301 seconds' AS verified_at) "
                "UPDATE map_runtime_verifications verification SET "
                "verified_at = expired.verified_at, "
                "freshness_max_age_seconds = 300, "
                "fresh_until = expired.verified_at + interval '300 seconds' "
                "FROM expired WHERE verification.id = "
                f"{shared.sql_literal(verification_three_id)}::uuid;"
            )

            stop_service(map_service_process)
            map_service_process = None
            stop_service(activation_process)
            activation_process = None
            activation_port = shared.available_host_port(18086)
            activation_environment["MAP_ACTIVATION_SERVICE_PORT"] = str(
                activation_port
            )
            activation_process, activation_url = start_service(
                MAP_ACTIVATION_SERVICE,
                activation_environment,
                activation_port,
            )
            closed_window_verification_replay_status, closed_window_verification_replay = (
                request_control(
                    activation_url,
                    runtime_verification_path,
                    token=verifier_token,
                    method="POST",
                    payload=verification_two_payload,
                    idempotency_key=verification_three_key,
                )
            )
            closed_window_verification_replay_data = require_success(
                closed_window_verification_replay_status,
                closed_window_verification_replay,
                200,
                "replay verification with closed window and target offline",
            )
            shared.require(
                closed_window_verification_replay_data.get("idempotentReplay")
                is True
                and all(
                    closed_window_verification_replay_data.get(field)
                    == verification_three_data.get(field)
                    for field in expected_verification_fields
                    - {
                        "idempotentReplay",
                        "verifiedAt",
                        "freshUntil",
                        "fresh",
                    }
                )
                and closed_window_verification_replay_data.get("verificationId")
                == verification_three_id
                and closed_window_verification_replay_data.get("fresh") is False
                and runtime_verification_count(site_code) == 3,
                "durable verification replay probed the offline target or changed rows",
            )
            expired_close_replay_status, expired_close_replay = request_control(
                activation_url,
                followup_close_path,
                token=operator_token,
                method="POST",
                payload=followup_close_payload,
                idempotency_key="close-map-maintenance-followup",
            )
            expired_close_replay_data = require_success(
                expired_close_replay_status,
                expired_close_replay,
                200,
                "replay successful Close after bound receipt expiry",
            )
            shared.require(
                expired_close_replay_data.get("idempotentReplay") is True
                and expired_close_replay_data.get("window", {}).get("windowId")
                == followup_window_id
                and expired_close_replay_data.get("window", {}).get(
                    "runtimeVerificationId"
                )
                == verification_three_id
                and expired_close_replay_data.get("admissionPaused") is False,
                "successful Close replay was incorrectly gated by later expiry",
            )
            restarted_audit_status, restarted_audit = request_control(
                activation_url,
                verification_audit_path,
                token=reader_token,
            )
            restarted_audit_data = require_success(
                restarted_audit_status,
                restarted_audit,
                200,
                "runtime verification audit list after service restart",
            )
            restarted_audit_items = restarted_audit_data.get("items", [])
            shared.require(
                len(restarted_audit_items) == 3
                and {
                    item.get("verificationId")
                    for item in restarted_audit_items
                }
                == {
                    verification_one_id,
                    verification_two_id,
                    verification_three_id,
                },
                "service restart lost runtime verification audit history",
            )
            restarted_detail_status, restarted_detail = request_control(
                activation_url,
                "/api/v1/map-runtime/runtime-verifications/"
                f"{verification_three_id}",
                token=reader_token,
            )
            restarted_detail_data = require_success(
                restarted_detail_status,
                restarted_detail,
                200,
                "expired runtime verification detail after service restart",
            )
            shared.require(
                restarted_detail_data.get("verificationId")
                == verification_three_id
                and restarted_detail_data.get("fresh") is False,
                "service restart changed expired audit detail freshness",
            )
            closed_window_replay_status, closed_window_replay = request_control(
                activation_url,
                activation_command_path,
                token=executor_token,
                method="POST",
                payload=activation_command_payload,
                idempotency_key=activation_command_key,
            )
            closed_window_replay_data = require_success(
                closed_window_replay_status,
                closed_window_replay,
                200,
                "replay activation after maintenance window close",
            )
            shared.require(
                closed_window_replay_data.get("idempotentReplay") is True
                and closed_window_replay_data.get("commandId")
                == executed_data.get("commandId")
                and closed_window_replay_data.get("activationEventId")
                == executed_data.get("activationEventId")
                and closed_window_replay_data.get("activationGeneration") == 3,
                "closed-window replay did not return the original durable receipt",
            )

            post_close_status, post_close_order = create_order(
                kernel_url,
                f"POST-WINDOW-{int(time.time() * 1000)}",
                site_code,
            )
            require_success(
                post_close_status,
                post_close_order,
                202,
                "post-window order admission",
            )
            history_status, history = request_control(
                activation_url,
                "/api/v1/map-runtime/maintenance-windows?limit=10",
                token=reader_token,
            )
            history_data = require_success(
                history_status, history, 200, "maintenance window history"
            )
            event_status, events = request_control(
                activation_url,
                "/api/v1/map-runtime/activation-events?limit=10",
                token=reader_token,
            )
            event_data = require_success(
                event_status, events, 200, "activation event history"
            )
            shared.require(
                len(history_data.get("items", [])) == 2
                and history_data["items"][0].get("windowId")
                == followup_window_id
                and history_data["items"][0].get("status") == "CLOSED"
                and history_data["items"][0].get("runtimeVerificationId")
                == verification_three_id
                and history_data["items"][1].get("windowId") == window_id
                and history_data["items"][1].get("status") == "CLOSED"
                and history_data["items"][1].get("runtimeVerificationId") is None
                and len(event_data.get("items", [])) == 4
                and event_data["items"][0].get("operation") == "ROLLBACK"
                and event_data["items"][0].get("generation") == 4
                and event_data["items"][0].get("activatedBy")
                == "map-activation-executor"
                and event_data["items"][1].get("operation") == "ACTIVATE"
                and event_data["items"][1].get("generation") == 3,
                "control history did not return durable audit records",
            )
            assert_no_artifact_location(history_data, temporary)
            assert_no_artifact_location(event_data, temporary)
            shared.require(
                map_control_invariant(site_code) != invariant_before,
                "approved execution did not change the map control invariant",
            )
            final_ledger = shared.psql_scalar(
                "SELECT concat_ws('|', runtime.active_map_version_id::text, "
                "runtime.previous_map_version_id::text, runtime.generation::text, "
                "published.id::text, "
                "(SELECT count(*)::text FROM map_activation_events event "
                " WHERE event.site_id = runtime.site_id), "
                "(SELECT count(*)::text FROM map_activation_commands command "
                " WHERE command.site_id = runtime.site_id)) "
                "FROM site_map_runtime runtime "
                "JOIN sites site ON site.id = runtime.site_id "
                "JOIN map_versions published ON published.site_id = runtime.site_id "
                "AND published.status = 'PUBLISHED' "
                f"WHERE site.code = {shared.sql_literal(site_code)};"
            )
            shared.require(
                final_ledger
                == "|".join(
                    (
                        str(imported_two.get("mapVersionId")),
                        str(imported_three.get("mapVersionId")),
                        "4",
                        str(imported_two.get("mapVersionId")),
                        "4",
                        "2",
                    )
                ),
                f"approved execution ledger has an unexpected final state: "
                f"{final_ledger}",
            )
            shared.require(
                shared.psql_scalar(
                    "SELECT concat_ws('|', count(*)::text, "
                    "count(*) FILTER (WHERE status = 'OPEN')::text, "
                    "count(*) FILTER (WHERE status = 'CLOSED')::text) "
                    "FROM map_maintenance_windows WHERE site_id = "
                    "(SELECT id FROM sites WHERE code = "
                    f"{shared.sql_literal(site_code)});"
                )
                == "2|0|2",
                "maintenance window ledger has an unexpected final state",
            )
            verification_ledger = shared.psql_scalar(
                "SELECT concat_ws('|', count(*)::text, "
                "count(*) FILTER (WHERE verification.id = "
                f"{shared.sql_literal(verification_one_id)}::uuid "
                "AND verification.activation_command_id = "
                f"{shared.sql_literal(str(executed_data.get('commandId')))}::uuid "
                "AND verification.expected_activation_generation = 3)::text, "
                "count(*) FILTER (WHERE verification.id = "
                f"{shared.sql_literal(verification_two_id)}::uuid "
                "AND verification.activation_command_id = "
                f"{shared.sql_literal(str(rollback_data.get('commandId')))}::uuid "
                "AND verification.expected_activation_generation = 4)::text, "
                "count(*) FILTER (WHERE verification.id = "
                f"{shared.sql_literal(verification_three_id)}::uuid "
                "AND verification.activation_command_id = "
                f"{shared.sql_literal(str(rollback_data.get('commandId')))}::uuid "
                "AND verification.expected_activation_generation = 4)::text) "
                "FROM map_runtime_verifications verification "
                "JOIN sites site ON site.id = verification.site_id "
                f"WHERE site.code = {shared.sql_literal(site_code)};"
            )
            shared.require(
                verification_ledger == "3|1|1|1",
                f"runtime verification ledger is incomplete: {verification_ledger}",
            )
            shared.require(
                shared.psql_scalar(
                    "SELECT runtime_verification_id::text "
                    "FROM map_maintenance_windows WHERE id = "
                    f"{shared.sql_literal(followup_window_id)}::uuid;"
                )
                == verification_three_id,
                "closed follow-up window did not bind the generation-four receipt",
            )

            summary = {
                "siteCode": site_code,
                "windowId": window_id,
                "auth": True,
                "idempotency": True,
                "restartPersistence": True,
                "orderAdmissionGate": True,
                "simulationAdmissionGate": True,
                "lockOrderConcurrent": True,
                "crossSiteBlockers": True,
                "historicalReplayCurrentGate": True,
                "strictArtifactReadiness": True,
                "closeRuntimeFence": True,
                "approvalReferencedExecution": True,
                "casTupleConstraints": True,
                "executePermissionSeparated": True,
                "activationRestartReplay": True,
                "activationLateReplay": True,
                "approvedRollback": True,
                "mixedCliHttpBoundary": True,
                "runtimeVerificationPermissionSeparated": True,
                "runtimeVerificationDbTupleFences": True,
                "staleMapServiceRejected": True,
                "runtimeVerificationRestartReplay": True,
                "runtimeVerificationAuditReadVerified": True,
                "runtimeVerificationFreshnessGateVerified": True,
                "runtimeVerificationLegacyBackfillVerified": True,
                "expiredCloseReplayVerified": True,
                "runtimeVerificationRows": 3,
                "runtimeVerificationWindowFence": True,
                "activationCommands": 2,
                "runtimeGeneration": final_expected_active[
                    "activationGeneration"
                ],
            }
        finally:
            stop_service(kernel_process)
            stop_service(secondary_activation_process)
            stop_service(activation_process)
            stop_service(map_service_process)
            if temporary_database_created:
                try:
                    shared.psql(
                        f'DROP DATABASE IF EXISTS "{shared.TARGET_DATABASE}" WITH (FORCE);',
                        database=shared.admin_database(),
                    )
                except Exception as error:  # noqa: BLE001 - preserve smoke result.
                    cleanup_errors.append(f"drop temporary database: {error}")
            if started_here:
                try:
                    shared.run(shared.compose("stop", "postgres"), timeout=60)
                except Exception as error:  # noqa: BLE001 - preserve smoke result.
                    cleanup_errors.append(f"stop postgres: {error}")

    if cleanup_errors:
        raise RuntimeError("; ".join(cleanup_errors))
    if summary is None:
        raise RuntimeError("map activation smoke did not produce a result")
    print(json.dumps({"success": True, "data": summary}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
