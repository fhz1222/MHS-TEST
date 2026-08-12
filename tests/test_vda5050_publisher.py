from __future__ import annotations

import importlib.util
import json
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "packages/shared"))


def load_publisher_module():
    path = ROOT / "services/vda5050-gateway/app/publisher.py"
    spec = importlib.util.spec_from_file_location("vda5050_publisher", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    sys.modules["vda5050_publisher"] = module
    spec.loader.exec_module(module)
    return module


def test_file_publisher_writes_order_and_topic() -> None:
    publisher_module = load_publisher_module()
    order = {
        "manufacturer": "demo",
        "serialNumber": "sim-001",
        "orderId": "vda_to_001",
        "orderUpdateId": 1,
        "nodes": [],
        "edges": [],
    }

    with tempfile.TemporaryDirectory() as outbox:
        publisher = publisher_module.FileVdaOrderPublisher(outbox_dir=Path(outbox))
        result = publisher.publish_order(order)

        assert result.mode == "file"
        assert result.topic == "vda5050/v3/demo/sim-001/order"
        assert result.target is not None
        target = Path(result.target)
        assert target.exists()
        assert json.loads(target.read_text(encoding="utf-8"))["orderId"] == "vda_to_001"
