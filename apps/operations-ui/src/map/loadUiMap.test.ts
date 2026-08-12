import { readFileSync } from "node:fs";
import { afterEach, describe, expect, it, vi } from "vitest";
import {
  loadUiMap,
  RuntimeMapNotFoundError
} from "./loadUiMap";

const fixtureUrl = new URL(
  "../../../../examples/maps/compiled/mvp-simple/ui-map.json",
  import.meta.url
);

function canonicalUiMap(): Record<string, unknown> {
  return JSON.parse(readFileSync(fixtureUrl, "utf8")) as Record<string, unknown>;
}

function runtimeFor(uiMap: Record<string, unknown>) {
  const site = uiMap.site as Record<string, unknown>;
  return {
    mapVersionId: "map-version-demo",
    siteCode: site.code,
    mapVersion: uiMap.mapVersion,
    status: "PUBLISHED",
    sourceSha256: uiMap.sourceSha256,
    manifestSha256: "a".repeat(64),
    compilerVersion: uiMap.compilerVersion,
    activationGeneration: 7
  };
}

function successfulResponse(data: unknown) {
  return {
    ok: true,
    status: 200,
    json: async () => ({
      success: true,
      data,
      error: null,
      requestId: "req-map-test"
    })
  };
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe("active runtime UI map loader", () => {
  it("loads a strict success envelope without browser caching", async () => {
    const uiMap = canonicalUiMap();
    const fetchMock = vi.fn().mockResolvedValue(
      successfulResponse({ runtime: runtimeFor(uiMap), uiMap })
    );
    vi.stubGlobal("fetch", fetchMock);

    const loaded = await loadUiMap(new AbortController().signal);

    expect(loaded.runtime.activationGeneration).toBe(7);
    expect(loaded.map.waypoints).toHaveLength(6);
    expect(fetchMock).toHaveBeenCalledWith(
      "/api/v1/maps/current/ui-map",
      expect.objectContaining({ cache: "no-store" })
    );
  });

  it("maps the no-active response to the dedicated empty-state error", async () => {
    vi.stubGlobal(
      "fetch",
      vi.fn().mockResolvedValue({
        ok: false,
        status: 404,
        json: async () => ({
          success: false,
          data: null,
          error: {
            code: "MAP_RUNTIME_NOT_FOUND",
            message: "Site has no active runtime map"
          },
          requestId: "req-map-missing"
        })
      })
    );

    await expect(loadUiMap(new AbortController().signal)).rejects.toBeInstanceOf(
      RuntimeMapNotFoundError
    );
  });

  it("propagates network failures", async () => {
    vi.stubGlobal(
      "fetch",
      vi.fn().mockRejectedValue(new TypeError("network unavailable"))
    );

    await expect(loadUiMap(new AbortController().signal)).rejects.toThrow(
      /network unavailable/
    );
  });

  it("rejects a bare payload without the API envelope", async () => {
    const uiMap = canonicalUiMap();
    vi.stubGlobal(
      "fetch",
      vi.fn().mockResolvedValue({
        ok: true,
        status: 200,
        json: async () => ({ runtime: runtimeFor(uiMap), uiMap })
      })
    );

    await expect(loadUiMap(new AbortController().signal)).rejects.toThrow(
      /地图 API 返回失败响应/
    );
  });

  it("rejects identity drift inside a valid API envelope", async () => {
    const uiMap = canonicalUiMap();
    const runtime = { ...runtimeFor(uiMap), mapVersion: "drifted-version" };
    vi.stubGlobal(
      "fetch",
      vi.fn().mockResolvedValue(successfulResponse({ runtime, uiMap }))
    );

    await expect(loadUiMap(new AbortController().signal)).rejects.toThrow(
      /mapVersion/
    );
  });
});
