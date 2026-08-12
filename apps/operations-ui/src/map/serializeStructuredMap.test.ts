import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { parseStructuredMap } from "./parseStructuredMap";
import {
  selectionForStructuredIssuePath,
  serializeStructuredMap
} from "./serializeStructuredMap";

const fixtureUrl = new URL(
  "../../../../examples/maps/mvp-simple-map.json",
  import.meta.url
);

function fixture(): string {
  return readFileSync(fixtureUrl, "utf8");
}

describe("structured working source serializer", () => {
  it("serializes a complete source without reconstructing opaque properties", () => {
    const rawProperties =
      '{"unsafe":9007199254740993,"nested":{"2":"two","10":"ten"}}';
    const parsed = parseStructuredMap(
      fixture().replace('"properties": {}', `"properties": ${rawProperties}`)
    );
    parsed.document.site.name = 'A "quoted" Site\n二号';

    const serialized = serializeStructuredMap(parsed.document);

    expect(serialized.workingSource).toContain(`"properties":${rawProperties}`);
    expect(serialized.workingSource).toContain('"name":"A \\"quoted\\" Site\\n二号"');
    expect(parseStructuredMap(serialized.workingSource).document.site.name).toBe(
      'A "quoted" Site\n二号'
    );
  });

  it("emits references from editor IDs and builds a stable issue path index", () => {
    const document = parseStructuredMap(fixture()).document;
    const floor = document.floors[0]!;
    const waypoint = document.waypoints[0]!;
    floor.code = "RENAMED-FLOOR";
    waypoint.code = "RENAMED-WAYPOINT";

    const serialized = serializeStructuredMap(document);
    const reparsed = parseStructuredMap(serialized.workingSource).document;

    expect(reparsed.waypoints[0]?.floorId).toBe(reparsed.floors[0]?.editorId);
    expect(serialized.workingSource).toContain('"floorCode":"RENAMED-FLOOR"');
    expect(serialized.workingSource).toContain('"from":"RENAMED-WAYPOINT"');
    expect(
      selectionForStructuredIssuePath(
        serialized.pathIndex,
        "/waypoints/0/x/detail"
      )
    ).toEqual({ kind: "waypoint", editorId: waypoint.editorId });
  });

  it("fails closed when a raw properties fragment is not one complete object", () => {
    const document = parseStructuredMap(fixture()).document;
    document.waypoints[0]!.properties.raw = '{},"injected":true';
    expect(() => serializeStructuredMap(document)).toThrow(/properties 非法/);
  });
});
