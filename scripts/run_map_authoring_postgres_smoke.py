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
from datetime import datetime
from pathlib import Path
from typing import Any

import run_map_postgres_smoke as shared


ROOT = Path(__file__).resolve().parents[1]
MAP_SERVICE = ROOT / "build/cpp/amr_map_service"
MAP_AUTHORING_SERVICE = ROOT / "build/cpp/amr_map_authoring_service"
SOURCE_MAP = ROOT / "examples/maps/mvp-simple-map.json"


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


def stop_service(process: subprocess.Popen[str]) -> None:
    if process.poll() is not None:
        _, stderr = process.communicate(timeout=1)
        if stderr:
            print(stderr, end="", file=sys.stderr)
        return
    process.terminate()
    try:
        _, stderr = process.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        _, stderr = process.communicate(timeout=5)
    if stderr:
        print(stderr, end="", file=sys.stderr)


def open_runtime_map_maintenance_window(site_code: str) -> str:
    site = shared.sql_literal(site_code)
    window_id = shared.psql_scalar(
        "INSERT INTO map_maintenance_windows ("
        "site_id, opened_by, open_reason, change_reference, "
        "open_idempotency_key, open_request_sha256) "
        "SELECT id, 'map-authoring-smoke', "
        "'establish non-null ACTIVE publish fence', "
        "'map-authoring-smoke-activation', "
        "'map-authoring-smoke-open', repeat('c', 64) "
        f"FROM sites WHERE code = {site} "
        "RETURNING id::text;"
    )
    shared.require(window_id != "", "failed to create authoring maintenance window")
    shared.require(
        shared.psql_scalar(
            "SELECT concat_ws('|', status, opened_by, count(*) OVER ()) "
            "FROM map_maintenance_windows "
            f"WHERE site_id = (SELECT id FROM sites WHERE code = {site}) "
            "AND status = 'OPEN';"
        )
        == "OPEN|map-authoring-smoke|1",
        "authoring maintenance window did not establish one OPEN Site gate",
    )
    return window_id


def close_runtime_map_maintenance_window(
    site_code: str, window_id: str
) -> None:
    site = shared.sql_literal(site_code)
    window = shared.sql_literal(window_id)
    shared.require(
        shared.psql_scalar(
            "UPDATE map_maintenance_windows SET "
            "status = 'CLOSED', closed_by = 'map-authoring-smoke', "
            "close_reason = 'ACTIVE publication fence verified', "
            "verification_reference = 'map-authoring-smoke-activation-verified', "
            "closed_at = now(), "
            "close_idempotency_key = 'map-authoring-smoke-close', "
            "close_request_sha256 = repeat('d', 64), updated_at = now() "
            f"WHERE id = {window}::uuid "
            f"AND site_id = (SELECT id FROM sites WHERE code = {site}) "
            "AND status = 'OPEN' "
            "RETURNING concat_ws('|', id::text, status, closed_by);"
        )
        == f"{window_id}|CLOSED|map-authoring-smoke",
        "failed to close the exact authoring maintenance window",
    )
    shared.require(
        shared.psql_scalar(
            "SELECT count(*)::text FROM map_maintenance_windows "
            f"WHERE site_id = (SELECT id FROM sites WHERE code = {site}) "
            "AND status = 'OPEN';"
        )
        == "0",
        "authoring maintenance Site gate remained OPEN",
    )


