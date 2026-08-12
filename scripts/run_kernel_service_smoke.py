from __future__ import annotations

import json
import os
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path
from collections.abc import Callable
from typing import Any


ROOT = Path(__file__).resolve().parents[1]


def env_text(name: str, fallback: str) -> str:
    value = os.environ.get(name)
    if value is None or value == "":
        return fallback
    return value


def env_int(name: str, fallback: int) -> int:
    value = env_text(name, "")
    if value == "":
        return fallback
    try:
        return int(value)
    except ValueError as exc:
        raise SystemExit(f"{name} must be an integer, got {value!r}") from exc


def pick_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def wait_for_tcp(host: str, port: int, timeout_seconds: int) -> bool:
    deadline = time.monotonic() + timeout_seconds
    last_error: OSError | None = None
    while time.monotonic() <= deadline:
        try:
            with socket.create_connection((host, port), timeout=1.0):
                return True
        except OSError as exc:
            last_error = exc
            time.sleep(0.5)

    if last_error is not None:
        print(f"tcp check failed for {host}:{port}: {last_error}", file=sys.stderr)
    return False


def request_json(
    base_url: str,
    method: str,
    path: str,
    payload: dict[str, Any] | None = None,
    timeout: float = 2.0,
    extra_headers: dict[str, str] | None = None,
) -> tuple[int, dict[str, Any]]:
    data = None
    headers = {"Accept": "application/json"}
    if extra_headers is not None:
        headers.update(extra_headers)
    if payload is not None:
        data = json.dumps(payload).encode("utf-8")
        headers["Content-Type"] = "application/json"

    request = urllib.request.Request(
        base_url + path,
        data=data,
        headers=headers,
        method=method,
    )
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            body = response.read().decode("utf-8")
            return int(response.status), json.loads(body)
    except urllib.error.HTTPError as exc:
        body = exc.read().decode("utf-8")
        return int(exc.code), json.loads(body)


def wait_for_health(
    process: subprocess.Popen[str],
    base_url: str,
    timeout_seconds: int,
) -> None:
    deadline = time.monotonic() + timeout_seconds
    last_error: Exception | None = None
    while time.monotonic() <= deadline:
        if process.poll() is not None:
            stdout, stderr = process.communicate(timeout=1)
            raise SystemExit(
                "kernel service exited before becoming healthy\n"
                f"stdout:\n{stdout}\n"
                f"stderr:\n{stderr}"
            )
        try:
            status, body = request_json(base_url, "GET", "/healthz", timeout=1.0)
            if status == 200 and body.get("success") is True:
                return
        except Exception as exc:  # noqa: BLE001 - smoke waits through transient startup failures.
            last_error = exc
            time.sleep(0.2)

    raise SystemExit(f"kernel service did not become healthy: {last_error}")


def assert_status(status: int, expected: int, body: dict[str, Any], step: str) -> None:
    if status != expected:
        raise SystemExit(
            f"{step} returned HTTP {status}, expected {expected}: "
            f"{json.dumps(body, ensure_ascii=False)}"
        )


def prepare_smoke_vehicle(base_url: str) -> None:
    status, fetched = request_json(
        base_url, "GET", "/api/v1/vehicles/sim_amr_001"
    )
    assert_status(status, 200, fetched, "fetch smoke vehicle")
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
                "failed to cancel stale smoke order: "
                + json.dumps(canceled, ensure_ascii=False)
            )
    status, released = request_json(
        base_url,
        "POST",
        "/api/v1/vehicles/sim_amr_001/release",
        {},
    )
    assert_status(status, 202, released, "release smoke vehicle")
    if (
        released["data"].get("status") != "IDLE"
        or released["data"].get("connectionStatus") != "ONLINE"
    ):
        raise SystemExit("smoke vehicle is not available")


