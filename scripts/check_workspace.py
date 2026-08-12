#!/usr/bin/env python3
"""Fast structural checks; behavioral checks belong to CTest/smoke tests."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

REQUIRED = (
    "cpp/apps/kernel_service_main.cpp",
    "cpp/apps/map_service_main.cpp",
    "cpp/apps/map_authoring_service_main.cpp",
    "cpp/apps/map_activation_service_main.cpp",
    "cpp/apps/vda5050_outbox_worker_main.cpp",
    "cpp/tests/scenario_test_main.cpp",
    "db/schema.sql",
    "openapi/openapi.yaml",
    "docs/production-path.md",
)

REMOVED_LEGACY = (
    "packages/shared",
    "services/kernel-service/app",
    "services/vda5050-gateway/app",
    "services/rmf-bridge/app",
    "services/map-service/app",
    "services/simulation-service/app",
    "services/mock-vehicle/app",
)

REQUIRED_RELIABILITY_TOKENS = {
    "cpp/src/kernel.cpp": ("transactional_outbox_enabled_",),
    "cpp/src/vda5050_outbox.cpp": ("claim_token",),
    "cpp/src/postgres_repository.cpp": ("idempotency_key",),
    "cpp/include/amr/domain.hpp": (
        "source_sha256",
        "manifest_sha256",
        "activation_generation",
    ),
    "db/schema.sql": ("vda5050_outbox",),
}


def main() -> int:
    errors: list[str] = []
    for relative in REQUIRED:
        if not (ROOT / relative).is_file():
            errors.append(f"missing required file: {relative}")
    for relative in REMOVED_LEGACY:
        path = ROOT / relative
        if path.exists() and any(item.is_file() for item in path.rglob("*")):
            errors.append(f"legacy prototype returned: {relative}")
    for relative, tokens in REQUIRED_RELIABILITY_TOKENS.items():
        path = ROOT / relative
        if not path.is_file():
            continue
        text = path.read_text(encoding="utf-8")
        for token in tokens:
            if token not in text:
                errors.append(f"reliability fence missing from {relative}: {token}")
    if errors:
        print("workspace check failed:")
        for error in errors:
            print(f"- {error}")
        return 1
    print("workspace structure and reliability guardrails: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
