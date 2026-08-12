import { readFileSync } from "node:fs";
import { afterEach, describe, expect, it, vi } from "vitest";
import {
  loadMapCandidateReview,
  isCurrentPublishReview,
  MAP_CANDIDATE_COMPILER_VERSION,
  MapCandidateReviewApiError,
  parseMapCandidateImpactEnvelope,
  parseMapCandidatePreviewEnvelope,
  publishMapCandidate,
  type ActiveMapCandidateIdentity,
  type CompiledMapCandidateIdentity,
  type MapCandidateImpact,
  type MapCandidateReview
} from "./mapCandidateReview";
import {
  candidateCoreKey,
  candidateKey,
  isDefinitivePublishRejection
} from "./useMapCandidateReview";

const fixtureUrl = new URL(
  "../../../../examples/maps/compiled/mvp-simple/ui-map.json",
  import.meta.url
);

function uiMap(): Record<string, unknown> {
  return JSON.parse(readFileSync(fixtureUrl, "utf8")) as Record<string, unknown>;
}

function candidate(
  status: CompiledMapCandidateIdentity["status"] = "VALIDATED"
): CompiledMapCandidateIdentity {
  const map = uiMap();
  const site = map.site as Record<string, unknown>;
  return {
    mapVersionId: "123e4567-e89b-42d3-a456-426614174000",
    siteCode: String(site.code),
    mapVersion: String(map.mapVersion),
    mapName: "MVP simple map",
    status,
    sourceSha256: String(map.sourceSha256),
    compilerVersion: MAP_CANDIDATE_COMPILER_VERSION,
    manifestSha256: "a".repeat(64)
  };
}

function active(): ActiveMapCandidateIdentity {
  return {
    ...candidate("ARCHIVED"),
    mapVersionId: "223e4567-e89b-42d3-a456-426614174000",
    mapVersion: "0.0.9",
    manifestSha256: "b".repeat(64),
    activationGeneration: 7
  };
}

function emptyCounts(before = 0) {
  return { before, after: before, added: 0, removed: 0, modified: 0 };
}

function currentPublished(): CompiledMapCandidateIdentity {
  const { activationGeneration: _generation, ...identity } = active();
  return { ...identity, status: "PUBLISHED" };
}

function impact(): MapCandidateImpact {
  return {
    policyVersion: "mhs.map-impact/v1",
    candidate: candidate(),
    baseline: active(),
    currentPublished: currentPublished(),
    level: "NONE",
    summary: {
      floors: emptyCounts(2),
      waypoints: emptyCounts(6),
      sourceLanes: emptyCounts(5),
      directedLanes: emptyCounts(10),
      locations: emptyCounts(3),
      projection: { changed: false }
    },
    totalChanges: 0,
    changes: [],
    changesTruncated: false,
    impactSha256: "c".repeat(64),
    publishEligible: true
  };
}

function envelope(data: unknown, requestId = "req-candidate-test") {
  return { success: true, data, error: null, requestId };
}

