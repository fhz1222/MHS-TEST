-- Adds the durable, window-scoped approval-referenced HTTP activation command
-- ledger. Approval remains external and is bound by an immutable reference.
-- A row is inserted in the same transaction as the activation event and desired
-- runtime mutation, so it is both the audit receipt and exact replay anchor.

BEGIN;

CREATE UNIQUE INDEX IF NOT EXISTS map_maintenance_windows_site_identity_idx
  ON map_maintenance_windows(site_id, id);

CREATE UNIQUE INDEX IF NOT EXISTS map_activation_events_site_identity_idx
  ON map_activation_events(site_id, id);

CREATE TABLE IF NOT EXISTS map_activation_commands (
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

CREATE UNIQUE INDEX IF NOT EXISTS map_activation_commands_site_key_uidx
  ON map_activation_commands(site_id, idempotency_key);

CREATE UNIQUE INDEX IF NOT EXISTS map_activation_commands_event_uidx
  ON map_activation_commands(activation_event_id);

CREATE INDEX IF NOT EXISTS map_activation_commands_site_history_idx
  ON map_activation_commands(site_id, executed_at DESC, id DESC);

COMMIT;
