from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Protocol

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "packages/shared"))


@dataclass(frozen=True, slots=True)
class PublishResult:
    mode: str
    topic: str
    payload: dict[str, Any]
    target: str | None = None

    def to_api(self) -> dict[str, Any]:
        return {
            "mode": self.mode,
            "topic": self.topic,
            "target": self.target,
            "payload": self.payload,
        }


class VdaOrderPublisher(Protocol):
    def publish_order(self, order: dict[str, Any]) -> PublishResult:
        ...


def topic_for_order(order: dict[str, Any], prefix: str | None = None) -> str:
    topic_prefix = prefix or os.getenv("MQTT_TOPIC_PREFIX", "vda5050/v3")
    manufacturer = order["manufacturer"]
    serial_number = order["serialNumber"]
    return f"{topic_prefix}/{manufacturer}/{serial_number}/order"


def default_outbox_dir() -> Path:
    return Path(os.getenv("VDA5050_OUTBOX_DIR", str(ROOT / ".outbox/vda5050-orders")))


class FileVdaOrderPublisher:
    def __init__(self, outbox_dir: Path | None = None, topic_prefix: str | None = None) -> None:
        self.outbox_dir = outbox_dir or default_outbox_dir()
        self.topic_prefix = topic_prefix

    def publish_order(self, order: dict[str, Any]) -> PublishResult:
        self.outbox_dir.mkdir(parents=True, exist_ok=True)
        topic = topic_for_order(order, self.topic_prefix)
        target = self.outbox_dir / safe_order_filename(order)
        target.write_text(json.dumps(order, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        return PublishResult(mode="file", topic=topic, target=str(target), payload=order)


class MosquittoCliVdaOrderPublisher:
    def __init__(
        self,
        host: str | None = None,
        port: int | None = None,
        topic_prefix: str | None = None,
    ) -> None:
        self.host = host or os.getenv("MQTT_HOST", "localhost")
        self.port = port or int(os.getenv("MQTT_PORT", "1883"))
        self.topic_prefix = topic_prefix

    def publish_order(self, order: dict[str, Any]) -> PublishResult:
        binary = shutil.which("mosquitto_pub")
        if binary is None:
            raise RuntimeError("mosquitto_pub not found; use VDA5050_PUBLISHER=file or install mosquitto clients")
        topic = topic_for_order(order, self.topic_prefix)
        payload = json.dumps(order, ensure_ascii=False, separators=(",", ":"))
        subprocess.run(
            [
                binary,
                "-h",
                self.host,
                "-p",
                str(self.port),
                "-t",
                topic,
                "-m",
                payload,
            ],
            check=True,
        )
        return PublishResult(mode="mqtt-cli", topic=topic, target=f"{self.host}:{self.port}", payload=order)


def publisher_from_env() -> VdaOrderPublisher:
    mode = os.getenv("VDA5050_PUBLISHER", "file")
    if mode == "file":
        return FileVdaOrderPublisher()
    if mode == "mqtt-cli":
        return MosquittoCliVdaOrderPublisher()
    raise ValueError(f"Unsupported VDA5050_PUBLISHER: {mode}")


def publish_order(order: dict[str, Any], publisher: VdaOrderPublisher | None = None) -> PublishResult:
    selected = publisher or publisher_from_env()
    return selected.publish_order(order)


def safe_order_filename(order: dict[str, Any]) -> str:
    raw = f"{order['orderId']}-{order['orderUpdateId']}-{order['manufacturer']}-{order['serialNumber']}.json"
    return "".join(char if char.isalnum() or char in "._-" else "_" for char in raw)

