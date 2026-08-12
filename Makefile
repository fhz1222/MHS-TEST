.PHONY: up down logs ps postgres-up postgres-down postgres-logs postgres-ps \
	postgres-migrate postgres-smoke map-validate map-compile map-cli-smoke \
	map-postgres-smoke map-authoring-postgres-smoke map-activation-postgres-smoke \
	kernel-service-smoke kernel-service-postgres-smoke transactional-outbox-smoke \
	emqx-up emqx-down emqx-logs emqx-ps mqtt-real-smoke rmf-real-smoke \
	sim-image-build sim-up sim-down sim-logs sim-ps sim-shell sim-install-rosdeps \
	sim-build sim-run-mock-vehicle sim-run-gazebo-world sim-run-gazebo-pose-bridge \
	sim-run-mock-vehicle-gazebo sim-run-vda-mqtt-bridge \
	sim-run-mock-vehicle-mqtt-gazebo sim-run-mock-fleet-mqtt-gazebo \
	sim-run-rmf-schedule sim-run-rmf-dispatcher sim-run-rmf-mock-bidder \
	sim-run-rmf-easy-adapter sim-run-rmf-task-api-client sim-docker-smoke \
	sim-docker-smoke-keep validate-openapi check code-budget test cpp-build cpp-test \
	scenario-test cpp-run-kernel-service cpp-run-map-service \
	cpp-run-map-authoring-service cpp-run-map-activation-service \
	frontend-check frontend-test frontend-build operations-ui-smoke

up:
	docker compose up -d

down:
	docker compose down

logs:
	docker compose logs -f

ps:
	docker compose ps

postgres-up:
	docker compose up -d postgres

postgres-down:
	docker compose stop postgres

postgres-logs:
	docker compose logs -f postgres

postgres-ps:
	docker compose ps postgres

postgres-migrate:
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/001-vda5050-transactional-outbox.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/002-durable-control-commands.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/003-map-compiler.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/004-map-runtime-activation.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/005-map-authoring-source.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/006-map-maintenance-window.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/007-map-activation-command.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/008-map-runtime-verification.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/009-durable-pause-resume.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/010-active-order-vehicle-control.sql
	docker compose exec -T postgres psql -U $${POSTGRES_USER:-amr} -d $${POSTGRES_DB:-amr_scheduler} -v ON_ERROR_STOP=1 -f /migrations/011-map-runtime-verification-freshness.sql

postgres-smoke: cpp-build
	python3 scripts/run_postgres_smoke.py

map-validate: cpp-build
	./build/cpp/amr_map_compiler validate examples/maps/mvp-simple-map.json

map-compile: cpp-build
	./build/cpp/amr_map_compiler compile examples/maps/mvp-simple-map.json --output-dir build/maps/mvp-simple --rmf-building-name mhs_demo --rmf-level-name mvp_simple --gazebo-world-name mvp_simple

map-cli-smoke: cpp-build
	python3 scripts/run_map_cli_smoke.py

map-postgres-smoke: cpp-build
	python3 scripts/run_map_postgres_smoke.py

map-authoring-postgres-smoke: cpp-build
	python3 scripts/run_map_authoring_postgres_smoke.py

map-activation-postgres-smoke: cpp-build
	python3 scripts/run_map_activation_postgres_smoke.py

kernel-service-smoke: cpp-build
	python3 scripts/run_kernel_service_smoke.py

kernel-service-postgres-smoke: cpp-build
	AMR_STORAGE_BACKEND=postgres python3 scripts/run_kernel_service_smoke.py

transactional-outbox-smoke: cpp-build
	python3 scripts/run_transactional_outbox_smoke.py

emqx-up:
	docker compose --profile emqx up -d emqx

emqx-down:
	docker compose --profile emqx stop emqx

emqx-logs:
	docker compose --profile emqx logs -f emqx

emqx-ps:
	docker compose --profile emqx ps emqx

mqtt-real-smoke:
	python3 scripts/run_real_mqtt_smoke.py

rmf-real-smoke: cpp-build
	python3 scripts/run_real_rmf_smoke.py

sim-image-build:
	docker compose --profile simulation build ros2-gazebo

sim-up:
	docker compose --profile simulation up -d ros2-gazebo

sim-down:
	docker compose --profile simulation stop ros2-gazebo

sim-logs:
	docker compose --profile simulation logs -f ros2-gazebo

sim-ps:
	docker compose --profile simulation ps ros2-gazebo

sim-shell:
	docker compose --profile simulation exec ros2-gazebo bash

sim-install-rosdeps:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && cd /workspace/simulation/ros2_ws && rosdep update && rosdep install --from-paths src --ignore-src -r -y'

sim-build:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && cd /workspace/simulation/ros2_ws && colcon build --packages-select amr_mock_vehicle amr_rmf_adapter'

