"""Shared domain model used by the first PoC services.

These classes intentionally mirror the API and database contracts, while keeping
third-party dependencies out of the initial skeleton.
"""

from __future__ import annotations

from dataclasses import asdict, dataclass, field
from enum import Enum
from typing import Any


class TransportOrderStatus(str, Enum):
    CREATED = "CREATED"
    ACCEPTED = "ACCEPTED"
    DISPATCHING = "DISPATCHING"
    ASSIGNED = "ASSIGNED"
    GOING_TO_PICKUP = "GOING_TO_PICKUP"
    PICKING = "PICKING"
    GOING_TO_DROPOFF = "GOING_TO_DROPOFF"
    DROPPING = "DROPPING"
    COMPLETED = "COMPLETED"
    PAUSED = "PAUSED"
    CANCEL_REQUESTED = "CANCEL_REQUESTED"
    CANCELED = "CANCELED"
    FAILED = "FAILED"
    RECOVERING = "RECOVERING"
    MANUAL_REQUIRED = "MANUAL_REQUIRED"


class VehicleStatus(str, Enum):
    IDLE = "IDLE"
    EXECUTING = "EXECUTING"
    GOING_TO_PICKUP = "GOING_TO_PICKUP"
    PICKING = "PICKING"
    GOING_TO_DROPOFF = "GOING_TO_DROPOFF"
    DROPPING = "DROPPING"
    CHARGING = "CHARGING"
    PAUSED = "PAUSED"
    OFFLINE = "OFFLINE"
    ERROR = "ERROR"
    MAINTENANCE = "MAINTENANCE"
    MANUAL_REQUIRED = "MANUAL_REQUIRED"


class ConnectionStatus(str, Enum):
    ONLINE = "ONLINE"
    UNSTABLE = "UNSTABLE"
    OFFLINE = "OFFLINE"


class TaskStepStatus(str, Enum):
    PENDING = "PENDING"
    RUNNING = "RUNNING"
    SUCCEEDED = "SUCCEEDED"
    FAILED = "FAILED"
    SKIPPED = "SKIPPED"


class RouteSegmentStatus(str, Enum):
    PLANNED = "PLANNED"
    RELEASED = "RELEASED"
    EXECUTING = "EXECUTING"
    COMPLETED = "COMPLETED"
    CANCELED = "CANCELED"


def to_json_dict(value: Any) -> dict[str, Any]:
    data = asdict(value)
    return _enum_to_value(data)


def _enum_to_value(value: Any) -> Any:
    if isinstance(value, Enum):
        return value.value
    if isinstance(value, dict):
        return {key: _enum_to_value(item) for key, item in value.items()}
    if isinstance(value, list):
        return [_enum_to_value(item) for item in value]
    return value


@dataclass(slots=True)
class TransportOrder:
    order_id: str
    external_order_id: str
    source_system: str
    pickup_location_code: str
    dropoff_location_code: str
    status: TransportOrderStatus = TransportOrderStatus.ACCEPTED
    priority: int = 50
    assigned_vehicle_id: str | None = None
    material_type: str | None = None
    carrier_type: str | None = None
    callback_url: str | None = None
    custom_fields: dict[str, Any] = field(default_factory=dict)
    current_step: str | None = None
    current_node_id: str | None = None
    current_node_sequence_id: int = -1
    completed_steps: int = 0
    total_steps: int = 0

    def to_api(self) -> dict[str, Any]:
        return {
            "orderId": self.order_id,
            "externalOrderId": self.external_order_id,
            "sourceSystem": self.source_system,
            "pickupLocationCode": self.pickup_location_code,
            "dropoffLocationCode": self.dropoff_location_code,
            "status": self.status.value,
            "assignedVehicleId": self.assigned_vehicle_id,
            "priority": self.priority,
            "progress": {
                "currentStep": self.current_step,
                "currentNodeId": self.current_node_id,
                "currentNodeSequenceId": self.current_node_sequence_id,
                "completedSteps": self.completed_steps,
                "totalSteps": self.total_steps,
            },
        }


@dataclass(slots=True)
class Vehicle:
    vehicle_id: str
    fleet_id: str
    code: str
    manufacturer: str
    serial_number: str
    model: str
    status: VehicleStatus = VehicleStatus.OFFLINE
    connection_status: ConnectionStatus = ConnectionStatus.OFFLINE
    battery_level: float | None = None
    floor_code: str | None = None
    x: float | None = None
    y: float | None = None
    yaw: float | None = None
    loaded: bool = False
    current_order_id: str | None = None

    def to_api(self) -> dict[str, Any]:
        return {
            "vehicleId": self.vehicle_id,
            "fleetId": self.fleet_id,
            "code": self.code,
            "manufacturer": self.manufacturer,
            "serialNumber": self.serial_number,
            "model": self.model,
            "status": self.status.value,
            "connectionStatus": self.connection_status.value,
            "batteryLevel": self.battery_level,
            "floorCode": self.floor_code,
            "x": self.x,
            "y": self.y,
            "yaw": self.yaw,
            "loaded": self.loaded,
            "currentOrderId": self.current_order_id,
        }


