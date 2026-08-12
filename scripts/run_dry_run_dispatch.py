from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "packages/shared"))
sys.path.insert(0, str(ROOT / "services/kernel-service"))

from app.orders import create_transport_order, dispatch_transport_order


def main() -> None:
    request = json.loads((ROOT / "examples/orders/create-transport-order.json").read_text(encoding="utf-8"))
    order = create_transport_order(request)
    result = dispatch_transport_order(order.order_id)
    if result is None:
        raise SystemExit("dispatch failed")
    print(json.dumps(result.to_api(), ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()

