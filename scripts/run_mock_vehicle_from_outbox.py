from __future__ import annotations

import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def load_mock_vehicle_module():
    path = ROOT / "services/mock-vehicle/app/main.py"
    spec = importlib.util.spec_from_file_location("mock_vehicle_main", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    sys.modules["mock_vehicle_main"] = module
    spec.loader.exec_module(module)
    return module


def latest_order_file() -> Path:
    outbox = ROOT / ".outbox/vda5050-orders"
    files = sorted(outbox.glob("*.json"), key=lambda path: path.stat().st_mtime)
    if not files:
        raise SystemExit("no VDA5050 order files found; run make demo-dispatch first")
    return files[-1]


def main() -> None:
    order_path = latest_order_file()
    order = json.loads(order_path.read_text(encoding="utf-8"))
    mock_vehicle = load_mock_vehicle_module()
    state = mock_vehicle.build_state(order)

    state_dir = ROOT / ".outbox/vda5050-states"
    state_dir.mkdir(parents=True, exist_ok=True)
    state_path = state_dir / f"{state['orderId']}-{state['orderUpdateId']}-{state['serialNumber']}.json"
    state_path.write_text(json.dumps(state, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    print(json.dumps({"orderPath": str(order_path), "statePath": str(state_path), "state": state}, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()

