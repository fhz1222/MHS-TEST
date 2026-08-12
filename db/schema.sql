-- AMR Scheduling System MVP database schema.
-- Target database: PostgreSQL 14+.

CREATE EXTENSION IF NOT EXISTS pgcrypto;

CREATE TYPE site_status AS ENUM ('ACTIVE', 'DISABLED');
CREATE TYPE map_version_status AS ENUM ('DRAFT', 'VALIDATED', 'PUBLISHED', 'ARCHIVED');
CREATE TYPE waypoint_type AS ENUM ('NORMAL', 'LOCATION', 'CHARGER', 'PARKING', 'LIFT', 'DOOR', 'WAITING');
CREATE TYPE lane_direction AS ENUM ('ONE_WAY', 'TWO_WAY');
CREATE TYPE lane_type AS ENUM ('NORMAL', 'NARROW', 'INTERSECTION', 'LIFT', 'DOOR');
CREATE TYPE location_type AS ENUM ('PICKUP', 'DROPOFF', 'WORKSTATION', 'STORAGE', 'CHARGER', 'PARKING');
CREATE TYPE source_system AS ENUM ('WMS', 'MES', 'ERP', 'PLC', 'ASRS', 'CONVEYOR', 'ROBOT_ARM', 'CALL_TERMINAL', 'MANUAL');
CREATE TYPE transport_order_status AS ENUM (
  'CREATED',
  'ACCEPTED',
  'DISPATCHING',
  'ASSIGNED',
  'GOING_TO_PICKUP',
  'PICKING',
  'GOING_TO_DROPOFF',
  'DROPPING',
  'COMPLETED',
  'PAUSE_REQUESTED',
  'PAUSED',
  'RESUME_REQUESTED',
  'CANCEL_REQUESTED',
  'CANCELED',
  'FAILED',
  'RECOVERING',
  'MANUAL_REQUIRED'
);
CREATE TYPE task_step_type AS ENUM ('MOVE', 'PICK', 'DROP', 'SCAN', 'WEIGH', 'WAIT', 'DEVICE_ACTION', 'CALLBACK');
CREATE TYPE task_step_status AS ENUM ('PENDING', 'RUNNING', 'SUCCEEDED', 'FAILED', 'SKIPPED');
CREATE TYPE fleet_protocol AS ENUM ('VDA5050_3_0');
CREATE TYPE vehicle_status AS ENUM (
  'IDLE',
  'EXECUTING',
  'GOING_TO_PICKUP',
  'PICKING',
  'GOING_TO_DROPOFF',
  'DROPPING',
  'CHARGING',
  'PAUSED',
  'OFFLINE',
  'ERROR',
  'MAINTENANCE',
  'MANUAL_REQUIRED'
);
CREATE TYPE connection_status AS ENUM ('ONLINE', 'UNSTABLE', 'OFFLINE');
CREATE TYPE route_segment_status AS ENUM ('PLANNED', 'RELEASED', 'EXECUTING', 'COMPLETED', 'CANCELED');
CREATE TYPE device_type AS ENUM ('LIFT', 'DOOR', 'PLC', 'ASRS', 'CONVEYOR', 'ROBOT_ARM', 'SCANNER', 'SCALE', 'CALL_TERMINAL');
CREATE TYPE device_status AS ENUM ('ONLINE', 'OFFLINE', 'ERROR', 'MAINTENANCE');
CREATE TYPE reservation_resource_type AS ENUM ('LANE', 'ZONE', 'LIFT', 'DOOR', 'DEVICE');
CREATE TYPE reservation_status AS ENUM ('REQUESTED', 'RESERVED', 'OCCUPIED', 'RELEASED', 'FAILED');
CREATE TYPE incident_severity AS ENUM ('INFO', 'WARN', 'ERROR', 'CRITICAL');
CREATE TYPE incident_source_type AS ENUM ('ORDER', 'VEHICLE', 'DEVICE', 'MAP', 'RMF', 'VDA5050');
CREATE TYPE incident_status AS ENUM ('OPEN', 'RECOVERING', 'RESOLVED', 'MANUAL_REQUIRED');
CREATE TYPE recovery_strategy AS ENUM ('RETRY_SAME_VEHICLE', 'REASSIGN_VEHICLE', 'REPLAN_ROUTE', 'WAIT_DEVICE', 'MANUAL');
CREATE TYPE recovery_status AS ENUM ('RUNNING', 'SUCCEEDED', 'FAILED');
CREATE TYPE simulation_status AS ENUM ('CREATED', 'STARTING', 'RUNNING', 'STOPPED', 'FAILED');

