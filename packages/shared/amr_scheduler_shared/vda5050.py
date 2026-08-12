"""VDA5050 payload builders shared by gateway and dry-run tests."""

from __future__ import annotations

from typing import Any

from .domain import RouteSegment, Vda5050Edge, Vda5050Node, Vda5050Order


def build_order_from_segment(segment: RouteSegment | dict[str, Any]) -> dict[str, Any]:
    payload = segment.to_payload() if isinstance(segment, RouteSegment) else segment
    nodes = [
        Vda5050Node(
            node_id=node["nodeId"],
            sequence_id=int(node["sequenceId"]),
            x=float(node["x"]),
            y=float(node["y"]),
            theta=float(node.get("theta", 0)),
            released=bool(node.get("released", True)),
            actions=node.get("actions", []),
        )
        for node in payload.get("nodes", [])
    ]
    edges = [
        Vda5050Edge(
            edge_id=edge["edgeId"],
            sequence_id=int(edge["sequenceId"]),
            start_node_id=edge["startNodeId"],
            end_node_id=edge["endNodeId"],
            released=bool(edge.get("released", True)),
            max_speed=edge.get("maxSpeed"),
            actions=edge.get("actions", []),
        )
        for edge in payload.get("edges", [])
    ]
    order = Vda5050Order(
        order_id=payload["vdaOrderId"],
        order_update_id=int(payload.get("orderUpdateId", 1)),
        manufacturer=payload["manufacturer"],
        serial_number=payload["serialNumber"],
        nodes=nodes,
        edges=edges,
    )
    return order.to_vda()
