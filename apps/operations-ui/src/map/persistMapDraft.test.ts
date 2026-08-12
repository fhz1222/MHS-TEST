import { createHash } from "node:crypto";
import { afterEach, describe, expect, it, vi } from "vitest";
import {
  MAP_VERSIONS_URL,
  MapDraftPersistenceApiError,
  compilePersistedMapDraft,
  createMapDraftPersistenceState,
  listPersistedMapDrafts,
  loadPersistedMapDraftSource,
  mapDraftPersistenceReducer,
  parsePersistedMapDraftCatalogEnvelope,
  parsePersistedMapCompileReceiptEnvelope,
  parsePersistedMapDraftReceiptEnvelope,
  persistMapDraft,
  type PersistedMapDraftReceipt,
  type PersistedMapDraftSource,
  type PersistedMapDraftSummary,
  type PersistedMapCompileReceipt
} from "./persistMapDraft";

const MAP_VERSION_ID = "123e4567-e89b-42d3-a456-426614174000";
const OTHER_MAP_VERSION_ID = "223e4567-e89b-42d3-a456-426614174000";
const LEGACY_MAP_VERSION_ID = "323e4567-e89b-42d3-a456-426614174000";

function sha(value: string): string {
  return createHash("sha256").update(value).digest("hex");
}

function envelope(data: unknown) {
  return {
    success: true,
    data,
    error: null,
    requestId: "req-map-authoring-test"
  };
}

function identity(id = MAP_VERSION_ID) {
  return {
    mapVersionId: id,
    siteCode: "SITE_DEMO",
    mapVersion: "0.2.0",
    mapName: "Persisted draft",
    status: "DRAFT",
    sourceSha256: "a".repeat(64),
    sourceUrl: `${MAP_VERSIONS_URL}/${id}/source`
  };
}

function receipt(overrides: Record<string, unknown> = {}) {
  return { ...identity(), idempotentReplay: false, ...overrides };
}

function summary(
  id = MAP_VERSION_ID,
  overrides: Record<string, unknown> = {}
) {
  return {
    ...identity(id),
    sourceAvailable: true,
    compilerVersion: null,
    manifestSha256: null,
    createdBy: "operations-ui",
    createdAt: "2026-08-05T12:30:00Z",
    ...overrides
  };
}