def require_startup_failure(
    binary: Path,
    environment: dict[str, str],
    expected_stderr: str,
) -> None:
    process = subprocess.Popen(
        [str(binary)],
        cwd=ROOT,
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        stdout, stderr = process.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        process.terminate()
        process.communicate(timeout=5)
        raise RuntimeError(
            f"{binary.name} accepted an invalid startup configuration"
        )
    shared.require(
        process.returncode != 0 and expected_stderr in stderr,
        f"{binary.name} did not reject startup configuration as expected: "
        f"stdout={stdout!r} stderr={stderr!r}",
    )


def validate_source(
    base_url: str, source_text: str
) -> tuple[str, str]:
    status, envelope = shared.request_json(
        base_url,
        "/api/v1/maps/validate",
        method="POST",
        body=source_text,
    )
    data = envelope.get("data", {})
    canonical_source = data.get("canonicalSource")
    source_sha256 = data.get("sourceSha256")
    shared.require(
        status == 200
        and data.get("valid") is True
        and isinstance(canonical_source, str)
        and isinstance(source_sha256, str)
        and hashlib.sha256(canonical_source.encode("utf-8")).hexdigest()
        == source_sha256,
        "authoritative validation did not return canonical source identity",
    )
    return canonical_source, source_sha256


def persist_source(
    base_url: str, canonical_source: str, source_sha256: str
) -> tuple[int, dict[str, Any]]:
    return shared.request_json(
        base_url,
        "/api/v1/maps/versions",
        method="POST",
        body=canonical_source,
        extra_headers={"X-Map-Source-Sha256": source_sha256},
    )


def compile_persisted_version(
    base_url: str,
    map_version_id: str,
    source_sha256: str,
    *,
    body: str | None = None,
) -> tuple[int, dict[str, Any]]:
    return shared.request_json(
        base_url,
        f"/api/v1/maps/versions/{map_version_id}/compile",
        method="POST",
        body=body,
        extra_headers={"X-Map-Source-Sha256": source_sha256},
    )


def review_compiled_version(
    base_url: str,
    map_version_id: str,
    resource: str,
    source_sha256: str,
    manifest_sha256: str,
) -> tuple[int, dict[str, Any]]:
    return shared.request_json(
        base_url,
        f"/api/v1/maps/versions/{map_version_id}/{resource}",
        extra_headers={
            "X-Map-Source-Sha256": source_sha256,
            "X-Map-Manifest-Sha256": manifest_sha256,
        },
    )


def publish_compiled_version(
    base_url: str,
    map_version_id: str,
    source_sha256: str,
    manifest_sha256: str,
    confirmation: dict[str, Any],
) -> tuple[int, dict[str, Any]]:
    return shared.request_json(
        base_url,
        f"/api/v1/maps/versions/{map_version_id}/publish",
        method="POST",
        body=json.dumps(confirmation, separators=(",", ":")),
        extra_headers={
            "X-Map-Source-Sha256": source_sha256,
            "X-Map-Manifest-Sha256": manifest_sha256,
        },
    )


def main() -> int:
    if not MAP_SERVICE.is_file() or not MAP_AUTHORING_SERVICE.is_file():
        print("missing C++ map services; run `make cpp-build` first", file=sys.stderr)
        return 2
    if not SOURCE_MAP.is_file():
        print("missing examples/maps/mvp-simple-map.json", file=sys.stderr)
        return 2
    if shutil.which("docker") is None:
        print("docker is required for map-authoring-postgres-smoke", file=sys.stderr)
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
    map_process: subprocess.Popen[str] | None = None
    authoring_process: subprocess.Popen[str] | None = None
    failing_authoring_process: subprocess.Popen[str] | None = None
    summary: dict[str, Any] | None = None

    with tempfile.TemporaryDirectory(
        prefix="mhs-map-authoring-"
    ) as temporary_text:
        temporary = Path(temporary_text)
        artifact_root = temporary / "artifacts"
        artifact_root.mkdir()
        try:
            shared.run(shared.compose("up", "-d", "postgres"), timeout=180)
            postgres_port = int(os.environ["POSTGRES_PORT"])
            shared.wait_for_tcp("127.0.0.1", postgres_port, 60)
            shared.wait_for_admin_postgres()

            shared.TARGET_DATABASE = (
                f"amr_map_authoring_{os.getpid()}_{int(time.time() * 1000)}"
            )
            shared.psql(
                f'CREATE DATABASE "{shared.TARGET_DATABASE}";',
                database=shared.admin_database(),
            )
            temporary_database_created = True
            shared.psql_file("/docker-entrypoint-initdb.d/001-schema.sql")
            for migration in (
                "/migrations/003-map-compiler.sql",
                "/migrations/004-map-runtime-activation.sql",
                "/migrations/005-map-authoring-source.sql",
                "/migrations/005-map-authoring-source.sql",
                "/migrations/006-map-maintenance-window.sql",
                "/migrations/007-map-activation-command.sql",
                "/migrations/008-map-runtime-verification.sql",
                "/migrations/011-map-runtime-verification-freshness.sql",
            ):
                shared.psql_file(migration)

            environment = shared.compiler_environment(postgres_port)
            source_text = SOURCE_MAP.read_text(encoding="utf-8")
            source_payload = json.loads(source_text)
            site_code = str(source_payload["site"]["code"])
            version = str(source_payload["mapVersion"]["version"])

            map_port = shared.available_host_port(18084)
            map_environment = environment.copy()
            map_environment.update(
                {
                    "MAP_SITE_CODE": site_code,
                    "MAP_SERVICE_HOST": "127.0.0.1",
                    "MAP_SERVICE_PORT": str(map_port),
                }
            )
            map_process, map_url = start_service(
                MAP_SERVICE, map_environment, map_port
            )
            canonical_source, source_sha256 = validate_source(
                map_url, source_text
            )

            authoring_port = shared.available_host_port(18085)
            authoring_environment = environment.copy()
            authoring_environment.update(
                {
                    "MAP_SITE_CODE": site_code,
                    "MAP_AUTHORING_SERVICE_HOST": "127.0.0.1",
                    "MAP_AUTHORING_SERVICE_PORT": str(authoring_port),
                    "MAP_AUTHORING_CREATED_BY": "map-authoring-smoke",
                    "MAP_AUTHORING_ARTIFACT_ROOT": str(artifact_root),
                }
            )
            noncanonical_environment = authoring_environment.copy()
            noncanonical_environment["MAP_AUTHORING_ARTIFACT_ROOT"] = str(
                artifact_root / "unused" / ".." / "artifacts"
            )
            require_startup_failure(
                MAP_AUTHORING_SERVICE,
                noncanonical_environment,
                "must use a canonical absolute spelling",
            )
            authoring_process, authoring_url = start_service(
                MAP_AUTHORING_SERVICE,
                authoring_environment,
                authoring_port,
            )

            save_status, saved = persist_source(
                authoring_url, canonical_source, source_sha256
            )
            saved_data = saved.get("data") or {}
            map_version_id = str(saved_data.get("mapVersionId") or "")
            shared.require(
                save_status == 201
                and saved_data.get("status") == "DRAFT"
                and saved_data.get("idempotentReplay") is False
                and saved_data.get("siteCode") == site_code
                and saved_data.get("mapVersion") == version
                and saved_data.get("sourceSha256") == source_sha256
                and map_version_id,
                "authoring save did not persist a new DRAFT identity: "
                f"status={save_status} envelope={saved}",
            )
            shared.require(
                shared.psql_scalar(
                    "SELECT concat_ws('|', mv.status::text, mv.source_sha256::text, "
                    "mv.created_by, mv.compiler_version IS NULL, "
                    "mv.manifest_artifact_uri IS NULL, "
                    "mv.source_canonical IS NOT NULL) "
                    "FROM map_versions mv JOIN sites s ON s.id = mv.site_id "
                    "WHERE s.code = "
                    + shared.sql_literal(site_code)
                    + " AND mv.version = "
                    + shared.sql_literal(version)
                    + ";"
                )
                == f"DRAFT|{source_sha256}|map-authoring-smoke|t|t|t",
                "PostgreSQL DRAFT lost canonical bytes or lifecycle boundary",
            )

            list_status, catalog = shared.request_json(
                authoring_url, "/api/v1/maps/versions"
            )
            items = catalog.get("data", {}).get("items", [])
            catalog_created_at = (
                items[0].get("createdAt") if len(items) == 1 else None
            )
            try:
                parsed_created_at = datetime.fromisoformat(
                    catalog_created_at.replace("Z", "+00:00")
                )
            except (AttributeError, ValueError):
                parsed_created_at = None
            shared.require(
                list_status == 200
                and len(items) == 1
                and items[0].get("mapVersionId") == map_version_id
                and items[0].get("sourceAvailable") is True
                and "canonicalSource" not in items[0]
                and isinstance(catalog_created_at, str)
                and "T" in catalog_created_at
                and catalog_created_at.endswith("Z")
                and parsed_created_at is not None
                and parsed_created_at.tzinfo is not None,
                "authoring catalog did not return a lightweight Site-scoped summary",
            )
            source_path = f"/api/v1/maps/versions/{map_version_id}/source"
            read_status, persisted = shared.request_json(
                authoring_url, source_path
            )
            shared.require(
                read_status == 200
                and persisted.get("data", {}).get("canonicalSource")
                == canonical_source
                and persisted.get("data", {}).get("sourceSha256")
                == source_sha256,
                "authoring source read lost exact canonical bytes",
            )

            replay_status, replay = persist_source(
                authoring_url, canonical_source, source_sha256
            )
            shared.require(
                replay_status == 200
                and replay.get("data", {}).get("idempotentReplay") is True
                and replay.get("data", {}).get("mapVersionId") == map_version_id
                and shared.psql_scalar("SELECT count(*) FROM map_versions;") == "1",
                "exact authoring replay duplicated or changed the DRAFT",
            )

            stop_service(authoring_process)
            authoring_process = None
            authoring_process, authoring_url = start_service(
                MAP_AUTHORING_SERVICE,
                authoring_environment,
                authoring_port,
            )
            reopened_status, reopened = shared.request_json(
                authoring_url, source_path
            )
            shared.require(
                reopened_status == 200
                and reopened.get("data", {}).get("canonicalSource")
                == canonical_source,
                "persisted source was not reopenable after service restart",
            )

            conflicting_payload = json.loads(canonical_source)
            conflicting_payload["waypoints"][0]["x"] = (
                float(conflicting_payload["waypoints"][0]["x"]) + 0.25
            )
            conflicting_source, conflicting_sha = validate_source(
                map_url,
                json.dumps(conflicting_payload, separators=(",", ":")),
            )
            conflict_status, conflict = persist_source(
                authoring_url, conflicting_source, conflicting_sha
            )
            shared.require(
                conflict_status == 409
                and conflict.get("error", {}).get("code")
                == "MAP_VERSION_CONFLICT"
                and shared.psql_scalar(
                    "SELECT source_sha256::text FROM map_versions LIMIT 1;"
                )
                == source_sha256,
                "same version with a different source was not fenced",
            )

            foreign_payload = json.loads(canonical_source)
            foreign_payload["site"]["code"] = "SITE_OTHER"
            foreign_status, foreign = persist_source(
                authoring_url,
                json.dumps(foreign_payload, separators=(",", ":")),
                "0" * 64,
            )
            shared.require(
                foreign_status == 422
                and foreign.get("error", {}).get("code") == "MAP_SOURCE_INVALID"
                and shared.psql_scalar("SELECT count(*) FROM map_versions;") == "1",
                "cross-Site authoring request persisted residual state",
            )

            stale_compile_status, stale_compile = compile_persisted_version(
                authoring_url, map_version_id, "0" * 64
            )
            shared.require(
                stale_compile_status == 412
                and stale_compile.get("error", {}).get("code")
                == "SOURCE_IDENTITY_MISMATCH"
                and shared.psql_scalar(
                    "SELECT status::text FROM map_versions WHERE id = "
                    + shared.sql_literal(map_version_id)
                    + "::uuid;"
                )
                == "DRAFT",
                "stale compile identity was not fenced before artifact creation",
            )
            body_compile_status, body_compile = compile_persisted_version(
                authoring_url,
                map_version_id,
                source_sha256,
                body='{"outputDirectory":"/tmp/client-controlled"}',
            )
            shared.require(
                body_compile_status == 400
                and body_compile.get("error", {}).get("code")
                == "VALIDATION_ERROR"
                and (
                    not artifact_root.exists()
                    or not any(artifact_root.iterdir())
                ),
                "compile accepted client-controlled body or wrote artifacts",
            )

            compile_status, compiled = compile_persisted_version(
                authoring_url, map_version_id, source_sha256
            )
            compiled_data = compiled.get("data") or {}
            manifest_sha256 = str(compiled_data.get("manifestSha256") or "")
            shared.require(
                compile_status == 200
                and compiled_data.get("mapVersionId") == map_version_id
                and compiled_data.get("siteCode") == site_code
                and compiled_data.get("mapVersion") == version
                and compiled_data.get("status") == "VALIDATED"
                and compiled_data.get("sourceSha256") == source_sha256
                and compiled_data.get("compilerVersion")
                == "mhs-map-compiler/0.2.0"
                and len(manifest_sha256) == 64
                and compiled_data.get("idempotentReplay") is False
                and not any(
                    "artifact" in key.lower() for key in compiled_data.keys()
                ),
                "persisted DRAFT compile returned an invalid lifecycle receipt: "
                f"status={compile_status} envelope={compiled}",
            )
            manifest_uri = shared.psql_scalar(
                "SELECT manifest_artifact_uri FROM map_versions WHERE id = "
                + shared.sql_literal(map_version_id)
                + "::uuid;"
            )
            artifact_directory = Path(manifest_uri).parent
            shared.require(
                artifact_directory.is_relative_to(artifact_root.resolve()),
                "authoring service wrote artifacts outside its configured root",
            )
            shared.assert_artifacts(artifact_directory)
            actual_manifest_sha256 = hashlib.sha256(
                Path(manifest_uri).read_bytes()
            ).hexdigest()
            shared.require(
                actual_manifest_sha256 == manifest_sha256,
                "compile receipt manifest identity differs from artifact bytes",
            )
            validated_row = shared.psql_scalar(
                "SELECT concat_ws('|', status::text, compiler_version, "
                "manifest_sha256::text, "
                "manifest_artifact_uri IS NOT NULL, "
                "rmf_artifact_uri IS NOT NULL, vda_artifact_uri IS NOT NULL, "
                "ui_artifact_uri IS NOT NULL, gazebo_artifact_uri IS NOT NULL) "
                "FROM map_versions WHERE id = "
                + shared.sql_literal(map_version_id)
                + "::uuid;"
            )
            shared.require(
                validated_row
                == "VALIDATED|mhs-map-compiler/0.2.0|"
                + manifest_sha256
                + "|t|t|t|t|t",
                "DRAFT -> VALIDATED did not atomically persist all artifact identity",
            )
            runtime_validation = shared.run(
                [
                    str(ROOT / "build/cpp/amr_map_compiler"),
                    "runtime-validate",
                    manifest_uri,
                    "--generation",
                    "1",
                ],
                timeout=30,
                announce=False,
            )
            validated_bundle = json.loads(runtime_validation.stdout)
            shared.require(
                validated_bundle.get("success") is True
                and validated_bundle.get("siteCode") == site_code
                and validated_bundle.get("mapVersion") == version
                and validated_bundle.get("sourceSha256") == source_sha256
                and validated_bundle.get("manifestSha256") == manifest_sha256,
                "strict runtime bundle validation rejected compiled artifacts",
            )

            validated_catalog_status, validated_catalog = shared.request_json(
                authoring_url, "/api/v1/maps/versions"
            )
            validated_items = validated_catalog.get("data", {}).get("items", [])
            shared.require(
                validated_catalog_status == 200
                and len(validated_items) == 1
                and validated_items[0].get("status") == "VALIDATED"
                and validated_items[0].get("compilerVersion")
                == "mhs-map-compiler/0.2.0"
                and validated_items[0].get("manifestSha256")
                == manifest_sha256,
                "VALIDATED compiler identity was not visible in authoring catalog",
            )

            compile_replay_status, compile_replay = compile_persisted_version(
                authoring_url, map_version_id, source_sha256
            )
            shared.require(
                compile_replay_status == 200
                and compile_replay.get("data", {}).get("status") == "VALIDATED"
                and compile_replay.get("data", {}).get("idempotentReplay") is True
                and shared.psql_scalar(
                    "SELECT count(*) FROM map_versions WHERE id = "
                    + shared.sql_literal(map_version_id)
                    + "::uuid AND status = 'VALIDATED';"
                )
                == "1",
                "exact compile replay duplicated or changed the validated version",
            )

            stop_service(authoring_process)
            authoring_process = None
            authoring_process, authoring_url = start_service(
                MAP_AUTHORING_SERVICE,
                authoring_environment,
                authoring_port,
            )
            restarted_replay_status, restarted_replay = compile_persisted_version(
                authoring_url, map_version_id, source_sha256
            )
            shared.require(
                restarted_replay_status == 200
                and restarted_replay.get("data", {}).get("idempotentReplay")
                is True
                and restarted_replay.get("data", {}).get("manifestSha256")
                == manifest_sha256,
                "compiled identity was not replayable after service restart",
            )

            stale_preview_status, stale_preview = review_compiled_version(
                authoring_url,
                map_version_id,
                "ui-map",
                source_sha256,
                "0" * 64,
            )
            shared.require(
                stale_preview_status == 412
                and stale_preview.get("error", {}).get("code")
                == "MANIFEST_IDENTITY_MISMATCH",
                "candidate preview accepted a stale manifest identity",
            )
            preview_status, preview = review_compiled_version(
                authoring_url,
                map_version_id,
                "ui-map",
                source_sha256,
                manifest_sha256,
            )
            preview_data = preview.get("data") or {}
            preview_identity = preview_data.get("candidate") or {}
            preview_ui_map = preview_data.get("uiMap") or {}
            shared.require(
                preview_status == 200
                and preview_identity.get("mapVersionId") == map_version_id
                and preview_identity.get("status") == "VALIDATED"
                and preview_identity.get("sourceSha256") == source_sha256
                and preview_identity.get("manifestSha256") == manifest_sha256
                and preview_ui_map.get("schemaVersion") == "mhs.ui-map/v1"
                and preview_ui_map.get("sourceSha256") == source_sha256
                and not any(
                    "uri" in key.lower() for key in preview_identity.keys()
                ),
                "strict candidate preview returned an invalid public identity",
            )
            impact_status, impact = review_compiled_version(
                authoring_url,
                map_version_id,
                "impact",
                source_sha256,
                manifest_sha256,
            )
            impact_data = impact.get("data") or {}
            summary_counts = impact_data.get("summary") or {}
            shared.require(
                impact_status == 200
                and impact_data.get("policyVersion") == "mhs.map-impact/v1"
                and impact_data.get("candidate") == preview_identity
                and impact_data.get("baseline") is None
                and impact_data.get("currentPublished") is None
                and impact_data.get("level") == "MEDIUM"
                and impact_data.get("totalChanges") == 27
                and impact_data.get("changesTruncated") is False
                and len(impact_data.get("changes") or []) == 27
                and impact_data.get("publishEligible") is True
                and len(str(impact_data.get("impactSha256") or "")) == 64
                and summary_counts.get("floors", {}).get("after") == 2
                and summary_counts.get("waypoints", {}).get("after") == 6
                and summary_counts.get("sourceLanes", {}).get("after") == 5
                and summary_counts.get("directedLanes", {}).get("after") == 10
                and summary_counts.get("locations", {}).get("after") == 3
                and summary_counts.get("projection", {}).get("changed") is True,
                "initial candidate impact lost deterministic no-ACTIVE semantics",
            )

            ui_artifact = artifact_directory / "ui-map.json"
            original_ui_artifact = ui_artifact.read_bytes()
            ui_artifact.write_bytes(original_ui_artifact + b"\n")
            try:
                tampered_preview_status, tampered_preview = (
                    review_compiled_version(
                        authoring_url,
                        map_version_id,
                        "ui-map",
                        source_sha256,
                        manifest_sha256,
                    )
                )
                tampered_status, tampered = compile_persisted_version(
                    authoring_url, map_version_id, source_sha256
                )
            finally:
                ui_artifact.write_bytes(original_ui_artifact)
            shared.require(
                tampered_preview_status == 500
                and tampered_preview.get("error", {}).get("code")
                == "MAP_ARTIFACT_INTEGRITY_ERROR"
                and tampered_status == 409
                and tampered.get("error", {}).get("code")
                == "MAP_COMPILATION_CONFLICT"
                and shared.psql_scalar(
                    "SELECT concat_ws('|', status::text, manifest_sha256::text) "
                    "FROM map_versions WHERE id = "
                    + shared.sql_literal(map_version_id)
                    + "::uuid;"
                )
                == "VALIDATED|" + manifest_sha256,
                "tampered candidate was previewed, overwritten, or reached DB",
            )
            restored_status, restored_replay = compile_persisted_version(
                authoring_url, map_version_id, source_sha256
            )
            shared.require(
                restored_status == 200
                and restored_replay.get("data", {}).get("idempotentReplay")
                is True,
                "artifact conflict recovery did not restore exact replay",
            )

            advanced_save_status, advanced_save = persist_source(
                authoring_url, canonical_source, source_sha256
            )
            shared.require(
                advanced_save_status == 200
                and advanced_save.get("data", {}).get("status") == "VALIDATED"
                and advanced_save.get("data", {}).get("idempotentReplay") is True,
                "exact source replay regressed an advanced lifecycle status",
            )

            failure_payload = json.loads(canonical_source)
            failure_payload["mapVersion"]["version"] = "0.1.1"
            failure_payload["mapVersion"]["name"] = "Artifact write failure probe"
            failure_source, failure_sha = validate_source(
                map_url,
                json.dumps(failure_payload, separators=(",", ":")),
            )
            failure_save_status, failure_saved = persist_source(
                authoring_url, failure_source, failure_sha
            )
            failure_version_id = str(
                failure_saved.get("data", {}).get("mapVersionId") or ""
            )
            shared.require(
                failure_save_status == 201
                and failure_saved.get("data", {}).get("status") == "DRAFT"
                and failure_version_id,
                "failed to prepare filesystem failure DRAFT",
            )
            unwritable_root = temporary / "unwritable-artifacts"
            unwritable_root.mkdir()
            unwritable_root.chmod(0o500)
            artifact_blocker: Path | None = None
            expected_failure_status = 500
            expected_failure_code = "INTERNAL_ERROR"
            if os.access(unwritable_root, os.W_OK):
                # Root-like CI users bypass mode bits. A regular file at the
                # server-derived UUID component is an equally deterministic
                # filesystem-stage conflict and must still preserve DRAFT.
                artifact_blocker = unwritable_root / failure_version_id
                artifact_blocker.write_text("not-a-directory", encoding="utf-8")
                expected_failure_status = 409
                expected_failure_code = "MAP_COMPILATION_CONFLICT"
            failing_port = shared.available_host_port(18086)
            failing_environment = authoring_environment.copy()
            failing_environment.update(
                {
                    "MAP_AUTHORING_SERVICE_PORT": str(failing_port),
                    "MAP_AUTHORING_ARTIFACT_ROOT": str(unwritable_root),
                }
            )
            failing_authoring_process, failing_url = start_service(
                MAP_AUTHORING_SERVICE,
                failing_environment,
                failing_port,
            )
            failed_compile_status, failed_compile = compile_persisted_version(
                failing_url, failure_version_id, failure_sha
            )
            shared.require(
                failed_compile_status == expected_failure_status
                and failed_compile.get("error", {}).get("code")
                == expected_failure_code
                and shared.psql_scalar(
                    "SELECT concat_ws('|', status::text, "
                    "compiler_version IS NULL, manifest_sha256 IS NULL, "
                    "manifest_artifact_uri IS NULL, rmf_artifact_uri IS NULL, "
                    "vda_artifact_uri IS NULL, ui_artifact_uri IS NULL, "
                    "gazebo_artifact_uri IS NULL) FROM map_versions WHERE id = "
                    + shared.sql_literal(failure_version_id)
                    + "::uuid;"
                )
                == "DRAFT|t|t|t|t|t|t|t"
                and (
                    not any(unwritable_root.iterdir())
                    if artifact_blocker is None
                    else artifact_blocker.is_file()
                    and artifact_blocker.read_text(encoding="utf-8")
                    == "not-a-directory"
                ),
                "artifact filesystem failure did not preserve a clean DRAFT",
            )
            stop_service(failing_authoring_process)
            failing_authoring_process = None
            unwritable_root.chmod(0o700)
            if artifact_blocker is not None:
                artifact_blocker.unlink()
            shared.psql(
                "DELETE FROM map_versions WHERE id = "
                + shared.sql_literal(failure_version_id)
                + "::uuid;"
            )

            shared.psql(
                "INSERT INTO map_versions "
                "(site_id, version, name, status, created_by) "
                "SELECT id, 'legacy-no-source', 'Legacy source-less map', "
                "'PUBLISHED', 'legacy-seed' FROM sites WHERE code = "
                + shared.sql_literal(site_code)
                + ";"
            )
            legacy_map_version_id = shared.psql_scalar(
                "SELECT mv.id::text FROM map_versions mv "
                "JOIN sites s ON s.id = mv.site_id WHERE s.code = "
                + shared.sql_literal(site_code)
                + " AND mv.version = 'legacy-no-source';"
            )
            legacy_compile_status, legacy_compile = compile_persisted_version(
                authoring_url, legacy_map_version_id, "0" * 64
            )
            shared.require(
                legacy_compile_status == 409
                and legacy_compile.get("error", {}).get("code")
                == "MAP_SOURCE_BYTES_UNAVAILABLE"
                and not (artifact_root / legacy_map_version_id).exists(),
                "source-less legacy version reached persisted-source compilation",
            )
            legacy_catalog_status, legacy_catalog = shared.request_json(
                authoring_url, "/api/v1/maps/versions"
            )
            legacy_items = legacy_catalog.get("data", {}).get("items", [])
            shared.require(
                legacy_catalog_status == 200
                and len(legacy_items) == 1
                and legacy_items[0].get("mapVersionId") == map_version_id,
                "source-less legacy map leaked an invalid identity into catalog",
            )
            shared.psql(
                "DELETE FROM map_versions WHERE version = 'legacy-no-source' "
                "AND site_id = (SELECT id FROM sites WHERE code = "
                + shared.sql_literal(site_code)
                + ");"
            )

            confirmation = {
                "impactSha256": impact_data["impactSha256"],
                "expectedActive": None,
                "expectedPublished": None,
            }
            stale_confirmation = dict(confirmation)
            stale_confirmation["impactSha256"] = "f" * 64
            stale_publish_status, stale_publish = publish_compiled_version(
                authoring_url,
                map_version_id,
                source_sha256,
                manifest_sha256,
                stale_confirmation,
            )
            shared.require(
                stale_publish_status == 412
                and stale_publish.get("error", {}).get("code")
                == "MAP_IMPACT_STALE"
                and shared.psql_scalar(
                    "SELECT status::text FROM map_versions WHERE id = "
                    + shared.sql_literal(map_version_id)
                    + "::uuid;"
                )
                == "VALIDATED",
                "stale impact confirmation reached catalog publication",
            )
            publish_status, published = publish_compiled_version(
                authoring_url,
                map_version_id,
                source_sha256,
                manifest_sha256,
                confirmation,
            )
            published_data = published.get("data") or {}
            shared.require(
                publish_status == 200
                and published_data.get("candidate", {}).get("mapVersionId")
                == map_version_id
                and published_data.get("candidate", {}).get("status")
                == "PUBLISHED"
                and published_data.get("impactSha256")
                == impact_data["impactSha256"]
                and published_data.get("idempotentReplay") is False
                and published_data.get("runtimeChanged") is False
                and published_data.get("active") is None,
                "explicit Publish returned an invalid catalog-only receipt",
            )
            shared.require(
                shared.psql_scalar(
                    "SELECT concat_ws('|', status::text, "
                    "published_at IS NOT NULL) FROM map_versions WHERE id = "
                    + shared.sql_literal(map_version_id)
                    + "::uuid;"
                )
                == "PUBLISHED|t"
                and shared.psql_scalar(
                    "SELECT concat_ws('|', count(*), "
                    "(SELECT count(*) FROM site_map_runtime), "
                    "(SELECT count(*) FROM map_activation_events)) "
                    "FROM map_versions WHERE status = 'PUBLISHED';"
                )
                == "1|0|0",
                "Publish changed runtime state or lost PUBLISHED uniqueness",
            )
            publish_replay_status, publish_replay = publish_compiled_version(
                authoring_url,
                map_version_id,
                source_sha256,
                manifest_sha256,
                confirmation,
            )
            shared.require(
                publish_replay_status == 200
                and publish_replay.get("data", {}).get("idempotentReplay")
                is True
                and publish_replay.get("data", {}).get("runtimeChanged")
                is False,
                "exact PUBLISHED replay was not response-loss safe",
            )
            published_impact_status, published_impact = review_compiled_version(
                authoring_url,
                map_version_id,
                "impact",
                source_sha256,
                manifest_sha256,
            )
            published_impact_data = published_impact.get("data") or {}
            shared.require(
                published_impact_status == 200
                and published_impact_data.get("candidate", {}).get("status")
                == "PUBLISHED"
                and published_impact_data.get("baseline") is None
                and published_impact_data.get("currentPublished", {}).get(
                    "mapVersionId"
                )
                == map_version_id
                and published_impact_data.get("publishEligible") is False,
                "PUBLISHED candidate review remained publish-eligible",
            )
            published_save_status, published_save = persist_source(
                authoring_url, canonical_source, source_sha256
            )
            published_compile_status, published_compile = (
                compile_persisted_version(
                    authoring_url, map_version_id, source_sha256
                )
            )
            shared.require(
                published_save_status == 200
                and published_save.get("data", {}).get("status")
                == "PUBLISHED"
                and published_save.get("data", {}).get("idempotentReplay")
                is True
                and published_compile_status == 200
                and published_compile.get("data", {}).get("status")
                == "PUBLISHED"
                and published_compile.get("data", {}).get("idempotentReplay")
                is True,
                "source/compile replay regressed PUBLISHED lifecycle state",
            )

            shared.require(
                shared.psql_scalar(
                    "SELECT concat_ws('|', "
                    "(SELECT count(*) FROM map_versions WHERE status <> 'DRAFT'), "
                    "(SELECT count(*) FROM site_map_runtime), "
                    "(SELECT count(*) FROM map_activation_events));"
                )
                == "1|0|0",
                "PUBLISHED authoring unexpectedly changed runtime activation state",
            )

            maintenance_window_id = open_runtime_map_maintenance_window(
                site_code
            )
            _, activated = shared.run_compiler(
                [
                    "activate",
                    manifest_uri,
                    "--actor",
                    "map-authoring-smoke",
                    "--reason",
                    "establish non-null ACTIVE publish fence",
                ],
                environment,
                "activate initial authoring map",
            )
            assert activated is not None
            activated_runtime = activated.get("runtime") or {}
            activation_event_id = str(activated.get("activationEventId") or "")
            shared.require(
                activated.get("operation") == "ACTIVATE"
                and activated.get("idempotentReplay") is False
                and activated_runtime.get("generation") == 1
                and activated_runtime.get("active", {}).get("mapVersionId")
                == map_version_id
                and activated_runtime.get("active", {}).get("status")
                == "PUBLISHED"
                and activation_event_id,
                "failed to establish ACTIVE == current PUBLISHED baseline",
            )
            _, activation_replay = shared.run_compiler(
                [
                    "activate",
                    manifest_uri,
                    "--actor",
                    "map-authoring-smoke",
                    "--reason",
                    "replay non-null ACTIVE publish fence",
                ],
                environment,
                "replay initial authoring map activation",
            )
            assert activation_replay is not None
            shared.require(
                activation_replay.get("idempotentReplay") is True
                and activation_replay.get("activationEventId")
                == activation_event_id
                and activation_replay.get("runtime") == activated_runtime,
                "initial authoring activation replay changed runtime identity",
            )
            close_runtime_map_maintenance_window(
                site_code, maintenance_window_id
            )
            runtime_snapshot = shared.psql_scalar(
                "SELECT concat_ws('|', active_map_version_id::text, "
                "generation::text, manifest_sha256::text, "
                "COALESCE(previous_map_version_id::text, '')) "
                "FROM site_map_runtime WHERE site_id = (SELECT id FROM sites "
                "WHERE code = "
                + shared.sql_literal(site_code)
                + ");"
            )
            activation_ledger_snapshot = shared.psql_scalar(
                "SELECT concat_ws('|', count(*), min(id::text), max(id::text)) "
                "FROM map_activation_events;"
            )
            shared.require(
                runtime_snapshot
                == f"{map_version_id}|1|{manifest_sha256}|"
                and activation_ledger_snapshot
                == f"1|{activation_event_id}|{activation_event_id}",
                "activation baseline did not persist one exact runtime/ledger identity",
            )

            successor_payload = json.loads(canonical_source)
            successor_version = "0.2.0"
            successor_payload["mapVersion"] = {
                "version": successor_version,
                "name": "MVP simple topology authoring successor",
            }
            successor_payload["locations"][0]["name"] = (
                "Pickup station 01 reviewed successor"
            )
            successor_source, successor_source_sha256 = validate_source(
                map_url,
                json.dumps(successor_payload, separators=(",", ":")),
            )
            successor_save_status, successor_saved = persist_source(
                authoring_url, successor_source, successor_source_sha256
            )
            successor_map_version_id = str(
                successor_saved.get("data", {}).get("mapVersionId") or ""
            )
            shared.require(
                successor_save_status == 201
                and successor_saved.get("data", {}).get("status") == "DRAFT"
                and successor_map_version_id,
                "failed to persist successor DRAFT over an ACTIVE/PUBLISHED baseline",
            )
            successor_compile_status, successor_compiled = (
                compile_persisted_version(
                    authoring_url,
                    successor_map_version_id,
                    successor_source_sha256,
                )
            )
            successor_manifest_sha256 = str(
                successor_compiled.get("data", {}).get("manifestSha256") or ""
            )
            shared.require(
                successor_compile_status == 200
                and successor_compiled.get("data", {}).get("status")
                == "VALIDATED"
                and len(successor_manifest_sha256) == 64,
                "failed to compile successor candidate for fenced publication",
            )
            successor_impact_status, successor_impact = review_compiled_version(
                authoring_url,
                successor_map_version_id,
                "impact",
                successor_source_sha256,
                successor_manifest_sha256,
            )
            successor_impact_data = successor_impact.get("data") or {}
            successor_baseline = successor_impact_data.get("baseline") or {}
            successor_current_published = (
                successor_impact_data.get("currentPublished") or {}
            )
            shared.require(
                successor_impact_status == 200
                and successor_impact_data.get("candidate", {}).get("mapVersionId")
                == successor_map_version_id
                and successor_baseline.get("mapVersionId") == map_version_id
                and successor_baseline.get("status") == "PUBLISHED"
                and successor_baseline.get("activationGeneration") == 1
                and successor_current_published.get("mapVersionId")
                == map_version_id
                and successor_current_published.get("status") == "PUBLISHED"
                and successor_impact_data.get("level") == "SOFT"
                and successor_impact_data.get("totalChanges") == 1
                and successor_impact_data.get("publishEligible") is True,
                "successor impact lost non-null ACTIVE/PUBLISHED review fences",
            )
            successor_confirmation = {
                "impactSha256": successor_impact_data["impactSha256"],
                "expectedActive": {
                    key: successor_baseline[key]
                    for key in (
                        "mapVersionId",
                        "sourceSha256",
                        "manifestSha256",
                        "activationGeneration",
                    )
                },
                "expectedPublished": {
                    key: successor_current_published[key]
                    for key in (
                        "mapVersionId",
                        "sourceSha256",
                        "manifestSha256",
                    )
                },
            }
            successor_publish_status, successor_published = (
                publish_compiled_version(
                    authoring_url,
                    successor_map_version_id,
                    successor_source_sha256,
                    successor_manifest_sha256,
                    successor_confirmation,
                )
            )
            successor_receipt = successor_published.get("data") or {}
            successor_active = successor_receipt.get("active") or {}
            shared.require(
                successor_publish_status == 200
                and successor_receipt.get("candidate", {}).get("mapVersionId")
                == successor_map_version_id
                and successor_receipt.get("candidate", {}).get("status")
                == "PUBLISHED"
                and successor_receipt.get("idempotentReplay") is False
                and successor_receipt.get("runtimeChanged") is False
                and successor_active.get("mapVersionId") == map_version_id
                and successor_active.get("status") == "ARCHIVED"
                and successor_active.get("activationGeneration") == 1,
                "successor Publish did not preserve the archived ACTIVE runtime receipt",
            )
            catalog_runtime_snapshot = shared.psql_scalar(
                "SELECT concat_ws('|', "
                "(SELECT status::text FROM map_versions WHERE id = "
                + shared.sql_literal(map_version_id)
                + "::uuid), "
                "(SELECT status::text FROM map_versions WHERE id = "
                + shared.sql_literal(successor_map_version_id)
                + "::uuid), runtime.active_map_version_id::text, "
                "runtime.generation::text, runtime.manifest_sha256::text, "
                "(SELECT count(*) FROM map_activation_events), "
                "(SELECT count(*) FROM map_versions WHERE status = 'PUBLISHED')) "
                "FROM site_map_runtime runtime WHERE runtime.site_id = "
                "(SELECT id FROM sites WHERE code = "
                + shared.sql_literal(site_code)
                + ");"
            )
            shared.require(
                catalog_runtime_snapshot
                == (
                    f"ARCHIVED|PUBLISHED|{map_version_id}|1|"
                    f"{manifest_sha256}|1|1"
                )
                and shared.psql_scalar(
                    "SELECT concat_ws('|', count(*), min(id::text), max(id::text)) "
                    "FROM map_activation_events;"
                )
                == activation_ledger_snapshot,
                "catalog Publish changed runtime pointer/generation/ledger or PUBLISHED uniqueness",
            )
            successor_replay_status, successor_replayed = (
                publish_compiled_version(
                    authoring_url,
                    successor_map_version_id,
                    successor_source_sha256,
                    successor_manifest_sha256,
                    successor_confirmation,
                )
            )
            successor_replay_receipt = successor_replayed.get("data") or {}
            shared.require(
                successor_replay_status == 200
                and successor_replay_receipt.get("idempotentReplay") is True
                and successor_replay_receipt.get("runtimeChanged") is False
                and successor_replay_receipt.get("active", {}).get("mapVersionId")
                == map_version_id
                and successor_replay_receipt.get("active", {}).get("status")
                == "ARCHIVED"
                and shared.psql_scalar(
                    "SELECT concat_ws('|', active_map_version_id::text, "
                    "generation::text, manifest_sha256::text, "
                    "COALESCE(previous_map_version_id::text, '')) "
                    "FROM site_map_runtime WHERE site_id = (SELECT id FROM sites "
                    "WHERE code = "
                    + shared.sql_literal(site_code)
                    + ");"
                )
                == runtime_snapshot
                and shared.psql_scalar(
                    "SELECT concat_ws('|', count(*), min(id::text), max(id::text)) "
                    "FROM map_activation_events;"
                )
                == activation_ledger_snapshot,
                "exact successor replay changed catalog-only publication state",
            )
            summary = {
                "success": True,
                "siteCode": site_code,
                "mapVersion": version,
                "mapVersionId": map_version_id,
                "sourceSha256": source_sha256,
                "status": "PUBLISHED",
                "exactReplay": True,
                "restartReopen": True,
                "conflictFenced": True,
                "compileIdentityFenced": True,
                "compileExactReplay": True,
                "compileRestartReplay": True,
                "artifactConflictFenced": True,
                "filesystemFailurePreservedDraft": True,
                "nonCanonicalRootRejected": True,
                "strictBundleValidated": True,
                "candidatePreviewIdentityFenced": True,
                "candidateArtifactIntegrityFenced": True,
                "candidateImpactDeterministic": True,
                "candidatePublishIdentityFenced": True,
                "candidatePublishExactReplay": True,
                "candidatePublishRuntimeIsolated": True,
                "candidatePublishNonNullCasFenced": True,
                "candidatePublishArchivedActivePreserved": True,
                "successorMapVersion": successor_version,
                "successorMapVersionId": successor_map_version_id,
                "compilerVersion": "mhs-map-compiler/0.2.0",
                "manifestSha256": manifest_sha256,
                "runtimeRows": 1,
                "activationEvents": 1,
            }
        finally:
            if failing_authoring_process is not None:
                stop_service(failing_authoring_process)
                try:
                    (temporary / "unwritable-artifacts").chmod(0o700)
                except FileNotFoundError:
                    pass
            if authoring_process is not None:
                stop_service(authoring_process)
            if map_process is not None:
                stop_service(map_process)
            if temporary_database_created:
                try:
                    shared.run(shared.compose("up", "-d", "postgres"), timeout=120)
                    shared.wait_for_tcp(
                        "127.0.0.1", int(os.environ["POSTGRES_PORT"]), 60
                    )
                    shared.wait_for_admin_postgres()
                    shared.psql(
                        f'DROP DATABASE IF EXISTS "{shared.TARGET_DATABASE}" WITH (FORCE);',
                        database=shared.admin_database(),
                    )
                except (
                    subprocess.CalledProcessError,
                    subprocess.TimeoutExpired,
                    RuntimeError,
                ) as error:
                    output = getattr(error, "stdout", "") or ""
                    if output:
                        print(output, end="", file=sys.stderr)
                    cleanup_errors.append("failed to drop temporary authoring database")
            if started_here:
                try:
                    shared.run(shared.compose("stop", "postgres"), timeout=120)
                except (
                    subprocess.CalledProcessError,
                    subprocess.TimeoutExpired,
                ) as error:
                    output = getattr(error, "stdout", "") or ""
                    if output:
                        print(output, end="", file=sys.stderr)
                    cleanup_errors.append("failed to stop smoke-owned postgres")

    if cleanup_errors:
        raise RuntimeError("; ".join(cleanup_errors))
    shared.require(summary is not None, "map authoring smoke produced no result")
    print(json.dumps(summary, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.CalledProcessError as error:
        if error.stdout:
            print(error.stdout, end="", file=sys.stderr)
        raise SystemExit(error.returncode)
    except subprocess.TimeoutExpired as error:
        if error.stdout:
            print(error.stdout, end="", file=sys.stderr)
        print(f"command timed out after {error.timeout}s", file=sys.stderr)
        raise SystemExit(124)
    except (OSError, RuntimeError, ValueError) as error:
        print(str(error), file=sys.stderr)
        raise SystemExit(1)
