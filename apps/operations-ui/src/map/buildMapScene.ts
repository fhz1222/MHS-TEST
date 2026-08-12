import type {
  MapTopologyModel,
  TopologyLane,
  TopologyLocation,
  TopologyWaypoint
} from "./mapTopology";

export interface ScenePortal {
  lane: TopologyLane;
  localWaypoint: TopologyWaypoint;
  remoteFloorCode: string;
}

export interface MapFloorScene {
  floorCode: string;
  waypoints: TopologyWaypoint[];
  lanes: TopologyLane[];
  portals: ScenePortal[];
  locations: TopologyLocation[];
  waypointByCode: Map<string, TopologyWaypoint>;
}

export interface ViewportPoint {
  x: number;
  y: number;
}

export interface MapViewportProjection {
  pointFor: (waypoint: TopologyWaypoint) => ViewportPoint;
  scale: number;
}

export function buildMapScene(
  topology: MapTopologyModel,
  floorCode: string
): MapFloorScene {
  const waypointByCode = new Map(
    topology.waypoints.map((waypoint) => [waypoint.code, waypoint])
  );
  const waypoints: TopologyWaypoint[] = topology.waypoints.filter(
    (waypoint) => waypoint.floorCode === floorCode
  );
  const lanes = topology.lanes.filter((lane) => {
    const from = waypointByCode.get(lane.from);
    const to = waypointByCode.get(lane.to);
    return from?.floorCode === floorCode && to?.floorCode === floorCode;
  });
  const portals = topology.lanes.flatMap((lane): ScenePortal[] => {
    const from = waypointByCode.get(lane.from);
    const to = waypointByCode.get(lane.to);
    if (!from || !to || from.floorCode === to.floorCode) return [];
    if (from.floorCode === floorCode) {
      return [{ lane, localWaypoint: from, remoteFloorCode: to.floorCode }];
    }
    if (to.floorCode === floorCode) {
      return [{ lane, localWaypoint: to, remoteFloorCode: from.floorCode }];
    }
    return [];
  });
  const locations = topology.locations.filter(
    (location) =>
      waypointByCode.get(location.waypointCode)?.floorCode === floorCode
  );
  return { floorCode, waypoints, lanes, portals, locations, waypointByCode };
}

export function createMapViewport(
  waypoints: TopologyWaypoint[],
  width: number,
  height: number,
  padding: number
): MapViewportProjection {
  if (width <= padding * 2 || height <= padding * 2 || padding < 0) {
    throw new Error("viewport dimensions must leave a positive drawing area");
  }
  if (waypoints.length === 0) {
    return {
      pointFor: () => ({ x: width / 2, y: height / 2 }),
      scale: 1
    };
  }

  const minimumX = Math.min(
    ...waypoints.map((waypoint) => waypoint.displayPosition.x)
  );
  const maximumX = Math.max(
    ...waypoints.map((waypoint) => waypoint.displayPosition.x)
  );
  const minimumY = Math.min(
    ...waypoints.map((waypoint) => waypoint.displayPosition.y)
  );
  const maximumY = Math.max(
    ...waypoints.map((waypoint) => waypoint.displayPosition.y)
  );
  const rawSpanX = maximumX - minimumX;
  const rawSpanY = maximumY - minimumY;
  const spanX = Math.max(rawSpanX, 1);
  const spanY = Math.max(rawSpanY, 1);
  const scale = Math.min(
    (width - padding * 2) / spanX,
    (height - padding * 2) / spanY
  );
  const drawnWidth = rawSpanX * scale;
  const drawnHeight = rawSpanY * scale;
  const offsetX = (width - drawnWidth) / 2;
  const offsetY = (height - drawnHeight) / 2;

  return {
    pointFor: (waypoint) => ({
      x: offsetX + (waypoint.displayPosition.x - minimumX) * scale,
      y:
        height -
        (offsetY + (waypoint.displayPosition.y - minimumY) * scale)
    }),
    scale
  };
}