function compileReceipt(overrides: Record<string, unknown> = {}) {
  return {
    mapVersionId: MAP_VERSION_ID,
    siteCode: "SITE_DEMO",
    mapVersion: "0.2.0",
    mapName: "Persisted draft",
    sourceSha256: "a".repeat(64),
    status: "VALIDATED",
    compilerVersion: "mhs-map-compiler/0.2.0",
    manifestSha256: "b".repeat(64),
    idempotentReplay: false,
    ...overrides
  };
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe("persisted map draft authoring API", () => {
  it("posts the exact canonical bytes with their browser-verified SHA", async () => {
    const canonicalSource =
      '{"schemaVersion":"mhs.map/v1","site":{"name":"地图\\u0020A"}}';
    const sourceSha256 = sha(canonicalSource);
    const fetchMock = vi.fn().mockResolvedValue({
      ok: true,
      status: 201,
      json: async () =>
        envelope(receipt({ sourceSha256, idempotentReplay: false }))
    });
    vi.stubGlobal("fetch", fetchMock);

    const result = await persistMapDraft(
      canonicalSource,
      sourceSha256,
      new AbortController().signal
    );

    expect(result.idempotentReplay).toBe(false);
    expect(fetchMock).toHaveBeenCalledWith(
      MAP_VERSIONS_URL,
      expect.objectContaining({
        method: "POST",
        cache: "no-store",
        body: canonicalSource,
        headers: expect.objectContaining({
          "Content-Type": "application/json",
          "X-Map-Source-Sha256": sourceSha256
        })
      })
    );
  });

  it("rejects HTTP create/replay status combinations that contradict the receipt", () => {
    expect(() =>
      parsePersistedMapDraftReceiptEnvelope(
        envelope(receipt({ idempotentReplay: true })),
        201
      )
    ).toThrow(/HTTP status.*idempotentReplay/);
    expect(() =>
      parsePersistedMapDraftReceiptEnvelope(
        envelope(receipt({ idempotentReplay: false })),
        200
      )
    ).toThrow(/HTTP status.*idempotentReplay/);
  });

  it("rejects a local SHA mismatch before issuing the POST", async () => {
    const fetchMock = vi.fn();
    vi.stubGlobal("fetch", fetchMock);

    await expect(
      persistMapDraft("{}", "a".repeat(64), new AbortController().signal)
    ).rejects.toThrow(/身份不一致/);
    expect(fetchMock).not.toHaveBeenCalled();
  });

  it("rejects a receipt whose source identity drifted", async () => {
    const canonicalSource = "{}";
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () => envelope(receipt({
        sourceSha256: "b".repeat(64),
        idempotentReplay: true
      }))
    }));

    await expect(
      persistMapDraft(
        canonicalSource,
        sha(canonicalSource),
        new AbortController().signal
      )
    ).rejects.toThrow(/receipt.*sourceSha256/);
  });

  it("strictly parses catalog fields and supported lifecycle statuses", async () => {
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () => envelope({
        items: [
          summary(MAP_VERSION_ID, { status: "DRAFT" }),
          summary(OTHER_MAP_VERSION_ID, {
            status: "VALIDATED",
            compilerVersion: "mhs-map-compiler/0.2.0",
            manifestSha256: "b".repeat(64)
          })
        ]
      })
    }));

    const items = await listPersistedMapDrafts(new AbortController().signal);

    expect(items.map(({ status }) => status)).toEqual(["DRAFT", "VALIDATED"]);
    expect(() =>
      parsePersistedMapDraftCatalogEnvelope(
        envelope({ items: [summary(MAP_VERSION_ID, { sourceAvailable: "yes" })] })
      )
    ).toThrow(/sourceAvailable.*boolean/);
    expect(() =>
      parsePersistedMapDraftCatalogEnvelope(
        envelope({ items: [summary(MAP_VERSION_ID, { status: "ACTIVE" })] })
      )
    ).toThrow(/状态不受支持/);
    expect(() =>
      parsePersistedMapDraftCatalogEnvelope(
        envelope({ items: [summary(MAP_VERSION_ID, {
          compilerVersion: "mhs-map-compiler/0.2.0"
        })] })
      )
    ).toThrow(/DRAFT.*compiler identity/);

    const legacyAdvanced = parsePersistedMapDraftCatalogEnvelope(
      envelope({ items: [
        summary(MAP_VERSION_ID, {
          status: "VALIDATED",
          compilerVersion: "mhs-map-compiler/0.2.0",
          manifestSha256: null
        }),
        summary(OTHER_MAP_VERSION_ID, {
          status: "PUBLISHED",
          compilerVersion: null,
          manifestSha256: null
        }),
        summary(LEGACY_MAP_VERSION_ID, {
          status: "ARCHIVED",
          compilerVersion: null,
          manifestSha256: "c".repeat(64)
        })
      ] })
    );
    expect(legacyAdvanced.map((item) => [
      item.compilerVersion,
      item.manifestSha256
    ])).toEqual([
      ["mhs-map-compiler/0.2.0", null],
      [null, null],
      [null, "c".repeat(64)]
    ]);
  });

  it("keeps legacy catalog rows with empty optional display metadata", () => {
    const items = parsePersistedMapDraftCatalogEnvelope(
      envelope({
        items: [summary(MAP_VERSION_ID, { mapName: "", createdBy: "" })]
      })
    );

    expect(items[0]?.mapName).toBe("");
    expect(items[0]?.createdBy).toBe("");
    expect(() =>
      parsePersistedMapDraftCatalogEnvelope(
        envelope({ items: [summary(MAP_VERSION_ID, { createdBy: null })] })
      )
    ).toThrow(/createdBy.*字符串/);
  });

  it("rejects duplicate catalog IDs and a source URL that does not match its ID", () => {
    expect(() =>
      parsePersistedMapDraftCatalogEnvelope(
        envelope({ items: [summary(), summary()] })
      )
    ).toThrow(/重复 mapVersionId/);
    expect(() =>
      parsePersistedMapDraftCatalogEnvelope(
        envelope({
          items: [summary(MAP_VERSION_ID, { sourceUrl: "/api/v1/maps/current" })]
        })
      )
    ).toThrow(/mapVersionId 不一致/);
  });

  it("verifies reopened canonical UTF-8 bytes against source and catalog SHA", async () => {
    const canonicalSource = '{"name":"地图🗺️"}';
    const sourceSha256 = sha(canonicalSource);
    const fetchMock = vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () =>
        envelope({
          ...summary(MAP_VERSION_ID, { sourceSha256 }),
          canonicalSource
        })
    });
    vi.stubGlobal("fetch", fetchMock);

    const source = await loadPersistedMapDraftSource(
      MAP_VERSION_ID,
      new AbortController().signal,
      sourceSha256
    );

    expect(source.canonicalSource).toBe(canonicalSource);
    expect(fetchMock).toHaveBeenCalledWith(
      `${MAP_VERSIONS_URL}/${MAP_VERSION_ID}/source`,
      expect.objectContaining({ method: "GET", cache: "no-store" })
    );
  });

  it("fails closed on source or catalog SHA drift", async () => {
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () =>
        envelope({
          ...summary(MAP_VERSION_ID, { sourceSha256: "b".repeat(64) }),
          canonicalSource: "{}"
        })
    }));

    await expect(
      loadPersistedMapDraftSource(
        MAP_VERSION_ID,
        new AbortController().signal,
        "a".repeat(64)
      )
    ).rejects.toThrow(/catalog sourceSha256/);
  });

  it("compiles the selected persisted snapshot without a request body", async () => {
    const sourceSha256 = "a".repeat(64);
    const fetchMock = vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () => envelope(compileReceipt({ sourceSha256 }))
    });
    vi.stubGlobal("fetch", fetchMock);

    const result = await compilePersistedMapDraft(
      MAP_VERSION_ID,
      sourceSha256,
      new AbortController().signal
    );

    expect(result.status).toBe("VALIDATED");
    expect(result.compilerVersion).toBe("mhs-map-compiler/0.2.0");
    expect(fetchMock).toHaveBeenCalledWith(
      `${MAP_VERSIONS_URL}/${MAP_VERSION_ID}/compile`,
      expect.objectContaining({
        method: "POST",
        cache: "no-store",
        headers: {
          Accept: "application/json",
          "X-Map-Source-Sha256": sourceSha256
        }
      })
    );
    const request = fetchMock.mock.calls[0]?.[1] as RequestInit;
    expect(request.body).toBeUndefined();
    expect(request.headers).not.toHaveProperty("Content-Type");
  });

  it("accepts advanced exact replay but rejects an invalid compile transition", () => {
    expect(
      parsePersistedMapCompileReceiptEnvelope(
        envelope(compileReceipt({ status: "PUBLISHED", idempotentReplay: true })),
        200
      ).status
    ).toBe("PUBLISHED");
    expect(() =>
      parsePersistedMapCompileReceiptEnvelope(
        envelope(compileReceipt({ status: "DRAFT", idempotentReplay: true })),
        200
      )
    ).toThrow(/不能仍为 DRAFT/);
    expect(() =>
      parsePersistedMapCompileReceiptEnvelope(
        envelope(compileReceipt({ status: "ARCHIVED", idempotentReplay: false })),
        200
      )
    ).toThrow(/首次编译必须为 VALIDATED/);
  });

  it("rejects compile receipt identity drift", async () => {
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: true,
      status: 200,
      json: async () => envelope(compileReceipt({
        mapVersionId: OTHER_MAP_VERSION_ID
      }))
    }));
    await expect(
      compilePersistedMapDraft(
        MAP_VERSION_ID,
        "a".repeat(64),
        new AbortController().signal
      )
    ).rejects.toThrow(/mapVersionId 不一致/);
  });

  it("preserves a structured API conflict error", async () => {
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue({
      ok: false,
      status: 409,
      json: async () => ({
        success: false,
        data: null,
        error: {
          code: "MAP_VERSION_SOURCE_CONFLICT",
          message: "same version has another source"
        },
        requestId: "req-conflict"
      })
    }));

    const error = await listPersistedMapDrafts(new AbortController().signal)
      .then(() => null)
      .catch((reason: unknown) => reason);

    expect(error).toBeInstanceOf(MapDraftPersistenceApiError);
    expect(error).toMatchObject({
      status: 409,
      code: "MAP_VERSION_SOURCE_CONFLICT",
      requestId: "req-conflict"
    });
  });
});

