from __future__ import annotations

import json
import os
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

from run_kernel_service_smoke import (
    assert_status,
    build_rmf_submission,
    create_and_dispatch_rmf_order,
    prepare_smoke_vehicle,
    request_json,
    run_postgres_transaction_rollback_smoke,
    wait_for_health,
    wait_for_tcp,
)
from run_simulation_docker_smoke import available_host_port


ROOT = Path(__file__).resolve().parents[1]
MIGRATIONS = (
    "/migrations/001-vda5050-transactional-outbox.sql",
    "/migrations/002-durable-control-commands.sql",
    "/migrations/003-map-compiler.sql",
    "/migrations/004-map-runtime-activation.sql",
    "/migrations/009-durable-pause-resume.sql",
    "/migrations/010-active-order-vehicle-control.sql",
    "/migrations/011-map-runtime-verification-freshness.sql",
)
TARGET_DATABASE = os.environ.get("POSTGRES_DB", "amr_scheduler")


def run(
    command: list[str],
    *,
    env: dict[str, str] | None = None,
    timeout: int = 120,
) -> subprocess.CompletedProcess[str]:
    print("+ " + " ".join(command), flush=True)
    return subprocess.run(
        command,
        cwd=ROOT,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
        check=True,
    )


def compose(*arguments: str) -> list[str]:
    return ["docker", "compose", "--profile", "emqx", *arguments]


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


def wait_for_emqx(timeout_seconds: int = 60) -> None:
    deadline = time.monotonic() + timeout_seconds
    last_output = ""
    while time.monotonic() < deadline:
        try:
            completed = run(
                compose(
                    "exec",
                    "-T",
                    "emqx",
                    "/opt/emqx/bin/emqx",
                    "ctl",
                    "status",
                ),
                timeout=15,
            )
            if completed.stdout:
                print(completed.stdout, end="", flush=True)
            return
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
            last_output = getattr(error, "stdout", "") or ""
            time.sleep(1)
    raise RuntimeError(f"EMQX did not become ready; last output:\n{last_output}")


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


def apply_migrations() -> None:
    for migration in MIGRATIONS:
        completed = run(
            psql_arguments("-v", "ON_ERROR_STOP=1", "-f", migration),
            timeout=60,
        )
        if completed.stdout:
            print(completed.stdout, end="", flush=True)


def psql_scalar(query: str) -> str:
    completed = run(psql_arguments("-Atqc", query), timeout=30)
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


def wait_for_kernel_repository(base_url: str, timeout_seconds: int = 15) -> None:
    deadline = time.monotonic() + timeout_seconds
    while time.monotonic() < deadline:
        try:
            status, _ = request_json(base_url, "GET", "/api/v1/vehicles")
            if status == 200:
                return
        except Exception:  # noqa: BLE001 - expected while libpq resets.
            pass
        time.sleep(0.25)
    raise RuntimeError("Kernel PostgreSQL repository did not reconnect")


def stop_process(process: subprocess.Popen[str] | None) -> None:
    if process is None or process.poll() is not None:
        return
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=5)


def start_kernel_service(
    kernel_env: dict[str, str], base_url: str
) -> subprocess.Popen[str]:
    process = subprocess.Popen(
        [str(ROOT / "build/cpp/amr_kernel_service")],
        cwd=ROOT,
        env=kernel_env,
        text=True,
    )
    try:
        wait_for_health(process, base_url, 15)
    except BaseException:
        stop_process(process)
        raise
    return process


def wait_for_outbox_status(
    message_id: str, expected_status: str, timeout_seconds: int = 15
) -> None:
    deadline = time.monotonic() + timeout_seconds
    while time.monotonic() < deadline:
        value = psql_scalar(
            f"SELECT status FROM vda5050_outbox WHERE id = '{message_id}'::uuid;"
        )
        if value == expected_status:
            return
        time.sleep(0.25)
    raise RuntimeError(
        f"outbox {message_id} did not reach {expected_status} after recovery"
    )


def assert_outbox_row(
    message_id: str, expected_status: str, expected_attempts: int
) -> None:
    value = psql_scalar(
        "SELECT status || '|' || attempt_count::text "
        f"FROM vda5050_outbox WHERE id = '{message_id}'::uuid;"
    )
    expected = f"{expected_status}|{expected_attempts}"
    if value != expected:
        raise SystemExit(
            f"outbox {message_id} was {value!r}, expected {expected!r}"
        )


def outbox_record(message_id: str) -> dict[str, Any]:
    value = psql_scalar(
        "SELECT json_build_object("
        "'messageId', id::text, "
        "'messageType', message_type, "
        "'orderId', vda_order_id, "
        "'orderUpdateId', vda_order_update_id, "
        "'topic', topic, "
        "'payload', payload, "
        "'status', status, "
        "'attemptCount', attempt_count)::text "
        f"FROM vda5050_outbox WHERE id = '{message_id}'::uuid;"
    )
    if not value:
        raise SystemExit(f"outbox {message_id} does not exist")
    return json.loads(value)


def control_record(order_id: str) -> dict[str, Any]:
    value = psql_scalar(
        "SELECT json_build_object("
        "'commandId', control.public_id, "
        "'commandType', control.command_type, "
        "'actionId', control.action_id, "
        "'headerId', control.header_id, "
        "'vdaOrderId', control.vda_order_id, "
        "'vdaOrderUpdateId', control.vda_order_update_id, "
        "'status', control.status, "
        "'failureReason', COALESCE(control.failure_reason, ''))::text "
        "FROM control_commands control "
        "JOIN transport_orders orders ON orders.id = control.order_id "
        f"WHERE orders.public_id = '{order_id}' "
        "AND control.command_type = 'CANCEL_ORDER';"
    )
    if not value:
        raise SystemExit(f"durable cancel control for {order_id} does not exist")
    return json.loads(value)


def order_control_record(order_id: str, command_id: str) -> dict[str, Any]:
    value = psql_scalar(
        "SELECT json_build_object("
        "'commandId', control.public_id, "
        "'commandSequence', control.command_sequence, "
        "'commandType', control.command_type, "
        "'requestScope', control.request_scope, "
        "'actionId', control.action_id, "
        "'headerId', control.header_id, "
        "'vdaOrderId', control.vda_order_id, "
        "'vdaOrderUpdateId', control.vda_order_update_id, "
        "'idempotencyKey', control.idempotency_key, "
        "'requestSha256', control.request_sha256, "
        "'reason', COALESCE(control.reason, ''), "
        "'status', control.status, "
        "'failureReason', COALESCE(control.failure_reason, ''), "
        "'restoreOrderStatus', control.restore_order_status, "
        "'restoreCurrentStep', control.restore_current_step, "
        "'restoreVehicleStatus', control.restore_vehicle_status)::text "
        "FROM control_commands control "
        "JOIN transport_orders orders ON orders.id = control.order_id "
        f"WHERE orders.public_id = '{order_id}' "
        f"AND control.public_id = '{command_id}';"
    )
    if not value:
        raise SystemExit(
            f"durable order control {command_id} for {order_id} does not exist"
        )
    return json.loads(value)


def fetch_order(base_url: str, order_id: str) -> dict[str, Any]:
    status, response = request_json(
        base_url, "GET", f"/api/v1/transport-orders/{order_id}"
    )
    assert_status(status, 200, response, "fetch durable cancel order")
    return response["data"]


def fetch_vehicle(base_url: str, vehicle_id: str = "sim_amr_001") -> dict[str, Any]:
    status, response = request_json(
        base_url, "GET", f"/api/v1/vehicles/{vehicle_id}"
    )
    assert_status(status, 200, response, "fetch durable cancel vehicle")
    return response["data"]


def request_order_control(
    base_url: str,
    order_id: str,
    action: str,
    idempotency_key: str,
    reason: str,
    expected_status: int,
) -> dict[str, Any]:
    status, response = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{order_id}/{action}",
        {"reason": reason},
        extra_headers={"Idempotency-Key": idempotency_key},
    )
    assert_status(
        status,
        expected_status,
        response,
        f"request durable order {action}",
    )
    return response


def request_vehicle_control(
    base_url: str,
    vehicle_id: str,
    action: str,
    idempotency_key: str,
    reason: str,
    expected_status: int,
) -> dict[str, Any]:
    status, response = request_json(
        base_url,
        "POST",
        f"/api/v1/vehicles/{vehicle_id}/{action}",
        {"reason": reason},
        extra_headers={"Idempotency-Key": idempotency_key},
    )
    assert_status(
        status,
        expected_status,
        response,
        f"request durable vehicle {action}",
    )
    return response


def assert_order_control_request(
    response: dict[str, Any],
    *,
    order_id: str,
    expected_order_status: str,
    expected_command_type: str,
    expected_action_type: str,
    expected_target_paused: bool,
    expected_replay: bool,
    expected_request_scope: str = "ORDER",
    expected_message_id: str | None = None,
    expected_command_id: str | None = None,
) -> tuple[str, str, str, int, int, str]:
    data = response.get("data", {})
    order = data.get("order", {})
    command = data.get("command", {})
    publish = data.get("publish", {})
    message_id = str(publish.get("messageId") or "")
    command_id = str(command.get("commandId") or "")
    action_id = str(command.get("actionId") or "")
    topic = str(publish.get("topic") or publish.get("target") or "")
    if (
        order.get("orderId") != order_id
        or order.get("status") != expected_order_status
        or order.get("assignedVehicleId") != "sim_amr_001"
        or command.get("commandType") != expected_command_type
        or command.get("requestScope") != expected_request_scope
        or command.get("actionType") != expected_action_type
        or command.get("targetPaused") is not expected_target_paused
        or command.get("status") != "REQUESTED"
        or command.get("vehicleId") != "sim_amr_001"
        or data.get("vehicleAckPhase") != "PENDING"
    ):
        raise SystemExit(
            "order control response violates the durable request contract: "
            + json.dumps(data, ensure_ascii=False)
        )
    if (
        publish.get("mode") != "postgres-outbox"
        or publish.get("deliveryPhase")
        not in {"PENDING", "IN_FLIGHT", "PUBLISHED"}
        or not message_id
        or not command_id
        or not action_id
        or not topic.endswith("/instantActions")
    ):
        raise SystemExit(
            "order control response has no durable instantAction receipt: "
            + json.dumps(data, ensure_ascii=False)
        )
    if data.get("idempotentReplay") is not expected_replay:
        raise SystemExit("order control response returned the wrong replay flag")
    if expected_message_id is not None and message_id != expected_message_id:
        raise SystemExit("order control replay changed the durable message identity")
    if expected_command_id is not None and command_id != expected_command_id:
        raise SystemExit("order control replay changed the command identity")
    return (
        message_id,
        command_id,
        action_id,
        int(command.get("commandSequence", 0)),
        int(command.get("headerId", 0)),
        topic,
    )


