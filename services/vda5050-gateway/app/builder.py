from __future__ import annotations

import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))

from amr_scheduler_shared.vda5050 import build_order_from_segment as build_shared_order_from_segment


def build_order_from_segment(segment: dict[str, Any]) -> dict[str, Any]:
    return build_shared_order_from_segment(segment)
