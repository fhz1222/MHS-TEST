import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import {
  applyStructuredCommand,
  openStructuredSession,
  rebaseStructuredSession,
  redoStructuredCommand,
  structuredDocumentToTopology,
  undoStructuredCommand
} from "./structuredMapEdits";
import { STRUCTURED_HISTORY_LIMIT } from "./structuredDraftTypes";

const fixtureUrl = new URL(
  "../../../../examples/maps/mvp-simple-map.json",
  import.meta.url
);

function fixture(): string {
  return readFileSync(fixtureUrl, "utf8");
}

function session(source = fixture()) {
  return openStructuredSession(source, source, 7, "a".repeat(64));
}

describe("structured source-first edit session", () => {
  it("opens without changing entry bytes and rebases only from canonical source", () => {
    const original = fixture();
    const opened = openStructuredSession(original, `\n${original}`, 7);
    expect(opened.currentSourceText).toBe(`\n${original}`);
    expect(opened.past).toEqual([]);
    expect(opened.pathIndex).toEqual({});

    const rebased = rebaseStructuredSession(opened, original, original, 8, "b".repeat(64));
    expect(rebased.validatedRevision).toBe(8);
    expect(rebased.sourceSha256).toBe("b".repeat(64));
    expect(rebased.past).toEqual([]);
  });

  it("renames waypoint and floor identities without losing references", () => {
    let current = session();
    const floor = current.document.floors.find((value) => value.code === "F1")!;
    const parking = current.document.waypoints.find(
      (value) => value.code === "PARK-01"
    )!;
    const floorResult = applyStructuredCommand(current, {
      kind: "floor.update",
      editorId: floor.editorId,
      patch: { code: "LEVEL-A" }
    });
    expect(floorResult.sourceText).toContain('"floorCode":"LEVEL-A"');
    current = floorResult.session;

    const waypointResult = applyStructuredCommand(current, {
      kind: "waypoint.update",
      editorId: parking.editorId,
      patch: { code: "PARK-RENAMED" }
    });
    expect(waypointResult.sourceText).toContain('"from":"PARK-RENAMED"');
    expect(waypointResult.session.document.waypoints.find(
      (value) => value.editorId === parking.editorId
    )?.code).toBe("PARK-RENAMED");
  });

  it("rejects deleting referenced entities and preserves the previous session", () => {
    const current = session();
    const floor = current.document.floors[0]!;
    const waypoint = current.document.waypoints[0]!;

    const floorDelete = applyStructuredCommand(current, {
      kind: "floor.delete",
      editorId: floor.editorId
    });
    const waypointDelete = applyStructuredCommand(current, {
      kind: "waypoint.delete",
      editorId: waypoint.editorId
    });

    expect(floorDelete.sourceText).toBeNull();
    expect(floorDelete.session.document).toBe(current.document);
    expect(floorDelete.session.error).toMatch(/引用/);
    expect(waypointDelete.sourceText).toBeNull();
    expect(waypointDelete.session.error).toMatch(/lane.*location.*引用/);
  });

  it("atomically switches lane direction and manages reverse identities", () => {
    let current = session();
    const lane = current.document.lanes[0]!;
    let result = applyStructuredCommand(current, {
      kind: "lane.update",
      editorId: lane.editorId,
      patch: { direction: "ONE_WAY" }
    });
    expect(result.session.document.lanes[0]?.reverseVdaEdgeId).toBeNull();
    expect(result.sourceText).not.toContain(lane.reverseVdaEdgeId!);

    current = result.session;
    result = applyStructuredCommand(current, {
      kind: "lane.update",
      editorId: lane.editorId,
      patch: { direction: "TWO_WAY" }
    });
    expect(result.session.document.lanes[0]?.reverseVdaEdgeId).toMatch(/^E-/);
    expect(result.session.document.lanes[0]?.reverseRmfLaneName).toMatch(/_to_/);
  });

  it("recalculates lane length only through the explicit command", () => {
    let current = session();
    const lane = current.document.lanes[0]!;
    const to = current.document.waypoints.find(
      (waypoint) => waypoint.editorId === lane.toId
    )!;
    const originalLength = lane.length.value;
    current = applyStructuredCommand(current, {
      kind: "waypoint.update",
      editorId: to.editorId,
      patch: { x: to.x.value + 3 }
    }).session;
    expect(current.document.lanes[0]?.length.value).toBe(originalLength);

    current = applyStructuredCommand(current, {
      kind: "lane.recalculate-length",
      editorId: lane.editorId
    }).session;
    expect(current.document.lanes[0]?.length.value).not.toBe(originalLength);
  });

  it("supports CRUD while preserving opaque properties", () => {
    const rawProperties = '{"unsafe":9007199254740993}';
    let current = session(
      fixture().replace('"properties": {}', `"properties": ${rawProperties}`)
    );
    const floor = current.document.floors[0]!;
    let result = applyStructuredCommand(current, { kind: "floor.add" });
    expect(result.sourceText).toContain(rawProperties);
    current = result.session;

    result = applyStructuredCommand(current, {
      kind: "waypoint.add",
      floorId: floor.editorId,
      x: 22.123456,
      y: 8
    });
    expect(result.session.document.waypoints.at(-1)?.x.raw).toBe("22.1235");
    current = result.session;
    const added = current.document.waypoints.at(-1)!;

    result = applyStructuredCommand(current, {
      kind: "location.add",
      waypointId: added.editorId
    });
    expect(result.session.document.locations.at(-1)?.waypointId).toBe(added.editorId);
  });

  it("undoes to exact entry text, redoes, clears redo on a branch, and caps history", () => {
    const original = `\n${fixture()}`;
    let current = openStructuredSession(fixture(), original, 0);
    const floorId = current.document.floors[0]!.editorId;
    let result = applyStructuredCommand(current, {
      kind: "floor.update",
      editorId: floorId,
      patch: { name: "first" }
    });
    const firstSource = result.sourceText!;
    current = result.session;

    result = undoStructuredCommand(current);
    expect(result.sourceText).toBe(original);
    expect(result.session.sourceSha256).toBe("");
    expect(result.session.validatedRevision).toBe(-1);
    current = result.session;
    result = redoStructuredCommand(current);
    expect(result.sourceText).toBe(firstSource);
    current = result.session;
    current = undoStructuredCommand(current).session;
    current = applyStructuredCommand(current, {
      kind: "floor.update",
      editorId: floorId,
      patch: { name: "branch" }
    }).session;
    expect(current.future).toEqual([]);

    for (let index = 0; index < STRUCTURED_HISTORY_LIMIT + 5; index += 1) {
      current = applyStructuredCommand(current, {
        kind: "floor.update",
        editorId: floorId,
        patch: { name: `history-${index}` }
      }).session;
    }
    expect(current.past).toHaveLength(STRUCTURED_HISTORY_LIMIT);
  });

  it("builds a local source topology without compiler projection", () => {
    const topology = structuredDocumentToTopology(session().document);
    expect(topology.sourceKind).toBe("SOURCE_DRAFT");
    expect(topology.coordinateFrame).toBe("FLOOR_SOURCE");
    expect(topology.waypoints[0]).not.toHaveProperty("projectedPosition");
  });
});
