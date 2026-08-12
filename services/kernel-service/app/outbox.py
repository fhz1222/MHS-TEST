from __future__ import annotations

import json
import os
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))


def default_outbox_dir() -> Path:
    return Path(os.getenv("VDA5050_OUTBOX_DIR", str(ROOT / ".outbox/vda5050-orders")))


def write_vda_order(order_id: str, vda_order: dict[str, Any], outbox_dir: Path | None = None) -> Path:
    target_dir = outbox_dir or default_outbox_dir()
    target_dir.mkdir(parents=True, exist_ok=True)
    filename = f"{order_id}-{vda_order['orderId']}-{vda_order['orderUpdateId']}.json"
    target = target_dir / filename
    target.write_text(json.dumps(vda_order, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return target


def topic_for_vda_order(vda_order: dict[str, Any], prefix: str | None = None) -> str:
    topic_prefix = prefix or os.getenv("MQTT_TOPIC_PREFIX", "vda5050/v3")
    return f"{topic_prefix}/{vda_order['manufacturer']}/{vda_order['serialNumber']}/order"