@dataclass(slots=True)
class TaskStep:
    step_id: str
    order_id: str
    sequence: int
    step_type: str
    status: TaskStepStatus = TaskStepStatus.PENDING
    target_location_code: str | None = None
    action_name: str | None = None
    timeout_seconds: int | None = None
    payload: dict[str, Any] = field(default_factory=dict)

    def to_api(self) -> dict[str, Any]:
        return {
            "stepId": self.step_id,
            "orderId": self.order_id,
            "sequence": self.sequence,
            "type": self.step_type,
            "status": self.status.value,
            "targetLocationCode": self.target_location_code,
            "actionName": self.action_name,
            "timeoutSeconds": self.timeout_seconds,
            "payload": self.payload,
        }


@dataclass(slots=True)
class RouteNode:
    node_id: str
    sequence_id: int
    x: float
    y: float
    theta: float = 0
    released: bool = True
    actions: list[dict[str, Any]] = field(default_factory=list)

    def to_payload(self) -> dict[str, Any]:
        return {
            "nodeId": self.node_id,
            "sequenceId": self.sequence_id,
            "x": self.x,
            "y": self.y,
            "theta": self.theta,
            "released": self.released,
            "actions": self.actions,
        }


@dataclass(slots=True)
class RouteEdge:
    edge_id: str
    sequence_id: int
    start_node_id: str
    end_node_id: str
    released: bool = True
    max_speed: float | None = None
    actions: list[dict[str, Any]] = field(default_factory=list)

    def to_payload(self) -> dict[str, Any]:
        payload: dict[str, Any] = {
            "edgeId": self.edge_id,
            "sequenceId": self.sequence_id,
            "startNodeId": self.start_node_id,
            "endNodeId": self.end_node_id,
            "released": self.released,
            "actions": self.actions,
        }
        if self.max_speed is not None:
            payload["maxSpeed"] = self.max_speed
        return payload


@dataclass(slots=True)
class RouteSegment:
    segment_id: str
    order_id: str
    vehicle_id: str
    manufacturer: str
    serial_number: str
    vda_order_id: str
    order_update_id: int
    nodes: list[RouteNode]
    edges: list[RouteEdge]
    status: RouteSegmentStatus = RouteSegmentStatus.PLANNED

    def to_payload(self) -> dict[str, Any]:
        return {
            "segmentId": self.segment_id,
            "orderId": self.order_id,
            "vehicleId": self.vehicle_id,
            "manufacturer": self.manufacturer,
            "serialNumber": self.serial_number,
            "vdaOrderId": self.vda_order_id,
            "orderUpdateId": self.order_update_id,
            "status": self.status.value,
            "nodes": [node.to_payload() for node in self.nodes],
            "edges": [edge.to_payload() for edge in self.edges],
        }


@dataclass(slots=True)
class Vda5050Node:
    node_id: str
    sequence_id: int
    x: float
    y: float
    theta: float = 0
    released: bool = True
    actions: list[dict[str, Any]] = field(default_factory=list)

    def to_vda(self) -> dict[str, Any]:
        return {
            "nodeId": self.node_id,
            "sequenceId": self.sequence_id,
            "released": self.released,
            "nodePosition": {
                "x": self.x,
                "y": self.y,
                "theta": self.theta,
                "mapId": "default",
            },
            "actions": self.actions,
        }


@dataclass(slots=True)
class Vda5050Edge:
    edge_id: str
    sequence_id: int
    start_node_id: str
    end_node_id: str
    released: bool = True
    max_speed: float | None = None
    actions: list[dict[str, Any]] = field(default_factory=list)

    def to_vda(self) -> dict[str, Any]:
        data: dict[str, Any] = {
            "edgeId": self.edge_id,
            "sequenceId": self.sequence_id,
            "startNodeId": self.start_node_id,
            "endNodeId": self.end_node_id,
            "released": self.released,
            "actions": self.actions,
        }
        if self.max_speed is not None:
            data["maxSpeed"] = self.max_speed
        return data


@dataclass(slots=True)
class Vda5050Order:
    order_id: str
    order_update_id: int
    manufacturer: str
    serial_number: str
    nodes: list[Vda5050Node]
    edges: list[Vda5050Edge]
    version: str = "3.0.0"

    def to_vda(self) -> dict[str, Any]:
        return {
            "headerId": self.order_update_id,
            "timestamp": "1970-01-01T00:00:00Z",
            "version": self.version,
            "manufacturer": self.manufacturer,
            "serialNumber": self.serial_number,
            "orderId": self.order_id,
            "orderUpdateId": self.order_update_id,
            "nodes": [node.to_vda() for node in self.nodes],
            "edges": [edge.to_vda() for edge in self.edges],
        }
