-- Adds vehicle-scoped idempotency for the active-order pause/resume alias
-- while retaining the existing order-scoped command identity.

BEGIN;

ALTER TABLE control_commands
  ADD COLUMN IF NOT EXISTS request_scope text DEFAULT 'ORDER';

UPDATE control_commands
SET request_scope = 'ORDER'
WHERE request_scope IS NULL;

ALTER TABLE control_commands
  ALTER COLUMN request_scope SET DEFAULT 'ORDER';
ALTER TABLE control_commands
  ALTER COLUMN request_scope SET NOT NULL;

ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_request_scope_check;
ALTER TABLE control_commands
  ADD CONSTRAINT control_commands_request_scope_check
    CHECK (request_scope IN ('ORDER', 'VEHICLE'));

ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_request_scope_target_check;
ALTER TABLE control_commands
  ADD CONSTRAINT control_commands_request_scope_target_check
    CHECK (
      request_scope = 'ORDER'
      OR (
        request_scope = 'VEHICLE'
        AND vehicle_id IS NOT NULL
        AND command_type IN ('START_PAUSE', 'STOP_PAUSE')
      )
    );

DROP INDEX IF EXISTS control_commands_vehicle_idempotency_uidx;
CREATE UNIQUE INDEX control_commands_vehicle_idempotency_uidx
  ON control_commands(vehicle_id, idempotency_key)
  WHERE request_scope = 'VEHICLE';

COMMIT;