def create_and_dispatch_order(
    base_url: str, external_order_id: str, priority: int
) -> tuple[str, dict[str, Any]]:
    create_payload = {
        "externalOrderId": external_order_id,
        "sourceSystem": "WMS",
        "pickupLocationCode": "PICK-01",
        "dropoffLocationCode": "DROP-01",
        "priority": priority,
    }

    status, created = request_json(
        base_url, "POST", "/api/v1/transport-orders", create_payload
    )
    assert_status(status, 202, created, "create order")
    order_id = created["data"]["orderId"]

    status, dispatched = request_json(
        base_url,
        "POST",
        f"/api/v1/transport-orders/{order_id}/dispatch-dry-run",
        {},
    )
    assert_status(status, 202, dispatched, "dispatch order")
    return order_id, dispatched


def build_rmf_submission(
    order_id: str,
    task_id: str | None = None,
    plan_id: str | None = None,
) -> dict[str, Any]:
    resolved_task_id = task_id or ("rmf_task_http_" + order_id)
    resolved_plan_id = plan_id or ("rmf_plan_http_" + order_id)
    waypoint_specs = [
        ("park_01", "N-PARK-01", "PARK-01", "F1", 0.0),
        ("pick_01", "N-PICK-01", "PICK-01", "F1", 5.0),
        ("lift_f1", "N-LIFT-F1", "LIFT-F1", "F1", 10.0),
        ("lift_f2", "N-LIFT-F2", "LIFT-F2", "F2", 10.0),
        ("drop_01", "N-DROP-01", "DROP-01", "F2", 15.0),
    ]
    lane_specs = [
        (
            "park_01_to_pick_01",
            "E-PARK-01-PICK-01",
            "N-PARK-01",
            "N-PICK-01",
            1.2,
        ),
        (
            "pick_01_to_lift_f1",
            "E-PICK-01-LIFT-F1",
            "N-PICK-01",
            "N-LIFT-F1",
            1.0,
        ),
        (
            "lift_f1_to_lift_f2",
            "E-LIFT-F1-LIFT-F2",
            "N-LIFT-F1",
            "N-LIFT-F2",
            0.5,
        ),
        (
            "lift_f2_to_drop_01",
            "E-LIFT-F2-DROP-01",
            "N-LIFT-F2",
            "N-DROP-01",
            1.0,
        ),
    ]
    return {
        "accepted": True,
        "taskId": resolved_task_id,
        "status": "AWARDED",
        "assignedVehicleId": "sim_amr_001",
        "message": "external RMF bridge smoke award",
        "routePlan": {
            "planId": resolved_plan_id,
            "taskId": resolved_task_id,
            "orderId": order_id,
            "fleetId": "sim_fleet",
            "vehicleId": "sim_amr_001",
            "waypoints": [
                {
                    "waypointName": name,
                    "vdaNodeId": node_id,
                    "locationCode": location_code,
                    "floorCode": floor_code,
                    "x": x,
                    "y": 0.0,
                    "yaw": 0.0,
                }
                for name, node_id, location_code, floor_code, x in waypoint_specs
            ],
            "lanes": [
                {
                    "laneName": name,
                    "vdaEdgeId": edge_id,
                    "startVdaNodeId": start_node_id,
                    "endVdaNodeId": end_node_id,
                    "maxSpeed": max_speed,
                }
                for name, edge_id, start_node_id, end_node_id, max_speed in lane_specs
            ],
        },
    }