function successfulResponse(data: unknown) {
  return {
    ok: true,
    status: 200,
    json: async () => envelope(data)
  };
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe("compiled candidate review client", () => {
  it("parses candidate preview while fencing catalog and ui-map identities", () => {
    const selected = candidate();
    const loaded = parseMapCandidatePreviewEnvelope(
      envelope({ candidate: selected, uiMap: uiMap() }),
      selected
    );
    expect(loaded.candidate.manifestSha256).toBe("a".repeat(64));
    expect(loaded.uiMap.waypoints).toHaveLength(6);

    expect(() =>
      parseMapCandidatePreviewEnvelope(
        envelope({
          candidate: { ...selected, sourceSha256: "d".repeat(64) },
          uiMap: uiMap()
        }),
        selected
      )
    ).toThrow(/identity/);
  });

  it("matches the frozen compiled identity and ACTIVE baseline schemas exactly", () => {
    const selected = candidate();
    expect(() =>
      parseMapCandidatePreviewEnvelope(
        envelope({
          candidate: { ...selected, compilerVersion: "mhs-map-compiler/9.9.9" },
          uiMap: uiMap()
        }),
        selected
      )
    ).toThrow(/compilerVersion/);
    expect(() =>
      parseMapCandidatePreviewEnvelope(
        envelope({
          candidate: { ...selected, artifactPath: "/srv/private/map", },
          uiMap: uiMap()
        }),
        selected
      )
    ).toThrow(/字段必须严格/);
    expect(() =>
      parseMapCandidateImpactEnvelope(
        envelope({
          ...impact(),
          baseline: { ...active(), status: "VALIDATED" }
        }),
        selected
      )
    ).toThrow(/PUBLISHED 或 ARCHIVED/);
    expect(() =>
      parseMapCandidateImpactEnvelope(
        envelope({
          ...impact(),
          currentPublished: { ...currentPublished(), status: "ARCHIVED" }
        }),
        selected
      )
    ).toThrow(/currentPublished.status 必须是 PUBLISHED/);
  });

  it("does not reuse a reviewed VALIDATED snapshot after catalog status drift", () => {
    const selected = candidate();
    const review: MapCandidateReview = {
      preview: {
        candidate: selected,
        uiMap: parseMapCandidatePreviewEnvelope(
          envelope({ candidate: selected, uiMap: uiMap() }),
          selected
        ).uiMap
      },
      impact: impact()
    };
    expect(isCurrentPublishReview(review, selected)).toBe(true);
    expect(
      isCurrentPublishReview(review, { ...selected, status: "PUBLISHED" })
    ).toBe(false);
    expect(
      isCurrentPublishReview(review, {
        ...selected,
        manifestSha256: "d".repeat(64)
      })
    ).toBe(false);
    expect(candidateKey(selected)).not.toBe(
      candidateKey({ ...selected, status: "PUBLISHED" })
    );
    expect(candidateCoreKey(selected)).toBe(
      candidateCoreKey({ ...selected, status: "PUBLISHED" })
    );
  });

  it("keeps server and transport ambiguity distinct for Publish", () => {
    expect(
      isDefinitivePublishRejection(
        new MapCandidateReviewApiError(
          412,
          "MAP_IMPACT_STALE",
          "stale",
          "req-stale"
        )
      )
    ).toBe(true);
    expect(
      isDefinitivePublishRejection(
        new MapCandidateReviewApiError(
          500,
          "INTERNAL_ERROR",
          "failed after an unknown commit point",
          "req-server"
        )
      )
    ).toBe(false);
    expect(
      isDefinitivePublishRejection(
        new MapCandidateReviewApiError(
          408,
          "REQUEST_TIMEOUT",
          "gateway timeout",
          "req-timeout"
        )
      )
    ).toBe(false);
    // instanceof is deliberate: arbitrary error-shaped objects cannot make a
    // potentially committed request look definitively rejected.
    expect(
      isDefinitivePublishRejection({ status: 412, code: "MAP_IMPACT_STALE" })
    ).toBe(false);
  });

  it("rejects impact totals that do not match the deterministic summary", () => {
    const selected = candidate();
    expect(
      parseMapCandidateImpactEnvelope(envelope(impact()), selected).totalChanges
    ).toBe(0);
    expect(() =>
      parseMapCandidateImpactEnvelope(
        envelope({ ...impact(), totalChanges: 1 }),
        selected
      )
    ).toThrow(/changes\/totalChanges|summary counts/);
  });

  it("rejects change details that contradict an otherwise balanced summary", () => {
    const selected = candidate();
    const changed = {
      ...impact(),
      level: "MEDIUM",
      summary: {
        ...impact().summary,
        floors: {
          before: 2,
          after: 3,
          added: 1,
          removed: 0,
          modified: 0
        }
      },
      totalChanges: 1,
      changes: [
        {
          entityType: "LOCATION",
          entityId: "F3",
          changeType: "ADDED",
          level: "MEDIUM",
          fields: ["code", "elevation", "name"]
        }
      ]
    };
    expect(() =>
      parseMapCandidateImpactEnvelope(envelope(changed), selected)
    ).toThrow(/changes 与 summary/);
  });

  it("loads preview and ACTIVE-baseline impact with both artifact identity headers", async () => {
    const selected = candidate();
    const fetchMock = vi.fn().mockImplementation((url: string) => {
      if (url.endsWith("/ui-map")) {
        return Promise.resolve(
          successfulResponse({ candidate: selected, uiMap: uiMap() })
        );
      }
      if (url.endsWith("/impact")) {
        return Promise.resolve(successfulResponse(impact()));
      }
      throw new Error(`unexpected URL ${url}`);
    });
    vi.stubGlobal("fetch", fetchMock);

    const loaded = await loadMapCandidateReview(
      selected,
      new AbortController().signal
    );

    expect(loaded.impact.baseline?.activationGeneration).toBe(7);
    expect(fetchMock).toHaveBeenCalledTimes(2);
    for (const [, init] of fetchMock.mock.calls) {
      expect(init).toEqual(
        expect.objectContaining({
          cache: "no-store",
          method: "GET",
          headers: expect.objectContaining({
            "X-Map-Source-Sha256": selected.sourceSha256,
            "X-Map-Manifest-Sha256": selected.manifestSha256
          })
        })
      );
    }
  });

  it("rejects non-200 success responses for candidate reads", async () => {
    const selected = candidate();
    vi.stubGlobal(
      "fetch",
      vi.fn().mockResolvedValue({
        ...successfulResponse({ candidate: selected, uiMap: uiMap() }),
        status: 201
      })
    );

    await expect(
      loadMapCandidateReview(selected, new AbortController().signal)
    ).rejects.toThrow(/HTTP 200/);
  });

  it("publishes only the reviewed ACTIVE and PUBLISHED snapshots without activation fields", async () => {
    const selected = candidate();
    const reviewedImpact = impact();
    const review: MapCandidateReview = {
      preview: {
        candidate: selected,
        uiMap: parseMapCandidatePreviewEnvelope(
          envelope({ candidate: selected, uiMap: uiMap() }),
          selected
        ).uiMap
      },
      impact: reviewedImpact
    };
    const receipt = {
      candidate: { ...selected, status: "PUBLISHED" },
      impactSha256: reviewedImpact.impactSha256,
      idempotentReplay: false,
      runtimeChanged: false,
      active: reviewedImpact.baseline
    };
    const fetchMock = vi.fn().mockResolvedValue(successfulResponse(receipt));
    vi.stubGlobal("fetch", fetchMock);

    const published = await publishMapCandidate(
      review,
      new AbortController().signal
    );

    expect(published.runtimeChanged).toBe(false);
    const [url, init] = fetchMock.mock.calls[0];
    expect(url).toMatch(/\/publish$/);
    const body = JSON.parse(String(init.body)) as Record<string, unknown>;
    expect(body).toEqual({
      impactSha256: reviewedImpact.impactSha256,
      expectedActive: {
        mapVersionId: reviewedImpact.baseline?.mapVersionId,
        sourceSha256: reviewedImpact.baseline?.sourceSha256,
        manifestSha256: reviewedImpact.baseline?.manifestSha256,
        activationGeneration: 7
      },
      expectedPublished: {
        mapVersionId: reviewedImpact.currentPublished?.mapVersionId,
        sourceSha256: reviewedImpact.currentPublished?.sourceSha256,
        manifestSha256: reviewedImpact.currentPublished?.manifestSha256
      }
    });
    expect(JSON.stringify(body)).not.toContain("activate");
    expect(JSON.stringify(body)).not.toContain("reason");
  });

  it("accepts ACTIVE catalog archival without treating it as a runtime change", async () => {
    const selected = candidate();
    const baseline = { ...active(), status: "PUBLISHED" as const };
    const reviewedImpact = { ...impact(), baseline };
    const review: MapCandidateReview = {
      preview: {
        candidate: selected,
        uiMap: parseMapCandidatePreviewEnvelope(
          envelope({ candidate: selected, uiMap: uiMap() }),
          selected
        ).uiMap
      },
      impact: reviewedImpact
    };
    vi.stubGlobal(
      "fetch",
      vi.fn().mockResolvedValue(
        successfulResponse({
          candidate: { ...selected, status: "PUBLISHED" },
          impactSha256: reviewedImpact.impactSha256,
          idempotentReplay: false,
          runtimeChanged: false,
          active: { ...baseline, status: "ARCHIVED" }
        })
      )
    );

    const receipt = await publishMapCandidate(
      review,
      new AbortController().signal
    );

    expect(receipt.active?.status).toBe("ARCHIVED");
    expect(receipt.active?.activationGeneration).toBe(
      baseline.activationGeneration
    );
  });
});
