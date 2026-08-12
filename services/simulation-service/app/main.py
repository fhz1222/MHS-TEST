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


SIMULATIONS: dict[str, dict[str, object]] = {}


class SimulationHandler(JsonHandler):
    def do_GET(self) -> None:
        path = urlparse(self.path).path
        if path == "/healthz":
            self.write_json(200, envelope({"status": "ok", "service": "simulation-service"}))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        if path == "/api/v1/simulations":
            body = self.read_json()
            simulation = {
                "simulationId": new_id("sim"),
                "status": "CREATED",
                "scenarioName": body.get("scenarioName", "unnamed"),
            }
            SIMULATIONS[str(simulation["simulationId"])] = simulation
            self.write_json(201, envelope(simulation))
            return
        if path.startswith("/api/v1/simulations/") and path.endswith("/start"):
            simulation_id = path.split("/")[-2]
            simulation = SIMULATIONS.get(simulation_id)
            if simulation is None:
                self.write_json(404, error_envelope("SIMULATION_NOT_FOUND", "Simulation not found"))
                return
            simulation["status"] = "STARTING"
            self.write_json(202, envelope(simulation))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))


def main() -> None:
    config = ServiceConfig.from_env("simulation-service", 8085)
    server = ThreadingHTTPServer((config.host, config.port), SimulationHandler)
    print(f"simulation-service listening on {config.host}:{config.port}")
    server.serve_forever()


if __name__ == "__main__":
    main()

