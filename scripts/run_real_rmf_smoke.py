from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

from run_kernel_service_smoke import (
    assert_status,
    pick_free_port,
    request_json,
    wait_for_health,
    wait_for_tcp,
)
from run_simulation_docker_smoke import (
    available_host_port,
    docker_compose,
    ros2_exec,
    run,
    wait_until_ready,
)


ROOT = Path(__file__).resolve().parents[1]
MAP_COMPILER = ROOT / "build/cpp/amr_map_compiler"
RUNTIME_MAP_SOURCE = ROOT / "examples/maps/mvp-simple-map.json"
RUNTIME_MAP_MANIFEST = ROOT / "examples/maps/compiled/mvp-simple/manifest.json"
MIGRATIONS = (
    "/migrations/001-vda5050-transactional-outbox.sql",
    "/migrations/002-durable-control-commands.sql",
    "/migrations/003-map-compiler.sql",
    "/migrations/004-map-runtime-activation.sql",
    "/migrations/006-map-maintenance-window.sql",
    "/migrations/007-map-activation-command.sql",
    "/migrations/008-map-runtime-verification.sql",
    "/migrations/009-durable-pause-resume.sql",
    "/migrations/010-active-order-vehicle-control.sql",
    "/migrations/011-map-runtime-verification-freshness.sql",
)
TARGET_DATABASE = os.environ.get("POSTGRES_DB", "amr_scheduler")
MQTT_ORDER_TOPIC = "vda5050/v3/demo/sim-001/order"
MQTT_INSTANT_ACTION_TOPIC = "vda5050/v3/demo/sim-001/instantActions"
MQTT_STATE_TOPIC = "vda5050/v3/demo/sim-001/state"
ROS_ORDER_TOPIC = "/vda5050/v3/demo/sim_001/order"
ROS_INSTANT_ACTION_TOPIC = "/vda5050/v3/demo/sim_001/instantActions"
ROS_RAW_STATE_TOPIC = "/vda5050/v3/demo/sim_001/state_raw"
ROS_CANONICAL_STATE_TOPIC = "/vda5050/v3/demo/sim_001/state"
EXPECTED_NODE_MAP_IDS = {
    "N-PARK-01": "SITE_DEMO/0.1.0/F1",
    "N-PICK-01": "SITE_DEMO/0.1.0/F1",
    "N-LIFT-F1": "SITE_DEMO/0.1.0/F1",
    "N-LIFT-F2": "SITE_DEMO/0.1.0/F2",
    "N-DROP-01": "SITE_DEMO/0.1.0/F2",
    "N-CHARGE-01": "SITE_DEMO/0.1.0/F1",
}


def compose(*arguments: str) -> list[str]:
    return docker_compose("--profile", "emqx", *arguments)


def compose_published_port(service: str, container_port: int) -> int:
    output = run(compose("port", service, str(container_port)), timeout=30).stdout
    first_binding = next((line.strip() for line in output.splitlines() if line.strip()), "")
    if not first_binding:
        raise RuntimeError(
            f"running compose service {service} has no published port {container_port}"
        )
    try:
        return int(first_binding.rsplit(":", 1)[-1])
    except ValueError as error:
        raise RuntimeError(
            f"cannot parse published port for {service}: {first_binding}"
        ) from error


def configure_compose_port(
    running_before: set[str],
    env_name: str,
    preferred: int,
    service: str,
    container_port: int,
) -> None:
    if service not in running_before:
        os.environ.setdefault(env_name, str(available_host_port(preferred)))
        return
    published = compose_published_port(service, container_port)
    configured = os.environ.get(env_name)
    if configured is not None and int(configured) != published:
        raise RuntimeError(
            f"{service} is already running on port {published}, but "
            f"{env_name}={configured} would recreate it"
        )
    os.environ[env_name] = str(published)


def psql_arguments(*arguments: str) -> list[str]:
    return compose(
        "exec",
        "-T",
        "postgres",
        "psql",
        "-U",
        os.environ.get("POSTGRES_USER", "amr"),
        "-d",
        TARGET_DATABASE,
        *arguments,
    )


def admin_psql_arguments(*arguments: str) -> list[str]:
    return compose(
        "exec",
        "-T",
        "postgres",
        "psql",
        "-U",
        os.environ.get("POSTGRES_USER", "amr"),
        "-d",
        os.environ.get("POSTGRES_DB", "amr_scheduler"),
        *arguments,
    )


def sql_literal(value: str) -> str:
    return "'" + value.replace("'", "''") + "'"


def run_quiet(
    command: list[str], *, timeout: int = 120
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        command,
        cwd=ROOT,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
        check=True,
    )


def psql_scalar(query: str) -> str:
    completed = run_quiet(psql_arguments("-Atqc", query), timeout=30)
    return completed.stdout.strip()


def wait_for_postgres_database(timeout_seconds: int = 60) -> None:
    deadline = time.monotonic() + timeout_seconds
    last_error = ""
    while time.monotonic() < deadline:
        try:
            if psql_scalar("SELECT 1;") == "1":
                return
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
            last_error = getattr(error, "stdout", "") or str(error)
        time.sleep(0.5)
    raise RuntimeError(
        f"temporary PostgreSQL database did not recover; last error: {last_error}"
    )


def psql_json_rows(query: str) -> list[dict[str, Any]]:
    completed = run_quiet(psql_arguments("-Atqc", query), timeout=30)
    return [
        json.loads(line)
        for line in completed.stdout.splitlines()
        if line.strip()
    ]


def psql_json_value(query: str) -> dict[str, Any]:
    rows = psql_json_rows(query)
    if len(rows) != 1:
        raise RuntimeError(f"expected one PostgreSQL JSON row, got {len(rows)}")
    return rows[0]


def run_map_command(
    arguments: list[str], environment: dict[str, str], step: str
) -> dict[str, Any]:
    completed = subprocess.run(
        [str(MAP_COMPILER), *arguments],
        cwd=ROOT,
        env=environment,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=90,
        check=False,
    )
    if completed.stdout:
        print(completed.stdout, end="", flush=True)
    if completed.returncode != 0:
        raise RuntimeError(
            f"{step} failed with exit {completed.returncode}:\n"
            + completed.stdout
        )
    result = parse_last_json_object(completed.stdout, step)
    if result.get("success") is not True:
        raise RuntimeError(f"{step} did not report success")
    return result


def open_runtime_map_maintenance_window(site_code: str) -> str:
    site = sql_literal(site_code)
    window_id = psql_scalar(
        "INSERT INTO map_maintenance_windows ("
        "site_id, opened_by, open_reason, change_reference, "
        "open_idempotency_key, open_request_sha256) "
        "SELECT id, 'real-rmf-smoke', "
        "'activate canonical bundle before starting runtime', "
        "'real-rmf-smoke-map-activation', "
        "'real-rmf-smoke-open', repeat('a', 64) "
        f"FROM sites WHERE code = {site} "
        "RETURNING id::text;"
    )
    if not window_id:
        raise RuntimeError("failed to create real RMF maintenance window")
    state = psql_scalar(
        "SELECT concat_ws('|', status, opened_by, count(*) OVER ()) "
        "FROM map_maintenance_windows "
        f"WHERE site_id = (SELECT id FROM sites WHERE code = {site}) "
        "AND status = 'OPEN';"
    )
    if state != "OPEN|real-rmf-smoke|1":
        raise RuntimeError(
            "real RMF maintenance window did not establish one OPEN Site gate"
        )
    return window_id


def close_runtime_map_maintenance_window(
    site_code: str, window_id: str
) -> None:
    site = sql_literal(site_code)
    window = sql_literal(window_id)
    closed = psql_scalar(
        "UPDATE map_maintenance_windows SET "
        "status = 'CLOSED', closed_by = 'real-rmf-smoke', "
        "close_reason = 'canonical runtime identity verified', "
        "verification_reference = 'real-rmf-smoke-activation-verified', "
        "closed_at = now(), close_idempotency_key = 'real-rmf-smoke-close', "
        "close_request_sha256 = repeat('b', 64), updated_at = now() "
        f"WHERE id = {window}::uuid "
        f"AND site_id = (SELECT id FROM sites WHERE code = {site}) "
        "AND status = 'OPEN' "
        "RETURNING concat_ws('|', id::text, status, closed_by);"
    )
    if closed != f"{window_id}|CLOSED|real-rmf-smoke":
        raise RuntimeError("failed to close the exact real RMF maintenance window")
    if psql_scalar(
        "SELECT count(*)::text FROM map_maintenance_windows "
        f"WHERE site_id = (SELECT id FROM sites WHERE code = {site}) "
        "AND status = 'OPEN';"
    ) != "0":
        raise RuntimeError("real RMF maintenance Site gate remained OPEN")


def prepare_runtime_map(
    postgres_port: int, runtime_map_directory: Path
) -> dict[str, Any]:
    environment = os.environ.copy()
    environment.update(
        {
            "POSTGRES_HOST": "127.0.0.1",
            "POSTGRES_PORT": str(postgres_port),
            "POSTGRES_DB": TARGET_DATABASE,
            "POSTGRES_USER": os.environ.get("POSTGRES_USER", "amr"),
            "POSTGRES_PASSWORD": os.environ.get(
                "POSTGRES_PASSWORD", "amr_password"
            ),
        }
    )
    imported = run_map_command(
        [
            "import",
            str(RUNTIME_MAP_SOURCE),
            "--output-dir",
            str(runtime_map_directory),
            "--created-by",
            "real-rmf-smoke",
            "--rmf-building-name",
            "mhs_demo",
            "--rmf-level-name",
            "mvp_simple",
            "--gazebo-world-name",
            "mvp_simple",
        ],
        environment,
        "import real RMF runtime map",
    )
    site_code = str(imported.get("siteCode") or "")
    map_version = str(imported.get("mapVersion") or "")
    if site_code != "SITE_DEMO" or map_version != "0.1.0":
        raise RuntimeError("real RMF runtime import returned the wrong identity")
    runtime_manifest = runtime_map_directory / "manifest.json"
    if runtime_manifest.read_bytes() != RUNTIME_MAP_MANIFEST.read_bytes():
        raise RuntimeError(
            "real RMF temporary runtime manifest differs from the checked-in "
            "deterministic bundle"
        )
    run_map_command(
        ["publish", "--site", site_code, "--version", map_version],
        environment,
        "publish real RMF runtime map",
    )
    maintenance_window_id = open_runtime_map_maintenance_window(site_code)
    activated = run_map_command(
        [
            "activate",
            str(runtime_manifest),
            "--actor",
            "real-rmf-smoke",
            "--reason",
            "activate canonical bundle before starting runtime",
        ],
        environment,
        "activate real RMF runtime map",
    )
    runtime = activated.get("runtime", {})
    active = runtime.get("active", {})
    if (
        runtime.get("generation") != 1
        or active.get("siteCode") != site_code
        or active.get("mapVersion") != map_version
    ):
        raise RuntimeError("real RMF runtime activation returned the wrong state")
    replayed = run_map_command(
        [
            "activate",
            str(runtime_manifest),
            "--actor",
            "real-rmf-smoke",
            "--reason",
            "replay canonical bundle before starting runtime",
        ],
        environment,
        "replay real RMF runtime map activation",
    )
    if (
        replayed.get("idempotentReplay") is not True
        or replayed.get("activationEventId") != activated.get("activationEventId")
        or replayed.get("runtime") != runtime
    ):
        raise RuntimeError("real RMF runtime activation replay changed identity")
    close_runtime_map_maintenance_window(site_code, maintenance_window_id)
    resolved = run_map_command(
        ["resolve-active", "--site", site_code],
        environment,
        "resolve real RMF runtime map",
    )
    if resolved.get("runtime") != runtime:
        raise RuntimeError("resolve-active differs from the activated runtime map")
    return {
        "activationGeneration": int(runtime["generation"]),
        "compilerVersion": str(active.get("compilerVersion") or ""),
        "manifestSha256": str(active.get("manifestSha256") or ""),
        "mapVersion": map_version,
        "siteCode": site_code,
        "sourceSha256": str(active.get("sourceSha256") or ""),
    }


def wait_for_emqx(timeout_seconds: int = 60) -> None:
    wait_until_ready(
        "EMQX",
        compose("exec", "-T", "emqx", "/opt/emqx/bin/emqx", "ctl", "status"),
        timeout_seconds=timeout_seconds,
        interval_seconds=1.0,
    )


def apply_schema_seed_and_migration() -> None:
    for source in (
        "/docker-entrypoint-initdb.d/001-schema.sql",
        "/docker-entrypoint-initdb.d/002-seed-demo.sql",
        *MIGRATIONS,
    ):
        completed = run(
            psql_arguments("-v", "ON_ERROR_STOP=1", "-f", source), timeout=90
        )
        if completed.stdout:
            print(completed.stdout, end="", flush=True)
    # Docker init scripts and the explicit upgrade path must stay repeatable.
    for migration in MIGRATIONS:
        completed = run(
            psql_arguments("-v", "ON_ERROR_STOP=1", "-f", migration),
            timeout=60,
        )
        if completed.stdout:
            print(completed.stdout, end="", flush=True)
    if psql_scalar("SELECT to_regclass('vda5050_outbox')::text;") != (
        "vda5050_outbox"
    ):
        raise RuntimeError("transactional outbox migration was not applied")
    if psql_scalar("SELECT to_regclass('control_commands')::text;") != (
        "control_commands"
    ):
        raise RuntimeError("durable control migration was not applied")


