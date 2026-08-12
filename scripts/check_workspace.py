from __future__ import annotations

import compileall
import hashlib
import json
from pathlib import Path
from xml.etree import ElementTree


ROOT = Path(__file__).resolve().parents[1]


def check_python() -> None:
    paths = [
        ROOT / "scripts",
        ROOT / "packages/shared",
        ROOT / "services/kernel-service",
        ROOT / "services/vda5050-gateway",
        ROOT / "services/rmf-bridge",
        ROOT / "services/map-service",
        ROOT / "services/simulation-service",
        ROOT / "services/mock-vehicle",
    ]
    ok = True
    for path in paths:
        ok = compileall.compile_dir(path, quiet=1) and ok
    if not ok:
        raise SystemExit("python compile check failed")
    print("python compile ok")


def check_json() -> None:
    for path in [
        ROOT / "examples/maps/mvp-simple-map.json",
        ROOT / "examples/maps/compiled/mvp-simple/manifest.json",
        ROOT / "examples/maps/compiled/mvp-simple/ui-map.json",
        ROOT / "examples/maps/compiled/mvp-simple/vda5050-map.json",
        ROOT / "examples/orders/create-transport-order.json",
    ]:
        json.loads(path.read_text(encoding="utf-8"))
        print(f"json ok {path.relative_to(ROOT)}")

    golden_root = ROOT / "examples/maps/compiled/mvp-simple"
    manifest = json.loads((golden_root / "manifest.json").read_text(encoding="utf-8"))
    for artifact in manifest["artifacts"]:
        payload = (golden_root / artifact["path"]).read_bytes()
        if hashlib.sha256(payload).hexdigest() != artifact["sha256"]:
            raise SystemExit(f"golden map checksum mismatch: {artifact['path']}")
    print("golden map manifest checksums ok")


def check_required_files() -> None:
    required = [
        "openapi/openapi.yaml",
        ".dockerignore",
        "db/schema.sql",
        "db/seed-demo.sql",
        "db/migrations/001-vda5050-transactional-outbox.sql",
        "db/migrations/002-durable-control-commands.sql",
        "db/migrations/003-map-compiler.sql",
        "db/migrations/004-map-runtime-activation.sql",
        "db/migrations/005-map-authoring-source.sql",
        "db/migrations/006-map-maintenance-window.sql",
        "db/migrations/007-map-activation-command.sql",
        "db/migrations/008-map-runtime-verification.sql",
        "db/migrations/009-durable-pause-resume.sql",
        "db/migrations/010-active-order-vehicle-control.sql",
        "db/migrations/011-map-runtime-verification-freshness.sql",
        "docker-compose.yml",
        "infra/emqx/README.md",
        "services/map-service/README.md",
        "services/map-authoring-service/README.md",
        "services/map-activation-service/README.md",
        "infra/simulation/Dockerfile",
        "infra/simulation/entrypoint.sh",
        "infra/simulation/README.md",
        "simulation/README.md",
        "simulation/gazebo/README.md",
        "simulation/gazebo/models/.gitkeep",
        "simulation/gazebo/worlds/.gitkeep",
        "simulation/gazebo/models/amr_box_model/model.config",
        "simulation/gazebo/models/amr_box_model/model.sdf",
        "simulation/gazebo/worlds/mvp_simple.world.sdf",
        "simulation/ros2_ws/src/amr_mock_vehicle/CMakeLists.txt",
        "simulation/ros2_ws/src/amr_mock_vehicle/package.xml",
        "simulation/ros2_ws/src/amr_mock_vehicle/README.md",
        "simulation/ros2_ws/src/amr_mock_vehicle/src/mock_vehicle_node.cpp",
        "simulation/ros2_ws/src/amr_mock_vehicle/src/vda5050_mqtt_bridge_node.cpp",
        "simulation/ros2_ws/src/amr_mock_vehicle/src/gazebo_pose_bridge_node.cpp",
        "simulation/ros2_ws/src/amr_mock_vehicle/launch/mock_vehicle.launch.xml",
        "simulation/ros2_ws/src/amr_mock_vehicle/launch/vda5050_mqtt_bridge.launch.xml",
        "simulation/ros2_ws/src/amr_mock_vehicle/launch/gazebo_pose_bridge.launch.xml",
        "simulation/ros2_ws/src/amr_mock_vehicle/launch/mock_vehicle_gazebo.launch.xml",
        "simulation/ros2_ws/src/amr_mock_vehicle/launch/mock_vehicle_mqtt_gazebo.launch.xml",
        "simulation/ros2_ws/src/amr_mock_vehicle/launch/mock_fleet_mqtt_gazebo.launch.xml",
        "simulation/ros2_ws/src/amr_mock_vehicle/config/sim_amr_001.yaml",
        "simulation/ros2_ws/src/amr_mock_vehicle/config/sim_amr_002.yaml",
        "simulation/ros2_ws/src/amr_rmf_adapter/CMakeLists.txt",
        "simulation/ros2_ws/src/amr_rmf_adapter/package.xml",
        "simulation/ros2_ws/src/amr_rmf_adapter/README.md",
        "simulation/ros2_ws/src/amr_rmf_adapter/config/mhs_fleet.yaml",
        "simulation/ros2_ws/src/amr_rmf_adapter/config/mhs_nav_graph.yaml",
        "simulation/ros2_ws/src/amr_rmf_adapter/src/rmf_easy_full_control_adapter_node.cpp",
        "simulation/ros2_ws/src/amr_rmf_adapter/src/rmf_mock_fleet_bidder_node.cpp",
        "simulation/ros2_ws/src/amr_rmf_adapter/src/rmf_task_api_client_node.cpp",
        "docs/10-poc-task-plan.md",
        "docs/15-postgresql-smoke-test.md",
        "docs/16-simulation-mqtt-smoke-test.md",
        "docs/17-project-handoff-and-next-plan.md",
        "docs/18-open-rmf-task-api-smoke-test.md",
        "docs/19-vda5050-transactional-outbox.md",
        "docs/20-durable-cancel-control.md",
        "docs/21-map-compiler.md",
        "docs/22-runtime-map-activation.md",
        "docs/23-durable-pause-resume-control.md",
        "cpp/CMakeLists.txt",
        "cpp/include/amr/map_compiler.hpp",
        "cpp/include/amr/map_artifact_store.hpp",
        "cpp/include/amr/map_authoring_compile_workflow.hpp",
        "cpp/include/amr/map_activation_http_service.hpp",
        "cpp/include/amr/map_runtime_verification_workflow.hpp",
        "cpp/include/amr/map_http_service.hpp",
        "cpp/include/amr/map_authoring_http_service.hpp",
        "cpp/include/amr/runtime_map.hpp",
        "cpp/include/amr/sha256.hpp",
        "cpp/include/amr/domain.hpp",
        "cpp/include/amr/dispatch.hpp",
        "cpp/include/amr/http_server.hpp",
        "cpp/include/amr/kernel_gateway_bridge.hpp",
        "cpp/include/amr/kernel_http_service.hpp",
        "cpp/include/amr/kernel_runtime_config.hpp",
        "cpp/include/amr/mock_vehicle_runtime.hpp",
        "cpp/include/amr/vda5050.hpp",
        "cpp/include/amr/mqtt_session.hpp",
        "cpp/include/amr/paho_mqtt_session.hpp",
        "cpp/include/amr/vda5050_mqtt_gateway.hpp",
        "cpp/include/amr/postgres_repository.hpp",
        "cpp/include/amr/vda5050_outbox.hpp",
        "cpp/include/amr/libpq_sql_executor.hpp",
        "cpp/include/amr/rmf_bridge.hpp",
        "cpp/include/amr/recovery.hpp",
        "cpp/include/amr/ros2_gazebo_mock_vehicle_adapter.hpp",
        "cpp/src/dispatch.cpp",
        "cpp/src/http_server.cpp",
        "cpp/src/kernel_gateway_bridge.cpp",
        "cpp/src/kernel_http_service.cpp",
        "cpp/src/kernel_runtime_config.cpp",
        "cpp/src/mock_vehicle_runtime.cpp",
        "cpp/src/vda5050.cpp",
        "cpp/src/mqtt_session.cpp",
        "cpp/src/paho_mqtt_session.cpp",
        "cpp/src/vda5050_mqtt_gateway.cpp",
        "cpp/src/rmf_bridge.cpp",
        "cpp/src/recovery.cpp",
        "cpp/src/ros2_gazebo_mock_vehicle_adapter.cpp",
        "cpp/src/postgres_repository.cpp",
        "cpp/src/vda5050_outbox.cpp",
        "cpp/src/libpq_sql_executor.cpp",
        "cpp/src/map_compiler.cpp",
        "cpp/src/map_artifact_store.cpp",
        "cpp/src/map_authoring_compile_workflow.cpp",
        "cpp/src/map_activation_http_service.cpp",
        "cpp/src/map_runtime_verification_workflow.cpp",
        "cpp/src/map_http_service.cpp",
        "cpp/src/map_authoring_http_service.cpp",
        "cpp/src/postgres_map_repository.cpp",
        "cpp/src/runtime_map.cpp",
        "cpp/src/sha256.cpp",
        "cpp/apps/demo_closed_loop.cpp",
        "cpp/apps/demo_kernel_http_service.cpp",
        "cpp/apps/kernel_service_main.cpp",
        "cpp/apps/vda5050_outbox_worker_main.cpp",
        "cpp/apps/demo_paho_mqtt_session.cpp",
        "cpp/apps/demo_vda5050_mqtt_gateway.cpp",
        "cpp/apps/demo_rmf_bridge.cpp",
        "cpp/apps/demo_kernel_rmf.cpp",
        "cpp/apps/demo_kernel_gateway_bridge.cpp",
        "cpp/apps/demo_mock_vehicle_runtime.cpp",
        "cpp/apps/demo_ros2_gazebo_mock_adapter.cpp",
        "cpp/apps/demo_sim_mqtt_closed_loop.cpp",
        "cpp/apps/demo_real_mqtt_closed_loop.cpp",
        "cpp/apps/demo_sim_mqtt_reassign_loop.cpp",
        "cpp/apps/demo_recovery_monitor.cpp",
        "cpp/apps/demo_postgres_repository.cpp",
        "cpp/apps/map_compiler_main.cpp",
        "cpp/apps/map_service_main.cpp",
        "cpp/apps/map_authoring_service_main.cpp",
        "cpp/apps/map_activation_service_main.cpp",
        "cpp/tests/core_tests.cpp",
        "cpp/tests/http_client_tests.cpp",
        "cpp/tests/map_compiler_tests.cpp",
        "cpp/tests/durable_pause_resume_tests.cpp",
        "cpp/tests/map_http_service_tests.cpp",
        "cpp/tests/map_authoring_http_service_tests.cpp",
        "cpp/tests/map_authoring_compile_workflow_tests.cpp",
        "cpp/tests/map_activation_http_service_tests.cpp",
        "cpp/tests/map_maintenance_repository_tests.cpp",
        "cpp/tests/map_runtime_verification_workflow_tests.cpp",
        "cpp/tests/runtime_map_tests.cpp",
        "scripts/run_kernel_service_smoke.py",
        "scripts/run_postgres_smoke.py",
        "scripts/run_simulation_docker_smoke.py",
        "scripts/run_real_mqtt_smoke.py",
        "scripts/run_transactional_outbox_smoke.py",
        "scripts/run_operations_ui_smoke.py",
        "scripts/run_real_rmf_smoke.py",
        "scripts/run_map_postgres_smoke.py",
        "scripts/run_map_authoring_postgres_smoke.py",
        "scripts/run_map_activation_postgres_smoke.py",
        "scripts/run_map_cli_smoke.py",
        "examples/maps/compiled/mvp-simple/gazebo-world.sdf",
        "examples/maps/compiled/mvp-simple/manifest.json",
        "examples/maps/compiled/mvp-simple/rmf-nav-graph.yaml",
        "examples/maps/compiled/mvp-simple/ui-map.json",
        "examples/maps/compiled/mvp-simple/vda5050-map.json",
        "apps/operations-ui/src/api/client.ts",
        "apps/operations-ui/src/api/useOperationsData.ts",
        "apps/operations-ui/src/map/loadUiMap.ts",
        "apps/operations-ui/src/map/loadUiMap.test.ts",
        "apps/operations-ui/src/map/parseUiMap.ts",
        "apps/operations-ui/src/map/buildMapScene.ts",
        "apps/operations-ui/src/map/buildMapScene.test.ts",
        "apps/operations-ui/src/map/draftTypes.ts",
        "apps/operations-ui/src/map/mapTopology.ts",
        "apps/operations-ui/src/map/sha256.ts",
        "apps/operations-ui/src/map/validateMapDraft.ts",
        "apps/operations-ui/src/map/validateMapDraft.test.ts",
        "apps/operations-ui/src/map/persistMapDraft.ts",
        "apps/operations-ui/src/map/persistMapDraft.test.ts",
        "apps/operations-ui/src/map/mapDraftState.ts",
        "apps/operations-ui/src/map/mapDraftState.test.ts",
        "apps/operations-ui/src/map/useMapDraft.ts",
        "apps/operations-ui/src/map/buildDraftPreview.ts",
        "apps/operations-ui/src/map/buildDraftPreview.test.ts",
        "apps/operations-ui/src/components/MapStudioCanvas.tsx",
        "apps/operations-ui/src/components/MapTopologyBrowser.tsx",
        "apps/operations-ui/src/components/MapDraftIssues.tsx",
        "apps/operations-ui/src/components/MapDraftWorkbench.tsx",
        "apps/operations-ui/src/pages/MapStudio.tsx",
        "services/kernel-service/app/main.py",
        "services/vda5050-gateway/app/main.py",
    ]
    missing = [path for path in required if not (ROOT / path).exists()]
    if missing:
        raise SystemExit(f"missing required files: {', '.join(missing)}")
    print("required files ok")


