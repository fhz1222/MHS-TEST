import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { MAP_COMPILER_VERSION, type MapDraftValidation } from "./draftTypes";
import { createMapDraftState, mapDraftReducer } from "./mapDraftState";

const invalidValidation: MapDraftValidation = {
  valid: false,
  issues: [{ code: "INVALID", path: "/", severity: "ERROR", message: "bad" }],
  canonicalSource: null,
  sourceSha256: null,
  compilerVersion: MAP_COMPILER_VERSION
};

const fixtureUrl = new URL(
  "../../../../examples/maps/mvp-simple-map.json",
  import.meta.url
);

function validValidation(canonicalSource: string): MapDraftValidation {
  return {
    valid: true,
    issues: [],
    canonicalSource,
    sourceSha256: "a".repeat(64),
    compilerVersion: MAP_COMPILER_VERSION
  };
}

describe("map draft revision state", () => {
  it("ignores a validation response from an older source revision", () => {
    let state = createMapDraftState("revision-zero");
    state = mapDraftReducer(state, {
      type: "validation-started",
      revision: state.revision
    });
    state = mapDraftReducer(state, { type: "edit", sourceText: "revision-one" });
    const afterEdit = state;
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: invalidValidation,
      preview: null
    });

    expect(state).toBe(afterEdit);
    expect(state.validation).toBeNull();
    expect(state.phase).toBe("idle");
  });

  it("immediately invalidates a completed validation after editing", () => {
    let state = createMapDraftState("base");
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: invalidValidation,
      preview: null
    });
    expect(state.validation).not.toBeNull();

    state = mapDraftReducer(state, { type: "edit", sourceText: "changed" });

    expect(state.validation).toBeNull();
    expect(state.preview).toBeNull();
    expect(state.revision).toBe(1);
  });

  it("imports a clean baseline and reset restores it with a new revision", () => {
    let state = createMapDraftState();
    state = mapDraftReducer(state, { type: "import", sourceText: "imported" });
    expect(state.sourceText).toBe(state.baselineText);
    state = mapDraftReducer(state, { type: "edit", sourceText: "edited" });
    const editedRevision = state.revision;
    state = mapDraftReducer(state, { type: "reset" });

    expect(state.sourceText).toBe("imported");
    expect(state.revision).toBe(editedRevision + 1);
    expect(state.validation).toBeNull();
  });

  it("rebases the exact saved workspace revision onto persisted canonical bytes", () => {
    const rawSource = '{ "schemaVersion": "mhs.map/v1" }';
    const canonicalSource = '{"schemaVersion":"mhs.map/v1"}';
    let state = createMapDraftState(rawSource);
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(canonicalSource),
      preview: null
    });
    const savedRevision = state.revision;
    state = mapDraftReducer(state, {
      type: "persisted-saved",
      revision: savedRevision,
      canonicalSource,
      sourceSha256: "a".repeat(64)
    });
    expect(state.sourceText).toBe(canonicalSource);
    expect(state.baselineText).toBe(canonicalSource);
    expect(state.revision).toBe(savedRevision + 1);
    expect(state.validation?.canonicalSource).toBe(canonicalSource);

    state = mapDraftReducer(state, { type: "edit", sourceText: "newer edit" });
    const afterEdit = state;
    state = mapDraftReducer(state, {
      type: "persisted-saved",
      revision: savedRevision,
      canonicalSource,
      sourceSha256: "a".repeat(64)
    });
    expect(state).toBe(afterEdit);
    expect(state.baselineText).toBe(canonicalSource);
  });

  it("does not allocate another revision when source already equals canonical", () => {
    const canonicalSource = '{"schemaVersion":"mhs.map/v1"}';
    let state = createMapDraftState(canonicalSource);
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(canonicalSource),
      preview: null
    });
    state = mapDraftReducer(state, {
      type: "persisted-saved",
      revision: 0,
      canonicalSource,
      sourceSha256: "a".repeat(64)
    });

    expect(state.revision).toBe(0);
    expect(state.sourceText).toBe(state.baselineText);
  });

  it("loads a verified persisted source as a fresh monotonic workspace epoch", () => {
    const source = readFileSync(fixtureUrl, "utf8");
    let state = createMapDraftState(source);
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(source),
      preview: null
    });
    state = mapDraftReducer(state, { type: "structured-open", revision: 0 });
    const previousRevision = state.revision;

    state = mapDraftReducer(state, {
      type: "persisted-load",
      sourceText: `${source}\n`
    });

    expect(state.revision).toBe(previousRevision + 1);
    expect(state.sourceText).toBe(state.baselineText);
    expect(state.validation).toBeNull();
    expect(state.preview).toBeNull();
    expect(state.structured).toBeNull();
  });

  it("opens structured mode only from the current validated canonical source", () => {
    const source = readFileSync(fixtureUrl, "utf8");
    let state = createMapDraftState(source);
    state = mapDraftReducer(state, { type: "structured-open", revision: 0 });
    expect(state.structured).toBeNull();
    expect(state.structuredError).toMatch(/权威校验/);

    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(source),
      preview: null
    });
    state = mapDraftReducer(state, { type: "structured-open", revision: 0 });

    expect(state.structured?.document.site.code).toBe("SITE_DEMO");
    expect(state.structured?.validatedRevision).toBe(0);
  });

  it("invalidates validation on every structured edit and undo revision", () => {
    const source = readFileSync(fixtureUrl, "utf8");
    let state = createMapDraftState(source);
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(source),
      preview: null
    });
    state = mapDraftReducer(state, { type: "structured-open", revision: 0 });
    state = mapDraftReducer(state, {
      type: "structured-command",
      command: { kind: "metadata.update", patch: { siteName: "Edited Site" } }
    });

    expect(state.revision).toBe(1);
    expect(state.validation).toBeNull();
    expect(state.sourceText).toContain('"name":"Edited Site"');
    expect(state.structured?.past).toHaveLength(1);

    state = mapDraftReducer(state, { type: "structured-undo" });
    expect(state.revision).toBe(2);
    expect(state.sourceText).toBe(source);
    expect(state.validation).toBeNull();
  });

  it("keeps the structured session after invalid validation and rebases after success", () => {
    const source = readFileSync(fixtureUrl, "utf8");
    let state = createMapDraftState(source);
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(source),
      preview: null
    });
    state = mapDraftReducer(state, { type: "structured-open", revision: 0 });
    state = mapDraftReducer(state, {
      type: "structured-command",
      command: { kind: "metadata.update", patch: { mapName: "Working" } }
    });
    const workingSession = state.structured;

    state = mapDraftReducer(state, { type: "validation-started", revision: 1 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 1,
      validation: invalidValidation,
      preview: null
    });
    expect(state.structured).toBe(workingSession);

    state = mapDraftReducer(state, { type: "validation-started", revision: 1 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 1,
      validation: validValidation(state.sourceText),
      preview: null
    });
    expect(state.structured?.past).toEqual([]);
    expect(state.structured?.validatedRevision).toBe(1);
  });

  it("closes the structured session when raw source changes", () => {
    const source = readFileSync(fixtureUrl, "utf8");
    let state = createMapDraftState(source);
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(source),
      preview: null
    });
    state = mapDraftReducer(state, { type: "structured-open", revision: 0 });
    state = mapDraftReducer(state, { type: "edit", sourceText: `${source}\n` });

    expect(state.structured).toBeNull();
    expect(state.validation).toBeNull();
  });

  it("does not remain stuck validating when a rejected edit aborts the request", () => {
    const source = readFileSync(fixtureUrl, "utf8");
    let state = createMapDraftState(source);
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(source),
      preview: null
    });
    state = mapDraftReducer(state, { type: "structured-open", revision: 0 });
    const referencedFloor = state.structured!.document.floors[0]!;
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "structured-command",
      command: { kind: "floor.delete", editorId: referencedFloor.editorId }
    });

    expect(state.phase).toBe("idle");
    expect(state.requestRevision).toBeNull();
    expect(state.revision).toBe(0);
    expect(state.structured?.error).toMatch(/引用/);
  });

  it("applies queued local commands to the latest session instead of dropping one", () => {
    const source = readFileSync(fixtureUrl, "utf8");
    let state = createMapDraftState(source);
    state = mapDraftReducer(state, { type: "validation-started", revision: 0 });
    state = mapDraftReducer(state, {
      type: "validation-completed",
      revision: 0,
      validation: validValidation(source),
      preview: null
    });
    state = mapDraftReducer(state, { type: "structured-open", revision: 0 });
    const first = {
      type: "structured-command" as const,
      command: { kind: "metadata.update" as const, patch: { siteName: "Queued Site" } }
    };
    const second = {
      type: "structured-command" as const,
      command: { kind: "metadata.update" as const, patch: { mapName: "Queued Map" } }
    };

    state = mapDraftReducer(state, first);
    state = mapDraftReducer(state, second);

    expect(state.revision).toBe(2);
    expect(state.structured?.document.site.name).toBe("Queued Site");
    expect(state.structured?.document.mapVersion.name).toBe("Queued Map");
    expect(state.structured?.past).toHaveLength(2);
  });
});
