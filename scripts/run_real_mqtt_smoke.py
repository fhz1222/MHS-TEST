from __future__ import annotations

import json
import subprocess
import sys

from run_simulation_docker_smoke import (
    configure_smoke_ports,
    docker_compose,
    ros2_exec,
    run,
    stop_started_services,
    wait_until_ready,
)


def main() -> int:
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
            timeout_seconds=180,
        )
        wait_until_ready(
            "ROS2/Gazebo container",
            ros2_exec(
                "source /opt/ros/${ROS_DISTRO}/setup.bash && "
                "ros2 --help >/dev/null && command -v cmake >/dev/null"
            ),
            timeout_seconds=180,
        )

        build = run(
            ros2_exec(
                "rm -rf /tmp/amr-cpp-paho-smoke && "
                "cmake -S /workspace/cpp -B /tmp/amr-cpp-paho-smoke "
                "-DCMAKE_BUILD_TYPE=Release && "
                "cmake --build /tmp/amr-cpp-paho-smoke "
                "--target amr_demo_real_mqtt_closed_loop -j2"
            ),
            timeout=600,
        )
        if build.stdout:
            print(build.stdout, end="", flush=True)

        smoke = run(
            ros2_exec(
                "AMR_MQTT_HOST=127.0.0.1 "
                "AMR_MQTT_PORT=${AMR_MQTT_PORT} "
                "/tmp/amr-cpp-paho-smoke/amr_demo_real_mqtt_closed_loop"
            ),
            timeout=120,
        )
        if smoke.stdout:
            print(smoke.stdout, end="", flush=True)

        result = json.loads(smoke.stdout.strip().splitlines()[-1])
        if result.get("transport") != "paho-mqtt-cpp":
            raise RuntimeError("real MQTT smoke did not use Paho MQTT C++")
        if result.get("finalStatus") != "COMPLETED":
            raise RuntimeError("real MQTT smoke did not complete the order")

        print(
            json.dumps(
                {
                    "success": True,
                    "broker": "EMQX",
                    "transport": result["transport"],
                    "finalStatus": result["finalStatus"],
                    "publishTopic": result["publishTopic"],
                    "stateTopic": result["stateTopic"],
                },
                ensure_ascii=False,
            )
        )
        return 0
    finally:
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
