import { assertRawProperties } from "./parseStructuredMap";
import type {
  EditorId,
  StructuredMapDocument,
  StructuredNumber,
  StructuredPathIndex,
  StructuredSelection
} from "./structuredDraftTypes";

const JSON_NUMBER = /^-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?$/;

export interface SerializedStructuredMap {
  pathIndex: StructuredPathIndex;
  workingSource: string;
}

function hex4(value: number): string {
  return value.toString(16).padStart(4, "0");
}

function quote(value: string): string {
  let result = '"';
  for (let index = 0; index < value.length; index += 1) {
    const code = value.charCodeAt(index);
    switch (code) {
      case 0x08: result += "\\b"; break;
      case 0x09: result += "\\t"; break;
      case 0x0a: result += "\\n"; break;
      case 0x0c: result += "\\f"; break;
      case 0x0d: result += "\\r"; break;
      case 0x22: result += '\\"'; break;
      case 0x5c: result += "\\\\"; break;
      default:
        if (code < 0x20 || (code >= 0xd800 && code <= 0xdfff)) {
          result += `\\u${hex4(code)}`;
        } else {
          result += value[index];
        }
    }
  }
  return `${result}"`;
}

function object(entries: ReadonlyArray<readonly [string, string]>): string {
  return `{${entries.map(([key, value]) => `${quote(key)}:${value}`).join(",")}}`;
}

function array(values: readonly string[]): string {
  return `[${values.join(",")}]`;
}

function number(value: StructuredNumber, label: string): string {
  if (!JSON_NUMBER.test(value.raw)) throw new Error(`${label} 数值 token 非法`);
  const parsed = Number(value.raw);
  if (!Number.isFinite(parsed) || !Number.isFinite(value.value)) {
    throw new Error(`${label} 必须是有限数`);
  }
  if (parsed !== value.value && !(parsed === 0 && value.value === 0)) {
    throw new Error(`${label} 数值 token 与 value 不一致`);
  }
  return value.raw;
}

function properties(raw: string, label: string): string {
  try {
    assertRawProperties(raw);
  } catch (reason) {
    throw new Error(
      `${label} properties 非法: ${reason instanceof Error ? reason.message : "未知错误"}`
    );
  }
  return raw;
}

function uniqueEditorIds(document: StructuredMapDocument): void {
  const ids = new Set<EditorId>();
  for (const entity of [
    ...document.floors,
    ...document.waypoints,
    ...document.lanes,
    ...document.locations
  ]) {
    if (!entity.editorId || ids.has(entity.editorId)) {
      throw new Error(`editorId 重复或为空: ${entity.editorId}`);
    }
    ids.add(entity.editorId);
  }
}

function indexSelection(
  target: StructuredPathIndex,
  basePath: string,
  selection: StructuredSelection,
  fields: readonly string[]
): void {
  target[basePath] = selection;
  for (const field of fields) target[`${basePath}/${field}`] = selection;
}

