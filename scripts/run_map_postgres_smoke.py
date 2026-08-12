from __future__ import annotations

import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any


ROOT = Path(__file__).resolve().parents[1]
MAP_COMPILER = ROOT / "build/cpp/amr_map_compiler"
MAP_SERVICE = ROOT / "build/cpp/amr_map_service"
SOURCE_MAP = ROOT / "examples/maps/mvp-simple-map.json"
TARGET_DATABASE = ""


def run(
    command: list[str],
    *,
    env: dict[str, str] | None = None,
    timeout: int = 120,
    check: bool = True,
    announce: bool = True,
) -> subprocess.CompletedProcess[str]:
    if announce:
        print("+ " + " ".join(command), flush=True)
    return subprocess.run(
        command,
        cwd=ROOT,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
        check=check,
    )


def compose(*arguments: str) -> list[str]:
    return ["docker", "compose", *arguments]


def available_host_port(preferred: int) -> int:
    for port in (preferred, 0):
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                sock.bind(("127.0.0.1", port))
                return int(sock.getsockname()[1])
        except OSError:
            continue
    raise RuntimeError("could not allocate a PostgreSQL host port")


def compose_published_port(service: str, container_port: int) -> int:
    output = run(compose("port", service, str(container_port)), timeout=30).stdout
    binding = next((line.strip() for line in output.splitlines() if line.strip()), "")
    if not binding:
        raise RuntimeError(
            f"running {service} has no published port {container_port}"
        )
    try:
        return int(binding.rsplit(":", 1)[-1])
    except ValueError as error:
        raise RuntimeError(
            f"cannot parse published port for {service}: {binding}"
        ) from error


def configure_postgres_port(running_before: set[str]) -> None:
    if "postgres" not in running_before:
        os.environ.setdefault("POSTGRES_PORT", str(available_host_port(5432)))
        return
    published = compose_published_port("postgres", 5432)
    configured = os.environ.get("POSTGRES_PORT")
    if configured is not None and int(configured) != published:
        raise RuntimeError(
            f"postgres is already running on port {published}, but "
            f"POSTGRES_PORT={configured} would recreate it"
        )
    os.environ["POSTGRES_PORT"] = str(published)


def wait_for_tcp(host: str, port: int, timeout_seconds: int) -> None:
    deadline = time.monotonic() + timeout_seconds
    last_error: OSError | None = None
    while time.monotonic() < deadline:
        try:
            with socket.create_connection((host, port), timeout=1.0):
                return
        except OSError as error:
            last_error = error
            time.sleep(0.5)
    raise RuntimeError(f"PostgreSQL TCP endpoint did not become ready: {last_error}")


def postgres_user() -> str:
    return os.environ.get("POSTGRES_USER", "amr")


def admin_database() -> str:
    return os.environ.get("POSTGRES_DB", "amr_scheduler")


def psql_arguments(*arguments: str, database: str | None = None) -> list[str]:
    selected_database = TARGET_DATABASE if database is None else database
    return compose(
        "exec",
        "-T",
        "postgres",
        "psql",
        "-X",
        "-U",
        postgres_user(),
        "-d",
        selected_database,
        *arguments,
    )


def wait_for_admin_postgres(timeout_seconds: int = 60) -> None:
    deadline = time.monotonic() + timeout_seconds
    last_output = ""
    while time.monotonic() < deadline:
        completed = run(
            psql_arguments("-Atqc", "SELECT 1;", database=admin_database()),
            timeout=10,
            check=False,
            announce=False,
        )
        if completed.returncode == 0 and completed.stdout.strip() == "1":
            return
        last_output = completed.stdout
        time.sleep(0.5)
    raise RuntimeError(
        "PostgreSQL did not accept admin connections; last output:\n" + last_output
    )


def psql(command: str, *, database: str | None = None) -> None:
    completed = run(
        psql_arguments(
            "-v", "ON_ERROR_STOP=1", "-c", command, database=database
        ),
        timeout=60,
    )
    if completed.stdout:
        print(completed.stdout, end="", flush=True)


def psql_file(container_path: str) -> None:
    completed = run(
        psql_arguments("-v", "ON_ERROR_STOP=1", "-f", container_path),
        timeout=90,
    )
    if completed.stdout:
        print(completed.stdout, end="", flush=True)


def psql_scalar(query: str) -> str:
    return run(psql_arguments("-Atqc", query), timeout=30).stdout.strip()


def sql_literal(value: str) -> str:
    return "'" + value.replace("'", "''") + "'"


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def parse_cli_json(output: str, step: str) -> dict[str, Any]:
    for line in reversed(output.splitlines()):
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            parsed = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(parsed, dict):
            return parsed
    raise RuntimeError(f"{step} did not emit a JSON object:\n{output}")


def compiler_environment(postgres_port: int) -> dict[str, str]:
    environment = os.environ.copy()
    environment.update(
        {
            "POSTGRES_HOST": "127.0.0.1",
            "POSTGRES_PORT": str(postgres_port),
            "POSTGRES_DB": TARGET_DATABASE,
            "POSTGRES_USER": postgres_user(),
            "POSTGRES_PASSWORD": os.environ.get(
                "POSTGRES_PASSWORD", "amr_password"
            ),
        }
    )
    return environment


def request_json(
    base_url: str,
    path: str,
    *,
    method: str = "GET",
    body: str | None = None,
    content_type: str = "application/json",
    extra_headers: dict[str, str] | None = None,
) -> tuple[int, dict[str, Any]]:
    headers = {"Accept": "application/json"}
    if extra_headers:
        headers.update(extra_headers)
    data = None
    if body is not None:
        data = body.encode("utf-8")
        headers["Content-Type"] = content_type
    request = urllib.request.Request(
        base_url + path,
        data=data,
        headers=headers,
        method=method,
    )
    try:
        with urllib.request.urlopen(request, timeout=2.0) as response:
            return int(response.status), json.loads(
                response.read().decode("utf-8")
            )
    except urllib.error.HTTPError as error:
        return int(error.code), json.loads(error.read().decode("utf-8"))