def pause_control_ack_payload(
    order_id: str,
    order_update_id: int,
    action_id: str,
    action_type: str,
    action_status: str,
    *,
    paused: bool | None,
) -> dict[str, Any]:
    payload: dict[str, Any] = {
        "headerId": 800000 + order_update_id,
        "timestamp": "1970-01-01T00:00:02Z",
        "version": "3.0.0",
        "manufacturer": "demo",
        "serialNumber": "sim-001",
        "orderId": f"vda_{order_id}",
        "orderUpdateId": order_update_id,
        "lastNodeId": "N-PICK-01",
        "lastNodeSequenceId": 2,
        "nodeStates": [],
        "edgeStates": [],
        "instantActionStates": [
            {
                "actionId": action_id,
                "actionType": action_type,
                "actionStatus": action_status,
            }
        ],
        "errors": [],
    }
    if paused is not None:
        payload["paused"] = paused
    return payload


def post_pause_control_ack(
    base_url: str,
    payload: dict[str, Any],
    *,
    expected_http_status: int,
    step: str,
) -> dict[str, Any]:
    status, response = request_json(
        base_url,
        "POST",
        "/internal/v1/vda5050/state",
        payload,
    )
    assert_status(status, expected_http_status, response, step)
    return response


def request_cancel(base_url: str, order_id: str) -> dict[str, Any]:
    status, response = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{order_id}/cancel",
        {"reason": "transactional outbox durable cancel smoke"},
    )
    assert_status(status, 202, response, "request durable order cancellation")
    data = response.get("data", {})
    if not isinstance(data, dict):
        raise SystemExit("durable cancel response data is not an object")
    return data


def assert_cancel_request(
    data: dict[str, Any],
    *,
    order_id: str,
    expected_replay: bool,
    expected_message_id: str | None = None,
    expected_action_id: str | None = None,
) -> tuple[str, str, str]:
    order = data.get("order", {})
    publish = data.get("publish", {})
    action_id = str(data.get("actionId") or "")
    message_id = str(publish.get("messageId") or "")
    topic = str(publish.get("topic") or publish.get("target") or "")
    if (
        order.get("orderId") != order_id
        or order.get("status") != "CANCEL_REQUESTED"
        or order.get("assignedVehicleId") != "sim_amr_001"
    ):
        raise SystemExit(
            "cancel request released or corrupted the active assignment: "
            + json.dumps(order, ensure_ascii=False)
        )
    if (
        publish.get("mode") != "postgres-outbox"
        or publish.get("deliveryPhase") not in {"PENDING", "IN_FLIGHT", "PUBLISHED"}
        or not message_id
        or not topic.endswith("/instantActions")
        or not action_id
    ):
        raise SystemExit(
            "cancel request did not return a durable instantAction receipt: "
            + json.dumps(data, ensure_ascii=False)
        )
    if data.get("idempotentReplay") is not expected_replay:
        raise SystemExit("cancel request returned the wrong idempotentReplay flag")
    if expected_message_id is not None and message_id != expected_message_id:
        raise SystemExit("cancel replay allocated a different durable messageId")
    if expected_action_id is not None and action_id != expected_action_id:
        raise SystemExit("cancel replay allocated a different actionId")
    return message_id, action_id, topic


def assert_immediate_cancel(
    data: dict[str, Any],
    *,
    order_id: str,
    expected_replay: bool,
    expected_action_id: str | None = None,
) -> str:
    order = data.get("order", {})
    action_id = str(data.get("actionId") or "")
    if (
        order.get("orderId") != order_id
        or order.get("status") != "CANCELED"
        or order.get("assignedVehicleId") not in {None, ""}
        or data.get("publish") not in (None, "")
        or not action_id
    ):
        raise SystemExit(
            "safe immediate cancel returned an invalid durable result: "
            + json.dumps(data, ensure_ascii=False)
        )
    if data.get("idempotentReplay") is not expected_replay:
        raise SystemExit("immediate cancel returned the wrong replay flag")
    if expected_action_id is not None and action_id != expected_action_id:
        raise SystemExit("immediate cancel replay changed the actionId")
    return action_id


def cancel_ack_payload(
    order_id: str,
    order_update_id: int,
    action_id: str,
    action_status: str,
    *,
    manufacturer: str = "demo",
    serial_number: str = "sim-001",
) -> dict[str, Any]:
    return {
        "headerId": 900000 + order_update_id,
        "timestamp": "1970-01-01T00:00:02Z",
        "version": "3.0.0",
        "manufacturer": manufacturer,
        "serialNumber": serial_number,
        "orderId": f"vda_{order_id}",
        "orderUpdateId": order_update_id,
        "lastNodeId": "N-PICK-01",
        "lastNodeSequenceId": 2,
        "nodeStates": [],
        "edgeStates": [],
        "instantActionStates": [
            {
                "actionId": action_id,
                "actionType": "cancelOrder",
                "actionStatus": action_status,
            }
        ],
        "errors": [],
    }


def post_cancel_ack(
    base_url: str,
    payload: dict[str, Any],
    *,
    expected_http_status: int,
    step: str,
) -> dict[str, Any]:
    status, response = request_json(
        base_url,
        "POST",
        "/internal/v1/vda5050/state",
        payload,
    )
    assert_status(status, expected_http_status, response, step)
    return response


def assert_cancel_assignment_held(
    base_url: str, order_id: str, expected_status: str = "CANCEL_REQUESTED"
) -> None:
    order = fetch_order(base_url, order_id)
    vehicle = fetch_vehicle(base_url)
    if (
        order.get("status") != expected_status
        or order.get("assignedVehicleId") != "sim_amr_001"
        or vehicle.get("currentOrderId") != order_id
        or vehicle.get("status") == "IDLE"
    ):
        raise SystemExit(
            "non-matching cancel acknowledgement released the assignment"
        )


def assert_unresolved_cancel_mutations_fenced(
    base_url: str,
    order_id: str,
    expected_status: str,
    expected_control: dict[str, Any],
) -> None:
    status, order_pause = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{order_id}/pause",
        {"reason": "unresolved cancel must win"},
        extra_headers={
            "Idempotency-Key": "cancel-fence-pause-" + order_id
        },
    )
    assert_status(status, 409, order_pause, "fence order pause during cancel")
    expected_pause_code = (
        "ORDER_CONTROL_IN_PROGRESS"
        if expected_status == "CANCEL_REQUESTED"
        else "ORDER_PAUSE_NOT_ALLOWED"
    )
    if order_pause.get("error", {}).get("code") != expected_pause_code:
        raise SystemExit("canceling order pause returned the wrong error code")

    order_before_vehicle_pause = fetch_order(base_url, order_id)
    vehicle_before_vehicle_pause = fetch_vehicle(base_url)
    control_before_vehicle_pause = control_record(order_id)
    control_count_before_vehicle_pause = psql_scalar(
        "SELECT count(*) FROM control_commands control "
        "JOIN transport_orders orders ON orders.id = control.order_id "
        f"WHERE orders.public_id = '{order_id}';"
    )
    outbox_count_before_vehicle_pause = psql_scalar(
        "SELECT count(*) FROM vda5050_outbox outbox "
        "JOIN transport_orders orders ON orders.id = outbox.order_id "
        f"WHERE orders.public_id = '{order_id}';"
    )
    status, vehicle_pause = request_json(
        base_url,
        "POST",
        "/api/v1/vehicles/sim_amr_001/pause",
        {"reason": "unresolved cancel must win"},
        extra_headers={
            "Idempotency-Key": "cancel-fence-vehicle-pause-" + order_id
        },
    )
    assert_status(status, 409, vehicle_pause, "fence vehicle pause during cancel")
    expected_vehicle_pause_code = (
        "VEHICLE_CONTROL_IN_PROGRESS"
        if expected_status == "CANCEL_REQUESTED"
        else "VEHICLE_PAUSE_NOT_ALLOWED"
    )
    if vehicle_pause.get("error", {}).get("code") != expected_vehicle_pause_code:
        raise SystemExit("canceling vehicle pause returned the wrong error code")
    if (
        fetch_order(base_url, order_id) != order_before_vehicle_pause
        or fetch_vehicle(base_url) != vehicle_before_vehicle_pause
        or control_record(order_id) != control_before_vehicle_pause
        or psql_scalar(
            "SELECT count(*) FROM control_commands control "
            "JOIN transport_orders orders ON orders.id = control.order_id "
            f"WHERE orders.public_id = '{order_id}';"
        )
        != control_count_before_vehicle_pause
        or psql_scalar(
            "SELECT count(*) FROM vda5050_outbox outbox "
            "JOIN transport_orders orders ON orders.id = outbox.order_id "
            f"WHERE orders.public_id = '{order_id}';"
        )
        != outbox_count_before_vehicle_pause
    ):
        raise SystemExit("rejected vehicle pause changed durable cancel state")

    status, release = request_json(
        base_url,
        "POST",
        "/api/v1/vehicles/sim_amr_001/release",
        {},
    )
    assert_status(status, 202, release, "fence manual release during cancel")
    if (
        release.get("data", {}).get("currentOrderId") != order_id
        or release.get("data", {}).get("status") == "IDLE"
    ):
        raise SystemExit("manual release bypassed the unresolved cancel")

    status, reassign = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{order_id}/reassign",
        {"vehicleId": "sim_amr_002"},
    )
    assert_status(status, 409, reassign, "fence reassignment during cancel")
    if reassign.get("error", {}).get("code") != "ORDER_REASSIGN_NOT_ALLOWED":
        raise SystemExit("canceling reassignment returned the wrong error code")

    assert_cancel_assignment_held(base_url, order_id, expected_status)
    if control_record(order_id) != expected_control:
        raise SystemExit("unrelated mutation changed the unresolved control receipt")


def worker_once(
    worker_env: dict[str, str], *arguments: str
) -> dict[str, Any]:
    completed = run(
        [str(ROOT / "build/cpp/amr_vda5050_outbox_worker"), *arguments],
        env=worker_env,
        timeout=30,
    )
    lines = [line for line in completed.stdout.splitlines() if line.strip()]
    if not lines:
        raise SystemExit("outbox worker returned no JSON result")
    result = json.loads(lines[-1])
    print(json.dumps(result, ensure_ascii=False), flush=True)
    return result


