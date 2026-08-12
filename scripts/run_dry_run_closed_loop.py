from __future__ import annotations

import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "packages/shared"))
sys.path.insert(0, str(ROOT / "services/kernel-service"))

from app.orders import complete_order_from_vda_state, create_transport_order, dispatch_transport_order


def load_mock_vehicle_module():
    path = ROOT / "services/mock-vehicle/app/main.py"
    spec = importlib.util.spec_from_file_location("mock_vehicle_main", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    sys.modules["mock_vehicle_main"] = module
    spec.loader.exec_module(module)
    return module


def main() -> None:
    request = json.loads((ROOT / "examples/orders/create-transport-order.json").read_text(encoding="utf-8"))
    order = create_transport_order(request)
    result = dispatch_transport_order(order.order_id)
    if result is None:
        raise SystemExit("dispatch failed")
    dispatch_snapshot = result.to_api()

    mock_vehicle = load_mock_vehicle_module()
    state = mock_vehicle.build_state(result.vda_order)
    completed = complete_order_from_vda_state(state)
    if completed is None:
        raise SystemExit("state completion failed")

    print(
        json.dumps(
            {
                "dispatch": dispatch_snapshot,
                "vehicleState": state,
                "completedOrder": completed.to_api(),
            },
            ensure_ascii=False,
            indent=2,
        )
    )


if __name__ == "__main__":
    main()
