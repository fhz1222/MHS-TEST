#!/usr/bin/env bash
set -e

if [ -n "${ROS_DISTRO:-}" ] && [ -f "/opt/ros/${ROS_DISTRO}/setup.bash" ]; then
  source "/opt/ros/${ROS_DISTRO}/setup.bash"
fi

if [ -f "/workspace/simulation/ros2_ws/install/setup.bash" ]; then
  source "/workspace/simulation/ros2_ws/install/setup.bash"
fi

exec "$@"
