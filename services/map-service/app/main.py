from __future__ import annotations

import sys
from http.server import ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))

from amr_scheduler_shared.config import ServiceConfig
from amr_scheduler_shared.http import JsonHandler, envelope, error_envelope


class MapHandler(JsonHandler):
    def do_GET(self) -> None:
        path = urlparse(self.path).path
        if path == "/healthz":
            self.write_json(200, envelope({"status": "ok", "service": "map-service"}))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        if path == "/internal/v1/maps/validate-json":
            body = self.read_json()
            issues = []
            for key in ("site", "mapVersion", "floors", "waypoints", "lanes", "locations"):
                if key not in body:
                    issues.append({"code": "MISSING_SECTION", "severity": "ERROR", "message": f"Missing {key}"})
            self.write_json(200, envelope({"valid": not issues, "issues": issues}))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))


def main() -> None:
    config = ServiceConfig.from_env("map-service", 8084)
    server = ThreadingHTTPServer((config.host, config.port), MapHandler)
    print(f"map-service listening on {config.host}:{config.port}")
    server.serve_forever()


if __name__ == "__main__":
    main()

