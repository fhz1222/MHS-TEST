from __future__ import annotations

import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))

from amr_scheduler_shared.domain import (
    RouteEdge,
    RouteSegment,
    RouteSegmentStatus,
    RouteNode,
    TaskStep,
    TaskStepStatus,
    TransportOrder,
    TransportOrderStatus,
    Vehicle,
    VehicleStatus,
)
from amr_scheduler_shared.ids import new_id
from amr_scheduler_shared.vda5050 import build_order_from_segment

from app.outbox import topic_for_vda_order, write_vda_order


WAYPOINTS: dict[str, tuple[float, float, float]] = {
    "PARK-01": (0, 0, 0),
    "PICK-01": (5, 0, 0),
    "LIFT-F1": (10, 0, 0),
    "LIFT-F2": (10, 0, 0),
    "DROP-01": (15, 0, 0),
    "CHARGE-01": (0, 5, 0),
}

LANES: dict[tuple[str, str], tuple[str, float]] = {
    ("PARK-01", "PICK-01"): ("E-PARK-01-PICK-01", 1.2),
    ("PICK-01", "LIFT-F1"): ("E-PICK-01-LIFT-F1", 1.0),
    ("LIFT-F1", "LIFT-F2"): ("E-LIFT-F1-LIFT-F2", 0.5),
    ("LIFT-F2", "DROP-01"): ("E-LIFT-F2-DROP-01", 1.0),
    ("PARK-01", "CHARGE-01"): ("E-PARK-01-CHARGE-01", 1.0),
}


@dataclass(slots=True)
class DispatchResult:
    order: TransportOrder
    task_steps: list[TaskStep]
    route_segment: RouteSegment
    vda_order: dict[str, Any]
    outbox_path: Path
    publish_topic: str
    publish_mode: str = "file"

    def to_api(self) -> dict[str, Any]:
        return {
            "order": self.order.to_api(),
            "taskSteps": [step.to_api() for step in self.task_steps],
            "routeSegment": self.route_segment.to_payload(),
            "vdaOrderOutboxPath": str(self.outbox_path),
            "vdaOrderPublishResult": {
                "mode": self.publish_mode,
                "topic": self.publish_topic,
                "target": str(self.outbox_path),
            },
        }


def dispatch_order_dry_run(order: TransportOrder, vehicle: Vehicle) -> DispatchResult:
    task_steps = build_task_steps(order)
    route_segment = build_demo_route_segment(order, vehicle)
    vda_order = build_order_from_segment(route_segment)
    outbox_path = write_vda_order(order.order_id, vda_order)
    publish_topic = topic_for_vda_order(vda_order)

    order.assigned_vehicle_id = vehicle.vehicle_id
    order.status = TransportOrderStatus.ASSIGNED
    order.current_step = "MOVE_TO_PICKUP"
    order.current_node_id = route_segment.nodes[0].node_id if route_segment.nodes else None
    order.current_node_sequence_id = (
        route_segment.nodes[0].sequence_id if route_segment.nodes else -1
    )
    order.completed_steps = 0
    order.total_steps = len(task_steps)

    vehicle.status = VehicleStatus.EXECUTING
    vehicle.current_order_id = order.order_id

    return DispatchResult(
        order=order,
        task_steps=task_steps,
        route_segment=route_segment,
        vda_order=vda_order,
        outbox_path=outbox_path,
        publish_topic=publish_topic,
    )


def build_task_steps(order: TransportOrder) -> list[TaskStep]:
    return [
        TaskStep(
            step_id=new_id("step"),
            order_id=order.order_id,
            sequence=1,
            step_type="MOVE",
            target_location_code=order.pickup_location_code,
            action_name="MOVE_TO_PICKUP",
            status=TaskStepStatus.PENDING,
        ),
        TaskStep(
            step_id=new_id("step"),
            order_id=order.order_id,
            sequence=2,
            step_type="PICK",
            target_location_code=order.pickup_location_code,
            action_name="PICK",
            status=TaskStepStatus.PENDING,
        ),
        TaskStep(
            step_id=new_id("step"),
            order_id=order.order_id,
            sequence=3,
            step_type="MOVE",
            target_location_code=order.dropoff_location_code,
            action_name="MOVE_TO_DROPOFF",
            status=TaskStepStatus.PENDING,
        ),
        TaskStep(
            step_id=new_id("step"),
            order_id=order.order_id,
            sequence=4,
            step_type="DROP",
            target_location_code=order.dropoff_location_code,
            action_name="DROP",
            status=TaskStepStatus.PENDING,
        ),
    ]


def build_demo_route_segment(order: TransportOrder, vehicle: Vehicle) -> RouteSegment:
    codes = demo_path_codes(order)
    nodes: list[RouteNode] = []
    edges: list[RouteEdge] = []

    for index, code in enumerate(codes):
        x, y, theta = WAYPOINTS.get(code, (float(index), 0, 0))
        actions: list[dict[str, Any]] = []
        if code == order.pickup_location_code:
            actions.append({"actionType": "pick", "actionId": new_id("act_pick"), "blockingType": "HARD"})
        if code == order.dropoff_location_code:
            actions.append({"actionType": "drop", "actionId": new_id("act_drop"), "blockingType": "HARD"})
        nodes.append(
            RouteNode(
                node_id=f"N-{code}",
                sequence_id=index * 2,
                x=x,
                y=y,
                theta=theta,
                released=True,
                actions=actions,
            )
        )

    for index, (start, end) in enumerate(zip(codes, codes[1:]), start=0):
        lane_id, max_speed = lookup_lane(start, end)
        edges.append(
            RouteEdge(
                edge_id=lane_id,
                sequence_id=index * 2 + 1,
                start_node_id=f"N-{start}",
                end_node_id=f"N-{end}",
                released=True,
                max_speed=max_speed,
            )
        )

    return RouteSegment(
        segment_id=new_id("seg"),
        order_id=order.order_id,
        vehicle_id=vehicle.vehicle_id,
        manufacturer=vehicle.manufacturer,
        serial_number=vehicle.serial_number,
        vda_order_id=f"vda_{order.order_id}",
        order_update_id=1,
        nodes=nodes,
        edges=edges,
        status=RouteSegmentStatus.RELEASED,
    )


def demo_path_codes(order: TransportOrder) -> list[str]:
    if order.pickup_location_code == "PICK-01" and order.dropoff_location_code == "DROP-01":
        return ["PARK-01", "PICK-01", "LIFT-F1", "LIFT-F2", "DROP-01"]
    return [order.pickup_location_code, order.dropoff_location_code]


def lookup_lane(start: str, end: str) -> tuple[str, float]:
    if (start, end) in LANES:
        return LANES[(start, end)]
    if (end, start) in LANES:
        lane_id, max_speed = LANES[(end, start)]
        return f"{lane_id}-REV", max_speed
    return f"E-{start}-{end}", 1.0