def create_and_dispatch_rmf_order(
    base_url: str, external_order_id: str, priority: int
) -> tuple[str, dict[str, Any], str, str]:
    create_payload = {
        "externalOrderId": external_order_id,
        "sourceSystem": "WMS",
        "pickupLocationCode": "PICK-01",
        "dropoffLocationCode": "DROP-01",
        "priority": priority,
    }
    status, created = request_json(
        base_url, "POST", "/api/v1/transport-orders", create_payload
    )
    assert_status(status, 202, created, "create RMF order")
    order_id = created["data"]["orderId"]

    status, dispatch_request = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/dispatch",
        {"requester": "kernel-service-smoke", "fleetName": "sim_fleet"},
    )
    assert_status(status, 202, dispatch_request, "begin RMF dispatch")
    request_data = dispatch_request["data"]["request"]
    api_request = dispatch_request["data"]["apiRequest"]
    if request_data.get("orderId") != order_id:
        raise SystemExit("RMF dispatch request was not correlated with the order")
    if request_data.get("priority") != priority:
        raise SystemExit("RMF dispatch request lost the order priority")
    if api_request.get("type") != "dispatch_task_request":
        raise SystemExit("Kernel did not produce an official RMF dispatch request")
    if api_request.get("request", {}).get("requester") != "kernel-service-smoke":
        raise SystemExit("Kernel did not preserve the RMF requester option")
    if api_request.get("request", {}).get("fleet_name") != "sim_fleet":
        raise SystemExit("Kernel did not preserve the RMF fleet option")

    status, pending = request_json(
        base_url,
        "GET",
        f"/internal/v1/rmf/transport-orders/{order_id}/dispatch",
    )
    assert_status(status, 200, pending, "query pending RMF dispatch")
    if pending["data"].get("phase") != "PENDING":
        raise SystemExit("Kernel did not expose a pending RMF dispatch")

    task_id = "rmf_task_http_" + order_id
    plan_id = "rmf_plan_http_" + order_id
    submission = build_rmf_submission(order_id, task_id, plan_id)
    status, dispatched = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/submission",
        submission,
    )
    assert_status(status, 202, dispatched, "apply RMF submission")
    dispatch_data = dispatched["data"]["dispatch"]
    if dispatch_data.get("rmfTaskId") != task_id:
        raise SystemExit("Kernel did not persist the RMF task id")
    if dispatch_data.get("rmfPlanId") != plan_id:
        raise SystemExit("Kernel did not persist the RMF plan id")

    status, replayed = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/submission",
        submission,
    )
    assert_status(status, 200, replayed, "replay identical RMF submission")
    if replayed["data"].get("idempotentReplay") is not True:
        raise SystemExit("Kernel did not identify the repeated RMF submission")
    if replayed["data"]["dispatch"].get("rmfTaskId") != task_id:
        raise SystemExit("RMF submission replay returned a different task")

    conflicting_submission = json.loads(json.dumps(submission))
    conflicting_submission["routePlan"]["planId"] += "_conflict"
    status, conflict = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/submission",
        conflicting_submission,
    )
    assert_status(status, 409, conflict, "reject conflicting RMF submission")
    if conflict.get("error", {}).get("code") != "RMF_SUBMISSION_CONFLICT":
        raise SystemExit("Kernel returned the wrong RMF conflict code")
    status, persisted = request_json(
        base_url,
        "GET",
        f"/internal/v1/rmf/transport-orders/{order_id}/dispatch",
    )
    assert_status(status, 200, persisted, "query applied RMF dispatch")
    if persisted["data"].get("phase") != "APPLIED":
        raise SystemExit("Kernel did not expose an applied RMF dispatch")
    if persisted["data"]["dispatch"].get("rmfTaskId") != task_id:
        raise SystemExit("persisted RMF dispatch lost the task id")
    return order_id, dispatched, task_id, plan_id