def install_order_status_audit() -> None:
    # This smoke-only trigger records every persisted order transition. It lets
    # the test prove that a non-final RMF fragment did not complete the order,
    # without relying on a narrow HTTP polling race between RMF commands.
    statement = r"""
CREATE TABLE smoke_order_status_audit (
  sequence bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  order_id uuid NOT NULL,
  status text NOT NULL,
  current_step text NOT NULL,
  current_node_id text NOT NULL,
  recorded_at timestamptz NOT NULL DEFAULT clock_timestamp()
);

CREATE FUNCTION smoke_record_order_status() RETURNS trigger AS $$
BEGIN
  INSERT INTO smoke_order_status_audit (
    order_id, status, current_step, current_node_id
  ) VALUES (
    NEW.id,
    NEW.status::text,
    COALESCE(NEW.current_step, ''),
    COALESCE(NEW.current_node_id, '')
  );
  RETURN NEW;
END;
$$ LANGUAGE plpgsql;

CREATE TRIGGER smoke_transport_order_status_audit
AFTER INSERT OR UPDATE OF status, current_step, current_node_id
ON transport_orders
FOR EACH ROW EXECUTE FUNCTION smoke_record_order_status();
"""
    run(psql_arguments("-v", "ON_ERROR_STOP=1", "-c", statement), timeout=30)


def install_state_transaction_fault() -> None:
    # PostgreSQL sequences are not rolled back. The first terminal state fails
    # on a late task-step insert, after the order/dispatch/vehicle writes have
    # already run; the adapter must retry the same payload and the Kernel must
    # commit the whole aggregate only on that retry.
    statement = r"""
CREATE SEQUENCE smoke_state_apply_fault_sequence;

CREATE FUNCTION smoke_fail_first_succeeded_task_step() RETURNS trigger AS $$
BEGIN
  IF NEW.status = 'SUCCEEDED'
     AND nextval('smoke_state_apply_fault_sequence') = 1 THEN
    RAISE EXCEPTION 'smoke injected late VDA state transaction failure';
  END IF;
  RETURN NEW;
END;
$$ LANGUAGE plpgsql;

CREATE TRIGGER smoke_task_step_state_fault
BEFORE INSERT ON task_steps
FOR EACH ROW EXECUTE FUNCTION smoke_fail_first_succeeded_task_step();
"""
    run(psql_arguments("-v", "ON_ERROR_STOP=1", "-c", statement), timeout=30)


def start_kernel_service(
    executable: Path, service_env: dict[str, str], base_url: str
) -> subprocess.Popen[str]:
    # Inherit the smoke runner's streams so SQL/HTTP failures remain visible.
    # Leaving a long-running service attached to unread PIPEs can also block it
    # once an error loop fills the OS pipe buffer.
    process = subprocess.Popen(
        [str(executable)],
        cwd=ROOT,
        env=service_env,
        text=True,
    )
    try:
        wait_for_health(process, base_url, 20)
    except BaseException:
        stop_kernel_service(process)
        raise
    return process


def stop_kernel_service(process: subprocess.Popen[str] | None) -> None:
    if process is None or process.poll() is not None:
        return
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=5)


def stop_and_collect(process: subprocess.Popen[str] | None) -> str:
    if process is None:
        return ""
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=5)
    stdout, stderr = process.communicate(timeout=5)
    return (stdout or "") + (stderr or "")


def assert_process_running(process: subprocess.Popen[str], name: str) -> None:
    if process.poll() is None:
        return
    output = stop_and_collect(process)
    raise RuntimeError(f"{name} exited unexpectedly\n{output}")


def create_transport_order(base_url: str, suffix: str) -> str:
    status, created = request_json(
        base_url,
        "POST",
        "/api/v1/transport-orders",
        {
            "externalOrderId": "WMS-REAL-RMF-" + suffix,
            "sourceSystem": "WMS",
            "siteCode": "SITE_DEMO",
            "pickupLocationCode": "PICK-01",
            "dropoffLocationCode": "DROP-01",
            "priority": 90,
        },
        timeout=5.0,
    )
    assert_status(status, 202, created, "create real RMF order")
    return str(created["data"]["orderId"])


def prepare_demo_vehicle(base_url: str) -> None:
    status, released = request_json(
        base_url,
        "POST",
        "/api/v1/vehicles/sim_amr_001/release",
        {},
        timeout=5.0,
    )
    assert_status(status, 202, released, "release demo vehicle for RMF smoke")
    vehicle = released["data"]
    if (
        vehicle.get("status") != "IDLE"
        or vehicle.get("connectionStatus") != "ONLINE"
        or vehicle.get("currentOrderId") not in {None, ""}
    ):
        raise RuntimeError("demo vehicle is not available for real RMF smoke")


def verify_order(
    base_url: str, order_id: str, expected_status: str
) -> dict[str, Any]:
    status, fetched = request_json(
        base_url,
        "GET",
        f"/api/v1/transport-orders/{order_id}",
        timeout=5.0,
    )
    assert_status(status, 200, fetched, "fetch persisted RMF order")
    order = fetched["data"]
    if order.get("status") != expected_status:
        raise RuntimeError(
            f"persisted order status is {order.get('status')!r}, "
            f"expected {expected_status!r}"
        )
    return order


