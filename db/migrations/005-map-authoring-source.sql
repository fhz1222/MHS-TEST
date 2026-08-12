-- Preserves the exact compiler-canonical source bytes for Map Studio reads.
-- Legacy rows remain nullable until an exact, SHA-matched import replay safely
-- backfills the canonical text. This migration is safe to run repeatedly.

BEGIN;

CREATE EXTENSION IF NOT EXISTS pgcrypto;

ALTER TABLE map_versions
  ADD COLUMN IF NOT EXISTS source_canonical text;

ALTER TABLE map_versions
  DROP CONSTRAINT IF EXISTS map_versions_source_canonical_size_check,
  DROP CONSTRAINT IF EXISTS map_versions_source_canonical_payload_check,
  DROP CONSTRAINT IF EXISTS map_versions_source_canonical_sha256_check;

ALTER TABLE map_versions
  ADD CONSTRAINT map_versions_source_canonical_size_check
    CHECK (source_canonical IS NULL OR
           octet_length(source_canonical) <= 4194304),
  ADD CONSTRAINT map_versions_source_canonical_payload_check
    CHECK (source_canonical IS NULL OR
           (source_payload IS NOT NULL AND
            source_payload = source_canonical::jsonb)),
  ADD CONSTRAINT map_versions_source_canonical_sha256_check
    CHECK (source_canonical IS NULL OR
           (source_sha256 IS NOT NULL AND
            source_sha256::text = encode(
              digest(convert_to(source_canonical, 'UTF8'), 'sha256'),
              'hex'
            )));

COMMIT;
