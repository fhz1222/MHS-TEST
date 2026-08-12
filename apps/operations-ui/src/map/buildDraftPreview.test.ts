import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { buildDraftPreview } from "./buildDraftPreview";

const fixtureUrl = new URL(
  "../../../../examples/maps/mvp-simple-map.json",
  import.meta.url
);

function sourceFixture(): Record<string, unknown> {
  return JSON.parse(readFileSync(fixtureUrl, "utf8")) as Record<string, unknown>;
}

describe("source-first draft preview", () => {
  it("keeps a validated mhs.map/v1 source as a source topology model", () => {
    const preview = buildDraftPreview(
      JSON.stringify(sourceFixture()),
      "b".repeat(64)
    );

    expect(preview.schemaVersion).toBe("mhs.map/v1");
    expect(preview.topology.sourceKind).toBe("SOURCE_DRAFT");
    expect(preview.topology.schemaVersion).toBe("mhs.map/v1");
    expect(preview.topology.coordinateFrame).toBe("FLOOR_SOURCE");
    expect(preview.topology.floors).toHaveLength(2);
    expect(preview.topology.waypoints).toHaveLength(6);
    expect(preview.topology.lanes).toHaveLength(5);
    expect(preview.topology.locations).toHaveLength(3);
    expect(preview).not.toHaveProperty("directedLanes");
  });

  it("uses each floor's source coordinates without inventing projection fields", () => {
    const source = sourceFixture();
    const floors = source.floors as Array<Record<string, unknown>>;
    const waypoints = source.waypoints as Array<Record<string, unknown>>;
    floors[1]!.elevation = 75;
    const drop = waypoints.find((item) => item.code === "DROP-01")!;
    drop.x = 125;
    drop.y = -40;

    const preview = buildDraftPreview(JSON.stringify(source), "e".repeat(64));
    const displayDrop = preview.topology.waypoints.find(
      (item) => item.code === "DROP-01"
    )!;

    expect(displayDrop.displayPosition).toEqual({ x: 125, y: -40 });
    expect(displayDrop.sourcePosition).toEqual({ x: 125, y: -40 });
    expect(displayDrop).not.toHaveProperty("projectedPosition");
    expect(JSON.stringify(preview)).not.toContain("projectedX");
    expect(JSON.stringify(preview)).not.toContain("projectedY");
    expect(JSON.stringify(preview)).not.toContain("mhs.ui-map/v1");
  });

  it("uses only source identity and never an ACTIVE runtime identity", () => {
    const source = sourceFixture();
    const site = source.site as Record<string, unknown>;
    const version = source.mapVersion as Record<string, unknown>;
    site.code = "SOURCE_ONLY_SITE";
    version.version = "draft-2030";

    const preview = buildDraftPreview(JSON.stringify(source), "c".repeat(64));

    expect(preview.site.code).toBe("SOURCE_ONLY_SITE");
    expect(preview.mapVersion).toBe("draft-2030");
    expect(preview.sourceSha256).toBe("c".repeat(64));
  });

  it("rejects canonical source that cannot form a source preview", () => {
    const source = sourceFixture();
    const lanes = source.lanes as Array<Record<string, unknown>>;
    delete lanes[0]?.reverseRmfLaneName;
    expect(() =>
      buildDraftPreview(JSON.stringify(source), "d".repeat(64))
    ).toThrow(/reverseRmfLaneName/);
  });
});
