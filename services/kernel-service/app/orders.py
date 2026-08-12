from __future__ import annotations

import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))

from amr_scheduler_shared.domain import TaskStep, TaskStepStatus, TransportOrder, TransportOrderStatus, Vehicle, VehicleStatus
from amr_scheduler_shared.ids import new_id

from app.dispatch import DispatchResult, dispatch_order_dry_run


ORDERS: dict[str, TransportOrder] = {}
TASK_STEPS: dict[str, list[TaskStep]] = {}
DISPATCH_RESULTS: dict[str, DispatchResult] = {}
VEHICLES: dict[str, Vehicle] = {
    "sim_amr_001": Vehicle(
        vehicle_id="sim_amr_001",
        fleet_id="sim_fleet",
        code="SIM-AMR-001",
        manufacturer="demo",
        serial_number="sim-001",
        model="sim-amr",
        battery_level=90,
        floor_code="F1",
        x=0,
        y=0,
        yaw=0,
    )
}


def list_orders() -> list[TransportOrder]:
    return list(ORDERS.values())


def get_order(order_id: str) -> TransportOrder | None:
    return ORDERS.get(order_id)


def list_vehicles() -> list[Vehicle]:
    return list(VEHICLES.values())


def get_dispatch_result(order_id: str) -> DispatchResult | None:
    return DISPATCH_RESULTS.get(order_id)


def create_transport_order(body: dict[str, Any]) -> TransportOrder:
    missing = [
        field
        for field in ("externalOrderId", "sourceSystem", "pickupLocationCode", "dropoffLocationCode")
        if field not in body
    ]
    if missing:
        raise ValueError(f"Missing required fields: {', '.join(missing)}")

    order = TransportOrder(
        order_id=new_id("to"),
        external_order_id=body["externalOrderId"],
        source_system=body["sourceSystem"],
        pickup_location_code=body["pickupLocationCode"],
        dropoff_location_code=body["dropoffLocationCode"],
        priority=int(body.get("priority", 50)),
        material_type=body.get("materialType"),
        carrier_type=body.get("carrierType"),
        callback_url=body.get("callbackUrl"),
        custom_fields=body.get("customFields", {}),
    )
    ORDERS[order.order_id] = order
    return order


def dispatch_transport_order(order_id: str, vehicle_id: str = "sim_amr_001") -> DispatchResult | None:
    order = ORDERS.get(order_id)
    vehicle = VEHICLES.get(vehicle_id)
    if order is None or vehicle is None:
        return None
    result = dispatch_order_dry_run(order, vehicle)
    TASK_STEPS[order_id] = result.task_steps
    DISPATCH_RESULTS[order_id] = result
    return result


def change_order_status(order_id: str, status: TransportOrderStatus) -> TransportOrder | None:
    order = ORDERS.get(order_id)
    if order is None:
        return None
    order.status = status
    return order


def change_order_priority(order_id: str, priority: int) -> TransportOrder | None:
    order = ORDERS.get(order_id)
    if order is None:
        return None
    order.priority = priority
    return order


def complete_order_from_vda_state(state: dict[str, Any]) -> TransportOrder | None:
    order_id = internal_order_id_from_vda_order_id(str(state.get("orderId", "")))
    order = ORDERS.get(order_id)
    if order is None:
        return None

    errors = state.get("errors", [])
    if errors:
        order.status = TransportOrderStatus.FAILED
        order.current_step = "VDA_STATE_ERROR"
        order.custom_fields["vdaErrors"] = errors
        return order

    order.status = TransportOrderStatus.COMPLETED
    order.current_step = "COMPLETED"
    order.current_node_id = state.get("lastNodeId")
    order.current_node_sequence_id = int(state.get("lastNodeSequenceId", -1))
    order.completed_steps = order.total_steps

    for step in TASK_STEPS.get(order_id, []):
        step.status = TaskStepStatus.SUCCEEDED

    vehicle = find_vehicle_by_vda_identity(
        manufacturer=str(state.get("manufacturer", "")),
        serial_number=str(state.get("serialNumber", "")),
    )
    if vehicle is not None:
        vehicle.status = VehicleStatus.IDLE
        vehicle.current_order_id = None
        vehicle.loaded = False

    return order


def internal_order_id_from_vda_order_id(vda_order_id: str) -> str:
    if vda_order_id.startswith("vda_"):
        return vda_order_id.removeprefix("vda_")
    for order_id, result in DISPATCH_RESULTS.items():
        if result.vda_order.get("orderId") == vda_order_id:
            return order_id
    return vda_order_id


def find_vehicle_by_vda_identity(manufacturer: str, serial_number: str) -> Vehicle | None:
    for vehicle in VEHICLES.values():
        if vehicle.manufacturer == manufacturer and vehicle.serial_number == serial_number:
            return vehicle
    return None
