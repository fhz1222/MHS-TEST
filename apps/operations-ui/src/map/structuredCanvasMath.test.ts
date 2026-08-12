import { describe, expect, it } from "vitest";
import {
  buildStructuredCanvasFloorScene,
  clientPointToStructuredCanvas,
  createStructuredCanvasViewport,
  DEFAULT_STRUCTURED_CANVAS_OBJECT_BUDGET,
  evaluateStructuredCanvasObjectBudget,
  roundStructuredCanvasCoordinate
} from "./structuredCanvasMath";

describe("Source-only structured canvas math", () => {
  it("round-trips source and SVG coordinates while keeping positive y upward", () => {
    const viewport = createStructuredCanvasViewport(
      [
        { x: -2.5, y: 4 },
        { x: 7.5, y: 14 }
      ],
      920,
      560,
      76
    );

    for (const source of [
      { x: -2.5, y: 4 },
      { x: 7.5, y: 14 },
      { x: 1.25, y: 8.75 }
    ]) {
      const roundTrip = viewport.sourcePointFor(viewport.pointFor(source));
      expect(roundTrip.x).toBeCloseTo(source.x, 10);
      expect(roundTrip.y).toBeCloseTo(source.y, 10);
    }
    expect(viewport.pointFor({ x: 0, y: 14 }).y).toBeLessThan(
      viewport.pointFor({ x: 0, y: 4 }).y
    );
  });

  it("keeps an empty or single-point floor finite and centered", () => {
    const empty = createStructuredCanvasViewport([], 920, 560, 76);
    const single = createStructuredCanvasViewport(
      [{ x: 125, y: -40 }],
      920,
      560,
      76
    );

    expect(empty.pointFor({ x: 0, y: 0 })).toEqual({ x: 460, y: 280 });
    expect(empty.sourcePointFor({ x: 460, y: 280 })).toEqual({ x: 0, y: 0 });
    expect(single.pointFor({ x: 125, y: -40 })).toEqual({ x: 460, y: 280 });
    expect(single.scale).toBeGreaterThan(0);
  });

  it("maps browser client coordinates through SVG letterboxing", () => {
    const topLeft = clientPointToStructuredCanvas(
      { x: 200, y: 100 },
      { left: 100, top: 100, width: 1_120, height: 560 },
      920,
      560
    );
    const bottomRight = clientPointToStructuredCanvas(
      { x: 1_120, y: 660 },
      { left: 100, top: 100, width: 1_120, height: 560 },
      920,
      560
    );

    expect(topLeft.x).toBeCloseTo(0, 10);
    expect(topLeft.y).toBeCloseTo(0, 10);
    expect(bottomRight.x).toBeCloseTo(920, 10);
    expect(bottomRight.y).toBeCloseTo(560, 10);
  });

  it("commits source coordinates with at most four decimals and no negative zero", () => {
    expect(roundStructuredCanvasCoordinate(1.23456)).toBe(1.2346);
    expect(roundStructuredCanvasCoordinate(-4.32106)).toBe(-4.3211);
    expect(roundStructuredCanvasCoordinate(-0.00001)).toBe(0);
    expect(() => roundStructuredCanvasCoordinate(Number.NaN)).toThrow(/finite/);
  });
});

describe("Source-only structured canvas scene and budget", () => {
  const waypoints = [
    { editorId: "wp-a", floorId: "floor-1", x: 0, y: 0 },
    { editorId: "wp-b", floorId: "floor-1", x: 5, y: 0 },
    { editorId: "wp-c", floorId: "floor-2", x: 5, y: 0 }
  ];
  const lanes = [
    { editorId: "lane-floor-1", fromId: "wp-a", toId: "wp-b" },
    { editorId: "lane-cross-floor", fromId: "wp-b", toId: "wp-c" },
    { editorId: "lane-dangling", fromId: "wp-a", toId: "missing" }
  ];
  const locations = [
    { editorId: "location-floor-1", waypointId: "wp-b" },
    { editorId: "location-floor-2", waypointId: "wp-c" },
    { editorId: "location-dangling", waypointId: "missing" }
  ];

  it("shows only entities wholly belonging to the selected floor", () => {
    const scene = buildStructuredCanvasFloorScene(
      "floor-1",
      waypoints,
      lanes,
      locations
    );

    expect(scene.waypoints.map(({ editorId }) => editorId)).toEqual([
      "wp-a",
      "wp-b"
    ]);
    expect(scene.lanes.map(({ editorId }) => editorId)).toEqual([
      "lane-floor-1"
    ]);
    expect(scene.portals.map(({ lane }) => lane.editorId)).toEqual([
      "lane-cross-floor"
    ]);
    expect(scene.portals[0]?.localWaypoint.editorId).toBe("wp-b");
    expect(scene.portals[0]?.remoteWaypoint.editorId).toBe("wp-c");
    expect(scene.skippedLaneCount).toBe(1);
    expect(scene.locations.map(({ editorId }) => editorId)).toEqual([
      "location-floor-1"
    ]);
    expect(scene.waypointById.has("wp-c")).toBe(false);
  });

  it("allows the exact object budget and fails closed above it", () => {
    expect(
      evaluateStructuredCanvasObjectBudget(
        { waypoints: 2, lanes: 2, locations: 1 },
        5
      )
    ).toEqual({ count: 5, limit: 5, exceeded: false });
    expect(
      evaluateStructuredCanvasObjectBudget(
        { waypoints: 2, lanes: 2, locations: 2 },
        5
      ).exceeded
    ).toBe(true);
    expect(DEFAULT_STRUCTURED_CANVAS_OBJECT_BUDGET).toBe(5_000);
    expect(() =>
      evaluateStructuredCanvasObjectBudget(
        { waypoints: -1, lanes: 0, locations: 0 },
        5
      )
    ).toThrow(/safe positive integers/);
  });
});
