-- Adds repeatable durable startPause/stopPause command cycles to an existing
-- cancel/outbox-enabled database. Enum values are committed before the main
-- transaction because PostgreSQL cannot use a freshly added enum value until
-- the transaction that added it has committed.

CREATE EXTENSION IF NOT EXISTS pgcrypto;

ALTER TYPE transport_order_status
  ADD VALUE IF NOT EXISTS 'PAUSE_REQUESTED' BEFORE 'PAUSED';
ALTER TYPE transport_order_status
  ADD VALUE IF NOT EXISTS 'RESUME_REQUESTED' AFTER 'PAUSED';

BEGIN;

ALTER TABLE control_commands
  ADD COLUMN IF NOT EXISTS command_sequence bigint;
ALTER TABLE control_commands
  ADD COLUMN IF NOT EXISTS idempotency_key text;
ALTER TABLE control_commands
  ADD COLUMN IF NOT EXISTS request_sha256 char(64);
ALTER TABLE control_commands
  ADD COLUMN IF NOT EXISTS reason text;
ALTER TABLE control_commands
  ADD COLUMN IF NOT EXISTS restore_order_status transport_order_status;
ALTER TABLE control_commands
  ADD COLUMN IF NOT EXISTS restore_current_step text;
ALTER TABLE control_commands
  ADD COLUMN IF NOT EXISTS restore_vehicle_status vehicle_status;

-- Migration 002 allowed only one CANCEL_ORDER per order. The ranking also
-- makes recovery deterministic if a manually altered database contains more
-- than one legacy row.
WITH existing_max AS (
  SELECT order_id, COALESCE(MAX(command_sequence), 0) AS highest_sequence
  FROM control_commands
  GROUP BY order_id
), missing_sequences AS (
  SELECT
    control_row.id,
    COALESCE(existing.highest_sequence, 0) +
      row_number() OVER (
        PARTITION BY control_row.order_id
        ORDER BY control_row.created_at, control_row.id
      ) AS command_sequence
  FROM control_commands control_row
  LEFT JOIN existing_max existing
    ON existing.order_id = control_row.order_id
  WHERE control_row.command_sequence IS NULL
)
UPDATE control_commands control_row
SET command_sequence = missing.command_sequence
FROM missing_sequences missing
WHERE control_row.id = missing.id;

UPDATE control_commands
SET idempotency_key =
      'legacy-' || encode(
        digest(convert_to(public_id, 'UTF8'), 'sha256'), 'hex'
      )
WHERE idempotency_key IS NULL;

UPDATE control_commands
SET request_sha256 = encode(
      digest(convert_to('legacy-control:' || public_id, 'UTF8'), 'sha256'),
      'hex'
    )
WHERE request_sha256 IS NULL;

ALTER TABLE control_commands
  ALTER COLUMN command_sequence SET NOT NULL;
ALTER TABLE control_commands
  ALTER COLUMN idempotency_key SET NOT NULL;
ALTER TABLE control_commands
  ALTER COLUMN request_sha256 SET NOT NULL;

-- Drop the old single-command-per-type model and any constraints recreated by
-- a prior execution before installing the exact current definitions.
ALTER TABLE vda5050_outbox
  DROP CONSTRAINT IF EXISTS vda5050_outbox_control_identity_fk;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_outbox_identity_key;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_order_id_command_type_key;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_order_sequence_key;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_order_idempotency_key;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_command_type_check;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_status_check;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_command_sequence_check;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_idempotency_key_check;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_request_sha256_check;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_reason_check;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_restore_current_step_check;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_restore_tuple_check;
ALTER TABLE control_commands
  DROP CONSTRAINT IF EXISTS control_commands_failure_reason_check;
ALTER TABLE vda5050_outbox
  DROP CONSTRAINT IF EXISTS vda5050_outbox_control_command_check;

ALTER TABLE control_commands
  ADD CONSTRAINT control_commands_command_type_check
    CHECK (command_type IN ('CANCEL_ORDER', 'START_PAUSE', 'STOP_PAUSE')),
  ADD CONSTRAINT control_commands_status_check
    CHECK (status IN ('REQUESTED', 'FINISHED', 'FAILED', 'SUPERSEDED')),
  ADD CONSTRAINT control_commands_command_sequence_check
    CHECK (command_sequence > 0),
  ADD CONSTRAINT control_commands_idempotency_key_check
    CHECK (
      btrim(idempotency_key) <> '' AND length(idempotency_key) <= 128
    ),
  ADD CONSTRAINT control_commands_request_sha256_check
    CHECK (request_sha256 ~ '^[0-9a-f]{64}$'),
  ADD CONSTRAINT control_commands_reason_check
    CHECK (
      (
        command_type = 'CANCEL_ORDER'
        AND (
          reason IS NULL OR
          (btrim(reason) <> '' AND length(reason) <= 1024)
        )
      )
      OR
      (
        command_type IN ('START_PAUSE', 'STOP_PAUSE')
        AND reason IS NOT NULL
        AND btrim(reason) <> ''
        AND length(reason) <= 1024
      )
    ),
  ADD CONSTRAINT control_commands_restore_current_step_check
    CHECK (
      restore_current_step IS NULL OR
      (btrim(restore_current_step) <> '' AND
       length(restore_current_step) <= 256)
    ),
  ADD CONSTRAINT control_commands_restore_tuple_check
    CHECK (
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
  ADD CONSTRAINT control_commands_failure_reason_check
    CHECK (
      (
        status IN ('FAILED', 'SUPERSEDED')
        AND failure_reason IS NOT NULL
        AND btrim(failure_reason) <> ''
      )
      OR
      (
        status IN ('REQUESTED', 'FINISHED')
        AND failure_reason IS NULL
      )
    ),
  ADD CONSTRAINT control_commands_order_sequence_key
    UNIQUE (order_id, command_sequence),
  ADD CONSTRAINT control_commands_order_idempotency_key
    UNIQUE (order_id, idempotency_key),
  ADD CONSTRAINT control_commands_outbox_identity_key
    UNIQUE (
      id, order_id, vehicle_id, vda_order_id, vda_order_update_id
    );

DROP INDEX IF EXISTS control_commands_cancel_order_uidx;
CREATE UNIQUE INDEX control_commands_cancel_order_uidx
  ON control_commands(order_id)
  WHERE command_type = 'CANCEL_ORDER';

ALTER TABLE vda5050_outbox
  ADD CONSTRAINT vda5050_outbox_control_command_check
    CHECK (
      (
        message_type = 'ORDER'
        AND control_command_id IS NULL
      )
      OR
      (
        message_type = 'INSTANT_ACTION'
        AND control_command_id IS NOT NULL
        AND route_segment_id IS NULL
      )
    ),
  ADD CONSTRAINT vda5050_outbox_control_identity_fk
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
    ON DELETE CASCADE;

COMMIT;
