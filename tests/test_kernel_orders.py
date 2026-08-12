from __future__ import annotations

import sys
import importlib.util
import os
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "packages/shared"))
sys.path.insert(0, str(ROOT / "services/kernel-service"))

from amr_scheduler_shared.domain import TransportOrderStatus


def load_orders_module():
    path = ROOT / "services/kernel-service/app/orders.py"
    spec = importlib.util.spec_from_file_location("kernel_orders", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    sys.modules["kernel_orders"] = module
    spec.loader.exec_module(module)
    return module


def test_create_and_update_order() -> None:
    orders = load_orders_module()
    order = orders.create_transport_order(
        {
            "externalOrderId": "WMS-TEST-001",
            "sourceSystem": "WMS",
            "pickupLocationCode": "PICK-01",
            "dropoffLocationCode": "DROP-01",
            "priority": 50,
        }
    )

    assert order.status == TransportOrderStatus.ACCEPTED
    assert order.pickup_location_code == "PICK-01"

    changed = orders.change_order_status(order.order_id, TransportOrderStatus.PAUSED)
    assert changed is not None
    assert changed.status == TransportOrderStatus.PAUSED

    reprioritized = orders.change_order_priority(order.order_id, 90)
    assert reprioritized is not None
    assert reprioritized.priority == 90


def test_dispatch_order_writes_vda_outbox() -> None:
    orders = load_orders_module()
    with tempfile.TemporaryDirectory() as outbox:
        os.environ["VDA5050_OUTBOX_DIR"] = outbox
        order = orders.create_transport_order(
            {
                "externalOrderId": "WMS-TEST-002",
                "sourceSystem": "WMS",
                "pickupLocationCode": "PICK-01",
                "dropoffLocationCode": "DROP-01",
            }
        )

        result = orders.dispatch_transport_order(order.order_id)

        assert result is not None
        assert result.order.status == TransportOrderStatus.ASSIGNED
        assert result.order.assigned_vehicle_id == "sim_amr_001"
        assert result.vda_order["orderId"] == f"vda_{order.order_id}"
        assert result.publish_topic == "vda5050/v3/demo/sim-001/order"
        assert result.outbox_path.exists()
        assert result.route_segment.nodes[1].actions[0]["actionType"] == "pick"
        assert result.route_segment.nodes[-1].actions[0]["actionType"] == "drop"


def test_complete_order_from_vda_state() -> None:
    orders = load_orders_module()
    with tempfile.TemporaryDirectory() as outbox:
        os.environ["VDA5050_OUTBOX_DIR"] = outbox
        order = orders.create_transport_order(
            {
                "externalOrderId": "WMS-TEST-003",
                "sourceSystem": "WMS",
                "pickupLocationCode": "PICK-01",
                "dropoffLocationCode": "DROP-01",
            }
        )
        result = orders.dispatch_transport_order(order.order_id)
        assert result is not None

        completed = orders.complete_order_from_vda_state(
            {
                "manufacturer": "demo",
                "serialNumber": "sim-001",
                "orderId": result.vda_order["orderId"],
                "orderUpdateId": result.vda_order["orderUpdateId"],
                "lastNodeId": "N-DROP-01",
                "lastNodeSequenceId": 8,
                "errors": [],
            }
        )

        assert completed is not None
        assert completed.status == TransportOrderStatus.COMPLETED
        assert completed.current_node_id == "N-DROP-01"
        assert completed.current_node_sequence_id == 8
        assert completed.completed_steps == completed.total_steps
