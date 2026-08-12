"""Environment configuration helpers."""

from __future__ import annotations

import os
from dataclasses import dataclass


def env_str(name: str, default: str) -> str:
    return os.getenv(name, default)


def env_int(name: str, default: int) -> int:
    raw = os.getenv(name)
    if raw is None or raw == "":
        return default
    return int(raw)


@dataclass(frozen=True)
class ServiceConfig:
    service_name: str
    host: str
    port: int
    database_url: str
    mqtt_host: str
    mqtt_port: int
    mqtt_topic_prefix: str

    @classmethod
    def from_env(cls, service_name: str, default_port: int) -> "ServiceConfig":
        return cls(
            service_name=service_name,
            host=env_str("SERVICE_HOST", "0.0.0.0"),
            port=env_int("SERVICE_PORT", default_port),
            database_url=env_str(
                "DATABASE_URL",
                "postgresql://amr:amr_password@localhost:5432/amr_scheduler",
            ),
            mqtt_host=env_str("MQTT_HOST", "localhost"),
            mqtt_port=env_int("MQTT_PORT", 1883),
            mqtt_topic_prefix=env_str("MQTT_TOPIC_PREFIX", "vda5050/v3"),
        )