def check_compose_text() -> None:
    compose = (ROOT / "docker-compose.yml").read_text(encoding="utf-8")
    required = [
        "emqx/emqx:5",
        "ros2-gazebo:",
        "amr-scheduler-ros2-gazebo:latest",
        "infra/simulation/Dockerfile",
        "SIM_ROS_GAZEBO_BASE_IMAGE",
        "profiles:",
        "EMQX_DASHBOARD__DEFAULT_USERNAME",
        "ROS_DOMAIN_ID",
        "GZ_SIM_RESOURCE_PATH",
        "SIM_GAZEBO_WORLD",
        "${EMQX_MQTT_PORT:-1884}:1883",
        "002-seed-demo.sql",
        "./db/migrations:/migrations:ro",
    ]
    missing = [item for item in required if item not in compose]
    if missing:
        raise SystemExit(f"docker-compose.yml missing profile markers: {', '.join(missing)}")
    print("compose profile config ok")


def check_database_text() -> None:
    schema = (ROOT / "db/schema.sql").read_text(encoding="utf-8")
    seed = (ROOT / "db/seed-demo.sql").read_text(encoding="utf-8")
    schema_required = [
        "public_id text NOT NULL UNIQUE",
        "CREATE TABLE transport_orders",
        "CREATE TABLE vehicles",
        "CREATE TABLE route_segments",
        "rmf_task_id text",
        "rmf_plan_id text",
        "rmf_route_complete boolean NOT NULL DEFAULT true",
        "vda_order_payload jsonb",
        "CREATE TABLE vda5050_outbox",
        "CREATE TABLE control_commands",
        "'START_PAUSE'",
        "'STOP_PAUSE'",
        "command_sequence bigint NOT NULL",
        "control_commands_order_idempotency_key",
        "control_commands_cancel_order_uidx",
        "vda5050_outbox_control_identity_fk",
        "'INSTANT_ACTION'",
        "vda5050_outbox_control_command_uidx",
        "claim_token uuid",
        "enqueue_sequence bigint GENERATED ALWAYS AS IDENTITY",
        "'SUPERSEDED'",
        "vda5050_outbox_vehicle_active_sequence_idx",
        "source_sha256 char(64)",
        "source_payload jsonb",
        "source_canonical text",
        "compiler_version text",
        "manifest_sha256 char(64)",
        "manifest_artifact_uri text",
        "ui_artifact_uri text",
        "CREATE TABLE site_map_runtime",
        "active_map_version_id uuid NOT NULL",
        "previous_map_version_id uuid",
        "CREATE TABLE map_activation_events",
        "CREATE TABLE map_maintenance_windows",
        "CREATE TABLE map_activation_commands",
        "CREATE TABLE map_runtime_verifications",
        "map_maintenance_windows_one_open_per_site_uidx",
        "map_activation_commands_site_key_uidx",
        "map_activation_commands_event_uidx",
        "map_runtime_verifications_site_key_uidx",
        "map_activation_commands_runtime_target_uidx",
        "map_versions_runtime_identity_uidx",
        "map_runtime_verifications_command_target_fk",
        "map_runtime_verifications_observed_map_identity_fk",
        "runtime_verification_id uuid",
        "enforce_transport_order_maintenance_gate",
        "enforce_simulation_maintenance_gate",
        "mode text NOT NULL DEFAULT 'MAINTENANCE_WINDOW'",
        "map_activation_generation bigint",
        "map_manifest_sha256 char(64)",
        "transport_orders_runtime_map_pair_check",
        "route_segments_runtime_map_tuple_check",
    ]
    seed_required = [
        "demo_site",
        "mvp-v1",
        "sim_fleet",
        "sim_amr_001",
        "E-LIFT-F1-LIFT-F2",
        "E-DROP-01-LIFT-F2",
    ]
    missing_schema = [item for item in schema_required if item not in schema]
    if missing_schema:
        raise SystemExit(f"db/schema.sql missing markers: {', '.join(missing_schema)}")
    missing_seed = [item for item in seed_required if item not in seed]
    if missing_seed:
        raise SystemExit(f"db/seed-demo.sql missing markers: {', '.join(missing_seed)}")
    print("database schema and seed markers ok")


