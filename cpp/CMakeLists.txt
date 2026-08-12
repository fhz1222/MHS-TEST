cmake_minimum_required(VERSION 3.16)

project(amr_scheduler_cpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(nlohmann_json 3.10 REQUIRED)

find_package(PostgreSQL QUIET)
if(PostgreSQL_FOUND)
  set(AMR_POSTGRESQL_INCLUDE_DIRS ${PostgreSQL_INCLUDE_DIRS})
  set(AMR_POSTGRESQL_LIBRARIES ${PostgreSQL_LIBRARIES})
else()
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(LIBPQ QUIET libpq)
    if(LIBPQ_FOUND)
      set(PostgreSQL_FOUND TRUE)
      set(AMR_POSTGRESQL_INCLUDE_DIRS ${LIBPQ_INCLUDE_DIRS})
      set(AMR_POSTGRESQL_LIBRARIES ${LIBPQ_LINK_LIBRARIES})
      if(NOT AMR_POSTGRESQL_LIBRARIES)
        set(AMR_POSTGRESQL_LIBRARIES ${LIBPQ_LIBRARIES})
      endif()
    endif()
  endif()
endif()

if(NOT PkgConfig_FOUND)
  find_package(PkgConfig QUIET)
endif()

set(AMR_HAS_PAHO_MQTT_CPP FALSE)
find_package(PahoMqttCpp QUIET)
if(TARGET PahoMqttCpp::paho-mqttpp3)
  set(AMR_HAS_PAHO_MQTT_CPP TRUE)
  set(AMR_PAHO_MQTT_CPP_TARGET PahoMqttCpp::paho-mqttpp3)
elseif(PkgConfig_FOUND)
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

add_library(amr_scheduler_core
  src/dispatch.cpp
  src/http_client.cpp
  src/http_server.cpp
  src/kernel.cpp
  src/kernel_gateway_bridge.cpp
  src/kernel_http_service.cpp
  src/kernel_runtime_config.cpp
  src/mock_vehicle_runtime.cpp
  src/paho_mqtt_session.cpp
  src/postgres_repository.cpp
  src/publisher.cpp
  src/repository.cpp
  src/recovery.cpp
  src/mqtt_session.cpp
  src/rmf_bridge.cpp
  src/ros2_gazebo_mock_vehicle_adapter.cpp
  src/sha256.cpp
  src/vda5050.cpp
  src/vda5050_outbox.cpp
  src/vda5050_mqtt_gateway.cpp
)

add_library(amr_map_core
  src/map_artifact_store.cpp
  src/map_authoring_compile_workflow.cpp
  src/map_authoring_publish_workflow.cpp
  src/map_authoring_review_workflow.cpp
  src/map_compiler.cpp
  src/map_activation_http_service.cpp
  src/map_authoring_http_service.cpp
  src/map_http_service.cpp
  src/map_runtime_verification_workflow.cpp
  src/postgres_map_repository.cpp
  src/runtime_map.cpp
)

target_include_directories(amr_map_core
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(amr_map_core
  PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

target_link_libraries(amr_map_core
  PUBLIC
    amr_scheduler_core
    nlohmann_json::nlohmann_json
)

target_include_directories(amr_scheduler_core
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(amr_scheduler_core
  PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

target_link_libraries(amr_scheduler_core
  PUBLIC
    nlohmann_json::nlohmann_json
)

if(PostgreSQL_FOUND)
  target_sources(amr_scheduler_core
    PRIVATE
      src/libpq_sql_executor.cpp
  )
  target_include_directories(amr_scheduler_core
    PUBLIC
      ${AMR_POSTGRESQL_INCLUDE_DIRS}
  )
  target_link_libraries(amr_scheduler_core
    PUBLIC
      ${AMR_POSTGRESQL_LIBRARIES}
  )
  target_compile_definitions(amr_scheduler_core
    PUBLIC
      AMR_SCHEDULER_HAS_LIBPQ=1
  )
else()
  message(STATUS "PostgreSQL/libpq not found; libpq SqlExecutor is skipped")
endif()

if(AMR_HAS_PAHO_MQTT_CPP)
  target_compile_definitions(amr_scheduler_core
    PUBLIC
      AMR_SCHEDULER_HAS_PAHO_MQTT_CPP=1
  )
  if(AMR_PAHO_MQTT_CPP_TARGET)
    target_link_libraries(amr_scheduler_core
      PUBLIC
        ${AMR_PAHO_MQTT_CPP_TARGET}
    )
  else()
    target_include_directories(amr_scheduler_core
      PUBLIC
        ${AMR_PAHO_MQTT_CPP_INCLUDE_DIRS}
    )
    target_link_libraries(amr_scheduler_core
      PUBLIC
        ${AMR_PAHO_MQTT_CPP_LIBRARIES}
    )
  endif()
else()
  message(STATUS "Paho MQTT C++ not found; PahoMqttSession uses unavailable stub")
endif()

add_executable(amr_demo_closed_loop
  apps/demo_closed_loop.cpp
)

add_executable(amr_map_compiler
  apps/map_compiler_main.cpp
)

add_executable(amr_map_service
  apps/map_service_main.cpp
)

add_executable(amr_map_authoring_service
  apps/map_authoring_service_main.cpp
)

add_executable(amr_map_activation_service
  apps/map_activation_service_main.cpp
)

target_link_libraries(amr_map_compiler
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_service
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_authoring_service
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_activation_service
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_demo_closed_loop
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_publish
  apps/demo_publish.cpp
)

target_link_libraries(amr_demo_publish
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_mqtt_cli
  apps/demo_mqtt_cli.cpp
)

target_link_libraries(amr_demo_mqtt_cli
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_paho_mqtt_session
  apps/demo_paho_mqtt_session.cpp
)

target_link_libraries(amr_demo_paho_mqtt_session
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_vda5050_mqtt_gateway
  apps/demo_vda5050_mqtt_gateway.cpp
)

target_link_libraries(amr_demo_vda5050_mqtt_gateway
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_kernel
  apps/demo_kernel.cpp
)

target_link_libraries(amr_demo_kernel
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_kernel_http_service
  apps/demo_kernel_http_service.cpp
)

target_link_libraries(amr_demo_kernel_http_service
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_kernel_service
  apps/kernel_service_main.cpp
)

target_link_libraries(amr_kernel_service
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_kernel_rmf
  apps/demo_kernel_rmf.cpp
)

target_link_libraries(amr_demo_kernel_rmf
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_kernel_gateway_bridge
  apps/demo_kernel_gateway_bridge.cpp
)

target_link_libraries(amr_demo_kernel_gateway_bridge
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_mock_vehicle_runtime
  apps/demo_mock_vehicle_runtime.cpp
)

target_link_libraries(amr_demo_mock_vehicle_runtime
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_ros2_gazebo_mock_adapter
  apps/demo_ros2_gazebo_mock_adapter.cpp
)

target_link_libraries(amr_demo_ros2_gazebo_mock_adapter
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_sim_mqtt_closed_loop
  apps/demo_sim_mqtt_closed_loop.cpp
)

target_link_libraries(amr_demo_sim_mqtt_closed_loop
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_real_mqtt_closed_loop
  apps/demo_real_mqtt_closed_loop.cpp
)

target_link_libraries(amr_demo_real_mqtt_closed_loop
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_sim_mqtt_reassign_loop
  apps/demo_sim_mqtt_reassign_loop.cpp
)

target_link_libraries(amr_demo_sim_mqtt_reassign_loop
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_recovery_monitor
  apps/demo_recovery_monitor.cpp
)

target_link_libraries(amr_demo_recovery_monitor
  PRIVATE
    amr_scheduler_core
)

add_executable(amr_demo_rmf_bridge
  apps/demo_rmf_bridge.cpp
)

target_link_libraries(amr_demo_rmf_bridge
  PRIVATE
    amr_scheduler_core
)

if(PostgreSQL_FOUND)
  add_executable(amr_demo_postgres
    apps/demo_postgres_repository.cpp
  )

  target_link_libraries(amr_demo_postgres
    PRIVATE
      amr_scheduler_core
  )

  add_executable(amr_vda5050_outbox_worker
    apps/vda5050_outbox_worker_main.cpp
  )

  target_link_libraries(amr_vda5050_outbox_worker
    PRIVATE
      amr_scheduler_core
  )
endif()

add_executable(amr_core_tests
  tests/core_tests.cpp
)

add_executable(amr_http_client_tests
  tests/http_client_tests.cpp
)

add_executable(amr_mock_vehicle_cancel_tests
  tests/mock_vehicle_cancel_tests.cpp
)

add_executable(amr_durable_pause_resume_tests
  tests/durable_pause_resume_tests.cpp
)

add_executable(amr_map_compiler_tests
  tests/map_compiler_tests.cpp
)

add_executable(amr_runtime_map_tests
  tests/runtime_map_tests.cpp
)

add_executable(amr_map_http_service_tests
  tests/map_http_service_tests.cpp
)

add_executable(amr_map_authoring_http_service_tests
  tests/map_authoring_http_service_tests.cpp
)

add_executable(amr_map_activation_http_service_tests
  tests/map_activation_http_service_tests.cpp
)

add_executable(amr_map_maintenance_repository_tests
  tests/map_maintenance_repository_tests.cpp
)

add_executable(amr_map_authoring_compile_workflow_tests
  tests/map_authoring_compile_workflow_tests.cpp
)

add_executable(amr_map_authoring_review_workflow_tests
  tests/map_authoring_review_workflow_tests.cpp
)

add_executable(amr_map_authoring_publish_workflow_tests
  tests/map_authoring_publish_workflow_tests.cpp
)

add_executable(amr_map_runtime_verification_workflow_tests
  tests/map_runtime_verification_workflow_tests.cpp
)

target_compile_definitions(amr_map_http_service_tests
  PRIVATE
    AMR_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
)

target_compile_definitions(amr_map_authoring_http_service_tests
  PRIVATE
    AMR_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
)

target_compile_definitions(amr_map_authoring_compile_workflow_tests
  PRIVATE
    AMR_SOURCE_ROOT="${CMAKE_SOURCE_DIR}/.."
)

target_compile_definitions(amr_map_authoring_review_workflow_tests
  PRIVATE
    AMR_SOURCE_ROOT="${CMAKE_SOURCE_DIR}/.."
)

target_link_libraries(amr_core_tests
  PRIVATE
    amr_scheduler_core
)

target_link_libraries(amr_http_client_tests
  PRIVATE
    amr_scheduler_core
)

target_link_libraries(amr_mock_vehicle_cancel_tests
  PRIVATE
    amr_scheduler_core
)

target_link_libraries(amr_durable_pause_resume_tests
  PRIVATE
    amr_scheduler_core
)

target_link_libraries(amr_map_compiler_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_runtime_map_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_http_service_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_authoring_http_service_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_activation_http_service_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_maintenance_repository_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_authoring_compile_workflow_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_authoring_review_workflow_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_authoring_publish_workflow_tests
  PRIVATE
    amr_map_core
)

target_link_libraries(amr_map_runtime_verification_workflow_tests
  PRIVATE
    amr_map_core
)

enable_testing()
add_test(NAME amr_core_tests COMMAND amr_core_tests)
add_test(NAME amr_http_client_tests COMMAND amr_http_client_tests)
set_tests_properties(amr_http_client_tests PROPERTIES TIMEOUT 10)
add_test(NAME amr_mock_vehicle_cancel_tests
         COMMAND amr_mock_vehicle_cancel_tests)
add_test(NAME amr_durable_pause_resume_tests
         COMMAND amr_durable_pause_resume_tests)
add_test(NAME amr_map_compiler_tests COMMAND amr_map_compiler_tests)
add_test(NAME amr_runtime_map_tests COMMAND amr_runtime_map_tests)
add_test(NAME amr_map_http_service_tests COMMAND amr_map_http_service_tests)
add_test(NAME amr_map_authoring_http_service_tests
         COMMAND amr_map_authoring_http_service_tests)
add_test(NAME amr_map_activation_http_service_tests
         COMMAND amr_map_activation_http_service_tests)
add_test(NAME amr_map_maintenance_repository_tests
         COMMAND amr_map_maintenance_repository_tests)
add_test(NAME amr_map_authoring_compile_workflow_tests
         COMMAND amr_map_authoring_compile_workflow_tests)
add_test(NAME amr_map_authoring_review_workflow_tests
         COMMAND amr_map_authoring_review_workflow_tests)
add_test(NAME amr_map_authoring_publish_workflow_tests
         COMMAND amr_map_authoring_publish_workflow_tests)
add_test(NAME amr_map_runtime_verification_workflow_tests
         COMMAND amr_map_runtime_verification_workflow_tests)
add_test(NAME amr_demo_sim_mqtt_closed_loop
         COMMAND amr_demo_sim_mqtt_closed_loop)
add_test(NAME amr_demo_sim_mqtt_reassign_loop
         COMMAND amr_demo_sim_mqtt_reassign_loop)
