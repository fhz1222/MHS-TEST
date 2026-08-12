import type { MapDraftPreview } from "./draftTypes";
import {
  assertTopologyReferences,
  type SourceDraftTopology,
  type SourceTopologyWaypoint,
  type TopologyLane
} from "./mapTopology";

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function record(value: unknown, path: string): Record<string, unknown> {
  if (!isRecord(value)) throw new Error(`${path} 必须是对象`);
  return value;
}

function array(value: unknown, path: string): unknown[] {
  if (!Array.isArray(value)) throw new Error(`${path} 必须是数组`);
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
  if (typeof value !== "boolean") throw new Error(`${path} 必须是布尔值`);
  return value;
}

function properties(value: unknown, path: string): Record<string, unknown> {
  return record(value, path);
}

function optionalNumber(value: unknown, path: string): number | undefined {
  return value === undefined ? undefined : number(value, path);
}

export function buildDraftPreview(
  canonicalSource: string,
  sourceSha256: string
): MapDraftPreview {
  let parsed: unknown;
  try {
    parsed = JSON.parse(canonicalSource);
  } catch {
    throw new Error("服务端 canonicalSource 不是合法 JSON");
  }
  const root = record(parsed, "canonicalSource");
  const schemaVersion = string(root.schemaVersion, "schemaVersion");
  if (schemaVersion !== "mhs.map/v1") {
    throw new Error("canonicalSource schema 必须是 mhs.map/v1");
  }
  const site = record(root.site, "site");
  const mapVersion = record(root.mapVersion, "mapVersion");

  const floors = array(root.floors, "floors").map((value, index) => {
    const path = `floors[${index}]`;
    const floor = record(value, path);
    return {
      code: string(floor.code, `${path}.code`),
      name: string(floor.name, `${path}.name`),
      elevation: number(floor.elevation, `${path}.elevation`)
    };
  });

  const waypoints: SourceTopologyWaypoint[] = array(
    root.waypoints,
    "waypoints"
  ).map((value, index) => {
    const path = `waypoints[${index}]`;
    const waypoint = record(value, path);
    const sourcePosition = {
      x: number(waypoint.x, `${path}.x`),
      y: number(waypoint.y, `${path}.y`)
    };
    return {
      code: string(waypoint.code, `${path}.code`),
      displayPosition: sourcePosition,
      floorCode: string(waypoint.floorCode, `${path}.floorCode`),
      properties: properties(waypoint.properties, `${path}.properties`),
      rmfWaypointName: string(
        waypoint.rmfWaypointName,
        `${path}.rmfWaypointName`
      ),
      sourcePosition,
      type: string(waypoint.type, `${path}.type`),
      vdaNodeId: string(waypoint.vdaNodeId, `${path}.vdaNodeId`),
      yaw: number(waypoint.yaw, `${path}.yaw`)
    };
  });

  const lanes: TopologyLane[] = array(root.lanes, "lanes").map(
    (value, index) => {
      const path = `lanes[${index}]`;
      const lane = record(value, path);
      const direction = string(lane.direction, `${path}.direction`);
      if (direction !== "ONE_WAY" && direction !== "TWO_WAY") {
        throw new Error(`${path}.direction 必须是 ONE_WAY 或 TWO_WAY`);
      }
      const result: TopologyLane = {
        direction,
        from: string(lane.from, `${path}.from`),
        length: number(lane.length, `${path}.length`),
        properties: properties(lane.properties, `${path}.properties`),
        rmfLaneName: string(lane.rmfLaneName, `${path}.rmfLaneName`),
        to: string(lane.to, `${path}.to`),
        type: string(lane.type, `${path}.type`),
        vdaEdgeId: string(lane.vdaEdgeId, `${path}.vdaEdgeId`)
      };
      const speedLimit = optionalNumber(
        lane.speedLimit,
        `${path}.speedLimit`
      );
      if (speedLimit !== undefined) result.speedLimit = speedLimit;
      if (direction === "TWO_WAY") {
        result.reverseVdaEdgeId = string(
          lane.reverseVdaEdgeId,
          `${path}.reverseVdaEdgeId`
        );
        result.reverseRmfLaneName = string(
          lane.reverseRmfLaneName,
          `${path}.reverseRmfLaneName`
        );
      }
      return result;
    }
  );

  const locations = array(root.locations, "locations").map((value, index) => {
    const path = `locations[${index}]`;
    const location = record(value, path);
    return {
      code: string(location.code, `${path}.code`),
      enabled: boolean(location.enabled, `${path}.enabled`),
      name: string(location.name, `${path}.name`),
      properties: properties(location.properties, `${path}.properties`),
      type: string(location.type, `${path}.type`),
      waypointCode: string(
        location.waypointCode,
        `${path}.waypointCode`
      )
    };
  });

  const topology: SourceDraftTopology = {
    coordinateFrame: "FLOOR_SOURCE",
    floors,
    lanes,
    locations,
    schemaVersion,
    sourceKind: "SOURCE_DRAFT",
    waypoints
  };
  assertTopologyReferences(topology);

  return {
    schemaVersion,
    site: {
      code: string(site.code, "site.code"),
      name: string(site.name, "site.name"),
      timezone: string(site.timezone, "site.timezone")
    },
    mapVersion: string(mapVersion.version, "mapVersion.version"),
    mapName: string(mapVersion.name, "mapVersion.name"),
    sourceSha256,
    topology
  };
}
