import type {
  RuntimeMapIdentity,
  UiMap,
  UiMapDirectedLane,
  UiMapFloor,
  UiMapLocation,
  UiMapSourceLane,
  UiMapWaypoint
} from "./types";

const SHA256_PATTERN = /^[0-9a-f]{64}$/;

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function record(value: unknown, path: string): Record<string, unknown> {
  if (!isRecord(value)) {
    throw new Error(`${path} 必须是对象`);
  }
  return value;
}

function array(value: unknown, path: string): unknown[] {
  if (!Array.isArray(value)) {
    throw new Error(`${path} 必须是数组`);
  }
  return value;
}

function string(value: unknown, path: string): string {
  if (typeof value !== "string" || value.length === 0) {
    throw new Error(`${path} 必须是非空字符串`);
  }
  return value;
}

function number(value: unknown, path: string): number {
  if (typeof value !== "number" || !Number.isFinite(value)) {
    throw new Error(`${path} 必须是有限数值`);
  }
  return value;
}

function boolean(value: unknown, path: string): boolean {
  if (typeof value !== "boolean") {
    throw new Error(`${path} 必须是布尔值`);
  }
  return value;
}

function optionalNumber(value: unknown, path: string): number | undefined {
  return value === undefined ? undefined : number(value, path);
}

function optionalString(value: unknown, path: string): string | undefined {
  return value === undefined ? undefined : string(value, path);
}

function properties(value: unknown, path: string): Record<string, unknown> {
  return record(value, path);
}

function parseFloor(value: unknown, index: number): UiMapFloor {
  const path = `floors[${index}]`;
  const item = record(value, path);
  return {
    code: string(item.code, `${path}.code`),
    name: string(item.name, `${path}.name`),
    elevation: number(item.elevation, `${path}.elevation`)
  };
}

function parseWaypoint(value: unknown, index: number): UiMapWaypoint {
  const path = `waypoints[${index}]`;
  const item = record(value, path);
  return {
    code: string(item.code, `${path}.code`),
    floorCode: string(item.floorCode, `${path}.floorCode`),
    nodeId: string(item.nodeId, `${path}.nodeId`),
    projectedX: number(item.projectedX, `${path}.projectedX`),
    projectedY: number(item.projectedY, `${path}.projectedY`),
    properties: properties(item.properties, `${path}.properties`),
    rmfWaypointName: string(item.rmfWaypointName, `${path}.rmfWaypointName`),
    type: string(item.type, `${path}.type`),
    x: number(item.x, `${path}.x`),
    y: number(item.y, `${path}.y`),
    yaw: number(item.yaw, `${path}.yaw`)
  };
}

function parseSourceLane(value: unknown, index: number): UiMapSourceLane {
  const path = `sourceLanes[${index}]`;
  const item = record(value, path);
  const direction = string(item.direction, `${path}.direction`);
  if (direction !== "ONE_WAY" && direction !== "TWO_WAY") {
    throw new Error(`${path}.direction 不是受支持的方向`);
  }
  const lane: UiMapSourceLane = {
    direction,
    from: string(item.from, `${path}.from`),
    length: number(item.length, `${path}.length`),
    properties: properties(item.properties, `${path}.properties`),
    to: string(item.to, `${path}.to`),
    type: string(item.type, `${path}.type`),
    vdaEdgeId: string(item.vdaEdgeId, `${path}.vdaEdgeId`)
  };
  const reverseVdaEdgeId = optionalString(
    item.reverseVdaEdgeId,
    `${path}.reverseVdaEdgeId`
  );
  const speedLimit = optionalNumber(item.speedLimit, `${path}.speedLimit`);
  if (reverseVdaEdgeId !== undefined) lane.reverseVdaEdgeId = reverseVdaEdgeId;
  if (speedLimit !== undefined) lane.speedLimit = speedLimit;
  return lane;
}

function parseDirectedLane(value: unknown, index: number): UiMapDirectedLane {
  const path = `directedLanes[${index}]`;
  const item = record(value, path);
  const lane: UiMapDirectedLane = {
    edgeId: string(item.edgeId, `${path}.edgeId`),
    from: string(item.from, `${path}.from`),
    rmfLaneName: string(item.rmfLaneName, `${path}.rmfLaneName`),
    to: string(item.to, `${path}.to`),
    type: string(item.type, `${path}.type`)
  };
  const speedLimit = optionalNumber(item.speedLimit, `${path}.speedLimit`);
  if (speedLimit !== undefined) lane.speedLimit = speedLimit;
  return lane;
}

function parseLocation(value: unknown, index: number): UiMapLocation {
  const path = `locations[${index}]`;
  const item = record(value, path);
  return {
    code: string(item.code, `${path}.code`),
    enabled: boolean(item.enabled, `${path}.enabled`),
    name: string(item.name, `${path}.name`),
    properties: properties(item.properties, `${path}.properties`),
    type: string(item.type, `${path}.type`),
    waypointCode: string(item.waypointCode, `${path}.waypointCode`)
  };
}

function assertUnique(values: string[], path: string): void {
  const seen = new Set<string>();
  for (const value of values) {
    if (seen.has(value)) throw new Error(`${path} 包含重复标识 ${value}`);
    seen.add(value);
  }
}

