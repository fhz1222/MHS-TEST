-- Adds the durable maintenance-window map runtime activation boundary.
-- This migration is intentionally safe to run repeatedly.

BEGIN;

ALTER TABLE map_versions
  ADD COLUMN IF NOT EXISTS manifest_sha256 char(64);

ALTER TABLE map_versions
  DROP CONSTRAINT IF EXISTS map_versions_manifest_sha256_check;
ALTER TABLE map_versions
  ADD CONSTRAINT map_versions_manifest_sha256_check
  CHECK (manifest_sha256 IS NULL OR manifest_sha256 ~ '^[0-9a-f]{64}$');

CREATE UNIQUE INDEX IF NOT EXISTS map_versions_site_identity_idx
  ON map_versions(site_id, id);

ALTER TABLE transport_orders
  ADD COLUMN IF NOT EXISTS map_version_id uuid REFERENCES map_versions(id),
  ADD COLUMN IF NOT EXISTS map_activation_generation bigint;

ALTER TABLE transport_orders
  DROP CONSTRAINT IF EXISTS transport_orders_runtime_map_pair_check;
ALTER TABLE transport_orders
  ADD CONSTRAINT transport_orders_runtime_map_pair_check CHECK (
    (map_version_id IS NULL AND map_activation_generation IS NULL)
    OR (map_version_id IS NOT NULL
      AND map_activation_generation IS NOT NULL
      AND map_activation_generation > 0)
  );

ALTER TABLE route_segments
  ADD COLUMN IF NOT EXISTS map_version_id uuid REFERENCES map_versions(id),
  ADD COLUMN IF NOT EXISTS map_manifest_sha256 char(64),
  ADD COLUMN IF NOT EXISTS map_activation_generation bigint;

ALTER TABLE route_segments
  DROP CONSTRAINT IF EXISTS route_segments_runtime_map_tuple_check;
ALTER TABLE route_segments
  ADD CONSTRAINT route_segments_runtime_map_tuple_check CHECK (
    (map_version_id IS NULL AND map_manifest_sha256 IS NULL
      AND map_activation_generation IS NULL)
    OR (map_version_id IS NOT NULL
      AND map_manifest_sha256 IS NOT NULL
      AND map_manifest_sha256 ~ '^[0-9a-f]{64}$'
      AND map_activation_generation IS NOT NULL
      AND map_activation_generation > 0)
  );

CREATE TABLE IF NOT EXISTS site_map_runtime (
  site_id uuid PRIMARY KEY REFERENCES sites(id) ON DELETE CASCADE,
  active_map_version_id uuid NOT NULL REFERENCES map_versions(id),
  previous_map_version_id uuid REFERENCES map_versions(id),
  generation bigint NOT NULL CHECK (generation > 0),
  manifest_sha256 char(64) NOT NULL
    CHECK (manifest_sha256 ~ '^[0-9a-f]{64}$'),
  activated_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  CHECK (previous_map_version_id IS NULL OR
         previous_map_version_id <> active_map_version_id)
);

CREATE TABLE IF NOT EXISTS map_activation_events (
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
  created_at timestamptz NOT NULL DEFAULT now()
);

ALTER TABLE site_map_runtime
  DROP CONSTRAINT IF EXISTS site_map_runtime_active_site_fk,
  DROP CONSTRAINT IF EXISTS site_map_runtime_previous_site_fk;
ALTER TABLE site_map_runtime
  ADD CONSTRAINT site_map_runtime_active_site_fk
    FOREIGN KEY (site_id, active_map_version_id)
    REFERENCES map_versions(site_id, id),
  ADD CONSTRAINT site_map_runtime_previous_site_fk
    FOREIGN KEY (site_id, previous_map_version_id)
    REFERENCES map_versions(site_id, id);

ALTER TABLE map_activation_events
  DROP CONSTRAINT IF EXISTS map_activation_events_target_site_fk,
  DROP CONSTRAINT IF EXISTS map_activation_events_previous_site_fk;
ALTER TABLE map_activation_events
  ADD CONSTRAINT map_activation_events_target_site_fk
    FOREIGN KEY (site_id, target_map_version_id)
    REFERENCES map_versions(site_id, id),
  ADD CONSTRAINT map_activation_events_previous_site_fk
    FOREIGN KEY (site_id, previous_map_version_id)
    REFERENCES map_versions(site_id, id);

CREATE INDEX IF NOT EXISTS map_activation_events_site_generation_idx
  ON map_activation_events(site_id, generation DESC, created_at DESC);

COMMIT;
