-- Adds the durable per-Site maintenance window used to pause new runtime work
-- while a map activation is reviewed and performed. This migration is safe to
-- run repeatedly.

BEGIN;

CREATE TABLE IF NOT EXISTS map_maintenance_windows (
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

CREATE UNIQUE INDEX IF NOT EXISTS map_maintenance_windows_one_open_per_site_uidx
  ON map_maintenance_windows(site_id)
  WHERE status = 'OPEN';

CREATE UNIQUE INDEX IF NOT EXISTS map_maintenance_windows_open_idempotency_uidx
  ON map_maintenance_windows(site_id, open_idempotency_key);

CREATE UNIQUE INDEX IF NOT EXISTS map_maintenance_windows_close_idempotency_uidx
  ON map_maintenance_windows(site_id, close_idempotency_key)
  WHERE close_idempotency_key IS NOT NULL;

CREATE INDEX IF NOT EXISTS map_maintenance_windows_site_history_idx
  ON map_maintenance_windows(site_id, opened_at DESC, id DESC);

CREATE OR REPLACE FUNCTION enforce_transport_order_maintenance_gate()
RETURNS trigger
LANGUAGE plpgsql
AS $function$
DECLARE
  guarded_site_id uuid;
BEGIN
  -- A legacy caller may omit map_version_id, so include the Sites resolved from
  -- both order endpoints as well as the explicitly pinned runtime map. Lock in
  -- UUID order so even malformed cross-Site orders cannot bypass either gate.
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
    -- The maintenance workflow takes FOR UPDATE on the same sites row before
    -- opening or closing a window. Holding this lock through the transaction
    -- makes the gate check and the new order atomic with that state transition.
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
  -- Creating a dormant simulation, updating an already admitted simulation,
  -- and moving it to a terminal state remain legal. Only a transition into
  -- STARTING/RUNNING is held behind the durable Site gate.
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

COMMIT;
