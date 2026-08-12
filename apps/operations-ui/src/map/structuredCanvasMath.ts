export interface StructuredCanvasPoint {
  x: number;
  y: number;
}

export interface StructuredCanvasWaypointLike extends StructuredCanvasPoint {
  editorId: string;
  floorId: string;
}

export interface StructuredCanvasLaneLike {
  editorId: string;
  fromId: string;
  toId: string;
}

export interface StructuredCanvasLocationLike {
  editorId: string;
  waypointId: string;
}

export interface StructuredCanvasPortal<
  TWaypoint extends StructuredCanvasWaypointLike,
  TLane extends StructuredCanvasLaneLike
> {
  lane: TLane;
  localWaypoint: TWaypoint;
  remoteWaypoint: TWaypoint;
}

export interface StructuredCanvasFloorScene<
  TWaypoint extends StructuredCanvasWaypointLike,
  TLane extends StructuredCanvasLaneLike,
  TLocation extends StructuredCanvasLocationLike
> {
  waypoints: TWaypoint[];
  lanes: TLane[];
  portals: Array<StructuredCanvasPortal<TWaypoint, TLane>>;
  locations: TLocation[];
  waypointById: Map<string, TWaypoint>;
  skippedLaneCount: number;
  skippedLocationCount: number;
}

export interface StructuredCanvasViewport {
  pointFor: (point: StructuredCanvasPoint) => StructuredCanvasPoint;
  sourcePointFor: (point: StructuredCanvasPoint) => StructuredCanvasPoint;
  scale: number;
}

export interface StructuredCanvasObjectBudget {
  count: number;
  limit: number;
  exceeded: boolean;
}

export const DEFAULT_STRUCTURED_CANVAS_OBJECT_BUDGET = 5_000;

export function buildStructuredCanvasFloorScene<
  TWaypoint extends StructuredCanvasWaypointLike,
  TLane extends StructuredCanvasLaneLike,
  TLocation extends StructuredCanvasLocationLike
>(
  floorId: string,
  waypoints: readonly TWaypoint[],
  lanes: readonly TLane[],
  locations: readonly TLocation[]
): StructuredCanvasFloorScene<TWaypoint, TLane, TLocation> {
  const allWaypointById = new Map(
    waypoints.map((waypoint) => [waypoint.editorId, waypoint])
  );
  const floorWaypoints = waypoints.filter(
    (waypoint) => waypoint.floorId === floorId
  );
  const waypointById = new Map(
    floorWaypoints.map((waypoint) => [waypoint.editorId, waypoint])
  );
  const floorLanes: TLane[] = [];
  const portals: Array<StructuredCanvasPortal<TWaypoint, TLane>> = [];
  let skippedLaneCount = 0;
  for (const lane of lanes) {
    const from = allWaypointById.get(lane.fromId);
    const to = allWaypointById.get(lane.toId);
    if (!from || !to) {
      skippedLaneCount += 1;
      continue;
    }
    const fromIsLocal = from.floorId === floorId;
    const toIsLocal = to.floorId === floorId;
    if (fromIsLocal && toIsLocal) floorLanes.push(lane);
    else if (fromIsLocal !== toIsLocal) {
      portals.push({
        lane,
        localWaypoint: fromIsLocal ? from : to,
        remoteWaypoint: fromIsLocal ? to : from
      });
    } else skippedLaneCount += 1;
  }
  const floorLocations = locations.filter(
    (location) => allWaypointById.get(location.waypointId)?.floorId === floorId
  );

  return {
    waypoints: floorWaypoints,
    lanes: floorLanes,
    portals,
    locations: floorLocations,
    waypointById,
    skippedLaneCount,
    skippedLocationCount: locations.length - floorLocations.length
  };
}

