-- Adds durable source and compiled-artifact metadata for versioned maps.
-- This migration is intentionally safe to run repeatedly.

BEGIN;

ALTER TABLE map_versions
  ADD COLUMN IF NOT EXISTS source_sha256 char(64),
  ADD COLUMN IF NOT EXISTS source_payload jsonb,
  ADD COLUMN IF NOT EXISTS compiler_version text,
  ADD COLUMN IF NOT EXISTS manifest_artifact_uri text,
  ADD COLUMN IF NOT EXISTS ui_artifact_uri text;

ALTER TABLE map_versions
  DROP CONSTRAINT IF EXISTS map_versions_source_sha256_check,
  DROP CONSTRAINT IF EXISTS map_versions_source_payload_check,
  DROP CONSTRAINT IF EXISTS map_versions_source_pair_check,
  DROP CONSTRAINT IF EXISTS map_versions_compiler_version_check,
  DROP CONSTRAINT IF EXISTS map_versions_manifest_artifact_uri_check,
  DROP CONSTRAINT IF EXISTS map_versions_ui_artifact_uri_check;

ALTER TABLE map_versions
  ADD CONSTRAINT map_versions_source_sha256_check
    CHECK (source_sha256 IS NULL OR source_sha256 ~ '^[0-9a-f]{64}$'),
  ADD CONSTRAINT map_versions_source_payload_check
    CHECK (source_payload IS NULL OR jsonb_typeof(source_payload) = 'object'),
  ADD CONSTRAINT map_versions_source_pair_check
    CHECK ((source_sha256 IS NULL) = (source_payload IS NULL)),
  ADD CONSTRAINT map_versions_compiler_version_check
    CHECK (compiler_version IS NULL OR btrim(compiler_version) <> ''),
  ADD CONSTRAINT map_versions_manifest_artifact_uri_check
    CHECK (manifest_artifact_uri IS NULL OR btrim(manifest_artifact_uri) <> ''),
  ADD CONSTRAINT map_versions_ui_artifact_uri_check
    CHECK (ui_artifact_uri IS NULL OR btrim(ui_artifact_uri) <> '');

COMMIT;