def run_postgres_transaction_rollback_smoke(
    base_url: str,
    outbox_dir: Path,
    verify_rollback: Callable[[str], None] | None = None,
) -> dict[str, Any]:
    suffix = str(int(time.time() * 1000))
    status, created = request_json(
        base_url,
        "POST",
        "/api/v1/transport-orders",
        {
            "externalOrderId": "WMS-PG-ROLLBACK-" + suffix,
            "sourceSystem": "WMS",
            "pickupLocationCode": "PICK-01",
            "dropoffLocationCode": "DROP-01",
            "priority": 95,
        },
    )
    assert_status(status, 202, created, "create PostgreSQL rollback order")
    order_id = str(created["data"]["orderId"])

    status, dispatch_request = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/dispatch",
        {"requester": "postgres-rollback-smoke", "fleetName": "sim_fleet"},
    )
    assert_status(status, 202, dispatch_request, "begin PostgreSQL rollback dispatch")

    submission = build_rmf_submission(order_id)
    invalid_submission = json.loads(json.dumps(submission))
    invalid_submission["routePlan"]["lanes"][-1]["vdaEdgeId"] = (
        "E-INJECTED-ROLLBACK-FAIL"
    )
    status, failed = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/submission",
        invalid_submission,
    )
    assert_status(status, 500, failed, "inject late PostgreSQL edge failure")
    if failed.get("error", {}).get("code") != "INTERNAL_ERROR":
        raise SystemExit("PostgreSQL failure was not mapped to INTERNAL_ERROR")

    status, order = request_json(
        base_url, "GET", f"/api/v1/transport-orders/{order_id}"
    )
    assert_status(status, 200, order, "query rolled-back PostgreSQL order")
    order_data = order["data"]
    if (
        order_data.get("status") != "DISPATCHING"
        or order_data.get("assignedVehicleId") not in {None, ""}
        or order_data.get("progress", {}).get("currentStep")
        != "RMF_TASK_SUBMITTING"
    ):
        raise SystemExit("PostgreSQL order changes were not rolled back")

    status, vehicle = request_json(
        base_url, "GET", "/api/v1/vehicles/sim_amr_001"
    )
    assert_status(status, 200, vehicle, "query rolled-back PostgreSQL vehicle")
    vehicle_data = vehicle["data"]
    if (
        vehicle_data.get("status") != "IDLE"
        or vehicle_data.get("currentOrderId") not in {None, ""}
    ):
        raise SystemExit("PostgreSQL vehicle changes were not rolled back")

    status, pending = request_json(
        base_url,
        "GET",
        f"/internal/v1/rmf/transport-orders/{order_id}/dispatch",
    )
    assert_status(status, 200, pending, "query rolled-back RMF dispatch")
    if pending["data"].get("phase") != "PENDING":
        raise SystemExit("failed PostgreSQL submission left a route segment")
    if list(outbox_dir.glob(f"{order_id}-*.json")):
        raise SystemExit("failed PostgreSQL submission leaked a VDA outbox file")
    if verify_rollback is not None:
        verify_rollback(order_id)

    status, applied = request_json(
        base_url,
        "POST",
        f"/internal/v1/rmf/transport-orders/{order_id}/submission",
        submission,
    )
    assert_status(status, 202, applied, "retry PostgreSQL RMF submission")
    status, completed = request_json(
        base_url,
        "POST",
        "/internal/v1/vda5050/state",
        {
            "manufacturer": "demo",
            "serialNumber": "sim-001",
            "orderId": f"vda_{order_id}",
            "orderUpdateId": 1,
            "lastNodeId": "N-DROP-01",
            "lastNodeSequenceId": 8,
            "errors": [],
        },
    )
    assert_status(status, 202, completed, "complete PostgreSQL rollback order")
    if completed["data"]["order"].get("status") != "COMPLETED":
        raise SystemExit("corrected PostgreSQL submission did not complete")
    return {
        "orderId": order_id,
        "failureStatus": 500,
        "rollbackPhase": "PENDING",
        "retryStatus": "COMPLETED",
    }