export function createStructuredCanvasViewport(
  points: readonly StructuredCanvasPoint[],
  width: number,
  height: number,
  padding: number,
  minimumWorldSpan = 10
): StructuredCanvasViewport {
  if (
    !Number.isFinite(width) ||
    !Number.isFinite(height) ||
    !Number.isFinite(padding) ||
    !Number.isFinite(minimumWorldSpan) ||
    width <= padding * 2 ||
    height <= padding * 2 ||
    padding < 0 ||
    minimumWorldSpan <= 0
  ) {
    throw new Error("invalid structured canvas viewport dimensions");
  }
  if (points.some((point) => !Number.isFinite(point.x) || !Number.isFinite(point.y))) {
    throw new Error("structured canvas points must be finite");
  }

  const minimumX = points.length === 0 ? 0 : Math.min(...points.map(({ x }) => x));
  const maximumX = points.length === 0 ? 0 : Math.max(...points.map(({ x }) => x));
  const minimumY = points.length === 0 ? 0 : Math.min(...points.map(({ y }) => y));
  const maximumY = points.length === 0 ? 0 : Math.max(...points.map(({ y }) => y));
  const centerX = (minimumX + maximumX) / 2;
  const centerY = (minimumY + maximumY) / 2;
  const spanX = Math.max(maximumX - minimumX, minimumWorldSpan);
  const spanY = Math.max(maximumY - minimumY, minimumWorldSpan);
  const scale = Math.min(
    (width - padding * 2) / spanX,
    (height - padding * 2) / spanY
  );

  return {
    pointFor: ({ x, y }) => ({
      x: width / 2 + (x - centerX) * scale,
      y: height / 2 - (y - centerY) * scale
    }),
    sourcePointFor: ({ x, y }) => ({
      x: centerX + (x - width / 2) / scale,
      y: centerY + (height / 2 - y) / scale
    }),
    scale
  };
}

export function roundStructuredCanvasCoordinate(value: number): number {
  if (!Number.isFinite(value)) {
    throw new Error("structured canvas coordinate must be finite");
  }
  const rounded = Number(value.toFixed(4));
  return Object.is(rounded, -0) ? 0 : rounded;
}

export function evaluateStructuredCanvasObjectBudget(
  counts: { waypoints: number; lanes: number; locations: number },
  limit = DEFAULT_STRUCTURED_CANVAS_OBJECT_BUDGET
): StructuredCanvasObjectBudget {
  const values = [counts.waypoints, counts.lanes, counts.locations, limit];
  if (values.some((value) => !Number.isSafeInteger(value) || value < 0) || limit === 0) {
    throw new Error("structured canvas object counts and limit must be safe positive integers");
  }
  const count = counts.waypoints + counts.lanes + counts.locations;
  if (!Number.isSafeInteger(count)) {
    throw new Error("structured canvas object count exceeds the safe integer range");
  }
  return { count, limit, exceeded: count > limit };
}

export interface StructuredCanvasClientRect {
  left: number;
  top: number;
  width: number;
  height: number;
}

export function clientPointToStructuredCanvas(
  clientPoint: StructuredCanvasPoint,
  rect: StructuredCanvasClientRect,
  viewWidth: number,
  viewHeight: number
): StructuredCanvasPoint {
  if (
    rect.width <= 0 ||
    rect.height <= 0 ||
    viewWidth <= 0 ||
    viewHeight <= 0 ||
    ![
      clientPoint.x,
      clientPoint.y,
      rect.left,
      rect.top,
      rect.width,
      rect.height,
      viewWidth,
      viewHeight
    ].every(Number.isFinite)
  ) {
    throw new Error("invalid client-to-canvas projection inputs");
  }
  const scale = Math.min(rect.width / viewWidth, rect.height / viewHeight);
  const renderedWidth = viewWidth * scale;
  const renderedHeight = viewHeight * scale;
  const offsetX = (rect.width - renderedWidth) / 2;
  const offsetY = (rect.height - renderedHeight) / 2;
  return {
    x: (clientPoint.x - rect.left - offsetX) / scale,
    y: (clientPoint.y - rect.top - offsetY) / scale
  };
}
