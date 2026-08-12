-- Minimal demo data for local PostgreSQL smoke tests.
-- It matches the current C++ demo route and the bidirectional RMF graph:
-- PARK-01 <-> PICK-01 <-> LIFT-F1 <-> LIFT-F2 <-> DROP-01.

INSERT INTO sites (code, name, timezone, status)
VALUES ('demo_site', 'Demo AMR Site', 'Asia/Shanghai', 'ACTIVE')
ON CONFLICT (code) DO UPDATE SET
  name = EXCLUDED.name,
  timezone = EXCLUDED.timezone,
  status = EXCLUDED.status,
  updated_at = now();

INSERT INTO floors (site_id, code, name, elevation)
SELECT site.id, 'F1', 'Floor 1', 0
FROM sites site
WHERE site.code = 'demo_site'
ON CONFLICT (site_id, code) DO UPDATE SET
  name = EXCLUDED.name,
  elevation = EXCLUDED.elevation,
  updated_at = now();

INSERT INTO floors (site_id, code, name, elevation)
SELECT site.id, 'F2', 'Floor 2', 1
FROM sites site
WHERE site.code = 'demo_site'
ON CONFLICT (site_id, code) DO UPDATE SET
  name = EXCLUDED.name,
  elevation = EXCLUDED.elevation,
  updated_at = now();

INSERT INTO map_versions (
  site_id,
  version,
  name,
  status,
  published_at,
  created_by
)
SELECT site.id, 'mvp-v1', 'MVP Demo Map', 'PUBLISHED', now(), 'seed'
FROM sites site
WHERE site.code = 'demo_site'
ON CONFLICT (site_id, version) DO UPDATE SET
  name = EXCLUDED.name,
  status = EXCLUDED.status,
  published_at = EXCLUDED.published_at,
  updated_at = now();

INSERT INTO waypoints (
  map_version_id,
  floor_id,
  code,
  x,
  y,
  yaw,
  type,
  vda_node_id,
  rmf_waypoint_name
)
SELECT map.id, floor.id, 'PARK-01', 0, 0, 0, 'PARKING', 'N-PARK-01', 'park_01'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN floors floor ON floor.site_id = site.id AND floor.code = 'F1'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, code) DO UPDATE SET
  floor_id = EXCLUDED.floor_id,
  x = EXCLUDED.x,
  y = EXCLUDED.y,
  yaw = EXCLUDED.yaw,
  type = EXCLUDED.type,
  vda_node_id = EXCLUDED.vda_node_id,
  rmf_waypoint_name = EXCLUDED.rmf_waypoint_name,
  updated_at = now();

INSERT INTO waypoints (
  map_version_id,
  floor_id,
  code,
  x,
  y,
  yaw,
  type,
  vda_node_id,
  rmf_waypoint_name
)
SELECT map.id, floor.id, 'PICK-01', 5, 0, 0, 'LOCATION', 'N-PICK-01', 'pick_01'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN floors floor ON floor.site_id = site.id AND floor.code = 'F1'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, code) DO UPDATE SET
  floor_id = EXCLUDED.floor_id,
  x = EXCLUDED.x,
  y = EXCLUDED.y,
  yaw = EXCLUDED.yaw,
  type = EXCLUDED.type,
  vda_node_id = EXCLUDED.vda_node_id,
  rmf_waypoint_name = EXCLUDED.rmf_waypoint_name,
  updated_at = now();

INSERT INTO waypoints (
  map_version_id,
  floor_id,
  code,
  x,
  y,
  yaw,
  type,
  vda_node_id,
  rmf_waypoint_name
)
SELECT map.id, floor.id, 'LIFT-F1', 10, 0, 0, 'LIFT', 'N-LIFT-F1', 'lift_f1'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN floors floor ON floor.site_id = site.id AND floor.code = 'F1'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, code) DO UPDATE SET
  floor_id = EXCLUDED.floor_id,
  x = EXCLUDED.x,
  y = EXCLUDED.y,
  yaw = EXCLUDED.yaw,
  type = EXCLUDED.type,
  vda_node_id = EXCLUDED.vda_node_id,
  rmf_waypoint_name = EXCLUDED.rmf_waypoint_name,
  updated_at = now();