CREATE TABLE sites (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  code text NOT NULL UNIQUE,
  name text NOT NULL,
  timezone text NOT NULL DEFAULT 'Asia/Shanghai',
  status site_status NOT NULL DEFAULT 'ACTIVE',
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE background_maps (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  site_id uuid NOT NULL REFERENCES sites(id),
  file_uri text NOT NULL,
  resolution numeric(12, 6) NOT NULL,
  origin_x numeric(12, 4) NOT NULL DEFAULT 0,
  origin_y numeric(12, 4) NOT NULL DEFAULT 0,
  origin_yaw numeric(12, 6) NOT NULL DEFAULT 0,
  created_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE floors (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  site_id uuid NOT NULL REFERENCES sites(id),
  code text NOT NULL,
  name text NOT NULL,
  elevation numeric(12, 4) NOT NULL DEFAULT 0,
  background_map_id uuid REFERENCES background_maps(id),
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (site_id, code)
);

CREATE TABLE map_versions (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  site_id uuid NOT NULL REFERENCES sites(id),
  version text NOT NULL,
  name text,
  status map_version_status NOT NULL DEFAULT 'DRAFT',
  base_version_id uuid REFERENCES map_versions(id),
  source_sha256 char(64),
  source_payload jsonb,
  source_canonical text,
  compiler_version text,
  manifest_sha256 char(64),
  manifest_artifact_uri text,
  rmf_artifact_uri text,
  vda_artifact_uri text,
  gazebo_artifact_uri text,
  ui_artifact_uri text,
  created_by text,
  published_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (site_id, version),
  UNIQUE (site_id, id),
  CONSTRAINT map_versions_source_sha256_check
    CHECK (source_sha256 IS NULL OR source_sha256 ~ '^[0-9a-f]{64}$'),
  CONSTRAINT map_versions_source_payload_check
    CHECK (source_payload IS NULL OR jsonb_typeof(source_payload) = 'object'),
  CONSTRAINT map_versions_source_pair_check
    CHECK ((source_sha256 IS NULL) = (source_payload IS NULL)),
  CONSTRAINT map_versions_source_canonical_size_check
    CHECK (source_canonical IS NULL OR
           octet_length(source_canonical) <= 4194304),
  CONSTRAINT map_versions_source_canonical_payload_check
    CHECK (source_canonical IS NULL OR
           (source_payload IS NOT NULL AND
            source_payload = source_canonical::jsonb)),
  CONSTRAINT map_versions_source_canonical_sha256_check
    CHECK (source_canonical IS NULL OR
           (source_sha256 IS NOT NULL AND
            source_sha256::text = encode(
              digest(convert_to(source_canonical, 'UTF8'), 'sha256'),
              'hex'
            ))),
  CONSTRAINT map_versions_compiler_version_check
    CHECK (compiler_version IS NULL OR btrim(compiler_version) <> ''),
  CONSTRAINT map_versions_manifest_sha256_check
    CHECK (manifest_sha256 IS NULL OR manifest_sha256 ~ '^[0-9a-f]{64}$'),
  CONSTRAINT map_versions_manifest_artifact_uri_check
    CHECK (manifest_artifact_uri IS NULL OR btrim(manifest_artifact_uri) <> ''),
  CONSTRAINT map_versions_ui_artifact_uri_check
    CHECK (ui_artifact_uri IS NULL OR btrim(ui_artifact_uri) <> '')
);

CREATE UNIQUE INDEX one_published_map_per_site
  ON map_versions(site_id)
  WHERE status = 'PUBLISHED';

CREATE TABLE site_map_runtime (
  site_id uuid PRIMARY KEY REFERENCES sites(id) ON DELETE CASCADE,
  active_map_version_id uuid NOT NULL REFERENCES map_versions(id),
  previous_map_version_id uuid REFERENCES map_versions(id),
  generation bigint NOT NULL CHECK (generation > 0),
  manifest_sha256 char(64) NOT NULL
    CHECK (manifest_sha256 ~ '^[0-9a-f]{64}$'),
  activated_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT site_map_runtime_active_site_fk
    FOREIGN KEY (site_id, active_map_version_id)
    REFERENCES map_versions(site_id, id),
  CONSTRAINT site_map_runtime_previous_site_fk
    FOREIGN KEY (site_id, previous_map_version_id)
    REFERENCES map_versions(site_id, id),
  CHECK (previous_map_version_id IS NULL OR
         previous_map_version_id <> active_map_version_id)
);

CREATE TABLE map_activation_events (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  site_id uuid NOT NULL REFERENCES sites(id) ON DELETE CASCADE,
  operation text NOT NULL CHECK (operation IN ('ACTIVATE', 'ROLLBACK')),
  mode text NOT NULL DEFAULT 'MAINTENANCE_WINDOW'
    CHECK (mode = 'MAINTENANCE_WINDOW'),
  target_map_version_id uuid NOT NULL REFERENCES map_versions(id),
  previous_map_version_id uuid REFERENCES map_versions(id),
  generation bigint NOT NULL CHECK (generation > 0),
  source_sha256 char(64) NOT NULL
    CHECK (source_sha256 ~ '^[0-9a-f]{64}$'),
  compiler_version text NOT NULL CHECK (btrim(compiler_version) <> ''),
  manifest_sha256 char(64) NOT NULL
    CHECK (manifest_sha256 ~ '^[0-9a-f]{64}$'),
  activated_by text NOT NULL CHECK (btrim(activated_by) <> ''),
  reason text,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT map_activation_events_target_site_fk
    FOREIGN KEY (site_id, target_map_version_id)
    REFERENCES map_versions(site_id, id),
  CONSTRAINT map_activation_events_previous_site_fk
    FOREIGN KEY (site_id, previous_map_version_id)
    REFERENCES map_versions(site_id, id)
);

CREATE INDEX map_activation_events_site_generation_idx
  ON map_activation_events(site_id, generation DESC, created_at DESC);

CREATE TABLE map_maintenance_windows (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  site_id uuid NOT NULL REFERENCES sites(id) ON DELETE CASCADE,
  status text NOT NULL DEFAULT 'OPEN'
    CHECK (status IN ('OPEN', 'CLOSED')),
  opened_by text NOT NULL
    CHECK (btrim(opened_by) <> '' AND length(opened_by) <= 256),
  open_reason text NOT NULL
    CHECK (btrim(open_reason) <> '' AND length(open_reason) <= 1024),
  change_reference text NOT NULL
    CHECK (btrim(change_reference) <> '' AND length(change_reference) <= 256),
  opened_at timestamptz NOT NULL DEFAULT now(),
  open_idempotency_key text NOT NULL
    CHECK (
      btrim(open_idempotency_key) <> ''
      AND length(open_idempotency_key) <= 128
    ),
  open_request_sha256 char(64) NOT NULL
    CHECK (open_request_sha256 ~ '^[0-9a-f]{64}$'),
  closed_by text
    CHECK (
      closed_by IS NULL
      OR (btrim(closed_by) <> '' AND length(closed_by) <= 256)
    ),
  close_reason text
    CHECK (
      close_reason IS NULL
      OR (btrim(close_reason) <> '' AND length(close_reason) <= 1024)
    ),
  verification_reference text
    CHECK (
      verification_reference IS NULL
      OR (
        btrim(verification_reference) <> ''
        AND length(verification_reference) <= 256
      )
    ),
  runtime_verification_id uuid,
  closed_at timestamptz,
  close_idempotency_key text
    CHECK (
      close_idempotency_key IS NULL
      OR (
        btrim(close_idempotency_key) <> ''
        AND length(close_idempotency_key) <= 128
      )
    ),
  close_request_sha256 char(64)
    CHECK (
      close_request_sha256 IS NULL
      OR close_request_sha256 ~ '^[0-9a-f]{64}$'
    ),
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT map_maintenance_windows_state_check CHECK (
    (
      status = 'OPEN'
      AND closed_by IS NULL
      AND close_reason IS NULL
      AND verification_reference IS NULL
      AND runtime_verification_id IS NULL
      AND closed_at IS NULL
      AND close_idempotency_key IS NULL
      AND close_request_sha256 IS NULL
    )
    OR
    (
      status = 'CLOSED'
      AND closed_by IS NOT NULL
      AND close_reason IS NOT NULL
      AND verification_reference IS NOT NULL
      AND closed_at IS NOT NULL
      AND close_idempotency_key IS NOT NULL
      AND close_request_sha256 IS NOT NULL
      AND closed_at >= opened_at
    )
  ),
  CONSTRAINT map_maintenance_windows_timestamp_check CHECK (
    created_at <= updated_at
    AND opened_at >= created_at
    AND (closed_at IS NULL OR updated_at >= closed_at)
  )
);

CREATE UNIQUE INDEX map_maintenance_windows_one_open_per_site_uidx
  ON map_maintenance_windows(site_id)
  WHERE status = 'OPEN';

CREATE UNIQUE INDEX map_maintenance_windows_open_idempotency_uidx
  ON map_maintenance_windows(site_id, open_idempotency_key);

CREATE UNIQUE INDEX map_maintenance_windows_close_idempotency_uidx
  ON map_maintenance_windows(site_id, close_idempotency_key)
  WHERE close_idempotency_key IS NOT NULL;

CREATE INDEX map_maintenance_windows_site_history_idx
  ON map_maintenance_windows(site_id, opened_at DESC, id DESC);

CREATE UNIQUE INDEX map_maintenance_windows_site_identity_idx
  ON map_maintenance_windows(site_id, id);

CREATE UNIQUE INDEX map_activation_events_site_identity_idx
  ON map_activation_events(site_id, id);

CREATE TABLE map_activation_commands (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  site_id uuid NOT NULL REFERENCES sites(id) ON DELETE CASCADE,
  maintenance_window_id uuid NOT NULL,
  operation text NOT NULL CHECK (operation IN ('ACTIVATE', 'ROLLBACK')),
  target_map_version_id uuid NOT NULL,
  target_source_sha256 char(64) NOT NULL
    CHECK (target_source_sha256 ~ '^[0-9a-f]{64}$'),
  target_manifest_sha256 char(64) NOT NULL
    CHECK (target_manifest_sha256 ~ '^[0-9a-f]{64}$'),
  expected_active_map_version_id uuid,
  expected_active_source_sha256 char(64),
  expected_active_manifest_sha256 char(64),
  expected_activation_generation bigint,
  expected_published_map_version_id uuid,
  expected_published_source_sha256 char(64),
  expected_published_manifest_sha256 char(64),
  previous_map_version_id uuid,
  activation_event_id uuid NOT NULL,
  activation_generation bigint NOT NULL CHECK (activation_generation > 0),
  executed_by text NOT NULL
    CHECK (btrim(executed_by) <> '' AND length(executed_by) <= 256),
  reason text NOT NULL
    CHECK (btrim(reason) <> '' AND length(reason) <= 1024),
  approval_reference text NOT NULL
    CHECK (
      btrim(approval_reference) <> ''
      AND length(approval_reference) <= 256
    ),
  idempotency_key text NOT NULL
    CHECK (
      btrim(idempotency_key) <> ''
      AND length(idempotency_key) <= 128
    ),
  request_sha256 char(64) NOT NULL
    CHECK (request_sha256 ~ '^[0-9a-f]{64}$'),
  runtime_changed boolean NOT NULL CHECK (runtime_changed),
  executed_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT map_activation_commands_window_site_fk
    FOREIGN KEY (site_id, maintenance_window_id)
    REFERENCES map_maintenance_windows(site_id, id),
  CONSTRAINT map_activation_commands_target_site_fk
    FOREIGN KEY (site_id, target_map_version_id)
    REFERENCES map_versions(site_id, id),
  CONSTRAINT map_activation_commands_expected_active_site_fk
    FOREIGN KEY (site_id, expected_active_map_version_id)
    REFERENCES map_versions(site_id, id),
  CONSTRAINT map_activation_commands_expected_published_site_fk
    FOREIGN KEY (site_id, expected_published_map_version_id)
    REFERENCES map_versions(site_id, id),
  CONSTRAINT map_activation_commands_previous_site_fk
    FOREIGN KEY (site_id, previous_map_version_id)
    REFERENCES map_versions(site_id, id),
  CONSTRAINT map_activation_commands_event_site_fk
    FOREIGN KEY (site_id, activation_event_id)
    REFERENCES map_activation_events(site_id, id),
  CONSTRAINT map_activation_commands_expected_active_pair_check CHECK (
    (
      expected_active_map_version_id IS NULL
      AND expected_active_source_sha256 IS NULL
      AND expected_active_manifest_sha256 IS NULL
      AND expected_activation_generation IS NULL
    )
    OR
    (
      expected_active_map_version_id IS NOT NULL
      AND expected_active_source_sha256 IS NOT NULL
      AND expected_active_source_sha256 ~ '^[0-9a-f]{64}$'
      AND expected_active_manifest_sha256 IS NOT NULL
      AND expected_active_manifest_sha256 ~ '^[0-9a-f]{64}$'
      AND expected_activation_generation IS NOT NULL
      AND expected_activation_generation > 0
    )
  ),
  CONSTRAINT map_activation_commands_expected_published_pair_check CHECK (
    (
      expected_published_map_version_id IS NULL
      AND expected_published_source_sha256 IS NULL
      AND expected_published_manifest_sha256 IS NULL
    )
    OR
    (
      expected_published_map_version_id IS NOT NULL
      AND expected_published_source_sha256 IS NOT NULL
      AND expected_published_source_sha256 ~ '^[0-9a-f]{64}$'
      AND expected_published_manifest_sha256 IS NOT NULL
      AND expected_published_manifest_sha256 ~ '^[0-9a-f]{64}$'
    )
  )
);

CREATE UNIQUE INDEX map_activation_commands_site_key_uidx
  ON map_activation_commands(site_id, idempotency_key);

CREATE UNIQUE INDEX map_activation_commands_event_uidx
  ON map_activation_commands(activation_event_id);

CREATE UNIQUE INDEX map_activation_commands_site_window_identity_uidx
  ON map_activation_commands(site_id, maintenance_window_id, id);

CREATE UNIQUE INDEX map_activation_commands_runtime_target_uidx
  ON map_activation_commands(
    site_id,
    maintenance_window_id,
    id,
    target_map_version_id,
    target_source_sha256,
    target_manifest_sha256,
    activation_generation
  );

CREATE UNIQUE INDEX map_versions_runtime_identity_uidx
  ON map_versions(
    site_id,
    id,
    version,
    source_sha256,
    compiler_version,
    manifest_sha256
  );

CREATE INDEX map_activation_commands_site_history_idx
  ON map_activation_commands(site_id, executed_at DESC, id DESC);

CREATE TABLE map_runtime_verifications (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  site_id uuid NOT NULL REFERENCES sites(id) ON DELETE CASCADE,
  maintenance_window_id uuid NOT NULL,
  activation_command_id uuid NOT NULL,
  expected_map_version_id uuid NOT NULL,
  expected_source_sha256 char(64) NOT NULL
    CHECK (expected_source_sha256 ~ '^[0-9a-f]{64}$'),
  expected_manifest_sha256 char(64) NOT NULL
    CHECK (expected_manifest_sha256 ~ '^[0-9a-f]{64}$'),
  expected_activation_generation bigint NOT NULL
    CHECK (expected_activation_generation > 0),
  observed_map_version_id uuid NOT NULL,
  observed_map_version text NOT NULL
    CHECK (btrim(observed_map_version) <> '' AND length(observed_map_version) <= 256),
  observed_source_sha256 char(64) NOT NULL
    CHECK (observed_source_sha256 ~ '^[0-9a-f]{64}$'),
  observed_compiler_version text NOT NULL
    CHECK (
      btrim(observed_compiler_version) <> ''
      AND length(observed_compiler_version) <= 256
    ),
  observed_manifest_sha256 char(64) NOT NULL
    CHECK (observed_manifest_sha256 ~ '^[0-9a-f]{64}$'),
  observed_activation_generation bigint NOT NULL
    CHECK (observed_activation_generation > 0),
  map_service_instance_id text NOT NULL
    CHECK (
      btrim(map_service_instance_id) <> ''
      AND length(map_service_instance_id) <= 256
    ),
  verified_by text NOT NULL
    CHECK (btrim(verified_by) <> '' AND length(verified_by) <= 256),
  reason text NOT NULL
    CHECK (btrim(reason) <> '' AND length(reason) <= 1024),
  adapter_evidence_reference text NOT NULL
    CHECK (
      btrim(adapter_evidence_reference) <> ''
      AND length(adapter_evidence_reference) <= 256
    ),
  idempotency_key text NOT NULL
    CHECK (
      btrim(idempotency_key) <> ''
      AND length(idempotency_key) <= 128
    ),
  request_sha256 char(64) NOT NULL
    CHECK (request_sha256 ~ '^[0-9a-f]{64}$'),
  verified_at timestamptz NOT NULL DEFAULT now(),
  freshness_max_age_seconds integer NOT NULL DEFAULT 300,
  fresh_until timestamptz NOT NULL DEFAULT (now() + interval '300 seconds'),
  CONSTRAINT map_runtime_verifications_command_target_fk
    FOREIGN KEY (
      site_id,
      maintenance_window_id,
      activation_command_id,
      expected_map_version_id,
      expected_source_sha256,
      expected_manifest_sha256,
      expected_activation_generation
    )
    REFERENCES map_activation_commands(
      site_id,
      maintenance_window_id,
      id,
      target_map_version_id,
      target_source_sha256,
      target_manifest_sha256,
      activation_generation
    ),
  CONSTRAINT map_runtime_verifications_expected_map_site_fk
    FOREIGN KEY (site_id, expected_map_version_id)
    REFERENCES map_versions(site_id, id),
  CONSTRAINT map_runtime_verifications_observed_map_site_fk
    FOREIGN KEY (site_id, observed_map_version_id)
    REFERENCES map_versions(site_id, id),
  CONSTRAINT map_runtime_verifications_observed_map_identity_fk
    FOREIGN KEY (
      site_id,
      observed_map_version_id,
      observed_map_version,
      observed_source_sha256,
      observed_compiler_version,
      observed_manifest_sha256
    )
    REFERENCES map_versions(
      site_id,
      id,
      version,
      source_sha256,
      compiler_version,
      manifest_sha256
    ),
  CONSTRAINT map_runtime_verifications_exact_identity_check CHECK (
    expected_map_version_id = observed_map_version_id
    AND expected_source_sha256 = observed_source_sha256
    AND expected_manifest_sha256 = observed_manifest_sha256
    AND expected_activation_generation = observed_activation_generation
  ),
  CONSTRAINT map_runtime_verifications_freshness_deadline_check CHECK (
    fresh_until = verified_at
      + make_interval(secs => freshness_max_age_seconds)
  ),
  CONSTRAINT map_runtime_verifications_freshness_max_age_check CHECK (
    freshness_max_age_seconds >= 30
    AND freshness_max_age_seconds <= 3600
  )
);

CREATE UNIQUE INDEX map_runtime_verifications_site_key_uidx
  ON map_runtime_verifications(site_id, idempotency_key);

CREATE UNIQUE INDEX map_runtime_verifications_site_window_identity_uidx
  ON map_runtime_verifications(site_id, maintenance_window_id, id);

CREATE INDEX map_runtime_verifications_site_current_idx
  ON map_runtime_verifications(
    site_id, expected_activation_generation DESC, verified_at DESC, id DESC
  );

CREATE INDEX map_runtime_verifications_site_history_idx
  ON map_runtime_verifications(site_id, verified_at DESC, id DESC);

ALTER TABLE map_maintenance_windows
  ADD CONSTRAINT map_maintenance_windows_runtime_verification_fk
  FOREIGN KEY (site_id, id, runtime_verification_id)
  REFERENCES map_runtime_verifications(site_id, maintenance_window_id, id);

CREATE TABLE waypoints (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  map_version_id uuid NOT NULL REFERENCES map_versions(id) ON DELETE CASCADE,
  floor_id uuid NOT NULL REFERENCES floors(id),
  code text NOT NULL,
  x numeric(12, 4) NOT NULL,
  y numeric(12, 4) NOT NULL,
  yaw numeric(12, 6) NOT NULL DEFAULT 0,
  type waypoint_type NOT NULL DEFAULT 'NORMAL',
  vda_node_id text NOT NULL,
  rmf_waypoint_name text NOT NULL,
  properties jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (map_version_id, code),
  UNIQUE (map_version_id, vda_node_id),
  UNIQUE (map_version_id, rmf_waypoint_name)
);

CREATE TABLE lanes (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  map_version_id uuid NOT NULL REFERENCES map_versions(id) ON DELETE CASCADE,
  from_waypoint_id uuid NOT NULL REFERENCES waypoints(id),
  to_waypoint_id uuid NOT NULL REFERENCES waypoints(id),
  direction lane_direction NOT NULL DEFAULT 'ONE_WAY',
  length numeric(12, 4) NOT NULL,
  speed_limit numeric(8, 4),
  type lane_type NOT NULL DEFAULT 'NORMAL',
  vda_edge_id text NOT NULL,
  rmf_lane_name text,
  properties jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (map_version_id, vda_edge_id)
);

CREATE INDEX lanes_from_waypoint_idx ON lanes(from_waypoint_id);
CREATE INDEX lanes_to_waypoint_idx ON lanes(to_waypoint_id);

CREATE TABLE locations (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  map_version_id uuid NOT NULL REFERENCES map_versions(id) ON DELETE CASCADE,
  code text NOT NULL,
  name text NOT NULL,
  type location_type NOT NULL,
  waypoint_id uuid NOT NULL REFERENCES waypoints(id),
  enabled boolean NOT NULL DEFAULT true,
  properties jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (map_version_id, code)
);

CREATE TABLE mqtt_brokers (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  code text NOT NULL UNIQUE,
  name text NOT NULL,
  host text NOT NULL,
  port integer NOT NULL DEFAULT 1883,
  use_tls boolean NOT NULL DEFAULT false,
  username text,
  secret_ref text,
  topic_prefix text NOT NULL DEFAULT 'vda5050/v3',
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE fleets (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  public_id text NOT NULL UNIQUE,
  name text NOT NULL,
  vendor text NOT NULL,
  protocol fleet_protocol NOT NULL DEFAULT 'VDA5050_3_0',
  mqtt_broker_id uuid REFERENCES mqtt_brokers(id),
  rmf_fleet_name text NOT NULL,
  enabled boolean NOT NULL DEFAULT true,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (rmf_fleet_name)
);

CREATE TABLE vehicles (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  public_id text NOT NULL UNIQUE,
  fleet_id uuid NOT NULL REFERENCES fleets(id),
  code text NOT NULL UNIQUE,
  manufacturer text NOT NULL,
  serial_number text NOT NULL,
  model text NOT NULL,
  status vehicle_status NOT NULL DEFAULT 'OFFLINE',
  connection_status connection_status NOT NULL DEFAULT 'OFFLINE',
  battery_level numeric(5, 2),
  floor_id uuid REFERENCES floors(id),
  waypoint_id uuid REFERENCES waypoints(id),
  x numeric(12, 4),
  y numeric(12, 4),
  yaw numeric(12, 6),
  loaded boolean NOT NULL DEFAULT false,
  current_order_id uuid,
  map_version_id uuid REFERENCES map_versions(id),
  rmf_robot_name text NOT NULL,
  last_seen_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (manufacturer, serial_number),
  UNIQUE (fleet_id, rmf_robot_name)
);

CREATE TABLE vehicle_capabilities (
  vehicle_id uuid PRIMARY KEY REFERENCES vehicles(id) ON DELETE CASCADE,
  carrier_types text[] NOT NULL DEFAULT '{}',
  material_types text[] NOT NULL DEFAULT '{}',
  max_load_kg numeric(10, 3),
  lift_compatible boolean NOT NULL DEFAULT true,
  charger_types text[] NOT NULL DEFAULT '{}',
  properties jsonb NOT NULL DEFAULT '{}'::jsonb
);

CREATE TABLE transport_orders (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  public_id text NOT NULL UNIQUE,
  external_order_id text NOT NULL,
  source_system source_system NOT NULL,
  pickup_location_id uuid NOT NULL REFERENCES locations(id),
  dropoff_location_id uuid NOT NULL REFERENCES locations(id),
  map_version_id uuid REFERENCES map_versions(id),
  map_activation_generation bigint,
  material_type text,
  carrier_type text,
  priority integer NOT NULL DEFAULT 50 CHECK (priority >= 0 AND priority <= 100),
  status transport_order_status NOT NULL DEFAULT 'CREATED',
  assigned_vehicle_id uuid REFERENCES vehicles(id),
  callback_url text,
  expected_start_time timestamptz,
  deadline timestamptz,
  custom_fields jsonb NOT NULL DEFAULT '{}'::jsonb,
  accepted_at timestamptz,
  assigned_at timestamptz,
  completed_at timestamptz,
  failed_reason text,
  current_step text,
  current_node_id text,
  current_node_sequence_id integer NOT NULL DEFAULT -1
    CHECK (current_node_sequence_id >= -1),
  completed_steps integer NOT NULL DEFAULT 0,
  total_steps integer NOT NULL DEFAULT 0,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (source_system, external_order_id),
  CONSTRAINT transport_orders_runtime_map_pair_check CHECK (
    (map_version_id IS NULL AND map_activation_generation IS NULL)
    OR (map_version_id IS NOT NULL
      AND map_activation_generation IS NOT NULL
      AND map_activation_generation > 0)
  )
);

ALTER TABLE vehicles
  ADD CONSTRAINT vehicles_current_order_fk
  FOREIGN KEY (current_order_id) REFERENCES transport_orders(id);

CREATE INDEX transport_orders_status_priority_idx
  ON transport_orders(status, priority DESC, created_at);
CREATE INDEX transport_orders_vehicle_idx ON transport_orders(assigned_vehicle_id);

CREATE TABLE task_steps (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  public_id text NOT NULL UNIQUE,
  order_id uuid NOT NULL REFERENCES transport_orders(id) ON DELETE CASCADE,
  sequence integer NOT NULL,
  type task_step_type NOT NULL,
  target_location_id uuid REFERENCES locations(id),
  action_name text,
  status task_step_status NOT NULL DEFAULT 'PENDING',
  timeout_seconds integer,
  retry_policy jsonb NOT NULL DEFAULT '{}'::jsonb,
  action_payload jsonb NOT NULL DEFAULT '{}'::jsonb,
  started_at timestamptz,
  completed_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (order_id, sequence)
);

CREATE TABLE order_events (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  order_id uuid NOT NULL REFERENCES transport_orders(id) ON DELETE CASCADE,
  type text NOT NULL,
  payload jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now()
);

CREATE INDEX order_events_order_created_idx ON order_events(order_id, created_at);

CREATE TABLE route_segments (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  public_id text NOT NULL UNIQUE,
  order_id uuid NOT NULL REFERENCES transport_orders(id) ON DELETE CASCADE,
  vehicle_id uuid NOT NULL REFERENCES vehicles(id),
  sequence integer NOT NULL,
  status route_segment_status NOT NULL DEFAULT 'PLANNED',
  rmf_task_id text,
  rmf_plan_id text,
  vda_order_id text NOT NULL,
  vda_order_update_id integer NOT NULL,
  map_version_id uuid REFERENCES map_versions(id),
  map_manifest_sha256 char(64),
  map_activation_generation bigint,
  rmf_route_complete boolean NOT NULL DEFAULT true,
  publish_topic text,
  vda_order_payload jsonb NOT NULL DEFAULT '{}'::jsonb,
  released_at timestamptz,
  completed_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (order_id, sequence),
  UNIQUE (vehicle_id, vda_order_id, vda_order_update_id),
  CONSTRAINT route_segments_runtime_map_tuple_check CHECK (
    (map_version_id IS NULL AND map_manifest_sha256 IS NULL
      AND map_activation_generation IS NULL)
    OR (map_version_id IS NOT NULL
      AND map_manifest_sha256 IS NOT NULL
      AND map_manifest_sha256 ~ '^[0-9a-f]{64}$'
      AND map_activation_generation IS NOT NULL
      AND map_activation_generation > 0)
  )
);

CREATE TABLE route_nodes (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  segment_id uuid NOT NULL REFERENCES route_segments(id) ON DELETE CASCADE,
  sequence integer NOT NULL,
  waypoint_id uuid NOT NULL REFERENCES waypoints(id),
  vda_node_id text NOT NULL,
  released boolean NOT NULL DEFAULT false,
  action_payload jsonb NOT NULL DEFAULT '{}'::jsonb,
  reached_at timestamptz,
  UNIQUE (segment_id, sequence)
);

CREATE TABLE route_edges (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  segment_id uuid NOT NULL REFERENCES route_segments(id) ON DELETE CASCADE,
  sequence integer NOT NULL,
  lane_id uuid NOT NULL REFERENCES lanes(id),
  vda_edge_id text NOT NULL,
  released boolean NOT NULL DEFAULT false,
  max_speed numeric(8, 4),
  completed_at timestamptz,
  UNIQUE (segment_id, sequence)
);

CREATE TABLE control_commands (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  public_id text NOT NULL UNIQUE,
  order_id uuid NOT NULL REFERENCES transport_orders(id) ON DELETE CASCADE,
  vehicle_id uuid REFERENCES vehicles(id),
  request_scope text NOT NULL DEFAULT 'ORDER'
    CHECK (request_scope IN ('ORDER', 'VEHICLE')),
  command_type text NOT NULL
    CHECK (command_type IN ('CANCEL_ORDER', 'START_PAUSE', 'STOP_PAUSE')),
  command_sequence bigint NOT NULL CHECK (command_sequence > 0),
  action_id text NOT NULL UNIQUE,
  header_id integer NOT NULL CHECK (header_id > 0),
  vda_order_id text NOT NULL,
  vda_order_update_id integer NOT NULL CHECK (vda_order_update_id >= 0),
  idempotency_key text NOT NULL
    CHECK (btrim(idempotency_key) <> '' AND length(idempotency_key) <= 128),
  request_sha256 char(64) NOT NULL
    CHECK (request_sha256 ~ '^[0-9a-f]{64}$'),
  reason text
    CHECK (
      (command_type = 'CANCEL_ORDER' AND
       (reason IS NULL OR
        (btrim(reason) <> '' AND length(reason) <= 1024)))
      OR
      (command_type IN ('START_PAUSE', 'STOP_PAUSE') AND
       reason IS NOT NULL AND btrim(reason) <> '' AND
       length(reason) <= 1024)
    ),
  restore_order_status transport_order_status,
  restore_current_step text
    CHECK (restore_current_step IS NULL OR
           (btrim(restore_current_step) <> '' AND
            length(restore_current_step) <= 256)),
  restore_vehicle_status vehicle_status,
  status text NOT NULL DEFAULT 'REQUESTED'
    CHECK (status IN ('REQUESTED', 'FINISHED', 'FAILED', 'SUPERSEDED')),
  failure_reason text,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT control_commands_restore_tuple_check CHECK (
    (
      command_type = 'CANCEL_ORDER'
      AND restore_order_status IS NULL
      AND restore_current_step IS NULL
      AND restore_vehicle_status IS NULL
    )
    OR
    (
      command_type IN ('START_PAUSE', 'STOP_PAUSE')
      AND vehicle_id IS NOT NULL
      AND restore_order_status IS NOT NULL
      AND restore_current_step IS NOT NULL
      AND restore_vehicle_status IS NOT NULL
      AND (
        (restore_order_status = 'ASSIGNED' AND
         restore_vehicle_status = 'EXECUTING')
        OR
        (restore_order_status = 'GOING_TO_PICKUP' AND
         restore_vehicle_status = 'GOING_TO_PICKUP')
        OR
        (restore_order_status = 'PICKING' AND
         restore_vehicle_status = 'PICKING')
        OR
        (restore_order_status = 'GOING_TO_DROPOFF' AND
         restore_vehicle_status = 'GOING_TO_DROPOFF')
        OR
        (restore_order_status = 'DROPPING' AND
         restore_vehicle_status = 'DROPPING')
      )
    )
  ),
  CONSTRAINT control_commands_failure_reason_check CHECK (
    (
      status IN ('FAILED', 'SUPERSEDED')
      AND failure_reason IS NOT NULL
      AND btrim(failure_reason) <> ''
    )
    OR
    (status IN ('REQUESTED', 'FINISHED') AND failure_reason IS NULL)
  ),
  CONSTRAINT control_commands_request_scope_target_check CHECK (
    request_scope = 'ORDER'
    OR (
      request_scope = 'VEHICLE'
      AND vehicle_id IS NOT NULL
      AND command_type IN ('START_PAUSE', 'STOP_PAUSE')
    )
  ),
  CONSTRAINT control_commands_order_sequence_key
    UNIQUE (order_id, command_sequence),
  CONSTRAINT control_commands_order_idempotency_key
    UNIQUE (order_id, idempotency_key),
  CONSTRAINT control_commands_outbox_identity_key
    UNIQUE (id, order_id, vehicle_id, vda_order_id, vda_order_update_id)
);

CREATE UNIQUE INDEX control_commands_vehicle_header_uidx
  ON control_commands(vehicle_id, header_id)
  WHERE vehicle_id IS NOT NULL;

CREATE UNIQUE INDEX control_commands_cancel_order_uidx
  ON control_commands(order_id)
  WHERE command_type = 'CANCEL_ORDER';

CREATE UNIQUE INDEX control_commands_vehicle_idempotency_uidx
  ON control_commands(vehicle_id, idempotency_key)
  WHERE request_scope = 'VEHICLE';

CREATE TABLE vda5050_outbox (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  enqueue_sequence bigint GENERATED ALWAYS AS IDENTITY,
  deduplication_key text NOT NULL UNIQUE,
  order_id uuid NOT NULL REFERENCES transport_orders(id) ON DELETE CASCADE,
  vehicle_id uuid NOT NULL REFERENCES vehicles(id),
  route_segment_id uuid REFERENCES route_segments(id) ON DELETE SET NULL,
  control_command_id uuid REFERENCES control_commands(id) ON DELETE CASCADE,
  message_type text NOT NULL DEFAULT 'ORDER'
    CHECK (message_type IN ('ORDER', 'INSTANT_ACTION')),
  vda_order_id text NOT NULL,
  vda_order_update_id integer NOT NULL,
  topic text NOT NULL,
  payload jsonb NOT NULL,
  qos smallint NOT NULL DEFAULT 1 CHECK (qos IN (1, 2)),
  retain boolean NOT NULL DEFAULT false,
  status text NOT NULL DEFAULT 'PENDING'
    CHECK (status IN
      ('PENDING', 'IN_FLIGHT', 'PUBLISHED', 'FAILED', 'SUPERSEDED')),
  attempt_count integer NOT NULL DEFAULT 0 CHECK (attempt_count >= 0),
  available_at timestamptz NOT NULL DEFAULT now(),
  claim_token uuid,
  claimed_by text,
  claimed_at timestamptz,
  lease_expires_at timestamptz,
  published_at timestamptz,
  last_error text,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT vda5050_outbox_control_command_check
    CHECK (
      (message_type = 'ORDER' AND control_command_id IS NULL)
      OR
      (message_type = 'INSTANT_ACTION' AND control_command_id IS NOT NULL
       AND route_segment_id IS NULL)
    ),
  CONSTRAINT vda5050_outbox_control_identity_fk
    FOREIGN KEY (
      control_command_id,
      order_id,
      vehicle_id,
      vda_order_id,
      vda_order_update_id
    )
    REFERENCES control_commands(
      id,
      order_id,
      vehicle_id,
      vda_order_id,
      vda_order_update_id
    )
    ON DELETE CASCADE
);

CREATE UNIQUE INDEX vda5050_outbox_order_identity_uidx
  ON vda5050_outbox(vehicle_id, vda_order_id, vda_order_update_id)
  WHERE message_type = 'ORDER';
CREATE UNIQUE INDEX vda5050_outbox_control_command_uidx
  ON vda5050_outbox(control_command_id)
  WHERE message_type = 'INSTANT_ACTION';

CREATE INDEX vda5050_outbox_ready_idx
  ON vda5050_outbox(status, available_at, enqueue_sequence)
  WHERE status IN ('PENDING', 'IN_FLIGHT');
CREATE INDEX vda5050_outbox_vehicle_active_sequence_idx
  ON vda5050_outbox(vehicle_id, enqueue_sequence)
  WHERE status NOT IN ('PUBLISHED', 'SUPERSEDED');

CREATE TABLE vda_vehicle_states (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  vehicle_id uuid NOT NULL REFERENCES vehicles(id) ON DELETE CASCADE,
  order_id text,
  order_update_id integer,
  last_node_id text,
  state_payload jsonb NOT NULL,
  received_at timestamptz NOT NULL DEFAULT now()
);

CREATE INDEX vda_vehicle_states_vehicle_received_idx
  ON vda_vehicle_states(vehicle_id, received_at DESC);

CREATE TABLE devices (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  site_id uuid NOT NULL REFERENCES sites(id),
  code text NOT NULL,
  name text NOT NULL,
  type device_type NOT NULL,
  status device_status NOT NULL DEFAULT 'OFFLINE',
  adapter_type text,
  config jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (site_id, code)
);

CREATE TABLE device_actions (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  device_id uuid NOT NULL REFERENCES devices(id),
  order_id uuid REFERENCES transport_orders(id),
  vehicle_id uuid REFERENCES vehicles(id),
  action text NOT NULL,
  status text NOT NULL DEFAULT 'PENDING',
  params jsonb NOT NULL DEFAULT '{}'::jsonb,
  timeout_seconds integer,
  requested_at timestamptz NOT NULL DEFAULT now(),
  completed_at timestamptz
);

CREATE TABLE resource_reservations (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  resource_type reservation_resource_type NOT NULL,
  resource_id text NOT NULL,
  order_id uuid REFERENCES transport_orders(id),
  vehicle_id uuid REFERENCES vehicles(id),
  status reservation_status NOT NULL DEFAULT 'REQUESTED',
  start_time timestamptz,
  end_time timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now()
);

CREATE INDEX resource_reservations_resource_idx
  ON resource_reservations(resource_type, resource_id, status);

CREATE TABLE incidents (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  severity incident_severity NOT NULL,
  source_type incident_source_type NOT NULL,
  source_id text NOT NULL,
  status incident_status NOT NULL DEFAULT 'OPEN',
  message text NOT NULL,
  payload jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now(),
  resolved_at timestamptz
);

CREATE INDEX incidents_status_severity_idx
  ON incidents(status, severity, created_at);

CREATE TABLE recovery_attempts (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  incident_id uuid NOT NULL REFERENCES incidents(id) ON DELETE CASCADE,
  strategy recovery_strategy NOT NULL,
  status recovery_status NOT NULL DEFAULT 'RUNNING',
  result jsonb NOT NULL DEFAULT '{}'::jsonb,
  started_at timestamptz NOT NULL DEFAULT now(),
  completed_at timestamptz
);

CREATE TABLE simulations (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  map_version_id uuid NOT NULL REFERENCES map_versions(id),
  scenario_name text NOT NULL,
  engine text NOT NULL DEFAULT 'GAZEBO',
  vehicle_count integer NOT NULL CHECK (vehicle_count > 0),
  orders_per_hour integer,
  duration_minutes integer,
  status simulation_status NOT NULL DEFAULT 'CREATED',
  config jsonb NOT NULL DEFAULT '{}'::jsonb,
  metrics jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now(),
  started_at timestamptz,
  completed_at timestamptz
);

CREATE OR REPLACE FUNCTION enforce_transport_order_maintenance_gate()
RETURNS trigger
LANGUAGE plpgsql
AS $function$
DECLARE
  guarded_site_id uuid;
BEGIN
  FOR guarded_site_id IN
    SELECT related.site_id
    FROM (
      SELECT map.site_id
      FROM map_versions map
      WHERE map.id = NEW.map_version_id

      UNION

      SELECT map.site_id
      FROM locations location
      JOIN map_versions map ON map.id = location.map_version_id
      WHERE location.id IN (
        NEW.pickup_location_id,
        NEW.dropoff_location_id
      )
    ) related
    ORDER BY related.site_id
  LOOP
    PERFORM 1
    FROM sites site
    WHERE site.id = guarded_site_id
    FOR KEY SHARE;

    IF EXISTS (
      SELECT 1
      FROM map_maintenance_windows maintenance
      WHERE maintenance.site_id = guarded_site_id
        AND maintenance.status = 'OPEN'
    ) THEN
      RAISE EXCEPTION
        'SITE_ORDER_INTAKE_PAUSED: Site % has an open map maintenance window',
        guarded_site_id
        USING ERRCODE = 'check_violation';
    END IF;
  END LOOP;

  RETURN NEW;
END
$function$;

DROP TRIGGER IF EXISTS transport_orders_maintenance_gate_trigger
  ON transport_orders;
CREATE TRIGGER transport_orders_maintenance_gate_trigger
AFTER INSERT ON transport_orders
FOR EACH ROW
EXECUTE FUNCTION enforce_transport_order_maintenance_gate();

CREATE OR REPLACE FUNCTION enforce_simulation_maintenance_gate()
RETURNS trigger
LANGUAGE plpgsql
AS $function$
DECLARE
  guarded_site_id uuid;
BEGIN
  IF NEW.status NOT IN ('STARTING', 'RUNNING')
     OR (
       TG_OP = 'UPDATE'
       AND OLD.status IN ('STARTING', 'RUNNING')
     ) THEN
    RETURN NEW;
  END IF;

  SELECT map.site_id
  INTO guarded_site_id
  FROM map_versions map
  WHERE map.id = NEW.map_version_id;

  IF guarded_site_id IS NULL THEN
    RETURN NEW;
  END IF;

  PERFORM 1
  FROM sites site
  WHERE site.id = guarded_site_id
  FOR KEY SHARE;

  IF EXISTS (
    SELECT 1
    FROM map_maintenance_windows maintenance
    WHERE maintenance.site_id = guarded_site_id
      AND maintenance.status = 'OPEN'
  ) THEN
    RAISE EXCEPTION
      'SITE_SIMULATION_ADMISSION_PAUSED: Site % has an open map maintenance window',
      guarded_site_id
      USING ERRCODE = 'check_violation';
  END IF;

  RETURN NEW;
END
$function$;

DROP TRIGGER IF EXISTS simulations_maintenance_gate_trigger ON simulations;
CREATE TRIGGER simulations_maintenance_gate_trigger
AFTER INSERT OR UPDATE OF status ON simulations
FOR EACH ROW
EXECUTE FUNCTION enforce_simulation_maintenance_gate();

CREATE TABLE simulation_faults (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  simulation_id uuid NOT NULL REFERENCES simulations(id) ON DELETE CASCADE,
  type text NOT NULL,
  status text NOT NULL DEFAULT 'SCHEDULED',
  target_id text,
  params jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now(),
  completed_at timestamptz
);

CREATE TABLE idempotency_keys (
  key text PRIMARY KEY,
  request_hash text NOT NULL,
  response_payload jsonb,
  status text NOT NULL DEFAULT 'PROCESSING',
  created_at timestamptz NOT NULL DEFAULT now(),
  expires_at timestamptz NOT NULL
);

CREATE INDEX idempotency_keys_expires_idx ON idempotency_keys(expires_at);