export function serializeStructuredMap(
  document: StructuredMapDocument
): SerializedStructuredMap {
  if (document.schemaVersion !== "mhs.map/v1") {
    throw new Error("working source schema 必须是 mhs.map/v1");
  }
  if (document.floors.length === 0 || document.waypoints.length === 0) {
    throw new Error("working source 至少需要一个 floor 和 waypoint");
  }
  uniqueEditorIds(document);

  const floorById = new Map(document.floors.map((floor) => [floor.editorId, floor]));
  const waypointById = new Map(
    document.waypoints.map((waypoint) => [waypoint.editorId, waypoint])
  );
  const pathIndex: StructuredPathIndex = {};

  const floors = document.floors.map((floor, index) => {
    const path = `/floors/${index}`;
    indexSelection(pathIndex, path, { kind: "floor", editorId: floor.editorId }, [
      "code", "name", "elevation"
    ]);
    return object([
      ["code", quote(floor.code)],
      ["name", quote(floor.name)],
      ["elevation", number(floor.elevation, `${path}/elevation`)]
    ]);
  });

  const waypoints = document.waypoints.map((waypoint, index) => {
    const path = `/waypoints/${index}`;
    const floor = floorById.get(waypoint.floorId);
    if (!floor) throw new Error(`${path}/floorCode 引用了未知 floor editorId`);
    indexSelection(
      pathIndex,
      path,
      { kind: "waypoint", editorId: waypoint.editorId },
      ["code", "floorCode", "x", "y", "yaw", "type", "vdaNodeId", "rmfWaypointName", "properties"]
    );
    return object([
      ["code", quote(waypoint.code)],
      ["floorCode", quote(floor.code)],
      ["x", number(waypoint.x, `${path}/x`)],
      ["y", number(waypoint.y, `${path}/y`)],
      ["yaw", number(waypoint.yaw, `${path}/yaw`)],
      ["type", quote(waypoint.type)],
      ["vdaNodeId", quote(waypoint.vdaNodeId)],
      ["rmfWaypointName", quote(waypoint.rmfWaypointName)],
      ["properties", properties(waypoint.properties.raw, path)]
    ]);
  });

  const lanes = document.lanes.map((lane, index) => {
    const path = `/lanes/${index}`;
    const from = waypointById.get(lane.fromId);
    const to = waypointById.get(lane.toId);
    if (!from || !to) throw new Error(`${path} 引用了未知 waypoint editorId`);
    if (lane.direction === "TWO_WAY") {
      if (!lane.reverseVdaEdgeId || !lane.reverseRmfLaneName) {
        throw new Error(`${path} TWO_WAY lane 缺少反向 identity`);
      }
    } else if (lane.reverseVdaEdgeId !== null || lane.reverseRmfLaneName !== null) {
      throw new Error(`${path} ONE_WAY lane 不允许反向 identity`);
    }
    indexSelection(pathIndex, path, { kind: "lane", editorId: lane.editorId }, [
      "from", "to", "direction", "length", "speedLimit", "type", "vdaEdgeId",
      "reverseVdaEdgeId", "rmfLaneName", "reverseRmfLaneName", "properties"
    ]);
    const entries: Array<readonly [string, string]> = [
      ["from", quote(from.code)],
      ["to", quote(to.code)],
      ["direction", quote(lane.direction)],
      ["length", number(lane.length, `${path}/length`)]
    ];
    if (lane.speedLimit !== null) {
      entries.push(["speedLimit", number(lane.speedLimit, `${path}/speedLimit`)]);
    }
    entries.push(["type", quote(lane.type)], ["vdaEdgeId", quote(lane.vdaEdgeId)]);
    if (lane.direction === "TWO_WAY") {
      entries.push(["reverseVdaEdgeId", quote(lane.reverseVdaEdgeId!)]);
    }
    entries.push(["rmfLaneName", quote(lane.rmfLaneName)]);
    if (lane.direction === "TWO_WAY") {
      entries.push(["reverseRmfLaneName", quote(lane.reverseRmfLaneName!)]);
    }
    entries.push(["properties", properties(lane.properties.raw, path)]);
    return object(entries);
  });

  const locations = document.locations.map((location, index) => {
    const path = `/locations/${index}`;
    const waypoint = waypointById.get(location.waypointId);
    if (!waypoint) throw new Error(`${path}/waypointCode 引用了未知 waypoint editorId`);
    indexSelection(
      pathIndex,
      path,
      { kind: "location", editorId: location.editorId },
      ["code", "name", "type", "waypointCode", "enabled", "properties"]
    );
    return object([
      ["code", quote(location.code)],
      ["name", quote(location.name)],
      ["type", quote(location.type)],
      ["waypointCode", quote(waypoint.code)],
      ["enabled", location.enabled ? "true" : "false"],
      ["properties", properties(location.properties.raw, path)]
    ]);
  });

  const mapVersion: Array<readonly [string, string]> = [
    ["version", quote(document.mapVersion.version)],
    ["name", quote(document.mapVersion.name)]
  ];
  if (document.mapVersion.baseVersion !== null) {
    mapVersion.push(["baseVersion", quote(document.mapVersion.baseVersion)]);
  }

  const workingSource = object([
    ["schemaVersion", quote(document.schemaVersion)],
    ["site", object([
      ["code", quote(document.site.code)],
      ["name", quote(document.site.name)],
      ["timezone", quote(document.site.timezone)]
    ])],
    ["mapVersion", object(mapVersion)],
    ["floors", array(floors)],
    ["waypoints", array(waypoints)],
    ["lanes", array(lanes)],
    ["locations", array(locations)]
  ]);

  return { pathIndex, workingSource };
}

export function selectionForStructuredIssuePath(
  pathIndex: StructuredPathIndex,
  jsonPointer: string
): StructuredSelection | null {
  let path = jsonPointer;
  while (path) {
    const selection = pathIndex[path];
    if (selection) return selection;
    const separator = path.lastIndexOf("/");
    if (separator <= 0) break;
    path = path.slice(0, separator);
  }
  return null;
}
