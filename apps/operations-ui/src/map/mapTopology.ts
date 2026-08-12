import type { UiMap } from "./types";

export interface TopologyPoint {
  x: number;
  y: number;
}

export interface TopologyFloor {
  code: string;
  name: string;
  elevation: number;
}

interface TopologyWaypointBase {
  code: string;
  floorCode: string;
  displayPosition: TopologyPoint;
  sourcePosition: TopologyPoint;
  properties: Record<string, unknown>;
  rmfWaypointName: string;
  type: string;
  vdaNodeId: string;
  yaw: number;
}

export interface ActiveTopologyWaypoint extends TopologyWaypointBase {
  projectedPosition: TopologyPoint;
}

export interface SourceTopologyWaypoint extends TopologyWaypointBase {
  projectedPosition?: never;
}

export type TopologyWaypoint =
  | ActiveTopologyWaypoint
  | SourceTopologyWaypoint;

export interface TopologyLane {
  direction: "ONE_WAY" | "TWO_WAY";
  from: string;
  length: number;
  properties: Record<string, unknown>;
  reverseRmfLaneName?: string;
  reverseVdaEdgeId?: string;
  rmfLaneName?: string;
  speedLimit?: number;
  to: string;
  type: string;
  vdaEdgeId: string;
}

export interface TopologyLocation {
  code: string;
  enabled: boolean;
  name: string;
  properties: Record<string, unknown>;
  type: string;
  waypointCode: string;
}

interface MapTopologyBase<TWaypoint extends TopologyWaypoint> {
  floors: TopologyFloor[];
  lanes: TopologyLane[];
  locations: TopologyLocation[];
  waypoints: TWaypoint[];
}

export interface ActiveMapTopology
  extends MapTopologyBase<ActiveTopologyWaypoint> {
  coordinateFrame: "COMPILER_PROJECTED";
  schemaVersion: "mhs.ui-map/v1";
  sourceKind: "ACTIVE_UI_MAP";
}

export interface SourceDraftTopology
  extends MapTopologyBase<SourceTopologyWaypoint> {
  coordinateFrame: "FLOOR_SOURCE";
  schemaVersion: "mhs.map/v1";
  sourceKind: "SOURCE_DRAFT";
}

export type MapTopologyModel = ActiveMapTopology | SourceDraftTopology;

export type TopologySelection =
  | { kind: "waypoint"; code: string }
  | { kind: "lane"; laneId: string }
  | { kind: "location"; code: string };

function assertUnique(values: string[], path: string): void {
  const seen = new Set<string>();
  for (const value of values) {
    if (seen.has(value)) throw new Error(`${path} 包含重复标识 ${value}`);
    seen.add(value);
  }
}

export function assertTopologyReferences(topology: MapTopologyModel): void {
  if (topology.floors.length === 0 || topology.waypoints.length === 0) {
    throw new Error("拓扑必须至少包含一个楼层和一个 waypoint");
  }

  assertUnique(topology.floors.map((floor) => floor.code), "floors");
  assertUnique(topology.waypoints.map((waypoint) => waypoint.code), "waypoints");
  assertUnique(topology.lanes.map((lane) => lane.vdaEdgeId), "lanes");
  assertUnique(topology.locations.map((location) => location.code), "locations");

  const floorCodes = new Set(topology.floors.map((floor) => floor.code));
  const waypointCodes = new Set(
    topology.waypoints.map((waypoint) => waypoint.code)
  );
  for (const waypoint of topology.waypoints) {
    if (!floorCodes.has(waypoint.floorCode)) {
      throw new Error(
        `waypoint ${waypoint.code} 引用了未知楼层 ${waypoint.floorCode}`
      );
    }
  }
  for (const lane of topology.lanes) {
    if (!waypointCodes.has(lane.from) || !waypointCodes.has(lane.to)) {
      throw new Error(
        `lane ${lane.vdaEdgeId} 引用了未知 waypoint`
      );
    }
  }
  for (const location of topology.locations) {
    if (!waypointCodes.has(location.waypointCode)) {
      throw new Error(
        `location ${location.code} 引用了未知 waypoint ${location.waypointCode}`
      );
    }
  }
}

export function adaptUiMapTopology(map: UiMap): ActiveMapTopology {
  const directedLaneById = new Map(
    map.directedLanes.map((lane) => [lane.edgeId, lane])
  );
  const topology: ActiveMapTopology = {
    coordinateFrame: "COMPILER_PROJECTED",
    schemaVersion: map.schemaVersion,
    sourceKind: "ACTIVE_UI_MAP",
    floors: map.floors.map((floor) => ({ ...floor })),
    waypoints: map.waypoints.map((waypoint) => {
      const projectedPosition = {
        x: waypoint.projectedX,
        y: waypoint.projectedY
      };
      return {
        code: waypoint.code,
        displayPosition: projectedPosition,
        floorCode: waypoint.floorCode,
        projectedPosition,
        properties: waypoint.properties,
        rmfWaypointName: waypoint.rmfWaypointName,
        sourcePosition: { x: waypoint.x, y: waypoint.y },
        type: waypoint.type,
        vdaNodeId: waypoint.nodeId,
        yaw: waypoint.yaw
      };
    }),
    lanes: map.sourceLanes.map((lane) => {
      const forwardLane = directedLaneById.get(lane.vdaEdgeId);
      const reverseLane = lane.reverseVdaEdgeId
        ? directedLaneById.get(lane.reverseVdaEdgeId)
        : undefined;
      return {
        ...lane,
        ...(forwardLane ? { rmfLaneName: forwardLane.rmfLaneName } : {}),
        ...(reverseLane
          ? { reverseRmfLaneName: reverseLane.rmfLaneName }
          : {})
      };
    }),
    locations: map.locations.map((location) => ({ ...location }))
  };
  assertTopologyReferences(topology);
  return topology;
}
