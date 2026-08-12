import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { buildMapScene, createMapViewport } from "./buildMapScene";
import {
  assertRuntimeMatchesMap,
  parseRuntimeIdentity,
  parseUiMap
} from "./parseUiMap";
import { adaptUiMapTopology } from "./mapTopology";
import type { ActiveTopologyWaypoint } from "./mapTopology";
import type { UiMap } from "./types";

const fixtureUrl = new URL(
  "../../../../examples/maps/compiled/mvp-simple/ui-map.json",
  import.meta.url
);

function canonicalPayload(): unknown {
  return JSON.parse(readFileSync(fixtureUrl, "utf8"));
}

function canonicalMap(): UiMap {
  return parseUiMap(canonicalPayload());
}

function waypoint(code: string, x: number, y: number): ActiveTopologyWaypoint {
  const position = { x, y };
  return {
    code,
    displayPosition: position,
    floorCode: "F1",
    projectedPosition: position,
    properties: {},
    rmfWaypointName: code,
    sourcePosition: position,
    type: "NORMAL",
    vdaNodeId: `N-${code}`,
    yaw: 0
  };
}

describe("compiler 0.2 ui-map scene", () => {
  it("keeps the canonical artifact counts", () => {
    const map = canonicalMap();
    expect(map.floors).toHaveLength(2);
    expect(map.waypoints).toHaveLength(6);
    expect(map.sourceLanes).toHaveLength(5);
    expect(map.directedLanes).toHaveLength(10);
    expect(map.locations).toHaveLength(3);
  });

  it("builds F1 physical topology and separates the lift portal", () => {
    const scene = buildMapScene(adaptUiMapTopology(canonicalMap()), "F1");
    expect(scene.waypoints).toHaveLength(4);
    expect(scene.lanes).toHaveLength(3);
    expect(scene.locations).toHaveLength(2);
    expect(scene.portals).toHaveLength(1);
    expect(scene.portals[0]?.remoteFloorCode).toBe("F2");
    expect(scene.lanes.every((lane) => lane.type !== "LIFT")).toBe(true);
  });

  it("builds F2 physical topology without counting the cross-floor lane", () => {
    const scene = buildMapScene(adaptUiMapTopology(canonicalMap()), "F2");
    expect(scene.waypoints).toHaveLength(2);
    expect(scene.lanes).toHaveLength(1);
    expect(scene.locations).toHaveLength(1);
    expect(scene.portals).toHaveLength(1);
    expect(scene.portals[0]?.remoteFloorCode).toBe("F1");
  });

  it("keeps a zero y-span viewport finite and centered", () => {
    const points = [waypoint("A", 0, 0), waypoint("B", 5, 0)];
    const viewport = createMapViewport(points, 920, 560, 76);
    const projected = points.map(viewport.pointFor);
    expect(viewport.scale).toBeGreaterThan(0);
    expect(projected.every(({ x, y }) => Number.isFinite(x) && Number.isFinite(y))).toBe(true);
    expect(projected[0]?.y).toBe(280);
    expect(projected[1]?.y).toBe(280);
  });

  it("adapts ACTIVE ui-map using compiler-projected display coordinates", () => {
    const map = canonicalMap();
    const topology = adaptUiMapTopology(map);
    const activeWaypoint = map.waypoints.find(
      (item) => item.code === "DROP-01"
    )!;
    const displayWaypoint = topology.waypoints.find(
      (item) => item.code === "DROP-01"
    )!;

    expect(topology.sourceKind).toBe("ACTIVE_UI_MAP");
    expect(topology.schemaVersion).toBe("mhs.ui-map/v1");
    expect(topology.coordinateFrame).toBe("COMPILER_PROJECTED");
    expect(displayWaypoint.displayPosition).toEqual({
      x: activeWaypoint.projectedX,
      y: activeWaypoint.projectedY
    });
    expect(displayWaypoint.sourcePosition).toEqual({
      x: activeWaypoint.x,
      y: activeWaypoint.y
    });
  });
});

describe("compiler 0.2 ui-map parser", () => {
  it("rejects an unsupported schema", () => {
    const payload = canonicalPayload() as Record<string, unknown>;
    payload.schemaVersion = "mhs.ui-map/v2";
    expect(() => parseUiMap(payload)).toThrow(/schema/);
  });

  it("rejects duplicate identities", () => {
    const payload = canonicalPayload() as { waypoints: unknown[] };
    payload.waypoints.push(structuredClone(payload.waypoints[0]));
    expect(() => parseUiMap(payload)).toThrow(/重复标识/);
  });

  it("rejects dangling lane references", () => {
    const payload = canonicalPayload() as {
      sourceLanes: Array<Record<string, unknown>>;
    };
    payload.sourceLanes[0]!.to = "MISSING-WAYPOINT";
    expect(() => parseUiMap(payload)).toThrow(/未知 waypoint/);
  });

  it("accepts an archived catalog version selected by the ACTIVE pointer", () => {
    const map = canonicalMap();
    expect(
      parseRuntimeIdentity({
        mapVersionId: "map-version-1",
        siteCode: map.site.code,
        mapVersion: map.mapVersion,
        status: "ARCHIVED",
        sourceSha256: map.sourceSha256,
        manifestSha256: "a".repeat(64),
        compilerVersion: map.compilerVersion,
        activationGeneration: 1
      }).status
    ).toBe("ARCHIVED");
  });

  it("rejects a non-runnable runtime catalog status", () => {
    const map = canonicalMap();
    expect(() =>
      parseRuntimeIdentity({
        mapVersionId: "map-version-1",
        siteCode: map.site.code,
        mapVersion: map.mapVersion,
        status: "VALIDATED",
        sourceSha256: map.sourceSha256,
        manifestSha256: "a".repeat(64),
        compilerVersion: map.compilerVersion,
        activationGeneration: 1
      })
    ).toThrow(/PUBLISHED.*ARCHIVED/);
  });

  it("rejects runtime and ui-map identity drift", () => {
    const map = canonicalMap();
    const runtime = parseRuntimeIdentity({
      mapVersionId: "map-version-1",
      siteCode: map.site.code,
      mapVersion: "different-version",
      status: "PUBLISHED",
      sourceSha256: map.sourceSha256,
      manifestSha256: "a".repeat(64),
      compilerVersion: map.compilerVersion,
      activationGeneration: 1
    });
    expect(() => assertRuntimeMatchesMap(runtime, map)).toThrow(/mapVersion/);
  });
});