def raw_http_status(port: int, request: bytes) -> int:
    with socket.create_connection(("127.0.0.1", port), timeout=3.0) as connection:
        try:
            connection.sendall(request)
        except BrokenPipeError:
            pass
        try:
            connection.shutdown(socket.SHUT_WR)
        except OSError:
            pass
        response = bytearray()
        while True:
            try:
                chunk = connection.recv(4096)
            except ConnectionResetError:
                # Strict HTTP rejection may close with unread request bytes,
                # which is surfaced as RST after the response was delivered.
                break
            if not chunk:
                break
            response.extend(chunk)
    status_line = bytes(response).split(b"\r\n", 1)[0].decode("ascii")
    try:
        return int(status_line.split(" ", 2)[1])
    except (IndexError, ValueError) as error:
        raise RuntimeError(f"invalid raw HTTP response: {status_line!r}") from error


def assert_absolute_http_read_deadline(port: int) -> float:
    with socket.create_connection(("127.0.0.1", port), timeout=2.0) as connection:
        connection.settimeout(1.0)
        started = time.monotonic()
        connection.sendall(b"G")
        closed = False
        while time.monotonic() - started < 5.75:
            time.sleep(0.5)
            try:
                connection.sendall(b"E")
            except socket.timeout:
                closed = False
                break
            except OSError:
                closed = True
                break
        if not closed:
            try:
                closed = connection.recv(1) == b""
            except socket.timeout:
                closed = False
            except OSError:
                closed = True
        elapsed = time.monotonic() - started
    require(
        closed and 4.0 <= elapsed <= 6.75,
        "HTTP header/body read deadline was reset by slow incremental input",
    )
    return elapsed


def assert_map_service_read_model(
    environment: dict[str, str],
    site_code: str,
    map_version_id: str,
    map_version: str,
    activation_generation: int,
    catalog_status: str,
) -> dict[str, Any]:
    port = available_host_port(18084)
    service_environment = environment.copy()
    service_environment.update(
        {
            "MAP_SITE_CODE": site_code,
            "MAP_SERVICE_HOST": "127.0.0.1",
            "MAP_SERVICE_PORT": str(port),
        }
    )
    process = subprocess.Popen(
        [str(MAP_SERVICE)],
        cwd=ROOT,
        env=service_environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    base_url = f"http://127.0.0.1:{port}"
    try:
        deadline = time.monotonic() + 15
        last_error: Exception | None = None
        while time.monotonic() < deadline:
            if process.poll() is not None:
                stdout, stderr = process.communicate(timeout=1)
                raise RuntimeError(
                    "map service exited before becoming healthy\n"
                    f"stdout:\n{stdout}\nstderr:\n{stderr}"
                )
            try:
                status, health = request_json(base_url, "/healthz")
                if status == 200 and health.get("success") is True:
                    break
            except (OSError, ValueError, urllib.error.URLError) as error:
                last_error = error
            time.sleep(0.2)
        else:
            raise RuntimeError(
                f"map service did not become healthy: {last_error}"
            )

        current_status, current = request_json(
            base_url, "/api/v1/maps/current"
        )
        require(current_status == 200, "current runtime map API failed")
        current_data = current.get("data", {})
        require(
            current_data.get("mapVersionId") == map_version_id
            and current_data.get("siteCode") == site_code
            and current_data.get("mapVersion") == map_version
            and current_data.get("status") == catalog_status
            and current_data.get("activationGeneration")
            == activation_generation
            and current_data.get("uiMapUrl")
            == "/api/v1/maps/current/ui-map"
            and len(str(current_data.get("manifestSha256", ""))) == 64,
            "current runtime map API lost activation identity",
        )

        ui_status, ui = request_json(
            base_url, "/api/v1/maps/current/ui-map"
        )
        require(ui_status == 200, "current UI map API failed")
        ui_data = ui.get("data", {})
        ui_runtime = ui_data.get("runtime", {})
        ui_map = ui_data.get("uiMap", {})
        require(
            ui_runtime.get("manifestSha256")
            == current_data.get("manifestSha256")
            and ui_map.get("schemaVersion") == "mhs.ui-map/v1"
            and ui_map.get("site", {}).get("code") == site_code
            and ui_map.get("mapVersion") == map_version
            and len(ui_map.get("floors", [])) == 2
            and len(ui_map.get("waypoints", [])) == 6
            and len(ui_map.get("sourceLanes", [])) == 5
            and len(ui_map.get("directedLanes", [])) == 10
            and len(ui_map.get("locations", [])) == 3,
            "current UI map API did not return the compiler read model",
        )

        locations_status, locations = request_json(
            base_url,
            "/api/v1/maps/current/locations?floorCode=F1&enabled=true",
        )
        require(
            locations_status == 200
            and len(locations.get("data", {}).get("items", [])) == 2,
            "current map location filters are wrong",
        )
        invalid_status, invalid = request_json(
            base_url, "/api/v1/maps/current/locations?type=BOGUS"
        )
        require(
            invalid_status == 400
            and invalid.get("error", {}).get("code") == "VALIDATION_ERROR",
            "current map location API accepted an invalid filter",
        )

        source_text = SOURCE_MAP.read_text(encoding="utf-8")
        validation_status, validation = request_json(
            base_url,
            "/api/v1/maps/validate",
            method="POST",
            body=source_text,
        )
        validation_data = validation.get("data", {})
        canonical_source = validation_data.get("canonicalSource")
        require(
            validation_status == 200
            and validation.get("success") is True
            and validation_data.get("valid") is True
            and validation_data.get("issues") == []
            and validation_data.get("compilerVersion")
            == "mhs-map-compiler/0.2.0"
            and isinstance(canonical_source, str)
            and hashlib.sha256(canonical_source.encode("utf-8")).hexdigest()
            == validation_data.get("sourceSha256")
            == current_data.get("sourceSha256"),
            "stateless map validation did not return the canonical compiler identity",
        )
        canonical_map = json.loads(canonical_source)
        require(
            canonical_map.get("schemaVersion") == "mhs.map/v1"
            and canonical_map.get("site", {}).get("code") == site_code
            and canonical_map.get("mapVersion", {}).get("version") == map_version
            and len(canonical_map.get("waypoints", [])) == 6
            and len(canonical_map.get("lanes", [])) == 5,
            "stateless map validation canonical source has the wrong topology",
        )

        invalid_map_status, invalid_map = request_json(
            base_url,
            "/api/v1/maps/validate",
            method="POST",
            body='{"schemaVersion":"mhs.map/v1"}',
        )
        require(
            invalid_map_status == 200
            and invalid_map.get("success") is True
            and invalid_map.get("data", {}).get("valid") is False
            and invalid_map.get("data", {}).get("canonicalSource") is None
            and len(invalid_map.get("data", {}).get("issues", [])) > 0,
            "stateless map validation did not report an invalid draft",
        )

        foreign_source = json.loads(source_text)
        foreign_source["site"]["code"] = "SITE_OTHER"
        foreign_status, foreign = request_json(
            base_url,
            "/api/v1/maps/validate",
            method="POST",
            body=json.dumps(foreign_source),
        )
        require(
            foreign_status == 200
            and foreign.get("data", {}).get("valid") is False
            and any(
                issue.get("code") == "SITE_SCOPE_MISMATCH"
                and issue.get("path") == "/site/code"
                for issue in foreign.get("data", {}).get("issues", [])
            ),
            "stateless map validation accepted a draft for another Site",
        )
        read_deadline_seconds = assert_absolute_http_read_deadline(port)
        recovery_started = time.monotonic()
        recovery_status, recovery = request_json(base_url, "/healthz")
        require(
            recovery_status == 200
            and recovery.get("success") is True
            and time.monotonic() - recovery_started < 2.0,
            "map service did not recover immediately after a slow-reader timeout",
        )
        raw_prefix = b"POST /api/v1/maps/validate HTTP/1.1\r\nHost: localhost\r\n"
        require(
            raw_http_status(
                port,
                raw_prefix + b"Content-Length: -1\r\n\r\n",
            )
            == 400,
            "HTTP server accepted a negative Content-Length",
        )
        require(
            raw_http_status(
                port,
                raw_prefix
                + b"Content-Length: 0\r\nContent-Length: 0\r\n\r\n",
            )
            == 400,
            "HTTP server accepted duplicate Content-Length headers",
        )
        require(
            raw_http_status(
                port,
                b"GET /healthz HTTP/1.1\r\nHost: first\r\nHost: second\r\n\r\n",
            )
            == 400,
            "HTTP server accepted a duplicate singleton header",
        )
        require(
            raw_http_status(
                port,
                b"GET /healthz\r\nHost: localhost\r\n\r\n",
            )
            == 400,
            "HTTP server accepted a malformed request line",
        )
        require(
            raw_http_status(
                port,
                b"GET /healthz HTTP/1.1\r\nBad Header: value\r\n\r\n",
            )
            == 400,
            "HTTP server accepted an invalid header name",
        )
        require(
            raw_http_status(
                port,
                b"GET /healthz HTTP/1.1\r\nX-Test: value\r\n\r\n",
            )
            == 400,
            "HTTP server accepted HTTP/1.1 without a Host header",
        )
        require(
            raw_http_status(
                port,
                raw_prefix + b"Transfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
            )
            == 400,
            "HTTP server accepted an unsupported Transfer-Encoding",
        )
        require(
            raw_http_status(
                port,
                raw_prefix + b"Content-Length: 4194305\r\n\r\n",
            )
            == 413,
            "HTTP server did not reject an oversized request body",
        )
        require(
            raw_http_status(
                port,
                b"GET /healthz HTTP/1.1\r\nHost: localhost\r\nX-Fill: "
                + b"x" * 65536
                + b"\r\n\r\n",
            )
            == 431,
            "HTTP server did not reject oversized headers",
        )
        return {
            "current": True,
            "uiMap": True,
            "locations": True,
            "draftValidation": True,
            "httpRequestLimits": True,
            "absoluteReadDeadlineSeconds": round(read_deadline_seconds, 3),
            "activationGeneration": activation_generation,
            "catalogStatus": catalog_status,
        }
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


def run_compiler(
    arguments: list[str],
    environment: dict[str, str],
    step: str,
    *,
    expect_success: bool = True,
) -> tuple[subprocess.CompletedProcess[str], dict[str, Any] | None]:
    completed = run(
        [str(MAP_COMPILER), *arguments],
        env=environment,
        timeout=90,
        check=False,
    )
    if completed.stdout:
        print(completed.stdout, end="", flush=True)
    if expect_success:
        require(
            completed.returncode == 0,
            f"{step} failed with exit {completed.returncode}",
        )
        result = parse_cli_json(completed.stdout, step)
        require(result.get("success") is True, f"{step} did not report success")
        return completed, result
    require(completed.returncode != 0, f"{step} unexpectedly succeeded")
    return completed, None


def write_json(path: Path, payload: dict[str, Any]) -> None:
    path.write_text(
        json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=True) + "\n",
        encoding="utf-8",
    )


