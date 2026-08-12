-- Adds durable, exact-fenced runtime verification receipts. A receipt records
-- a successful Map Service probe plus the external adapter evidence reference;
-- it is not an online instance ACK or rollout quorum.

BEGIN;

CREATE UNIQUE INDEX IF NOT EXISTS
  map_activation_commands_site_window_identity_uidx
  ON map_activation_commands(site_id, maintenance_window_id, id);

CREATE UNIQUE INDEX IF NOT EXISTS
  map_activation_commands_runtime_target_uidx
  ON map_activation_commands(
    site_id,
    maintenance_window_id,
    id,
    target_map_version_id,
    target_source_sha256,
    target_manifest_sha256,
    activation_generation
  );

CREATE UNIQUE INDEX IF NOT EXISTS map_versions_runtime_identity_uidx
  ON map_versions(
    site_id,
    id,
    version,
    source_sha256,
    compiler_version,
    manifest_sha256
  );

CREATE TABLE IF NOT EXISTS map_runtime_verifications (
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
    CHECK (
      btrim(observed_map_version) <> ''
      AND length(observed_map_version) <= 256
    ),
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
  )
);

CREATE UNIQUE INDEX IF NOT EXISTS map_runtime_verifications_site_key_uidx
  ON map_runtime_verifications(site_id, idempotency_key);

CREATE UNIQUE INDEX IF NOT EXISTS
  map_runtime_verifications_site_window_identity_uidx
  ON map_runtime_verifications(site_id, maintenance_window_id, id);

CREATE INDEX IF NOT EXISTS map_runtime_verifications_site_current_idx
  ON map_runtime_verifications(
    site_id, expected_activation_generation DESC, verified_at DESC, id DESC
  );

ALTER TABLE map_runtime_verifications
  DROP CONSTRAINT IF EXISTS map_runtime_verifications_window_command_fk;
ALTER TABLE map_runtime_verifications
  DROP CONSTRAINT IF EXISTS map_runtime_verifications_command_target_fk;
ALTER TABLE map_runtime_verifications
  ADD CONSTRAINT map_runtime_verifications_command_target_fk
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
  );

ALTER TABLE map_runtime_verifications
  DROP CONSTRAINT IF EXISTS map_runtime_verifications_observed_map_identity_fk;
ALTER TABLE map_runtime_verifications
  ADD CONSTRAINT map_runtime_verifications_observed_map_identity_fk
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
  );

ALTER TABLE map_maintenance_windows
  ADD COLUMN IF NOT EXISTS runtime_verification_id uuid;

ALTER TABLE map_maintenance_windows
  DROP CONSTRAINT IF EXISTS map_maintenance_windows_state_check;
ALTER TABLE map_maintenance_windows
  ADD CONSTRAINT map_maintenance_windows_state_check CHECK (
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
  );

ALTER TABLE map_maintenance_windows
  DROP CONSTRAINT IF EXISTS map_maintenance_windows_runtime_verification_fk;
ALTER TABLE map_maintenance_windows
  ADD CONSTRAINT map_maintenance_windows_runtime_verification_fk
  FOREIGN KEY (site_id, id, runtime_verification_id)
  REFERENCES map_runtime_verifications(site_id, maintenance_window_id, id);

COMMIT;
