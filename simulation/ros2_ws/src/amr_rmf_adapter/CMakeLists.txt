cmake_minimum_required(VERSION 3.16)

project(amr_rmf_adapter)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(ament_cmake REQUIRED)
find_package(ament_index_cpp REQUIRED)
find_package(nlohmann_json 3.10 REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rmf_fleet_adapter REQUIRED)
find_package(rmf_task_msgs REQUIRED)
find_package(rmf_traffic REQUIRED)
find_package(std_msgs REQUIRED)

set(AMR_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../..)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${AMR_REPO_ROOT}/examples/maps/compiled/mvp-simple/manifest.json
)
file(SHA256
  ${AMR_REPO_ROOT}/examples/maps/compiled/mvp-simple/manifest.json
  AMR_DEFAULT_RUNTIME_MAP_MANIFEST_SHA256
)

add_library(amr_rmf_json_bridge
  ${AMR_REPO_ROOT}/cpp/src/dispatch.cpp
  ${AMR_REPO_ROOT}/cpp/src/http_client.cpp
  ${AMR_REPO_ROOT}/cpp/src/rmf_bridge.cpp
  ${AMR_REPO_ROOT}/cpp/src/runtime_map.cpp
  ${AMR_REPO_ROOT}/cpp/src/sha256.cpp
  ${AMR_REPO_ROOT}/cpp/src/vda5050.cpp
)

target_include_directories(amr_rmf_json_bridge
  PUBLIC
    ${AMR_REPO_ROOT}/cpp/include
)

target_compile_options(amr_rmf_json_bridge
  PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

target_link_libraries(amr_rmf_json_bridge
  PUBLIC
    nlohmann_json::nlohmann_json
)

add_executable(rmf_task_api_client_node
  src/rmf_task_api_client_node.cpp
)

add_executable(rmf_mock_fleet_bidder_node
  src/rmf_mock_fleet_bidder_node.cpp
)

add_executable(rmf_easy_full_control_adapter_node
  src/rmf_easy_full_control_adapter_node.cpp
)

target_link_libraries(rmf_easy_full_control_adapter_node
  amr_rmf_json_bridge
  rmf_fleet_adapter::rmf_fleet_adapter
)

target_include_directories(rmf_easy_full_control_adapter_node
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_definitions(rmf_easy_full_control_adapter_node
  PRIVATE
    AMR_DEFAULT_RUNTIME_MAP_MANIFEST_SHA256="${AMR_DEFAULT_RUNTIME_MAP_MANIFEST_SHA256}"
)

target_link_libraries(rmf_task_api_client_node
  amr_rmf_json_bridge
)

ament_target_dependencies(rmf_task_api_client_node
  rclcpp
  rmf_task_msgs
)

ament_target_dependencies(rmf_mock_fleet_bidder_node
  rclcpp
  rmf_task_msgs
)

ament_target_dependencies(rmf_easy_full_control_adapter_node
  ament_index_cpp
  rclcpp
  rmf_task_msgs
  rmf_traffic
  std_msgs
)

install(TARGETS
  rmf_task_api_client_node
  rmf_mock_fleet_bidder_node
  rmf_easy_full_control_adapter_node
  DESTINATION lib/${PROJECT_NAME}
)

install(DIRECTORY config
  DESTINATION share/${PROJECT_NAME}
)

install(DIRECTORY ${AMR_REPO_ROOT}/examples/maps/compiled/mvp-simple/
  DESTINATION share/${PROJECT_NAME}/maps/mvp-simple
)

install(DIRECTORY include/
  DESTINATION include
)

if(BUILD_TESTING)
  find_package(ament_cmake_gtest REQUIRED)
  ament_add_gtest(amr_rmf_adapter_control_state_tests
    test/control_state_tests.cpp
  )
  target_include_directories(amr_rmf_adapter_control_state_tests
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/include
      ${AMR_REPO_ROOT}/cpp/include
  )
endif()

ament_package()
