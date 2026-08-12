import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { assertRawProperties, parseStructuredMap } from "./parseStructuredMap";

const fixtureUrl = new URL(
  "../../../../examples/maps/mvp-simple-map.json",
  import.meta.url
);

function fixture(): string {
  return readFileSync(fixtureUrl, "utf8");
}

describe("lossless canonical mhs.map/v1 parser", () => {
  it("resolves source references to stable editor IDs", () => {
    const parsed = parseStructuredMap(fixture());
    const parking = parsed.document.waypoints.find(
      (waypoint) => waypoint.code === "PARK-01"
    )!;
    const lane = parsed.document.lanes.find(
      (value) => value.vdaEdgeId === "E-PARK-01-PICK-01"
    )!;
    const floor = parsed.document.floors.find((value) => value.code === "F1")!;

    expect(parking.floorId).toBe(floor.editorId);
    expect(lane.fromId).toBe(parking.editorId);
    expect(new Set([
      ...parsed.document.floors,
      ...parsed.document.waypoints,
      ...parsed.document.lanes,
      ...parsed.document.locations
    ].map((entity) => entity.editorId)).size).toBe(16);
  });

  it("preserves opaque properties and numeric tokens exactly", () => {
    const source = fixture()
      .replace(
        '"properties": {}',
        '"properties": {"unsafe":9007199254740993,"2":"two","10":"ten"}'
      )
      .replace('"elevation": 0', '"elevation": 0e0');
    const parsed = parseStructuredMap(source);

    expect(parsed.document.waypoints[0]?.properties.raw).toBe(
      '{"unsafe":9007199254740993,"2":"two","10":"ten"}'
    );
    expect(parsed.document.floors[0]?.elevation).toEqual({ raw: "0e0", value: 0 });
  });

  it("rejects duplicate keys inside opaque properties", () => {
    expect(() => assertRawProperties('{"same":1,"same":2}')).toThrow(
      /properties.*重复/
    );
    const source = fixture().replace(
      '"properties": {}',
      '"properties": {"same":1,"same":2}'
    );
    expect(() => parseStructuredMap(source)).toThrow(/properties.*重复/);
  });

  it("rejects reverse identities on a ONE_WAY source lane", () => {
    const source = fixture()
      .replace('"direction": "TWO_WAY"', '"direction": "ONE_WAY"');
    expect(() => parseStructuredMap(source)).toThrow(/ONE_WAY.*反向/);
  });

  it("fails closed above the local structured object budget", () => {
    const source = JSON.parse(fixture()) as {
      waypoints: Array<Record<string, unknown>>;
    };
    const template = source.waypoints[0]!;
    source.waypoints = Array.from({ length: 1_001 }, (_, index) => ({
      ...template,
      code: `WP-${index}`,
      vdaNodeId: `N-WP-${index}`,
      rmfWaypointName: `WP-${index}`
    }));

    expect(() => parseStructuredMap(JSON.stringify(source))).toThrow(/对象预算/);
  });
});
