from __future__ import annotations

import sys
from http.server import ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))

from amr_scheduler_shared.config import ServiceConfig
from amr_scheduler_shared.http import JsonHandler, envelope, error_envelope

from app.builder import build_order_from_segment
from app.publisher import publish_order


class GatewayHandler(JsonHandler):
    def do_GET(self) -> None:
        path = urlparse(self.path).path
        if path == "/healthz":
            self.write_json(200, envelope({"status": "ok", "service": "vda5050-gateway"}))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        if path == "/internal/v1/route-segments/build-vda-order":
            try:
                order = build_order_from_segment(self.read_json())
            except KeyError as exc:
                self.write_json(400, error_envelope("VALIDATION_ERROR", f"Missing field: {exc.args[0]}"))
                return
            self.write_json(200, envelope({"vda5050Order": order, "publishMode": "dry_run"}))
            return
        if path == "/internal/v1/route-segments/publish-vda-order":
            try:
                order = build_order_from_segment(self.read_json())
                result = publish_order(order)
            except KeyError as exc:
                self.write_json(400, error_envelope("VALIDATION_ERROR", f"Missing field: {exc.args[0]}"))
                return
            except RuntimeError as exc:
                self.write_json(503, error_envelope("PUBLISH_FAILED", str(exc)))
                return
            self.write_json(202, envelope({"vda5050Order": order, "publishResult": result.to_api()}))
            return
        if path == "/internal/v1/vda5050/orders/publish":
            try:
                order = self.read_json()
                result = publish_order(order)
            except KeyError as exc:
                self.write_json(400, error_envelope("VALIDATION_ERROR", f"Missing field: {exc.args[0]}"))
                return
            except RuntimeError as exc:
                self.write_json(503, error_envelope("PUBLISH_FAILED", str(exc)))
                return
            self.write_json(202, envelope({"vda5050Order": order, "publishResult": result.to_api()}))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))


def main() -> None:
    config = ServiceConfig.from_env("vda5050-gateway", 8082)
    server = ThreadingHTTPServer((config.host, config.port), GatewayHandler)
    print(f"vda5050-gateway listening on {config.host}:{config.port}")
    server.serve_forever()


if __name__ == "__main__":
    main()
