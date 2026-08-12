from __future__ import annotations

import sys
from http.server import ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))

from amr_scheduler_shared.config import ServiceConfig
from amr_scheduler_shared.domain import TransportOrderStatus
from amr_scheduler_shared.http import JsonHandler, envelope, error_envelope

from app.orders import (
    change_order_priority,
    change_order_status,
    create_transport_order,
    dispatch_transport_order,
    get_order,
    list_orders,
    list_vehicles,
)


class KernelHandler(JsonHandler):
    def do_GET(self) -> None:
        path = urlparse(self.path).path
        if path == "/healthz":
            self.write_json(200, envelope({"status": "ok", "service": "kernel-service"}))
            return
        if path == "/api/v1/transport-orders":
            self.write_json(200, envelope({"items": [order.to_api() for order in list_orders()]}))
            return
        if path.startswith("/api/v1/transport-orders/"):
            order_id = path.rsplit("/", 1)[-1]
            order = get_order(order_id)
            if order is None:
                self.write_json(404, error_envelope("ORDER_NOT_FOUND", "Transport order not found"))
                return
            self.write_json(200, envelope(order.to_api()))
            return
        if path == "/api/v1/vehicles":
            self.write_json(200, envelope({"items": [vehicle.to_api() for vehicle in list_vehicles()]}))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        if path == "/api/v1/transport-orders":
            self._create_transport_order()
            return
        if path.startswith("/api/v1/transport-orders/") and path.endswith("/dispatch-dry-run"):
            self._dispatch_order_dry_run()
            return
        if path.startswith("/api/v1/transport-orders/") and path.endswith("/cancel"):
            self._change_order_status(TransportOrderStatus.CANCELED)
            return
        if path.startswith("/api/v1/transport-orders/") and path.endswith("/pause"):
            self._change_order_status(TransportOrderStatus.PAUSED)
            return
        if path.startswith("/api/v1/transport-orders/") and path.endswith("/resume"):
            self._change_order_status(TransportOrderStatus.DISPATCHING)
            return
        if path.startswith("/api/v1/transport-orders/") and path.endswith("/reassign"):
            self._change_order_status(TransportOrderStatus.RECOVERING)
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))

    def do_PATCH(self) -> None:
        path = urlparse(self.path).path
        if path.startswith("/api/v1/transport-orders/") and path.endswith("/priority"):
            order_id = path.split("/")[-2]
            body = self.read_json()
            order = change_order_priority(order_id, int(body["priority"]))
            if order is None:
                self.write_json(404, error_envelope("ORDER_NOT_FOUND", "Transport order not found"))
                return
            self.write_json(200, envelope(order.to_api()))
            return
        self.write_json(404, error_envelope("NOT_FOUND", "Route not found"))

    def _create_transport_order(self) -> None:
        body = self.read_json()
        try:
            order = create_transport_order(body)
        except ValueError as exc:
            self.write_json(400, error_envelope("VALIDATION_ERROR", str(exc)))
            return
        dispatch_transport_order(order.order_id)
        self.write_json(202, envelope(order.to_api()))

    def _dispatch_order_dry_run(self) -> None:
        parts = urlparse(self.path).path.split("/")
        order_id = parts[4]
        result = dispatch_transport_order(order_id)
        if result is None:
            self.write_json(404, error_envelope("ORDER_NOT_FOUND", "Transport order not found"))
            return
        self.write_json(202, envelope(result.to_api()))

    def _change_order_status(self, status: TransportOrderStatus) -> None:
        parts = urlparse(self.path).path.split("/")
        order_id = parts[4]
        order = change_order_status(order_id, status)
        if order is None:
            self.write_json(404, error_envelope("ORDER_NOT_FOUND", "Transport order not found"))
            return
        self.write_json(202, envelope(order.to_api()))


def main() -> None:
    config = ServiceConfig.from_env("kernel-service", 8080)
    server = ThreadingHTTPServer((config.host, config.port), KernelHandler)
    print(f"kernel-service listening on {config.host}:{config.port}")
    server.serve_forever()


if __name__ == "__main__":
    main()