def run_smoke(base_url: str) -> dict[str, Any]:
    smoke_suffix = str(int(time.time() * 1000))
    external_order_id = "WMS-HTTP-SMOKE-" + smoke_suffix

    order_id, dispatched, rmf_task_id, rmf_plan_id = create_and_dispatch_rmf_order(
        base_url, external_order_id, 85
    )

    state_payload = {
        "manufacturer": "demo",
        "serialNumber": "sim-001",
        "orderId": f"vda_{order_id}",
        "orderUpdateId": 1,
        "lastNodeId": "N-DROP-01",
        "lastNodeSequenceId": 8,
        "errors": [],
    }
    status, state_applied = request_json(
        base_url, "POST", "/internal/v1/vda5050/state", state_payload
    )
    assert_status(status, 202, state_applied, "apply VDA5050 state")
    if state_applied["data"]["order"]["status"] != "COMPLETED":
        raise SystemExit("order was not completed after VDA5050 state handoff")

    status, fetched = request_json(
        base_url, "GET", f"/api/v1/transport-orders/{order_id}"
    )
    assert_status(status, 200, fetched, "fetch completed order")
    if fetched["data"]["status"] != "COMPLETED":
        raise SystemExit("fetched order is not completed")

    recovery_order_id, recovery_dispatched = create_and_dispatch_order(
        base_url, "WMS-HTTP-SMOKE-RECOVERY-" + smoke_suffix, 75
    )

    connection_payload = {
        "manufacturer": "demo",
        "serialNumber": "sim-001",
        "connectionState": "CONNECTIONBROKEN",
    }
    status, connection_applied = request_json(
        base_url, "POST", "/internal/v1/vda5050/connection", connection_payload
    )
    assert_status(status, 202, connection_applied, "apply VDA5050 connection")
    if connection_applied["data"]["vehicle"]["connectionStatus"] != "OFFLINE":
        raise SystemExit("vehicle was not marked offline after connection handoff")
    if connection_applied["data"]["order"]["status"] != "RECOVERING":
        raise SystemExit("order did not enter recovery after connection handoff")

    reconnect_payload = {
        "manufacturer": "demo",
        "serialNumber": "sim-001",
        "orderId": f"vda_{recovery_order_id}",
        "orderUpdateId": 1,
        "lastNodeId": "N-PICK-01",
        "lastNodeSequenceId": 2,
        "errors": [],
    }
    status, reconnect_applied = request_json(
        base_url, "POST", "/internal/v1/vda5050/state", reconnect_payload
    )
    assert_status(status, 202, reconnect_applied, "reconcile VDA5050 state")
    if reconnect_applied["data"]["reconnect"]["decision"] != "AUTO_RESUME":
        raise SystemExit("reconnected state did not trigger AUTO_RESUME")
    if reconnect_applied["data"]["order"]["status"] != "ASSIGNED":
        raise SystemExit("order did not return to ASSIGNED after reconnect")

    pick_failed_payload = {
        "manufacturer": "demo",
        "serialNumber": "sim-001",
        "orderId": f"vda_{recovery_order_id}",
        "orderUpdateId": 1,
        "lastNodeId": "N-PICK-01",
        "lastNodeSequenceId": 2,
        "errors": [{"errorType": "PICK_FAILED"}],
    }
    status, pick_failed_applied = request_json(
        base_url, "POST", "/internal/v1/vda5050/state", pick_failed_payload
    )
    assert_status(status, 202, pick_failed_applied, "apply PICK_FAILED state")
    if (
        pick_failed_applied["data"]["taskFailure"]["decision"]
        != "RETRY_SAME_VEHICLE"
    ):
        raise SystemExit("PICK_FAILED did not map to RETRY_SAME_VEHICLE")
    if pick_failed_applied["data"]["order"]["status"] != "RECOVERING":
        raise SystemExit("PICK_FAILED did not put order into recovery")

    status, heartbeat_unstable = request_json(
        base_url,
        "POST",
        "/internal/v1/recovery/vehicles/sim_amr_001/heartbeat-timeout",
        {"ageMs": 3000},
    )
    assert_status(status, 202, heartbeat_unstable, "apply heartbeat unstable")
    if heartbeat_unstable["data"]["assessment"]["transition"] != "MARK_UNSTABLE":
        raise SystemExit("heartbeat did not mark vehicle unstable")

    status, heartbeat_offline = request_json(
        base_url,
        "POST",
        "/internal/v1/recovery/vehicles/sim_amr_001/heartbeat-timeout",
        {"ageMs": 10000},
    )
    assert_status(status, 202, heartbeat_offline, "apply heartbeat offline")
    if heartbeat_offline["data"]["assessment"]["transition"] != "MARK_OFFLINE":
        raise SystemExit("heartbeat did not mark vehicle offline")

    return {
        "orderId": order_id,
        "externalOrderId": external_order_id,
        "assignedVehicleId": fetched["data"].get("assignedVehicleId"),
        "status": fetched["data"]["status"],
        "publishTopic": dispatched["data"]["dispatch"]["publishTopic"],
        "rmfTaskId": rmf_task_id,
        "rmfPlanId": rmf_plan_id,
        "recoveryOrderId": recovery_order_id,
        "recoveryPublishTopic": recovery_dispatched["data"]["dispatch"][
            "publishTopic"
        ],
        "reconnectDecision": reconnect_applied["data"]["reconnect"]["decision"],
        "taskFailureDecision": pick_failed_applied["data"]["taskFailure"][
            "decision"
        ],
        "heartbeatOfflineReason": heartbeat_offline["data"]["assessment"][
            "reason"
        ],
    }