def publish_and_receive(
    worker_env: dict[str, str], topic: str
) -> tuple[dict[str, Any], dict[str, Any]]:
    subscriber = subprocess.Popen(
        [
            "mosquitto_sub",
            "-h",
            worker_env["AMR_MQTT_HOST"],
            "-p",
            worker_env["AMR_MQTT_PORT"],
            "-q",
            "1",
            "-t",
            topic,
            "-C",
            "1",
            "-W",
            "10",
        ],
        cwd=ROOT,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        time.sleep(0.2)
        worker_result = worker_once(worker_env, "--once")
        payload, stderr = subscriber.communicate(timeout=12)
    finally:
        if subscriber.poll() is None:
            subscriber.terminate()
            subscriber.wait(timeout=5)
    if subscriber.returncode != 0:
        raise SystemExit(f"MQTT subscriber failed: {stderr}")
    return worker_result, json.loads(payload)


def complete_order(base_url: str, order_id: str, order_update_id: int = 1) -> None:
    status, applied = request_json(
        base_url,
        "POST",
        "/internal/v1/vda5050/state",
        {
            "manufacturer": "demo",
            "serialNumber": "sim-001",
            "orderId": f"vda_{order_id}",
            "orderUpdateId": order_update_id,
            "lastNodeId": "N-DROP-01",
            "lastNodeSequenceId": 8,
            "errors": [],
        },
    )
    assert_status(status, 202, applied, "complete transactional outbox order")
    if applied["data"]["order"].get("status") != "COMPLETED":
        raise SystemExit("transactional outbox order did not complete")


def prepare_additional_vehicle(base_url: str, vehicle_id: str) -> None:
    status, fetched = request_json(
        base_url, "GET", f"/api/v1/vehicles/{vehicle_id}"
    )
    assert_status(status, 200, fetched, "fetch reassignment vehicle")
    current_order_id = str(fetched["data"].get("currentOrderId") or "")
    if current_order_id:
        cancel_status, canceled = request_json(
            base_url,
            "POST",
            f"/api/v1/transport-orders/{current_order_id}/cancel",
            {},
        )
        if cancel_status not in {202, 404}:
            raise SystemExit(
                "failed to cancel stale reassignment order: "
                + json.dumps(canceled, ensure_ascii=False)
            )
    status, released = request_json(
        base_url, "POST", f"/api/v1/vehicles/{vehicle_id}/release", {}
    )
    assert_status(status, 202, released, "release reassignment vehicle")
    if (
        released["data"].get("status") != "IDLE"
        or released["data"].get("connectionStatus") != "ONLINE"
    ):
        raise SystemExit("reassignment vehicle is not available")


def create_queued_order(
    base_url: str,
    external_order_id: str,
    priority: int,
    *,
    assert_pending: bool = True,
) -> tuple[str, dict[str, Any], str, str, str]:
    order_id, response, task_id, plan_id = create_and_dispatch_rmf_order(
        base_url, external_order_id, priority
    )
    publish = response["data"].get("publish", {})
    message_id = str(publish.get("messageId") or "")
    if (
        publish.get("mode") != "postgres-outbox"
        or publish.get("deliveryPhase") != "PENDING"
        or not message_id
    ):
        raise SystemExit(
            "Kernel did not return a durable PENDING outbox receipt: "
            + json.dumps(publish, ensure_ascii=False)
        )
    topic = str(publish.get("topic") or "")
    if assert_pending:
        assert_outbox_row(message_id, "PENDING", 0)
    return order_id, response, task_id, plan_id, message_id


def run_uncertain_order_cancel_acceptance(
    base_url: str, worker_env: dict[str, str], suffix: str
) -> dict[str, Any]:
    order_id, response, _, _, message_id = create_queued_order(
        base_url, "WMS-TX-CANCEL-UNCERTAIN-" + suffix, 97
    )
    failed_worker_env = worker_env.copy()
    failed_worker_env["VDA5050_OUTBOX_MAX_ATTEMPTS"] = "1"

    run(compose("stop", "emqx"), timeout=60)
    try:
        failed = worker_once(failed_worker_env, "--once")
        if (
            failed.get("status") != "FAILED"
            or failed.get("message", {}).get("messageId") != message_id
        ):
            raise SystemExit("ambiguous ORDER delivery did not enter FAILED")
        assert_outbox_row(message_id, "FAILED", 1)

        status, blocked_failed = request_json(
            base_url,
            "POST",
            f"/api/v1/transport-orders/{order_id}/cancel",
            {"reason": "fence an attempted failed ORDER"},
        )
        assert_status(status, 409, blocked_failed, "fence failed ORDER cancel")
        if (
            blocked_failed.get("error", {}).get("code")
            != "VDA5050_OUTBOX_DELIVERY_UNCERTAIN"
        ):
            raise SystemExit("failed ORDER cancel returned the wrong error code")
        assert_cancel_assignment_held(base_url, order_id, "ASSIGNED")

        requeued = worker_once(failed_worker_env, "--requeue", message_id)
        if (
            requeued.get("status") != "PENDING"
            or int(requeued.get("attemptCount", -1)) != 0
        ):
            raise SystemExit("FAILED ORDER was not requeued with a fresh retry budget")
        if psql_scalar(
            "SELECT COALESCE(last_error, '') FROM vda5050_outbox "
            f"WHERE id = '{message_id}'::uuid;"
        ) == "":
            raise SystemExit("requeue erased the durable ambiguous-delivery evidence")

        status, blocked_requeued = request_json(
            base_url,
            "POST",
            f"/api/v1/transport-orders/{order_id}/cancel",
            {"reason": "fence a requeued attempted ORDER"},
        )
        assert_status(
            status, 409, blocked_requeued, "fence requeued attempted ORDER cancel"
        )
        if (
            blocked_requeued.get("error", {}).get("code")
            != "VDA5050_OUTBOX_DELIVERY_UNCERTAIN"
        ):
            raise SystemExit("requeued ORDER cancel returned the wrong error code")
        assert_cancel_assignment_held(base_url, order_id, "ASSIGNED")
        if psql_scalar(
            "SELECT count(*) FROM control_commands control "
            "JOIN transport_orders orders ON orders.id = control.order_id "
            f"WHERE orders.public_id = '{order_id}';"
        ) != "0":
            raise SystemExit("rejected ambiguous cancel leaked a control command")
    finally:
        run(compose("up", "-d", "emqx"), timeout=120)
        wait_for_emqx()

    published, mqtt_payload = publish_and_receive(
        worker_env, response["data"]["publish"]["topic"]
    )
    if (
        published.get("status") != "PUBLISHED"
        or mqtt_payload.get("orderId") != f"vda_{order_id}"
    ):
        raise SystemExit("requeued ambiguous ORDER did not recover safely")
    assert_outbox_row(message_id, "PUBLISHED", 1)
    complete_order(base_url, order_id)
    return {
        "orderId": order_id,
        "messageId": message_id,
        "failedAttemptFenced": True,
        "requeuedAttemptFenced": True,
    }


def run_terminal_ack_settlement_acceptance(
    base_url: str, worker_env: dict[str, str], suffix: str
) -> dict[str, Any]:
    order_id, response, _, _, order_message_id = create_queued_order(
        base_url, "WMS-TX-CANCEL-ACK-SETTLE-" + suffix, 96
    )
    order_publish, _ = publish_and_receive(
        worker_env, response["data"]["publish"]["topic"]
    )
    if order_publish.get("status") != "PUBLISHED":
        raise SystemExit("ACK settlement setup ORDER was not published")
    assert_outbox_row(order_message_id, "PUBLISHED", 1)

    cancel = request_cancel(base_url, order_id)
    message_id, action_id, _ = assert_cancel_request(
        cancel, order_id=order_id, expected_replay=False
    )
    row = outbox_record(message_id)
    claim_env = worker_env.copy()
    claim_env["VDA5050_OUTBOX_WORKER_ID"] = "cancel-ack-settlement-owner"
    claimed = worker_once(claim_env, "--claim-only")
    if (
        claimed.get("status") != "IN_FLIGHT"
        or claimed.get("messageId") != message_id
    ):
        raise SystemExit("ACK settlement did not claim the control delivery")

    finished = cancel_ack_payload(
        order_id, int(row["orderUpdateId"]), action_id, "FINISHED"
    )
    # VDA5050 v3 makes instantActionState.actionType optional. Exercise the
    # standards-compliant minimal ACK instead of relying on the convenience
    # field emitted by our mock vehicle.
    finished["instantActionStates"][0].pop("actionType")
    post_cancel_ack(
        base_url,
        finished,
        expected_http_status=202,
        step="settle in-flight control from terminal vehicle ACK",
    )
    assert_outbox_row(message_id, "SUPERSEDED", 1)
    ownership = psql_scalar(
        "SELECT COALESCE(claimed_by, '') || '|' || "
        "COALESCE(claim_token::text, '') || '|' || "
        "COALESCE(lease_expires_at::text, '') "
        f"FROM vda5050_outbox WHERE id = '{message_id}'::uuid;"
    )
    if ownership != "||":
        raise SystemExit("terminal ACK did not clear stale control ownership")
    if worker_once(worker_env, "--once").get("status") != "NO_MESSAGE":
        raise SystemExit("settled control delivery was published after terminal ACK")

    status, offline = request_json(
        base_url,
        "POST",
        "/internal/v1/vda5050/connection",
        {
            "manufacturer": "demo",
            "serialNumber": "sim-001",
            "connectionState": "CONNECTIONBROKEN",
        },
    )
    assert_status(status, 202, offline, "mark canceled vehicle offline")
    post_cancel_ack(
        base_url,
        finished,
        expected_http_status=202,
        step="replay terminal ACK after reconnect",
    )
    replayed_vehicle = fetch_vehicle(base_url)
    if (
        replayed_vehicle.get("connectionStatus") != "ONLINE"
        or replayed_vehicle.get("status") != "IDLE"
        or replayed_vehicle.get("currentOrderId") not in {None, ""}
    ):
        raise SystemExit("terminal cancel replay did not reconnect safely")

    next_order, next_response, _, _, next_message_id = create_queued_order(
        base_url, "WMS-TX-CANCEL-ACK-SETTLE-NEXT-" + suffix, 95
    )
    next_publish, _ = publish_and_receive(
        worker_env, next_response["data"]["publish"]["topic"]
    )
    if next_publish.get("status") != "PUBLISHED":
        raise SystemExit("settled control delivery still blocked the next ORDER")
    complete_order(
        base_url,
        next_order,
        int(outbox_record(next_message_id)["orderUpdateId"]),
    )
    return {
        "orderId": order_id,
        "messageId": message_id,
        "settledStatus": "SUPERSEDED",
        "terminalReplayReconnected": True,
        "nextOrderUnblocked": True,
    }


def run_durable_pause_resume_acceptance(
    base_url: str,
    kernel_env: dict[str, str],
    worker_env: dict[str, str],
    service: subprocess.Popen[str],
    suffix: str,
) -> tuple[subprocess.Popen[str], dict[str, Any]]:
    idle_rejection = request_vehicle_control(
        base_url,
        "sim_amr_001",
        "pause",
        "idle-vehicle-pause-" + suffix,
        "idle vehicle must not create an implicit control session",
        409,
    )
    if (
        idle_rejection.get("error", {}).get("code")
        != "VEHICLE_CONTROL_NO_ACTIVE_ORDER"
    ):
        raise SystemExit("idle vehicle pause returned the wrong durable error")

    local_order_id, _, _, _, local_order_message_id = create_queued_order(
        base_url, "WMS-TX-UNATTEMPTED-PAUSE-CANCEL-" + suffix, 99
    )
    local_pause = request_order_control(
        base_url,
        local_order_id,
        "pause",
        "pause-before-local-cancel-" + suffix,
        "pause before an unpublished order is canceled",
        202,
    )
    (
        local_pause_message_id,
        local_pause_command_id,
        _,
        _,
        _,
        _,
    ) = assert_order_control_request(
        local_pause,
        order_id=local_order_id,
        expected_order_status="PAUSE_REQUESTED",
        expected_command_type="START_PAUSE",
        expected_action_type="startPause",
        expected_target_paused=True,
        expected_replay=False,
    )
    status, local_cancel = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{local_order_id}/cancel",
        {"reason": "cancel before order or pause delivery"},
    )
    assert_status(status, 202, local_cancel, "cancel unattempted pause delivery")
    local_cancel_data = local_cancel.get("data", {})
    if (
        local_cancel_data.get("order", {}).get("status") != "CANCELED"
        or local_cancel_data.get("publish") is not None
        or fetch_vehicle(base_url).get("status") != "IDLE"
    ):
        raise SystemExit(
            "local cancel did not finish before any vehicle delivery: "
            + json.dumps(local_cancel_data, ensure_ascii=False)
        )
    assert_outbox_row(local_order_message_id, "SUPERSEDED", 0)
    assert_outbox_row(local_pause_message_id, "SUPERSEDED", 0)
    local_pause_record = order_control_record(
        local_order_id, local_pause_command_id
    )
    local_cancel_record = control_record(local_order_id)
    if (
        local_pause_record.get("status") != "SUPERSEDED"
        or local_pause_record.get("failureReason") != "SUPERSEDED_BY_CANCEL"
        or local_cancel_record.get("status") != "FINISHED"
        or worker_once(worker_env, "--once").get("status") != "NO_MESSAGE"
    ):
        raise SystemExit(
            "unattempted pause was not safely withdrawn before local cancel"
        )

    order_id, response, _, _, order_message_id = create_queued_order(
        base_url, "WMS-TX-DURABLE-PAUSE-" + suffix, 98
    )
    order_publish, mqtt_order = publish_and_receive(
        worker_env, response["data"]["publish"]["topic"]
    )
    if (
        order_publish.get("status") != "PUBLISHED"
        or mqtt_order.get("orderId") != f"vda_{order_id}"
    ):
        raise SystemExit("durable pause setup ORDER was not published")
    assert_outbox_row(order_message_id, "PUBLISHED", 1)

    original_order = fetch_order(base_url, order_id)
    original_vehicle = fetch_vehicle(base_url)
    restore_step = str(
        original_order.get("progress", {}).get("currentStep") or ""
    )
    if (
        original_order.get("status") != "ASSIGNED"
        or original_order.get("assignedVehicleId") != "sim_amr_001"
        or original_vehicle.get("status") != "EXECUTING"
        or original_vehicle.get("currentOrderId") != order_id
    ):
        raise SystemExit("durable pause setup did not retain active ownership")

    pause_key = "pause-cycle-1-" + suffix
    pause_reason = "inspect aisle before continuing"
    pause_response = request_vehicle_control(
        base_url, "sim_amr_001", "pause", pause_key, pause_reason, 202
    )
    (
        pause_message_id,
        pause_command_id,
        pause_action_id,
        pause_sequence,
        pause_header_id,
        pause_topic,
    ) = assert_order_control_request(
        pause_response,
        order_id=order_id,
        expected_order_status="PAUSE_REQUESTED",
        expected_command_type="START_PAUSE",
        expected_action_type="startPause",
        expected_target_paused=True,
        expected_replay=False,
        expected_request_scope="VEHICLE",
    )
    pause_row = outbox_record(pause_message_id)
    pause_control = order_control_record(order_id, pause_command_id)
    pause_actions = pause_row.get("payload", {}).get("actions", [])
    if (
        pause_sequence != 1
        or pause_header_id <= 0
        or pause_row.get("messageType") != "INSTANT_ACTION"
        or pause_row.get("status") != "PENDING"
        or pause_control.get("status") != "REQUESTED"
        or pause_control.get("requestScope") != "VEHICLE"
        or pause_control.get("reason") != pause_reason
        or pause_control.get("restoreOrderStatus") != "ASSIGNED"
        or pause_control.get("restoreCurrentStep") != restore_step
        or pause_control.get("restoreVehicleStatus") != "EXECUTING"
        or len(pause_actions) != 1
        or pause_actions[0].get("actionType") != "startPause"
        or pause_actions[0].get("actionId") != pause_action_id
        or pause_actions[0].get("blockingType") != "NONE"
        or "actionParameters" in pause_actions[0]
    ):
        raise SystemExit(
            "startPause durable row violates the VDA5050 contract: "
            + json.dumps(
                {"outbox": pause_row, "control": pause_control},
                ensure_ascii=False,
            )
        )

    # Exact replay after a Kernel restart must recover every durable identity.
    stop_process(service)
    service = start_kernel_service(kernel_env, base_url)
    pause_replay = request_vehicle_control(
        base_url, "sim_amr_001", "pause", pause_key, pause_reason, 200
    )
    assert_order_control_request(
        pause_replay,
        order_id=order_id,
        expected_order_status="PAUSE_REQUESTED",
        expected_command_type="START_PAUSE",
        expected_action_type="startPause",
        expected_target_paused=True,
        expected_replay=True,
        expected_request_scope="VEHICLE",
        expected_message_id=pause_message_id,
        expected_command_id=pause_command_id,
    )
    if outbox_record(pause_message_id) != pause_row:
        raise SystemExit("pause replay changed the immutable outbox payload")
    conflict = request_vehicle_control(
        base_url,
        "sim_amr_001",
        "pause",
        pause_key,
        pause_reason + " changed",
        409,
    )
    if conflict.get("error", {}).get("code") != "IDEMPOTENCY_KEY_CONFLICT":
        raise SystemExit("pause idempotency drift returned the wrong error code")
    status, command_snapshot = request_json(
        base_url,
        "GET",
        f"/api/v1/transport-orders/{order_id}/control-commands/{pause_command_id}",
    )
    assert_status(status, 200, command_snapshot, "fetch startPause command")
    if (
        command_snapshot.get("data", {}).get("command", {}).get("actionId")
        != pause_action_id
        or command_snapshot.get("data", {}).get("vehicleAckPhase") != "PENDING"
    ):
        raise SystemExit("pause command query did not return its durable identity")

    pause_publish, mqtt_pause = publish_and_receive(worker_env, pause_topic)
    if (
        pause_publish.get("status") != "PUBLISHED"
        or mqtt_pause != pause_row.get("payload")
    ):
        raise SystemExit("MQTT startPause differs from immutable PostgreSQL data")
    assert_outbox_row(pause_message_id, "PUBLISHED", 1)
    if fetch_order(base_url, order_id).get("status") != "PAUSE_REQUESTED":
        raise SystemExit("broker PUBACK was mistaken for a vehicle pause ACK")

    order_update_id = int(pause_row["orderUpdateId"])
    post_pause_control_ack(
        base_url,
        pause_control_ack_payload(
            order_id,
            order_update_id,
            pause_action_id,
            "startPause",
            "RUNNING",
            paused=False,
        ),
        expected_http_status=202,
        step="apply non-terminal startPause state",
    )
    if fetch_order(base_url, order_id).get("status") != "PAUSE_REQUESTED":
        raise SystemExit("RUNNING startPause completed the aggregate early")
    for linked_paused in (None, False):
        inconsistent = post_pause_control_ack(
            base_url,
            pause_control_ack_payload(
                order_id,
                order_update_id,
                pause_action_id,
                "startPause",
                "FINISHED",
                paused=linked_paused,
            ),
            expected_http_status=409,
            step="fence inconsistent terminal startPause state",
        )
        if (
            inconsistent.get("error", {}).get("code")
            != "VDA5050_CONTROL_ACK_INCONSISTENT"
        ):
            raise SystemExit("inconsistent startPause returned the wrong code")
        if fetch_order(base_url, order_id).get("status") != "PAUSE_REQUESTED":
            raise SystemExit("inconsistent startPause changed the aggregate")

    post_pause_control_ack(
        base_url,
        pause_control_ack_payload(
            order_id,
            order_update_id,
            pause_action_id,
            "startPause",
            "FINISHED",
            paused=True,
        ),
        expected_http_status=202,
        step="finish durable startPause",
    )
    paused_order = fetch_order(base_url, order_id)
    paused_vehicle = fetch_vehicle(base_url)
    if (
        paused_order.get("status") != "PAUSED"
        or paused_order.get("assignedVehicleId") != "sim_amr_001"
        or paused_vehicle.get("status") != "PAUSED"
        or paused_vehicle.get("currentOrderId") != order_id
        or order_control_record(order_id, pause_command_id).get("status")
        != "FINISHED"
    ):
        raise SystemExit("FINISHED startPause did not preserve paused ownership")

    resume_response = request_vehicle_control(
        base_url,
        "sim_amr_001",
        "resume",
        "resume-cycle-1-" + suffix,
        "aisle inspection completed",
        202,
    )
    (
        resume_message_id,
        resume_command_id,
        resume_action_id,
        resume_sequence,
        resume_header_id,
        resume_topic,
    ) = assert_order_control_request(
        resume_response,
        order_id=order_id,
        expected_order_status="RESUME_REQUESTED",
        expected_command_type="STOP_PAUSE",
        expected_action_type="stopPause",
        expected_target_paused=False,
        expected_replay=False,
        expected_request_scope="VEHICLE",
    )
    resume_row = outbox_record(resume_message_id)
    resume_actions = resume_row.get("payload", {}).get("actions", [])
    if (
        resume_sequence != pause_sequence + 1
        or resume_header_id <= pause_header_id
        or len(resume_actions) != 1
        or resume_actions[0].get("actionType") != "stopPause"
        or resume_actions[0].get("actionId") != resume_action_id
        or resume_actions[0].get("blockingType") != "NONE"
        or "actionParameters" in resume_actions[0]
    ):
        raise SystemExit("stopPause payload or identity violates the contract")
    resume_publish, mqtt_resume = publish_and_receive(worker_env, resume_topic)
    if (
        resume_publish.get("status") != "PUBLISHED"
        or mqtt_resume != resume_row.get("payload")
    ):
        raise SystemExit("MQTT stopPause differs from immutable PostgreSQL data")
    if (
        fetch_order(base_url, order_id).get("status") != "RESUME_REQUESTED"
        or fetch_vehicle(base_url).get("status") != "PAUSED"
    ):
        raise SystemExit("stopPause PUBACK resumed the aggregate early")

    post_pause_control_ack(
        base_url,
        pause_control_ack_payload(
            order_id,
            int(resume_row["orderUpdateId"]),
            resume_action_id,
            "stopPause",
            "FINISHED",
            paused=False,
        ),
        expected_http_status=202,
        step="finish durable stopPause",
    )
    resumed_order = fetch_order(base_url, order_id)
    resumed_vehicle = fetch_vehicle(base_url)
    if (
        resumed_order.get("status") != original_order.get("status")
        or resumed_order.get("progress", {}).get("currentStep")
        != restore_step
        or resumed_order.get("assignedVehicleId") != "sim_amr_001"
        or resumed_vehicle.get("status") != original_vehicle.get("status")
        or resumed_vehicle.get("currentOrderId") != order_id
        or order_control_record(order_id, resume_command_id).get("status")
        != "FINISHED"
    ):
        raise SystemExit("stopPause did not restore the exact execution snapshot")
    complete_order(base_url, order_id, int(resume_row["orderUpdateId"]))

    # A vehicle-scoped key remains bound to its original order even after the
    # vehicle is assigned a newer one. Replaying it must return O1's completed
    # command and must never create a pause command for O2.
    guard_order_id, _, _, _, guard_order_message_id = create_queued_order(
        base_url, "WMS-TX-VEHICLE-SCOPE-GUARD-" + suffix, 97
    )
    guard_before = fetch_order(base_url, guard_order_id)
    guard_vehicle_before = fetch_vehicle(base_url)
    if (
        guard_before.get("status") != "ASSIGNED"
        or guard_vehicle_before.get("currentOrderId") != guard_order_id
    ):
        raise SystemExit("vehicle replay guard order was not assigned")
    historical_replay = request_vehicle_control(
        base_url, "sim_amr_001", "pause", pause_key, pause_reason, 200
    )
    historical_data = historical_replay.get("data", {})
    if (
        historical_data.get("order", {}).get("orderId") != order_id
        or historical_data.get("order", {}).get("status") != "COMPLETED"
        or historical_data.get("command", {}).get("commandId")
        != pause_command_id
        or historical_data.get("command", {}).get("requestScope") != "VEHICLE"
        or historical_data.get("command", {}).get("status") != "FINISHED"
        or historical_data.get("publish", {}).get("messageId")
        != pause_message_id
        or historical_data.get("vehicleAckPhase") != "FINISHED"
        or historical_data.get("idempotentReplay") is not True
        or fetch_order(base_url, guard_order_id) != guard_before
        or fetch_vehicle(base_url) != guard_vehicle_before
    ):
        raise SystemExit(
            "vehicle-scoped replay drifted onto the vehicle's newer order: "
            + json.dumps(historical_data, ensure_ascii=False)
        )
    cross_action_conflict = request_vehicle_control(
        base_url,
        "sim_amr_001",
        "resume",
        pause_key,
        pause_reason,
        409,
    )
    if (
        cross_action_conflict.get("error", {}).get("code")
        != "IDEMPOTENCY_KEY_CONFLICT"
        or fetch_order(base_url, guard_order_id) != guard_before
    ):
        raise SystemExit("vehicle-scoped key changed action or newer order state")
    status, guard_cancel = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{guard_order_id}/cancel",
        {"reason": "cleanup vehicle scope replay guard"},
    )
    assert_status(status, 202, guard_cancel, "cancel vehicle replay guard order")
    if (
        guard_cancel.get("data", {}).get("order", {}).get("status") != "CANCELED"
        or fetch_vehicle(base_url).get("currentOrderId") not in {None, ""}
    ):
        raise SystemExit("vehicle replay guard cleanup did not release the vehicle")
    assert_outbox_row(guard_order_message_id, "SUPERSEDED", 0)

    return service, {
        "orderId": order_id,
        "orderMessageId": order_message_id,
        "pauseMessageId": pause_message_id,
        "resumeMessageId": resume_message_id,
        "pauseCommandId": pause_command_id,
        "resumeCommandId": resume_command_id,
        "lastCommandSequence": resume_sequence,
        "lastHeaderId": resume_header_id,
        "unattemptedPauseCancelVerified": True,
        "kernelRestartReplayVerified": True,
        "linkedPausedFenceVerified": True,
        "exactRestoreVerified": True,
        "vehicleScopedReplayAfterReassignmentVerified": True,
    }


