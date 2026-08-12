from __future__ import annotations

import os
import socket
import subprocess
import sys
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def env_text(name: str, fallback: str) -> str:
    value = os.environ.get(name)
    if value is None or value == "":
        return fallback
    return value


def env_int(name: str, fallback: int) -> int:
    value = env_text(name, "")
    if value == "":
        return fallback
    try:
        return int(value)
    except ValueError as exc:
        raise SystemExit(f"{name} must be an integer, got {value!r}") from exc


def wait_for_tcp(host: str, port: int, timeout_seconds: int) -> bool:
    deadline = time.monotonic() + timeout_seconds
    last_error: OSError | None = None
    while time.monotonic() <= deadline:
        try:
            with socket.create_connection((host, port), timeout=1.0):
                return True
        except OSError as exc:
            last_error = exc
            time.sleep(0.5)

    if last_error is not None:
        print(f"postgres tcp check failed: {last_error}", file=sys.stderr)
    return False


def main() -> int:
    test_binary = ROOT / "build/cpp/amr_postgres_repository_test"
    if not test_binary.exists():
        print(
            "missing build/cpp/amr_postgres_repository_test; run `make cpp-build` "
            "with PostgreSQL/libpq development files installed",
            file=sys.stderr,
        )
        return 2

    host = env_text("POSTGRES_HOST", "localhost")
    port = env_int("POSTGRES_PORT", 5432)
    wait_seconds = env_int("POSTGRES_SMOKE_WAIT_SECONDS", 20)

    print(f"waiting for PostgreSQL at {host}:{port}", flush=True)
    if not wait_for_tcp(host, port, wait_seconds):
        print(
            "PostgreSQL is not reachable. Start it with `make postgres-up` "
            "or set POSTGRES_HOST/POSTGRES_PORT.",
            file=sys.stderr,
        )
        return 2

    print("running C++ PostgreSQL repository integration test", flush=True)
    completed = subprocess.run([str(test_binary)], cwd=ROOT, check=False)
    return completed.returncode


if __name__ == "__main__":
    raise SystemExit(main())
