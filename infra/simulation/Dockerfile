ARG SIM_ROS_GAZEBO_BASE_IMAGE=osrf/ros:jazzy-simulation

FROM ${SIM_ROS_GAZEBO_BASE_IMAGE}

SHELL ["/bin/bash", "-c"]

ARG ROS_DISTRO=jazzy

ENV DEBIAN_FRONTEND=noninteractive
ENV ROS_DISTRO=${ROS_DISTRO}

RUN apt-get update && \
    apt-get install -y --no-install-recommends \
      build-essential \
      ca-certificates \
      cmake \
      curl \
      git \
      libpq-dev \
      libpaho-mqtt-dev \
      libpaho-mqttpp-dev \
      nlohmann-json3-dev \
      pkg-config \
      python3-colcon-common-extensions \
      python3-rosdep \
      python3-vcstool \
      ros-${ROS_DISTRO}-ament-cmake \
      ros-${ROS_DISTRO}-geometry-msgs \
      ros-${ROS_DISTRO}-rmf-api-msgs \
      ros-${ROS_DISTRO}-rmf-fleet-adapter \
      ros-${ROS_DISTRO}-rmf-task-msgs \
      ros-${ROS_DISTRO}-rmf-task-ros2 \
      ros-${ROS_DISTRO}-ros-gz \
      ros-${ROS_DISTRO}-ros-gz-bridge \
      ros-${ROS_DISTRO}-ros-gz-interfaces \
      ros-${ROS_DISTRO}-ros-gz-sim \
      ros-${ROS_DISTRO}-std-msgs && \
    rm -rf /var/lib/apt/lists/*

RUN if [ ! -f /etc/ros/rosdep/sources.list.d/20-default.list ]; then \
      rosdep init; \
    fi && \
    rosdep update --rosdistro ${ROS_DISTRO}

COPY infra/simulation/entrypoint.sh /amr-sim-entrypoint.sh
RUN chmod +x /amr-sim-entrypoint.sh

WORKDIR /workspace

ENTRYPOINT ["/amr-sim-entrypoint.sh"]
CMD ["sleep", "infinity"]