def map_counts(site_code: str, version: str) -> dict[str, int]:
    site = sql_literal(site_code)
    map_version = sql_literal(version)
    identity = (
        "SELECT mv.id FROM map_versions mv "
        "JOIN sites s ON s.id = mv.site_id "
        f"WHERE s.code = {site} AND mv.version = {map_version}"
    )
    return {
        table: int(
            psql_scalar(
                f"SELECT count(*) FROM {table} WHERE map_version_id = "
                f"({identity});"
            )
        )
        for table in ("waypoints", "lanes", "locations")
    }


def map_status(site_code: str, version: str) -> str:
    return psql_scalar(
        "SELECT mv.status::text FROM map_versions mv "
        "JOIN sites s ON s.id = mv.site_id "
        f"WHERE s.code = {sql_literal(site_code)} "
        f"AND mv.version = {sql_literal(version)};"
    )


def open_maintenance_window(
    site_code: str,
    key: str,
    *,
    actor: str = "map-postgres-smoke",
) -> str:
    request_sha256 = hashlib.sha256(
        f"open|{site_code}|{key}|{actor}".encode("utf-8")
    ).hexdigest()
    window_id = psql_scalar(
        "INSERT INTO map_maintenance_windows ("
        "site_id, status, opened_by, open_reason, change_reference, "
        "open_idempotency_key, open_request_sha256) "
        "SELECT site.id, 'OPEN', "
        f"{sql_literal(actor)}, 'PostgreSQL smoke maintenance', "
        f"{sql_literal('SMOKE-' + key)}, {sql_literal(key)}, "
        f"{sql_literal(request_sha256)} FROM sites site "
        f"WHERE site.code = {sql_literal(site_code)} RETURNING id::text;"
    )
    require(window_id != "", "failed to open the smoke maintenance window")
    return window_id