function assertMapReferences(map: UiMap): void {
  assertUnique(map.floors.map((floor) => floor.code), "floors");
  assertUnique(map.waypoints.map((waypoint) => waypoint.code), "waypoints");
  assertUnique(map.sourceLanes.map((lane) => lane.vdaEdgeId), "sourceLanes");
  assertUnique(map.directedLanes.map((lane) => lane.edgeId), "directedLanes");
  assertUnique(map.locations.map((location) => location.code), "locations");

  const floors = new Set(map.floors.map((floor) => floor.code));
  const waypoints = new Set(map.waypoints.map((waypoint) => waypoint.code));
  for (const waypoint of map.waypoints) {
    if (!floors.has(waypoint.floorCode)) {
      throw new Error(`waypoint ${waypoint.code} 引用了未知楼层 ${waypoint.floorCode}`);
    }
  }
  for (const lane of [...map.sourceLanes, ...map.directedLanes]) {
    if (!waypoints.has(lane.from) || !waypoints.has(lane.to)) {
      throw new Error(`lane ${"vdaEdgeId" in lane ? lane.vdaEdgeId : lane.edgeId} 引用了未知 waypoint`);
    }
  }
  for (const location of map.locations) {
    if (!waypoints.has(location.waypointCode)) {
      throw new Error(`location ${location.code} 引用了未知 waypoint ${location.waypointCode}`);
    }
  }
}

export function parseUiMap(value: unknown): UiMap {
  const root = record(value, "ui-map");
  const schemaVersion = string(root.schemaVersion, "schemaVersion");
  if (schemaVersion !== "mhs.ui-map/v1") {
    throw new Error(`不支持 ui-map schema ${schemaVersion}`);
  }
  const compilerVersion = string(root.compilerVersion, "compilerVersion");
  if (compilerVersion !== "mhs-map-compiler/0.2.0") {
    throw new Error(`不支持 compiler ${compilerVersion}`);
  }
  const siteValue = record(root.site, "site");
  const sourceSha256 = string(root.sourceSha256, "sourceSha256");
  if (!SHA256_PATTERN.test(sourceSha256)) {
    throw new Error("sourceSha256 必须是 64 位小写十六进制");
  }
  const map: UiMap = {
    compilerVersion,
    directedLanes: array(root.directedLanes, "directedLanes").map(parseDirectedLane),
    floors: array(root.floors, "floors").map(parseFloor),
    locations: array(root.locations, "locations").map(parseLocation),
    mapVersion: string(root.mapVersion, "mapVersion"),
    schemaVersion,
    site: {
      code: string(siteValue.code, "site.code"),
      name: string(siteValue.name, "site.name"),
      timezone: string(siteValue.timezone, "site.timezone")
    },
    sourceLanes: array(root.sourceLanes, "sourceLanes").map(parseSourceLane),
    sourceSha256,
    waypoints: array(root.waypoints, "waypoints").map(parseWaypoint)
  };
  if (map.floors.length === 0 || map.waypoints.length === 0) {
    throw new Error("ui-map 必须至少包含一个楼层和一个 waypoint");
  }
  assertMapReferences(map);
  return map;
}

export function parseRuntimeIdentity(value: unknown): RuntimeMapIdentity {
  const runtime = record(value, "runtime");
  const status = string(runtime.status, "runtime.status");
  if (status !== "PUBLISHED" && status !== "ARCHIVED") {
    throw new Error(`runtime.status 必须是 PUBLISHED 或 ARCHIVED，实际为 ${status}`);
  }
  const sourceSha256 = string(runtime.sourceSha256, "runtime.sourceSha256");
  const manifestSha256 = string(runtime.manifestSha256, "runtime.manifestSha256");
  if (!SHA256_PATTERN.test(sourceSha256) || !SHA256_PATTERN.test(manifestSha256)) {
    throw new Error("runtime map SHA-256 identity 非法");
  }
  const activationGeneration = number(
    runtime.activationGeneration,
    "runtime.activationGeneration"
  );
  if (!Number.isSafeInteger(activationGeneration) || activationGeneration < 1) {
    throw new Error("runtime.activationGeneration 必须是正整数");
  }
  return {
    mapVersionId: string(runtime.mapVersionId, "runtime.mapVersionId"),
    siteCode: string(runtime.siteCode, "runtime.siteCode"),
    mapVersion: string(runtime.mapVersion, "runtime.mapVersion"),
    status,
    sourceSha256,
    manifestSha256,
    compilerVersion: string(runtime.compilerVersion, "runtime.compilerVersion"),
    activationGeneration
  };
}

export function assertRuntimeMatchesMap(
  runtime: RuntimeMapIdentity,
  map: UiMap
): void {
  const mismatches = [
    ["siteCode", runtime.siteCode, map.site.code],
    ["mapVersion", runtime.mapVersion, map.mapVersion],
    ["sourceSha256", runtime.sourceSha256, map.sourceSha256],
    ["compilerVersion", runtime.compilerVersion, map.compilerVersion]
  ].filter(([, runtimeValue, artifactValue]) => runtimeValue !== artifactValue);
  if (mismatches.length > 0) {
    throw new Error(
      `runtime 与 ui-map identity 不一致：${mismatches.map(([field]) => field).join(", ")}`
    );
  }
}

export function unwrapApiData(value: unknown): unknown {
  const response = record(value, "API response");
  if (response.success !== true) {
    const error = isRecord(response.error) ? response.error : null;
    throw new Error(
      typeof error?.message === "string" ? error.message : "地图 API 返回失败响应"
    );
  }
  if (
    !("data" in response) ||
    response.error !== null ||
    typeof response.requestId !== "string" ||
    response.requestId.length === 0
  ) {
    throw new Error("地图 API 响应缺少 success/data/error/requestId envelope");
  }
  return response.data;
}

export function isRuntimeUiMapPayload(
  value: unknown
): value is Record<"runtime" | "uiMap", unknown> {
  return isRecord(value) && "runtime" in value && "uiMap" in value;
}
