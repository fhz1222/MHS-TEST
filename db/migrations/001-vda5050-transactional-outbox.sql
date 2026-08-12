-- Adds the durable VDA5050 command outbox to an existing MVP database.
-- This migration is intentionally repeatable because docker-entrypoint init
-- scripts only run for a new PostgreSQL volume.

BEGIN;

ALTER TABLE route_segments
  ADD COLUMN IF NOT EXISTS rmf_route_complete boolean NOT NULL DEFAULT true;

CREATE TABLE IF NOT EXISTS vda5050_outbox (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  enqueue_sequence bigint GENERATED ALWAYS AS IDENTITY,
  deduplication_key text NOT NULL UNIQUE,
  order_id uuid NOT NULL REFERENCES transport_orders(id) ON DELETE CASCADE,
  vehicle_id uuid NOT NULL REFERENCES vehicles(id),
  route_segment_id uuid REFERENCES route_segments(id) ON DELETE SET NULL,
  message_type text NOT NULL DEFAULT 'ORDER'
    CHECK (message_type IN ('ORDER')),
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
  UNIQUE (vehicle_id, message_type, vda_order_id, vda_order_update_id)
);

CREATE INDEX IF NOT EXISTS vda5050_outbox_ready_idx
  ON vda5050_outbox(status, available_at, enqueue_sequence)
  WHERE status IN ('PENDING', 'IN_FLIGHT');

ALTER TABLE vda5050_outbox
  DROP CONSTRAINT IF EXISTS vda5050_outbox_status_check;
ALTER TABLE vda5050_outbox
  ADD CONSTRAINT vda5050_outbox_status_check
  CHECK (status IN
    ('PENDING', 'IN_FLIGHT', 'PUBLISHED', 'FAILED', 'SUPERSEDED'));

DROP INDEX IF EXISTS vda5050_outbox_vehicle_sequence_idx;
CREATE INDEX IF NOT EXISTS vda5050_outbox_vehicle_active_sequence_idx
  ON vda5050_outbox(vehicle_id, enqueue_sequence)
  WHERE status NOT IN ('PUBLISHED', 'SUPERSEDED');

COMMIT;