def close_maintenance_window(
    window_id: str,
    key: str,
    *,
    actor: str = "map-postgres-smoke",
) -> None:
    request_sha256 = hashlib.sha256(
        f"close|{window_id}|{key}|{actor}".encode("utf-8")
    ).hexdigest()
    status = psql_scalar(
        "UPDATE map_maintenance_windows SET status = 'CLOSED', "
        f"closed_by = {sql_literal(actor)}, "
        "close_reason = 'PostgreSQL smoke maintenance complete', "
        f"verification_reference = {sql_literal('VERIFY-' + key)}, "
        "closed_at = now(), "
        f"close_idempotency_key = {sql_literal(key)}, "
        f"close_request_sha256 = {sql_literal(request_sha256)}, "
        "updated_at = now() "
        f"WHERE id = {sql_literal(window_id)}::uuid AND status = 'OPEN' "
        "RETURNING status;"
    )
    require(status == "CLOSED", "failed to close the smoke maintenance window")


def map_source_sha(site_code: str, version: str) -> str:
    return psql_scalar(
        "SELECT mv.source_sha256::text FROM map_versions mv "
        "JOIN sites s ON s.id = mv.site_id "
        f"WHERE s.code = {sql_literal(site_code)} "
        f"AND mv.version = {sql_literal(version)};"
    )


def table_totals() -> tuple[int, ...]:
    value = psql_scalar(
        "SELECT concat_ws(',', "
        "(SELECT count(*) FROM sites), "
        "(SELECT count(*) FROM floors), "
        "(SELECT count(*) FROM map_versions), "
        "(SELECT count(*) FROM waypoints), "
        "(SELECT count(*) FROM lanes), "
        "(SELECT count(*) FROM locations));"
    )
    return tuple(int(part) for part in value.split(","))


def assert_imported_shape(site_code: str, version: str) -> dict[str, int]:
    counts = map_counts(site_code, version)
    require(counts == {"waypoints": 6, "lanes": 10, "locations": 3},
            f"unexpected imported map counts: {counts}")
    site = sql_literal(site_code)
    map_version = sql_literal(version)
    inconsistent_references = int(
        psql_scalar(
            "SELECT "
            "(SELECT count(*) FROM lanes l "
            " JOIN waypoints f ON f.id = l.from_waypoint_id "
            " JOIN waypoints t ON t.id = l.to_waypoint_id "
            " JOIN map_versions mv ON mv.id = l.map_version_id "
            " JOIN sites s ON s.id = mv.site_id "
            f" WHERE s.code = {site} AND mv.version = {map_version} "
            " AND (f.map_version_id <> mv.id OR t.map_version_id <> mv.id)) + "
            "(SELECT count(*) FROM locations loc "
            " JOIN waypoints w ON w.id = loc.waypoint_id "
            " JOIN map_versions mv ON mv.id = loc.map_version_id "
            " JOIN sites s ON s.id = mv.site_id "
            f" WHERE s.code = {site} AND mv.version = {map_version} "
            " AND w.map_version_id <> mv.id);"
        )
    )
    require(inconsistent_references == 0, "map import created cross-version references")
    directed_lanes = int(
        psql_scalar(
            "SELECT count(*) FROM lanes l "
            "JOIN map_versions mv ON mv.id = l.map_version_id "
            "JOIN sites s ON s.id = mv.site_id "
            f"WHERE s.code = {site} AND mv.version = {map_version} "
            "AND l.direction = 'ONE_WAY';"
        )
    )
    require(directed_lanes == 10, "TWO_WAY source lanes were not expanded")
    return counts


def assert_artifacts(directory: Path) -> None:
    expected = {
        "gazebo-world.sdf",
        "manifest.json",
        "rmf-nav-graph.yaml",
        "ui-map.json",
        "vda5050-map.json",
    }
    actual = {path.name for path in directory.iterdir() if path.is_file()}
    require(actual == expected, f"unexpected artifact set: {sorted(actual)}")
    require(all((directory / name).stat().st_size > 0 for name in expected),
            "map compiler emitted an empty artifact")


