cmake_minimum_required(VERSION 3.16)

project(amr_mock_vehicle)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(ament_cmake REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(rclcpp REQUIRED)
find_package(ros_gz_interfaces REQUIRED)
find_package(std_msgs REQUIRED)

set(AMR_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../..)

set(AMR_HAS_PAHO_MQTT_CPP FALSE)
find_package(PahoMqttCpp QUIET)
if(TARGET PahoMqttCpp::paho-mqttpp3)
  set(AMR_HAS_PAHO_MQTT_CPP TRUE)
  set(AMR_PAHO_MQTT_CPP_TARGET PahoMqttCpp::paho-mqttpp3)
else()
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(PAHO_MQTT_CPP QUIET paho-mqttpp3)
    if(PAHO_MQTT_CPP_FOUND)
      set(AMR_HAS_PAHO_MQTT_CPP TRUE)
      set(AMR_PAHO_MQTT_CPP_INCLUDE_DIRS ${PAHO_MQTT_CPP_INCLUDE_DIRS})
      set(AMR_PAHO_MQTT_CPP_LIBRARIES ${PAHO_MQTT_CPP_LINK_LIBRARIES})
      if(NOT AMR_PAHO_MQTT_CPP_LIBRARIES)
        set(AMR_PAHO_MQTT_CPP_LIBRARIES ${PAHO_MQTT_CPP_LIBRARIES})
      endif()
    endif()
  endif()
endif()

add_library(amr_scheduler_core_for_ros
  ${AMR_REPO_ROOT}/cpp/src/mock_vehicle_runtime.cpp
  ${AMR_REPO_ROOT}/cpp/src/mqtt_session.cpp
  ${AMR_REPO_ROOT}/cpp/src/paho_mqtt_session.cpp
  ${AMR_REPO_ROOT}/cpp/src/ros2_gazebo_mock_vehicle_adapter.cpp
  ${AMR_REPO_ROOT}/cpp/src/vda5050.cpp
  ${AMR_REPO_ROOT}/cpp/src/vda5050_mqtt_gateway.cpp
)

target_include_directories(amr_scheduler_core_for_ros
  PUBLIC
    ${AMR_REPO_ROOT}/cpp/include
)

target_compile_options(amr_scheduler_core_for_ros
  PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

if(AMR_HAS_PAHO_MQTT_CPP)
  target_compile_definitions(amr_scheduler_core_for_ros
    PUBLIC
      AMR_SCHEDULER_HAS_PAHO_MQTT_CPP=1
  )
  if(AMR_PAHO_MQTT_CPP_TARGET)
    target_link_libraries(amr_scheduler_core_for_ros
      PUBLIC
        ${AMR_PAHO_MQTT_CPP_TARGET}
    )
  else()
    target_include_directories(amr_scheduler_core_for_ros
      PUBLIC
        ${AMR_PAHO_MQTT_CPP_INCLUDE_DIRS}
    )
    target_link_libraries(amr_scheduler_core_for_ros
      PUBLIC
        ${AMR_PAHO_MQTT_CPP_LIBRARIES}
    )
  endif()
else()
  message(WARNING "Paho MQTT C++ not found; ROS 2 MQTT bridge builds with unavailable runtime")
endif()

add_executable(amr_mock_vehicle_node
  src/mock_vehicle_node.cpp
)

target_link_libraries(amr_mock_vehicle_node
  amr_scheduler_core_for_ros
)

ament_target_dependencies(amr_mock_vehicle_node
  geometry_msgs
  rclcpp
  std_msgs
)

add_executable(vda5050_mqtt_bridge_node
  src/vda5050_mqtt_bridge_node.cpp
)

target_link_libraries(vda5050_mqtt_bridge_node
  amr_scheduler_core_for_ros
)

ament_target_dependencies(vda5050_mqtt_bridge_node
  rclcpp
  std_msgs
)

add_executable(gazebo_pose_bridge_node
  src/gazebo_pose_bridge_node.cpp
)

ament_target_dependencies(gazebo_pose_bridge_node
  geometry_msgs
  rclcpp
  ros_gz_interfaces
)

install(TARGETS
  amr_mock_vehicle_node
  vda5050_mqtt_bridge_node
  gazebo_pose_bridge_node
  DESTINATION lib/${PROJECT_NAME}
)

install(DIRECTORY
  config
  launch
  DESTINATION share/${PROJECT_NAME}
)

ament_package()
