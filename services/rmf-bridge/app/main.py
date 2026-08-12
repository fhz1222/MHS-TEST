from __future__ import annotations

import sys
from http.server import ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))

from amr_scheduler_shared.config import ServiceConfig
from amr_scheduler_shared.http import JsonHandler, envelope, error_envelope
from amr_scheduler_shared.ids import new_id


class RmfBridgeHandler(JsonHandler):
    def do_GET(self) -> None:
        path = urlparse(self.path).path
        if path == "/healthz":
            self.write_json(200, envelope({"status": "ok", "service": "rmf-bridge", "mode": "stub"}))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        if path == "/internal/v1/tasks":
            body = self.read_json()
            self.write_json(
                202,
                envelope(
                    {
                        "rmfTaskId": new_id("rmf_task"),
                        "transportOrderId": body.get("orderId"),
                        "assignedVehicleId": "sim_amr_001",
                        "status": "AWARDED_STUB",
                    }
                ),
            )
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))


def main() -> None:
    config = ServiceConfig.from_env("rmf-bridge", 8083)
    server = ThreadingHTTPServer((config.host, config.port), RmfBridgeHandler)
    print(f"rmf-bridge listening on {config.host}:{config.port}")
    server.serve_forever()


if __name__ == "__main__":
    main()