def main() -> int:
    global TARGET_DATABASE

    if not MAP_COMPILER.is_file():
        print(
            "missing build/cpp/amr_map_compiler; run `make cpp-build` first",
            file=sys.stderr,
        )
        return 2
    if not MAP_SERVICE.is_file():
        print(
            "missing build/cpp/amr_map_service; run `make cpp-build` first",
            file=sys.stderr,
        )
        return 2
    if not SOURCE_MAP.is_file():
        print("missing examples/maps/mvp-simple-map.json", file=sys.stderr)
        return 2
    if shutil.which("docker") is None:
        print("docker is required for map-postgres-smoke", file=sys.stderr)
        return 2

    running_before = set(
        run(compose("ps", "--status", "running", "--services"), timeout=30)
        .stdout.split()
    )
    configure_postgres_port(running_before)
    started_here = "postgres" not in running_before
    temporary_database_created = False
    cleanup_errors: list[str] = []
    summary: dict[str, Any] | None = None

    with tempfile.TemporaryDirectory(prefix="mhs-map-postgres-") as directory:
        temporary = Path(directory)
        try:
            run(compose("up", "-d", "postgres"), timeout=180)
            postgres_port = int(os.environ["POSTGRES_PORT"])
            wait_for_tcp("127.0.0.1", postgres_port, 60)
            wait_for_admin_postgres()

            TARGET_DATABASE = (
                f"amr_map_smoke_{os.getpid()}_{int(time.time() * 1000)}"
            )
            psql(
                f'CREATE DATABASE "{TARGET_DATABASE}";',
                database=admin_database(),
            )
            temporary_database_created = True
            psql_file("/docker-entrypoint-initdb.d/001-schema.sql")
            psql_file("/migrations/003-map-compiler.sql")
            psql_file("/migrations/004-map-runtime-activation.sql")
            psql_file("/migrations/004-map-runtime-activation.sql")
            psql_file("/migrations/005-map-authoring-source.sql")
            psql_file("/migrations/005-map-authoring-source.sql")
            psql_file("/migrations/006-map-maintenance-window.sql")
            psql_file("/migrations/006-map-maintenance-window.sql")
            psql_file("/migrations/007-map-activation-command.sql")
            psql_file("/migrations/007-map-activation-command.sql")
            psql_file("/migrations/008-map-runtime-verification.sql")
            psql_file("/migrations/008-map-runtime-verification.sql")
            psql_file("/migrations/011-map-runtime-verification-freshness.sql")
            psql_file("/migrations/011-map-runtime-verification-freshness.sql")
            require(
                psql_scalar(
                    "SELECT count(*) FROM information_schema.columns "
                    "WHERE table_name = 'map_versions' "
                    "AND column_name IN ('source_sha256', 'source_payload', "
                    "'compiler_version', 'manifest_artifact_uri', "
                    "'ui_artifact_uri');"
                )
                == "5",
                "map compiler migration 003 was not applied",
            )
            require(
                psql_scalar(
                    "SELECT concat_ws(',', "
                    "to_regclass('site_map_runtime')::text, "
                    "to_regclass('map_activation_events')::text);"
                )
                == "site_map_runtime,map_activation_events",
                "map runtime activation migration 004 was not applied",
            )
            order_fence_constraint = psql_scalar(
                "SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                "WHERE conrelid = 'transport_orders'::regclass "
                "AND conname = 'transport_orders_runtime_map_pair_check';"
            )
            route_fence_constraint = psql_scalar(
                "SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                "WHERE conrelid = 'route_segments'::regclass "
                "AND conname = 'route_segments_runtime_map_tuple_check';"
            )
            require(
                "map_activation_generation IS NOT NULL"
                in order_fence_constraint,
                "transport order runtime map fence permits a partial tuple",
            )
            require(
                "map_manifest_sha256 IS NOT NULL" in route_fence_constraint
                and "map_activation_generation IS NOT NULL"
                in route_fence_constraint,
                "route segment runtime map fence permits a partial tuple",
            )
            require(
                psql_scalar(
                    "SELECT count(*) FROM information_schema.columns "
                    "WHERE table_name = 'map_versions' "
                    "AND column_name = 'source_canonical';"
                )
                == "1",
                "map authoring migration 005 was not applied",
            )
            require(
                psql_scalar(
                    "SELECT to_regclass('map_maintenance_windows')::text;"
                )
                == "map_maintenance_windows",
                "map maintenance migration 006 was not applied",
            )

            environment = compiler_environment(postgres_port)
            source_payload = json.loads(SOURCE_MAP.read_text(encoding="utf-8"))
            site_code = str(source_payload["site"]["code"])
            first_version = str(source_payload["mapVersion"]["version"])
            first_artifacts = temporary / "artifacts-v1"

            _, first_import = run_compiler(
                [
                    "import",
                    str(SOURCE_MAP),
                    "--output-dir",
                    str(first_artifacts),
                    "--created-by",
                    "map-postgres-smoke",
                ],
                environment,
                "first map import",
            )
            assert first_import is not None
            require(first_import.get("status") == "VALIDATED",
                    "first import did not reach VALIDATED")
            require(first_import.get("idempotentReplay") is False,
                    "first import was incorrectly reported as a replay")
            first_map_id = str(first_import.get("mapVersionId") or "")
            require(first_map_id != "", "first import returned no mapVersionId")
            first_counts = assert_imported_shape(site_code, first_version)
            require(map_status(site_code, first_version) == "VALIDATED",
                    "database did not persist VALIDATED status")
            assert_artifacts(first_artifacts)

            _, exact_replay = run_compiler(
                [
                    "import",
                    str(SOURCE_MAP),
                    "--output-dir",
                    str(first_artifacts),
                    "--created-by",
                    "map-postgres-smoke-replay",
                ],
                environment,
                "exact map replay",
            )
            assert exact_replay is not None
            require(exact_replay.get("idempotentReplay") is True,
                    "exact import was not idempotent")
            require(exact_replay.get("mapVersionId") == first_map_id,
                    "exact replay returned a different mapVersionId")

            reordered_payload = dict(source_payload)
            for key in ("floors", "waypoints", "lanes", "locations"):
                reordered_payload[key] = list(reversed(source_payload[key]))
            reordered_path = temporary / "reordered-map.json"
            write_json(reordered_path, reordered_payload)
            _, reordered_replay = run_compiler(
                [
                    "import",
                    str(reordered_path),
                    "--output-dir",
                    str(first_artifacts),
                    "--created-by",
                    "map-postgres-smoke-reordered",
                ],
                environment,
                "reordered map replay",
            )
            assert reordered_replay is not None
            require(reordered_replay.get("idempotentReplay") is True,
                    "array-reordered import was not idempotent")
            require(reordered_replay.get("mapVersionId") == first_map_id,
                    "reordered replay returned a different mapVersionId")
            require(map_counts(site_code, first_version) == first_counts,
                    "an idempotent replay duplicated map rows")

            source_sha_before_conflict = map_source_sha(site_code, first_version)
            pickup_x_before_conflict = psql_scalar(
                "SELECT w.x::text FROM waypoints w "
                "JOIN map_versions mv ON mv.id = w.map_version_id "
                "JOIN sites s ON s.id = mv.site_id "
                f"WHERE s.code = {sql_literal(site_code)} "
                f"AND mv.version = {sql_literal(first_version)} "
                "AND w.code = 'PICK-01';"
            )
            conflicting_payload = json.loads(json.dumps(source_payload))
            pickup = next(
                waypoint
                for waypoint in conflicting_payload["waypoints"]
                if waypoint["code"] == "PICK-01"
            )
            pickup["x"] = float(pickup["x"]) + 0.75
            conflict_path = temporary / "conflicting-map.json"
            write_json(conflict_path, conflicting_payload)
            conflict_artifacts = temporary / "conflict-artifacts"
            conflict_process, _ = run_compiler(
                [
                    "import",
                    str(conflict_path),
                    "--output-dir",
                    str(conflict_artifacts),
                ],
                environment,
                "same-version source conflict",
                expect_success=False,
            )
            require("source SHA-256 conflict" in conflict_process.stdout,
                    "same-version conflict failed for an unexpected reason")
            require(map_source_sha(site_code, first_version) ==
                    source_sha_before_conflict,
                    "source conflict changed the stored digest")
            require(map_counts(site_code, first_version) == first_counts,
                    "source conflict changed child row counts")
            require(
                psql_scalar(
                    "SELECT w.x::text FROM waypoints w "
                    "JOIN map_versions mv ON mv.id = w.map_version_id "
                    "JOIN sites s ON s.id = mv.site_id "
                    f"WHERE s.code = {sql_literal(site_code)} "
                    f"AND mv.version = {sql_literal(first_version)} "
                    "AND w.code = 'PICK-01';"
                )
                == pickup_x_before_conflict,
                "source conflict overwrote waypoint data",
            )
            require(not conflict_artifacts.exists(),
                    "failed conflicting import wrote artifacts")

            _, first_publish = run_compiler(
                ["publish", "--site", site_code, "--version", first_version],
                environment,
                "first map publish",
            )
            assert first_publish is not None
            require(first_publish.get("status") == "PUBLISHED",
                    "first publish did not reach PUBLISHED")
            require(first_publish.get("idempotentReplay") is False,
                    "first publish was incorrectly reported as a replay")
            _, first_publish_replay = run_compiler(
                ["publish", "--site", site_code, "--version", first_version],
                environment,
                "first map publish replay",
            )
            assert first_publish_replay is not None
            require(first_publish_replay.get("idempotentReplay") is True,
                    "published map replay was not idempotent")

            no_window_activation, _ = run_compiler(
                [
                    "activate",
                    str(first_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                ],
                environment,
                "activation without a maintenance window",
                expect_success=False,
            )
            require(
                "requires an open maintenance window"
                in no_window_activation.stdout,
                "activation without a maintenance window failed for an "
                "unexpected reason",
            )
            first_window_id = open_maintenance_window(
                site_code, "map-smoke-first-open"
            )

            _, first_activation = run_compiler(
                [
                    "activate",
                    str(first_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                    "--reason",
                    "initial maintenance-window activation",
                ],
                environment,
                "first runtime map activation",
            )
            assert first_activation is not None
            first_runtime = first_activation.get("runtime", {})
            require(first_activation.get("operation") == "ACTIVATE",
                    "first activation returned the wrong operation")
            require(first_activation.get("idempotentReplay") is False,
                    "first activation was incorrectly reported as a replay")
            require(first_runtime.get("generation") == 1,
                    "first activation did not create generation 1")
            require(
                first_runtime.get("active", {}).get("mapVersion")
                == first_version,
                "first activation selected the wrong map",
            )
            first_activation_event_id = str(
                first_activation.get("activationEventId") or ""
            )
            require(first_activation_event_id != "",
                    "first activation returned no ledger event id")

            _, first_activation_replay = run_compiler(
                [
                    "activate",
                    str(first_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke-replay",
                    "--reason",
                    "exact activation replay",
                ],
                environment,
                "first runtime map activation replay",
            )
            assert first_activation_replay is not None
            require(first_activation_replay.get("idempotentReplay") is True,
                    "exact activation was not idempotent")
            require(
                first_activation_replay.get("activationEventId")
                == first_activation_event_id,
                "activation replay changed the ledger event identity",
            )
            require(
                psql_scalar("SELECT count(*) FROM map_activation_events;") == "1",
                "activation replay appended a duplicate ledger event",
            )

            _, first_resolved = run_compiler(
                ["resolve-active", "--site", site_code],
                environment,
                "resolve first active runtime map",
            )
            assert first_resolved is not None
            require(
                first_resolved.get("runtime", {}).get("active", {}).get(
                    "mapVersion"
                )
                == first_version
                and first_resolved.get("runtime", {}).get("generation") == 1,
                "resolve-active did not return the first activation",
            )

            second_payload = json.loads(json.dumps(source_payload))
            second_version = "0.2.0"
            second_payload["mapVersion"] = {
                "version": second_version,
                "name": "MVP simple topology v2",
                "baseVersion": first_version,
            }
            second_path = temporary / "second-version-map.json"
            write_json(second_path, second_payload)
            second_artifacts = temporary / "artifacts-v2"
            _, second_import = run_compiler(
                [
                    "import",
                    str(second_path),
                    "--output-dir",
                    str(second_artifacts),
                    "--created-by",
                    "map-postgres-smoke-v2",
                ],
                environment,
                "second map version import",
            )
            assert second_import is not None
            require(second_import.get("status") == "VALIDATED",
                    "second version did not reach VALIDATED")
            second_counts = assert_imported_shape(site_code, second_version)
            assert_artifacts(second_artifacts)

            _, second_publish = run_compiler(
                ["publish", "--site", site_code, "--version", second_version],
                environment,
                "second map publish",
            )
            assert second_publish is not None
            require(second_publish.get("status") == "PUBLISHED",
                    "second version did not reach PUBLISHED")
            require(map_status(site_code, first_version) == "ARCHIVED",
                    "publishing v2 did not archive v1")
            require(map_status(site_code, second_version) == "PUBLISHED",
                    "v2 was not left PUBLISHED")
            require(
                psql_scalar(
                    "SELECT count(*) FROM map_versions mv "
                    "JOIN sites s ON s.id = mv.site_id "
                    f"WHERE s.code = {sql_literal(site_code)} "
                    "AND mv.status = 'PUBLISHED';"
                )
                == "1",
                "site has more than one PUBLISHED map",
            )

            _, archived_replay = run_compiler(
                [
                    "import",
                    str(SOURCE_MAP),
                    "--output-dir",
                    str(first_artifacts),
                    "--created-by",
                    "map-postgres-smoke-archived-replay",
                ],
                environment,
                "archived map import replay",
            )
            assert archived_replay is not None
            require(archived_replay.get("idempotentReplay") is True,
                    "archived map import was not idempotent")
            require(archived_replay.get("mapVersionId") == first_map_id,
                    "archived replay returned a different mapVersionId")
            require(archived_replay.get("status") == "ARCHIVED",
                    "archived replay changed the version lifecycle state")

            archived_active_read_model = assert_map_service_read_model(
                environment,
                site_code,
                first_map_id,
                first_version,
                1,
                "ARCHIVED",
            )

            close_maintenance_window(
                first_window_id, "map-smoke-first-close"
            )
            blocker_order_public_id = "ord_map_activation_blocker"
            psql(
                f"""
INSERT INTO transport_orders (
  public_id,
  external_order_id,
  source_system,
  pickup_location_id,
  dropoff_location_id,
  status
)
SELECT
  {sql_literal(blocker_order_public_id)},
  'MAP-ACTIVATION-BLOCKER',
  'MANUAL',
  pickup.id,
  dropoff.id,
  'CREATED'
FROM locations pickup
JOIN map_versions pickup_map ON pickup_map.id = pickup.map_version_id
JOIN sites site ON site.id = pickup_map.site_id
JOIN locations dropoff ON dropoff.map_version_id = pickup_map.id
WHERE site.code = {sql_literal(site_code)}
  AND pickup_map.version = {sql_literal(second_version)}
  AND pickup.code = 'PICK-01'
  AND dropoff.code = 'DROP-01';
"""
            )
            require(
                psql_scalar(
                    "SELECT count(*) FROM transport_orders WHERE public_id = "
                    f"{sql_literal(blocker_order_public_id)};"
                )
                == "1",
                "failed to create the non-terminal activation blocker",
            )
            blocker_window_id = open_maintenance_window(
                site_code, "map-smoke-blocker-open"
            )
            order_blocked, _ = run_compiler(
                [
                    "activate",
                    str(second_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                ],
                environment,
                "activation blocked by a non-terminal order",
                expect_success=False,
            )
            require(
                "non-terminal transport orders" in order_blocked.stdout,
                "non-terminal order activation failed for an unexpected reason",
            )

            psql(
                "UPDATE transport_orders SET status = 'COMPLETED', "
                "completed_at = now() WHERE public_id = "
                f"{sql_literal(blocker_order_public_id)};"
            )
            psql(
                f"""
INSERT INTO fleets (public_id, name, vendor, rmf_fleet_name)
VALUES ('fleet_map_activation_smoke', 'Map activation smoke fleet',
        'MHS', 'map_activation_smoke_fleet');
INSERT INTO vehicles (
  public_id,
  fleet_id,
  code,
  manufacturer,
  serial_number,
  model,
  rmf_robot_name
)
SELECT
  'vehicle_map_activation_smoke',
  fleet.id,
  'map_activation_smoke_vehicle',
  'MHS',
  'map-activation-smoke-001',
  'smoke',
  'map_activation_smoke_robot'
FROM fleets fleet
WHERE fleet.public_id = 'fleet_map_activation_smoke';
INSERT INTO vda5050_outbox (
  deduplication_key,
  order_id,
  vehicle_id,
  vda_order_id,
  vda_order_update_id,
  topic,
  payload,
  status
)
SELECT
  'map-activation-smoke-pending-outbox',
  orders.id,
  vehicle.id,
  'vda_map_activation_smoke',
  1,
  'vda5050/v3/MHS/map-activation-smoke/order',
  '{{}}'::jsonb,
  'PENDING'
FROM transport_orders orders
CROSS JOIN vehicles vehicle
WHERE orders.public_id = {sql_literal(blocker_order_public_id)}
  AND vehicle.public_id = 'vehicle_map_activation_smoke';
"""
            )
            outbox_blocked, _ = run_compiler(
                [
                    "activate",
                    str(second_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                ],
                environment,
                "activation blocked by a pending outbox row",
                expect_success=False,
            )
            require(
                "pending VDA5050 outbox" in outbox_blocked.stdout,
                "pending outbox activation failed for an unexpected reason",
            )

            psql(
                "UPDATE vda5050_outbox SET status = 'FAILED' WHERE "
                "deduplication_key = 'map-activation-smoke-pending-outbox';"
            )
            failed_outbox_blocked, _ = run_compiler(
                [
                    "activate",
                    str(second_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                ],
                environment,
                "activation blocked by a failed outbox row",
                expect_success=False,
            )
            require(
                "pending VDA5050 outbox" in failed_outbox_blocked.stdout,
                "failed outbox activation failed for an unexpected reason",
            )

            psql(
                "UPDATE vda5050_outbox SET status = 'PUBLISHED', "
                "published_at = now() WHERE deduplication_key = "
                "'map-activation-smoke-pending-outbox';"
            )
            close_maintenance_window(
                blocker_window_id, "map-smoke-blocker-close"
            )
            psql(
                f"""
INSERT INTO simulations (
  map_version_id,
  scenario_name,
  vehicle_count,
  status,
  started_at
)
SELECT
  map.id,
  'map activation blocker smoke',
  1,
  'STARTING',
  now()
FROM map_versions map
JOIN sites site ON site.id = map.site_id
WHERE site.code = {sql_literal(site_code)}
  AND map.version = {sql_literal(second_version)};
"""
            )
            simulation_window_id = open_maintenance_window(
                site_code, "map-smoke-simulation-open"
            )
            simulation_blocked, _ = run_compiler(
                [
                    "activate",
                    str(second_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                ],
                environment,
                "activation blocked by a running simulation",
                expect_success=False,
            )
            require(
                "running simulation" in simulation_blocked.stdout,
                "starting simulation activation failed for an unexpected reason",
            )
            psql(
                "UPDATE simulations SET status = 'RUNNING' "
                "WHERE scenario_name = 'map activation blocker smoke';"
            )
            running_simulation_blocked, _ = run_compiler(
                [
                    "activate",
                    str(second_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                ],
                environment,
                "activation blocked by a running simulation",
                expect_success=False,
            )
            require(
                "running simulation" in running_simulation_blocked.stdout,
                "running simulation activation failed for an unexpected reason",
            )
            require(
                psql_scalar(
                    "SELECT concat_ws(',', runtime.generation, "
                    "(SELECT count(*) FROM map_activation_events event "
                    " WHERE event.site_id = runtime.site_id)) "
                    "FROM site_map_runtime runtime "
                    "JOIN sites site ON site.id = runtime.site_id "
                    f"WHERE site.code = {sql_literal(site_code)};"
                )
                == "1,1",
                "failed activation changed runtime state or its ledger",
            )
            psql(
                "UPDATE simulations SET status = 'STOPPED', "
                "completed_at = now() "
                "WHERE scenario_name = 'map activation blocker smoke';"
            )

            _, second_activation = run_compiler(
                [
                    "activate",
                    str(second_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                    "--reason",
                    "activate second published map",
                ],
                environment,
                "second runtime map activation",
            )
            assert second_activation is not None
            require(
                second_activation.get("idempotentReplay") is False
                and second_activation.get("operation") == "ACTIVATE"
                and second_activation.get("runtime", {}).get("generation") == 2
                and second_activation.get("runtime", {}).get("active", {}).get(
                    "mapVersion"
                )
                == second_version
                and second_activation.get("runtime", {}).get("previous", {}).get(
                    "mapVersion"
                )
                == first_version,
                "second activation did not advance the runtime generation",
            )

            _, rollback = run_compiler(
                [
                    "rollback",
                    str(first_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke",
                    "--reason",
                    "explicit rollback smoke",
                ],
                environment,
                "explicit runtime map rollback",
            )
            assert rollback is not None
            require(
                rollback.get("idempotentReplay") is False
                and rollback.get("operation") == "ROLLBACK"
                and rollback.get("runtime", {}).get("generation") == 3
                and rollback.get("runtime", {}).get("active", {}).get(
                    "mapVersion"
                )
                == first_version
                and rollback.get("runtime", {}).get("previous", {}).get(
                    "mapVersion"
                )
                == second_version,
                "explicit rollback did not restore the previous map",
            )
            rollback_event_id = str(rollback.get("activationEventId") or "")
            require(rollback_event_id != "",
                    "explicit rollback returned no ledger event id")
            _, rollback_replay = run_compiler(
                [
                    "rollback",
                    str(first_artifacts / "manifest.json"),
                    "--actor",
                    "map-postgres-smoke-replay",
                ],
                environment,
                "explicit runtime map rollback replay",
            )
            assert rollback_replay is not None
            require(
                rollback_replay.get("idempotentReplay") is True
                and rollback_replay.get("activationEventId")
                == rollback_event_id,
                "rollback replay changed the runtime or ledger identity",
            )
            _, rollback_resolved = run_compiler(
                ["resolve-active", "--site", site_code],
                environment,
                "resolve rolled-back runtime map",
            )
            assert rollback_resolved is not None
            require(
                rollback_resolved.get("runtime", {}).get("generation") == 3
                and rollback_resolved.get("runtime", {}).get("active", {}).get(
                    "mapVersion"
                )
                == first_version,
                "resolve-active did not return the rolled-back generation",
            )
            require(
                psql_scalar(
                    "SELECT string_agg(event.operation || ':' || "
                    "event.generation::text, ',' ORDER BY event.generation) "
                    "FROM map_activation_events event "
                    "JOIN sites site ON site.id = event.site_id "
                    f"WHERE site.code = {sql_literal(site_code)};"
                )
                == "ACTIVATE:1,ACTIVATE:2,ROLLBACK:3",
                "activation ledger is incomplete or out of order",
            )
            close_maintenance_window(
                simulation_window_id, "map-smoke-simulation-close"
            )
            require(map_status(site_code, first_version) == "PUBLISHED",
                    "rollback target was not restored to PUBLISHED")
            require(map_status(site_code, second_version) == "ARCHIVED",
                    "rollback did not archive the replaced map")

            map_service_read_model = assert_map_service_read_model(
                environment,
                site_code,
                first_map_id,
                first_version,
                3,
                "PUBLISHED",
            )

            totals_before_failure = table_totals()
            psql(
                """
CREATE FUNCTION map_smoke_reject_location() RETURNS trigger
LANGUAGE plpgsql AS $$
BEGIN
  IF NEW.code = 'DROP-01' THEN
    RAISE EXCEPTION 'injected map smoke location failure';
  END IF;
  RETURN NEW;
END;
$$;
CREATE TRIGGER map_smoke_reject_location_trigger
BEFORE INSERT ON locations
FOR EACH ROW EXECUTE FUNCTION map_smoke_reject_location();
"""
            )
            rollback_payload = json.loads(json.dumps(source_payload))
            rollback_site = "SITE_ATOMIC_ROLLBACK"
            rollback_payload["site"] = {
                "code": rollback_site,
                "name": "Atomic Rollback Site",
                "timezone": "Asia/Shanghai",
            }
            rollback_payload["mapVersion"] = {
                "version": "9.9.9",
                "name": "Atomic rollback fixture",
            }
            rollback_path = temporary / "rollback-map.json"
            rollback_artifacts = temporary / "rollback-artifacts"
            write_json(rollback_path, rollback_payload)
            rollback_process, _ = run_compiler(
                [
                    "import",
                    str(rollback_path),
                    "--output-dir",
                    str(rollback_artifacts),
                ],
                environment,
                "injected transactional rollback",
                expect_success=False,
            )
            require("injected map smoke location failure" in rollback_process.stdout,
                    "injected import failed for an unexpected reason")
            require(
                psql_scalar(
                    "SELECT count(*) FROM sites "
                    f"WHERE code = {sql_literal(rollback_site)};"
                )
                == "0",
                "failed import left its new site behind",
            )
            require(table_totals() == totals_before_failure,
                    "failed import left partial database rows behind")
            require(not rollback_artifacts.exists(),
                    "failed transactional import wrote artifacts")

            summary = {
                "success": True,
                "siteCode": site_code,
                "firstVersion": {
                    "version": first_version,
                    "status": "PUBLISHED",
                    "mapVersionId": first_map_id,
                    "counts": first_counts,
                },
                "secondVersion": {
                    "version": second_version,
                    "status": "ARCHIVED",
                    "mapVersionId": second_import.get("mapVersionId"),
                    "counts": second_counts,
                },
                "exactReplay": True,
                "reorderedReplay": True,
                "publishReplay": True,
                "archivedReplay": True,
                "sourceConflictFenced": True,
                "transactionRollbackVerified": True,
                "mapServiceReadModel": {
                    "archivedCatalogActive": archived_active_read_model,
                    "rolledBackActive": map_service_read_model,
                },
                "runtimeActivation": {
                    "blockers": [
                        "NON_TERMINAL_ORDER",
                        "PENDING_OUTBOX",
                        "FAILED_OUTBOX",
                        "STARTING_SIMULATION",
                        "RUNNING_SIMULATION",
                    ],
                    "finalGeneration": 3,
                    "idempotentActivate": True,
                    "idempotentRollback": True,
                    "maintenanceWindowRequired": True,
                    "ledger": ["ACTIVATE:1", "ACTIVATE:2", "ROLLBACK:3"],
                    "resolvedVersion": first_version,
                },
            }
        finally:
            if temporary_database_created:
                try:
                    run(compose("up", "-d", "postgres"), timeout=120)
                    wait_for_tcp(
                        "127.0.0.1", int(os.environ["POSTGRES_PORT"]), 60
                    )
                    wait_for_admin_postgres()
                    psql(
                        f'DROP DATABASE IF EXISTS "{TARGET_DATABASE}" WITH (FORCE);',
                        database=admin_database(),
                    )
                except (
                    subprocess.CalledProcessError,
                    subprocess.TimeoutExpired,
                    RuntimeError,
                ) as error:
                    output = getattr(error, "stdout", "") or ""
                    if output:
                        print(output, end="", file=sys.stderr)
                    cleanup_errors.append("failed to drop temporary map database")
            if started_here:
                try:
                    run(compose("stop", "postgres"), timeout=120)
                except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                    output = getattr(error, "stdout", "") or ""
                    if output:
                        print(output, end="", file=sys.stderr)
                    cleanup_errors.append("failed to stop smoke-owned postgres")

    if cleanup_errors:
        raise RuntimeError("; ".join(cleanup_errors))
    require(summary is not None, "map PostgreSQL smoke produced no result")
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