def main() -> int:
    executable = ROOT / "build/cpp/amr_kernel_service"
    if not executable.exists():
        print(
            "missing build/cpp/amr_kernel_service; run `make cpp-build` first",
            file=sys.stderr,
        )
        return 2

    host = env_text("KERNEL_SERVICE_SMOKE_HOST", "127.0.0.1")
    port = env_int("KERNEL_SERVICE_SMOKE_PORT", 0) or pick_free_port()
    wait_seconds = env_int("KERNEL_SERVICE_SMOKE_WAIT_SECONDS", 10)
    backend = env_text("AMR_STORAGE_BACKEND", "memory").lower()

    if backend == "postgres":
        postgres_host = env_text("POSTGRES_HOST", "localhost")
        postgres_port = env_int("POSTGRES_PORT", 5432)
        postgres_wait_seconds = env_int(
            "KERNEL_SERVICE_POSTGRES_WAIT_SECONDS",
            env_int("POSTGRES_SMOKE_WAIT_SECONDS", 20),
        )
        print(
            f"waiting for PostgreSQL at {postgres_host}:{postgres_port}",
            flush=True,
        )
        if not wait_for_tcp(postgres_host, postgres_port, postgres_wait_seconds):
            print(
                "PostgreSQL is not reachable. Start it with `make postgres-up` "
                "or set POSTGRES_HOST/POSTGRES_PORT.",
                file=sys.stderr,
            )
            return 2

    service_env = os.environ.copy()
    service_env["SERVICE_HOST"] = host
    service_env["SERVICE_PORT"] = str(port)
    service_env.setdefault("AMR_STORAGE_BACKEND", backend)
    service_env.setdefault(
        "VDA5050_OUTBOX_DIR", str(ROOT / ".outbox/kernel-service-smoke")
    )

    base_url = f"http://{host}:{port}"
    print(
        f"starting C++ kernel service smoke at {base_url} "
        f"backend={service_env['AMR_STORAGE_BACKEND']}",
        flush=True,
    )
    process = subprocess.Popen(
        [str(executable)],
        cwd=ROOT,
        env=service_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        wait_for_health(process, base_url, wait_seconds)
        prepare_smoke_vehicle(base_url)
        rollback_result = None
        if backend == "postgres":
            rollback_result = run_postgres_transaction_rollback_smoke(
                base_url, Path(service_env["VDA5050_OUTBOX_DIR"])
            )
        result = run_smoke(base_url)
        if rollback_result is not None:
            result["postgresTransactionRollback"] = rollback_result
        print(json.dumps({"success": True, "data": result}, ensure_ascii=False))
        return 0
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


if __name__ == "__main__":
    raise SystemExit(main())