describe("persisted map draft request fencing", () => {
  const typedReceipt = receipt() as PersistedMapDraftReceipt;
  const typedSummary = summary() as PersistedMapDraftSummary;
  const typedSource = {
    ...typedSummary,
    canonicalSource: "{}"
  } as PersistedMapDraftSource;
  const typedCompileReceipt = compileReceipt() as PersistedMapCompileReceipt;

  it("binds a save receipt only to the unchanged workspace revision", () => {
    let state = createMapDraftPersistenceState();
    state = mapDraftPersistenceReducer(state, {
      type: "save-started",
      requestId: 1,
      revision: 7
    });
    const stale = mapDraftPersistenceReducer(state, {
      type: "save-completed",
      requestId: 1,
      revision: 7,
      currentRevision: 8,
      boundRevision: 7,
      boundSourceText: "{}",
      receipt: typedReceipt
    });

    expect(stale.boundDraft).toBeNull();
    expect(stale.savePhase).toBe("idle");

    state = mapDraftPersistenceReducer(createMapDraftPersistenceState(), {
      type: "save-started",
      requestId: 2,
      revision: 8
    });
    const current = mapDraftPersistenceReducer(state, {
      type: "save-completed",
      requestId: 2,
      revision: 8,
      currentRevision: 8,
      boundRevision: 9,
      boundSourceText: "{}",
      receipt: typedReceipt
    });
    expect(current.boundDraft?.mapVersionId).toBe(MAP_VERSION_ID);
    expect(current.boundRevision).toBe(9);
    expect(current.boundSourceText).toBe("{}");
  });

  it("ignores old list and save responses after a newer request", () => {
    let state = createMapDraftPersistenceState();
    state = mapDraftPersistenceReducer(state, {
      type: "catalog-started",
      requestId: 3
    });
    state = mapDraftPersistenceReducer(state, {
      type: "catalog-started",
      requestId: 4
    });
    const oldCatalog = mapDraftPersistenceReducer(state, {
      type: "catalog-completed",
      requestId: 3,
      items: [typedSummary]
    });
    expect(oldCatalog.catalog).toEqual([]);

    state = mapDraftPersistenceReducer(state, {
      type: "save-started",
      requestId: 5,
      revision: 1
    });
    state = mapDraftPersistenceReducer(state, {
      type: "save-started",
      requestId: 6,
      revision: 1
    });
    const oldSave = mapDraftPersistenceReducer(state, {
      type: "save-completed",
      requestId: 5,
      revision: 1,
      currentRevision: 1,
      boundRevision: 1,
      boundSourceText: "{}",
      receipt: typedReceipt
    });
    expect(oldSave.boundDraft).toBeNull();
  });

  it("accepts only the latest reopen request and unchanged starting revision", () => {
    let state = createMapDraftPersistenceState();
    state = mapDraftPersistenceReducer(state, {
      type: "reopen-started",
      requestId: 7,
      revision: 10
    });
    state = mapDraftPersistenceReducer(state, {
      type: "reopen-started",
      requestId: 8,
      revision: 10
    });
    const old = mapDraftPersistenceReducer(state, {
      type: "reopen-completed",
      requestId: 7,
      startRevision: 10,
      currentRevision: 10,
      loadedRevision: 11,
      source: typedSource
    });
    expect(old.boundDraft).toBeNull();

    const edited = mapDraftPersistenceReducer(state, {
      type: "reopen-completed",
      requestId: 8,
      startRevision: 10,
      currentRevision: 11,
      loadedRevision: 11,
      source: typedSource
    });
    expect(edited.boundDraft).toBeNull();
    expect(edited.reopenPhase).toBe("idle");

    const staleFailure = mapDraftPersistenceReducer(state, {
      type: "reopen-failed",
      requestId: 8,
      startRevision: 10,
      currentRevision: 11,
      message: "old request failed"
    });
    expect(staleFailure.reopenPhase).toBe("idle");
    expect(staleFailure.reopenError).toBeNull();
  });

  it("updates only the compiled persisted lifecycle identity", () => {
    let state = {
      ...createMapDraftPersistenceState(),
      catalog: [typedSummary],
      boundDraft: typedSummary,
      boundRevision: 12,
      boundSourceText: "local editor source"
    };
    const target = {
      mapVersionId: MAP_VERSION_ID,
      sourceSha256: "a".repeat(64)
    };
    state = mapDraftPersistenceReducer(state, {
      type: "compile-started",
      requestId: 20,
      target
    });
    state = mapDraftPersistenceReducer(state, {
      type: "compile-completed",
      requestId: 20,
      target,
      receipt: typedCompileReceipt
    });

    expect(state.catalog[0]).toMatchObject({
      status: "VALIDATED",
      compilerVersion: "mhs-map-compiler/0.2.0",
      manifestSha256: "b".repeat(64)
    });
    expect(state.boundDraft).toMatchObject({
      status: "VALIDATED",
      compilerVersion: "mhs-map-compiler/0.2.0"
    });
    expect(state.boundRevision).toBe(12);
    expect(state.boundSourceText).toBe("local editor source");
  });

  it("ignores stale compile completion for another target identity", () => {
    const target = {
      mapVersionId: MAP_VERSION_ID,
      sourceSha256: "a".repeat(64)
    };
    let state = mapDraftPersistenceReducer(createMapDraftPersistenceState(), {
      type: "compile-started",
      requestId: 30,
      target
    });
    const stale = mapDraftPersistenceReducer(state, {
      type: "compile-completed",
      requestId: 29,
      target,
      receipt: typedCompileReceipt
    });

    expect(stale.compilePhase).toBe("loading");
    expect(stale.compileReceipt).toBeNull();
  });

  it("reconciles a bound lifecycle from a newer catalog generation", () => {
    let state = {
      ...createMapDraftPersistenceState(),
      boundDraft: typedSummary,
      boundRevision: 18,
      boundSourceText: "persisted source"
    };
    state = mapDraftPersistenceReducer(state, {
      type: "catalog-started",
      requestId: 40
    });
    state = mapDraftPersistenceReducer(state, {
      type: "catalog-completed",
      requestId: 40,
      items: [summary(MAP_VERSION_ID, {
        status: "VALIDATED",
        compilerVersion: "mhs-map-compiler/0.2.0",
        manifestSha256: "b".repeat(64)
      }) as PersistedMapDraftSummary]
    });

    expect(state.boundDraft).toMatchObject({
      status: "VALIDATED",
      compilerVersion: "mhs-map-compiler/0.2.0",
      manifestSha256: "b".repeat(64)
    });
    expect(state.boundRevision).toBe(18);
    expect(state.boundSourceText).toBe("persisted source");
  });
});