def check_contract_text() -> None:
    openapi = (ROOT / "openapi/openapi.yaml").read_text(encoding="utf-8")
    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    environment_example = (ROOT / ".env.example").read_text(encoding="utf-8")
    services_readme = (ROOT / "services/README.md").read_text(encoding="utf-8")
    authoring_readme = (
        ROOT / "services/map-authoring-service/README.md"
    ).read_text(encoding="utf-8")
    activation_readme = (
        ROOT / "services/map-activation-service/README.md"
    ).read_text(encoding="utf-8")
    operations_ui_readme = (
        ROOT / "apps/operations-ui/README.md"
    ).read_text(encoding="utf-8")
    frontend_architecture = (
        ROOT / "docs/13-frontend-architecture.md"
    ).read_text(encoding="utf-8")
    project_status = (ROOT / "docs/14-project-status.md").read_text(
        encoding="utf-8"
    )
    handoff = (ROOT / "docs/17-project-handoff-and-next-plan.md").read_text(
        encoding="utf-8"
    )
    task_plan = (ROOT / "docs/10-poc-task-plan.md").read_text(encoding="utf-8")
    outbox_doc = (
        ROOT / "docs/19-vda5050-transactional-outbox.md"
    ).read_text(encoding="utf-8")
    required = [
        (openapi, "version: 0.14.0"),
        (openapi, "/api/v1/transport-orders/{orderId}/pause:"),
        (openapi, "/api/v1/transport-orders/{orderId}/resume:"),
        (openapi, "/api/v1/vehicles/{vehicleId}/pause:"),
        (openapi, "/api/v1/vehicles/{vehicleId}/resume:"),
        (openapi, "requestScope:"),
        (openapi, "KernelOrderControlRequestEnvelope:"),
        (openapi, "PAUSE_REQUESTED"),
        (openapi, "RESUME_REQUESTED"),
        (openapi, "/api/v1/map-runtime/maintenance:"),
        (openapi, "/api/v1/map-runtime/maintenance-windows:"),
        (openapi, "/api/v1/map-runtime/maintenance-windows/{windowId}/close:"),
        (
            openapi,
            "/api/v1/map-runtime/maintenance-windows/{windowId}/activation-commands:",
        ),
        (
            openapi,
            "/api/v1/map-runtime/maintenance-windows/{windowId}/runtime-verifications:",
        ),
        (openapi, "/api/v1/map-runtime/runtime-verifications:"),
        (
            openapi,
            "/api/v1/map-runtime/runtime-verifications/{verificationId}:",
        ),
        (openapi, "/api/v1/map-runtime/activation-events:"),
        (openapi, "MapMaintenanceSnapshot:"),
        (openapi, "runtimeReloadRequired:"),
        (openapi, "runtimeReverificationRequired:"),
        (openapi, "MAP_RUNTIME_VERIFICATION_EXPIRED"),
        (openapi, "onlineRolloutPerformed:"),
        (openapi, "ARTIFACT_INTEGRITY_FAILED"),
        (openapi, "map.maintenance.read"),
        (openapi, "map.maintenance.operate"),
        (openapi, "map.activation.execute"),
        (openapi, "map.runtime.verify"),
        (openapi, "CreateMapActivationCommandRequest:"),
        (openapi, "MapActivationCommandReceipt:"),
        (openapi, "MapActivationCommandEnvelope:"),
        (openapi, "CreateMapRuntimeVerificationRequest:"),
        (openapi, "MapRuntimeVerificationAuditReceipt:"),
        (openapi, "MapRuntimeVerificationReceipt:"),
        (openapi, "MapServiceProbeHealthEnvelope:"),
        (openapi, "rollout, or close the window"),
        (
            openapi,
            "/internal/v1/rmf/transport-orders/{orderId}/navigation-intents:",
        ),
        (openapi, "RmfNavigationIntent:"),
        (openapi, "navigationSequence:"),
        (openapi, "fragmentRoute:"),
        (openapi, "aggregateRoute:"),
        (openapi, "KernelCancelRequestEnvelope:"),
        (openapi, "enum: [ORDER, INSTANT_ACTION]"),
        (openapi, "manifestSha256:"),
        (openapi, "mapActivationGeneration:"),
        (openapi, "activationGeneration:"),
        (openapi, "mapId:"),
        (openapi, "/api/v1/maps/validate:"),
        (openapi, "MhsMapSource:"),
        (openapi, "additionalProperties: false"),
        (openapi, "canonicalSource:"),
        (openapi, "/api/v1/maps/versions/{mapVersionId}/compile:"),
        (openapi, "MapCompileReceipt:"),
        (openapi, "/api/v1/maps/versions/{mapVersionId}/ui-map:"),
        (openapi, "/api/v1/maps/versions/{mapVersionId}/impact:"),
        (openapi, "/api/v1/maps/versions/{mapVersionId}/publish:"),
        (openapi, "MapManifestSha256:"),
        (openapi, "MapImpactReview:"),
        (openapi, "MapPublishConfirmation:"),
        (openapi, "runtimeChanged:"),
        (openapi, "enum: [NONE, SOFT, MEDIUM, HARD]"),
        (openapi, "enum: [VALIDATED, PUBLISHED, ARCHIVED]"),
        (openapi, "enum: [WARNING, ERROR]"),
        (readme, "C++ PoC V0.60"),
        (readme, "Runtime Map Activation V1"),
        (readme, "P5A-E"),
        (readme, "P5A-F2C"),
        (readme, "Publish is not Activate"),
        (project_status, "C++ PoC V0.60"),
        (project_status, "P5A-C 本地结构化/图形化编辑"),
        (project_status, "P5A-D1"),
        (project_status, "P5A-D2 persisted compile"),
        (project_status, "P5A-E confirmed publish"),
        (project_status, "P5A-F2A approval-referenced durable HTTP execution"),
        (project_status, "P5A-F2B single-instance controlled reload verification"),
        (project_status, "P5A-F2C server-owned freshness"),
        (handoff, "当前项目处于 C++ PoC V0.60 阶段"),
        (handoff, "P5A-C 本地结构化/图形化编辑"),
        (handoff, "P5A-D1"),
        (handoff, "P5A-D2 persisted compile"),
        (handoff, "P5A-E candidate review/publish"),
        (handoff, "P5A-F2A approval-referenced durable HTTP execution"),
        (handoff, "P5A-F2B single-instance controlled reload verification"),
        (handoff, "P5A-F2C runtime verification audit/freshness"),
        (handoff, "docs/22-runtime-map-activation.md"),
        (task_plan, "P5A-D2 atomic compile"),
        (task_plan, "P5A-F2A approval-referenced durable HTTP execution"),
        (task_plan, "P5A-F2B controlled reload verification"),
        (outbox_doc, "P5A-D1 immutable DRAFT"),
        (outbox_doc, "P5A-D2"),
        (environment_example, "MAP_AUTHORING_SERVICE_PORT=8085"),
        (environment_example, "MAP_AUTHORING_CREATED_BY=map-authoring-service"),
        (environment_example, "map.activation.execute"),
        (environment_example, "map.runtime.verify"),
        (environment_example, "MAP_RUNTIME_MAP_SERVICE_BASE_URL="),
        (
            environment_example,
            "MAP_AUTHORING_ARTIFACT_ROOT=/var/lib/mhs/map-artifacts",
        ),
        (
            environment_example,
            "VITE_MAP_AUTHORING_API_PROXY_TARGET=http://localhost:8085",
        ),
        (
            environment_example,
            "VITE_MAP_ACTIVATION_API_PROXY_TARGET=http://localhost:8086",
        ),
        (services_readme, "map-authoring-service"),
        (services_readme, "map-activation-service"),
        (activation_readme, "GET  /api/v1/map-runtime/maintenance"),
        (activation_readme, "POST /api/v1/map-runtime/maintenance-windows"),
        (
            activation_readme,
            "POST /api/v1/map-runtime/maintenance-windows/{windowId}/activation-commands",
        ),
        (activation_readme, "map.activation.execute"),
        (activation_readme, "map.runtime.verify"),
        (activation_readme, "runtime-verifications"),
        (activation_readme, "runtimeReverificationRequired=true"),
        (activation_readme, "onlineRolloutPerformed=false"),
        (operations_ui_readme, "activation-commands"),
        (operations_ui_readme, "map.activation.execute"),
        (operations_ui_readme, "in-system four-eyes"),
        (frontend_architecture, "P5A-F2C"),
        (frontend_architecture, "map.activation.execute"),
        (authoring_readme, "POST /api/v1/maps/versions"),
        (
            authoring_readme,
            "POST /api/v1/maps/versions/{mapVersionId}/compile",
        ),
        (
            authoring_readme,
            "GET /api/v1/maps/versions/{mapVersionId}/impact",
        ),
        (
            authoring_readme,
            "POST /api/v1/maps/versions/{mapVersionId}/publish",
        ),
        (authoring_readme, "runtimeChanged=false"),
        (authoring_readme, "filesystem root (`/`)"),
        (authoring_readme, "creating missing directories one level at a time"),
        (authoring_readme, "do not use a symlink"),
    ]
    missing = [marker for text, marker in required if marker not in text]
    if missing:
        raise SystemExit(f"contract/document markers missing: {', '.join(missing)}")
    audit_receipt_marker = "    MapRuntimeVerificationAuditReceipt:"
    mutation_receipt_marker = "    MapRuntimeVerificationReceipt:"
    envelope_marker = "    MapRuntimeVerificationEnvelope:"
    audit_receipt = openapi.split(audit_receipt_marker, 1)[1].split(
        mutation_receipt_marker, 1
    )[0]
    mutation_receipt = openapi.split(mutation_receipt_marker, 1)[1].split(
        envelope_marker, 1
    )[0]
    verification_id_parameter = openapi.split(
        "    MapRuntimeVerificationId:", 1
    )[1].split("    RequiredIdempotencyKey:", 1)[0]
    if "additionalProperties: false" not in audit_receipt:
        raise SystemExit("runtime verification audit receipt must stay strict")
    if "        idempotentReplay:" in audit_receipt:
        raise SystemExit(
            "runtime verification GET audit receipt must exclude idempotentReplay"
        )
    if (
        "additionalProperties: false" not in mutation_receipt
        or "idempotentReplay" not in mutation_receipt
    ):
        raise SystemExit(
            "runtime verification POST receipt must stay strict and expose replay"
        )
    lowercase_uuid_pattern = (
        'pattern: "^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-'
        '[0-9a-f]{4}-[0-9a-f]{12}$"'
    )
    if lowercase_uuid_pattern not in verification_id_parameter:
        raise SystemExit(
            "runtime verification path identity must stay a lowercase UUID"
        )
    forbidden_runtime_routes = [
        "  /api/v1/map-runtime/activate:",
        "  /api/v1/map-runtime/rollback:",
        "  /api/v1/map-runtime/execute:",
    ]
    present_forbidden = [
        route for route in forbidden_runtime_routes if route in openapi
    ]
    if present_forbidden:
        raise SystemExit(
            "runtime mutation must stay on the window-scoped command resource: "
            + ", ".join(present_forbidden)
        )
    print("OpenAPI and version markers ok")