def run_durable_cancel_acceptance(
    base_url: str,
    kernel_env: dict[str, str],
    worker_env: dict[str, str],
    service: subprocess.Popen[str],
    suffix: str,
) -> tuple[subprocess.Popen[str], dict[str, Any]]:
    order_id, response, _, _, order_message_id = create_queued_order(
        base_url, "WMS-TX-DURABLE-CANCEL-" + suffix, 96
    )
    order_topic = response["data"]["publish"]["topic"]

    # A command in the PUBACK window cannot be safely withdrawn. Cancel must
    # reject without changing the aggregate or creating a control message.
    claim_env = worker_env.copy()
    claim_env["VDA5050_OUTBOX_WORKER_ID"] = "cancel-order-crashed-owner"
    claim_env["VDA5050_OUTBOX_LEASE_SECONDS"] = "0"
    claimed = worker_once(claim_env, "--claim-only")
    if (
        claimed.get("status") != "IN_FLIGHT"
        or claimed.get("messageId") != order_message_id
    ):
        raise SystemExit("cancel setup did not claim the current ORDER command")
    status, blocked = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{order_id}/cancel",
        {"reason": "cancel while ORDER is in flight"},
    )
    assert_status(status, 409, blocked, "reject cancel during ORDER PUBACK window")
    assert_cancel_assignment_held(base_url, order_id, "ASSIGNED")
    if psql_scalar(
        "SELECT count(*) FROM vda5050_outbox outbox "
        "JOIN transport_orders orders ON orders.id = outbox.order_id "
        f"WHERE orders.public_id = '{order_id}' "
        "AND outbox.message_type = 'INSTANT_ACTION';"
    ) != "0":
        raise SystemExit("rejected in-flight cancel leaked a control message")

    published_order, mqtt_order = publish_and_receive(worker_env, order_topic)
    if (
        published_order.get("status") != "PUBLISHED"
        or mqtt_order.get("orderId") != f"vda_{order_id}"
    ):
        raise SystemExit("cancel setup ORDER did not recover after worker restart")
    assert_outbox_row(order_message_id, "PUBLISHED", 2)

    cancel = request_cancel(base_url, order_id)
    cancel_message_id, action_id, cancel_topic = assert_cancel_request(
        cancel, order_id=order_id, expected_replay=False
    )
    cancel_record = outbox_record(cancel_message_id)
    order_update_id = int(cancel_record["orderUpdateId"])
    expected_payload = cancel_record.get("payload", {})
    expected_control = control_record(order_id)
    expected_actions = expected_payload.get("actions", [])
    expected_parameters = (
        expected_actions[0].get("actionParameters", [])
        if len(expected_actions) == 1
        else []
    )
    if (
        cancel_record.get("messageType") != "INSTANT_ACTION"
        or cancel_record.get("status") != "PENDING"
        or cancel_record.get("topic") != cancel_topic
        or cancel_record.get("orderId") != f"vda_{order_id}"
        or len(expected_actions) != 1
        or expected_actions[0].get("actionId") != action_id
        or expected_actions[0].get("actionType") != "cancelOrder"
        or expected_actions[0].get("blockingType") != "NONE"
        or expected_parameters
        != [{"key": "orderId", "value": f"vda_{order_id}"}]
        or expected_control.get("commandType") != "CANCEL_ORDER"
        or expected_control.get("actionId") != action_id
        or expected_control.get("status") != "REQUESTED"
        or expected_control.get("vdaOrderId") != f"vda_{order_id}"
        or int(expected_control.get("vdaOrderUpdateId", 0)) != order_update_id
    ):
        raise SystemExit(
            "durable cancel outbox row violates the VDA5050 control contract: "
            + json.dumps(cancel_record, ensure_ascii=False)
        )
    assert_cancel_assignment_held(base_url, order_id)

    replay = request_cancel(base_url, order_id)
    assert_cancel_request(
        replay,
        order_id=order_id,
        expected_replay=True,
        expected_message_id=cancel_message_id,
        expected_action_id=action_id,
    )
    if outbox_record(cancel_message_id).get("payload") != expected_payload:
        raise SystemExit("same-process cancel replay changed the immutable payload")
    if control_record(order_id) != expected_control:
        raise SystemExit("same-process cancel replay changed the control receipt")

    # The accepted request, action identity, assignment and command survive a
    # fresh Kernel process before transport delivery.
    stop_process(service)
    service = start_kernel_service(kernel_env, base_url)
    assert_cancel_assignment_held(base_url, order_id)
    restarted_replay = request_cancel(base_url, order_id)
    assert_cancel_request(
        restarted_replay,
        order_id=order_id,
        expected_replay=True,
        expected_message_id=cancel_message_id,
        expected_action_id=action_id,
    )
    if outbox_record(cancel_message_id).get("payload") != expected_payload:
        raise SystemExit("Kernel restart changed the durable cancel payload")
    if control_record(order_id) != expected_control:
        raise SystemExit("Kernel restart changed the durable control receipt")

    # Once durable cancellation wins, unrelated control/recovery paths cannot
    # replace CANCEL_REQUESTED or release the assignment. Vehicle pause is
    # rejected by the same durable control fence, broker connection loss only
    # marks the vehicle offline, and a reconnect with a non-terminal action
    # restores connectivity without closing the cancel command.
    assert_unresolved_cancel_mutations_fenced(
        base_url, order_id, "CANCEL_REQUESTED", expected_control
    )

    status, offline = request_json(
        base_url,
        "POST",
        "/internal/v1/vda5050/connection",
        {
            "manufacturer": "demo",
            "serialNumber": "sim-001",
            "connectionState": "CONNECTIONBROKEN",
        },
    )
    assert_status(status, 202, offline, "preserve cancel during broker disconnect")
    assert_cancel_assignment_held(base_url, order_id)
    if fetch_vehicle(base_url).get("connectionStatus") != "OFFLINE":
        raise SystemExit("connection loss did not mark canceling vehicle offline")
    if control_record(order_id) != expected_control:
        raise SystemExit("connection loss changed the durable control receipt")

    post_cancel_ack(
        base_url,
        cancel_ack_payload(order_id, order_update_id, action_id, "RUNNING"),
        expected_http_status=202,
        step="preserve cancel during vehicle reconnect",
    )
    assert_cancel_assignment_held(base_url, order_id)
    if fetch_vehicle(base_url).get("connectionStatus") != "ONLINE":
        raise SystemExit("reconnected canceling vehicle did not return online")
    if control_record(order_id) != expected_control:
        raise SystemExit("non-terminal reconnect changed the control receipt")

    # Even a normal state at the final route node cannot turn a canceling order
    # into COMPLETED before the matching instantAction reaches FINISHED.
    final_progress_without_cancel_ack = cancel_ack_payload(
        order_id, order_update_id, action_id, "RUNNING"
    )
    final_progress_without_cancel_ack["lastNodeId"] = "N-DROP-01"
    final_progress_without_cancel_ack["lastNodeSequenceId"] = 8
    final_progress_without_cancel_ack["instantActionStates"] = []
    post_cancel_ack(
        base_url,
        final_progress_without_cancel_ack,
        expected_http_status=409,
        step="fence final route progress during durable cancel",
    )
    assert_cancel_assignment_held(base_url, order_id)
    if control_record(order_id) != expected_control:
        raise SystemExit("ordinary route progress changed the control receipt")
    if outbox_record(cancel_message_id) != cancel_record:
        raise SystemExit("cancel-wins fencing changed the pending outbox command")

    # Broker loss must retain that exact command. A fresh worker then reclaims
    # the failed attempt and publishes it after EMQX returns.
    run(compose("stop", "emqx"), timeout=60)
    retry = worker_once(worker_env, "--once")
    if (
        retry.get("status") != "RETRY_SCHEDULED"
        or retry.get("message", {}).get("messageId") != cancel_message_id
    ):
        raise SystemExit("cancel broker outage did not retain the same message")
    assert_outbox_row(cancel_message_id, "PENDING", 1)
    assert_cancel_assignment_held(base_url, order_id)
    run(compose("up", "-d", "emqx"), timeout=120)
    wait_for_emqx()

    cancel_claim_env = worker_env.copy()
    cancel_claim_env["VDA5050_OUTBOX_WORKER_ID"] = "cancel-crashed-owner"
    cancel_claim_env["VDA5050_OUTBOX_LEASE_SECONDS"] = "0"
    cancel_claim = worker_once(cancel_claim_env, "--claim-only")
    if (
        cancel_claim.get("status") != "IN_FLIGHT"
        or cancel_claim.get("messageId") != cancel_message_id
    ):
        raise SystemExit("fresh worker did not reclaim the durable cancel")
    cancel_publish, mqtt_cancel = publish_and_receive(worker_env, cancel_topic)
    if cancel_publish.get("status") != "PUBLISHED":
        raise SystemExit("restarted worker did not publish the durable cancel")
    if mqtt_cancel != expected_payload:
        raise SystemExit("MQTT cancel payload differs from immutable PostgreSQL data")
    assert_outbox_row(cancel_message_id, "PUBLISHED", 3)

    # Only the exact current cancellation acknowledgement may release the
    # vehicle. Every rejected state is followed by a durable aggregate check.
    wrong_vehicle = cancel_ack_payload(
        order_id,
        order_update_id,
        action_id,
        "FINISHED",
        serial_number="sim-002",
    )
    post_cancel_ack(
        base_url,
        wrong_vehicle,
        expected_http_status=409,
        step="fence wrong-vehicle cancel acknowledgement",
    )
    assert_cancel_assignment_held(base_url, order_id)

    wrong_order = cancel_ack_payload(
        order_id + "-stale", order_update_id, action_id, "FINISHED"
    )
    post_cancel_ack(
        base_url,
        wrong_order,
        expected_http_status=404,
        step="fence wrong-order cancel acknowledgement",
    )
    assert_cancel_assignment_held(base_url, order_id)

    wrong_update = cancel_ack_payload(
        order_id, order_update_id + 1, action_id, "FINISHED"
    )
    post_cancel_ack(
        base_url,
        wrong_update,
        expected_http_status=409,
        step="fence wrong-update cancel acknowledgement",
    )
    assert_cancel_assignment_held(base_url, order_id)

    wrong_action = cancel_ack_payload(
        order_id, order_update_id, action_id + "-stale", "FINISHED"
    )
    post_cancel_ack(
        base_url,
        wrong_action,
        expected_http_status=409,
        step="fence wrong-action cancel acknowledgement",
    )
    assert_cancel_assignment_held(base_url, order_id)
    if control_record(order_id) != expected_control:
        raise SystemExit("wrong acknowledgement mutated the control receipt")

    finished = cancel_ack_payload(
        order_id, order_update_id, action_id, "FINISHED"
    )
    finished["instantActionStates"][0].pop("actionType")
    post_cancel_ack(
        base_url,
        finished,
        expected_http_status=202,
        step="finish durable order cancellation",
    )
    canceled_order = fetch_order(base_url, order_id)
    released_vehicle = fetch_vehicle(base_url)
    if (
        canceled_order.get("status") != "CANCELED"
        or canceled_order.get("assignedVehicleId") not in {None, ""}
        or released_vehicle.get("status") != "IDLE"
        or released_vehicle.get("currentOrderId") not in {None, ""}
    ):
        raise SystemExit("FINISHED cancel acknowledgement did not release safely")
    finished_control = control_record(order_id)
    if (
        finished_control.get("actionId") != action_id
        or finished_control.get("status") != "FINISHED"
    ):
        raise SystemExit("FINISHED acknowledgement did not close the control receipt")
    skipped_steps = psql_scalar(
        "SELECT count(*) FILTER (WHERE steps.status = 'SKIPPED')::text || '|' || "
        "count(*)::text FROM task_steps steps "
        "JOIN transport_orders orders ON orders.id = steps.order_id "
        f"WHERE orders.public_id = '{order_id}';"
    )
    skipped, total = (int(value) for value in skipped_steps.split("|"))
    if total == 0 or skipped != total:
        raise SystemExit("finished cancellation did not skip every pending task step")

    # Once the vehicle owns a later order, an old FINISHED acknowledgement may
    # be replayed but must never release or mutate the new assignment.
    next_order, next_response, _, _, next_message_id = create_queued_order(
        base_url, "WMS-TX-DURABLE-CANCEL-NEXT-" + suffix, 95
    )
    next_publish, _ = publish_and_receive(
        worker_env, next_response["data"]["publish"]["topic"]
    )
    if next_publish.get("status") != "PUBLISHED":
        raise SystemExit("post-cancel fencing order was not published")
    old_ack_status, _ = request_json(
        base_url,
        "POST",
        "/internal/v1/vda5050/state",
        finished,
    )
    if old_ack_status not in {202, 409}:
        raise SystemExit("old cancel acknowledgement returned an unexpected status")
    next_snapshot = fetch_order(base_url, next_order)
    next_vehicle = fetch_vehicle(base_url)
    if (
        next_snapshot.get("status") != "ASSIGNED"
        or next_snapshot.get("assignedVehicleId") != "sim_amr_001"
        or next_vehicle.get("currentOrderId") != next_order
        or next_vehicle.get("status") == "IDLE"
    ):
        raise SystemExit("old cancel acknowledgement corrupted the new assignment")
    next_update_id = int(outbox_record(next_message_id)["orderUpdateId"])
    complete_order(base_url, next_order, next_update_id)

    # If no ORDER ever reached the broker, cancellation can atomically fence the
    # unpublished command and release locally. The FINISHED control receipt is
    # still durable, but no unnecessary instantAction is put on the wire.
    pending_order, _, _, _, pending_order_message_id = create_queued_order(
        base_url, "WMS-TX-DURABLE-CANCEL-PENDING-" + suffix, 94
    )
    pending_cancel = request_cancel(base_url, pending_order)
    pending_action_id = assert_immediate_cancel(
        pending_cancel,
        order_id=pending_order,
        expected_replay=False,
    )
    pending_control = control_record(pending_order)
    if (
        pending_control.get("actionId") != pending_action_id
        or pending_control.get("status") != "FINISHED"
    ):
        raise SystemExit("safe immediate cancel did not persist FINISHED control")
    if int(pending_control.get("headerId", 0)) <= int(
        expected_control.get("headerId", 0)
    ):
        raise SystemExit("same-vehicle cancel headerId did not increase")
    assert_outbox_row(pending_order_message_id, "SUPERSEDED", 0)
    if psql_scalar(
        "SELECT count(*) FROM vda5050_outbox outbox "
        "JOIN transport_orders orders ON orders.id = outbox.order_id "
        f"WHERE orders.public_id = '{pending_order}' "
        "AND outbox.message_type = 'INSTANT_ACTION';"
    ) != "0":
        raise SystemExit("safe immediate cancel leaked an instantAction")
    immediate_replay = request_cancel(base_url, pending_order)
    assert_immediate_cancel(
        immediate_replay,
        order_id=pending_order,
        expected_replay=True,
        expected_action_id=pending_action_id,
    )
    if control_record(pending_order) != pending_control:
        raise SystemExit("immediate cancel replay changed its control receipt")
    pending_vehicle = fetch_vehicle(base_url)
    if (
        fetch_order(base_url, pending_order).get("status") != "CANCELED"
        or pending_vehicle.get("status") != "IDLE"
        or pending_vehicle.get("currentOrderId") not in {None, ""}
    ):
        raise SystemExit("safe immediate cancel did not release locally")

    return service, {
        "orderId": order_id,
        "messageId": cancel_message_id,
        "actionId": action_id,
        "orderUpdateId": order_update_id,
        "attemptCount": 3,
        "kernelRestartVerified": True,
        "workerRestartVerified": True,
        "brokerRetryVerified": True,
        "exactReplayVerified": True,
        "pauseCancelWinsVerified": True,
        "offlineReconnectCancelWinsVerified": True,
        "finalProgressCancelWinsVerified": True,
        "ackFencingVerified": True,
        "oldAckNewAssignmentFenced": True,
        "unpublishedOrderImmediateCancelVerified": True,
        "monotonicControlHeaderVerified": True,
    }


