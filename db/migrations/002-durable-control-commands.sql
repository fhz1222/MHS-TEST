-- Adds transactional VDA5050 instantAction control commands to an existing
-- outbox-enabled database. This migration is safe to run repeatedly.

BEGIN;

ALTER TYPE transport_order_status
  ADD VALUE IF NOT EXISTS 'CANCEL_REQUESTED' AFTER 'PAUSED';

ALTER TABLE transport_orders
  ADD COLUMN IF NOT EXISTS current_node_sequence_id integer NOT NULL DEFAULT -1;

DO $migration$
BEGIN
  IF NOT EXISTS (
    SELECT 1
    FROM pg_constraint
    WHERE conrelid = 'transport_orders'::regclass
      AND conname = 'transport_orders_current_node_sequence_id_check'
  ) THEN
    ALTER TABLE transport_orders
      ADD CONSTRAINT transport_orders_current_node_sequence_id_check
      CHECK (current_node_sequence_id >= -1);
  END IF;
END
$migration$;

WITH latest_segments AS (
  SELECT DISTINCT ON (segment.order_id)
    segment.id,
    segment.order_id
  FROM route_segments segment
  ORDER BY segment.order_id, segment.sequence DESC
), unique_current_nodes AS (
  SELECT
    orders.id AS order_id,
    min(node.sequence)::integer AS node_sequence
  FROM transport_orders orders
  JOIN latest_segments segment ON segment.order_id = orders.id
  JOIN route_nodes node
    ON node.segment_id = segment.id
   AND node.vda_node_id = orders.current_node_id
  WHERE orders.current_node_sequence_id = -1
    AND orders.current_node_id IS NOT NULL
  GROUP BY orders.id
  HAVING count(*) = 1
)
UPDATE transport_orders orders
SET current_node_sequence_id = current_node.node_sequence
FROM unique_current_nodes current_node
WHERE orders.id = current_node.order_id
  AND orders.current_node_sequence_id = -1;

CREATE TABLE IF NOT EXISTS control_commands (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  public_id text NOT NULL UNIQUE,
  order_id uuid NOT NULL REFERENCES transport_orders(id) ON DELETE CASCADE,
  vehicle_id uuid REFERENCES vehicles(id),
  command_type text NOT NULL CHECK (command_type IN ('CANCEL_ORDER')),
  action_id text NOT NULL UNIQUE,
  header_id integer NOT NULL CHECK (header_id > 0),
  vda_order_id text NOT NULL,
  vda_order_update_id integer NOT NULL CHECK (vda_order_update_id >= 0),
  status text NOT NULL DEFAULT 'REQUESTED'
    CHECK (status IN ('REQUESTED', 'FINISHED', 'FAILED')),
  failure_reason text,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  UNIQUE (order_id, command_type)
);

CREATE UNIQUE INDEX IF NOT EXISTS control_commands_vehicle_header_uidx
  ON control_commands(vehicle_id, header_id)
  WHERE vehicle_id IS NOT NULL;

ALTER TABLE vda5050_outbox
  ADD COLUMN IF NOT EXISTS control_command_id uuid
  REFERENCES control_commands(id) ON DELETE CASCADE;

ALTER TABLE vda5050_outbox
  DROP CONSTRAINT IF EXISTS vda5050_outbox_message_type_check;
ALTER TABLE vda5050_outbox
  ADD CONSTRAINT vda5050_outbox_message_type_check
  CHECK (message_type IN ('ORDER', 'INSTANT_ACTION'));

ALTER TABLE vda5050_outbox
  DROP CONSTRAINT IF EXISTS vda5050_outbox_control_command_check;
ALTER TABLE vda5050_outbox
  ADD CONSTRAINT vda5050_outbox_control_command_check
  CHECK (message_type <> 'INSTANT_ACTION' OR control_command_id IS NOT NULL);

DO $migration$
DECLARE
  constraint_name text;
BEGIN
  FOR constraint_name IN
    SELECT conname
    FROM pg_constraint
    WHERE conrelid = 'vda5050_outbox'::regclass
      AND contype = 'u'
      AND pg_get_constraintdef(oid) LIKE
          '%vehicle_id, message_type, vda_order_id, vda_order_update_id%'
  LOOP
    EXECUTE format('ALTER TABLE vda5050_outbox DROP CONSTRAINT %I',
                   constraint_name);
  END LOOP;
END
$migration$;

CREATE UNIQUE INDEX IF NOT EXISTS vda5050_outbox_order_identity_uidx
  ON vda5050_outbox(vehicle_id, vda_order_id, vda_order_update_id)
  WHERE message_type = 'ORDER';

CREATE UNIQUE INDEX IF NOT EXISTS vda5050_outbox_control_command_uidx
  ON vda5050_outbox(control_command_id)
  WHERE message_type = 'INSTANT_ACTION';

COMMIT;