INSERT INTO waypoints (
  map_version_id,
  floor_id,
  code,
  x,
  y,
  yaw,
  type,
  vda_node_id,
  rmf_waypoint_name
)
SELECT map.id, floor.id, 'LIFT-F2', 10, 0, 0, 'LIFT', 'N-LIFT-F2', 'lift_f2'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN floors floor ON floor.site_id = site.id AND floor.code = 'F2'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, code) DO UPDATE SET
  floor_id = EXCLUDED.floor_id,
  x = EXCLUDED.x,
  y = EXCLUDED.y,
  yaw = EXCLUDED.yaw,
  type = EXCLUDED.type,
  vda_node_id = EXCLUDED.vda_node_id,
  rmf_waypoint_name = EXCLUDED.rmf_waypoint_name,
  updated_at = now();

INSERT INTO waypoints (
  map_version_id,
  floor_id,
  code,
  x,
  y,
  yaw,
  type,
  vda_node_id,
  rmf_waypoint_name
)
SELECT map.id, floor.id, 'DROP-01', 15, 0, 0, 'LOCATION', 'N-DROP-01', 'drop_01'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN floors floor ON floor.site_id = site.id AND floor.code = 'F2'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, code) DO UPDATE SET
  floor_id = EXCLUDED.floor_id,
  x = EXCLUDED.x,
  y = EXCLUDED.y,
  yaw = EXCLUDED.yaw,
  type = EXCLUDED.type,
  vda_node_id = EXCLUDED.vda_node_id,
  rmf_waypoint_name = EXCLUDED.rmf_waypoint_name,
  updated_at = now();

INSERT INTO lanes (
  map_version_id,
  from_waypoint_id,
  to_waypoint_id,
  direction,
  length,
  speed_limit,
  type,
  vda_edge_id,
  rmf_lane_name
)
SELECT map.id, start_wp.id, end_wp.id, 'ONE_WAY', 5, 1.2, 'NORMAL',
       'E-PARK-01-PICK-01', 'park_01_to_pick_01'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN waypoints start_wp ON start_wp.map_version_id = map.id AND start_wp.code = 'PARK-01'
JOIN waypoints end_wp ON end_wp.map_version_id = map.id AND end_wp.code = 'PICK-01'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, vda_edge_id) DO UPDATE SET
  from_waypoint_id = EXCLUDED.from_waypoint_id,
  to_waypoint_id = EXCLUDED.to_waypoint_id,
  direction = EXCLUDED.direction,
  length = EXCLUDED.length,
  speed_limit = EXCLUDED.speed_limit,
  type = EXCLUDED.type,
  rmf_lane_name = EXCLUDED.rmf_lane_name,
  updated_at = now();

INSERT INTO lanes (
  map_version_id,
  from_waypoint_id,
  to_waypoint_id,
  direction,
  length,
  speed_limit,
  type,
  vda_edge_id,
  rmf_lane_name
)
SELECT map.id, start_wp.id, end_wp.id, 'ONE_WAY', 5, 1.0, 'NORMAL',
       'E-PICK-01-LIFT-F1', 'pick_01_to_lift_f1'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN waypoints start_wp ON start_wp.map_version_id = map.id AND start_wp.code = 'PICK-01'
JOIN waypoints end_wp ON end_wp.map_version_id = map.id AND end_wp.code = 'LIFT-F1'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, vda_edge_id) DO UPDATE SET
  from_waypoint_id = EXCLUDED.from_waypoint_id,
  to_waypoint_id = EXCLUDED.to_waypoint_id,
  direction = EXCLUDED.direction,
  length = EXCLUDED.length,
  speed_limit = EXCLUDED.speed_limit,
  type = EXCLUDED.type,
  rmf_lane_name = EXCLUDED.rmf_lane_name,
  updated_at = now();

INSERT INTO lanes (
  map_version_id,
  from_waypoint_id,
  to_waypoint_id,
  direction,
  length,
  speed_limit,
  type,
  vda_edge_id,
  rmf_lane_name
)
SELECT map.id, start_wp.id, end_wp.id, 'ONE_WAY', 0, 0.5, 'LIFT',
       'E-LIFT-F1-LIFT-F2', 'lift_f1_to_lift_f2'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN waypoints start_wp ON start_wp.map_version_id = map.id AND start_wp.code = 'LIFT-F1'
JOIN waypoints end_wp ON end_wp.map_version_id = map.id AND end_wp.code = 'LIFT-F2'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, vda_edge_id) DO UPDATE SET
  from_waypoint_id = EXCLUDED.from_waypoint_id,
  to_waypoint_id = EXCLUDED.to_waypoint_id,
  direction = EXCLUDED.direction,
  length = EXCLUDED.length,
  speed_limit = EXCLUDED.speed_limit,
  type = EXCLUDED.type,
  rmf_lane_name = EXCLUDED.rmf_lane_name,
  updated_at = now();

