from __future__ import annotations

import json
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))


def build_state(order: dict[str, Any]) -> dict[str, Any]:
    nodes = order.get("nodes", [])
    last_node_id = nodes[-1]["nodeId"] if nodes else None
    last_node_sequence_id = int(nodes[-1]["sequenceId"]) if nodes else 0
    return {
        "headerId": int(order.get("headerId", 0)) + 1,
        "timestamp": "1970-01-01T00:00:01Z",
        "version": order.get("version", "3.0.0"),
        "manufacturer": order.get("manufacturer"),
        "serialNumber": order.get("serialNumber"),
        "orderId": order.get("orderId"),
        "orderUpdateId": order.get("orderUpdateId"),
        "lastNodeId": last_node_id,
        "lastNodeSequenceId": last_node_sequence_id,
        "nodeStates": [],
        "edgeStates": [],
        "actionStates": [],
        "batteryState": {"batteryCharge": 90, "charging": False},
        "errors": [],
    }


def main() -> None:
    order = json.load(sys.stdin)
    json.dump(build_state(order), sys.stdout, ensure_ascii=False, indent=2)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
