from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "packages/shared"))
sys.path.insert(0, str(ROOT / "services/vda5050-gateway"))

from app.builder import build_order_from_segment


def main() -> None:
    segment = {
        "segmentId": "seg_demo_001",
        "orderId": "to_demo_001",
        "vehicleId": "sim_amr_001",
        "manufacturer": "demo",
        "serialNumber": "sim-001",
        "vdaOrderId": "vda_to_demo_001",
        "orderUpdateId": 1,
        "nodes": [
            {
                "nodeId": "N-PARK-01",
                "sequenceId": 0,
                "x": 0,
                "y": 0,
                "theta": 0,
                "released": True,
            },
            {
                "nodeId": "N-PICK-01",
                "sequenceId": 2,
                "x": 5,
                "y": 0,
                "theta": 0,
                "released": True,
                "actions": [{"actionType": "pick", "actionId": "act_pick_001", "blockingType": "HARD"}],
            },
        ],
        "edges": [
            {
                "edgeId": "E-PARK-01-PICK-01",
                "sequenceId": 1,
                "startNodeId": "N-PARK-01",
                "endNodeId": "N-PICK-01",
                "released": True,
                "maxSpeed": 1.2,
            }
        ],
    }
    json.dump(build_order_from_segment(segment), sys.stdout, ensure_ascii=False, indent=2)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()