def check_cpp_text() -> None:
    vda_header = (ROOT / "cpp/include/amr/vda5050.hpp").read_text(encoding="utf-8")
    vda_source = (ROOT / "cpp/src/vda5050.cpp").read_text(encoding="utf-8")
    gateway_demo = (ROOT / "cpp/apps/demo_vda5050_mqtt_gateway.cpp").read_text(
        encoding="utf-8"
    )
    kernel_gateway_bridge = (
        ROOT / "cpp/include/amr/kernel_gateway_bridge.hpp"
    ).read_text(encoding="utf-8")
    kernel_http_service = (
        ROOT / "cpp/include/amr/kernel_http_service.hpp"
    ).read_text(encoding="utf-8")
    kernel_runtime_config = (
        ROOT / "cpp/include/amr/kernel_runtime_config.hpp"
    ).read_text(encoding="utf-8")
    kernel_http_service_source = (
        ROOT / "cpp/src/kernel_http_service.cpp"
    ).read_text(encoding="utf-8")
    kernel_service_smoke = (
        ROOT / "scripts/run_kernel_service_smoke.py"
    ).read_text(encoding="utf-8")
    mock_vehicle_runtime = (
        ROOT / "cpp/include/amr/mock_vehicle_runtime.hpp"
    ).read_text(encoding="utf-8")
    ros2_gazebo_adapter = (
        ROOT / "cpp/include/amr/ros2_gazebo_mock_vehicle_adapter.hpp"
    ).read_text(encoding="utf-8")
    recovery = (ROOT / "cpp/include/amr/recovery.hpp").read_text(
        encoding="utf-8"
    )
    recovery_source = (ROOT / "cpp/src/recovery.cpp").read_text(
        encoding="utf-8"
    )
    kernel_source = (ROOT / "cpp/src/kernel.cpp").read_text(encoding="utf-8")
    rmf_source = (ROOT / "cpp/src/rmf_bridge.cpp").read_text(encoding="utf-8")
    postgres_repository_source = (
        ROOT / "cpp/src/postgres_repository.cpp"
    ).read_text(encoding="utf-8")
    sim_mqtt_demo = (ROOT / "cpp/apps/demo_sim_mqtt_closed_loop.cpp").read_text(
        encoding="utf-8"
    )
    sim_mqtt_reassign_demo = (
        ROOT / "cpp/apps/demo_sim_mqtt_reassign_loop.cpp"
    ).read_text(encoding="utf-8")
    simulation_docker_smoke = (
        ROOT / "scripts/run_simulation_docker_smoke.py"
    ).read_text(encoding="utf-8")
    real_mqtt_smoke = (ROOT / "scripts/run_real_mqtt_smoke.py").read_text(
        encoding="utf-8"
    )
    transactional_outbox_smoke = (
        ROOT / "scripts/run_transactional_outbox_smoke.py"
    ).read_text(encoding="utf-8")
    outbox_header = (ROOT / "cpp/include/amr/vda5050_outbox.hpp").read_text(
        encoding="utf-8"
    )
    outbox_source = (ROOT / "cpp/src/vda5050_outbox.cpp").read_text(
        encoding="utf-8"
    )
    paho_source = (ROOT / "cpp/src/paho_mqtt_session.cpp").read_text(
        encoding="utf-8"
    )
    outbox_worker = (
        ROOT / "cpp/apps/vda5050_outbox_worker_main.cpp"
    ).read_text(encoding="utf-8")
    operations_ui_smoke = (
        ROOT / "scripts/run_operations_ui_smoke.py"
    ).read_text(encoding="utf-8")
    real_rmf_smoke = (ROOT / "scripts/run_real_rmf_smoke.py").read_text(
        encoding="utf-8"
    )
    rmf_api_node = (
        ROOT
        / "simulation/ros2_ws/src/amr_rmf_adapter/src/rmf_task_api_client_node.cpp"
    ).read_text(encoding="utf-8")
    rmf_bidder_node = (
        ROOT
        / "simulation/ros2_ws/src/amr_rmf_adapter/src/rmf_mock_fleet_bidder_node.cpp"
    ).read_text(encoding="utf-8")
    rmf_easy_adapter_node = (
        ROOT
        / "simulation/ros2_ws/src/amr_rmf_adapter/src/rmf_easy_full_control_adapter_node.cpp"
    ).read_text(encoding="utf-8")
    rmf_adapter_cmake = (
        ROOT / "simulation/ros2_ws/src/amr_rmf_adapter/CMakeLists.txt"
    ).read_text(encoding="utf-8")
    docs_readme = (ROOT / "docs/README.md").read_text(encoding="utf-8")
    project_status = (ROOT / "docs/14-project-status.md").read_text(
        encoding="utf-8"
    )
    handoff_doc = (
        ROOT / "docs/17-project-handoff-and-next-plan.md"
    ).read_text(encoding="utf-8")
    ros2_package = (
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/package.xml"
    ).read_text(encoding="utf-8")
    ros2_node = (
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/src/mock_vehicle_node.cpp"
    ).read_text(encoding="utf-8")
    gazebo_pose_bridge_node = (
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/src/gazebo_pose_bridge_node.cpp"
    ).read_text(encoding="utf-8")
    mqtt_bridge_node = (
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/src/vda5050_mqtt_bridge_node.cpp"
    ).read_text(encoding="utf-8")
    makefile = (ROOT / "Makefile").read_text(encoding="utf-8")
    simulation_dockerfile = (ROOT / "infra/simulation/Dockerfile").read_text(
        encoding="utf-8"
    )
    simulation_entrypoint = (ROOT / "infra/simulation/entrypoint.sh").read_text(
        encoding="utf-8"
    )
    map_compiler_header = (ROOT / "cpp/include/amr/map_compiler.hpp").read_text(
        encoding="utf-8"
    )
    map_compiler_source = (ROOT / "cpp/src/map_compiler.cpp").read_text(
        encoding="utf-8"
    )
    runtime_map_header = (ROOT / "cpp/include/amr/runtime_map.hpp").read_text(
        encoding="utf-8"
    )
    runtime_map_source = (ROOT / "cpp/src/runtime_map.cpp").read_text(
        encoding="utf-8"
    )
    map_http_service = (ROOT / "cpp/src/map_http_service.cpp").read_text(
        encoding="utf-8"
    )
    map_authoring_http_service = (
        ROOT / "cpp/src/map_authoring_http_service.cpp"
    ).read_text(encoding="utf-8")
    map_activation_http_service = (
        ROOT / "cpp/src/map_activation_http_service.cpp"
    ).read_text(encoding="utf-8")
    map_runtime_verification_workflow = (
        ROOT / "cpp/src/map_runtime_verification_workflow.cpp"
    ).read_text(encoding="utf-8")
    map_artifact_store = (
        ROOT / "cpp/src/map_artifact_store.cpp"
    ).read_text(encoding="utf-8")
    map_authoring_compile_workflow = (
        ROOT / "cpp/src/map_authoring_compile_workflow.cpp"
    ).read_text(encoding="utf-8")
    map_authoring_review_workflow = (
        ROOT / "cpp/src/map_authoring_review_workflow.cpp"
    ).read_text(encoding="utf-8")
    map_authoring_publish_workflow = (
        ROOT / "cpp/src/map_authoring_publish_workflow.cpp"
    ).read_text(encoding="utf-8")
    http_server_source = (ROOT / "cpp/src/http_server.cpp").read_text(
        encoding="utf-8"
    )
    map_service_main = (ROOT / "cpp/apps/map_service_main.cpp").read_text(
        encoding="utf-8"
    )
    map_authoring_service_main = (
        ROOT / "cpp/apps/map_authoring_service_main.cpp"
    ).read_text(encoding="utf-8")
    map_activation_service_main = (
        ROOT / "cpp/apps/map_activation_service_main.cpp"
    ).read_text(encoding="utf-8")
    map_http_service_tests = (
        ROOT / "cpp/tests/map_http_service_tests.cpp"
    ).read_text(encoding="utf-8")
    http_client_tests = (
        ROOT / "cpp/tests/http_client_tests.cpp"
    ).read_text(encoding="utf-8")
    map_authoring_http_service_tests = (
        ROOT / "cpp/tests/map_authoring_http_service_tests.cpp"
    ).read_text(encoding="utf-8")
    map_activation_http_service_tests = (
        ROOT / "cpp/tests/map_activation_http_service_tests.cpp"
    ).read_text(encoding="utf-8")
    map_maintenance_repository_tests = (
        ROOT / "cpp/tests/map_maintenance_repository_tests.cpp"
    ).read_text(encoding="utf-8")
    map_runtime_verification_workflow_tests = (
        ROOT / "cpp/tests/map_runtime_verification_workflow_tests.cpp"
    ).read_text(encoding="utf-8")
    map_authoring_compile_workflow_tests = (
        ROOT / "cpp/tests/map_authoring_compile_workflow_tests.cpp"
    ).read_text(encoding="utf-8")
    map_authoring_review_workflow_tests = (
        ROOT / "cpp/tests/map_authoring_review_workflow_tests.cpp"
    ).read_text(encoding="utf-8")
    map_authoring_publish_workflow_tests = (
        ROOT / "cpp/tests/map_authoring_publish_workflow_tests.cpp"
    ).read_text(encoding="utf-8")
    map_repository_source = (
        ROOT / "cpp/src/postgres_map_repository.cpp"
    ).read_text(encoding="utf-8")
    map_compiler_cli = (ROOT / "cpp/apps/map_compiler_main.cpp").read_text(
        encoding="utf-8"
    )
    map_compiler_tests = (ROOT / "cpp/tests/map_compiler_tests.cpp").read_text(
        encoding="utf-8"
    )
    runtime_map_tests = (ROOT / "cpp/tests/runtime_map_tests.cpp").read_text(
        encoding="utf-8"
    )
    map_postgres_smoke = (
        ROOT / "scripts/run_map_postgres_smoke.py"
    ).read_text(encoding="utf-8")
    map_authoring_postgres_smoke = (
        ROOT / "scripts/run_map_authoring_postgres_smoke.py"
    ).read_text(encoding="utf-8")
    map_activation_postgres_smoke = (
        ROOT / "scripts/run_map_activation_postgres_smoke.py"
    ).read_text(encoding="utf-8")
    map_runtime_verification_migration = (
        ROOT / "db/migrations/008-map-runtime-verification.sql"
    ).read_text(encoding="utf-8")
    durable_pause_resume_migration = (
        ROOT / "db/migrations/009-durable-pause-resume.sql"
    ).read_text(encoding="utf-8")
    active_order_vehicle_control_migration = (
        ROOT / "db/migrations/010-active-order-vehicle-control.sql"
    ).read_text(encoding="utf-8")
    map_runtime_verification_freshness_migration = (
        ROOT / "db/migrations/011-map-runtime-verification-freshness.sql"
    ).read_text(encoding="utf-8")
    map_authoring_migration = (
        ROOT / "db/migrations/005-map-authoring-source.sql"
    ).read_text(encoding="utf-8")
    map_cli_smoke = (ROOT / "scripts/run_map_cli_smoke.py").read_text(
        encoding="utf-8"
    )
    runtime_map_doc = (ROOT / "docs/22-runtime-map-activation.md").read_text(
        encoding="utf-8"
    )
    required = [
        (vda_header, "parse_vda5050_state_json"),
        (vda_header, "parse_vda5050_connection_json"),
        (vda_source, "parse_vda5050_state_json"),
        (vda_source, "parse_vda5050_connection_json"),
        (vda_source, "parse_string_fields"),
        (vda_source, "errorType"),
        (gateway_demo, "parsedStates"),
        (kernel_gateway_bridge, "apply_vda5050_inbound_to_kernel"),
        (kernel_gateway_bridge, "KernelInboundStateResult"),
        (kernel_gateway_bridge, "reassign_outcome"),
        (kernel_http_service, "KernelHttpService"),
        (kernel_runtime_config, "KernelRuntimeConfig"),
        (kernel_http_service_source, "/internal/v1/vda5050/state"),
        (kernel_http_service_source, "/internal/v1/vda5050/connection"),
        (kernel_http_service_source, 'parts[2] == "rmf"'),
        (kernel_http_service_source, 'request.method == "GET"'),
        (kernel_http_service_source, 'parts[5] == "submission"'),
        (kernel_http_service_source, 'parts[5] == "navigation-intents"'),
        (kernel_http_service_source, "heartbeat-timeout"),
        (kernel_service_smoke, "amr_kernel_service"),
        (kernel_service_smoke, "/internal/v1/vda5050/state"),
        (kernel_service_smoke, "/internal/v1/vda5050/connection"),
        (kernel_service_smoke, "/internal/v1/rmf/transport-orders/"),
        (kernel_service_smoke, "rmfTaskId"),
        (kernel_service_smoke, "heartbeat-timeout"),
        (kernel_service_smoke, "AUTO_RESUME"),
        (kernel_service_smoke, "PICK_FAILED"),
        (kernel_service_smoke, "RETRY_SAME_VEHICLE"),
        (kernel_service_smoke, "KERNEL_SERVICE_POSTGRES_WAIT_SECONDS"),
        (mock_vehicle_runtime, "MockVehicleRuntime"),
        (mock_vehicle_runtime, "parse_mock_vehicle_order_json"),
        (ros2_gazebo_adapter, "Ros2GazeboMockVehicleAdapter"),
        (ros2_gazebo_adapter, "Ros2GazeboMockVehicleTick"),
        (recovery, "VehicleHeartbeatPolicy"),
        (recovery, "ReconnectDecision"),
        (recovery, "TaskFailureAssessment"),
        (recovery_source, "STATE_HEARTBEAT_UNSTABLE"),
        (recovery_source, "RECONNECT_AUTO_RESUME"),
        (recovery_source, "TASK_FAILURE_PICK_FAILED_RETRY_SAME_VEHICLE"),
        (kernel_source, "update_order_progress_from_state"),
        (kernel_source, "is_final_route_node"),
        (kernel_source, "find_reassign_target"),
        (kernel_source, "handle_task_failure_recovery"),
        (kernel_source, "TASK_FAILURE_REASSIGN_NO_AVAILABLE_VEHICLE"),
        (kernel_source, "mark_vehicle_unstable"),
        (kernel_source, "handle_vehicle_heartbeat_timeout"),
        (kernel_source, "reconcile_reconnected_vehicle"),
        (kernel_source, "begin_rmf_dispatch"),
        (kernel_source, "apply_rmf_task_submission"),
        (kernel_source, "apply_rmf_navigation_intent_result"),
        (kernel_source, "request_order_cancel"),
        (kernel_source, "matching_cancel_action_state"),
        (kernel_source, "enqueue_vda5050_order"),
        (kernel_source, '"postgres-outbox"'),
        (kernel_source, "route_matches_order_runtime_map"),
        (kernel_http_service_source, 'json_string_field(body, "siteCode")'),
        (outbox_header, "Vda5050OutboxWorker"),
        (outbox_source, "mark_published"),
        (outbox_source, "mark_failed"),
        (paho_source, "publish_timeout_milliseconds"),
        (paho_source, "client_.reset()"),
        (outbox_worker, "--claim-only"),
        (outbox_worker, "VDA5050_OUTBOX_TRANSPORT"),
        (rmf_source, "parse_rmf_route_plan_json"),
        (rmf_source, "parse_rmf_task_submission_json"),
        (rmf_source, "parse_rmf_navigation_intent_json"),
        (rmf_source, "activationGeneration"),
        (vda_source, "node.map_id"),
        (postgres_repository_source, "site_map_runtime"),
        (postgres_repository_source, "map_activation_generation"),
        (postgres_repository_source, "map_manifest_sha256"),
        (postgres_repository_source, "next_sequence_for_order"),
        (postgres_repository_source, "find_by_order_and_idempotency"),
        (postgres_repository_source, "find_by_control_command_id"),
        (sim_mqtt_demo, "amr-demo-sim-mqtt-closed-loop"),
        (sim_mqtt_demo, "Ros2GazeboMockVehicleAdapter"),
        (sim_mqtt_demo, "apply_vda5050_inbound_to_kernel"),
        (sim_mqtt_demo, "finalStatus"),
        (sim_mqtt_reassign_demo, "amr-demo-sim-mqtt-reassign-loop"),
        (sim_mqtt_reassign_demo, "VEHICLE_ERROR"),
        (sim_mqtt_reassign_demo, "REASSIGN_VEHICLE"),
        (sim_mqtt_reassign_demo, "sim_amr_002"),
        (simulation_docker_smoke, "mock_fleet_mqtt_gazebo.launch.xml"),
        (simulation_docker_smoke, "colcon build --packages-select amr_mock_vehicle"),
        (simulation_docker_smoke, "DOCKER_NOT_FOUND"),
        (docs_readme, "17-project-handoff-and-next-plan.md"),
        (docs_readme, "22-runtime-map-activation.md"),
        (project_status, "docs/17-project-handoff-and-next-plan.md"),
        (handoff_doc, "当前项目处于 C++ PoC V0.60 阶段"),
        (handoff_doc, "PARK-01 -> PICK-01 -> LIFT-F1 -> LIFT-F2 -> DROP-01"),
        (handoff_doc, "下一步优先级"),
        (handoff_doc, "工作分工建议"),
        (handoff_doc, "接手检查清单"),
        (handoff_doc, "make cpp-demo-sim-mqtt-reassign-loop"),
        (ros2_package, "amr_mock_vehicle"),
        (ros2_package, "ros_gz_interfaces"),
        (ros2_package, "ros_gz_bridge"),
        (ros2_node, "Ros2GazeboMockVehicleAdapter"),
        (ros2_node, "PoseStamped"),
        (mqtt_bridge_node, "PahoMqttSession"),
        (mqtt_bridge_node, "vda5050_mqtt_bridge"),
        (mqtt_bridge_node, "mqtt_reconnect_timer_"),
        (mqtt_bridge_node, "get_topic_name"),
        (mqtt_bridge_node, "latest_pending_state_payload_"),
        (mqtt_bridge_node, "published the latest buffered VDA5050 state"),
        (gazebo_pose_bridge_node, "SetEntityPose"),
        (gazebo_pose_bridge_node, "Entity::MODEL"),
        (makefile, "sim-build"),
        (makefile, "sim-run-mock-vehicle"),
        (makefile, "sim-run-gazebo-world"),
        (makefile, "sim-run-mock-vehicle-gazebo"),
        (makefile, "sim-run-vda-mqtt-bridge"),
        (makefile, "sim-run-mock-vehicle-mqtt-gazebo"),
        (makefile, "sim-run-mock-fleet-mqtt-gazebo"),
        (makefile, "sim-run-rmf-mock-bidder"),
        (makefile, "sim-run-rmf-schedule"),
        (makefile, "sim-run-rmf-easy-adapter"),
        (makefile, "sim-docker-smoke"),
        (makefile, "mqtt-real-smoke"),
        (makefile, "postgres-migrate"),
        (makefile, "transactional-outbox-smoke"),
        (makefile, "operations-ui-smoke"),
        (makefile, "rmf-real-smoke"),
        (real_mqtt_smoke, "paho-mqtt-cpp"),
        (real_mqtt_smoke, "finalStatus"),
        (transactional_outbox_smoke, "migrationRepeatable"),
        (transactional_outbox_smoke, "RETRY_SCHEDULED"),
        (transactional_outbox_smoke, "deliverySemantics"),
        (transactional_outbox_smoke, "databaseReconnectVerified"),
        (transactional_outbox_smoke, "SUPERSEDED"),
        (transactional_outbox_smoke, "durableCancel"),
        (transactional_outbox_smoke, "durablePauseResume"),
        (
            transactional_outbox_smoke,
            "vehicleScopedReplayAfterReassignmentVerified",
        ),
        (transactional_outbox_smoke, "VDA5050_CONTROL_ACK_INCONSISTENT"),
        (transactional_outbox_smoke, "instantActionStates"),
        (transactional_outbox_smoke, "pauseCancelWinsVerified"),
        (transactional_outbox_smoke, "offlineReconnectCancelWinsVerified"),
        (transactional_outbox_smoke, "002-durable-control-commands.sql"),
        (transactional_outbox_smoke, "009-durable-pause-resume.sql"),
        (transactional_outbox_smoke, "010-active-order-vehicle-control.sql"),
        (
            transactional_outbox_smoke,
            "011-map-runtime-verification-freshness.sql",
        ),
        (operations_ui_smoke, "VITE_API_PROXY_TARGET"),
        (operations_ui_smoke, "VITE_MAP_API_PROXY_TARGET"),
        (operations_ui_smoke, "/api/v1/maps/current/ui-map"),
        (operations_ui_smoke, "mapProxyVerified"),
        (operations_ui_smoke, "mapRuntimeVerificationAuditReadProxyVerified"),
        (
            operations_ui_smoke,
            "/api/v1/map-runtime/runtime-verifications?limit=20",
        ),
        (operations_ui_smoke, "/api/v1/vehicles"),
        (real_rmf_smoke, "rmf_task_dispatcher"),
        (real_rmf_smoke, "rmf_task_msgs/ApiRequest"),
        (real_rmf_smoke, "dispatchStatus"),
        (real_rmf_smoke, "sim_amr_001"),
        (real_rmf_smoke, "rmf_easy_full_control_adapter_node"),
        (real_rmf_smoke, "routeSource"),
        (real_rmf_smoke, "executionComplete"),
        (real_rmf_smoke, "lastOrderUpdateId"),
        (real_rmf_smoke, "kernelRoutePersisted"),
        (real_rmf_smoke, "kernelStatus"),
        (real_rmf_smoke, "kernelRmfTaskId"),
        (real_rmf_smoke, "storageBackend"),
        (real_rmf_smoke, "kernelRestartVerified"),
        (real_rmf_smoke, "publishMode"),
        (real_rmf_smoke, "postgres-outbox"),
        (real_rmf_smoke, "RMF_NAVIGATION_INTENT"),
        (real_rmf_smoke, "navigationIntentReplayVerified"),
        (real_rmf_smoke, "firstSegmentCompletionFenced"),
        (real_rmf_smoke, "adapterOrderPublisher"),
        (real_rmf_smoke, "mqttBridgeSolePublisher"),
        (real_rmf_smoke, "mqttBrokerRestartVerified"),
        (real_rmf_smoke, "resolved_state_loop"),
        (real_rmf_smoke, "outboxUpdateIds"),
        (real_rmf_smoke, "fileOutboxEmpty"),
        (real_rmf_smoke, "durableRmfCancelVerified"),
        (real_rmf_smoke, "activeOrderVehicleScopedPauseResumeVerified"),
        (real_rmf_smoke, "rmfCancelAcknowledged"),
        (real_rmf_smoke, "002-durable-control-commands.sql"),
        (real_rmf_smoke, "009-durable-pause-resume.sql"),
        (real_rmf_smoke, "010-active-order-vehicle-control.sql"),
        (real_rmf_smoke, "011-map-runtime-verification-freshness.sql"),
        (real_rmf_smoke, "004-map-runtime-activation.sql"),
        (real_rmf_smoke, "prepare_runtime_map"),
        (real_rmf_smoke, "verify_runtime_route_identity"),
        (real_rmf_smoke, "verify_runtime_vda_map_ids"),
        (real_rmf_smoke, '"manifestSha256"'),
        (real_rmf_smoke, '"activationGeneration"'),
        (real_rmf_smoke, "mhs-real-rmf-runtime-map-"),
        (real_rmf_smoke, "mhs-rmf-map-anchor-guard.log"),
        (real_rmf_smoke, "cleanup_errors"),
        (real_rmf_smoke, "AMR_STORAGE_BACKEND"),
        (real_rmf_smoke, "/vda5050/v3/demo/sim_001/order"),
        (rmf_api_node, "SimpleHttpClient"),
        (rmf_api_node, "kernel_base_url"),
        (rmf_api_node, "task_api_requests"),
        (rmf_api_node, "dispatch_states"),
        (rmf_api_node, "mhs/rmf/route_plans"),
        (rmf_api_node, "wait_for_route"),
        (rmf_api_node, "wait_for_execution"),
        (rmf_api_node, "mhs/rmf/execution_events"),
        (rmf_api_node, "kernel_closed_loop"),
        (rmf_api_node, "/internal/v1/rmf/transport-orders/"),
        (rmf_api_node, "kernelSnapshotHttpStatus"),
        (rmf_api_node, "cancel_task_request"),
        (rmf_api_node, "rmfCancelAcknowledged"),
        (rmf_bidder_node, "rmf_task/bid_notice"),
        (rmf_bidder_node, "rmf_task/dispatch_request"),
        (rmf_easy_adapter_node, "Adapter::make"),
        (rmf_easy_adapter_node, "add_easy_fleet"),
        (rmf_easy_adapter_node, "navigation-intents"),
        (rmf_easy_adapter_node, "post_vda_state"),
        (rmf_easy_adapter_node, "parse_vda5050_state_json"),
        (rmf_easy_adapter_node, "mhs/rmf/execution_events"),
        (rmf_easy_adapter_node, "quickest_path"),
        (rmf_easy_adapter_node, "mhs/rmf/route_plans"),
        (rmf_easy_adapter_node, "runtime_map_manifest"),
        (rmf_easy_adapter_node, "map_manifest_sha256"),
        (rmf_easy_adapter_node, "map_activation_generation"),
        (rmf_easy_adapter_node, "load_runtime_map_bundle"),
        (rmf_easy_adapter_node, "edge_by_rmf_waypoints"),
        (rmf_easy_adapter_node, "node_by_vda_node_id"),
        (rmf_adapter_cmake, "file(SHA256"),
        (rmf_adapter_cmake, "CMAKE_CONFIGURE_DEPENDS"),
        (rmf_adapter_cmake, "AMR_DEFAULT_RUNTIME_MAP_MANIFEST_SHA256"),
        (rmf_adapter_cmake, "examples/maps/compiled/mvp-simple/manifest.json"),
        (makefile, "cpp-demo-sim-mqtt-loop"),
        (makefile, "cpp-demo-sim-mqtt-reassign-loop"),
        (makefile, "sim-image-build"),
        (makefile, "cpp-demo-recovery"),
        (simulation_dockerfile, "libpaho-mqttpp-dev"),
        (simulation_dockerfile, "libpq-dev"),
        (simulation_dockerfile, "ros-${ROS_DISTRO}-rmf-task-ros2"),
        (simulation_dockerfile, "ros-${ROS_DISTRO}-rmf-fleet-adapter"),
        (simulation_dockerfile, "ros-${ROS_DISTRO}-ros-gz-bridge"),
        (simulation_dockerfile, "python3-colcon-common-extensions"),
        (simulation_dockerfile, "nlohmann-json3-dev"),
        (simulation_entrypoint, "simulation/ros2_ws/install/setup.bash"),
        (map_compiler_header, "PostgresMapRepository"),
        (map_compiler_header, "compile_unified_map"),
        (map_compiler_header, '"mhs-map-compiler/0.2.0"'),
        (map_compiler_source, "parse_and_validate_unified_map_json"),
        (map_compiler_source, "DUPLICATE_DIRECTED_LANE_ENDPOINT"),
        (map_compiler_source, "JSON_DEPTH_LIMIT_EXCEEDED"),
        (map_compiler_source, "ISSUE_LIMIT_EXCEEDED"),
        (map_compiler_source, "CANONICAL_SOURCE_TOO_LARGE"),
        (http_server_source, "receive_before"),
        (http_server_source, "MSG_DONTWAIT"),
        (http_server_source, "kSocketTimeout"),
        (map_repository_source, "source_sha256"),
        (map_repository_source, "mark_validated"),
        (map_repository_source, "ARCHIVED"),
        (map_repository_source, "activate_maintenance_window"),
        (map_repository_source, "rollback_maintenance_window"),
        (map_repository_source, "maps.runtime.find_maintenance_blockers"),
        (map_repository_source, "'PENDING', 'IN_FLIGHT', 'FAILED'"),
        (map_repository_source, "'STARTING', 'RUNNING'"),
        (map_repository_source, "maps.activation.insert_event"),
        (map_repository_source, "maps.runtime.find_window_activation_command"),
        (map_compiler_cli, 'command.command == "import"'),
        (map_compiler_cli, 'command.command == "publish"'),
        (map_compiler_cli, 'command.command == "runtime-validate"'),
        (map_compiler_cli, 'command.command == "resolve-active"'),
        (map_compiler_cli, 'command.command == "activate"'),
        (map_compiler_cli, 'command.command == "rollback"'),
        (map_compiler_cli, "idempotentReplay"),
        (runtime_map_header, "RuntimeMapBundle"),
        (runtime_map_header, "node_by_location_code"),
        (runtime_map_header, "edge_by_rmf_waypoints"),
        (runtime_map_source, '"mhs.map-artifacts/v1"'),
        (runtime_map_source, "validate_directory_contents"),
        (runtime_map_source, "load_runtime_map_bundle"),
        (runtime_map_source, "ui_map_json_"),
        (map_http_service, '"/api/v1/maps/current/ui-map"'),
        (map_http_service, '"/api/v1/maps/validate"'),
        (map_http_service, '"MAP_RUNTIME_NOT_FOUND"'),
        (map_http_service, '"SITE_SCOPE_MISMATCH"'),
        (map_http_service, '"canonicalSource"'),
        (map_http_service, '"UNSUPPORTED_MEDIA_TYPE"'),
        (map_http_service, '"PAYLOAD_TOO_LARGE"'),
        (map_http_service, "activationGeneration"),
        (map_http_service, "require_same_path"),
        (map_service_main, "MAP_SITE_CODE"),
        (map_service_main, "MAP_SERVICE_PORT"),
        (map_activation_http_service, '"/runtime-verifications"'),
        (map_activation_http_service, '"map.runtime.verify"'),
        (map_activation_http_service, '"MAP_RUNTIME_VERIFICATION_FAILED"'),
        (map_activation_http_service, '"MAP_RUNTIME_VERIFICATION_EXPIRED"'),
        (map_activation_http_service, '"runtimeReverificationRequired"'),
        (map_runtime_verification_workflow, '"ENDPOINT_IDENTITY_MISMATCH"'),
        (map_activation_service_main, "MAP_RUNTIME_MAP_SERVICE_BASE_URL"),
        (
            map_activation_service_main,
            "MAP_RUNTIME_VERIFICATION_MAX_AGE_SECONDS",
        ),
        (map_activation_service_main, "find_runtime_verification_replay"),
        (map_http_service_tests, "map HTTP service tests passed"),
        (map_http_service_tests, "runtime identity rejection"),
        (http_client_tests, "test_slow_drip_uses_one_absolute_deadline"),
        (http_client_tests, "test_stalled_peer_cannot_extend_request_send_deadline"),
        (map_compiler_tests, "checked-in golden"),
        (map_compiler_tests, "PostgreSQL map runtime activation and replay"),
        (runtime_map_tests, "runtime map tests passed"),
        (map_postgres_smoke, "003-map-compiler.sql"),
        (map_postgres_smoke, "004-map-runtime-activation.sql"),
        (map_postgres_smoke, "005-map-authoring-source.sql"),
        (map_postgres_smoke, '"resolve-active"'),
        (map_postgres_smoke, '"rollback"'),
        (map_postgres_smoke, "ARCHIVED"),
        (map_postgres_smoke, "FAILED_OUTBOX"),
        (map_postgres_smoke, "STARTING_SIMULATION"),
        (map_postgres_smoke, "mapServiceReadModel"),
        (map_postgres_smoke, '"/api/v1/maps/current/ui-map"'),
        (map_authoring_migration, "ADD COLUMN IF NOT EXISTS source_canonical text"),
        (map_authoring_migration, "CREATE EXTENSION IF NOT EXISTS pgcrypto"),
        (map_authoring_migration, "octet_length(source_canonical) <= 4194304"),
        (map_authoring_migration, "source_payload = source_canonical::jsonb"),
        (map_authoring_migration, "digest(convert_to(source_canonical, 'UTF8'), 'sha256')"),
        (map_authoring_http_service, 'constexpr const char* kCollectionPath = "/api/v1/maps/versions"'),
        (map_authoring_http_service, 'constexpr const char* kSourcePathSuffix = "/source"'),
        (map_authoring_http_service, 'constexpr const char* kCompilePathSuffix = "/compile"'),
        (map_authoring_http_service, 'constexpr const char* kUiMapPathSuffix = "/ui-map"'),
        (map_authoring_http_service, 'constexpr const char* kImpactPathSuffix = "/impact"'),
        (map_authoring_http_service, 'constexpr const char* kPublishPathSuffix = "/publish"'),
        (map_authoring_http_service, 'request.method == "POST"'),
        (map_authoring_http_service, 'request.method == "GET"'),
        (map_authoring_http_service, "X-Map-Source-Sha256"),
        (map_authoring_http_service, "X-Map-Manifest-Sha256"),
        (map_authoring_http_service, '"impactSha256"'),
        (map_authoring_http_service, '"runtimeChanged", false'),
        (map_authoring_http_service, "parse_and_validate_unified_map_json"),
        (map_authoring_http_service, "SITE_SCOPE_MISMATCH"),
        (map_authoring_service_main, 'MAP_AUTHORING_SERVICE_PORT'),
        (map_authoring_service_main, 'MAP_AUTHORING_CREATED_BY'),
        (map_authoring_service_main, 'MAP_AUTHORING_ARTIFACT_ROOT'),
        (map_authoring_service_main, "must be an absolute non-root path"),
        (map_authoring_service_main, "map version source payload conflict:"),
        (map_artifact_store, "write_map_artifacts_atomically"),
        (map_artifact_store, "kMapCompilerVersion"),
        (map_artifact_store, "source_sha256"),
        (map_authoring_compile_workflow, "parse_and_validate_unified_map_json"),
        (map_authoring_compile_workflow, "load_runtime_map_bundle"),
        (map_authoring_compile_workflow, "mark_validated"),
        (map_repository_source, "mv.source_sha256 IS NOT NULL"),
        (map_repository_source, "AT TIME ZONE 'UTC'"),
        (map_authoring_http_service_tests, "map authoring HTTP service tests passed"),
        (map_authoring_http_service_tests, "catalog and exact source reopen"),
        (map_authoring_http_service_tests, "authoring lifecycle boundaries"),
        (
            map_authoring_http_service_tests,
            "compile receipt is incomplete or leaks an absolute URI",
        ),
        (
            map_authoring_compile_workflow_tests,
            "map authoring compile workflow tests passed",
        ),
        (map_authoring_compile_workflow_tests, "symlink parent"),
        (map_authoring_review_workflow, '"mhs.map-impact/v1"'),
        (map_authoring_review_workflow, "kMaxExternalChanges"),
        (map_authoring_publish_workflow, "MapAuthoringImpactStale"),
        (map_authoring_publish_workflow, "expected_active"),
        (
            map_authoring_review_workflow_tests,
            "map authoring review workflow tests passed",
        ),
        (
            map_authoring_publish_workflow_tests,
            "map authoring publish workflow tests passed",
        ),
        (
            map_activation_http_service_tests,
            "map activation HTTP service tests passed",
        ),
        (
            map_maintenance_repository_tests,
            "map maintenance repository tests passed",
        ),
        (
            map_runtime_verification_workflow_tests,
            "map runtime verification workflow tests passed",
        ),
        (
            map_runtime_verification_migration,
            "map_runtime_verifications_command_target_fk",
        ),
        (
            map_runtime_verification_migration,
            "map_runtime_verifications_observed_map_identity_fk",
        ),
        (durable_pause_resume_migration, "control_commands_order_sequence_key"),
        (
            durable_pause_resume_migration,
            "control_commands_order_idempotency_key",
        ),
        (durable_pause_resume_migration, "control_commands_cancel_order_uidx"),
        (durable_pause_resume_migration, "vda5050_outbox_control_identity_fk"),
        (map_activation_postgres_smoke, '"mixedCliHttpBoundary": True'),
        (
            map_activation_postgres_smoke,
            '"runtimeVerificationDbTupleFences": True',
        ),
        (
            map_activation_postgres_smoke,
            '"runtimeVerificationAuditReadVerified": True',
        ),
        (
            map_activation_postgres_smoke,
            '"runtimeVerificationFreshnessGateVerified": True',
        ),
        (
            map_activation_postgres_smoke,
            '"runtimeVerificationLegacyBackfillVerified": True',
        ),
        (
            map_activation_postgres_smoke,
            '"expiredCloseReplayVerified": True',
        ),
        (map_authoring_postgres_smoke, "005-map-authoring-source.sql"),
        (map_authoring_postgres_smoke, '"X-Map-Source-Sha256"'),
        (map_authoring_postgres_smoke, '"/api/v1/maps/versions"'),
        (map_authoring_postgres_smoke, '"exactReplay": True'),
        (map_authoring_postgres_smoke, '"restartReopen": True'),
        (map_authoring_postgres_smoke, '"candidatePublishNonNullCasFenced": True'),
        (map_authoring_postgres_smoke, '"candidatePublishArchivedActivePreserved": True'),
        (map_authoring_postgres_smoke, '"runtimeRows": 1'),
        (map_authoring_postgres_smoke, '"activationEvents": 1'),
        (map_authoring_postgres_smoke, "legacy-no-source"),
        (map_cli_smoke, "CONCURRENT_PROCESSES"),
        (map_cli_smoke, "INVALID_JSON"),
        (map_cli_smoke, "pollutedDirectoryFenced"),
        (map_cli_smoke, '"runtime-validate"'),
        (runtime_map_doc, "不是多实例在线热切换"),
        (runtime_map_doc, "map_manifest_sha256"),
        (runtime_map_doc, "`PENDING`、`IN_FLIGHT` 或 `FAILED`"),
        (runtime_map_doc, "`STARTING` 或 `RUNNING`"),
        (makefile, "map-validate"),
        (makefile, "map-compile"),
        (makefile, "map-cli-smoke"),
        (makefile, "map-postgres-smoke"),
        (makefile, "map-authoring-postgres-smoke"),
        (makefile, "007-map-activation-command.sql"),
        (makefile, "008-map-runtime-verification.sql"),
        (makefile, "009-durable-pause-resume.sql"),
        (makefile, "010-active-order-vehicle-control.sql"),
        (makefile, "011-map-runtime-verification-freshness.sql"),
        (map_runtime_verification_freshness_migration, "freshness_max_age_seconds"),
        (map_runtime_verification_freshness_migration, "fresh_until"),
        (map_repository_source, "fresh_until > clock_timestamp()"),
        (active_order_vehicle_control_migration, "request_scope"),
        (active_order_vehicle_control_migration, "VEHICLE"),
        (makefile, "cpp-run-map-service"),
        (makefile, "cpp-run-map-authoring-service"),
        (makefile, "frontend-test"),
    ]
    missing = [marker for text, marker in required if marker not in text]
    if missing:
        raise SystemExit(f"C++ source missing markers: {', '.join(missing)}")

    forbidden = [
        (rmf_easy_adapter_node, "vda_order_publisher"),
        (rmf_easy_adapter_node, "build_vda5050_order_json"),
        (rmf_easy_adapter_node, '"N-'),
        (rmf_easy_adapter_node, '"E-'),
        (rmf_api_node, '"/submission"'),
        (rmf_api_node, '"/internal/v1/vda5050/state"'),
    ]
    present = [marker for text, marker in forbidden if marker in text]
    if present:
        raise SystemExit(
            "RMF publisher/runtime-map ownership regressed: "
            + ", ".join(present)
        )
    authoring_forbidden = [
        "/activate",
        "/rollback",
        "activate_maintenance_window",
        "rollback_maintenance_window",
    ]
    authoring_boundary_source = "\n".join(
        [map_authoring_http_service, map_authoring_service_main]
    )
    crossed = [
        marker for marker in authoring_forbidden if marker in authoring_boundary_source
    ]
    if crossed:
        raise SystemExit(
            "Map authoring service crossed its catalog-only lifecycle boundary: "
            + ", ".join(crossed)
        )
    print("C++ source markers ok")


