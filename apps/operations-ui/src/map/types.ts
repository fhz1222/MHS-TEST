export interface UiMapSite {
  code: string;
  name: string;
  timezone: string;
}

export interface UiMapFloor {
  code: string;
  name: string;
  elevation: number;
}

export interface UiMapWaypoint {
  code: string;
  floorCode: string;
  nodeId: string;
  projectedX: number;
  projectedY: number;
  properties: Record<string, unknown>;
  rmfWaypointName: string;
  type: string;
  x: number;
  y: number;
  yaw: number;
}

export interface UiMapSourceLane {
  direction: "ONE_WAY" | "TWO_WAY";
  from: string;
  length: number;
  properties: Record<string, unknown>;
  reverseVdaEdgeId?: string;
  speedLimit?: number;
  to: string;
  type: string;
  vdaEdgeId: string;
}

export interface UiMapDirectedLane {
  edgeId: string;
  from: string;
  rmfLaneName: string;
  speedLimit?: number;
  to: string;
  type: string;
}

export interface UiMapLocation {
  code: string;
  enabled: boolean;
  name: string;
  properties: Record<string, unknown>;
  type: string;
  waypointCode: string;
}

export interface UiMap {
  compilerVersion: "mhs-map-compiler/0.2.0";
  directedLanes: UiMapDirectedLane[];
  floors: UiMapFloor[];
  locations: UiMapLocation[];
  mapVersion: string;
  schemaVersion: "mhs.ui-map/v1";
  site: UiMapSite;
  sourceLanes: UiMapSourceLane[];
  sourceSha256: string;
  waypoints: UiMapWaypoint[];
}

export interface RuntimeMapIdentity {
  mapVersionId: string;
  siteCode: string;
  mapVersion: string;
  status: "PUBLISHED" | "ARCHIVED";
  sourceSha256: string;
  manifestSha256: string;
  compilerVersion: string;
  activationGeneration: number;
}

export interface LoadedUiMap {
  map: UiMap;
  runtime: RuntimeMapIdentity;
  sourceUrl: string;
}
