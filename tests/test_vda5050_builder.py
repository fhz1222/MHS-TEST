from __future__ import annotations

import sys
import importlib.util
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "packages/shared"))


def load_builder_module():
    path = ROOT / "services/vda5050-gateway/app/builder.py"
    spec = importlib.util.spec_from_file_location("vda5050_builder", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    sys.modules["vda5050_builder"] = module
    spec.loader.exec_module(module)
    return module


def test_build_vda_order_from_segment() -> None:
    builder = load_builder_module()
    order = builder.build_order_from_segment(
        {
            "manufacturer": "demo",
            "serialNumber": "sim-001",
            "vdaOrderId": "vda_to_001",
            "orderUpdateId": 1,
            "nodes": [
                {"nodeId": "N-001", "sequenceId": 0, "x": 0, "y": 0},
                {"nodeId": "N-002", "sequenceId": 2, "x": 1, "y": 0},
            ],
            "edges": [
                {
                    "edgeId": "E-001",
                    "sequenceId": 1,
                    "startNodeId": "N-001",
                    "endNodeId": "N-002",
                    "maxSpeed": 1.2,
                }
            ],
        }
    )

    assert order["version"] == "3.0.0"
    assert order["orderId"] == "vda_to_001"
    assert order["nodes"][0]["nodeId"] == "N-001"
    assert order["edges"][0]["edgeId"] == "E-001"
