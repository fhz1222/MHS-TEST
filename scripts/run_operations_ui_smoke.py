from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

from run_kernel_service_smoke import (
    assert_status,
    pick_free_port,
    request_json,
    wait_for_health,
)


ROOT = Path(__file__).resolve().parents[1]
UI_DIR = ROOT / "apps/operations-ui"
UI_MAP = ROOT / "examples/maps/compiled/mvp-simple/ui-map.json"
MAP_MANIFEST = ROOT / "examples/maps/compiled/mvp-simple/manifest.json"
SOURCE_MAP = ROOT / "examples/maps/mvp-simple-map.json"


class MapFixtureHandler(BaseHTTPRequestHandler):
    response_payload: dict[str, Any] = {}
    last_validation_source: bytes | None = None
    last_persisted_source: bytes | None = None
    last_persisted_sha256: str | None = None
    last_compile_body: bytes | None = None
    last_compile_sha256: str | None = None
    last_candidate_source_sha256: str | None = None
    last_candidate_manifest_sha256: str | None = None
    last_publish_body: bytes | None = None
    last_publish_content_type: str | None = None
    last_control_authorization: str | None = None
    last_control_idempotency_key: str | None = None
    last_control_body: bytes | None = None
    last_execution_path: str | None = None
    last_execution_authorization: str | None = None
    last_execution_idempotency_key: str | None = None
    last_execution_content_type: str | None = None
    last_execution_body: bytes | None = None
    execution_calls = 0
    last_verification_path: str | None = None
    last_verification_authorization: str | None = None
    last_verification_idempotency_key: str | None = None
    last_verification_content_type: str | None = None
    last_verification_body: bytes | None = None
    verification_calls = 0
    last_verification_audit_authorization: str | None = None
    last_verification_audit_list_path: str | None = None
    verification_audit_list_calls = 0
    verification_audit_detail_calls = 0
    last_close_path: str | None = None
    last_close_authorization: str | None = None
    last_close_idempotency_key: str | None = None
    last_close_content_type: str | None = None
    last_close_body: bytes | None = None
    close_calls = 0
    maintenance_window_opened = False
    maintenance_window_closed = False
    close_reason: str | None = None
    close_verification_reference: str | None = None
    persisted_canonical_source: str | None = None
    persisted_source_sha256: str | None = None
    persisted_status = "DRAFT"
    persisted_compiler_version: str | None = None
    persisted_manifest_sha256: str | None = None
    persisted_map_version_id = "123e4567-e89b-42d3-a456-426614174000"
    active_map_version_id = "223e4567-e89b-42d3-a456-426614174000"
    maintenance_window_id = "323e4567-e89b-42d3-a456-426614174000"
    activation_command_id = "423e4567-e89b-42d3-a456-426614174000"
    activation_event_id = "523e4567-e89b-42d3-a456-426614174000"
    first_runtime_verification_id = "623e4567-e89b-42d3-a456-426614174000"
    reverified_runtime_verification_id = "723e4567-e89b-42d3-a456-426614174000"
    runtime_verification_id = first_runtime_verification_id
    runtime_verification_verified_at = "2026-08-07T03:08:00.000000Z"
    runtime_verification_fresh_until = "2026-08-07T03:13:00.000000Z"
    runtime_reverification_verified_at = "2026-08-07T03:14:00.000000Z"
    runtime_reverification_fresh_until = "2026-08-07T03:19:00.000000Z"
    runtime_verification_history: list[str] = []
    runtime_verification_by_key: dict[str, str] = {}
    expired_runtime_verification_ids: set[str] = set()
    impact_sha256 = hashlib.sha256(b"operations-ui-smoke-impact").hexdigest()
    execution_target_source_sha256 = hashlib.sha256(
        b"operations-ui-smoke-execution-target-source"
    ).hexdigest()
    execution_target_manifest_sha256 = hashlib.sha256(
        b"operations-ui-smoke-execution-target-manifest"
    ).hexdigest()

    def send_json(self, status: int, payload: dict[str, Any]) -> None:
        body = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    @classmethod
    def activation_target_identity(cls) -> dict[str, Any]:
        return {
            "mapVersionId": cls.persisted_map_version_id,
            "siteCode": "SITE_DEMO",
            "mapVersion": "2.0.0",
            "mapName": "Operations UI controlled-reload target",
            "status": "PUBLISHED",
            "sourceSha256": cls.execution_target_source_sha256,
            "compilerVersion": "mhs-map-compiler/0.2.0",
            "manifestSha256": cls.execution_target_manifest_sha256,
        }

    @classmethod
    def activation_target_fence(cls) -> dict[str, Any]:
        target = cls.activation_target_identity()
        return {
            key: target[key]
            for key in ("mapVersionId", "sourceSha256", "manifestSha256")
        }

    @classmethod
    def activated_identity(cls) -> dict[str, Any]:
        return {
            **cls.activation_target_identity(),
            "activationGeneration": 2,
        }

    @classmethod
    def maintenance_window(cls) -> dict[str, Any]:
        closed = cls.maintenance_window_closed
        return {
            "windowId": cls.maintenance_window_id,
            "siteCode": "SITE_DEMO",
            "status": "CLOSED" if closed else "OPEN",
            "openedBy": "operations-ui-smoke-operator",
            "openReason": "operations UI proxy smoke",
            "changeReference": "CHG-UI-PROXY",
            "openedAt": "2026-08-07T03:00:00.000000Z",
            "closedBy": "operations-ui-smoke-operator" if closed else None,
            "closeReason": cls.close_reason if closed else None,
            "verificationReference": (
                cls.close_verification_reference if closed else None
            ),
            "runtimeVerificationId": (
                cls.runtime_verification_id if closed else None
            ),
            "closedAt": "2026-08-07T03:20:00.000000Z" if closed else None,
        }

    @classmethod
    def runtime_verification_status(cls) -> dict[str, Any]:
        required = (
            cls.maintenance_window_opened
            and not cls.maintenance_window_closed
            and cls.execution_calls > 0
        )
        has_receipt = required and bool(cls.runtime_verification_history)
        expired = (
            has_receipt
            and cls.runtime_verification_id in cls.expired_runtime_verification_ids
        )
        satisfied = has_receipt and not expired
        status = (
            "FRESH"
            if satisfied
            else "EXPIRED"
            if expired
            else "RELOAD_REQUIRED"
            if required
            else "NOT_REQUIRED"
        )
        verified_at, fresh_until = cls.runtime_verification_times(
            cls.runtime_verification_id
        )
        return {
            "status": status,
            "required": required,
            "satisfied": satisfied,
            "verificationId": cls.runtime_verification_id if has_receipt else None,
            "activationCommandId": cls.activation_command_id if required else None,
            "mapServiceEvidence": "LIVE_PROBE" if has_receipt else None,
            "adapterEvidence": "EXTERNAL_REFERENCE" if has_receipt else None,
            "adapterAckCollected": False,
            "verifiedAt": verified_at if has_receipt else None,
            "freshnessMaxAgeSeconds": 300 if has_receipt else None,
            "freshUntil": fresh_until if has_receipt else None,
            "fresh": satisfied,
        }

    @classmethod
    def runtime_verification_times(cls, verification_id: str) -> tuple[str, str]:
        if verification_id == cls.reverified_runtime_verification_id:
            return (
                cls.runtime_reverification_verified_at,
                cls.runtime_reverification_fresh_until,
            )
        return (
            cls.runtime_verification_verified_at,
            cls.runtime_verification_fresh_until,
        )

    @classmethod
    def runtime_verification_audit(
        cls, verification_id: str | None = None
    ) -> dict[str, Any]:
        receipt_id = verification_id or cls.runtime_verification_id
        verified_at, fresh_until = cls.runtime_verification_times(receipt_id)
        expected_active = {
            **cls.activation_target_fence(),
            "activationGeneration": 2,
        }
        observed = {
            **expected_active,
            "mapVersion": cls.activation_target_identity()["mapVersion"],
            "compilerVersion": cls.activation_target_identity()["compilerVersion"],
        }
        return {
            "verificationId": receipt_id,
            "windowId": cls.maintenance_window_id,
            "activationCommandId": cls.activation_command_id,
            "siteCode": "SITE_DEMO",
            "expectedActive": expected_active,
            "observedMapService": observed,
            "mapServiceInstanceId": "map-service-site-demo-0",
            "verifiedBy": "operations-ui-smoke-verifier",
            "reason": "verify controlled reload proxy bytes",
            "adapterEvidenceReference": "RUNBOOK-UI-ADAPTER-42",
            "verifiedAt": verified_at,
            "freshnessMaxAgeSeconds": 300,
            "freshUntil": fresh_until,
            "fresh": receipt_id not in cls.expired_runtime_verification_ids,
            "mapServiceVerifiedBySystem": True,
            "manifestPathVerifiedBy": "MAP_SERVICE_DB_BUNDLE_LOAD",
            "adapterEvidenceKind": "EXTERNAL_REFERENCE",
            "adapterVerifiedBySystem": False,
            "adapterAckCollected": False,
            "runtimeReloadRequired": False,
            "onlineRolloutPerformed": False,
        }

    @classmethod
    def maintenance_snapshot(cls) -> dict[str, Any]:
        activated = cls.execution_calls > 0
        active = cls.activated_identity() if activated else cls.active_candidate_identity()
        previous = None
        if activated:
            previous = {
                **cls.active_candidate_identity(),
                "status": "ARCHIVED",
            }
            previous.pop("activationGeneration")
        current_published = cls.activation_target_identity()
        window_is_open = (
            cls.maintenance_window_opened and not cls.maintenance_window_closed
        )
        activate_reasons = []
        if not window_is_open:
            activate_reasons.append("MAINTENANCE_WINDOW_REQUIRED")
        elif activated:
            activate_reasons.append("TARGET_ALREADY_ACTIVE")
        rollback_reasons = []
        if not window_is_open:
            rollback_reasons.append("MAINTENANCE_WINDOW_REQUIRED")
        if previous is None:
            rollback_reasons.append("ROLLBACK_TARGET_NOT_FOUND")
        verification = cls.runtime_verification_status()
        return {
            "siteCode": "SITE_DEMO",
            "principal": "operations-ui-smoke-operator",
            "window": cls.maintenance_window() if window_is_open else None,
            "active": active,
            "previous": previous,
            "currentPublished": current_published,
            "blockers": {
                "nonTerminalOrders": 0,
                "pendingOutbox": 0,
                "inFlightOutbox": 0,
                "failedOutbox": 0,
                "startingSimulations": 0,
                "runningSimulations": 0,
                "clear": True,
            },
            "actions": {
                "activate": {
                    "target": current_published,
                    "artifactReady": True,
                    "eligible": not activate_reasons,
                    "reasons": activate_reasons,
                },
                "rollback": {
                    "target": previous,
                    "artifactReady": previous is not None,
                    "eligible": not rollback_reasons,
                    "reasons": rollback_reasons,
                },
            },
            "observedAt": "2026-08-07T03:09:00.000000Z",
            "runtimeVerification": verification,
            "runtimeReloadRequired": (
                verification["status"] == "RELOAD_REQUIRED"
            ),
            "runtimeReverificationRequired": verification["status"] == "EXPIRED",
            "onlineRolloutPerformed": False,
        }

    @classmethod
    def activation_events(cls) -> list[dict[str, Any]]:
        if cls.execution_calls == 0:
            return []
        target = cls.activation_target_identity()
        return [
            {
                "activationEventId": cls.activation_event_id,
                "siteCode": "SITE_DEMO",
                "operation": "ACTIVATE",
                "mode": "MAINTENANCE_WINDOW",
                "target": {
                    key: target[key]
                    for key in (
                        "mapVersionId",
                        "mapVersion",
                        "sourceSha256",
                        "compilerVersion",
                        "manifestSha256",
                    )
                },
                "previousMapVersionId": cls.active_map_version_id,
                "generation": 2,
                "activatedBy": "operations-ui-smoke-executor",
                "reason": "verify approved execution proxy bytes",
                "createdAt": "2026-08-07T03:04:05.000000Z",
            }
        ]

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API.
        path = self.path.split("?", 1)[0]
        if path == "/api/v1/map-runtime/maintenance":
            MapFixtureHandler.last_control_authorization = self.headers.get(
                "Authorization"
            )
            self.send_json(
                200,
                self.success_envelope(
                    self.maintenance_snapshot(),
                    "req_operations_ui_map_runtime_readiness",
                ),
            )
            return
        if path == "/api/v1/map-runtime/maintenance-windows":
            MapFixtureHandler.last_control_authorization = self.headers.get(
                "Authorization"
            )
            items = (
                [self.maintenance_window()]
                if self.maintenance_window_opened
                else []
            )
            self.send_json(
                200,
                self.success_envelope(
                    {"items": items},
                    "req_operations_ui_map_runtime_windows",
                ),
            )
            return
        if path == "/api/v1/map-runtime/activation-events":
            MapFixtureHandler.last_control_authorization = self.headers.get(
                "Authorization"
            )
            self.send_json(
                200,
                self.success_envelope(
                    {"items": self.activation_events()},
                    "req_operations_ui_map_runtime_events",
                ),
            )
            return
        if path == "/api/v1/map-runtime/runtime-verifications":
            MapFixtureHandler.last_verification_audit_authorization = (
                self.headers.get("Authorization")
            )
            MapFixtureHandler.last_verification_audit_list_path = self.path
            MapFixtureHandler.verification_audit_list_calls += 1
            items = [
                self.runtime_verification_audit(verification_id)
                for verification_id in self.runtime_verification_history
            ]
            self.send_json(
                200,
                self.success_envelope(
                    {"items": items},
                    "req_operations_ui_runtime_verification_audit_list",
                ),
            )
            return
        runtime_verification_detail_prefix = (
            "/api/v1/map-runtime/runtime-verifications/"
        )
        if path.startswith(runtime_verification_detail_prefix):
            MapFixtureHandler.last_verification_audit_authorization = (
                self.headers.get("Authorization")
            )
            MapFixtureHandler.verification_audit_detail_calls += 1
            verification_id = path.removeprefix(
                runtime_verification_detail_prefix
            )
            if (
                verification_id not in self.runtime_verification_history
            ):
                self.send_json(
                    404,
                    self.error_envelope(
                        "MAP_RUNTIME_VERIFICATION_NOT_FOUND",
                        "runtime verification was not found",
                        "req_operations_ui_runtime_verification_audit_missing",
                    ),
                )
                return
            self.send_json(
                200,
                self.success_envelope(
                    self.runtime_verification_audit(verification_id),
                    "req_operations_ui_runtime_verification_audit_detail",
                ),
            )
            return
        if path == "/api/v1/maps/current/ui-map":
            self.send_json(200, self.response_payload)
            return
        if path == "/api/v1/maps/versions":
            items: list[dict[str, Any]] = []
            if self.persisted_canonical_source is not None:
                items.append(self.persisted_summary())
            self.send_json(
                200,
                self.success_envelope(
                    {"items": items}, "req_operations_ui_authoring_catalog"
                ),
            )
            return
        if path == self.persisted_source_url():
            if self.persisted_canonical_source is None:
                self.send_json(
                    404,
                    self.error_envelope(
                        "MAP_VERSION_NOT_FOUND",
                        "persisted map version was not found",
                        "req_operations_ui_authoring_source_missing",
                    ),
                )
                return
            self.send_json(
                200,
                self.success_envelope(
                    {
                        **self.persisted_summary(),
                        "canonicalSource": self.persisted_canonical_source,
                    },
                    "req_operations_ui_authoring_source",
                ),
            )
            return
        if path == self.persisted_candidate_ui_map_url():
            if not self.require_candidate_identity_headers():
                return
            candidate_ui_map = json.loads(
                json.dumps(self.response_payload["data"]["uiMap"])
            )
            candidate_ui_map["sourceSha256"] = self.persisted_source_sha256
            self.send_json(
                200,
                self.success_envelope(
                    {
                        "candidate": self.compiled_candidate_identity(),
                        "uiMap": candidate_ui_map,
                    },
                    "req_operations_ui_candidate_preview",
                ),
            )
            return
        if path == self.persisted_candidate_impact_url():
            if not self.require_candidate_identity_headers():
                return
            candidate = self.compiled_candidate_identity()
            active = self.active_candidate_identity()
            current_published = (
                candidate
                if candidate["status"] == "PUBLISHED"
                else {
                    key: value
                    for key, value in active.items()
                    if key != "activationGeneration"
                }
            )
            counts = {
                "floors": self.unchanged_counts(2),
                "waypoints": self.unchanged_counts(6),
                "sourceLanes": self.unchanged_counts(5),
                "directedLanes": self.unchanged_counts(10),
                "locations": self.unchanged_counts(3),
                "projection": {"changed": False},
            }
            self.send_json(
                200,
                self.success_envelope(
                    {
                        "policyVersion": "mhs.map-impact/v1",
                        "candidate": candidate,
                        "baseline": active,
                        "currentPublished": current_published,
                        "level": "NONE",
                        "summary": counts,
                        "totalChanges": 0,
                        "changes": [],
                        "changesTruncated": False,
                        "impactSha256": self.impact_sha256,
                        "publishEligible": candidate["status"] == "VALIDATED",
                    },
                    "req_operations_ui_candidate_impact",
                ),
            )
            return
        self.send_error(404)

    def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API.
        path = self.path.split("?", 1)[0]
        activation_command_path = (
            "/api/v1/map-runtime/maintenance-windows/"
            f"{self.maintenance_window_id}/activation-commands"
        )
        runtime_verification_path = (
            "/api/v1/map-runtime/maintenance-windows/"
            f"{self.maintenance_window_id}/runtime-verifications"
        )
        close_window_path = (
            "/api/v1/map-runtime/maintenance-windows/"
            f"{self.maintenance_window_id}/close"
        )
        if path == activation_command_path:
            length = int(self.headers.get("Content-Length", "0"))
            request_body = self.rfile.read(length)
            MapFixtureHandler.last_execution_path = path
            MapFixtureHandler.last_execution_authorization = self.headers.get(
                "Authorization"
            )
            MapFixtureHandler.last_execution_idempotency_key = self.headers.get(
                "Idempotency-Key"
            )
            MapFixtureHandler.last_execution_content_type = self.headers.get(
                "Content-Type"
            )
            MapFixtureHandler.last_execution_body = request_body
            try:
                command = json.loads(request_body.decode("utf-8", errors="strict"))
                if set(command) != {
                    "operation",
                    "target",
                    "expectedActive",
                    "expectedPublished",
                    "approvalReference",
                    "reason",
                }:
                    raise TypeError("activation command fields are not exact")
                target = command["target"]
                expected_active = command["expectedActive"]
                if command["expectedPublished"] is None:
                    raise TypeError("proxy fixture expects a PUBLISHED fence")
            except (UnicodeDecodeError, json.JSONDecodeError, KeyError, TypeError):
                self.send_json(
                    400,
                    self.error_envelope(
                        "VALIDATION_ERROR",
                        "invalid activation command fixture body",
                        "req_operations_ui_activation_invalid",
                    ),
                )
                return
            replay = MapFixtureHandler.execution_calls > 0
            MapFixtureHandler.execution_calls += 1
            self.send_json(
                200 if replay else 201,
                self.success_envelope(
                    {
                        "commandId": self.activation_command_id,
                        "windowId": self.maintenance_window_id,
                        "siteCode": "SITE_DEMO",
                        "operation": command["operation"],
                        "target": target,
                        "previousMapVersionId": (
                            expected_active["mapVersionId"]
                            if isinstance(expected_active, dict)
                            else None
                        ),
                        "activationEventId": self.activation_event_id,
                        "activationGeneration": (
                            expected_active["activationGeneration"] + 1
                            if isinstance(expected_active, dict)
                            else 1
                        ),
                        "executedBy": "operations-ui-smoke-executor",
                        "reason": command["reason"],
                        "approvalReference": command["approvalReference"],
                        "executedAt": "2026-08-07T03:04:05.000000Z",
                        "idempotentReplay": replay,
                        "runtimeChanged": True,
                        "runtimeReloadRequired": True,
                        "onlineRolloutPerformed": False,
                    },
                    "req_operations_ui_activation_execute",
                ),
            )
            return
        if path == runtime_verification_path:
            length = int(self.headers.get("Content-Length", "0"))
            request_body = self.rfile.read(length)
            MapFixtureHandler.last_verification_path = path
            MapFixtureHandler.last_verification_authorization = self.headers.get(
                "Authorization"
            )
            MapFixtureHandler.last_verification_idempotency_key = self.headers.get(
                "Idempotency-Key"
            )
            MapFixtureHandler.last_verification_content_type = self.headers.get(
                "Content-Type"
            )
            MapFixtureHandler.last_verification_body = request_body
            try:
                command = json.loads(request_body.decode("utf-8", errors="strict"))
                if set(command) != {
                    "activationCommandId",
                    "expectedActive",
                    "adapterEvidenceReference",
                    "reason",
                }:
                    raise TypeError("runtime verification fields are not exact")
                expected_active = command["expectedActive"]
                if command["activationCommandId"] != self.activation_command_id:
                    raise TypeError("activation command identity does not match")
                if expected_active != {
                    **self.activation_target_fence(),
                    "activationGeneration": 2,
                }:
                    raise TypeError("ACTIVE verification fence does not match")
                if not isinstance(command["adapterEvidenceReference"], str):
                    raise TypeError("adapter evidence reference must be a string")
                if not isinstance(command["reason"], str):
                    raise TypeError("verification reason must be a string")
            except (UnicodeDecodeError, json.JSONDecodeError, KeyError, TypeError):
                self.send_json(
                    400,
                    self.error_envelope(
                        "VALIDATION_ERROR",
                        "invalid runtime verification fixture body",
                        "req_operations_ui_runtime_verification_invalid",
                    ),
                )
                return
            idempotency_key = self.headers.get("Idempotency-Key") or ""
            verification_id = MapFixtureHandler.runtime_verification_by_key.get(
                idempotency_key
            )
            replay = verification_id is not None
            if verification_id is None:
                verification_id = (
                    self.first_runtime_verification_id
                    if not self.runtime_verification_history
                    else self.reverified_runtime_verification_id
                )
                MapFixtureHandler.runtime_verification_by_key[idempotency_key] = (
                    verification_id
                )
                MapFixtureHandler.runtime_verification_history.insert(
                    0, verification_id
                )
                MapFixtureHandler.runtime_verification_id = verification_id
            MapFixtureHandler.verification_calls += 1
            self.send_json(
                200 if replay else 201,
                self.success_envelope(
                    {
                        **self.runtime_verification_audit(verification_id),
                        "reason": command["reason"],
                        "adapterEvidenceReference": command[
                            "adapterEvidenceReference"
                        ],
                        "idempotentReplay": replay,
                    },
                    "req_operations_ui_runtime_verification",
                ),
            )
            return
        if path == close_window_path:
            length = int(self.headers.get("Content-Length", "0"))
            request_body = self.rfile.read(length)
            MapFixtureHandler.last_close_path = path
            MapFixtureHandler.last_close_authorization = self.headers.get(
                "Authorization"
            )
            MapFixtureHandler.last_close_idempotency_key = self.headers.get(
                "Idempotency-Key"
            )
            MapFixtureHandler.last_close_content_type = self.headers.get(
                "Content-Type"
            )
            MapFixtureHandler.last_close_body = request_body
            try:
                command = json.loads(request_body.decode("utf-8", errors="strict"))
                if set(command) != {
                    "reason",
                    "verificationReference",
                    "expectedActive",
                    "runtimeVerificationId",
                }:
                    raise TypeError("close command fields are not exact")
                if command["expectedActive"] != {
                    **self.activation_target_fence(),
                    "activationGeneration": 2,
                }:
                    raise TypeError("close ACTIVE fence does not match")
                if command["runtimeVerificationId"] != self.runtime_verification_id:
                    raise TypeError("close runtime verification does not match")
                if not isinstance(command["reason"], str):
                    raise TypeError("close reason must be a string")
                if not isinstance(command["verificationReference"], str):
                    raise TypeError("close verification reference must be a string")
            except (UnicodeDecodeError, json.JSONDecodeError, KeyError, TypeError):
                self.send_json(
                    400,
                    self.error_envelope(
                        "VALIDATION_ERROR",
                        "invalid close fixture body",
                        "req_operations_ui_close_invalid",
                    ),
                )
                return
            if (
                self.runtime_verification_id
                in self.expired_runtime_verification_ids
            ):
                self.send_json(
                    412,
                    self.error_envelope(
                        "MAP_RUNTIME_VERIFICATION_EXPIRED",
                        "runtime verification receipt has expired",
                        "req_operations_ui_close_expired",
                    ),
                )
                return
            MapFixtureHandler.close_calls += 1
            MapFixtureHandler.close_reason = command["reason"]
            MapFixtureHandler.close_verification_reference = command[
                "verificationReference"
            ]
            MapFixtureHandler.maintenance_window_closed = True
            self.send_json(
                200,
                self.success_envelope(
                    {
                        "window": self.maintenance_window(),
                        "idempotentReplay": False,
                        "admissionPaused": False,
                    },
                    "req_operations_ui_map_runtime_close",
                ),
            )
            return
        if path == "/api/v1/map-runtime/maintenance-windows":
            length = int(self.headers.get("Content-Length", "0"))
            request_body = self.rfile.read(length)
            MapFixtureHandler.last_control_body = request_body
            MapFixtureHandler.last_control_authorization = self.headers.get(
                "Authorization"
            )
            MapFixtureHandler.last_control_idempotency_key = self.headers.get(
                "Idempotency-Key"
            )
            try:
                command = json.loads(request_body.decode("utf-8", errors="strict"))
                if command != {
                    "reason": "operations UI proxy smoke",
                    "changeReference": "CHG-UI-PROXY",
                }:
                    raise TypeError("open command fields are not exact")
            except (UnicodeDecodeError, json.JSONDecodeError, TypeError):
                self.send_json(
                    400,
                    self.error_envelope(
                        "VALIDATION_ERROR",
                        "invalid open fixture body",
                        "req_operations_ui_map_runtime_open_invalid",
                    ),
                )
                return
            MapFixtureHandler.maintenance_window_opened = True
            self.send_json(
                201,
                self.success_envelope(
                    {
                        "window": self.maintenance_window(),
                        "idempotentReplay": False,
                        "admissionPaused": True,
                    },
                    "req_operations_ui_map_runtime_open",
                ),
            )
            return
        if path == "/api/v1/maps/versions":
            self.persist_draft()
            return
        if path == self.persisted_compile_url():
            self.compile_persisted_draft()
            return
        if path == self.persisted_candidate_publish_url():
            self.publish_candidate()
            return
        if path != "/api/v1/maps/validate":
            self.send_error(404)
            return
        length = int(self.headers.get("Content-Length", "0"))
        source_bytes = self.rfile.read(length)
        MapFixtureHandler.last_validation_source = source_bytes
        try:
            raw_source = source_bytes.decode("utf-8", errors="strict")
            source = json.loads(raw_source)
        except (UnicodeDecodeError, json.JSONDecodeError):
            self.send_json(
                200,
                {
                    "success": True,
                    "data": {
                        "valid": False,
                        "issues": [
                            {
                                "code": "INVALID_JSON",
                                "path": "/",
                                "severity": "ERROR",
                                "message": "invalid JSON",
                            }
                        ],
                        "canonicalSource": None,
                        "sourceSha256": None,
                        "compilerVersion": "mhs-map-compiler/0.2.0",
                    },
                    "error": None,
                    "requestId": "req_operations_ui_draft_invalid",
                },
            )
            return
        canonical_source = json.dumps(
            source, ensure_ascii=False, separators=(",", ":"), sort_keys=True
        )
        self.send_json(
            200,
            {
                "success": True,
                "data": {
                    "valid": True,
                    "issues": [],
                    "canonicalSource": canonical_source,
                    "sourceSha256": hashlib.sha256(
                        canonical_source.encode("utf-8")
                    ).hexdigest(),
                    "compilerVersion": "mhs-map-compiler/0.2.0",
                },
                "error": None,
                "requestId": "req_operations_ui_draft_valid",
            },
        )

    @classmethod
    def persisted_source_url(cls) -> str:
        return f"/api/v1/maps/versions/{cls.persisted_map_version_id}/source"

    @classmethod
    def persisted_compile_url(cls) -> str:
        return f"/api/v1/maps/versions/{cls.persisted_map_version_id}/compile"

    @classmethod
    def persisted_candidate_ui_map_url(cls) -> str:
        return f"/api/v1/maps/versions/{cls.persisted_map_version_id}/ui-map"

    @classmethod
    def persisted_candidate_impact_url(cls) -> str:
        return f"/api/v1/maps/versions/{cls.persisted_map_version_id}/impact"

    @classmethod
    def persisted_candidate_publish_url(cls) -> str:
        return f"/api/v1/maps/versions/{cls.persisted_map_version_id}/publish"

    @classmethod
    def persisted_summary(cls) -> dict[str, Any]:
        source = json.loads(cls.persisted_canonical_source or "{}")
        return {
            "mapVersionId": cls.persisted_map_version_id,
            "siteCode": source.get("site", {}).get("code", "SITE_DEMO"),
            "mapVersion": source.get("mapVersion", {}).get("version", "0.1.0"),
            "mapName": source.get("mapVersion", {}).get(
                "name", source.get("name", "Operations UI smoke DRAFT")
            ),
            "status": cls.persisted_status,
            "sourceSha256": cls.persisted_source_sha256,
            "sourceAvailable": True,
            "sourceUrl": cls.persisted_source_url(),
            "compilerVersion": cls.persisted_compiler_version,
            "manifestSha256": cls.persisted_manifest_sha256,
            "createdBy": "operations-ui-smoke",
            "createdAt": "2026-08-05T12:30:00Z",
        }

    @classmethod
    def compiled_candidate_identity(cls) -> dict[str, Any]:
        summary = cls.persisted_summary()
        if not summary["compilerVersion"] or not summary["manifestSha256"]:
            raise RuntimeError("fixture candidate is not compiled")
        return {
            key: summary[key]
            for key in (
                "mapVersionId",
                "siteCode",
                "mapVersion",
                "mapName",
                "status",
                "sourceSha256",
                "compilerVersion",
                "manifestSha256",
            )
        }

    @classmethod
    def active_candidate_identity(cls) -> dict[str, Any]:
        runtime = cls.response_payload["data"]["runtime"]
        return {
            "mapVersionId": runtime["mapVersionId"],
            "siteCode": runtime["siteCode"],
            "mapVersion": runtime["mapVersion"],
            "mapName": "MVP simple active map",
            "status": runtime["status"],
            "sourceSha256": runtime["sourceSha256"],
            "compilerVersion": runtime["compilerVersion"],
            "manifestSha256": runtime["manifestSha256"],
            "activationGeneration": runtime["activationGeneration"],
        }

    @staticmethod
    def unchanged_counts(total: int) -> dict[str, int]:
        return {
            "before": total,
            "after": total,
            "added": 0,
            "removed": 0,
            "modified": 0,
        }

    def require_candidate_identity_headers(self) -> bool:
        source_sha256 = self.headers.get("X-Map-Source-Sha256")
        manifest_sha256 = self.headers.get("X-Map-Manifest-Sha256")
        MapFixtureHandler.last_candidate_source_sha256 = source_sha256
        MapFixtureHandler.last_candidate_manifest_sha256 = manifest_sha256
        if (
            source_sha256 != self.persisted_source_sha256
            or manifest_sha256 != self.persisted_manifest_sha256
        ):
            self.send_json(
                412,
                self.error_envelope(
                    "MAP_SNAPSHOT_CHANGED",
                    "candidate artifact identity is stale",
                    "req_operations_ui_candidate_identity_mismatch",
                ),
            )
            return False
        if self.persisted_status == "DRAFT":
            self.send_json(
                409,
                self.error_envelope(
                    "MAP_VERSION_NOT_COMPILED",
                    "candidate is not compiled",
                    "req_operations_ui_candidate_not_compiled",
                ),
            )
            return False
        return True

    @staticmethod
    def success_envelope(data: Any, request_id: str) -> dict[str, Any]:
        return {
            "success": True,
            "data": data,
            "error": None,
            "requestId": request_id,
        }

    @staticmethod
    def error_envelope(
        code: str, message: str, request_id: str
    ) -> dict[str, Any]:
        return {
            "success": False,
            "data": None,
            "error": {"code": code, "message": message},
            "requestId": request_id,
        }

    def persist_draft(self) -> None:
        length = int(self.headers.get("Content-Length", "0"))
        source_bytes = self.rfile.read(length)
        source_sha256 = self.headers.get("X-Map-Source-Sha256")
        MapFixtureHandler.last_persisted_source = source_bytes
        MapFixtureHandler.last_persisted_sha256 = source_sha256
        actual_sha256 = hashlib.sha256(source_bytes).hexdigest()
        if source_sha256 != actual_sha256:
            self.send_json(
                412,
                self.error_envelope(
                    "SOURCE_IDENTITY_MISMATCH",
                    "map source SHA-256 does not match canonical source",
                    "req_operations_ui_authoring_sha_mismatch",
                ),
            )
            return
        try:
            canonical_source = source_bytes.decode("utf-8", errors="strict")
            json.loads(canonical_source)
        except (UnicodeDecodeError, json.JSONDecodeError):
            self.send_json(
                422,
                self.error_envelope(
                    "MAP_SOURCE_INVALID",
                    "map source failed authoritative validation",
                    "req_operations_ui_authoring_invalid",
                ),
            )
            return
        replay = self.persisted_canonical_source is not None
        if replay and (
            canonical_source != self.persisted_canonical_source
            or source_sha256 != self.persisted_source_sha256
        ):
            self.send_json(
                409,
                self.error_envelope(
                    "MAP_VERSION_SOURCE_CONFLICT",
                    "same map version has another source",
                    "req_operations_ui_authoring_conflict",
                ),
            )
            return
        MapFixtureHandler.persisted_canonical_source = canonical_source
        MapFixtureHandler.persisted_source_sha256 = source_sha256
        if not replay:
            MapFixtureHandler.persisted_status = "DRAFT"
            MapFixtureHandler.persisted_compiler_version = None
            MapFixtureHandler.persisted_manifest_sha256 = None
        receipt = self.persisted_summary()
        receipt.pop("sourceAvailable")
        receipt.pop("compilerVersion")
        receipt.pop("manifestSha256")
        receipt.pop("createdBy")
        receipt.pop("createdAt")
        receipt["idempotentReplay"] = replay
        self.send_json(
            200 if replay else 201,
            self.success_envelope(receipt, "req_operations_ui_authoring_save"),
        )

    def compile_persisted_draft(self) -> None:
        length = int(self.headers.get("Content-Length", "0"))
        request_body = self.rfile.read(length)
        source_sha256 = self.headers.get("X-Map-Source-Sha256")
        MapFixtureHandler.last_compile_body = request_body
        MapFixtureHandler.last_compile_sha256 = source_sha256
        if self.persisted_canonical_source is None:
            self.send_json(
                404,
                self.error_envelope(
                    "MAP_VERSION_NOT_FOUND",
                    "persisted map version was not found",
                    "req_operations_ui_compile_missing",
                ),
            )
            return
        if request_body:
            self.send_json(
                400,
                self.error_envelope(
                    "VALIDATION_ERROR",
                    "compile request body must be empty",
                    "req_operations_ui_compile_body",
                ),
            )
            return
        if source_sha256 != self.persisted_source_sha256:
            self.send_json(
                412,
                self.error_envelope(
                    "SOURCE_IDENTITY_MISMATCH",
                    "catalog source identity is stale",
                    "req_operations_ui_compile_sha_mismatch",
                ),
            )
            return
        replay = self.persisted_status != "DRAFT"
        MapFixtureHandler.persisted_status = "VALIDATED"
        MapFixtureHandler.persisted_compiler_version = "mhs-map-compiler/0.2.0"
        MapFixtureHandler.persisted_manifest_sha256 = hashlib.sha256(
            f"mock-manifest:{source_sha256}".encode("utf-8")
        ).hexdigest()
        summary = self.persisted_summary()
        receipt = {
            key: summary[key]
            for key in (
                "mapVersionId",
                "siteCode",
                "mapVersion",
                "mapName",
                "status",
                "sourceSha256",
                "compilerVersion",
                "manifestSha256",
            )
        }
        receipt["idempotentReplay"] = replay
        self.send_json(
            200,
            self.success_envelope(receipt, "req_operations_ui_authoring_compile"),
        )

    def publish_candidate(self) -> None:
        length = int(self.headers.get("Content-Length", "0"))
        request_body = self.rfile.read(length)
        MapFixtureHandler.last_publish_body = request_body
        MapFixtureHandler.last_publish_content_type = self.headers.get("Content-Type")
        if not self.require_candidate_identity_headers():
            return
        if self.headers.get_content_type() != "application/json":
            self.send_json(
                415,
                self.error_envelope(
                    "UNSUPPORTED_MEDIA_TYPE",
                    "publish requires application/json",
                    "req_operations_ui_publish_media_type",
                ),
            )
            return
        try:
            body = json.loads(request_body.decode("utf-8", errors="strict"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            self.send_json(
                400,
                self.error_envelope(
                    "VALIDATION_ERROR",
                    "invalid publish confirmation",
                    "req_operations_ui_publish_invalid",
                ),
            )
            return
        active = self.active_candidate_identity()
        expected_body = {
            "impactSha256": self.impact_sha256,
            "expectedActive": {
                "mapVersionId": active["mapVersionId"],
                "sourceSha256": active["sourceSha256"],
                "manifestSha256": active["manifestSha256"],
                "activationGeneration": active["activationGeneration"],
            },
            "expectedPublished": {
                "mapVersionId": active["mapVersionId"],
                "sourceSha256": active["sourceSha256"],
                "manifestSha256": active["manifestSha256"],
            },
        }
        if body != expected_body:
            self.send_json(
                412,
                self.error_envelope(
                    "MAP_IMPACT_STALE",
                    "publish confirmation does not match impact snapshot",
                    "req_operations_ui_publish_stale",
                ),
            )
            return
        replay = self.persisted_status == "PUBLISHED"
        if self.persisted_status not in {"VALIDATED", "PUBLISHED"}:
            self.send_json(
                409,
                self.error_envelope(
                    "MAP_VERSION_NOT_VALIDATED",
                    "candidate is not VALIDATED",
                    "req_operations_ui_publish_not_validated",
                ),
            )
            return
        MapFixtureHandler.persisted_status = "PUBLISHED"
        # The reviewed ACTIVE row is also the old current PUBLISHED row in
        # this fixture. Catalog publication archives that row without moving
        # the runtime pointer or changing its generation, so subsequent
        # runtime reads and the Publish receipt expose ARCHIVED catalog status.
        MapFixtureHandler.response_payload["data"]["runtime"]["status"] = "ARCHIVED"
        receipt_active = self.active_candidate_identity()
        self.send_json(
            200,
            self.success_envelope(
                {
                    "candidate": self.compiled_candidate_identity(),
                    "impactSha256": self.impact_sha256,
                    "idempotentReplay": replay,
                    "runtimeChanged": False,
                    "active": receipt_active,
                },
                "req_operations_ui_candidate_publish",
            ),
        )

    def log_message(self, _format: str, *_arguments: object) -> None:
        return


def start_map_fixture(port: int) -> tuple[ThreadingHTTPServer, threading.Thread]:
    ui_map = json.loads(UI_MAP.read_text(encoding="utf-8"))
    MapFixtureHandler.response_payload = {
        "success": True,
        "data": {
            "runtime": {
                "mapVersionId": MapFixtureHandler.active_map_version_id,
                "siteCode": ui_map["site"]["code"],
                "mapVersion": ui_map["mapVersion"],
                "status": "PUBLISHED",
                "sourceSha256": ui_map["sourceSha256"],
                "compilerVersion": ui_map["compilerVersion"],
                "manifestSha256": hashlib.sha256(
                    MAP_MANIFEST.read_bytes()
                ).hexdigest(),
                "activationGeneration": 1,
                "uiMapUrl": "/api/v1/maps/current/ui-map",
            },
            "uiMap": ui_map,
        },
        "error": None,
        "requestId": "req_operations_ui_smoke",
    }
    MapFixtureHandler.last_validation_source = None
    MapFixtureHandler.last_persisted_source = None
    MapFixtureHandler.last_persisted_sha256 = None
    MapFixtureHandler.last_compile_body = None
    MapFixtureHandler.last_compile_sha256 = None
    MapFixtureHandler.last_candidate_source_sha256 = None
    MapFixtureHandler.last_candidate_manifest_sha256 = None
    MapFixtureHandler.last_publish_body = None
    MapFixtureHandler.last_publish_content_type = None
    MapFixtureHandler.last_control_authorization = None
    MapFixtureHandler.last_control_idempotency_key = None
    MapFixtureHandler.last_control_body = None
    MapFixtureHandler.last_execution_path = None
    MapFixtureHandler.last_execution_authorization = None
    MapFixtureHandler.last_execution_idempotency_key = None
    MapFixtureHandler.last_execution_content_type = None
    MapFixtureHandler.last_execution_body = None
    MapFixtureHandler.execution_calls = 0
    MapFixtureHandler.last_verification_path = None
    MapFixtureHandler.last_verification_authorization = None
    MapFixtureHandler.last_verification_idempotency_key = None
    MapFixtureHandler.last_verification_content_type = None
    MapFixtureHandler.last_verification_body = None
    MapFixtureHandler.verification_calls = 0
    MapFixtureHandler.last_verification_audit_authorization = None
    MapFixtureHandler.last_verification_audit_list_path = None
    MapFixtureHandler.verification_audit_list_calls = 0
    MapFixtureHandler.verification_audit_detail_calls = 0
    MapFixtureHandler.runtime_verification_id = (
        MapFixtureHandler.first_runtime_verification_id
    )
    MapFixtureHandler.runtime_verification_history = []
    MapFixtureHandler.runtime_verification_by_key = {}
    MapFixtureHandler.expired_runtime_verification_ids = set()
    MapFixtureHandler.last_close_path = None
    MapFixtureHandler.last_close_authorization = None
    MapFixtureHandler.last_close_idempotency_key = None
    MapFixtureHandler.last_close_content_type = None
    MapFixtureHandler.last_close_body = None
    MapFixtureHandler.close_calls = 0
    MapFixtureHandler.maintenance_window_opened = False
    MapFixtureHandler.maintenance_window_closed = False
    MapFixtureHandler.close_reason = None
    MapFixtureHandler.close_verification_reference = None
    MapFixtureHandler.persisted_canonical_source = None
    MapFixtureHandler.persisted_source_sha256 = None
    MapFixtureHandler.persisted_status = "DRAFT"
    MapFixtureHandler.persisted_compiler_version = None
    MapFixtureHandler.persisted_manifest_sha256 = None
    # The Vite container reaches this temporary fixture through the Docker
    # host-gateway address, so it must listen beyond host loopback.
    server = ThreadingHTTPServer(("0.0.0.0", port), MapFixtureHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, thread


def validate_raw_draft(base_url: str, source: bytes) -> tuple[int, dict[str, Any]]:
    request = urllib.request.Request(
        base_url + "/api/v1/maps/validate",
        data=source,
        headers={
            "Accept": "application/json",
            "Content-Type": "application/json",
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=2.0) as response:
            return int(response.status), json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        return int(exc.code), json.loads(exc.read().decode("utf-8"))


def request_map_runtime_control(
    base_url: str,
    method: str,
    path: str,
    token: str,
    *,
    body: bytes | None = None,
    idempotency_key: str | None = None,
) -> tuple[int, dict[str, Any]]:
    headers = {
        "Accept": "application/json",
        "Authorization": f"Bearer {token}",
    }
    if body is not None:
        headers["Content-Type"] = "application/json"
    if idempotency_key is not None:
        headers["Idempotency-Key"] = idempotency_key
    request = urllib.request.Request(
        base_url + path,
        data=body,
        headers=headers,
        method=method,
    )
    try:
        with urllib.request.urlopen(request, timeout=2.0) as response:
            return int(response.status), json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        return int(exc.code), json.loads(exc.read().decode("utf-8"))


def assert_runtime_verification_snapshot(
    payload: dict[str, Any],
    *,
    required: bool,
    satisfied: bool,
    context: str,
    status: str | None = None,
) -> dict[str, Any]:
    data = payload.get("data")
    expected_snapshot_fields = {
        "siteCode",
        "principal",
        "window",
        "active",
        "previous",
        "currentPublished",
        "blockers",
        "actions",
        "observedAt",
        "runtimeVerification",
        "runtimeReloadRequired",
        "runtimeReverificationRequired",
        "onlineRolloutPerformed",
    }
    expected_verification_fields = {
        "status",
        "required",
        "satisfied",
        "verificationId",
        "activationCommandId",
        "mapServiceEvidence",
        "adapterEvidence",
        "adapterAckCollected",
        "verifiedAt",
        "freshnessMaxAgeSeconds",
        "freshUntil",
        "fresh",
    }
    if not isinstance(data, dict) or set(data) != expected_snapshot_fields:
        raise RuntimeError(f"{context} did not return the strict snapshot fields")
    verification = data.get("runtimeVerification")
    if not isinstance(verification, dict) or set(verification) != (
        expected_verification_fields
    ):
        raise RuntimeError(f"{context} did not return strict verification fields")
    expected_status = status or (
        "FRESH" if satisfied else "RELOAD_REQUIRED" if required else "NOT_REQUIRED"
    )
    receipt_present = expected_status in {"FRESH", "EXPIRED"}
    if not (
        verification.get("status") == expected_status
        and verification.get("required") is required
        and verification.get("satisfied") is satisfied
        and verification.get("activationCommandId")
        == (MapFixtureHandler.activation_command_id if required else None)
        and verification.get("verificationId")
        == (MapFixtureHandler.runtime_verification_id if receipt_present else None)
        and verification.get("mapServiceEvidence")
        == ("LIVE_PROBE" if receipt_present else None)
        and verification.get("adapterEvidence")
        == ("EXTERNAL_REFERENCE" if receipt_present else None)
        and verification.get("adapterAckCollected") is False
        and verification.get("verifiedAt")
        == (
            MapFixtureHandler.runtime_verification_times(
                MapFixtureHandler.runtime_verification_id
            )[0]
            if receipt_present
            else None
        )
        and verification.get("freshnessMaxAgeSeconds")
        == (300 if receipt_present else None)
        and verification.get("freshUntil")
        == (
            MapFixtureHandler.runtime_verification_times(
                MapFixtureHandler.runtime_verification_id
            )[1]
            if receipt_present
            else None
        )
        and verification.get("fresh") is (expected_status == "FRESH")
        and data.get("runtimeReloadRequired")
        is (expected_status == "RELOAD_REQUIRED")
        and data.get("runtimeReverificationRequired")
        is (expected_status == "EXPIRED")
        and data.get("onlineRolloutPerformed") is False
    ):
        raise RuntimeError(f"{context} returned a contradictory verification state")
    window = data.get("window")
    if window is not None:
        expected_window_fields = {
            "windowId",
            "siteCode",
            "status",
            "openedBy",
            "openReason",
            "changeReference",
            "openedAt",
            "closedBy",
            "closeReason",
            "verificationReference",
            "runtimeVerificationId",
            "closedAt",
        }
        if not isinstance(window, dict) or set(window) != expected_window_fields:
            raise RuntimeError(f"{context} returned a non-strict window fixture")
        if window.get("status") == "OPEN" and window.get(
            "runtimeVerificationId"
        ) is not None:
            raise RuntimeError(f"{context} attached verification ID before Close")
    return data


def persist_raw_draft(
    base_url: str, canonical_source: bytes, source_sha256: str
) -> tuple[int, dict[str, Any]]:
    request = urllib.request.Request(
        base_url + "/api/v1/maps/versions",
        data=canonical_source,
        headers={
            "Accept": "application/json",
            "Content-Type": "application/json",
            "X-Map-Source-Sha256": source_sha256,
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=2.0) as response:
            return int(response.status), json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        return int(exc.code), json.loads(exc.read().decode("utf-8"))


def compile_persisted_draft(
    base_url: str, map_version_id: str, source_sha256: str
) -> tuple[int, dict[str, Any]]:
    request = urllib.request.Request(
        base_url + f"/api/v1/maps/versions/{map_version_id}/compile",
        data=b"",
        headers={
            "Accept": "application/json",
            "X-Map-Source-Sha256": source_sha256,
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=2.0) as response:
            return int(response.status), json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        return int(exc.code), json.loads(exc.read().decode("utf-8"))


def review_compiled_candidate(
    base_url: str,
    map_version_id: str,
    operation: str,
    source_sha256: str,
    manifest_sha256: str,
) -> tuple[int, dict[str, Any]]:
    request = urllib.request.Request(
        base_url + f"/api/v1/maps/versions/{map_version_id}/{operation}",
        headers={
            "Accept": "application/json",
            "X-Map-Source-Sha256": source_sha256,
            "X-Map-Manifest-Sha256": manifest_sha256,
        },
        method="GET",
    )
    try:
        with urllib.request.urlopen(request, timeout=2.0) as response:
            return int(response.status), json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        return int(exc.code), json.loads(exc.read().decode("utf-8"))


def publish_compiled_candidate(
    base_url: str,
    map_version_id: str,
    source_sha256: str,
    manifest_sha256: str,
    confirmation: dict[str, Any],
) -> tuple[int, dict[str, Any]]:
    body = json.dumps(confirmation, separators=(",", ":")).encode("utf-8")
    request = urllib.request.Request(
        base_url + f"/api/v1/maps/versions/{map_version_id}/publish",
        data=body,
        headers={
            "Accept": "application/json",
            "Content-Type": "application/json",
            "X-Map-Source-Sha256": source_sha256,
            "X-Map-Manifest-Sha256": manifest_sha256,
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=2.0) as response:
            return int(response.status), json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        return int(exc.code), json.loads(exc.read().decode("utf-8"))


def distinct_free_ports(count: int) -> list[int]:
    ports: set[int] = set()
    while len(ports) < count:
        ports.add(pick_free_port())
    return list(ports)


def wait_for_ui(base_url: str, container_name: str, timeout_seconds: int) -> str:
    deadline = time.monotonic() + timeout_seconds
    last_error: Exception | None = None
    while time.monotonic() <= deadline:
        try:
            with urllib.request.urlopen(base_url, timeout=1.0) as response:
                body = response.read().decode("utf-8")
                if response.status == 200 and "AMR Operations UI" in body:
                    return body
        except (OSError, urllib.error.URLError) as exc:
            last_error = exc
        status = subprocess.run(
            ["docker", "inspect", "--format", "{{.State.Running}}", container_name],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        if status.returncode == 0 and status.stdout.strip() != "true":
            break
        time.sleep(0.25)

    logs = subprocess.run(
        ["docker", "logs", container_name],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    raise RuntimeError(
        f"Operations UI did not become ready: {last_error}\n"
        f"container logs:\n{logs.stdout}{logs.stderr}"
    )


def main() -> int:
    kernel_binary = ROOT / "build/cpp/amr_kernel_service"
    if not kernel_binary.exists():
        print("missing Kernel executable; run `make cpp-build` first", file=sys.stderr)
        return 2

    kernel_port, map_port, ui_port = distinct_free_ports(3)
    kernel_url = f"http://127.0.0.1:{kernel_port}"
    ui_url = f"http://127.0.0.1:{ui_port}"
    container_name = f"amr-operations-ui-smoke-{os.getpid()}"
    map_fixture, map_thread = start_map_fixture(map_port)

    kernel_env = os.environ.copy()
    kernel_env.update(
        {
            "SERVICE_HOST": "0.0.0.0",
            "SERVICE_PORT": str(kernel_port),
            "AMR_STORAGE_BACKEND": "memory",
            "VDA5050_OUTBOX_DIR": str(ROOT / ".outbox/operations-ui-smoke"),
        }
    )
    kernel = subprocess.Popen(
        [str(kernel_binary)],
        cwd=ROOT,
        env=kernel_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    ui_started = False
    try:
        wait_for_health(kernel, kernel_url, 10)
        proxy_target = f"http://host.docker.internal:{kernel_port}"
        map_proxy_target = f"http://host.docker.internal:{map_port}"
        npm_cache_args: list[str] = []
        npm_cache = os.environ.get("MHS_FRONTEND_NPM_CACHE")
        if npm_cache:
            npm_cache_path = Path(npm_cache).resolve()
            npm_cache_path.mkdir(parents=True, exist_ok=True)
            npm_cache_args = [
                "--volume",
                f"{npm_cache_path}:/npm-cache",
                "--env",
                "npm_config_cache=/npm-cache",
            ]
        command = [
            "docker",
            "run",
            "--detach",
            "--rm",
            "--name",
            container_name,
            "--add-host",
            "host.docker.internal:host-gateway",
            "--env",
            f"VITE_API_PROXY_TARGET={proxy_target}",
            "--env",
            f"VITE_MAP_API_PROXY_TARGET={map_proxy_target}",
            "--env",
            f"VITE_MAP_AUTHORING_API_PROXY_TARGET={map_proxy_target}",
            "--env",
            f"VITE_MAP_ACTIVATION_API_PROXY_TARGET={map_proxy_target}",
            "--env",
            "HOME=/tmp/npm-home",
            "--publish",
            f"127.0.0.1:{ui_port}:3000",
            "--user",
            f"{os.getuid()}:{os.getgid()}",
            "--volume",
            f"{UI_DIR}:/app",
            "--workdir",
            "/app",
            *npm_cache_args,
            "node:22-bookworm-slim",
            "sh",
            "-c",
            "npm ci --prefer-offline --no-audit --no-fund && "
            "npm run dev -- --host 0.0.0.0 --port 3000 --strictPort",
        ]
        started = subprocess.run(
            command, cwd=ROOT, capture_output=True, text=True, check=False
        )
        if started.returncode != 0:
            raise RuntimeError(f"failed to start UI container: {started.stderr}")
        ui_started = True
        wait_for_ui(ui_url, container_name, 60)

        control_token = "operations-ui-smoke-control-token"
        control_status, control_snapshot = request_map_runtime_control(
            ui_url,
            "GET",
            "/api/v1/map-runtime/maintenance",
            control_token,
        )
        assert_status(
            control_status,
            200,
            control_snapshot,
            "load maintenance readiness through UI proxy",
        )
        baseline_snapshot = assert_runtime_verification_snapshot(
            control_snapshot,
            required=False,
            satisfied=False,
            context="baseline maintenance snapshot",
        )
        if baseline_snapshot.get("window") is not None:
            raise RuntimeError("baseline maintenance snapshot unexpectedly had a window")
        control_body = json.dumps(
            {
                "reason": "operations UI proxy smoke",
                "changeReference": "CHG-UI-PROXY",
            },
            separators=(",", ":"),
        ).encode("utf-8")
        control_key = "operations-ui-smoke-open-window"
        control_open_status, control_opened = request_map_runtime_control(
            ui_url,
            "POST",
            "/api/v1/map-runtime/maintenance-windows",
            control_token,
            body=control_body,
            idempotency_key=control_key,
        )
        assert_status(
            control_open_status,
            201,
            control_opened,
            "open maintenance window through UI proxy",
        )
        if (
            MapFixtureHandler.last_control_authorization
            != f"Bearer {control_token}"
            or MapFixtureHandler.last_control_idempotency_key != control_key
            or MapFixtureHandler.last_control_body != control_body
        ):
            raise RuntimeError(
                "Vite map-runtime proxy rewrote its authorization, "
                "idempotency key, or request body"
            )
        opened_data = control_opened.get("data", {})
        opened_window = opened_data.get("window")
        if not (
            set(opened_data) == {"window", "idempotentReplay", "admissionPaused"}
            and isinstance(opened_window, dict)
            and opened_window == MapFixtureHandler.maintenance_window()
            and opened_window.get("runtimeVerificationId") is None
            and opened_data.get("idempotentReplay") is False
            and opened_data.get("admissionPaused") is True
        ):
            raise RuntimeError("open proxy did not return the strict window receipt")
        open_snapshot_status, open_snapshot_payload = request_map_runtime_control(
            ui_url,
            "GET",
            "/api/v1/map-runtime/maintenance",
            control_token,
        )
        assert_status(
            open_snapshot_status,
            200,
            open_snapshot_payload,
            "read maintenance snapshot after Open",
        )
        open_snapshot = assert_runtime_verification_snapshot(
            open_snapshot_payload,
            required=False,
            satisfied=False,
            context="open maintenance snapshot",
        )
        if open_snapshot.get("window") != opened_window:
            raise RuntimeError("Open window was not durable in the strict snapshot")

        runtime_identity = MapFixtureHandler.response_payload["data"]["runtime"]
        execution_target = MapFixtureHandler.activation_target_fence()
        execution_body = json.dumps(
            {
                "operation": "ACTIVATE",
                "target": execution_target,
                "expectedActive": {
                    key: runtime_identity[key]
                    for key in (
                        "mapVersionId",
                        "sourceSha256",
                        "manifestSha256",
                        "activationGeneration",
                    )
                },
                "expectedPublished": execution_target,
                "approvalReference": "CAB-UI-PROXY",
                "reason": "verify approved execution proxy bytes",
            },
            separators=(",", ":"),
        ).encode("utf-8")
        execution_token = "operations-ui-smoke-execution-token"
        execution_key = "operations-ui-smoke-activation-command"
        execution_path = (
            "/api/v1/map-runtime/maintenance-windows/"
            f"{MapFixtureHandler.maintenance_window_id}/activation-commands"
        )
        execution_status, execution_receipt = request_map_runtime_control(
            ui_url,
            "POST",
            execution_path,
            execution_token,
            body=execution_body,
            idempotency_key=execution_key,
        )
        assert_status(
            execution_status,
            201,
            execution_receipt,
            "execute approved activation through UI proxy",
        )
        execution_data = execution_receipt.get("data", {})
        expected_execution_receipt_fields = {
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
        if not (
            MapFixtureHandler.last_execution_path == execution_path
            and MapFixtureHandler.last_execution_authorization
            == f"Bearer {execution_token}"
            and MapFixtureHandler.last_execution_idempotency_key == execution_key
            and MapFixtureHandler.last_execution_content_type == "application/json"
            and MapFixtureHandler.last_execution_body == execution_body
            and set(execution_data) == expected_execution_receipt_fields
            and execution_data.get("commandId")
            == MapFixtureHandler.activation_command_id
            and execution_data.get("windowId")
            == MapFixtureHandler.maintenance_window_id
            and execution_data.get("siteCode") == "SITE_DEMO"
            and execution_data.get("operation") == "ACTIVATE"
            and execution_data.get("target") == execution_target
            and execution_data.get("previousMapVersionId")
            == runtime_identity["mapVersionId"]
            and execution_data.get("activationEventId")
            == MapFixtureHandler.activation_event_id
            and execution_data.get("activationGeneration") == 2
            and execution_data.get("executedBy")
            == "operations-ui-smoke-executor"
            and execution_data.get("reason")
            == "verify approved execution proxy bytes"
            and execution_data.get("approvalReference") == "CAB-UI-PROXY"
            and execution_data.get("executedAt")
            == "2026-08-07T03:04:05.000000Z"
            and execution_data.get("idempotentReplay") is False
            and execution_data.get("runtimeChanged") is True
            and execution_data.get("runtimeReloadRequired") is True
            and execution_data.get("onlineRolloutPerformed") is False
        ):
            raise RuntimeError(
                "Vite activation-command proxy rewrote its path, authorization, "
                "idempotency key, request body, or strict receipt"
            )
        execution_replay_status, execution_replay = request_map_runtime_control(
            ui_url,
            "POST",
            execution_path,
            execution_token,
            body=execution_body,
            idempotency_key=execution_key,
        )
        assert_status(
            execution_replay_status,
            200,
            execution_replay,
            "replay approved activation through UI proxy",
        )
        execution_replay_data = execution_replay.get("data", {})
        if not (
            MapFixtureHandler.execution_calls == 2
            and execution_replay_data.get("idempotentReplay") is True
            and all(
                execution_replay_data.get(field) == execution_data.get(field)
                for field in expected_execution_receipt_fields
                - {"idempotentReplay"}
            )
        ):
            raise RuntimeError(
                "Vite activation-command proxy replay changed the durable receipt"
            )

        pending_status, pending_payload = request_map_runtime_control(
            ui_url,
            "GET",
            "/api/v1/map-runtime/maintenance",
            control_token,
        )
        assert_status(
            pending_status,
            200,
            pending_payload,
            "read reload-required maintenance snapshot",
        )
        pending_snapshot = assert_runtime_verification_snapshot(
            pending_payload,
            required=True,
            satisfied=False,
            context="reload-required maintenance snapshot",
        )
        expected_verified_active = {
            **execution_target,
            "activationGeneration": 2,
        }
        if not (
            isinstance(pending_snapshot.get("active"), dict)
            and all(
                pending_snapshot["active"].get(field) == value
                for field, value in expected_verified_active.items()
            )
        ):
            raise RuntimeError("pending snapshot lost the activation ACTIVE fence")

        verification_body = json.dumps(
            {
                "activationCommandId": MapFixtureHandler.activation_command_id,
                "expectedActive": expected_verified_active,
                "adapterEvidenceReference": "RUNBOOK-UI-ADAPTER-42",
                "reason": "verify controlled reload proxy bytes",
            },
            separators=(",", ":"),
        ).encode("utf-8")
        verification_token = "operations-ui-smoke-verification-token"
        verification_key = "operations-ui-smoke-runtime-verification"
        verification_path = (
            "/api/v1/map-runtime/maintenance-windows/"
            f"{MapFixtureHandler.maintenance_window_id}/runtime-verifications"
        )
        verification_status, verification_receipt = request_map_runtime_control(
            ui_url,
            "POST",
            verification_path,
            verification_token,
            body=verification_body,
            idempotency_key=verification_key,
        )
        assert_status(
            verification_status,
            201,
            verification_receipt,
            "verify controlled reload through UI proxy",
        )
        verification_data = verification_receipt.get("data", {})
        expected_verification_receipt_fields = {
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
        expected_observed_map_service = {
            **expected_verified_active,
            "mapVersion": "2.0.0",
            "compilerVersion": "mhs-map-compiler/0.2.0",
        }
        if not (
            MapFixtureHandler.last_verification_path == verification_path
            and MapFixtureHandler.last_verification_authorization
            == f"Bearer {verification_token}"
            and MapFixtureHandler.last_verification_idempotency_key
            == verification_key
            and MapFixtureHandler.last_verification_content_type
            == "application/json"
            and MapFixtureHandler.last_verification_body == verification_body
            and set(verification_data) == expected_verification_receipt_fields
            and verification_data.get("verificationId")
            == MapFixtureHandler.runtime_verification_id
            and verification_data.get("windowId")
            == MapFixtureHandler.maintenance_window_id
            and verification_data.get("activationCommandId")
            == MapFixtureHandler.activation_command_id
            and verification_data.get("siteCode") == "SITE_DEMO"
            and verification_data.get("expectedActive") == expected_verified_active
            and verification_data.get("observedMapService")
            == expected_observed_map_service
            and verification_data.get("mapServiceInstanceId")
            == "map-service-site-demo-0"
            and verification_data.get("verifiedBy")
            == "operations-ui-smoke-verifier"
            and verification_data.get("reason")
            == "verify controlled reload proxy bytes"
            and verification_data.get("adapterEvidenceReference")
            == "RUNBOOK-UI-ADAPTER-42"
            and verification_data.get("verifiedAt")
            == MapFixtureHandler.runtime_verification_verified_at
            and verification_data.get("freshnessMaxAgeSeconds") == 300
            and verification_data.get("freshUntil")
            == MapFixtureHandler.runtime_verification_fresh_until
            and verification_data.get("fresh") is True
            and verification_data.get("idempotentReplay") is False
            and verification_data.get("mapServiceVerifiedBySystem") is True
            and verification_data.get("manifestPathVerifiedBy")
            == "MAP_SERVICE_DB_BUNDLE_LOAD"
            and verification_data.get("adapterEvidenceKind")
            == "EXTERNAL_REFERENCE"
            and verification_data.get("adapterVerifiedBySystem") is False
            and verification_data.get("adapterAckCollected") is False
            and verification_data.get("runtimeReloadRequired") is False
            and verification_data.get("onlineRolloutPerformed") is False
        ):
            raise RuntimeError(
                "Vite runtime-verification proxy rewrote its serializer bytes, "
                "headers, path, or strict first receipt"
            )
        verification_replay_status, verification_replay = (
            request_map_runtime_control(
                ui_url,
                "POST",
                verification_path,
                verification_token,
                body=verification_body,
                idempotency_key=verification_key,
            )
        )
        assert_status(
            verification_replay_status,
            200,
            verification_replay,
            "replay controlled reload verification through UI proxy",
        )
        verification_replay_data = verification_replay.get("data", {})
        if not (
            MapFixtureHandler.verification_calls == 2
            and MapFixtureHandler.last_verification_body == verification_body
            and MapFixtureHandler.last_verification_idempotency_key
            == verification_key
            and verification_replay_data.get("idempotentReplay") is True
            and all(
                verification_replay_data.get(field) == verification_data.get(field)
                for field in expected_verification_receipt_fields
                - {"idempotentReplay"}
            )
        ):
            raise RuntimeError(
                "Vite runtime-verification replay changed the durable receipt"
            )

        satisfied_status, satisfied_payload = request_map_runtime_control(
            ui_url,
            "GET",
            "/api/v1/map-runtime/maintenance",
            control_token,
        )
        assert_status(
            satisfied_status,
            200,
            satisfied_payload,
            "read verified maintenance snapshot",
        )
        assert_runtime_verification_snapshot(
            satisfied_payload,
            required=True,
            satisfied=True,
            context="verified maintenance snapshot",
        )

        audit_path = "/api/v1/map-runtime/runtime-verifications?limit=20"
        audit_status, audit_payload = request_map_runtime_control(
            ui_url,
            "GET",
            audit_path,
            control_token,
        )
        assert_status(
            audit_status,
            200,
            audit_payload,
            "read runtime verification audit history through UI proxy",
        )
        audit_items = audit_payload.get("data", {}).get("items", [])
        expected_audit_fields = expected_verification_receipt_fields - {
            "idempotentReplay"
        }
        if not (
            MapFixtureHandler.verification_audit_list_calls == 1
            and MapFixtureHandler.last_verification_audit_authorization
            == f"Bearer {control_token}"
            and MapFixtureHandler.last_verification_audit_list_path == audit_path
            and len(audit_items) == 1
            and set(audit_items[0]) == expected_audit_fields
            and audit_items[0] == MapFixtureHandler.runtime_verification_audit()
            and not any(
                forbidden in audit_items[0]
                for forbidden in (
                    "idempotencyKey",
                    "requestSha256",
                    "probeUrl",
                    "probePath",
                    "token",
                    "rawProbe",
                )
            )
        ):
            raise RuntimeError(
                "Vite runtime-verification audit list lost its strict safe receipt"
            )

        audit_detail_path = (
            "/api/v1/map-runtime/runtime-verifications/"
            f"{MapFixtureHandler.runtime_verification_id}"
        )
        audit_detail_status, audit_detail_payload = request_map_runtime_control(
            ui_url,
            "GET",
            audit_detail_path,
            control_token,
        )
        assert_status(
            audit_detail_status,
            200,
            audit_detail_payload,
            "read runtime verification audit detail through UI proxy",
        )
        if not (
            MapFixtureHandler.verification_audit_detail_calls == 1
            and MapFixtureHandler.last_verification_audit_authorization
            == f"Bearer {control_token}"
            and audit_detail_payload.get("data") == audit_items[0]
        ):
            raise RuntimeError(
                "Vite runtime-verification audit detail changed the receipt"
            )

        expired_verification_id = MapFixtureHandler.runtime_verification_id
        MapFixtureHandler.expired_runtime_verification_ids.add(
            expired_verification_id
        )
        expired_snapshot_status, expired_snapshot_payload = (
            request_map_runtime_control(
                ui_url,
                "GET",
                "/api/v1/map-runtime/maintenance",
                control_token,
            )
        )
        assert_status(
            expired_snapshot_status,
            200,
            expired_snapshot_payload,
            "read expired runtime-verification snapshot through UI proxy",
        )
        assert_runtime_verification_snapshot(
            expired_snapshot_payload,
            required=True,
            satisfied=False,
            status="EXPIRED",
            context="expired runtime-verification snapshot",
        )

        expired_replay_status, expired_replay = request_map_runtime_control(
            ui_url,
            "POST",
            verification_path,
            verification_token,
            body=verification_body,
            idempotency_key=verification_key,
        )
        assert_status(
            expired_replay_status,
            200,
            expired_replay,
            "replay expired runtime verification through UI proxy",
        )
        expired_replay_data = expired_replay.get("data", {})
        if not (
            MapFixtureHandler.verification_calls == 3
            and expired_replay_data.get("verificationId")
            == expired_verification_id
            and expired_replay_data.get("idempotentReplay") is True
            and expired_replay_data.get("fresh") is False
            and expired_replay_data.get("verifiedAt")
            == verification_data.get("verifiedAt")
            and expired_replay_data.get("freshUntil")
            == verification_data.get("freshUntil")
            and len(MapFixtureHandler.runtime_verification_history) == 1
        ):
            raise RuntimeError(
                "Vite runtime-verification expired replay renewed the old receipt"
            )

        expired_close_body = json.dumps(
            {
                "reason": "reject expired controlled reload verification",
                "verificationReference": "RUNBOOK-UI-CLOSE-EXPIRED",
                "expectedActive": expected_verified_active,
                "runtimeVerificationId": expired_verification_id,
            },
            separators=(",", ":"),
        ).encode("utf-8")
        expired_close_path = (
            "/api/v1/map-runtime/maintenance-windows/"
            f"{MapFixtureHandler.maintenance_window_id}/close"
        )
        expired_close_status, expired_close = request_map_runtime_control(
            ui_url,
            "POST",
            expired_close_path,
            "operations-ui-smoke-close-token",
            body=expired_close_body,
            idempotency_key="operations-ui-smoke-expired-close-window",
        )
        assert_status(
            expired_close_status,
            412,
            expired_close,
            "reject expired Close through UI proxy",
        )
        if not (
            expired_close.get("error", {}).get("code")
            == "MAP_RUNTIME_VERIFICATION_EXPIRED"
            and MapFixtureHandler.close_calls == 0
            and MapFixtureHandler.maintenance_window_closed is False
        ):
            raise RuntimeError("expired Close proxy did not fail closed")

        reverification_key = "operations-ui-smoke-runtime-reverification"
        reverification_status, reverification = request_map_runtime_control(
            ui_url,
            "POST",
            verification_path,
            verification_token,
            body=verification_body,
            idempotency_key=reverification_key,
        )
        assert_status(
            reverification_status,
            201,
            reverification,
            "create fresh runtime reverification through UI proxy",
        )
        reverification_data = reverification.get("data", {})
        if not (
            MapFixtureHandler.verification_calls == 4
            and MapFixtureHandler.last_verification_idempotency_key
            == reverification_key
            and MapFixtureHandler.last_verification_body == verification_body
            and reverification_data.get("verificationId")
            == MapFixtureHandler.reverified_runtime_verification_id
            and reverification_data.get("verificationId")
            != expired_verification_id
            and reverification_data.get("idempotentReplay") is False
            and reverification_data.get("fresh") is True
            and set(reverification_data) == expected_verification_receipt_fields
            and MapFixtureHandler.runtime_verification_history
            == [
                MapFixtureHandler.reverified_runtime_verification_id,
                expired_verification_id,
            ]
        ):
            raise RuntimeError(
                "new runtime-verification key did not create a fresh receipt"
            )

        reverified_snapshot_status, reverified_snapshot_payload = (
            request_map_runtime_control(
                ui_url,
                "GET",
                "/api/v1/map-runtime/maintenance",
                control_token,
            )
        )
        assert_status(
            reverified_snapshot_status,
            200,
            reverified_snapshot_payload,
            "read fresh reverified maintenance snapshot",
        )
        assert_runtime_verification_snapshot(
            reverified_snapshot_payload,
            required=True,
            satisfied=True,
            context="fresh reverified maintenance snapshot",
        )

        reverified_audit_status, reverified_audit = request_map_runtime_control(
            ui_url,
            "GET",
            audit_path,
            control_token,
        )
        assert_status(
            reverified_audit_status,
            200,
            reverified_audit,
            "read reverified audit history through UI proxy",
        )
        reverified_audit_items = reverified_audit.get("data", {}).get("items", [])
        if not (
            MapFixtureHandler.verification_audit_list_calls == 2
            and MapFixtureHandler.last_verification_audit_list_path == audit_path
            and len(reverified_audit_items) == 2
            and reverified_audit_items[0].get("verificationId")
            == MapFixtureHandler.reverified_runtime_verification_id
            and reverified_audit_items[0].get("fresh") is True
            and reverified_audit_items[1].get("verificationId")
            == expired_verification_id
            and reverified_audit_items[1].get("fresh") is False
            and all(
                set(item) == expected_audit_fields for item in reverified_audit_items
            )
        ):
            raise RuntimeError(
                "reverified audit history lost newest-first FRESH/EXPIRED states"
            )

        close_body = json.dumps(
            {
                "reason": "resume after controlled reload verification",
                "verificationReference": "RUNBOOK-UI-CLOSE-42",
                "expectedActive": expected_verified_active,
                "runtimeVerificationId": (
                    MapFixtureHandler.runtime_verification_id
                ),
            },
            separators=(",", ":"),
        ).encode("utf-8")
        close_token = "operations-ui-smoke-close-token"
        close_key = "operations-ui-smoke-close-window"
        close_path = (
            "/api/v1/map-runtime/maintenance-windows/"
            f"{MapFixtureHandler.maintenance_window_id}/close"
        )
        close_status, close_receipt = request_map_runtime_control(
            ui_url,
            "POST",
            close_path,
            close_token,
            body=close_body,
            idempotency_key=close_key,
        )
        assert_status(
            close_status,
            200,
            close_receipt,
            "close verified maintenance window through UI proxy",
        )
        close_data = close_receipt.get("data", {})
        closed_window = close_data.get("window")
        if not (
            MapFixtureHandler.close_calls == 1
            and MapFixtureHandler.last_close_path == close_path
            and MapFixtureHandler.last_close_authorization
            == f"Bearer {close_token}"
            and MapFixtureHandler.last_close_idempotency_key == close_key
            and MapFixtureHandler.last_close_content_type == "application/json"
            and MapFixtureHandler.last_close_body == close_body
            and set(close_data) == {"window", "idempotentReplay", "admissionPaused"}
            and isinstance(closed_window, dict)
            and closed_window == MapFixtureHandler.maintenance_window()
            and closed_window.get("runtimeVerificationId")
            == MapFixtureHandler.runtime_verification_id
            and close_data.get("idempotentReplay") is False
            and close_data.get("admissionPaused") is False
        ):
            raise RuntimeError(
                "Vite Close proxy lost its exact runtimeVerificationId body or receipt"
            )
        closed_snapshot_status, closed_snapshot_payload = (
            request_map_runtime_control(
                ui_url,
                "GET",
                "/api/v1/map-runtime/maintenance",
                control_token,
            )
        )
        assert_status(
            closed_snapshot_status,
            200,
            closed_snapshot_payload,
            "read maintenance snapshot after Close",
        )
        closed_snapshot = assert_runtime_verification_snapshot(
            closed_snapshot_payload,
            required=False,
            satisfied=False,
            context="closed maintenance snapshot",
        )
        if closed_snapshot.get("window") is not None:
            raise RuntimeError("closed snapshot still exposed an OPEN window")
        windows_status, windows_payload = request_map_runtime_control(
            ui_url,
            "GET",
            "/api/v1/map-runtime/maintenance-windows",
            control_token,
        )
        assert_status(
            windows_status,
            200,
            windows_payload,
            "read closed maintenance window history",
        )
        window_items = windows_payload.get("data", {}).get("items", [])
        if window_items != [closed_window]:
            raise RuntimeError(
                "maintenance window history lost runtimeVerificationId"
            )

        external_order_id = f"UI-SMOKE-{int(time.time() * 1000)}"
        create_status, created = request_json(
            ui_url,
            "POST",
            "/api/v1/transport-orders",
            {
                "externalOrderId": external_order_id,
                "sourceSystem": "OPERATIONS_UI_SMOKE",
                "pickupLocationCode": "PICK-01",
                "dropoffLocationCode": "DROP-01",
                "priority": 70,
            },
        )
        assert_status(create_status, 202, created, "create order through UI proxy")

        vehicle_status, vehicles = request_json(ui_url, "GET", "/api/v1/vehicles")
        assert_status(vehicle_status, 200, vehicles, "list vehicles through UI proxy")
        order_status, orders = request_json(
            ui_url, "GET", "/api/v1/transport-orders"
        )
        assert_status(order_status, 200, orders, "list orders through UI proxy")
        map_status, active_map = request_json(
            ui_url, "GET", "/api/v1/maps/current/ui-map"
        )
        assert_status(map_status, 200, active_map, "load map through UI proxy")
        source_bytes = SOURCE_MAP.read_bytes()
        draft_status, draft_validation = validate_raw_draft(ui_url, source_bytes)
        assert_status(
            draft_status,
            200,
            draft_validation,
            "validate source draft through UI proxy",
        )

        vehicle_items = vehicles["data"]["items"]
        order_items = orders["data"]["items"]
        if not any(item.get("vehicleId") == "sim_amr_001" for item in vehicle_items):
            raise RuntimeError("demo vehicle was not returned through the UI proxy")
        if not any(
            item.get("externalOrderId") == external_order_id for item in order_items
        ):
            raise RuntimeError("created order was not returned through the UI proxy")
        ui_map = active_map.get("data", {}).get("uiMap", {})
        runtime = active_map.get("data", {}).get("runtime", {})
        if not (
            ui_map.get("schemaVersion") == "mhs.ui-map/v1"
            and runtime.get("siteCode") == "SITE_DEMO"
            and runtime.get("mapVersion") == "0.1.0"
            and len(ui_map.get("floors", [])) == 2
            and len(ui_map.get("waypoints", [])) == 6
            and len(ui_map.get("sourceLanes", [])) == 5
            and len(ui_map.get("directedLanes", [])) == 10
            and len(ui_map.get("locations", [])) == 3
        ):
            raise RuntimeError("Map Studio proxy returned an invalid UI read model")
        draft_data = draft_validation.get("data", {})
        canonical_source = draft_data.get("canonicalSource")
        if not (
            draft_validation.get("success") is True
            and draft_data.get("valid") is True
            and draft_data.get("issues") == []
            and isinstance(canonical_source, str)
            and hashlib.sha256(canonical_source.encode("utf-8")).hexdigest()
            == draft_data.get("sourceSha256")
        ):
            raise RuntimeError("Map Studio proxy returned an invalid draft validation")
        if MapFixtureHandler.last_validation_source != source_bytes:
            raise RuntimeError("Vite map proxy rewrote the raw draft source bytes")

        canonical_bytes = canonical_source.encode("utf-8")
        canonical_sha256 = str(draft_data["sourceSha256"])
        save_status, saved_draft = persist_raw_draft(
            ui_url, canonical_bytes, canonical_sha256
        )
        assert_status(
            save_status, 201, saved_draft, "save canonical DRAFT through UI proxy"
        )
        catalog_status, draft_catalog = request_json(
            ui_url, "GET", "/api/v1/maps/versions"
        )
        assert_status(
            catalog_status, 200, draft_catalog, "list DRAFT catalog through UI proxy"
        )
        source_url = saved_draft.get("data", {}).get("sourceUrl")
        if not isinstance(source_url, str):
            raise RuntimeError("authoring save receipt omitted sourceUrl")
        reopen_status, reopened_draft = request_json(ui_url, "GET", source_url)
        assert_status(
            reopen_status, 200, reopened_draft, "reopen exact DRAFT source through UI proxy"
        )
        catalog_items = draft_catalog.get("data", {}).get("items", [])
        reopened_data = reopened_draft.get("data", {})
        if not (
            saved_draft.get("data", {}).get("status") == "DRAFT"
            and saved_draft.get("data", {}).get("idempotentReplay") is False
            and len(catalog_items) == 1
            and catalog_items[0].get("sourceUrl") == source_url
            and "canonicalSource" not in catalog_items[0]
            and reopened_data.get("canonicalSource") == canonical_source
            and reopened_data.get("sourceSha256") == canonical_sha256
        ):
            raise RuntimeError("Map Studio authoring proxy lost its DRAFT identity")
        if MapFixtureHandler.last_persisted_source != canonical_bytes:
            raise RuntimeError("Vite authoring proxy rewrote canonical DRAFT bytes")
        if MapFixtureHandler.last_persisted_sha256 != canonical_sha256:
            raise RuntimeError("Vite authoring proxy lost X-Map-Source-Sha256")

        map_version_id = saved_draft.get("data", {}).get("mapVersionId")
        if not isinstance(map_version_id, str):
            raise RuntimeError("authoring save receipt omitted mapVersionId")
        compile_status, compiled_draft = compile_persisted_draft(
            ui_url, map_version_id, canonical_sha256
        )
        assert_status(
            compile_status,
            200,
            compiled_draft,
            "compile persisted DRAFT through UI proxy",
        )
        compiled_data = compiled_draft.get("data", {})
        if not (
            compiled_data.get("mapVersionId") == map_version_id
            and compiled_data.get("status") == "VALIDATED"
            and compiled_data.get("sourceSha256") == canonical_sha256
            and compiled_data.get("compilerVersion")
            == "mhs-map-compiler/0.2.0"
            and isinstance(compiled_data.get("manifestSha256"), str)
            and len(compiled_data["manifestSha256"]) == 64
            and compiled_data.get("idempotentReplay") is False
            and not any("artifact" in key.lower() for key in compiled_data)
        ):
            raise RuntimeError("Map Studio compile receipt lost its fenced identity")
        if MapFixtureHandler.last_compile_body != b"":
            raise RuntimeError("Map Studio compile proxy added a request body")
        if MapFixtureHandler.last_compile_sha256 != canonical_sha256:
            raise RuntimeError("Map Studio compile proxy lost X-Map-Source-Sha256")

        validated_catalog_status, validated_catalog = request_json(
            ui_url, "GET", "/api/v1/maps/versions"
        )
        assert_status(
            validated_catalog_status,
            200,
            validated_catalog,
            "refresh VALIDATED catalog through UI proxy",
        )
        validated_items = validated_catalog.get("data", {}).get("items", [])
        if not (
            len(validated_items) == 1
            and validated_items[0].get("status") == "VALIDATED"
            and validated_items[0].get("compilerVersion")
            == compiled_data.get("compilerVersion")
            and validated_items[0].get("manifestSha256")
            == compiled_data.get("manifestSha256")
        ):
            raise RuntimeError("compiled lifecycle identity was not visible in catalog")

        replay_status, compile_replay = compile_persisted_draft(
            ui_url, map_version_id, canonical_sha256
        )
        assert_status(
            replay_status,
            200,
            compile_replay,
            "replay persisted map compilation through UI proxy",
        )
        if compile_replay.get("data", {}).get("idempotentReplay") is not True:
            raise RuntimeError("compile exact replay was not reported as idempotent")
        advanced_save_status, advanced_save = persist_raw_draft(
            ui_url, canonical_bytes, canonical_sha256
        )
        assert_status(
            advanced_save_status,
            200,
            advanced_save,
            "replay source after VALIDATED transition through UI proxy",
        )
        if not (
            advanced_save.get("data", {}).get("status") == "VALIDATED"
            and advanced_save.get("data", {}).get("idempotentReplay") is True
        ):
            raise RuntimeError("exact source replay regressed VALIDATED to DRAFT")
        runtime_after_status, runtime_after = request_json(
            ui_url, "GET", "/api/v1/maps/current/ui-map"
        )
        assert_status(
            runtime_after_status,
            200,
            runtime_after,
            "reload ACTIVE runtime after authoring compile",
        )
        if runtime_after.get("data", {}).get("runtime") != runtime:
            raise RuntimeError("authoring compile changed the ACTIVE runtime identity")

        manifest_sha256 = compiled_data.get("manifestSha256")
        if not isinstance(manifest_sha256, str):
            raise RuntimeError("compiled candidate omitted manifest identity")
        preview_status, candidate_preview = review_compiled_candidate(
            ui_url,
            map_version_id,
            "ui-map",
            canonical_sha256,
            manifest_sha256,
        )
        assert_status(
            preview_status,
            200,
            candidate_preview,
            "strictly preview compiled candidate through UI proxy",
        )
        preview_data = candidate_preview.get("data", {})
        preview_identity = preview_data.get("candidate", {})
        preview_ui_map = preview_data.get("uiMap", {})
        if not (
            preview_identity.get("mapVersionId") == map_version_id
            and preview_identity.get("status") == "VALIDATED"
            and preview_identity.get("sourceSha256") == canonical_sha256
            and preview_identity.get("manifestSha256") == manifest_sha256
            and preview_ui_map.get("schemaVersion") == "mhs.ui-map/v1"
            and preview_ui_map.get("sourceSha256") == canonical_sha256
            and not any("uri" in key.lower() for key in preview_identity)
        ):
            raise RuntimeError("candidate preview lost its strict artifact identity")

        impact_status, candidate_impact = review_compiled_candidate(
            ui_url,
            map_version_id,
            "impact",
            canonical_sha256,
            manifest_sha256,
        )
        assert_status(
            impact_status,
            200,
            candidate_impact,
            "review candidate impact through UI proxy",
        )
        impact_data = candidate_impact.get("data", {})
        baseline = impact_data.get("baseline")
        current_published = impact_data.get("currentPublished")
        if not (
            impact_data.get("policyVersion") == "mhs.map-impact/v1"
            and impact_data.get("candidate") == preview_identity
            and impact_data.get("level") == "NONE"
            and impact_data.get("totalChanges") == 0
            and impact_data.get("changes") == []
            and impact_data.get("changesTruncated") is False
            and impact_data.get("publishEligible") is True
            and isinstance(baseline, dict)
            and baseline.get("activationGeneration") == runtime["activationGeneration"]
            and isinstance(current_published, dict)
            and current_published.get("mapVersionId") == runtime["mapVersionId"]
        ):
            raise RuntimeError("candidate impact lost its ACTIVE/PUBLISHED review fence")
        confirmation = {
            "impactSha256": impact_data["impactSha256"],
            "expectedActive": {
                key: baseline[key]
                for key in (
                    "mapVersionId",
                    "sourceSha256",
                    "manifestSha256",
                    "activationGeneration",
                )
            },
            "expectedPublished": {
                key: current_published[key]
                for key in (
                    "mapVersionId",
                    "sourceSha256",
                    "manifestSha256",
                )
            },
        }
        publish_status, published_candidate = publish_compiled_candidate(
            ui_url,
            map_version_id,
            canonical_sha256,
            manifest_sha256,
            confirmation,
        )
        assert_status(
            publish_status,
            200,
            published_candidate,
            "publish reviewed candidate through UI proxy",
        )
        published_data = published_candidate.get("data", {})
        published_active = published_data.get("active")
        if not (
            published_data.get("candidate", {}).get("status") == "PUBLISHED"
            and published_data.get("impactSha256") == impact_data["impactSha256"]
            and published_data.get("idempotentReplay") is False
            and published_data.get("runtimeChanged") is False
            and isinstance(published_active, dict)
            and published_active.get("status") == "ARCHIVED"
            and all(
                published_active.get(key) == baseline.get(key)
                for key in (
                    "mapVersionId",
                    "siteCode",
                    "mapVersion",
                    "mapName",
                    "sourceSha256",
                    "compilerVersion",
                    "manifestSha256",
                    "activationGeneration",
                )
            )
        ):
            raise RuntimeError("candidate Publish receipt impersonated runtime activation")
        replay_publish_status, replayed_publish = publish_compiled_candidate(
            ui_url,
            map_version_id,
            canonical_sha256,
            manifest_sha256,
            confirmation,
        )
        assert_status(
            replay_publish_status,
            200,
            replayed_publish,
            "replay candidate Publish through UI proxy",
        )
        if replayed_publish.get("data", {}).get("idempotentReplay") is not True:
            raise RuntimeError("candidate Publish exact replay was not idempotent")

        published_catalog_status, published_catalog = request_json(
            ui_url, "GET", "/api/v1/maps/versions"
        )
        assert_status(
            published_catalog_status,
            200,
            published_catalog,
            "refresh PUBLISHED catalog through UI proxy",
        )
        published_items = published_catalog.get("data", {}).get("items", [])
        runtime_published_status, runtime_published = request_json(
            ui_url, "GET", "/api/v1/maps/current/ui-map"
        )
        assert_status(
            runtime_published_status,
            200,
            runtime_published,
            "reload ACTIVE runtime after candidate Publish",
        )
        runtime_published_identity = runtime_published.get("data", {}).get("runtime")
        if not (
            len(published_items) == 1
            and published_items[0].get("status") == "PUBLISHED"
            and isinstance(runtime_published_identity, dict)
            and runtime_published_identity.get("status") == "ARCHIVED"
            and all(
                runtime_published_identity.get(key) == runtime.get(key)
                for key in (
                    "mapVersionId",
                    "siteCode",
                    "mapVersion",
                    "sourceSha256",
                    "compilerVersion",
                    "manifestSha256",
                    "activationGeneration",
                    "uiMapUrl",
                )
            )
        ):
            raise RuntimeError("candidate Publish changed ACTIVE runtime or missed catalog")
        if (
            MapFixtureHandler.last_candidate_source_sha256 != canonical_sha256
            or MapFixtureHandler.last_candidate_manifest_sha256 != manifest_sha256
            or MapFixtureHandler.last_publish_content_type != "application/json"
            or MapFixtureHandler.last_publish_body
            != json.dumps(confirmation, separators=(",", ":")).encode("utf-8")
        ):
            raise RuntimeError("Vite candidate proxy rewrote review identity or Publish body")

        print(
            json.dumps(
                {
                    "success": True,
                    "data": {
                        "ui": ui_url,
                        "kernel": kernel_url,
                        "mapProxyVerified": True,
                        "draftValidationProxyVerified": True,
                        "draftRawBytesPreserved": True,
                        "draftSaveProxyVerified": True,
                        "draftCatalogProxyVerified": True,
                        "draftExactSourceReopenVerified": True,
                        "draftCanonicalBytesPreserved": True,
                        "draftShaHeaderPreserved": True,
                        "draftCompileProxyVerified": True,
                        "draftCompileBodyEmpty": True,
                        "draftCompileShaHeaderPreserved": True,
                        "draftValidatedCatalogVerified": True,
                        "draftCompileReplayVerified": True,
                        "draftAdvancedSaveReplayVerified": True,
                        "draftCompileRuntimeIsolated": True,
                        "candidatePreviewProxyVerified": True,
                        "candidateImpactProxyVerified": True,
                        "candidatePublishProxyVerified": True,
                        "candidatePublishReplayVerified": True,
                        "candidateIdentityHeadersPreserved": True,
                        "candidatePublishBodyPreserved": True,
                        "candidatePublishRuntimeIsolated": True,
                        "candidateActiveCatalogArchiveVerified": True,
                        "mapRuntimeProxyVerified": True,
                        "mapRuntimeAuthorizationPreserved": True,
                        "mapRuntimeIdempotencyKeyPreserved": True,
                        "mapRuntimeBodyPreserved": True,
                        "mapActivationCommandProxyVerified": True,
                        "mapActivationExecutionAuthorizationPreserved": True,
                        "mapActivationExecutionIdempotencyKeyPreserved": True,
                        "mapActivationExecutionBodyPreserved": True,
                        "mapActivationExecutionReceiptVerified": True,
                        "mapActivationExecutionReplayProxyVerified": True,
                        "mapRuntimeVerificationProxySnapshotStatesVerified": True,
                        "mapRuntimeVerificationProxyVerified": True,
                        "mapRuntimeVerificationAuthorizationPreserved": True,
                        "mapRuntimeVerificationIdempotencyKeyPreserved": True,
                        "mapRuntimeVerificationBodyPreserved": True,
                        "mapRuntimeVerificationReceiptVerified": True,
                        "mapRuntimeVerificationReplayProxyVerified": True,
                        "mapRuntimeVerificationAuditReadProxyVerified": True,
                        "mapRuntimeVerificationAuditLimitQueryPreserved": True,
                        "mapRuntimeExpiredCloseProxyRejected": True,
                        "mapRuntimeReverificationProxyVerified": True,
                        "mapRuntimeVerifiedCloseBindingProxyVerified": True,
                        "runtimeVerificationUiExercise": (
                            "PROXY_ONLY_REACT_BEHAVIOR_COVERED_BY_FRONTEND_TEST"
                        ),
                        "vehicles": len(vehicle_items),
                        "orders": len(order_items),
                        "externalOrderId": external_order_id,
                    },
                },
                ensure_ascii=False,
            )
        )
        return 0
    except (FileNotFoundError, RuntimeError) as exc:
        print(str(exc), file=sys.stderr)
        return 2
    finally:
        if ui_started:
            subprocess.run(
                ["docker", "stop", "--time", "3", container_name],
                cwd=ROOT,
                capture_output=True,
                text=True,
                check=False,
            )
        if kernel.poll() is None:
            kernel.terminate()
            try:
                kernel.wait(timeout=5)
            except subprocess.TimeoutExpired:
                kernel.kill()
                kernel.wait(timeout=5)
        map_fixture.shutdown()
        map_fixture.server_close()
        map_thread.join(timeout=5)


if __name__ == "__main__":
    raise SystemExit(main())