def check_xml() -> None:
    paths = [
        ROOT / "simulation/gazebo/models/amr_box_model/model.config",
        ROOT / "simulation/gazebo/models/amr_box_model/model.sdf",
        ROOT / "simulation/gazebo/worlds/mvp_simple.world.sdf",
        ROOT / "examples/maps/compiled/mvp-simple/gazebo-world.sdf",
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/package.xml",
        ROOT / "simulation/ros2_ws/src/amr_rmf_adapter/package.xml",
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/launch/mock_vehicle.launch.xml",
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/launch/vda5050_mqtt_bridge.launch.xml",
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/launch/gazebo_pose_bridge.launch.xml",
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/launch/mock_vehicle_gazebo.launch.xml",
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/launch/mock_vehicle_mqtt_gazebo.launch.xml",
        ROOT / "simulation/ros2_ws/src/amr_mock_vehicle/launch/mock_fleet_mqtt_gazebo.launch.xml",
    ]
    for path in paths:
        ElementTree.parse(path)
        print(f"xml ok {path.relative_to(ROOT)}")


def main() -> None:
    check_required_files()
    check_compose_text()
    check_database_text()
    check_contract_text()
    check_cpp_text()
    check_xml()
    check_json()
    check_python()


if __name__ == "__main__":
    main()