def run_failed_cancel_acceptance(
    base_url: str, worker_env: dict[str, str], suffix: str
) -> dict[str, Any]:
    order_id, response, _, _, order_message_id = create_queued_order(
        base_url, "WMS-TX-DURABLE-CANCEL-FAILED-" + suffix, 90
    )
    order_publish, _ = publish_and_receive(
        worker_env, response["data"]["publish"]["topic"]
    )
    if order_publish.get("status") != "PUBLISHED":
        raise SystemExit("FAILED cancel setup ORDER was not published")
    assert_outbox_row(order_message_id, "PUBLISHED", 1)

    cancel = request_cancel(base_url, order_id)
    message_id, action_id, topic = assert_cancel_request(
        cancel, order_id=order_id, expected_replay=False
    )
    row = outbox_record(message_id)
    control_publish, mqtt_payload = publish_and_receive(worker_env, topic)
    if (
        control_publish.get("status") != "PUBLISHED"
        or mqtt_payload != row.get("payload")
    ):
        raise SystemExit("FAILED cancel setup instantAction was not published")

    update_id = int(row["orderUpdateId"])
    post_cancel_ack(
        base_url,
        cancel_ack_payload(order_id, update_id, action_id, "FAILED"),
        expected_http_status=202,
        step="apply terminal FAILED cancel acknowledgement",
    )
    assert_cancel_assignment_held(base_url, order_id, "MANUAL_REQUIRED")
    failed_control = control_record(order_id)
    if (
        failed_control.get("actionId") != action_id
        or failed_control.get("status") != "FAILED"
    ):
        raise SystemExit("FAILED cancellation did not persist its terminal state")
    assert_unresolved_cancel_mutations_fenced(
        base_url, order_id, "MANUAL_REQUIRED", failed_control
    )

    post_cancel_ack(
        base_url,
        cancel_ack_payload(order_id, update_id, action_id, "FINISHED"),
        expected_http_status=409,
        step="reject FINISHED after terminal FAILED cancellation",
    )
    assert_cancel_assignment_held(base_url, order_id, "MANUAL_REQUIRED")
    if control_record(order_id) != failed_control:
        raise SystemExit("terminal FAILED cancellation was overwritten")

    return {
        "orderId": order_id,
        "messageId": message_id,
        "actionId": action_id,
        "status": "MANUAL_REQUIRED",
        "controlStatus": "FAILED",
        "finishedAfterFailedFenced": True,
        "unrelatedMutationsFenced": True,
        "assignmentRetained": True,
    }


