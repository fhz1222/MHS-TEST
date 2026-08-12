export type EditorId = string;

export interface StructuredNumber {
  raw: string;
  value: number;
}

export interface RawProperties {
  raw: string;
}

export type StructuredWaypointType =
  | "NORMAL"
  | "LOCATION"
  | "CHARGER"
  | "PARKING"
  | "LIFT"
  | "DOOR"
  | "WAITING";

export type StructuredLaneDirection = "ONE_WAY" | "TWO_WAY";
export type StructuredLaneType =
  | "NORMAL"
  | "NARROW"
  | "INTERSECTION"
  | "LIFT"
  | "DOOR";

export type StructuredLocationType =
  | "PICKUP"
  | "DROPOFF"
  | "WORKSTATION"
  | "STORAGE"
  | "CHARGER"
  | "PARKING";

export interface StructuredFloor {
  editorId: EditorId;
  code: string;
  name: string;
  elevation: StructuredNumber;
}

export interface StructuredWaypoint {
  editorId: EditorId;
  code: string;
  floorId: EditorId;
  x: StructuredNumber;
  y: StructuredNumber;
  yaw: StructuredNumber;
  type: StructuredWaypointType;
  vdaNodeId: string;
  rmfWaypointName: string;
  properties: RawProperties;
}

export interface StructuredLane {
  editorId: EditorId;
  fromId: EditorId;
  toId: EditorId;
  direction: StructuredLaneDirection;
  length: StructuredNumber;
  speedLimit: StructuredNumber | null;
  type: StructuredLaneType;
  vdaEdgeId: string;
  reverseVdaEdgeId: string | null;
  rmfLaneName: string;
  reverseRmfLaneName: string | null;
  properties: RawProperties;
}

export interface StructuredLocation {
  editorId: EditorId;
  code: string;
  name: string;
  type: StructuredLocationType;
  waypointId: EditorId;
  enabled: boolean;
  properties: RawProperties;
}

export interface StructuredMapDocument {
  schemaVersion: "mhs.map/v1";
  site: {
    code: string;
    name: string;
    timezone: string;
  };
  mapVersion: {
    version: string;
    name: string;
    baseVersion: string | null;
  };
  floors: StructuredFloor[];
  waypoints: StructuredWaypoint[];
  lanes: StructuredLane[];
  locations: StructuredLocation[];
}

export type StructuredSelection =
  | { kind: "floor"; editorId: EditorId }
  | { kind: "waypoint"; editorId: EditorId }
  | { kind: "lane"; editorId: EditorId }
  | { kind: "location"; editorId: EditorId };

export interface StructuredPathIndex {
  [jsonPointer: string]: StructuredSelection;
}

export interface StructuredHistoryEntry {
  document: StructuredMapDocument;
  isEntry: boolean;
}

export interface StructuredDraftSession {
  currentSourceText: string;
  document: StructuredMapDocument;
  entryRevision: number;
  entrySourceText: string;
  future: StructuredHistoryEntry[];
  nextEditorId: number;
  past: StructuredHistoryEntry[];
  pathIndex: StructuredPathIndex;
  sourceSha256: string;
  atEntry: boolean;
  validatedRevision: number;
  error: string | null;
}

export type StructuredCommand =
  | {
      kind: "metadata.update";
      patch: Partial<{
        siteCode: string;
        siteName: string;
        timezone: string;
        version: string;
        mapName: string;
        baseVersion: string | null;
      }>;
    }
  | { kind: "floor.add" }
  | {
      kind: "floor.update";
      editorId: EditorId;
      patch: Partial<{ code: string; name: string; elevation: number }>;
    }
  | { kind: "floor.delete"; editorId: EditorId }
  | {
      kind: "waypoint.add";
      floorId: EditorId;
      x: number;
      y: number;
    }
  | {
      kind: "waypoint.update";
      editorId: EditorId;
      patch: Partial<{
        code: string;
        floorId: EditorId;
        x: number;
        y: number;
        yaw: number;
        type: StructuredWaypointType;
        vdaNodeId: string;
        rmfWaypointName: string;
      }>;
    }
  | { kind: "waypoint.delete"; editorId: EditorId }
  | { kind: "lane.add"; fromId: EditorId; toId: EditorId }
  | {
      kind: "lane.update";
      editorId: EditorId;
      patch: Partial<{
        fromId: EditorId;
        toId: EditorId;
        direction: StructuredLaneDirection;
        length: number;
        speedLimit: number | null;
        type: StructuredLaneType;
        vdaEdgeId: string;
        reverseVdaEdgeId: string;
        rmfLaneName: string;
        reverseRmfLaneName: string;
      }>;
    }
  | { kind: "lane.recalculate-length"; editorId: EditorId }
  | { kind: "lane.delete"; editorId: EditorId }
  | { kind: "location.add"; waypointId: EditorId }
  | {
      kind: "location.update";
      editorId: EditorId;
      patch: Partial<{
        code: string;
        name: string;
        type: StructuredLocationType;
        waypointId: EditorId;
        enabled: boolean;
      }>;
    }
  | { kind: "location.delete"; editorId: EditorId };

export interface StructuredEditResult {
  session: StructuredDraftSession;
  sourceText: string | null;
}

export const STRUCTURED_HISTORY_LIMIT = 50;
export const STRUCTURED_MAX_FLOORS = 64;
export const STRUCTURED_MAX_WAYPOINTS = 1000;
export const STRUCTURED_MAX_LANES = 2000;
export const STRUCTURED_MAX_LOCATIONS = 1000;

export function structuredNumber(
  value: number,
  decimalPlaces: number
): StructuredNumber {
  if (!Number.isFinite(value)) throw new Error("数值必须是有限数");
  const rounded = Number(value.toFixed(decimalPlaces));
  return {
    value: Object.is(rounded, -0) ? 0 : rounded,
    raw: Object.is(rounded, -0) ? "0" : String(rounded)
  };
}
