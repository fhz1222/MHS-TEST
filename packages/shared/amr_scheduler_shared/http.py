"""Small stdlib HTTP helpers for skeleton services."""

from __future__ import annotations

import json
from http.server import BaseHTTPRequestHandler
from typing import Any


def envelope(data: Any, request_id: str = "local") -> dict[str, Any]:
    return {
        "success": True,
        "data": data,
        "error": None,
        "requestId": request_id,
    }


def error_envelope(code: str, message: str, request_id: str = "local") -> dict[str, Any]:
    return {
        "success": False,
        "data": None,
        "error": {
            "code": code,
            "message": message,
        },
        "requestId": request_id,
    }


class JsonHandler(BaseHTTPRequestHandler):
    server_version = "amr-scheduler/0.1"

    def read_json(self) -> dict[str, Any]:
        length = int(self.headers.get("Content-Length", "0"))
        if length == 0:
            return {}
        raw = self.rfile.read(length)
        return json.loads(raw.decode("utf-8"))

    def write_json(self, status: int, payload: dict[str, Any]) -> None:
        body = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format: str, *args: Any) -> None:
        # Keep local service output compact until structured logging is wired.
        print(f"{self.address_string()} - {format % args}")