def main() -> int:
    global TARGET_DATABASE
    required = [
        ROOT / "build/cpp/amr_kernel_service",
        ROOT / "build/cpp/amr_vda5050_outbox_worker",
    ]
    missing = [str(path.relative_to(ROOT)) for path in required if not path.exists()]
    if missing:
        print("missing build artifacts: " + ", ".join(missing), file=sys.stderr)
        return 2

    for executable in ("docker", "mosquitto_pub", "mosquitto_sub"):
        if not any(
            (Path(directory) / executable).exists()
            for directory in os.environ.get("PATH", "").split(os.pathsep)
        ):
            print(f"{executable} is required for transactional-outbox-smoke", file=sys.stderr)
            return 2

    running_before = set(
        run(compose("ps", "--status", "running", "--services"), timeout=30)
        .stdout.split()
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
    # Record ownership before compose up: if startup only partially succeeds,
    # finally still knows which services belong to this smoke invocation.
    started_here = [
        service_name
        for service_name in ("postgres", "emqx")
        if service_name not in running_before
    ]
    service: subprocess.Popen[str] | None = None
    continuous_worker: subprocess.Popen[str] | None = None
    smoke_succeeded = False
    temporary_database_created = False
    with tempfile.TemporaryDirectory(prefix="mhs-transactional-outbox-") as directory:
        file_outbox = Path(directory)
        try:
            run(compose("up", "-d", "postgres", "emqx"), timeout=180)
            postgres_port = int(os.environ["POSTGRES_PORT"])
            mqtt_port = int(os.environ["EMQX_MQTT_PORT"])
            if not wait_for_tcp("127.0.0.1", postgres_port, 60):
                raise RuntimeError("PostgreSQL did not become reachable")
            wait_for_emqx()

            TARGET_DATABASE = (
                f"amr_outbox_smoke_{os.getpid()}_{int(time.time() * 1000)}"
            )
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
            run(
                psql_arguments(
                    "-v",
                    "ON_ERROR_STOP=1",
                    "-f",
                    "/docker-entrypoint-initdb.d/001-schema.sql",
                ),
                timeout=60,
            )
            run(
                psql_arguments(
                    "-v",
                    "ON_ERROR_STOP=1",
                    "-f",
                    "/docker-entrypoint-initdb.d/002-seed-demo.sql",
                ),
                timeout=60,
            )

            # A populated Docker volume does not rerun init scripts. Applying the
            # migration twice proves the explicit upgrade path is repeatable.
            apply_migrations()
            apply_migrations()
            if psql_scalar("SELECT to_regclass('vda5050_outbox')::text;") != (
                "vda5050_outbox"
            ):
                raise SystemExit("transactional outbox migration was not applied")
            if psql_scalar("SELECT to_regclass('control_commands')::text;") != (
                "control_commands"
            ):
                raise SystemExit("durable control migration was not applied")

            kernel_port = available_host_port(18080)
            kernel_env = os.environ.copy()
            kernel_env.update(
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
            base_url = f"http://127.0.0.1:{kernel_port}"
            service = start_kernel_service(kernel_env, base_url)
            prepare_smoke_vehicle(base_url)
            prepare_additional_vehicle(base_url, "sim_amr_002")

            worker_env = kernel_env.copy()
            worker_env.update(
                {
                    "AMR_MQTT_HOST": "127.0.0.1",
                    "AMR_MQTT_PORT": str(mqtt_port),
                    "VDA5050_OUTBOX_TRANSPORT": "mqtt-cli",
                    "VDA5050_OUTBOX_RETRY_BASE_SECONDS": "0",
                    "VDA5050_OUTBOX_RETRY_MAX_SECONDS": "0",
                    "VDA5050_OUTBOX_MAX_ATTEMPTS": "3",
                }
            )

            suffix = str(int(time.time() * 1000))
            order_id, response, task_id, plan_id, message_id = create_queued_order(
                base_url, "WMS-TX-OUTBOX-" + suffix, 95
            )
            topic = response["data"]["publish"]["topic"]
            published, mqtt_payload = publish_and_receive(worker_env, topic)
            if published.get("status") != "PUBLISHED":
                raise SystemExit("worker did not persist the broker PUBACK")
            if mqtt_payload.get("orderId") != f"vda_{order_id}":
                raise SystemExit("worker published the wrong immutable VDA order")
            assert_outbox_row(message_id, "PUBLISHED", 1)

            submission = build_rmf_submission(order_id, task_id, plan_id)
            status, replay = request_json(
                base_url,
                "POST",
                f"/internal/v1/rmf/transport-orders/{order_id}/submission",
                submission,
            )
            assert_status(status, 200, replay, "replay published outbox submission")
            replay_publish = replay["data"]["publish"]
            if (
                replay_publish.get("messageId") != message_id
                or replay_publish.get("deliveryPhase") != "PUBLISHED"
            ):
                raise SystemExit("submission replay did not reuse the published identity")
            if worker_once(worker_env, "--once").get("status") != "NO_MESSAGE":
                raise SystemExit("published outbox message was delivered twice")
            complete_order(base_url, order_id)

            service, durable_pause_resume = (
                run_durable_pause_resume_acceptance(
                    base_url,
                    kernel_env,
                    worker_env,
                    service,
                    suffix,
                )
            )
            service, durable_cancel = run_durable_cancel_acceptance(
                base_url,
                kernel_env,
                worker_env,
                service,
                suffix,
            )
            uncertain_cancel = run_uncertain_order_cancel_acceptance(
                base_url, worker_env, suffix
            )
            ack_settlement = run_terminal_ack_settlement_acceptance(
                base_url, worker_env, suffix
            )

            # Broker failure must not roll back the already committed order and
            # outbox row. It schedules the exact same identity for retry.
            run(compose("stop", "emqx"), timeout=60)
            retry_order, retry_response, _, _, retry_message_id = create_queued_order(
                base_url, "WMS-TX-OUTBOX-RETRY-" + suffix, 94
            )
            retry_result = worker_once(worker_env, "--once")
            if retry_result.get("status") != "RETRY_SCHEDULED":
                raise SystemExit("broker outage did not schedule an outbox retry")
            assert_outbox_row(retry_message_id, "PENDING", 1)
            run(compose("up", "-d", "emqx"), timeout=120)
            wait_for_emqx()
            retried, retry_payload = publish_and_receive(
                worker_env, retry_response["data"]["publish"]["topic"]
            )
            if retried.get("status") != "PUBLISHED":
                raise SystemExit("broker recovery did not publish the pending message")
            if retry_payload.get("orderId") != f"vda_{retry_order}":
                raise SystemExit("retry changed the VDA order identity")
            assert_outbox_row(retry_message_id, "PUBLISHED", 2)
            complete_order(base_url, retry_order)

            # A crashed claimer is recoverable after its lease. Two workers may
            # race, but only one can publish the row.
            lease_order, lease_response, _, _, lease_message_id = create_queued_order(
                base_url, "WMS-TX-OUTBOX-LEASE-" + suffix, 93
            )
            claim_env = worker_env.copy()
            claim_env["VDA5050_OUTBOX_WORKER_ID"] = "lease-smoke-owner"
            claim_env["VDA5050_OUTBOX_LEASE_SECONDS"] = "0"
            claimed = worker_once(claim_env, "--claim-only")
            if claimed.get("status") != "IN_FLIGHT":
                raise SystemExit("claim-only worker did not lease the pending message")
            status, blocked_reassign = request_json(
                base_url,
                "POST",
                f"/api/v1/transport-orders/{lease_order}/reassign",
                {"vehicleId": "sim_amr_002"},
            )
            assert_status(
                status, 409, blocked_reassign, "reject reassignment during outbox claim"
            )
            if (
                blocked_reassign.get("error", {}).get("code")
                != "ORDER_REASSIGN_NOT_ALLOWED"
            ):
                raise SystemExit("in-flight reassignment returned the wrong error code")

            subscriber: subprocess.Popen[str] | None = None
            workers: list[subprocess.Popen[str]] = []
            try:
                subscriber = subprocess.Popen(
                    [
                        "mosquitto_sub",
                        "-h",
                        "127.0.0.1",
                        "-p",
                        str(mqtt_port),
                        "-q",
                        "1",
                        "-t",
                        lease_response["data"]["publish"]["topic"],
                        "-C",
                        "1",
                        "-W",
                        "10",
                    ],
                    cwd=ROOT,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                )
                time.sleep(0.2)
                workers = [
                    subprocess.Popen(
                        [
                            str(ROOT / "build/cpp/amr_vda5050_outbox_worker"),
                            "--once",
                        ],
                        cwd=ROOT,
                        env=worker_env,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT,
                        text=True,
                    )
                    for _ in range(2)
                ]
                race_results = [
                    json.loads(
                        process.communicate(timeout=30)[0]
                        .strip()
                        .splitlines()[-1]
                    )
                    for process in workers
                ]
                race_payload, race_error = subscriber.communicate(timeout=12)
            finally:
                for process in workers:
                    stop_process(process)
                    if process.stdout is not None:
                        process.communicate(timeout=5)
                stop_process(subscriber)
                if subscriber is not None and subscriber.stdout is not None:
                    subscriber.communicate(timeout=5)
            if subscriber.returncode != 0:
                raise SystemExit(f"lease MQTT subscriber failed: {race_error}")
            statuses = sorted(result.get("status") for result in race_results)
            if statuses != ["NO_MESSAGE", "PUBLISHED"]:
                raise SystemExit(f"two-worker claim race was not exclusive: {statuses}")
            if json.loads(race_payload).get("orderId") != f"vda_{lease_order}":
                raise SystemExit("lease recovery published the wrong VDA identity")
            assert_outbox_row(lease_message_id, "PUBLISHED", 2)
            complete_order(base_url, lease_order)

            # Reassignment replaces commands that never reached the broker and
            # allocates a monotonically increasing update id across vehicles.
            reassign_order, reassign_response, _, _, initial_reassign_message = (
                create_queued_order(
                    base_url, "WMS-TX-OUTBOX-REASSIGN-" + suffix, 92
                )
            )
            status, to_spare = request_json(
                base_url,
                "POST",
                f"/api/v1/transport-orders/{reassign_order}/reassign",
                {"vehicleId": "sim_amr_002"},
            )
            assert_status(status, 202, to_spare, "reassign outbox order to spare")
            spare_publish = to_spare["data"]["publish"]
            spare_message_id = str(spare_publish.get("messageId") or "")
            if (
                to_spare["data"]["dispatch"]["vdaOrder"].get("orderUpdateId") != 2
                or to_spare["data"]["dispatch"]["order"].get(
                    "assignedVehicleId"
                )
                != "sim_amr_002"
            ):
                raise SystemExit("first reassignment did not allocate update id 2")
            assert_outbox_row(initial_reassign_message, "SUPERSEDED", 0)
            assert_outbox_row(spare_message_id, "PENDING", 0)

            status, back_to_primary = request_json(
                base_url,
                "POST",
                f"/api/v1/transport-orders/{reassign_order}/reassign",
                {"vehicleId": "sim_amr_001"},
            )
            assert_status(
                status, 202, back_to_primary, "reassign outbox order to primary"
            )
            primary_publish = back_to_primary["data"]["publish"]
            primary_message_id = str(primary_publish.get("messageId") or "")
            if (
                back_to_primary["data"]["dispatch"]["vdaOrder"].get(
                    "orderUpdateId"
                )
                != 3
                or back_to_primary["data"]["dispatch"]["order"].get(
                    "assignedVehicleId"
                )
                != "sim_amr_001"
            ):
                raise SystemExit("second reassignment did not allocate update id 3")
            assert_outbox_row(spare_message_id, "SUPERSEDED", 0)
            assert_outbox_row(primary_message_id, "PENDING", 0)
            reassigned_publish, reassigned_payload = publish_and_receive(
                worker_env, primary_publish["topic"]
            )
            if reassigned_publish.get("status") != "PUBLISHED":
                raise SystemExit("latest reassigned command was not published")
            if (
                reassigned_payload.get("orderId") != f"vda_{reassign_order}"
                or reassigned_payload.get("orderUpdateId") != 3
            ):
                raise SystemExit("superseded command leaked into MQTT delivery")
            assert_outbox_row(primary_message_id, "PUBLISHED", 1)
            if worker_once(worker_env, "--once").get("status") != "NO_MESSAGE":
                raise SystemExit("a superseded command remained claimable")
            complete_order(base_url, reassign_order, 3)

            # A transient database outage must not terminate the long-running
            # worker. Libpq resets only after the failed transaction is fenced.
            reconnect_worker_env = worker_env.copy()
            reconnect_worker_env["VDA5050_OUTBOX_WORKER_ID"] = (
                "database-reconnect-worker"
            )
            reconnect_worker_env["VDA5050_OUTBOX_POLL_MS"] = "250"
            continuous_worker = subprocess.Popen(
                [str(ROOT / "build/cpp/amr_vda5050_outbox_worker")],
                cwd=ROOT,
                env=reconnect_worker_env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            time.sleep(0.5)
            run(compose("stop", "postgres"), timeout=60)
            time.sleep(1.0)
            if continuous_worker.poll() is not None:
                stdout, stderr = continuous_worker.communicate(timeout=2)
                raise SystemExit(
                    "outbox worker exited during PostgreSQL outage:\n"
                    + stdout
                    + stderr
                )
            run(compose("up", "-d", "postgres"), timeout=120)
            if not wait_for_tcp("127.0.0.1", postgres_port, 60):
                raise RuntimeError("PostgreSQL did not restart")
            wait_for_postgres_database()
            wait_for_kernel_repository(base_url)

            reconnect_subscriber = subprocess.Popen(
                [
                    "mosquitto_sub",
                    "-h",
                    "127.0.0.1",
                    "-p",
                    str(mqtt_port),
                    "-q",
                    "1",
                    "-t",
                    "vda5050/v3/demo/sim-001/order",
                    "-C",
                    "1",
                    "-W",
                    "15",
                ],
                cwd=ROOT,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            time.sleep(0.2)
            reconnect_order, _, _, _, reconnect_message_id = create_queued_order(
                base_url,
                "WMS-TX-OUTBOX-DB-RECONNECT-" + suffix,
                91,
                assert_pending=False,
            )
            reconnect_payload, reconnect_error = reconnect_subscriber.communicate(
                timeout=20
            )
            if reconnect_subscriber.returncode != 0:
                raise SystemExit(
                    f"database reconnect MQTT subscriber failed: {reconnect_error}"
                )
            if json.loads(reconnect_payload).get("orderId") != (
                f"vda_{reconnect_order}"
            ):
                raise SystemExit("reconnected worker published the wrong order")
            wait_for_outbox_status(reconnect_message_id, "PUBLISHED")
            if continuous_worker.poll() is not None:
                raise SystemExit("outbox worker exited after PostgreSQL recovery")
            continuous_worker.terminate()
            continuous_worker.wait(timeout=5)
            continuous_worker = None
            complete_order(base_url, reconnect_order)

            def verify_rollback(rollback_order_id: str) -> None:
                count = psql_scalar(
                    "SELECT count(*) FROM vda5050_outbox o "
                    "JOIN transport_orders t ON t.id = o.order_id "
                    f"WHERE t.public_id = '{rollback_order_id}';"
                )
                if count != "0":
                    raise SystemExit("failed aggregate transaction leaked an outbox row")

            rollback = run_postgres_transaction_rollback_smoke(
                base_url, file_outbox, verify_rollback
            )
            # The rollback helper retries the aggregate transaction and then
            # completes the order through state handoff, but it intentionally
            # does not run the outbox worker. Publish that committed retry row
            # before starting the terminal FAILED-cancel scenario so --once
            # cannot legitimately select an older pending ORDER first.
            rollback_message_id = psql_scalar(
                "SELECT outbox.id::text FROM vda5050_outbox outbox "
                "JOIN transport_orders orders ON orders.id = outbox.order_id "
                f"WHERE orders.public_id = '{rollback['orderId']}' "
                "AND outbox.message_type = 'ORDER' "
                "ORDER BY outbox.enqueue_sequence DESC LIMIT 1;"
            )
            if not rollback_message_id:
                raise SystemExit(
                    "corrected rollback submission did not commit an outbox row"
                )
            rollback_outbox = outbox_record(rollback_message_id)
            if (
                rollback_outbox.get("status") != "PENDING"
                or int(rollback_outbox.get("attemptCount", -1)) != 0
            ):
                raise SystemExit(
                    "corrected rollback submission outbox was not pending"
                )
            rollback_publish, rollback_payload = publish_and_receive(
                worker_env, str(rollback_outbox["topic"])
            )
            if (
                rollback_publish.get("status") != "PUBLISHED"
                or rollback_publish.get("message", {}).get("messageId")
                != rollback_message_id
                or rollback_payload.get("orderId")
                != f"vda_{rollback['orderId']}"
            ):
                raise SystemExit(
                    "corrected rollback submission did not publish its durable row"
                )
            assert_outbox_row(rollback_message_id, "PUBLISHED", 1)
            failed_cancel = run_failed_cancel_acceptance(
                base_url, worker_env, suffix
            )
            if any(file_outbox.iterdir()):
                raise SystemExit("transactional mode unexpectedly wrote file outbox data")

            print(
                json.dumps(
                    {
                        "success": True,
                        "migrationRepeatable": True,
                        "publishedMessageId": message_id,
                        "retryMessageId": retry_message_id,
                        "leaseRecoveryMessageId": lease_message_id,
                        "reassignMessageId": primary_message_id,
                        "reassignUpdateId": 3,
                        "databaseReconnectVerified": True,
                        "deliverySemantics": "at-least-once",
                        "brokerBoundary": "PUBACK",
                        "durablePauseResume": durable_pause_resume,
                        "durableCancel": durable_cancel,
                        "uncertainOrderCancel": uncertain_cancel,
                        "cancelAckSettlement": ack_settlement,
                        "durableCancelFailure": failed_cancel,
                        "rollbackRetryMessageId": rollback_message_id,
                        "transactionRollback": rollback,
                    },
                    ensure_ascii=False,
                )
            )
            smoke_succeeded = True
            return 0
        finally:
            if continuous_worker is not None and continuous_worker.poll() is None:
                continuous_worker.terminate()
                try:
                    continuous_worker.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    continuous_worker.kill()
                    continuous_worker.wait(timeout=5)
            if service is not None:
                if service.poll() is None:
                    service.terminate()
                    try:
                        service.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        service.kill()
                        service.wait(timeout=5)
                if not smoke_succeeded or service.returncode not in {0, -15}:
                    stdout, stderr = service.communicate()
                    if stdout:
                        print("kernel service stdout:\n" + stdout, file=sys.stderr)
                    if stderr:
                        print("kernel service stderr:\n" + stderr, file=sys.stderr)
            # The smoke deliberately stops PostgreSQL and EMQX. If an
            # assertion fails in that outage window, restore every service
            # that was already running before the smoke. PostgreSQL must also
            # be available long enough to remove a temporary database owned by
            # this run, even when this run started the container itself.
            restore_services = [
                service_name
                for service_name in ("postgres", "emqx")
                if service_name in running_before
                or (service_name == "postgres" and temporary_database_created)
            ]
            if restore_services:
                try:
                    run(
                        compose("up", "-d", *restore_services),
                        timeout=120,
                    )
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
                        "transactional smoke cleanup",
                        file=sys.stderr,
                    )
            if temporary_database_created:
                try:
                    run(
                        admin_psql_arguments(
                            "-v",
                            "ON_ERROR_STOP=1",
                            "-c",
                            f'DROP DATABASE IF EXISTS "{TARGET_DATABASE}" WITH (FORCE);',
                        ),
                        timeout=30,
                    )
                except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                    if getattr(error, "stdout", None):
                        print(error.stdout, end="", file=sys.stderr)
            if started_here:
                try:
                    run(compose("stop", *reversed(started_here)), timeout=120)
                except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                    if getattr(error, "stdout", None):
                        print(error.stdout, end="", file=sys.stderr)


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
    except RuntimeError as error:
        print(str(error), file=sys.stderr)
        raise SystemExit(1)
