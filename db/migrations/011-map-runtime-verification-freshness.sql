-- Adds a server-owned freshness deadline to immutable runtime verification
-- receipts. Existing receipts retain their original verified_at and receive
-- the initial 300-second policy; rerunning this migration does not move their
-- deadline forward.

BEGIN;

ALTER TABLE map_runtime_verifications
  ADD COLUMN IF NOT EXISTS freshness_max_age_seconds integer;

ALTER TABLE map_runtime_verifications
  ADD COLUMN IF NOT EXISTS fresh_until timestamptz;

UPDATE map_runtime_verifications
SET freshness_max_age_seconds = 300
WHERE freshness_max_age_seconds IS NULL;

UPDATE map_runtime_verifications
SET fresh_until = verified_at
  + make_interval(secs => freshness_max_age_seconds)
WHERE fresh_until IS NULL;

ALTER TABLE map_runtime_verifications
  ALTER COLUMN freshness_max_age_seconds SET DEFAULT 300,
  ALTER COLUMN freshness_max_age_seconds SET NOT NULL,
  ALTER COLUMN fresh_until SET DEFAULT (now() + interval '300 seconds'),
  ALTER COLUMN fresh_until SET NOT NULL;

ALTER TABLE map_runtime_verifications
  DROP CONSTRAINT IF EXISTS
    map_runtime_verifications_freshness_max_age_check;
ALTER TABLE map_runtime_verifications
  ADD CONSTRAINT map_runtime_verifications_freshness_max_age_check CHECK (
    freshness_max_age_seconds >= 30
    AND freshness_max_age_seconds <= 3600
  );

ALTER TABLE map_runtime_verifications
  DROP CONSTRAINT IF EXISTS
    map_runtime_verifications_freshness_deadline_check;
ALTER TABLE map_runtime_verifications
  ADD CONSTRAINT map_runtime_verifications_freshness_deadline_check CHECK (
    fresh_until = verified_at
      + make_interval(secs => freshness_max_age_seconds)
  );

CREATE INDEX IF NOT EXISTS map_runtime_verifications_site_history_idx
  ON map_runtime_verifications(site_id, verified_at DESC, id DESC);

COMMIT;