def wait_for_order_status(
    base_url: str,
    order_id: str,
    expected_status: str,
    timeout_seconds: int = 30,
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout_seconds
    last_order: dict[str, Any] = {}
    while time.monotonic() < deadline:
        status, fetched = request_json(
            base_url,
            "GET",
            f"/api/v1/transport-orders/{order_id}",
            timeout=5.0,
        )
        if status == 200:
            last_order = fetched.get("data", {})
            if last_order.get("status") == expected_status:
                return last_order
        time.sleep(0.1)
    raise RuntimeError(
        f"order {order_id} did not reach {expected_status}; last={last_order!r}"
    )


def wait_for_order_progress(
    base_url: str,
    order_id: str,
    minimum_node_sequence_id: int,
    watched_process: subprocess.Popen[str],
    timeout_seconds: int = 20,
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout_seconds
    last_order: dict[str, Any] = {}
    while time.monotonic() < deadline:
        if watched_process.poll() is not None:
            output = stop_and_collect(watched_process)
            raise RuntimeError(
                "real RMF task exited before cancel-after-progress fence\n" +
                output
            )
        status, fetched = request_json(
            base_url,
            "GET",
            f"/api/v1/transport-orders/{order_id}",
            timeout=5.0,
        )
        if status == 200:
            last_order = fetched.get("data", {})
            progress = last_order.get("progress", {})
            sequence = progress.get("currentNodeSequenceId")
            if (
                last_order.get("status") == "ASSIGNED"
                and isinstance(sequence, int)
                and sequence >= minimum_node_sequence_id
            ):
                return last_order
        time.sleep(0.1)
    raise RuntimeError(
        f"order {order_id} did not reach node sequence "
        f"{minimum_node_sequence_id} before cancellation; last={last_order!r}"
    )


def verify_dispatch(base_url: str, order_id: str) -> dict[str, Any]:
    status, fetched = request_json(
        base_url,
        "GET",
        f"/internal/v1/rmf/transport-orders/{order_id}/dispatch",
        timeout=5.0,
    )
    assert_status(status, 200, fetched, "fetch persisted RMF dispatch")
    if fetched["data"].get("phase") != "APPLIED":
        raise RuntimeError("persisted RMF dispatch is not APPLIED")
    return fetched["data"]


def topic_count(output: str, label: str) -> int:
    match = re.search(rf"^{re.escape(label)}:\s*(\d+)\s*$", output, re.MULTILINE)
    if not match:
        raise RuntimeError(f"ROS topic info omitted {label}:\n{output}")
    return int(match.group(1))


def verify_ros_publisher_ownership() -> None:
    setup = (
        "source /opt/ros/${ROS_DISTRO}/setup.bash && "
        "source /workspace/simulation/ros2_ws/install/setup.bash && "
    )
    order_info = run(
        ros2_exec(setup + f"ros2 topic info {ROS_ORDER_TOPIC} -v"), timeout=30
    ).stdout
    if topic_count(order_info, "Publisher count") != 1:
        raise RuntimeError("canonical ROS order topic has multiple publishers")
    if "vda5050_mqtt_bridge" not in order_info:
        raise RuntimeError("MQTT bridge is not the canonical ROS order publisher")
    if "rmf" in "\n".join(
        line.lower() for line in order_info.splitlines() if "node name" in line.lower()
    ):
        raise RuntimeError("RMF adapter still publishes canonical ROS orders")

    instant_action_info = run(
        ros2_exec(
            setup + f"ros2 topic info {ROS_INSTANT_ACTION_TOPIC} -v"
        ),
        timeout=30,
    ).stdout
    if topic_count(instant_action_info, "Publisher count") != 1:
        raise RuntimeError(
            "canonical ROS instantActions topic must have one bridge publisher"
        )
    if "vda5050_mqtt_bridge" not in instant_action_info:
        raise RuntimeError(
            "MQTT bridge is not the canonical ROS instantActions publisher"
        )
    if topic_count(instant_action_info, "Subscription count") != 1:
        raise RuntimeError(
            "canonical ROS instantActions topic must feed one mock vehicle"
        )

    raw_state_info = run(
        ros2_exec(setup + f"ros2 topic info {ROS_RAW_STATE_TOPIC} -v"), timeout=30
    ).stdout
    if topic_count(raw_state_info, "Publisher count") != 1:
        raise RuntimeError("raw state topic must have exactly one mock publisher")
    if topic_count(raw_state_info, "Subscription count") != 1:
        raise RuntimeError("raw state topic must feed exactly one MQTT bridge")

    canonical_state_info = run(
        ros2_exec(setup + f"ros2 topic info {ROS_CANONICAL_STATE_TOPIC} -v"),
        timeout=30,
    ).stdout
    if topic_count(canonical_state_info, "Publisher count") != 1:
        raise RuntimeError("canonical state must be published only by the MQTT bridge")
    if topic_count(canonical_state_info, "Subscription count") < 1:
        raise RuntimeError("RMF adapter did not subscribe to canonical state")


def parse_last_json_object(output: str, process_name: str) -> dict[str, Any]:
    for line in reversed(output.splitlines()):
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            value = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(value, dict):
            return value
    raise RuntimeError(f"{process_name} returned no JSON result\n{output}")


def outbox_rows(order_id: str) -> list[dict[str, Any]]:
    order_literal = sql_literal(order_id)
    return psql_json_rows(
        "SELECT json_build_object("
        "'messageId', outbox.id::text, "
        "'enqueueSequence', outbox.enqueue_sequence, "
        "'messageType', outbox.message_type, "
        "'updateId', outbox.vda_order_update_id, "
        "'status', outbox.status, "
        "'attemptCount', outbox.attempt_count, "
        "'topic', outbox.topic, "
        "'payload', outbox.payload) "
        "FROM vda5050_outbox outbox "
        "JOIN transport_orders orders ON orders.id = outbox.order_id "
        f"WHERE orders.public_id = {order_literal} "
        "ORDER BY outbox.enqueue_sequence;"
    )


def navigation_intent_rows(order_id: str) -> list[dict[str, Any]]:
    order_literal = sql_literal(order_id)
    return psql_json_rows(
        "SELECT json_build_object("
        "'eventId', event.id::text, "
        "'intentId', event.payload -> 'intent' ->> 'intentId', "
        "'navigationSequence', "
        "(event.payload -> 'intent' ->> 'navigationSequence')::integer, "
        "'routeComplete', "
        "(event.payload -> 'intent' ->> 'routeComplete')::boolean, "
        "'updateId', (event.payload ->> 'vdaOrderUpdateId')::integer, "
        "'intent', event.payload -> 'intent') "
        "FROM order_events event "
        "JOIN transport_orders orders ON orders.id = event.order_id "
        f"WHERE orders.public_id = {order_literal} "
        "AND event.type = 'RMF_NAVIGATION_INTENT' "
        "ORDER BY (event.payload -> 'intent' ->> 'navigationSequence')::integer;"
    )


def cancel_control_record(order_id: str) -> dict[str, Any]:
    order_literal = sql_literal(order_id)
    return psql_json_value(
        "SELECT json_build_object("
        "'commandId', control.public_id, "
        "'actionId', control.action_id, "
        "'headerId', control.header_id, "
        "'vdaOrderId', control.vda_order_id, "
        "'vdaOrderUpdateId', control.vda_order_update_id, "
        "'status', control.status, "
        "'failureReason', COALESCE(control.failure_reason, '')) "
        "FROM control_commands control "
        "JOIN transport_orders orders ON orders.id = control.order_id "
        f"WHERE orders.public_id = {order_literal} "
        "AND control.command_type = 'CANCEL_ORDER';"
    )


def pause_control_records(order_id: str) -> list[dict[str, Any]]:
    order_literal = sql_literal(order_id)
    return psql_json_rows(
        "SELECT json_build_object("
        "'commandId', control.public_id, "
        "'commandType', control.command_type, "
        "'commandSequence', control.command_sequence, "
        "'actionId', control.action_id, "
        "'headerId', control.header_id, "
        "'vdaOrderId', control.vda_order_id, "
        "'vdaOrderUpdateId', control.vda_order_update_id, "
        "'idempotencyKey', control.idempotency_key, "
        "'reason', COALESCE(control.reason, ''), "
        "'restoreOrderStatus', "
        "COALESCE(control.restore_order_status::text, ''), "
        "'restoreCurrentStep', COALESCE(control.restore_current_step, ''), "
        "'restoreVehicleStatus', "
        "COALESCE(control.restore_vehicle_status::text, ''), "
        "'status', control.status, "
        "'failureReason', COALESCE(control.failure_reason, '')) "
        "FROM control_commands control "
        "JOIN transport_orders orders ON orders.id = control.order_id "
        f"WHERE orders.public_id = {order_literal} "
        "AND control.command_type IN ('START_PAUSE', 'STOP_PAUSE') "
        "ORDER BY control.command_sequence;"
    )


def wait_for_pause_control_status(
    order_id: str,
    action_id: str,
    expected_status: str,
    timeout_seconds: int = 30,
    watched_process: subprocess.Popen[str] | None = None,
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout_seconds
    last_records: list[dict[str, Any]] = []
    while time.monotonic() < deadline:
        if watched_process is not None and watched_process.poll() is not None:
            process_output = stop_and_collect(watched_process)
            raise RuntimeError(
                "real RMF task exited before pause control settled\n"
                + process_output
            )
        last_records = pause_control_records(order_id)
        matching = [
            record
            for record in last_records
            if record.get("actionId") == action_id
            and record.get("status") == expected_status
        ]
        if matching:
            return matching[-1]
        time.sleep(0.1)
    raise RuntimeError(
        f"pause action {action_id} did not reach {expected_status}; "
        f"last={last_records!r}"
    )


def wait_for_control_outbox(
    order_id: str,
    action_id: str,
    expected_status: str,
    timeout_seconds: int = 30,
    watched_process: subprocess.Popen[str] | None = None,
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout_seconds
    last_rows: list[dict[str, Any]] = []
    while time.monotonic() < deadline:
        if watched_process is not None and watched_process.poll() is not None:
            process_output = stop_and_collect(watched_process)
            raise RuntimeError(
                "real RMF task exited before control outbox publication\n"
                + process_output
            )
        last_rows = outbox_rows(order_id)
        for row in last_rows:
            actions = (row.get("payload") or {}).get("actions", [])
            if (
                row.get("messageType") == "INSTANT_ACTION"
                and row.get("status") == expected_status
                and len(actions) == 1
                and actions[0].get("actionId") == action_id
            ):
                return row
        time.sleep(0.1)
    raise RuntimeError(
        f"control action {action_id} did not reach outbox {expected_status}; "
        f"last={last_rows!r}"
    )


def request_durable_pause_change(
    base_url: str,
    order_id: str,
    action: str,
    idempotency_key: str,
    reason: str,
    *,
    expected_replay: bool,
    expected_command_id: str | None = None,
    expected_action_id: str | None = None,
    expected_message_id: str | None = None,
    vehicle_id: str | None = None,
) -> tuple[dict[str, Any], dict[str, Any]]:
    if action not in {"pause", "resume"}:
        raise ValueError(f"unsupported pause control action {action!r}")
    status, response = request_json(
        base_url,
        "POST",
        (
            f"/api/v1/vehicles/{vehicle_id}/{action}"
            if vehicle_id is not None
            else f"/api/v1/transport-orders/{order_id}/{action}"
        ),
        {"reason": reason},
        timeout=5.0,
        extra_headers={"Idempotency-Key": idempotency_key},
    )
    assert_status(
        status,
        200 if expected_replay else 202,
        response,
        f"request real RMF durable {action}",
    )
    data = response.get("data", {})
    order = data.get("order", {})
    command = data.get("command", {})
    publish = data.get("publish", {})
    expected = {
        "pause": ("PAUSE_REQUESTED", "START_PAUSE", "startPause", True),
        "resume": ("RESUME_REQUESTED", "STOP_PAUSE", "stopPause", False),
    }[action]
    if (
        (not expected_replay and order.get("status") != expected[0])
        or order.get("assignedVehicleId") != "sim_amr_001"
        or command.get("commandType") != expected[1]
        or command.get("requestScope")
        != ("VEHICLE" if vehicle_id is not None else "ORDER")
        or command.get("actionType") != expected[2]
        or command.get("targetPaused") is not expected[3]
        or command.get("vehicleId") != "sim_amr_001"
        or not command.get("commandId")
        or not command.get("actionId")
        or not isinstance(command.get("commandSequence"), int)
        or not isinstance(command.get("headerId"), int)
        or command.get("reason") != reason
        or publish.get("mode") != "postgres-outbox"
        or publish.get("topic") != MQTT_INSTANT_ACTION_TOPIC
        or not publish.get("messageId")
        or data.get("idempotentReplay") is not expected_replay
    ):
        raise RuntimeError(
            f"real RMF {action} returned an invalid durable receipt: "
            + json.dumps(data, ensure_ascii=False)
        )
    if (
        expected_command_id is not None
        and command.get("commandId") != expected_command_id
    ):
        raise RuntimeError(f"{action} replay changed the command identity")
    if (
        expected_action_id is not None
        and command.get("actionId") != expected_action_id
    ):
        raise RuntimeError(f"{action} replay changed the action identity")
    if (
        expected_message_id is not None
        and publish.get("messageId") != expected_message_id
    ):
        raise RuntimeError(f"{action} replay changed the outbox identity")
    return command, publish


def observe_paused_order_hold(
    base_url: str,
    order_id: str,
    task_id: str,
    plan_id: str,
    paused_order: dict[str, Any],
    watched_process: subprocess.Popen[str],
    observation_seconds: float = 4.0,
) -> int:
    expected_progress = paused_order.get("progress", {})
    expected_order_rows = [
        row for row in outbox_rows(order_id) if row.get("messageType") == "ORDER"
    ]
    expected_intents = navigation_intent_rows(order_id)
    deadline = time.monotonic() + observation_seconds
    samples = 0
    while time.monotonic() < deadline:
        assert_process_running(watched_process, "paused real RMF task")
        current = verify_order(base_url, order_id, "PAUSED")
        if current.get("progress", {}) != expected_progress:
            raise RuntimeError(
                "paused real RMF order advanced: "
                + json.dumps(
                    {
                        "before": expected_progress,
                        "after": current.get("progress", {}),
                    },
                    ensure_ascii=False,
                )
            )
        dispatch = verify_dispatch(base_url, order_id).get("dispatch", {})
        if (
            dispatch.get("rmfTaskId") != task_id
            or dispatch.get("rmfPlanId") != plan_id
        ):
            raise RuntimeError("pause changed the live RMF task or route identity")
        samples += 1
        time.sleep(0.4)

    current_order_rows = [
        row for row in outbox_rows(order_id) if row.get("messageType") == "ORDER"
    ]
    if current_order_rows != expected_order_rows:
        raise RuntimeError("paused RMF task released another VDA5050 ORDER")
    if navigation_intent_rows(order_id) != expected_intents:
        raise RuntimeError("paused RMF task advanced its navigation intent")
    return samples


def verify_resume_restore_audit(
    order_id: str, restore_status: str, restore_current_step: str
) -> None:
    order_literal = sql_literal(order_id)
    rows = psql_json_rows(
        "SELECT json_build_object("
        "'sequence', audit.sequence, "
        "'status', audit.status, "
        "'currentStep', audit.current_step, "
        "'currentNodeId', audit.current_node_id) "
        "FROM smoke_order_status_audit audit "
        "JOIN transport_orders orders ON orders.id = audit.order_id "
        f"WHERE orders.public_id = {order_literal} "
        "ORDER BY audit.sequence;"
    )
    resume_sequences = [
        int(row["sequence"])
        for row in rows
        if row.get("status") == "RESUME_REQUESTED"
    ]
    if not resume_sequences:
        raise RuntimeError("resume never persisted RESUME_REQUESTED")
    restored = [
        row
        for row in rows
        if int(row["sequence"]) > resume_sequences[-1]
        and row.get("status") == restore_status
        and row.get("currentStep") == restore_current_step
    ]
    if not restored:
        raise RuntimeError(
            "stopPause ACK did not restore the pre-pause order state: "
            + json.dumps(rows, ensure_ascii=False)
        )


def verify_pause_resume_wire_and_state(
    rows: list[dict[str, Any]],
    records: list[dict[str, Any]],
    instant_action_payloads: list[dict[str, Any]],
    state_payloads: list[dict[str, Any]],
    start_action_id: str,
    stop_action_id: str,
) -> None:
    control_rows = [
        row for row in rows if row.get("messageType") == "INSTANT_ACTION"
    ]
    if len(control_rows) != 2 or len(records) != 2:
        raise RuntimeError("real RMF pause cycle did not persist two controls")
    expected_types = ["startPause", "stopPause"]
    expected_action_ids = [start_action_id, stop_action_id]
    for index, (row, record) in enumerate(zip(control_rows, records)):
        payload = row.get("payload") or {}
        actions = payload.get("actions", [])
        if (
            row.get("status") != "PUBLISHED"
            or row.get("topic") != MQTT_INSTANT_ACTION_TOPIC
            or len(actions) != 1
            or actions[0].get("actionId") != expected_action_ids[index]
            or actions[0].get("actionType") != expected_types[index]
            or actions[0].get("blockingType") != "NONE"
            or "actionParameters" in actions[0]
            or record.get("actionId") != expected_action_ids[index]
            or record.get("status") != "FINISHED"
        ):
            raise RuntimeError(
                "real RMF pause/resume wire violates the durable contract: "
                + json.dumps(
                    {"row": row, "record": record}, ensure_ascii=False
                )
            )
    if (
        int(records[1]["commandSequence"])
        <= int(records[0]["commandSequence"])
        or int(records[1]["headerId"]) <= int(records[0]["headerId"])
    ):
        raise RuntimeError("pause/resume command sequence or header regressed")
    if instant_action_payloads != [row.get("payload") for row in control_rows]:
        raise RuntimeError(
            "pause/resume MQTT instantActions differ from PostgreSQL outbox"
        )

    def has_ack(
        payload: dict[str, Any], action_id: str, action_type: str, paused: bool
    ) -> bool:
        return payload.get("paused") is paused and any(
            action.get("actionId") == action_id
            and action.get("actionType") == action_type
            and action.get("actionStatus") == "FINISHED"
            for action in payload.get("instantActionStates", [])
        )

    if not any(
        has_ack(payload, start_action_id, "startPause", True)
        for payload in state_payloads
    ):
        raise RuntimeError("MQTT state omitted FINISHED startPause + paused=true")
    if not any(
        has_ack(payload, stop_action_id, "stopPause", False)
        for payload in state_payloads
    ):
        raise RuntimeError("MQTT state omitted FINISHED stopPause + paused=false")


def wait_for_published_outbox(order_id: str, timeout_seconds: int = 15) -> None:
    deadline = time.monotonic() + timeout_seconds
    while time.monotonic() < deadline:
        rows = outbox_rows(order_id)
        if len(rows) >= 2 and all(row.get("status") == "PUBLISHED" for row in rows):
            return
        time.sleep(0.2)
    raise RuntimeError("progressive RMF outbox rows did not all reach PUBLISHED")


def wait_for_first_outbox(
    order_id: str, timeout_seconds: int = 30
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout_seconds
    while time.monotonic() < deadline:
        rows = outbox_rows(order_id)
        if rows:
            return rows[0]
        time.sleep(0.05)
    raise RuntimeError("first progressive RMF outbox row was not created")


def wait_for_outbox_message(
    order_id: str,
    message_type: str,
    expected_status: str,
    timeout_seconds: int = 30,
    watched_process: subprocess.Popen[str] | None = None,
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout_seconds
    while time.monotonic() < deadline:
        if watched_process is not None and watched_process.poll() is not None:
            process_output = stop_and_collect(watched_process)
            raise RuntimeError(
                f"watched process exited before {message_type} reached "
                f"{expected_status}\n{process_output}"
            )
        matches = [
            row
            for row in outbox_rows(order_id)
            if row.get("messageType") == message_type
            and row.get("status") == expected_status
        ]
        if matches:
            return matches[-1]
        time.sleep(0.2)
    raise RuntimeError(
        f"{message_type} outbox row did not reach {expected_status}"
    )


def publish_permanently_invalid_state(
    mqtt_port: int, order_id: str, first_outbox: dict[str, Any]
) -> None:
    payload = json.dumps(
        {
            "headerId": 999999,
            "timestamp": "1970-01-01T00:00:01Z",
            "version": "3.0.0",
            "manufacturer": "demo",
            "serialNumber": "sim-001",
            "orderId": f"vda_{order_id}",
            "orderUpdateId": int(first_outbox["updateId"]),
            "lastNodeId": "N-UNKNOWN-SMOKE",
            "lastNodeSequenceId": 0,
            "nodeStates": [],
            "edgeStates": [],
            "actionStates": [],
            "batteryState": {"batteryCharge": 90, "charging": False},
            "errors": [],
        },
        separators=(",", ":"),
    )
    run(
        [
            "mosquitto_pub",
            "-h",
            "127.0.0.1",
            "-p",
            str(mqtt_port),
            "-q",
            "1",
            "-t",
            MQTT_STATE_TOPIC,
            "-m",
            payload,
        ],
        timeout=15,
    )


def verify_runtime_route_identity(
    route: dict[str, Any], runtime_identity: dict[str, Any]
) -> None:
    expected = {
        "siteCode": runtime_identity["siteCode"],
        "mapVersion": runtime_identity["mapVersion"],
        "sourceSha256": runtime_identity["sourceSha256"],
        "manifestSha256": runtime_identity["manifestSha256"],
        "activationGeneration": runtime_identity["activationGeneration"],
    }
    actual = {key: route.get(key) for key in expected}
    if actual != expected:
        raise RuntimeError(
            "RMF route lost its activated map identity: "
            + json.dumps(actual, ensure_ascii=False)
        )
    for waypoint in route.get("waypoints", []):
        node_id = waypoint.get("vdaNodeId")
        expected_map_id = EXPECTED_NODE_MAP_IDS.get(str(node_id))
        if expected_map_id is None or waypoint.get("mapId") != expected_map_id:
            raise RuntimeError(
                "RMF route waypoint has the wrong runtime mapId: "
                + json.dumps(waypoint, ensure_ascii=False)
            )


def verify_runtime_vda_map_ids(
    rows: list[dict[str, Any]], runtime_identity: dict[str, Any]
) -> None:
    order_rows = [row for row in rows if row.get("messageType") == "ORDER"]
    if not order_rows:
        raise RuntimeError("runtime map verification found no VDA5050 ORDER rows")
    for row in order_rows:
        nodes = (row.get("payload") or {}).get("nodes", [])
        if not nodes:
            raise RuntimeError("VDA5050 ORDER has no nodes to bind to the runtime map")
        for node in nodes:
            node_id = str(node.get("nodeId") or "")
            expected_map_id = EXPECTED_NODE_MAP_IDS.get(node_id)
            position = node.get("nodePosition") or {}
            if expected_map_id is None or position.get("mapId") != expected_map_id:
                raise RuntimeError(
                    "VDA5050 nodePosition has the wrong runtime mapId: "
                    + json.dumps(node, ensure_ascii=False)
                )
            prefix = (
                f"{runtime_identity['siteCode']}/"
                f"{runtime_identity['mapVersion']}/"
            )
            if not str(position.get("mapId", "")).startswith(prefix):
                raise RuntimeError("VDA5050 mapId lost the activated map identity")


def verify_progressive_outbox(
    order_id: str,
    task_id: str,
    mqtt_payloads: list[dict[str, Any]],
    runtime_identity: dict[str, Any],
) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    rows = outbox_rows(order_id)
    intents = navigation_intent_rows(order_id)
    if len(rows) < 2:
        raise RuntimeError("real RMF route did not create progressive outbox updates")
    if len(intents) != len(rows):
        raise RuntimeError("navigation intent and outbox row counts differ")

    expected_ids = list(range(1, len(rows) + 1))
    update_ids = [int(row["updateId"]) for row in rows]
    sequences = [int(row["enqueueSequence"]) for row in rows]
    if update_ids != expected_ids:
        raise RuntimeError(f"outbox update ids are not contiguous: {update_ids!r}")
    if sequences != sorted(sequences) or len(set(sequences)) != len(sequences):
        raise RuntimeError("outbox enqueue sequence is not strictly monotonic")
    if [int(intent["navigationSequence"]) for intent in intents] != expected_ids:
        raise RuntimeError("RMF navigation sequence is not contiguous")
    if [int(intent["updateId"]) for intent in intents] != expected_ids:
        raise RuntimeError("navigation receipts do not match outbox update ids")
    if any(bool(intent["routeComplete"]) for intent in intents[:-1]):
        raise RuntimeError("an intermediate RMF navigation intent was marked final")
    if not bool(intents[-1]["routeComplete"]):
        raise RuntimeError("final RMF navigation intent was not marked complete")
    if [str(intent["intentId"]) for intent in intents] != [
        f"{task_id}:{sequence}" for sequence in expected_ids
    ]:
        raise RuntimeError("durable RMF intent identities are not monotonic")

    for row in rows:
        if row.get("status") != "PUBLISHED" or int(row["attemptCount"]) != 1:
            raise RuntimeError("outbox row did not persist exactly one broker ACK")
        if row.get("topic") != MQTT_ORDER_TOPIC:
            raise RuntimeError("outbox row used an unexpected MQTT topic")
        payload = row.get("payload") or {}
        if payload.get("orderId") != f"vda_{order_id}":
            raise RuntimeError("outbox payload lost the business order identity")
        if int(payload.get("orderUpdateId", 0)) != int(row["updateId"]):
            raise RuntimeError("outbox payload update id differs from its row")
        if payload.get("manufacturer") != "demo" or payload.get(
            "serialNumber"
        ) != "sim-001":
            raise RuntimeError("outbox payload used an unexpected vehicle identity")

    database_payloads = [row["payload"] for row in rows]
    if mqtt_payloads != database_payloads:
        raise RuntimeError(
            "MQTT order payloads differ from immutable PostgreSQL outbox payloads"
        )
    verify_runtime_vda_map_ids(rows, runtime_identity)
    final_nodes = database_payloads[-1].get("nodes", [])
    if not final_nodes or final_nodes[-1].get("nodeId") != "N-DROP-01" or int(
        final_nodes[-1].get("sequenceId", -1)
    ) != 8:
        raise RuntimeError(
            "final progressive VDA5050 command did not end at DROP-01/8"
        )
    first_nodes = [node.get("nodeId") for node in database_payloads[0].get("nodes", [])]
    if "N-DROP-01" in first_nodes:
        raise RuntimeError("the first progressive VDA5050 command contains DROP-01")
    return rows, intents


def verify_first_segment_not_completed(order_id: str) -> None:
    order_literal = sql_literal(order_id)
    audit_rows = psql_json_rows(
        "SELECT json_build_object("
        "'sequence', audit.sequence, "
        "'status', audit.status, "
        "'currentStep', audit.current_step, "
        "'currentNodeId', audit.current_node_id) "
        "FROM smoke_order_status_audit audit "
        "JOIN transport_orders orders ON orders.id = audit.order_id "
        f"WHERE orders.public_id = {order_literal} "
        "ORDER BY audit.sequence;"
    )
    waiting = [
        row
        for row in audit_rows
        if row.get("currentNodeId") == "N-PICK-01"
        and row.get("status") == "ASSIGNED"
        and row.get("currentStep") == "WAITING_RMF_NAVIGATION"
    ]
    completed = [row for row in audit_rows if row.get("status") == "COMPLETED"]
    if not waiting:
        raise RuntimeError(
            "first RMF segment did not persist ASSIGNED/WAITING_RMF_NAVIGATION"
        )
    if not completed or int(waiting[0]["sequence"]) >= int(completed[0]["sequence"]):
        raise RuntimeError("the order completed before the first RMF segment boundary")


def verify_postgres_route(
    order_id: str,
    task_id: str,
    plan_id: str,
    vda_order_id: str,
    runtime_identity: dict[str, Any],
) -> None:
    order_literal = sql_literal(order_id)
    row = psql_json_value(
        "SELECT json_build_object("
        "'status', orders.status::text, "
        "'taskId', segment.rmf_task_id, "
        "'planId', segment.rmf_plan_id, "
        "'vdaOrderId', segment.vda_order_id, "
        "'routeComplete', segment.rmf_route_complete, "
        "'siteCode', site.code, "
        "'mapVersion', order_map.version, "
        "'sourceSha256', order_map.source_sha256::text, "
        "'manifestSha256', segment.map_manifest_sha256::text, "
        "'orderGeneration', orders.map_activation_generation, "
        "'segmentGeneration', segment.map_activation_generation, "
        "'sameMapVersion', orders.map_version_id = segment.map_version_id, "
        "'nodeCount', (SELECT count(*) FROM route_nodes node "
        "WHERE node.segment_id = segment.id), "
        "'edgeCount', (SELECT count(*) FROM route_edges edge "
        "WHERE edge.segment_id = segment.id), "
        "'stepStatuses', (SELECT json_agg(step.status::text ORDER BY step.sequence) "
        "FROM task_steps step WHERE step.order_id = orders.id)) "
        "FROM transport_orders orders "
        "JOIN route_segments segment ON segment.order_id = orders.id "
        "JOIN map_versions order_map ON order_map.id = orders.map_version_id "
        "JOIN sites site ON site.id = order_map.site_id "
        f"WHERE orders.public_id = {order_literal} "
        "ORDER BY segment.sequence DESC LIMIT 1;"
    )
    expected = {
        "status": "COMPLETED",
        "taskId": task_id,
        "planId": plan_id,
        "vdaOrderId": vda_order_id,
        "routeComplete": True,
        "siteCode": runtime_identity["siteCode"],
        "mapVersion": runtime_identity["mapVersion"],
        "sourceSha256": runtime_identity["sourceSha256"],
        "manifestSha256": runtime_identity["manifestSha256"],
        "orderGeneration": runtime_identity["activationGeneration"],
        "segmentGeneration": runtime_identity["activationGeneration"],
        "sameMapVersion": True,
        "nodeCount": 5,
        "edgeCount": 4,
        "stepStatuses": ["SUCCEEDED", "SUCCEEDED", "SUCCEEDED", "SUCCEEDED"],
    }
    if row != expected:
        raise RuntimeError("PostgreSQL RMF route mapping is incomplete: " + repr(row))


def database_identity_snapshot(order_id: str) -> dict[str, Any]:
    order_literal = sql_literal(order_id)
    return psql_json_value(
        "SELECT json_build_object("
        "'outboxIds', COALESCE((SELECT json_agg(outbox.id::text "
        "ORDER BY outbox.enqueue_sequence) FROM vda5050_outbox outbox "
        "WHERE outbox.order_id = orders.id), '[]'::json), "
        "'intentEventIds', COALESCE((SELECT json_agg(event.id::text "
        "ORDER BY event.created_at, event.id) FROM order_events event "
        "WHERE event.order_id = orders.id "
        "AND event.type = 'RMF_NAVIGATION_INTENT'), '[]'::json), "
        "'submissionEventIds', COALESCE((SELECT json_agg(event.id::text "
        "ORDER BY event.created_at, event.id) FROM order_events event "
        "WHERE event.order_id = orders.id "
        "AND event.type = 'RMF_SUBMISSION_RESULT'), '[]'::json), "
        "'segmentIds', COALESCE((SELECT json_agg(segment.id::text "
        "ORDER BY segment.sequence) FROM route_segments segment "
        "WHERE segment.order_id = orders.id), '[]'::json), "
        "'nodeCount', (SELECT count(*) FROM route_nodes node "
        "JOIN route_segments segment ON segment.id = node.segment_id "
        "WHERE segment.order_id = orders.id), "
        "'edgeCount', (SELECT count(*) FROM route_edges edge "
        "JOIN route_segments segment ON segment.id = edge.segment_id "
        "WHERE segment.order_id = orders.id)) "
        "FROM transport_orders orders "
        f"WHERE orders.public_id = {order_literal};"
    )


def persisted_event_payload(order_id: str, event_type: str, field: str) -> dict[str, Any]:
    order_literal = sql_literal(order_id)
    event_literal = sql_literal(event_type)
    field_literal = sql_literal(field)
    payload = psql_scalar(
        f"SELECT (event.payload -> {field_literal})::text "
        "FROM order_events event "
        "JOIN transport_orders orders ON orders.id = event.order_id "
        f"WHERE orders.public_id = {order_literal} "
        f"AND event.type = {event_literal} "
        "ORDER BY event.created_at DESC, event.id DESC LIMIT 1;"
    )
    if not payload:
        raise RuntimeError(f"missing persisted {event_type} payload")
    value = json.loads(payload)
    if not isinstance(value, dict):
        raise RuntimeError(f"persisted {event_type} payload is not an object")
    return value


def verify_replay_and_conflict(
    base_url: str,
    order_id: str,
    final_message_id: str,
) -> None:
    before = database_identity_snapshot(order_id)
    intent = persisted_event_payload(order_id, "RMF_NAVIGATION_INTENT", "intent")
    status, replayed_intent = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/navigation-intents",
        intent,
        timeout=5.0,
    )
    assert_status(status, 200, replayed_intent, "replay final RMF navigation intent")
    intent_data = replayed_intent["data"]
    if intent_data.get("idempotentReplay") is not True:
        raise RuntimeError("Kernel did not identify the navigation intent replay")
    if intent_data.get("publish", {}).get("messageId") != final_message_id:
        raise RuntimeError("navigation intent replay changed the delivery identity")

    submission = persisted_event_payload(
        order_id, "RMF_SUBMISSION_RESULT", "submission"
    )
    status, replayed_submission = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/submission",
        submission,
        timeout=5.0,
    )
    assert_status(status, 200, replayed_submission, "replay final RMF submission")
    submission_data = replayed_submission["data"]
    if submission_data.get("idempotentReplay") is not True:
        raise RuntimeError("Kernel did not identify the final submission replay")
    if submission_data.get("publish", {}).get("messageId") != final_message_id:
        raise RuntimeError("final submission replay changed the delivery identity")

    conflicting_intent = json.loads(json.dumps(intent))
    conflicting_intent["fragmentRoute"]["planId"] += "_conflict"
    status, intent_conflict = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/navigation-intents",
        conflicting_intent,
        timeout=5.0,
    )
    assert_status(status, 409, intent_conflict, "reject RMF intent conflict")
    if intent_conflict.get("error", {}).get("code") != (
        "RMF_NAVIGATION_INTENT_CONFLICT"
    ):
        raise RuntimeError("Kernel returned the wrong navigation conflict code")

    conflicting_submission = json.loads(json.dumps(submission))
    conflicting_submission["routePlan"]["planId"] += "_conflict"
    status, submission_conflict = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/submission",
        conflicting_submission,
        timeout=5.0,
    )
    assert_status(status, 409, submission_conflict, "reject RMF submission conflict")
    if submission_conflict.get("error", {}).get("code") != "RMF_SUBMISSION_CONFLICT":
        raise RuntimeError("Kernel returned the wrong submission conflict code")

    after = database_identity_snapshot(order_id)
    if after != before:
        raise RuntimeError("RMF replay or conflict added durable rows")


def parse_mqtt_payloads(output: str) -> list[dict[str, Any]]:
    payloads: list[dict[str, Any]] = []
    for line in output.splitlines():
        if not line.strip():
            continue
        value = json.loads(line)
        if not isinstance(value, dict):
            raise RuntimeError("MQTT subscriber received a non-object payload")
        payloads.append(value)
    return payloads


def verify_worker_output(output: str, expected_rows: list[dict[str, Any]]) -> None:
    results: list[dict[str, Any]] = []
    for line in output.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        value = json.loads(line)
        if isinstance(value, dict):
            results.append(value)
    expected_ids = [str(row["messageId"]) for row in expected_rows]
    published_ids = [
        str(result.get("message", {}).get("messageId", ""))
        for result in results
        if result.get("status") == "PUBLISHED"
    ]
    if published_ids != expected_ids:
        raise RuntimeError(
            f"long-running worker results differ from outbox rows: {published_ids!r}"
        )
    if any(result.get("status") != "PUBLISHED" for result in results):
        raise RuntimeError("long-running worker reported a non-published result")


def verify_empty_file_outbox(file_outbox: Path) -> None:
    files = [path for path in file_outbox.rglob("*") if path.is_file()]
    if files:
        raise RuntimeError("postgres-outbox mode leaked file fixtures: " + repr(files))


def verify_state_transaction_fault_recovered() -> None:
    attempts = int(
        psql_scalar("SELECT last_value FROM smoke_state_apply_fault_sequence;")
    )
    if attempts < 2:
        raise RuntimeError("late VDA state SQL fault was not retried")


def start_outbox_worker(
    worker_executable: Path, worker_env: dict[str, str]
) -> subprocess.Popen[str]:
    process = subprocess.Popen(
        [str(worker_executable)],
        cwd=ROOT,
        env=worker_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    time.sleep(0.3)
    assert_process_running(process, "transactional outbox worker")
    return process


def start_mqtt_observer(mqtt_port: int, topic: str) -> subprocess.Popen[str]:
    process = subprocess.Popen(
        [
            "mosquitto_sub",
            "-h",
            "127.0.0.1",
            "-p",
            str(mqtt_port),
            "-q",
            "1",
            "-t",
            topic,
        ],
        cwd=ROOT,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    time.sleep(0.2)
    assert_process_running(process, f"MQTT observer for {topic}")
    return process


def start_rmf_task_client(
    order_id: str, base_url: str, timeout_seconds: int = 120
) -> subprocess.Popen[str]:
    return subprocess.Popen(
        ros2_exec(
            "source /opt/ros/${ROS_DISTRO}/setup.bash && "
            "source /workspace/simulation/ros2_ws/install/setup.bash && "
            "ros2 run amr_rmf_adapter rmf_task_api_client_node "
            "--ros-args "
            f"-p order_id:={order_id} "
            "-p pickup:=PICK-01 -p dropoff:=DROP-01 "
            "-p requester:=mhs-kernel-smoke -p fleet_name:=sim_fleet "
            "-p priority:=90 -p wait_for_dispatch:=true "
            "-p wait_for_route:=true -p wait_for_execution:=true "
            "-p kernel_closed_loop:=true -p wait_for_kernel:=true "
            f"-p kernel_base_url:={base_url} "
            "-p kernel_http_timeout_ms:=5000 "
            f"-p timeout_seconds:={float(timeout_seconds)}"
        ),
        cwd=ROOT,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )


def request_durable_cancel(
    base_url: str,
    order_id: str,
    *,
    expected_replay: bool,
    expected_action_id: str | None = None,
    expected_message_id: str | None = None,
) -> tuple[str, str, str]:
    status, response = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{order_id}/cancel",
        {"reason": "real RMF moving durable cancel smoke"},
        timeout=5.0,
    )
    assert_status(status, 202, response, "request real RMF durable cancellation")
    data = response.get("data", {})
    order = data.get("order", {})
    publish = data.get("publish", {})
    action_id = str(data.get("actionId") or "")
    message_id = str(publish.get("messageId") or "")
    topic = str(publish.get("topic") or publish.get("target") or "")
    if (
        order.get("status") != "CANCEL_REQUESTED"
        or order.get("assignedVehicleId") != "sim_amr_001"
        or publish.get("mode") != "postgres-outbox"
        or not action_id
        or not message_id
        or topic != MQTT_INSTANT_ACTION_TOPIC
        or data.get("idempotentReplay") is not expected_replay
    ):
        raise RuntimeError(
            "real RMF cancel did not return a durable active control receipt: "
            + json.dumps(data, ensure_ascii=False)
        )
    if expected_action_id is not None and action_id != expected_action_id:
        raise RuntimeError("Kernel restart changed the cancel actionId")
    if expected_message_id is not None and message_id != expected_message_id:
        raise RuntimeError("Kernel restart changed the cancel messageId")
    return action_id, message_id, topic


def verify_cancel_control_row(
    order_id: str,
    row: dict[str, Any],
    action_id: str,
    mqtt_payloads: list[dict[str, Any]],
) -> None:
    payload = row.get("payload", {})
    actions = payload.get("actions", [])
    parameters = (
        actions[0].get("actionParameters", []) if len(actions) == 1 else []
    )
    if (
        row.get("messageType") != "INSTANT_ACTION"
        or row.get("status") != "PUBLISHED"
        or row.get("topic") != MQTT_INSTANT_ACTION_TOPIC
        or len(actions) != 1
        or actions[0].get("actionId") != action_id
        or actions[0].get("actionType") != "cancelOrder"
        or actions[0].get("blockingType") != "NONE"
        or parameters != [{"key": "orderId", "value": f"vda_{order_id}"}]
    ):
        raise RuntimeError(
            "real RMF cancel outbox row violates the control contract: "
            + json.dumps(row, ensure_ascii=False)
        )
    if mqtt_payloads != [payload]:
        raise RuntimeError(
            "real RMF instantAction MQTT payload differs from PostgreSQL"
        )


def main() -> int:
    global TARGET_DATABASE
    kernel_executable = ROOT / "build/cpp/amr_kernel_service"
    worker_executable = ROOT / "build/cpp/amr_vda5050_outbox_worker"
    missing = [
        str(path.relative_to(ROOT))
        for path in (
            kernel_executable,
            worker_executable,
            MAP_COMPILER,
            RUNTIME_MAP_SOURCE,
            RUNTIME_MAP_MANIFEST,
        )
        if not path.exists()
    ]
    if missing:
        print("missing build artifacts: " + ", ".join(missing), file=sys.stderr)
        return 2
    for executable in ("docker", "mosquitto_pub", "mosquitto_sub"):
        if shutil.which(executable) is None:
            print(f"{executable} is required for rmf-real-smoke", file=sys.stderr)
            return 2

    running_before = set(
        run(
            docker_compose(
                "--profile",
                "emqx",
                "--profile",
                "simulation",
                "ps",
                "--status",
                "running",
                "--services",
            ),
            timeout=30,
        ).stdout.split()
    )
    configure_compose_port(
        running_before, "POSTGRES_PORT", 5432, "postgres", 5432
    )
    configure_compose_port(
        running_before, "EMQX_MQTT_PORT", 1884, "emqx", 1883
    )
    configure_compose_port(
        running_before, "EMQX_WS_PORT", 8083, "emqx", 8083
    )
    configure_compose_port(
        running_before, "EMQX_DASHBOARD_PORT", 18083, "emqx", 18083
    )
    os.environ["AMR_MQTT_PORT"] = os.environ["EMQX_MQTT_PORT"]
    if "ros2-gazebo" in running_before:
        raise RuntimeError(
            "rmf-real-smoke requires ros2-gazebo to be stopped so it does not "
            "replace or terminate an existing ROS/Open-RMF session"
        )
    if "emqx" in running_before:
        raise RuntimeError(
            "rmf-real-smoke requires EMQX to be stopped because the reconnect "
            "test intentionally restarts the broker"
        )
    # Claim service ownership before compose up so a partially successful
    # startup is still cleaned up by finally.
    started_services = [
        service
        for service in ("postgres", "emqx")
        if service not in running_before
    ]
    kernel_process: subprocess.Popen[str] | None = None
    worker_process: subprocess.Popen[str] | None = None
    mqtt_subscriber: subprocess.Popen[str] | None = None
    instant_action_subscriber: subprocess.Popen[str] | None = None
    state_subscriber: subprocess.Popen[str] | None = None
    task_client: subprocess.Popen[str] | None = None
    worker_output_parts: list[str] = []
    temporary_database_created = False
    cleanup_errors: list[str] = []
    smoke_completed = False

    runtime_map_parent = ROOT / "build"
    runtime_map_parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix="mhs-real-rmf-runtime-map-", dir=runtime_map_parent
    ) as runtime_map_directory_text, tempfile.TemporaryDirectory(
        prefix="mhs-real-rmf-outbox-"
    ) as directory:
        runtime_map_directory = Path(runtime_map_directory_text) / "bundle"
        container_runtime_map_manifest = (
            "/workspace/"
            + (
                (runtime_map_directory / "manifest.json")
                .resolve()
                .relative_to(ROOT.resolve())
                .as_posix()
            )
        )
        file_outbox = Path(directory) / "file-outbox"
        file_outbox.mkdir(parents=True)
        try:
            run(compose("up", "-d", "postgres", "emqx"), timeout=180)
            postgres_port = int(os.environ["POSTGRES_PORT"])
            mqtt_port = int(os.environ["EMQX_MQTT_PORT"])
            if not wait_for_tcp("127.0.0.1", postgres_port, 60):
                raise RuntimeError("PostgreSQL did not become reachable")
            wait_for_emqx()

            TARGET_DATABASE = f"amr_rmf_smoke_{os.getpid()}_{int(time.time() * 1000)}"
            run(
                admin_psql_arguments(
                    "-v",
                    "ON_ERROR_STOP=1",
                    "-c",
                    f'CREATE DATABASE "{TARGET_DATABASE}";',
                ),
                timeout=30,
            )
            temporary_database_created = True
            apply_schema_seed_and_migration()
            install_order_status_audit()
            install_state_transaction_fault()
            runtime_identity = prepare_runtime_map(
                postgres_port, runtime_map_directory
            )

            kernel_port = pick_free_port()
            base_url = f"http://127.0.0.1:{kernel_port}"
            service_env = os.environ.copy()
            service_env.update(
                {
                    "SERVICE_HOST": "127.0.0.1",
                    "SERVICE_PORT": str(kernel_port),
                    "AMR_STORAGE_BACKEND": "postgres",
                    "VDA5050_PUBLISH_MODE": "postgres-outbox",
                    "VDA5050_OUTBOX_DIR": str(file_outbox),
                    "POSTGRES_HOST": "127.0.0.1",
                    "POSTGRES_PORT": str(postgres_port),
                    "POSTGRES_DB": TARGET_DATABASE,
                    "POSTGRES_USER": os.environ.get("POSTGRES_USER", "amr"),
                    "POSTGRES_PASSWORD": os.environ.get(
                        "POSTGRES_PASSWORD", "amr_password"
                    ),
                }
            )
            kernel_process = start_kernel_service(
                kernel_executable, service_env, base_url
            )
            prepare_demo_vehicle(base_url)
            suffix = str(int(time.time() * 1000))
            order_id = create_transport_order(base_url, suffix)

            # The accepted business order must be reconstructable before RMF starts.
            stop_kernel_service(kernel_process)
            kernel_process = start_kernel_service(
                kernel_executable, service_env, base_url
            )
            verify_order(base_url, order_id, "ACCEPTED")

            started_services.append("ros2-gazebo")
            run(
                docker_compose(
                    "--profile",
                    "simulation",
                    "up",
                    "-d",
                    "--force-recreate",
                    "ros2-gazebo",
                ),
                timeout=300,
            )
            wait_until_ready(
                "Open-RMF task runtime",
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "ros2 pkg executables rmf_task_ros2 | "
                    "grep -q 'rmf_task_dispatcher'"
                ),
                timeout_seconds=180,
            )
            build = run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "cd /workspace/simulation/ros2_ws && "
                    "colcon build --packages-select amr_rmf_adapter amr_mock_vehicle"
                ),
                timeout=600,
            )
            if build.stdout:
                print(build.stdout, end="", flush=True)

            loop_guard = run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "source /workspace/simulation/ros2_ws/install/setup.bash && "
                    "! timeout 10 ros2 run amr_mock_vehicle "
                    "vda5050_mqtt_bridge_node --ros-args "
                    "-p ros_state_input_topic:=loop_input "
                    "-p ros_state_output_topic:=loop_output "
                    "-r loop_input:=/mhs/resolved_state_loop "
                    "-r loop_output:=/mhs/resolved_state_loop "
                    ">/tmp/mhs-rmf-mqtt-loop-guard.log 2>&1 && "
                    "grep -q 'resolved ROS state input and output topics must differ' "
                    "/tmp/mhs-rmf-mqtt-loop-guard.log"
                ),
                timeout=30,
            )
            if loop_guard.stdout:
                print(loop_guard.stdout, end="", flush=True)

            run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && cd /tmp && "
                    "nohup ros2 run rmf_traffic_ros2 rmf_traffic_schedule "
                    ">/tmp/mhs-rmf-schedule.log 2>&1 &"
                ),
                timeout=30,
            )
            wait_until_ready(
                "Open-RMF traffic schedule",
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "ros2 node list | grep -q '/rmf_traffic_schedule'"
                ),
                timeout_seconds=30,
                interval_seconds=0.5,
            )
            run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "nohup ros2 run rmf_task_ros2 rmf_task_dispatcher "
                    "--ros-args -p bidding_time_window:=0.5 "
                    "-p publish_active_tasks_period:=1 "
                    ">/tmp/mhs-rmf-dispatcher.log 2>&1 &"
                ),
                timeout=30,
            )
            wait_until_ready(
                "Open-RMF task API subscription",
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "ros2 topic info /task_api_requests | "
                    "grep -E 'Subscription count: [1-9]' >/dev/null"
                ),
                timeout_seconds=30,
                interval_seconds=0.5,
            )

            wrong_hash_probe = run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "source /workspace/simulation/ros2_ws/install/setup.bash && "
                    "! timeout 15 ros2 run amr_rmf_adapter "
                    "rmf_easy_full_control_adapter_node --ros-args "
                    f"-p runtime_map_manifest:={container_runtime_map_manifest} "
                    "-p map_manifest_sha256:=" + "f" * 64 + " "
                    "-p map_activation_generation:="
                    f"{runtime_identity['activationGeneration']} "
                    ">/tmp/mhs-rmf-map-anchor-guard.log 2>&1 && "
                    "grep -q 'manifest SHA-256 does not match the deployment anchor' "
                    "/tmp/mhs-rmf-map-anchor-guard.log"
                ),
                timeout=30,
            )
            if wrong_hash_probe.stdout:
                print(wrong_hash_probe.stdout, end="", flush=True)

            # MQTT bridge comes up before the raw-state mock. It is the only
            # broker-to-ROS order publisher and the only raw-to-MQTT state path.
            run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "source /workspace/simulation/ros2_ws/install/setup.bash && "
                    "nohup ros2 run amr_mock_vehicle vda5050_mqtt_bridge_node "
                    "--ros-args -p manufacturer:=demo -p serial_number:=sim-001 "
                    f"-p mqtt_host:=127.0.0.1 -p mqtt_port:={mqtt_port} "
                    f"-p mqtt_order_topic:={MQTT_ORDER_TOPIC} "
                    f"-p mqtt_state_topic:={MQTT_STATE_TOPIC} "
                    f"-p ros_order_topic:={ROS_ORDER_TOPIC} "
                    f"-p ros_state_input_topic:={ROS_RAW_STATE_TOPIC} "
                    f"-p ros_state_output_topic:={ROS_CANONICAL_STATE_TOPIC} "
                    "-p mqtt_reconnect_period_ms:=3000 "
                    ">/tmp/mhs-rmf-mqtt-bridge.log 2>&1 &"
                ),
                timeout=30,
            )
            wait_until_ready(
                "VDA5050 MQTT bridge",
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "ros2 node list | grep -q '/vda5050_mqtt_bridge' && "
                    "grep -q 'connected to MQTT broker' /tmp/mhs-rmf-mqtt-bridge.log"
                ),
                timeout_seconds=30,
                interval_seconds=0.5,
            )

            # A live bridge must survive a real broker restart without adding
            # subscriptions. While EMQX is down, retain one latest raw state;
            # reconnect must resubscribe the original filters and flush it.
            run(compose("stop", "emqx"), timeout=120)
            wait_until_ready(
                "VDA5050 MQTT bridge broker-loss detection",
                ros2_exec(
                    "grep -q 'MQTT connection attempt failed' "
                    "/tmp/mhs-rmf-mqtt-bridge.log"
                ),
                timeout_seconds=30,
                interval_seconds=0.5,
            )
            run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    f"ros2 topic pub --once {ROS_RAW_STATE_TOPIC} "
                    "std_msgs/msg/String '{data: reconnect-buffer-probe}'"
                ),
                timeout=30,
            )
            run(compose("up", "-d", "emqx"), timeout=180)
            wait_for_emqx()
            wait_until_ready(
                "VDA5050 MQTT bridge reconnect and buffered-state flush",
                ros2_exec(
                    "grep -q 'reconnected to MQTT broker' "
                    "/tmp/mhs-rmf-mqtt-bridge.log && "
                    "grep -q 'published the latest buffered VDA5050 state' "
                    "/tmp/mhs-rmf-mqtt-bridge.log"
                ),
                timeout_seconds=30,
                interval_seconds=0.5,
            )
            run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "source /workspace/simulation/ros2_ws/install/setup.bash && "
                    "nohup ros2 run amr_mock_vehicle amr_mock_vehicle_node "
                    "--ros-args -r __ns:=/amr/sim_amr_001 "
                    "-p vehicle_id:=sim_amr_001 -p manufacturer:=demo "
                    "-p serial_number:=sim-001 "
                    f"-p order_topic:={ROS_ORDER_TOPIC} "
                    f"-p state_topic:={ROS_RAW_STATE_TOPIC} "
                    "-p pose_topic:=pose -p tick_period_ms:=1000 "
                    ">/tmp/mhs-rmf-mock-vehicle.log 2>&1 &"
                ),
                timeout=30,
            )
            wait_until_ready(
                "raw-state VDA5050 mock vehicle",
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    f"ros2 topic info {ROS_ORDER_TOPIC} | "
                    "grep -E 'Subscription count: [1-9]' >/dev/null && "
                    f"ros2 topic info {ROS_RAW_STATE_TOPIC} | "
                    "grep -E 'Publisher count: [1-9]' >/dev/null"
                ),
                timeout_seconds=30,
                interval_seconds=0.5,
            )

            worker_env = service_env.copy()
            worker_env.update(
                {
                    "AMR_MQTT_HOST": "127.0.0.1",
                    "AMR_MQTT_PORT": str(mqtt_port),
                    "AMR_MQTT_TOPIC_PREFIX": "vda5050/v3",
                    "VDA5050_OUTBOX_TRANSPORT": "mqtt-cli",
                    "VDA5050_OUTBOX_WORKER_ID": "rmf-real-smoke-worker",
                    "VDA5050_OUTBOX_POLL_MS": "25",
                    "VDA5050_OUTBOX_LEASE_SECONDS": "10",
                    "VDA5050_OUTBOX_RETRY_BASE_SECONDS": "0",
                    "VDA5050_OUTBOX_RETRY_MAX_SECONDS": "0",
                    "VDA5050_OUTBOX_MAX_ATTEMPTS": "3",
                    "AMR_MQTT_PUBLISH_TIMEOUT_MS": "3000",
                    "VDA5050_OUTBOX_LEASE_MARGIN_MS": "1000",
                }
            )
            worker_process = start_outbox_worker(worker_executable, worker_env)

            mqtt_subscriber = start_mqtt_observer(mqtt_port, MQTT_ORDER_TOPIC)

            run(
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "source /workspace/simulation/ros2_ws/install/setup.bash && "
                    "nohup ros2 run amr_rmf_adapter "
                    "rmf_easy_full_control_adapter_node --ros-args "
                    "-p robot_name:=sim_amr_001 "
                    "-p initial_waypoint:=PARK-01 "
                    "-p final_waypoint:=DROP-01 "
                    f"-p runtime_map_manifest:={container_runtime_map_manifest} "
                    "-p map_activation_generation:="
                    f"{runtime_identity['activationGeneration']} "
                    "-p map_manifest_sha256:="
                    f"{runtime_identity['manifestSha256']} "
                    f"-p kernel_base_url:={base_url} "
                    "-p kernel_http_timeout_ms:=5000 "
                    "-p kernel_http_max_attempts:=5 "
                    "-p kernel_retry_period_ms:=100 "
                    ">/tmp/mhs-rmf-easy-adapter.log 2>&1 &"
                ),
                timeout=30,
            )
            wait_until_ready(
                "Open-RMF EasyFullControl fleet adapter",
                ros2_exec(
                    "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                    "ros2 topic info /rmf_task/bid_notice | "
                    "grep -E 'Subscription count: [1-9]' >/dev/null && "
                    "ros2 topic info /rmf_task/dispatch_request | "
                    "grep -E 'Subscription count: [1-9]' >/dev/null && "
                    f"ros2 topic info {ROS_CANONICAL_STATE_TOPIC} | "
                    "grep -E 'Subscription count: [1-9]' >/dev/null"
                ),
                timeout_seconds=30,
                interval_seconds=0.5,
            )
            verify_ros_publisher_ownership()

            task_client = start_rmf_task_client(order_id, base_url)
            first_outbox = wait_for_first_outbox(order_id)
            publish_permanently_invalid_state(mqtt_port, order_id, first_outbox)
            wait_until_ready(
                "adapter recovery after permanent Kernel state rejection",
                ros2_exec(
                    "grep -q 'Dropping VDA5050 state permanently rejected by Kernel' "
                    "/tmp/mhs-rmf-easy-adapter.log"
                ),
                timeout_seconds=20,
                interval_seconds=0.2,
            )
            client_output, _ = task_client.communicate(timeout=180)
            if client_output:
                print(client_output, end="", flush=True)
            if task_client.returncode != 0:
                raise RuntimeError("real RMF task client failed")
            task_client = None
            run(
                ros2_exec(
                    "grep -q 'state handoff returned HTTP 500' "
                    "/tmp/mhs-rmf-easy-adapter.log"
                ),
                timeout=30,
            )
            result = parse_last_json_object(client_output, "real RMF task client")

            if result.get("transport") != "rmf_task_msgs/ApiRequest":
                raise RuntimeError("real RMF smoke used an unexpected transport")
            if result.get("rmfStatus") != "queued" or result.get(
                "dispatchStatus"
            ) != "dispatched":
                raise RuntimeError("RMF dispatcher did not award the task")
            if result.get("awarded") is not True:
                raise RuntimeError("RMF task award was not acknowledged")
            if result.get("fleetId") != "sim_fleet" or result.get(
                "robotId"
            ) != "sim_amr_001":
                raise RuntimeError("RMF task was awarded to an unexpected robot")
            if result.get("routeComplete") is not True or result.get(
                "executionComplete"
            ) is not True:
                raise RuntimeError("RMF route execution did not complete")
            if result.get("lastNodeId") != "N-DROP-01":
                raise RuntimeError("VDA5050 execution did not reach DROP-01")
            if result.get("lastNodeSequenceId") != 8:
                raise RuntimeError(
                    "VDA5050 execution reported an unexpected final node sequence"
                )
            expected_vda_order_id = "vda_" + order_id
            if result.get("vdaOrderId") != expected_vda_order_id:
                raise RuntimeError("VDA5050 state lost Kernel order correlation")
            if result.get("kernelClosedLoop") is not True or result.get(
                "kernelTransport"
            ) != "http":
                raise RuntimeError("ROS client bypassed the Kernel HTTP boundary")
            if result.get("kernelDispatchHttpStatus") != 202:
                raise RuntimeError("Kernel HTTP RMF dispatch was not accepted")
            if result.get("kernelSubmissionHttpStatus") != 0:
                raise RuntimeError("task client still owns RMF submission writes")
            if result.get("kernelRoutePersisted") is not True or result.get(
                "kernelRouteFailed"
            ) is not False:
                raise RuntimeError("Kernel did not persist progressive RMF routes")
            if result.get("kernelComplete") is not True or result.get(
                "kernelStatus"
            ) != "COMPLETED":
                raise RuntimeError("Kernel order did not reach COMPLETED")
            if result.get("kernelRmfTaskId") != result.get("taskId"):
                raise RuntimeError("Kernel lost the RMF task mapping")
            if not str(result.get("kernelRmfPlanId", "")).startswith("rmf_plan_"):
                raise RuntimeError("Kernel lost the RMF plan mapping")
            if result.get("kernelVdaOrderId") != expected_vda_order_id:
                raise RuntimeError("Kernel generated an unexpected VDA5050 order id")
            if result.get("kernelOutboxTarget") != MQTT_ORDER_TOPIC:
                raise RuntimeError("Kernel snapshot did not expose the MQTT topic")
            if result.get("kernelDeliveryPhase") != "PUBLISHED":
                raise RuntimeError("Kernel snapshot did not observe broker ACK")

            route = result.get("routePlan") or {}
            if route.get("source") != "rmf_fleet_adapter/EasyFullControl":
                raise RuntimeError("route was not produced by EasyFullControl")
            verify_runtime_route_identity(route, runtime_identity)
            waypoint_codes = [
                waypoint.get("locationCode") for waypoint in route.get("waypoints", [])
            ]
            expected_waypoints = [
                "PARK-01",
                "PICK-01",
                "LIFT-F1",
                "LIFT-F2",
                "DROP-01",
            ]
            if waypoint_codes != expected_waypoints or len(route.get("lanes", [])) != 4:
                raise RuntimeError("RMF planner returned an unexpected aggregate route")
            request = result.get("request", {})
            if request.get("type") != "dispatch_task_request":
                raise RuntimeError("RMF request did not use dispatch_task_request")
            if request.get("request", {}).get("requester") != "mhs-kernel-smoke":
                raise RuntimeError("Kernel dispatch lost the RMF requester")
            if request.get("request", {}).get("fleet_name") != "sim_fleet":
                raise RuntimeError("Kernel dispatch lost the fleet constraint")

            wait_for_published_outbox(order_id)
            mqtt_output = stop_and_collect(mqtt_subscriber)
            mqtt_subscriber = None
            mqtt_payloads = parse_mqtt_payloads(mqtt_output)
            rows, intents = verify_progressive_outbox(
                order_id,
                str(result["taskId"]),
                mqtt_payloads,
                runtime_identity,
            )
            if int(result.get("lastOrderUpdateId", 0)) != len(rows):
                raise RuntimeError("RMF result did not report the final outbox update")
            if result.get("kernelOutboxMessageId") != rows[-1]["messageId"]:
                raise RuntimeError("Kernel snapshot exposed the wrong final message id")
            verify_first_segment_not_completed(order_id)
            verify_postgres_route(
                order_id,
                str(result["taskId"]),
                str(result["kernelRmfPlanId"]),
                expected_vda_order_id,
                runtime_identity,
            )
            verify_state_transaction_fault_recovered()
            verify_empty_file_outbox(file_outbox)

            live_order = verify_order(base_url, order_id, "COMPLETED")
            live_dispatch = verify_dispatch(base_url, order_id)
            if live_dispatch["dispatch"].get("rmfTaskId") != result.get("taskId"):
                raise RuntimeError("live Kernel dispatch lost the RMF task id")

            # Reconstruct the completed aggregate and its latest PUBACK after a
            # fresh Kernel process, then exercise both durable replay surfaces.
            stop_kernel_service(kernel_process)
            kernel_process = start_kernel_service(
                kernel_executable, service_env, base_url
            )
            restarted_order = verify_order(base_url, order_id, "COMPLETED")
            restarted_dispatch = verify_dispatch(base_url, order_id)
            if restarted_dispatch["dispatch"].get("rmfTaskId") != result.get(
                "taskId"
            ):
                raise RuntimeError("Kernel restart lost the RMF task mapping")
            delivery = restarted_dispatch.get("delivery", {})
            if (
                delivery.get("messageId") != rows[-1]["messageId"]
                or delivery.get("status") != "PUBLISHED"
            ):
                raise RuntimeError("Kernel restart lost final outbox delivery state")
            verify_replay_and_conflict(
                base_url, order_id, str(rows[-1]["messageId"])
            )
            verify_empty_file_outbox(file_outbox)
            assert_process_running(worker_process, "transactional outbox worker")

            # Pause a second running RMF task without issuing any RMF cancel.
            # The mock vehicle must hold one retained VDA node for several
            # ticks, then resume the same task/route and complete it.
            pause_order_id = create_transport_order(base_url, suffix + "-pause")
            instant_action_subscriber = start_mqtt_observer(
                mqtt_port, MQTT_INSTANT_ACTION_TOPIC
            )
            state_subscriber = start_mqtt_observer(mqtt_port, MQTT_STATE_TOPIC)
            task_client = start_rmf_task_client(pause_order_id, base_url)
            wait_for_outbox_message(
                pause_order_id,
                "ORDER",
                "PUBLISHED",
                timeout_seconds=45,
                watched_process=task_client,
            )
            active_pause_order = wait_for_order_status(
                base_url, pause_order_id, "ASSIGNED", timeout_seconds=10
            )
            active_pause_order = wait_for_order_progress(
                base_url,
                pause_order_id,
                minimum_node_sequence_id=2,
                watched_process=task_client,
            )
            active_pause_dispatch = verify_dispatch(base_url, pause_order_id)
            pause_task_id = str(
                active_pause_dispatch.get("dispatch", {}).get("rmfTaskId") or ""
            )
            pause_plan_id = str(
                active_pause_dispatch.get("dispatch", {}).get("rmfPlanId") or ""
            )
            if not pause_task_id or not pause_plan_id:
                raise RuntimeError("running pause task has no stable RMF identity")
            status, active_pause_vehicle_response = request_json(
                base_url,
                "GET",
                "/api/v1/vehicles/sim_amr_001",
                timeout=5.0,
            )
            assert_status(
                status,
                200,
                active_pause_vehicle_response,
                "fetch moving real RMF pause vehicle",
            )
            active_pause_vehicle = active_pause_vehicle_response["data"]
            if (
                active_pause_order.get("assignedVehicleId") != "sim_amr_001"
                or active_pause_vehicle.get("currentOrderId") != pause_order_id
                or active_pause_vehicle.get("status") == "IDLE"
            ):
                raise RuntimeError("real RMF task was not active before pause")

            pause_key = "real-rmf-pause-" + suffix
            pause_reason = "real RMF running task pause acceptance"
            pause_command, pause_publish = request_durable_pause_change(
                base_url,
                pause_order_id,
                "pause",
                pause_key,
                pause_reason,
                expected_replay=False,
                vehicle_id="sim_amr_001",
            )
            request_durable_pause_change(
                base_url,
                pause_order_id,
                "pause",
                pause_key,
                pause_reason,
                expected_replay=True,
                expected_command_id=str(pause_command["commandId"]),
                expected_action_id=str(pause_command["actionId"]),
                expected_message_id=str(pause_publish["messageId"]),
                vehicle_id="sim_amr_001",
            )
            start_control_row = wait_for_control_outbox(
                pause_order_id,
                str(pause_command["actionId"]),
                "PUBLISHED",
                timeout_seconds=45,
                watched_process=task_client,
            )
            start_control_record = wait_for_pause_control_status(
                pause_order_id,
                str(pause_command["actionId"]),
                "FINISHED",
                timeout_seconds=45,
                watched_process=task_client,
            )
            paused_order = wait_for_order_status(
                base_url, pause_order_id, "PAUSED", timeout_seconds=20
            )
            if (
                start_control_row.get("messageId")
                != pause_publish.get("messageId")
                or start_control_record.get("commandId")
                != pause_command.get("commandId")
                or pause_command.get("restoreOrderStatus")
                != active_pause_order.get("status")
                or pause_command.get("restoreCurrentStep")
                != active_pause_order.get("progress", {}).get("currentStep")
                or pause_command.get("restoreVehicleStatus")
                != active_pause_vehicle.get("status")
            ):
                raise RuntimeError(
                    "startPause did not preserve the running RMF state snapshot"
                )
            pause_hold_samples = observe_paused_order_hold(
                base_url,
                pause_order_id,
                pause_task_id,
                pause_plan_id,
                paused_order,
                task_client,
            )

            resume_key = "real-rmf-resume-" + suffix
            resume_reason = "real RMF same task resume acceptance"
            resume_command, resume_publish = request_durable_pause_change(
                base_url,
                pause_order_id,
                "resume",
                resume_key,
                resume_reason,
                expected_replay=False,
                vehicle_id="sim_amr_001",
            )
            if (
                resume_command.get("restoreOrderStatus")
                != pause_command.get("restoreOrderStatus")
                or resume_command.get("restoreCurrentStep")
                != pause_command.get("restoreCurrentStep")
                or resume_command.get("restoreVehicleStatus")
                != pause_command.get("restoreVehicleStatus")
                or int(resume_command.get("commandSequence", 0))
                <= int(pause_command.get("commandSequence", 0))
                or int(resume_command.get("headerId", 0))
                <= int(pause_command.get("headerId", 0))
            ):
                raise RuntimeError("stopPause lost the first pause restore snapshot")
            stop_control_row = wait_for_control_outbox(
                pause_order_id,
                str(resume_command["actionId"]),
                "PUBLISHED",
                timeout_seconds=45,
                watched_process=task_client,
            )
            stop_control_record = wait_for_pause_control_status(
                pause_order_id,
                str(resume_command["actionId"]),
                "FINISHED",
                timeout_seconds=45,
                watched_process=task_client,
            )
            if (
                stop_control_row.get("messageId")
                != resume_publish.get("messageId")
                or stop_control_record.get("commandId")
                != resume_command.get("commandId")
            ):
                raise RuntimeError("stopPause response lost its durable identity")
            verify_resume_restore_audit(
                pause_order_id,
                str(resume_command["restoreOrderStatus"]),
                str(resume_command["restoreCurrentStep"]),
            )
            status, resumed_vehicle_response = request_json(
                base_url,
                "GET",
                "/api/v1/vehicles/sim_amr_001",
                timeout=5.0,
            )
            assert_status(
                status,
                200,
                resumed_vehicle_response,
                "fetch resumed real RMF vehicle",
            )
            if resumed_vehicle_response["data"].get("status") != (
                resume_command.get("restoreVehicleStatus")
            ):
                raise RuntimeError("stopPause ACK did not restore vehicle status")

            pause_client_output, _ = task_client.communicate(timeout=180)
            if pause_client_output:
                print(pause_client_output, end="", flush=True)
            if task_client.returncode != 0:
                raise RuntimeError("pause/resume real RMF task client failed")
            task_client = None
            pause_result = parse_last_json_object(
                pause_client_output, "pause/resume real RMF task client"
            )
            pause_route = pause_result.get("routePlan") or {}
            verify_runtime_route_identity(pause_route, runtime_identity)
            if (
                pause_result.get("success") is not True
                or pause_result.get("taskId") != pause_task_id
                or pause_result.get("kernelRmfTaskId") != pause_task_id
                or pause_result.get("kernelRmfPlanId") != pause_plan_id
                or pause_result.get("dispatchStatus") != "dispatched"
                or pause_result.get("executionComplete") is not True
                or pause_result.get("kernelComplete") is not True
                or pause_result.get("kernelStatus") != "COMPLETED"
                or pause_result.get("lastNodeId") != "N-DROP-01"
                or pause_result.get("cancelRequested") is not False
                or pause_result.get("cancelRequestPublishCount") != 0
                or pause_result.get("rmfCancelResponseReceived") is not False
                or pause_result.get("rmfCancelAcknowledged") is not False
            ):
                raise RuntimeError(
                    "pause/resume did not continue the same uncanceled RMF task: "
                    + json.dumps(pause_result, ensure_ascii=False)
                )
            pause_order = verify_order(base_url, pause_order_id, "COMPLETED")
            if psql_scalar(
                "SELECT count(*)::text FROM smoke_order_status_audit audit "
                "JOIN transport_orders orders ON orders.id = audit.order_id "
                f"WHERE orders.public_id = {sql_literal(pause_order_id)} "
                "AND audit.status IN ('CANCEL_REQUESTED', 'CANCELED');"
            ) != "0":
                raise RuntimeError("pause/resume task entered a cancel state")

            instant_pause_output = stop_and_collect(instant_action_subscriber)
            instant_action_subscriber = None
            pause_state_output = stop_and_collect(state_subscriber)
            state_subscriber = None
            pause_instant_payloads = parse_mqtt_payloads(instant_pause_output)
            pause_state_payloads = parse_mqtt_payloads(pause_state_output)
            pause_rows = outbox_rows(pause_order_id)
            pause_records = pause_control_records(pause_order_id)
            verify_runtime_vda_map_ids(pause_rows, runtime_identity)
            verify_pause_resume_wire_and_state(
                pause_rows,
                pause_records,
                pause_instant_payloads,
                pause_state_payloads,
                str(pause_command["actionId"]),
                str(resume_command["actionId"]),
            )

            # A third real RMF task is canceled after its first ORDER reached
            # the broker. Stop the worker before requesting cancellation so a
            # Kernel restart can prove durable replay before the instantAction
            # is allowed to reach the mock vehicle.
            cancel_order_id = create_transport_order(base_url, suffix + "-cancel")
            mqtt_subscriber = start_mqtt_observer(mqtt_port, MQTT_ORDER_TOPIC)
            instant_action_subscriber = start_mqtt_observer(
                mqtt_port, MQTT_INSTANT_ACTION_TOPIC
            )
            task_client = start_rmf_task_client(cancel_order_id, base_url)
            wait_for_outbox_message(
                cancel_order_id,
                "ORDER",
                "PUBLISHED",
                timeout_seconds=45,
                watched_process=task_client,
            )
            if task_client.poll() is not None:
                premature_output = stop_and_collect(task_client)
                task_client = None
                raise RuntimeError(
                    "real RMF cancel task completed before moving cancellation\n"
                    + premature_output
                )
            active_order = wait_for_order_status(
                base_url, cancel_order_id, "ASSIGNED", timeout_seconds=10
            )
            active_order = wait_for_order_progress(
                base_url,
                cancel_order_id,
                minimum_node_sequence_id=2,
                watched_process=task_client,
            )
            status, active_vehicle_response = request_json(
                base_url,
                "GET",
                "/api/v1/vehicles/sim_amr_001",
                timeout=5.0,
            )
            assert_status(
                status,
                200,
                active_vehicle_response,
                "fetch moving real RMF cancel vehicle",
            )
            active_vehicle = active_vehicle_response["data"]
            if (
                active_order.get("assignedVehicleId") != "sim_amr_001"
                or active_vehicle.get("currentOrderId") != cancel_order_id
                or active_vehicle.get("status") == "IDLE"
            ):
                raise RuntimeError("real RMF task was not active before cancellation")

            worker_output_parts.append(stop_and_collect(worker_process))
            worker_process = None
            action_id, cancel_message_id, _ = request_durable_cancel(
                base_url, cancel_order_id, expected_replay=False
            )
            pending_control = wait_for_outbox_message(
                cancel_order_id, "INSTANT_ACTION", "PENDING"
            )
            if pending_control.get("messageId") != cancel_message_id:
                raise RuntimeError("cancel response did not identify its outbox row")
            immutable_cancel_payload = pending_control.get("payload")
            requested_control_receipt = cancel_control_record(cancel_order_id)
            if (
                requested_control_receipt.get("actionId") != action_id
                or requested_control_receipt.get("status") != "REQUESTED"
                or int(
                    requested_control_receipt.get("vdaOrderUpdateId", 0)
                )
                != int(pending_control["updateId"])
            ):
                raise RuntimeError("real RMF cancel control receipt is inconsistent")
            pending_order = verify_order(
                base_url, cancel_order_id, "CANCEL_REQUESTED"
            )
            if pending_order.get("assignedVehicleId") != "sim_amr_001":
                raise RuntimeError("cancel request released the vehicle before its ACK")

            stop_kernel_service(kernel_process)
            kernel_process = start_kernel_service(
                kernel_executable, service_env, base_url
            )
            request_durable_cancel(
                base_url,
                cancel_order_id,
                expected_replay=True,
                expected_action_id=action_id,
                expected_message_id=cancel_message_id,
            )
            replayed_control = wait_for_outbox_message(
                cancel_order_id, "INSTANT_ACTION", "PENDING"
            )
            if replayed_control.get("payload") != immutable_cancel_payload:
                raise RuntimeError("Kernel restart changed the cancel payload")
            if cancel_control_record(cancel_order_id) != requested_control_receipt:
                raise RuntimeError("Kernel restart changed the cancel control receipt")

            worker_process = start_outbox_worker(worker_executable, worker_env)
            cancel_control_row = wait_for_outbox_message(
                cancel_order_id,
                "INSTANT_ACTION",
                "PUBLISHED",
                timeout_seconds=45,
            )
            canceled_order = wait_for_order_status(
                base_url, cancel_order_id, "CANCELED", timeout_seconds=45
            )
            finished_control_receipt = cancel_control_record(cancel_order_id)
            if (
                finished_control_receipt.get("actionId") != action_id
                or finished_control_receipt.get("status") != "FINISHED"
            ):
                raise RuntimeError("vehicle ACK did not finish the control receipt")

            cancel_client_output, _ = task_client.communicate(timeout=180)
            if cancel_client_output:
                print(cancel_client_output, end="", flush=True)
            if task_client.returncode != 0:
                raise RuntimeError("real RMF cancel task client failed")
            task_client = None
            cancel_result = parse_last_json_object(
                cancel_client_output, "real RMF cancel task client"
            )
            verify_runtime_route_identity(
                cancel_result.get("routePlan") or {}, runtime_identity
            )
            if (
                cancel_result.get("success") is not True
                or cancel_result.get("dispatchStatus")
                not in {"dispatched", "canceled_in_flight"}
                or cancel_result.get("awarded") is not True
                or cancel_result.get("rmfCancelAcknowledged") is not True
                or cancel_result.get("kernelCanceled") is not True
                or cancel_result.get("kernelStatus") != "CANCELED"
                or cancel_result.get("executionComplete") is not False
                or not isinstance(cancel_result.get("lastNodeSequenceId"), int)
                or cancel_result.get("lastNodeSequenceId", -1) < 2
            ):
                raise RuntimeError(
                    "real RMF cancellation did not close both RMF and Kernel: "
                    + json.dumps(cancel_result, ensure_ascii=False)
                )
            if (
                cancel_result.get("taskId") == result.get("taskId")
                or cancel_result.get("kernelRmfTaskId")
                != cancel_result.get("taskId")
            ):
                raise RuntimeError(
                    "consecutive RMF tasks did not keep distinct correlated identities"
                )

            cancel_mqtt_output = stop_and_collect(mqtt_subscriber)
            mqtt_subscriber = None
            instant_mqtt_output = stop_and_collect(instant_action_subscriber)
            instant_action_subscriber = None
            cancel_order_payloads = parse_mqtt_payloads(cancel_mqtt_output)
            instant_action_payloads = parse_mqtt_payloads(instant_mqtt_output)
            cancel_rows = outbox_rows(cancel_order_id)
            verify_runtime_vda_map_ids(cancel_rows, runtime_identity)
            published_cancel_order_rows = [
                row
                for row in cancel_rows
                if row.get("messageType") == "ORDER"
                and row.get("status") == "PUBLISHED"
            ]
            if cancel_order_payloads != [
                row.get("payload") for row in published_cancel_order_rows
            ]:
                raise RuntimeError(
                    "moving cancel ORDER payloads differ from PostgreSQL history"
                )
            verify_cancel_control_row(
                cancel_order_id,
                cancel_control_row,
                action_id,
                instant_action_payloads,
            )
            status, released_vehicle_response = request_json(
                base_url,
                "GET",
                "/api/v1/vehicles/sim_amr_001",
                timeout=5.0,
            )
            assert_status(
                status,
                200,
                released_vehicle_response,
                "fetch vehicle after real RMF cancellation",
            )
            released_vehicle = released_vehicle_response["data"]
            if (
                canceled_order.get("assignedVehicleId") not in {None, ""}
                or released_vehicle.get("status") != "IDLE"
                or released_vehicle.get("currentOrderId") not in {None, ""}
            ):
                raise RuntimeError("real RMF cancellation did not release the vehicle")

            # VDA5050 v3 vehicles retain finished instantActionStates until a
            # clearInstantActions command is processed. Run another real RMF
            # task while the mock still reports the old cancel ACK to prove
            # that historical control state cannot swallow normal navigation.
            post_cancel_order_id = create_transport_order(
                base_url, suffix + "-after-cancel"
            )
            task_client = start_rmf_task_client(post_cancel_order_id, base_url)
            post_cancel_client_output, _ = task_client.communicate(timeout=180)
            if post_cancel_client_output:
                print(post_cancel_client_output, end="", flush=True)
            if task_client.returncode != 0:
                raise RuntimeError("post-cancel real RMF task client failed")
            task_client = None
            post_cancel_result = parse_last_json_object(
                post_cancel_client_output, "post-cancel real RMF task client"
            )
            post_cancel_route = post_cancel_result.get("routePlan", {})
            verify_runtime_route_identity(post_cancel_route, runtime_identity)
            post_cancel_waypoints = post_cancel_route.get("waypoints", [])
            expected_post_cancel_final_sequence = (
                len(post_cancel_waypoints) - 1
            ) * 2
            if (
                post_cancel_result.get("success") is not True
                or post_cancel_result.get("awarded") is not True
                or post_cancel_result.get("dispatchStatus") != "dispatched"
                or post_cancel_result.get("routeComplete") is not True
                or post_cancel_result.get("executionComplete") is not True
                or post_cancel_result.get("kernelComplete") is not True
                or post_cancel_result.get("kernelStatus") != "COMPLETED"
                or post_cancel_result.get("kernelRmfTaskId")
                != post_cancel_result.get("taskId")
                or post_cancel_result.get("lastNodeId") != "N-DROP-01"
                or not post_cancel_waypoints
                or post_cancel_waypoints[0].get("vdaNodeId")
                != cancel_result.get("lastNodeId")
                or post_cancel_result.get("lastNodeSequenceId")
                != expected_post_cancel_final_sequence
            ):
                raise RuntimeError(
                    "post-cancel task did not resume from the exact cancel "
                    "waypoint or historical ACK blocked it: "
                    + json.dumps(post_cancel_result, ensure_ascii=False)
                )
            if post_cancel_result.get("taskId") in {
                result.get("taskId"),
                cancel_result.get("taskId"),
            }:
                raise RuntimeError("post-cancel RMF task reused an earlier task identity")
            post_cancel_order = verify_order(
                base_url, post_cancel_order_id, "COMPLETED"
            )
            post_cancel_rows = outbox_rows(post_cancel_order_id)
            if not post_cancel_rows or any(
                row.get("status") != "PUBLISHED" for row in post_cancel_rows
            ):
                raise RuntimeError("post-cancel RMF task did not publish every ORDER")
            verify_runtime_vda_map_ids(post_cancel_rows, runtime_identity)

            worker_output_parts.append(stop_and_collect(worker_process))
            worker_process = None
            expected_worker_rows = sorted(
                [
                    *rows,
                    *[
                        row
                        for row in pause_rows
                        if row.get("status") == "PUBLISHED"
                    ],
                    *[
                        row
                        for row in cancel_rows
                        if row.get("status") == "PUBLISHED"
                    ],
                    *post_cancel_rows,
                ],
                key=lambda row: int(row["enqueueSequence"]),
            )
            verify_worker_output(
                "\n".join(worker_output_parts), expected_worker_rows
            )

            print(
                json.dumps(
                    {
                        "success": True,
                        "transport": result["transport"],
                        "kernelTransport": result["kernelTransport"],
                        "storageBackend": "postgres",
                        "publishMode": "postgres-outbox",
                        "runtimeMap": runtime_identity,
                        "runtimeMapIdsVerified": True,
                        "mqttBroker": "emqx",
                        "mqttBrokerRestartVerified": True,
                        "mqttTopic": MQTT_ORDER_TOPIC,
                        "mqttBridgeSolePublisher": True,
                        "adapterOrderPublisher": False,
                        "canonicalStateOnly": True,
                        "kernelRestartVerified": True,
                        "navigationIntentReplayVerified": True,
                        "kernelSubmissionReplayVerified": True,
                        "firstSegmentCompletionFenced": True,
                        "permanentStateRejectionRecovered": True,
                        "stateTransactionRollbackVerified": True,
                        "fileOutboxEmpty": True,
                        "durableRmfPauseResumeVerified": True,
                        "activeOrderVehicleScopedPauseResumeVerified": True,
                        "pauseOrderId": pause_order_id,
                        "pauseTaskId": pause_task_id,
                        "pausePlanId": pause_plan_id,
                        "pauseActionId": pause_command["actionId"],
                        "resumeActionId": resume_command["actionId"],
                        "pauseHoldSamples": pause_hold_samples,
                        "pauseHeldNodeSequenceId": paused_order.get(
                            "progress", {}
                        ).get("currentNodeSequenceId"),
                        "pauseKernelStatus": pause_order["status"],
                        "pauseRmfCancelPublishCount": pause_result[
                            "cancelRequestPublishCount"
                        ],
                        "durableRmfCancelVerified": True,
                        "cancelKernelRestartReplayVerified": True,
                        "historicalCancelAckNextTaskVerified": True,
                        "cancelOrderId": cancel_order_id,
                        "cancelActionId": action_id,
                        "cancelMessageId": cancel_message_id,
                        "cancelOutboxStatus": cancel_control_row["status"],
                        "rmfCancelAcknowledged": cancel_result[
                            "rmfCancelAcknowledged"
                        ],
                        "cancelKernelStatus": canceled_order["status"],
                        "postCancelOrderId": post_cancel_order_id,
                        "postCancelTaskId": post_cancel_result["taskId"],
                        "postCancelKernelStatus": post_cancel_order["status"],
                        "postCancelLastNodeSequenceId": post_cancel_result[
                            "lastNodeSequenceId"
                        ],
                        "requestId": result["requestId"],
                        "orderId": result["orderId"],
                        "taskId": result["taskId"],
                        "rmfStatus": result["rmfStatus"],
                        "dispatchStatus": result["dispatchStatus"],
                        "awarded": result["awarded"],
                        "fleetId": result["fleetId"],
                        "robotId": result["robotId"],
                        "routeSource": route["source"],
                        "routeComplete": result["routeComplete"],
                        "executionComplete": result["executionComplete"],
                        "executionEventCount": result["executionEventCount"],
                        "vdaOrderId": result["vdaOrderId"],
                        "outboxUpdateIds": [row["updateId"] for row in rows],
                        "outboxMessageIds": [row["messageId"] for row in rows],
                        "outboxStatuses": [row["status"] for row in rows],
                        "navigationSequences": [
                            intent["navigationSequence"] for intent in intents
                        ],
                        "mqttPayloadCount": len(mqtt_payloads),
                        "lastNodeId": result["lastNodeId"],
                        "lastNodeSequenceId": result["lastNodeSequenceId"],
                        "kernelStatus": restarted_order["status"],
                        "kernelRmfTaskId": restarted_dispatch["dispatch"][
                            "rmfTaskId"
                        ],
                        "kernelRmfPlanId": restarted_dispatch["dispatch"][
                            "rmfPlanId"
                        ],
                        "kernelVdaOrderId": expected_vda_order_id,
                        "completedSteps": live_order.get("progress", {}).get(
                            "completedSteps"
                        ),
                        "waypoints": waypoint_codes,
                        "laneCount": len(route["lanes"]),
                    },
                    ensure_ascii=False,
                )
            )
            smoke_completed = True
        finally:
            stop_and_collect(task_client)
            stop_and_collect(mqtt_subscriber)
            stop_and_collect(instant_action_subscriber)
            stop_and_collect(state_subscriber)
            stop_and_collect(worker_process)
            stop_kernel_service(kernel_process)
            # PostgreSQL needs to be available while the per-run database is
            # removed. Pre-existing EMQX is rejected before the smoke because
            # the reconnect scenario intentionally restarts that broker.
            restore_services = [
                service
                for service in ("postgres", "emqx")
                if service in running_before
                or (service == "postgres" and temporary_database_created)
            ]
            if restore_services:
                try:
                    run(compose("up", "-d", *restore_services), timeout=180)
                    if temporary_database_created:
                        wait_for_postgres_database()
                except (
                    subprocess.CalledProcessError,
                    subprocess.TimeoutExpired,
                    RuntimeError,
                ) as error:
                    output = getattr(error, "stdout", "") or ""
                    if output:
                        print(output, end="", file=sys.stderr)
                    print(
                        "warning: failed to restore compose services before "
                        "real RMF smoke cleanup",
                        file=sys.stderr,
                    )
                    cleanup_errors.append(
                        "failed to restore compose services before cleanup"
                    )
            if temporary_database_created:
                try:
                    run(
                        admin_psql_arguments(
                            "-v",
                            "ON_ERROR_STOP=1",
                            "-c",
                            "SELECT pg_terminate_backend(pid) "
                            "FROM pg_stat_activity "
                            f"WHERE datname = {sql_literal(TARGET_DATABASE)} "
                            "AND pid <> pg_backend_pid();",
                            "-c",
                            f'DROP DATABASE IF EXISTS "{TARGET_DATABASE}";',
                        ),
                        timeout=30,
                    )
                except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                    output = getattr(error, "stdout", "") or ""
                    if output:
                        print(output, end="", file=sys.stderr)
                    print(
                        f"warning: failed to drop temporary database {TARGET_DATABASE}",
                        file=sys.stderr,
                    )
                    cleanup_errors.append(
                        f"failed to drop temporary database {TARGET_DATABASE}"
                    )
            if started_services:
                try:
                    run(
                        docker_compose(
                            "--profile",
                            "emqx",
                            "--profile",
                            "simulation",
                            "stop",
                            *reversed(started_services),
                        ),
                        timeout=120,
                    )
                except (
                    subprocess.CalledProcessError,
                    subprocess.TimeoutExpired,
                ) as error:
                    output = getattr(error, "stdout", "") or ""
                    if output:
                        print(output, end="", file=sys.stderr)
                    cleanup_errors.append(
                        "failed to stop real RMF smoke-owned services"
                    )

    if cleanup_errors:
        raise RuntimeError("; ".join(cleanup_errors))
    if not smoke_completed:
        raise RuntimeError("real RMF smoke completed without a result")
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
    except (RuntimeError, json.JSONDecodeError) as error:
        print(str(error), file=sys.stderr)
        raise SystemExit(1)
