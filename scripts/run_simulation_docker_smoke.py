from __future__ import annotations

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def available_host_port(preferred: int) -> int:
    """Return preferred when free, otherwise let the OS select a free port."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        try:
            sock.bind(("0.0.0.0", preferred))
            return preferred
        except OSError:
            sock.bind(("0.0.0.0", 0))
            return int(sock.getsockname()[1])


def configure_smoke_ports() -> None:
    """Avoid colliding with brokers or dashboards already running on the host."""
    if "EMQX_MQTT_PORT" not in os.environ:
        os.environ["EMQX_MQTT_PORT"] = str(available_host_port(1884))
    if "EMQX_WS_PORT" not in os.environ:
        os.environ["EMQX_WS_PORT"] = str(available_host_port(8083))
    if "EMQX_DASHBOARD_PORT" not in os.environ:
        os.environ["EMQX_DASHBOARD_PORT"] = str(available_host_port(18083))

    # The simulation container uses host networking, so it must connect to the
    # same host-side MQTT port that Compose publishes for EMQX.
    os.environ.setdefault("AMR_MQTT_PORT", os.environ["EMQX_MQTT_PORT"])
    print(
        "simulation smoke ports: "
        f"mqtt={os.environ['EMQX_MQTT_PORT']} "
        f"ws={os.environ['EMQX_WS_PORT']} "
        f"dashboard={os.environ['EMQX_DASHBOARD_PORT']}",
        flush=True,
    )


def run(command: list[str], *, timeout: int = 120) -> subprocess.CompletedProcess[str]:
    print("+ " + " ".join(command), flush=True)
    return subprocess.run(
        command,
        cwd=ROOT,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
        check=True,
    )


def wait_until_ready(
    name: str,
    command: list[str],
    *,
    timeout_seconds: int,
    interval_seconds: float = 2.0,
) -> None:
    deadline = time.monotonic() + timeout_seconds
    last_output = ""
    while time.monotonic() < deadline:
        try:
            completed = run(command, timeout=20)
            if completed.stdout:
                print(completed.stdout, end="", flush=True)
            return
        except subprocess.CalledProcessError as error:
            last_output = error.stdout or ""
        except subprocess.TimeoutExpired as error:
            last_output = error.stdout or ""
        time.sleep(interval_seconds)

    message = f"{name} was not ready within {timeout_seconds}s"
    if last_output:
        message += f"\nlast output:\n{last_output}"
    raise RuntimeError(message)


def docker_compose(*args: str) -> list[str]:
    return ["docker", "compose", *args]


def ros2_exec(shell_command: str) -> list[str]:
    return docker_compose(
        "--profile",
        "simulation",
        "exec",
        "-T",
        "ros2-gazebo",
        "bash",
        "-lc",
        shell_command,
    )


def stop_started_services(started_services: list[str]) -> None:
    if not started_services:
        return
    try:
        run(
            docker_compose(
                "--profile",
                "emqx",
                "--profile",
                "simulation",
                "stop",
                *reversed(started_services),
            ),
            timeout=120,
        )
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        output = getattr(error, "stdout", "") or ""
        if output:
            print(output, end="", file=sys.stderr)
        print("warning: failed to stop simulation smoke services", file=sys.stderr)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Run the Docker-backed ROS2/Gazebo + EMQX simulation smoke."
    )
    parser.add_argument(
        "--keep-running",
        action="store_true",
        help="Leave EMQX and ros2-gazebo containers running after the smoke.",
    )
    parser.add_argument(
        "--timeout-seconds",
        type=int,
        default=int(os.environ.get("SIM_DOCKER_SMOKE_TIMEOUT_SECONDS", "180")),
        help="Readiness timeout for each container dependency.",
    )
    args = parser.parse_args()

    if shutil.which("docker") is None:
        print(
            json.dumps(
                {
                    "success": False,
                    "reason": "DOCKER_NOT_FOUND",
                    "message": "Install Docker before running sim-docker-smoke.",
                },
                ensure_ascii=False,
            )
        )
        return 2

    configure_smoke_ports()

    started_services: list[str] = []
    try:
        run(["docker", "compose", "version"], timeout=30)
        run(docker_compose("--profile", "emqx", "up", "-d", "emqx"), timeout=180)
        started_services.append("emqx")
        run(
            docker_compose("--profile", "simulation", "up", "-d", "ros2-gazebo"),
            timeout=300,
        )
        started_services.append("ros2-gazebo")

        wait_until_ready(
            "EMQX",
            docker_compose(
                "--profile",
                "emqx",
                "exec",
                "-T",
                "emqx",
                "/opt/emqx/bin/emqx",
                "ctl",
                "status",
            ),
            timeout_seconds=args.timeout_seconds,
        )
        wait_until_ready(
            "ROS2/Gazebo container",
            ros2_exec(
                "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                "ros2 --help >/dev/null && "
                "(command -v gz >/dev/null || command -v gazebo >/dev/null)"
            ),
            timeout_seconds=args.timeout_seconds,
        )

        build = run(
            ros2_exec(
                "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                "cd /workspace/simulation/ros2_ws && "
                "colcon build --packages-select amr_mock_vehicle amr_rmf_adapter"
            ),
            timeout=600,
        )
        if build.stdout:
            print(build.stdout, end="", flush=True)

        launch_check = run(
            ros2_exec(
                "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                "source /workspace/simulation/ros2_ws/install/setup.bash && "
                "ros2 launch amr_mock_vehicle "
                "mock_fleet_mqtt_gazebo.launch.xml --show-args"
            ),
            timeout=120,
        )
        if launch_check.stdout:
            print(launch_check.stdout, end="", flush=True)

        print(
            json.dumps(
                {
                    "success": True,
                    "services": started_services,
                    "launch": "mock_fleet_mqtt_gazebo.launch.xml",
                    "package": "amr_mock_vehicle",
                    "rmfPackage": "amr_rmf_adapter",
                },
                ensure_ascii=False,
            )
        )
        return 0
    finally:
        if not args.keep_running:
            stop_started_services(started_services)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.CalledProcessError as error:
        if error.stdout:
            print(error.stdout, end="", file=sys.stderr)
        raise SystemExit(error.returncode)
    except subprocess.TimeoutExpired as error:
        if error.stdout:
            print(error.stdout, end="", file=sys.stderr)
        print(f"command timed out after {error.timeout}s", file=sys.stderr)
        raise SystemExit(124)
    except RuntimeError as error:
        print(str(error), file=sys.stderr)
        raise SystemExit(1)