INSERT INTO lanes (
  map_version_id,
  from_waypoint_id,
  to_waypoint_id,
  direction,
  length,
  speed_limit,
  type,
  vda_edge_id,
  rmf_lane_name
)
SELECT map.id, start_wp.id, end_wp.id, 'ONE_WAY', 5, 1.0, 'NORMAL',
       'E-LIFT-F2-DROP-01', 'lift_f2_to_drop_01'
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN waypoints start_wp ON start_wp.map_version_id = map.id AND start_wp.code = 'LIFT-F2'
JOIN waypoints end_wp ON end_wp.map_version_id = map.id AND end_wp.code = 'DROP-01'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, vda_edge_id) DO UPDATE SET
  from_waypoint_id = EXCLUDED.from_waypoint_id,
  to_waypoint_id = EXCLUDED.to_waypoint_id,
  direction = EXCLUDED.direction,
  length = EXCLUDED.length,
  speed_limit = EXCLUDED.speed_limit,
  type = EXCLUDED.type,
  rmf_lane_name = EXCLUDED.rmf_lane_name,
  updated_at = now();

-- RMF may assign the same robot a follow-up task while it is parked at the
-- previous drop-off. Keep the relational map aligned with the reverse lanes
-- already present in mhs_nav_graph.yaml so that those plans can be persisted.
WITH reverse_lanes (
  from_code,
  to_code,
  length,
  speed_limit,
  lane_type,
  vda_edge_id,
  rmf_lane_name
) AS (
  VALUES
    ('PICK-01', 'PARK-01', 5::numeric, 1.2::numeric, 'NORMAL',
     'E-PICK-01-PARK-01', 'pick_01_to_park_01'),
    ('LIFT-F1', 'PICK-01', 5::numeric, 1.0::numeric, 'NORMAL',
     'E-LIFT-F1-PICK-01', 'lift_f1_to_pick_01'),
    ('LIFT-F2', 'LIFT-F1', 0::numeric, 0.5::numeric, 'LIFT',
     'E-LIFT-F2-LIFT-F1', 'lift_f2_to_lift_f1'),
    ('DROP-01', 'LIFT-F2', 5::numeric, 1.0::numeric, 'NORMAL',
     'E-DROP-01-LIFT-F2', 'drop_01_to_lift_f2')
)
INSERT INTO lanes (
  map_version_id,
  from_waypoint_id,
  to_waypoint_id,
  direction,
  length,
  speed_limit,
  type,
  vda_edge_id,
  rmf_lane_name
)
SELECT map.id,
       start_wp.id,
       end_wp.id,
       'ONE_WAY',
       reverse.length,
       reverse.speed_limit,
       reverse.lane_type::lane_type,
       reverse.vda_edge_id,
       reverse.rmf_lane_name
FROM reverse_lanes reverse
JOIN map_versions map ON map.version = 'mvp-v1'
JOIN sites site ON site.id = map.site_id AND site.code = 'demo_site'
JOIN waypoints start_wp
  ON start_wp.map_version_id = map.id AND start_wp.code = reverse.from_code
JOIN waypoints end_wp
  ON end_wp.map_version_id = map.id AND end_wp.code = reverse.to_code
ON CONFLICT (map_version_id, vda_edge_id) DO UPDATE SET
  from_waypoint_id = EXCLUDED.from_waypoint_id,
  to_waypoint_id = EXCLUDED.to_waypoint_id,
  direction = EXCLUDED.direction,
  length = EXCLUDED.length,
  speed_limit = EXCLUDED.speed_limit,
  type = EXCLUDED.type,
  rmf_lane_name = EXCLUDED.rmf_lane_name,
  updated_at = now();

INSERT INTO locations (map_version_id, code, name, type, waypoint_id, enabled)
SELECT map.id, 'PICK-01', 'Pickup 01', 'PICKUP', waypoint.id, true
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN waypoints waypoint ON waypoint.map_version_id = map.id AND waypoint.code = 'PICK-01'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, code) DO UPDATE SET
  name = EXCLUDED.name,
  type = EXCLUDED.type,
  waypoint_id = EXCLUDED.waypoint_id,
  enabled = EXCLUDED.enabled,
  updated_at = now();

INSERT INTO locations (map_version_id, code, name, type, waypoint_id, enabled)
SELECT map.id, 'DROP-01', 'Dropoff 01', 'DROPOFF', waypoint.id, true
FROM map_versions map
JOIN sites site ON site.id = map.site_id
JOIN waypoints waypoint ON waypoint.map_version_id = map.id AND waypoint.code = 'DROP-01'
WHERE site.code = 'demo_site' AND map.version = 'mvp-v1'
ON CONFLICT (map_version_id, code) DO UPDATE SET
  name = EXCLUDED.name,
  type = EXCLUDED.type,
  waypoint_id = EXCLUDED.waypoint_id,
  enabled = EXCLUDED.enabled,
  updated_at = now();