sim-run-mock-vehicle:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 launch amr_mock_vehicle mock_vehicle.launch.xml'

sim-run-gazebo-world:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && if command -v gz >/dev/null 2>&1; then gz sim -r "$${SIM_GAZEBO_WORLD:-/workspace/simulation/gazebo/worlds/mvp_simple.world.sdf}"; else gazebo --verbose "$${SIM_GAZEBO_WORLD:-/workspace/simulation/gazebo/worlds/mvp_simple.world.sdf}"; fi'

sim-run-gazebo-pose-bridge:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 launch amr_mock_vehicle gazebo_pose_bridge.launch.xml'

sim-run-mock-vehicle-gazebo:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 launch amr_mock_vehicle mock_vehicle_gazebo.launch.xml'

sim-run-vda-mqtt-bridge:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 launch amr_mock_vehicle vda5050_mqtt_bridge.launch.xml mqtt_host:=$${AMR_MQTT_HOST:-127.0.0.1} mqtt_port:=$${AMR_MQTT_PORT:-1884} vda_topic_prefix:=$${AMR_MQTT_TOPIC_PREFIX:-vda5050/v3}'

sim-run-mock-vehicle-mqtt-gazebo:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 launch amr_mock_vehicle mock_vehicle_mqtt_gazebo.launch.xml mqtt_host:=$${AMR_MQTT_HOST:-127.0.0.1} mqtt_port:=$${AMR_MQTT_PORT:-1884} vda_topic_prefix:=$${AMR_MQTT_TOPIC_PREFIX:-vda5050/v3}'

sim-run-mock-fleet-mqtt-gazebo:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 launch amr_mock_vehicle mock_fleet_mqtt_gazebo.launch.xml mqtt_host:=$${AMR_MQTT_HOST:-127.0.0.1} mqtt_port:=$${AMR_MQTT_PORT:-1884} vda_topic_prefix:=$${AMR_MQTT_TOPIC_PREFIX:-vda5050/v3}'

sim-run-rmf-schedule:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && cd /tmp && ros2 run rmf_traffic_ros2 rmf_traffic_schedule'

sim-run-rmf-dispatcher:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && ros2 run rmf_task_ros2 rmf_task_dispatcher'

sim-run-rmf-mock-bidder:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 run amr_rmf_adapter rmf_mock_fleet_bidder_node'

sim-run-rmf-easy-adapter:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 run amr_rmf_adapter rmf_easy_full_control_adapter_node'

sim-run-rmf-task-api-client:
	docker compose --profile simulation exec ros2-gazebo bash -lc 'source /opt/ros/$${ROS_DISTRO}/setup.bash && source /workspace/simulation/ros2_ws/install/setup.bash && ros2 run amr_rmf_adapter rmf_task_api_client_node'

sim-docker-smoke:
	python3 scripts/run_simulation_docker_smoke.py

sim-docker-smoke-keep:
	python3 scripts/run_simulation_docker_smoke.py --keep-running

validate-openapi:
	ruby -e 'require "yaml"; YAML.load_file("openapi/openapi.yaml"); puts "openapi yaml ok"'

check:
	python3 scripts/check_workspace.py
	$(MAKE) validate-openapi
	$(MAKE) code-budget

code-budget:
	python3 scripts/check_code_budget.py

test: check cpp-test frontend-check

cpp-build:
	cmake -S cpp -B build/cpp
	cmake --build build/cpp

cpp-test: cpp-build
	cd build/cpp && ctest --output-on-failure

scenario-test: cpp-build
	./build/cpp/amr_scenario_tests closed-loop
	./build/cpp/amr_scenario_tests reassign

cpp-run-kernel-service: cpp-build
	./build/cpp/amr_kernel_service

cpp-run-map-service: cpp-build
	./build/cpp/amr_map_service

cpp-run-map-authoring-service: cpp-build
	./build/cpp/amr_map_authoring_service

cpp-run-map-activation-service: cpp-build
	./build/cpp/amr_map_activation_service

frontend-check:
	python3 scripts/check_frontend.py

frontend-test:
	docker run --rm --user $$(id -u):$$(id -g) -e HOME=/tmp/npm-home -v "$$(pwd):/workspace" -w /workspace/apps/operations-ui node:22-bookworm-slim sh -c 'npm ci --no-audit --no-fund && npm test'

frontend-build:
	docker run --rm --user $$(id -u):$$(id -g) -e HOME=/tmp/npm-home -v "$$(pwd):/workspace" -w /workspace/apps/operations-ui node:22-bookworm-slim sh -c 'npm ci --no-audit --no-fund && npm run build'

operations-ui-smoke: cpp-build
	python3 scripts/run_operations_ui_smoke.py