INSERT INTO mqtt_brokers (code, name, host, port, topic_prefix)
VALUES ('demo_mqtt', 'Demo MQTT Broker', 'emqx', 1883, 'vda5050/v3')
ON CONFLICT (code) DO UPDATE SET
  name = EXCLUDED.name,
  host = EXCLUDED.host,
  port = EXCLUDED.port,
  topic_prefix = EXCLUDED.topic_prefix,
  updated_at = now();

INSERT INTO fleets (
  public_id,
  name,
  vendor,
  protocol,
  mqtt_broker_id,
  rmf_fleet_name,
  enabled
)
SELECT 'sim_fleet', 'Simulation Fleet', 'demo', 'VDA5050_3_0',
       mqtt.id, 'sim_fleet', true
FROM mqtt_brokers mqtt
WHERE mqtt.code = 'demo_mqtt'
ON CONFLICT (public_id) DO UPDATE SET
  name = EXCLUDED.name,
  vendor = EXCLUDED.vendor,
  protocol = EXCLUDED.protocol,
  mqtt_broker_id = EXCLUDED.mqtt_broker_id,
  rmf_fleet_name = EXCLUDED.rmf_fleet_name,
  enabled = EXCLUDED.enabled,
  updated_at = now();

INSERT INTO vehicles (
  public_id,
  fleet_id,
  code,
  manufacturer,
  serial_number,
  model,
  status,
  connection_status,
  battery_level,
  floor_id,
  x,
  y,
  yaw,
  loaded,
  rmf_robot_name,
  last_seen_at
)
SELECT 'sim_amr_001', fleet.id, 'SIM-AMR-001', 'demo', 'sim-001',
       'sim-amr', 'IDLE', 'ONLINE', 90, floor.id, 0, 0, 0, false,
       'sim_amr_001', now()
FROM fleets fleet
JOIN sites site ON site.code = 'demo_site'
JOIN floors floor ON floor.site_id = site.id AND floor.code = 'F1'
WHERE fleet.public_id = 'sim_fleet'
ON CONFLICT (public_id) DO UPDATE SET
  fleet_id = EXCLUDED.fleet_id,
  code = EXCLUDED.code,
  manufacturer = EXCLUDED.manufacturer,
  serial_number = EXCLUDED.serial_number,
  model = EXCLUDED.model,
  status = EXCLUDED.status,
  connection_status = EXCLUDED.connection_status,
  battery_level = EXCLUDED.battery_level,
  floor_id = EXCLUDED.floor_id,
  x = EXCLUDED.x,
  y = EXCLUDED.y,
  yaw = EXCLUDED.yaw,
  loaded = EXCLUDED.loaded,
  rmf_robot_name = EXCLUDED.rmf_robot_name,
  last_seen_at = EXCLUDED.last_seen_at,
  updated_at = now();

INSERT INTO vehicles (
  public_id,
  fleet_id,
  code,
  manufacturer,
  serial_number,
  model,
  status,
  connection_status,
  battery_level,
  floor_id,
  x,
  y,
  yaw,
  loaded,
  rmf_robot_name,
  last_seen_at
)
SELECT 'sim_amr_002', fleet.id, 'SIM-AMR-002', 'demo', 'sim-002',
       'sim-amr', 'IDLE', 'ONLINE', 90, floor.id, 0, 0, 0, false,
       'sim_amr_002', now()
FROM fleets fleet
JOIN sites site ON site.code = 'demo_site'
JOIN floors floor ON floor.site_id = site.id AND floor.code = 'F1'
WHERE fleet.public_id = 'sim_fleet'
ON CONFLICT (public_id) DO UPDATE SET
  fleet_id = EXCLUDED.fleet_id,
  code = EXCLUDED.code,
  manufacturer = EXCLUDED.manufacturer,
  serial_number = EXCLUDED.serial_number,
  model = EXCLUDED.model,
  status = EXCLUDED.status,
  connection_status = EXCLUDED.connection_status,
  battery_level = EXCLUDED.battery_level,
  floor_id = EXCLUDED.floor_id,
  x = EXCLUDED.x,
  y = EXCLUDED.y,
  yaw = EXCLUDED.yaw,
  loaded = EXCLUDED.loaded,
  rmf_robot_name = EXCLUDED.rmf_robot_name,
  last_seen_at = EXCLUDED.last_seen_at,
  updated_at = now();
