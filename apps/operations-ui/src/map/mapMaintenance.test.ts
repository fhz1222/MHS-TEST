import { readFileSync } from "node:fs";
import { createElement } from "react";
import { renderToStaticMarkup } from "react-dom/server";
import { afterEach, describe, expect, it, vi } from "vitest";
import { MapMaintenanceControl } from "../components/MapMaintenanceControl";
import {
  activeIdentityFence,
  catalogIdentityFence,
  closeMapMaintenanceWindow,
  createMapRuntimeVerification,
  executeMapActivationCommand,
  fetchMapMaintenanceSnapshot,
  loadMapMaintenanceReadModel,
  MAP_RUNTIME_COMPILER_VERSION,
  MapMaintenanceApiError,
  openMapMaintenanceWindow,
  parseMapActivationEventListEnvelope,
  parseMapActivationExecutionEnvelope,
  parseMapMaintenanceMutationEnvelope,
  parseMapMaintenanceSnapshotEnvelope,
  parseMapMaintenanceWindowListEnvelope,
  parseMapRuntimeVerificationAuditEnvelope,
  parseMapRuntimeVerificationEnvelope,
  parseMapRuntimeVerificationListEnvelope,
  runtimeVerificationAllowsClose,
  runtimeVerificationNeedsProbe,
  serializeCloseMapMaintenanceWindow,
  serializeMapActivationExecution,
  serializeMapRuntimeVerification,
  serializeOpenMapMaintenanceWindow,
  type MapActivationExecutionExpectation,
  type MapMaintenanceSnapshot,
  type MapMaintenanceWindow,
  type MapRuntimeVerificationExpectation
} from "./mapMaintenance";
import {
  isAuthenticationRejection,
  isDefinitiveMaintenanceRejection,
  mapMaintenanceErrorMessage,
  type MapMaintenanceController
} from "./useMapMaintenance";

const MAP_ID = "123e4567-e89b-42d3-a456-426614174000";
const PREVIOUS_ID = "223e4567-e89b-42d3-a456-426614174000";
const WINDOW_ID = "323e4567-e89b-42d3-a456-426614174000";
const EVENT_ID = "423e4567-e89b-42d3-a456-426614174000";
const EXECUTION_ID = "523e4567-e89b-42d3-a456-426614174000";
const VERIFICATION_ID = "623e4567-e89b-42d3-a456-426614174000";
const OLDER_VERIFICATION_ID = "723e4567-e89b-42d3-a456-426614174000";

function envelope(data: unknown, requestId = "req-map-maintenance-test") {
  return { success: true, data, error: null, requestId };
}

function identity(
  mapVersionId = MAP_ID,
  status: "PUBLISHED" | "ARCHIVED" = "PUBLISHED"
) {
  return {
    mapVersionId,
    siteCode: "SITE-A",
    mapVersion: mapVersionId === MAP_ID ? "2.0.0" : "1.0.0",
    mapName: "Warehouse",
    status,
    sourceSha256: mapVersionId === MAP_ID ? "a".repeat(64) : "b".repeat(64),
    compilerVersion: MAP_RUNTIME_COMPILER_VERSION,
    manifestSha256: mapVersionId === MAP_ID ? "c".repeat(64) : "d".repeat(64)
  };
}

function openWindow(): MapMaintenanceWindow {
  return {
    windowId: WINDOW_ID,
    siteCode: "SITE-A",
    status: "OPEN",
    openedBy: "ops@example.test",
    openReason: "Scheduled map rollout",
    changeReference: "CHG-42",
    openedAt: "2026-08-07T12:00:00Z",
    closedBy: null,
    closeReason: null,
    verificationReference: null,
    runtimeVerificationId: null,
    closedAt: null
  };
}

function closedWindow(): MapMaintenanceWindow {
  return {
    ...openWindow(),
    status: "CLOSED",
    closedBy: "ops@example.test",
    closeReason: "External checks recorded",
    verificationReference: "RUNBOOK-42",
    closedAt: "2026-08-07T12:30:00Z"
  };
}

function snapshot(previousStatus: "PUBLISHED" | "ARCHIVED" = "ARCHIVED") {
  const current = identity();
  const previous = identity(PREVIOUS_ID, previousStatus);
  return {
    siteCode: "SITE-A",
    principal: "reader@example.test",
    window: openWindow(),
    active: { ...previous, activationGeneration: 7 },
    previous,
    currentPublished: current,
    blockers: {
      nonTerminalOrders: 0,
      pendingOutbox: 0,
      inFlightOutbox: 0,
      failedOutbox: 0,
      startingSimulations: 0,
      runningSimulations: 0,
      clear: true
    },
    actions: {
      activate: {
        target: current,
        artifactReady: true,
        eligible: true,
        reasons: []
      },
      rollback: {
        target: previous,
        artifactReady: true,
        eligible: previousStatus === "ARCHIVED",
        reasons:
          previousStatus === "ARCHIVED" ? [] : ["ROLLBACK_TARGET_NOT_ARCHIVED"]
      }
    },
    observedAt: "2026-08-07T12:00:01Z",
    runtimeVerification: {
      status: "NOT_REQUIRED",
      required: false,
      satisfied: false,
      verificationId: null,
      activationCommandId: null,
      mapServiceEvidence: null,
      adapterEvidence: null,
      adapterAckCollected: false,
      verifiedAt: null,
      freshnessMaxAgeSeconds: null,
      freshUntil: null,
      fresh: false
    },
    runtimeReloadRequired: false,
    runtimeReverificationRequired: false,
    onlineRolloutPerformed: false
  };
}

function pendingVerificationSnapshot() {
  return {
    ...snapshot(),
    active: { ...identity(), activationGeneration: 8 },
    runtimeVerification: {
      status: "RELOAD_REQUIRED",
      required: true,
      satisfied: false,
      verificationId: null,
      activationCommandId: EXECUTION_ID,
      mapServiceEvidence: null,
      adapterEvidence: null,
      adapterAckCollected: false,
      verifiedAt: null,
      freshnessMaxAgeSeconds: null,
      freshUntil: null,
      fresh: false
    },
    runtimeReloadRequired: true,
    runtimeReverificationRequired: false
  };
}

function satisfiedVerificationSnapshot() {
  return {
    ...pendingVerificationSnapshot(),
    runtimeVerification: {
      status: "FRESH",
      required: true,
      satisfied: true,
      verificationId: VERIFICATION_ID,
      activationCommandId: EXECUTION_ID,
      mapServiceEvidence: "LIVE_PROBE",
      adapterEvidence: "EXTERNAL_REFERENCE",
      adapterAckCollected: false,
      verifiedAt: "2026-08-07T12:25:00Z",
      freshnessMaxAgeSeconds: 300,
      freshUntil: "2026-08-07T12:30:00Z",
      fresh: true
    },
    runtimeReloadRequired: false,
    runtimeReverificationRequired: false
  };
}

function expiredVerificationSnapshot() {
  return {
    ...satisfiedVerificationSnapshot(),
    runtimeVerification: {
      ...satisfiedVerificationSnapshot().runtimeVerification,
      status: "EXPIRED",
      satisfied: false,
      fresh: false
    },
    runtimeReloadRequired: false,
    runtimeReverificationRequired: true
  };
}

function event(compilerVersion = MAP_RUNTIME_COMPILER_VERSION) {
  return {
    activationEventId: EVENT_ID,
    siteCode: "SITE-A",
    operation: "ACTIVATE",
    mode: "MAINTENANCE_WINDOW",
    target: {
      mapVersionId: MAP_ID,
      mapVersion: "2.0.0",
      sourceSha256: "a".repeat(64),
      compilerVersion,
      manifestSha256: "c".repeat(64)
    },
    previousMapVersionId: PREVIOUS_ID,
    generation: 8,
    activatedBy: "operator@example.test",
    reason: null,
    createdAt: "2026-08-07T12:20:00Z"
  };
}

function activationExpectation(): MapActivationExecutionExpectation {
  const parsed = parseMapMaintenanceSnapshotEnvelope(envelope(snapshot()));
  const target = parsed.actions.activate.target;
  if (!target || !parsed.currentPublished) {
    throw new Error("test snapshot must expose activation identities");
  }
  return {
    operation: "ACTIVATE",
    target: catalogIdentityFence(target),
    expectedActive: activeIdentityFence(parsed.active),
    expectedPublished: catalogIdentityFence(parsed.currentPublished),
    approvalReference: "CAB-2026-42",
    reason: "Approved warehouse rollout",
    siteCode: parsed.siteCode,
    windowId: WINDOW_ID,
    executedBy: "operator@example.test"
  };
}

function activationReceipt(idempotentReplay = false) {
  return {
    commandId: EXECUTION_ID,
    activationEventId: EVENT_ID,
    operation: "ACTIVATE",
    siteCode: "SITE-A",
    windowId: WINDOW_ID,
    target: {
      mapVersionId: MAP_ID,
      sourceSha256: "a".repeat(64),
      manifestSha256: "c".repeat(64)
    },
    previousMapVersionId: PREVIOUS_ID,
    activationGeneration: 8,
    executedBy: "operator@example.test",
    reason: "Approved warehouse rollout",
    approvalReference: "CAB-2026-42",
    executedAt: "2026-08-07T12:20:00Z",
    idempotentReplay,
    runtimeChanged: true,
    runtimeReloadRequired: true,
    onlineRolloutPerformed: false
  };
}

function runtimeVerificationExpectation(): MapRuntimeVerificationExpectation {
  const parsed = parseMapMaintenanceSnapshotEnvelope(
    envelope(pendingVerificationSnapshot())
  );
  if (
    !parsed.active ||
    !parsed.window ||
    !parsed.runtimeVerification.activationCommandId
  ) {
    throw new Error("test snapshot must expose pending runtime verification");
  }
  const expectedActive = activeIdentityFence(parsed.active);
  if (!expectedActive) throw new Error("test ACTIVE fence must be present");
  return {
    activationCommandId: parsed.runtimeVerification.activationCommandId,
    expectedActive,
    adapterEvidenceReference: "RUNBOOK-ADAPTER-42",
    reason: "Adapter checks recorded after controlled restart",
    siteCode: parsed.siteCode,
    windowId: parsed.window.windowId,
    verifiedBy: parsed.principal,
    expectedMapVersion: parsed.active.mapVersion,
    expectedCompilerVersion: parsed.active.compilerVersion
  };
}

function runtimeVerificationReceipt(idempotentReplay = false) {
  return {
    verificationId: VERIFICATION_ID,
    windowId: WINDOW_ID,
    activationCommandId: EXECUTION_ID,
    siteCode: "SITE-A",
    expectedActive: {
      mapVersionId: MAP_ID,
      sourceSha256: "a".repeat(64),
      manifestSha256: "c".repeat(64),
      activationGeneration: 8
    },
    observedMapService: {
      mapVersionId: MAP_ID,
      mapVersion: "2.0.0",
      sourceSha256: "a".repeat(64),
      compilerVersion: MAP_RUNTIME_COMPILER_VERSION,
      manifestSha256: "c".repeat(64),
      activationGeneration: 8
    },
    mapServiceInstanceId: "map-service-site-a-0",
    verifiedBy: "reader@example.test",
    reason: "Adapter checks recorded after controlled restart",
    adapterEvidenceReference: "RUNBOOK-ADAPTER-42",
    verifiedAt: "2026-08-07T12:25:00Z",
    freshnessMaxAgeSeconds: 300,
    freshUntil: "2026-08-07T12:30:00Z",
    fresh: true,
    idempotentReplay,
    mapServiceVerifiedBySystem: true,
    manifestPathVerifiedBy: "MAP_SERVICE_DB_BUNDLE_LOAD",
    adapterEvidenceKind: "EXTERNAL_REFERENCE",
    adapterVerifiedBySystem: false,
    adapterAckCollected: false,
    runtimeReloadRequired: false,
    onlineRolloutPerformed: false
  };
}

function runtimeVerificationAuditReceipt(
  overrides: Record<string, unknown> = {}
) {
  const { idempotentReplay: _idempotentReplay, ...audit } =
    runtimeVerificationReceipt();
  return { ...audit, ...overrides };
}

function response(data: unknown, status = 200): Response {
  return new Response(JSON.stringify(envelope(data)), {
    status,
    headers: { "Content-Type": "application/json" }
  });
}

function controllerForSnapshot(
  maintenanceSnapshot: MapMaintenanceSnapshot
): MapMaintenanceController {
  return {
    sessionPhase: "authenticated",
    sessionMode: "operate",
    sessionError: null,
    readModel: {
      snapshot: maintenanceSnapshot,
      windows: maintenanceSnapshot.window ? [maintenanceSnapshot.window] : [],
      events: [],
      runtimeVerifications: []
    },
    refreshing: false,
    refreshError: null,
    commandPhase: "idle",
    commandError: null,
    pendingAttempt: null,
    receipt: null,
    authenticate: vi.fn(),
    clearSession: vi.fn(),
    refresh: vi.fn(),
    openWindow: vi.fn(),
    closeWindow: vi.fn(),
    executeActivation: vi.fn(),
    verifyRuntime: vi.fn(),
    retryPending: vi.fn(),
    abandonPendingAttempt: vi.fn(),
    dismissCommandResult: vi.fn()
  } as unknown as MapMaintenanceController;
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe("Map Runtime Control strict parsers", () => {
  it("parses the frozen snapshot and rejects unknown URI, missing and wrong fields", () => {
    const parsed = parseMapMaintenanceSnapshotEnvelope(envelope(snapshot()));
    expect(parsed.runtimeVerification.status).toBe("NOT_REQUIRED");
    expect(parsed.runtimeVerification.required).toBe(false);
    expect(parsed.runtimeReloadRequired).toBe(false);
    expect(parsed.runtimeReverificationRequired).toBe(false);
    expect(parsed.onlineRolloutPerformed).toBe(false);
    expect(parsed.actions.activate.eligible).toBe(true);

    const leaked = snapshot();
    (leaked.currentPublished as Record<string, unknown>).manifestArtifactUri =
      "file:///srv/private/bundle";
    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(envelope(leaked))
    ).toThrow(/字段必须严格/);

    const missing = snapshot() as Record<string, unknown>;
    delete missing.observedAt;
    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(envelope(missing))
    ).toThrow(/字段必须严格/);

    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(
        envelope({ ...snapshot(), runtimeReloadRequired: true })
      )
    ).toThrow(/runtimeVerification 状态不一致/);
  });

  it("strictly correlates all four server-owned runtime verification states", () => {
    const pending = parseMapMaintenanceSnapshotEnvelope(
      envelope(pendingVerificationSnapshot())
    );
    expect(pending.runtimeVerification.status).toBe("RELOAD_REQUIRED");
    expect(pending.runtimeVerification.required).toBe(true);
    expect(pending.runtimeVerification.satisfied).toBe(false);
    expect(pending.runtimeReloadRequired).toBe(true);
    expect(runtimeVerificationNeedsProbe(pending.runtimeVerification)).toBe(true);
    expect(runtimeVerificationAllowsClose(pending.runtimeVerification)).toBe(false);

    const satisfied = parseMapMaintenanceSnapshotEnvelope(
      envelope(satisfiedVerificationSnapshot())
    );
    expect(satisfied.runtimeVerification.status).toBe("FRESH");
    expect(satisfied.runtimeVerification.verificationId).toBe(VERIFICATION_ID);
    expect(satisfied.runtimeVerification.mapServiceEvidence).toBe("LIVE_PROBE");
    expect(satisfied.runtimeVerification.adapterEvidence).toBe(
      "EXTERNAL_REFERENCE"
    );
    expect(satisfied.runtimeVerification.adapterAckCollected).toBe(false);
    expect(satisfied.runtimeVerification.fresh).toBe(true);
    expect(satisfied.runtimeVerification.freshUntil).toBe(
      "2026-08-07T12:30:00Z"
    );
    expect(satisfied.runtimeReloadRequired).toBe(false);
    expect(satisfied.runtimeReverificationRequired).toBe(false);
    expect(runtimeVerificationNeedsProbe(satisfied.runtimeVerification)).toBe(false);
    expect(runtimeVerificationAllowsClose(satisfied.runtimeVerification)).toBe(true);

    const expired = parseMapMaintenanceSnapshotEnvelope(
      envelope(expiredVerificationSnapshot())
    );
    expect(expired.runtimeVerification.status).toBe("EXPIRED");
    expect(expired.runtimeVerification.satisfied).toBe(false);
    expect(expired.runtimeVerification.verificationId).toBe(VERIFICATION_ID);
    expect(expired.runtimeVerification.fresh).toBe(false);
    expect(expired.runtimeReloadRequired).toBe(false);
    expect(expired.runtimeReverificationRequired).toBe(true);
    expect(runtimeVerificationNeedsProbe(expired.runtimeVerification)).toBe(true);
    expect(runtimeVerificationAllowsClose(expired.runtimeVerification)).toBe(false);
    expect(
      runtimeVerificationAllowsClose(
        parseMapMaintenanceSnapshotEnvelope(envelope(snapshot()))
          .runtimeVerification
      )
    ).toBe(true);

    const partial = pendingVerificationSnapshot();
    (partial.runtimeVerification as Record<string, unknown>).verificationId =
      VERIFICATION_ID;
    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(envelope(partial))
    ).toThrow(/RELOAD_REQUIRED 状态字段不一致/);

    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(
        envelope({
          ...expiredVerificationSnapshot(),
          runtimeReverificationRequired: false
        })
      )
    ).toThrow(/runtimeReverificationRequired/);

    const contradictoryDeadline = satisfiedVerificationSnapshot();
    (
      contradictoryDeadline.runtimeVerification as Record<string, unknown>
    ).freshUntil = "2026-08-07T12:30:00.001Z";
    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(envelope(contradictoryDeadline))
    ).toThrow(/精确相差 freshnessMaxAgeSeconds 秒/);

    const forgedAck = satisfiedVerificationSnapshot();
    (forgedAck.runtimeVerification as Record<string, unknown>).adapterAckCollected =
      true;
    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(envelope(forgedAck))
    ).toThrow(/adapterAckCollected 必须为 false/);

    const leaked = satisfiedVerificationSnapshot();
    (leaked.runtimeVerification as Record<string, unknown>).probeUrl =
      "http://map-service.internal/healthz";
    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(envelope(leaked))
    ).toThrow(/字段必须严格/);
  });

  it("renders FRESH close guidance and reopens only the EXPIRED probe form", () => {
    const fresh = parseMapMaintenanceSnapshotEnvelope(
      envelope(satisfiedVerificationSnapshot())
    );
    const freshMarkup = renderToStaticMarkup(
      createElement(MapMaintenanceControl, {
        maintenance: controllerForSnapshot(fresh)
      })
    );
    expect(freshMarkup).toContain("可进入 Close 复核");
    expect(freshMarkup).not.toContain("Re-probe Map Service with a new key");

    const expired = parseMapMaintenanceSnapshotEnvelope(
      envelope(expiredVerificationSnapshot())
    );
    const expiredMarkup = renderToStaticMarkup(
      createElement(MapMaintenanceControl, {
        maintenance: controllerForSnapshot(expired)
      })
    );
    expect(expiredMarkup).toContain("Close blocked：runtime verification 已过期");
    expect(expiredMarkup).toContain("旧 receipt 已 EXPIRED");
    expect(expiredMarkup).toContain("Re-probe Map Service with a new key");
    expect(expiredMarkup).not.toContain("可进入 Close 复核");
  });

  it("accepts PUBLISHED previous after rollback and exposes the readiness reason", () => {
    const parsed = parseMapMaintenanceSnapshotEnvelope(
      envelope(snapshot("PUBLISHED"))
    );
    expect(parsed.previous?.status).toBe("PUBLISHED");
    expect(parsed.actions.rollback.eligible).toBe(false);
    expect(parsed.actions.rollback.reasons).toEqual([
      "ROLLBACK_TARGET_NOT_ARCHIVED"
    ]);
  });

  it("fails closed when blocker or action invariants contradict their fields", () => {
    const badBlockers = snapshot();
    badBlockers.blockers.pendingOutbox = 1;
    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(envelope(badBlockers))
    ).toThrow(/clear 与 blocker/);

    const badAction = snapshot();
    badAction.actions.activate.eligible = false;
    expect(() =>
      parseMapMaintenanceSnapshotEnvelope(envelope(badAction))
    ).toThrow(/eligible 与 reasons/);
  });

  it("parses window invariants and rejects URI leakage from history", () => {
    const parsed = parseMapMaintenanceWindowListEnvelope(
      envelope({
        items: [
          openWindow(),
          { ...closedWindow(), runtimeVerificationId: VERIFICATION_ID }
        ]
      })
    );
    expect(parsed).toHaveLength(2);
    expect(parsed[1]?.runtimeVerificationId).toBe(VERIFICATION_ID);
    expect(() =>
      parseMapMaintenanceWindowListEnvelope(
        envelope({ items: [{ ...openWindow(), closedAt: "2026-08-07T12:30:00Z" }] })
      )
    ).toThrow(/OPEN 窗口/);
    expect(() =>
      parseMapMaintenanceWindowListEnvelope(
        envelope({ items: [{ ...openWindow(), artifactUri: "file:///secret" }] })
      )
    ).toThrow(/字段必须严格/);
  });

  it("accepts historical compiler versions in events but rejects unknown URI fields", () => {
    const parsed = parseMapActivationEventListEnvelope(
      envelope({ items: [event("mhs-map-compiler/0.1.0")] })
    );
    expect(parsed[0]?.target.compilerVersion).toBe("mhs-map-compiler/0.1.0");
    expect(() =>
      parseMapActivationEventListEnvelope(
        envelope({
          items: [
            {
              ...event(),
              target: { ...event().target, artifactUri: "file:///secret" }
            }
          ]
        })
      )
    ).toThrow(/字段必须严格/);
  });

  it("strictly parses configured-Site runtime verification audit history", () => {
    const older = runtimeVerificationAuditReceipt({
      verificationId: OLDER_VERIFICATION_ID,
      windowId: "823e4567-e89b-42d3-a456-426614174000",
      verifiedAt: "2026-08-07T12:00:00Z",
      freshUntil: "2026-08-07T12:05:00Z",
      fresh: false
    });
    const parsed = parseMapRuntimeVerificationListEnvelope(
      envelope({ items: [runtimeVerificationAuditReceipt(), older] })
    );
    expect(parsed).toHaveLength(2);
    expect(parsed[0]?.fresh).toBe(true);
    expect(parsed[1]?.fresh).toBe(false);
    expect(parsed[1]?.windowId).toBe(
      "823e4567-e89b-42d3-a456-426614174000"
    );
    expect(parsed[1]?.adapterVerifiedBySystem).toBe(false);
    expect(parsed[1]?.onlineRolloutPerformed).toBe(false);

    const item = parseMapRuntimeVerificationAuditEnvelope(
      envelope(runtimeVerificationAuditReceipt())
    );
    expect(item.verificationId).toBe(VERIFICATION_ID);

    const mixedPrecision = parseMapRuntimeVerificationAuditEnvelope(
      envelope(
        runtimeVerificationAuditReceipt({
          verifiedAt: "2026-08-07T12:25:00.123000Z",
          freshUntil: "2026-08-07T12:30:00.123Z"
        })
      )
    );
    expect(mixedPrecision.freshnessMaxAgeSeconds).toBe(300);

    expect(() =>
      parseMapRuntimeVerificationListEnvelope(
        envelope({
          items: [
            older,
            runtimeVerificationAuditReceipt()
          ]
        })
      )
    ).toThrow(/newest-first/);
    expect(() =>
      parseMapRuntimeVerificationListEnvelope(
        envelope({
          items: [
            runtimeVerificationAuditReceipt(),
            runtimeVerificationAuditReceipt()
          ]
        })
      )
    ).toThrow(/重复 verificationId/);
    expect(() =>
      parseMapRuntimeVerificationAuditEnvelope(
        envelope({
          ...runtimeVerificationAuditReceipt(),
          idempotentReplay: false
        })
      )
    ).toThrow(/字段必须严格/);
    expect(() =>
      parseMapRuntimeVerificationAuditEnvelope(
        envelope({
          ...runtimeVerificationAuditReceipt(),
          observedMapService: {
            ...runtimeVerificationAuditReceipt().observedMapService,
            activationGeneration: 9
          }
        })
      )
    ).toThrow(/expectedActive identity/);
    expect(() =>
      parseMapRuntimeVerificationAuditEnvelope(
        envelope({
          ...runtimeVerificationAuditReceipt(),
          probeUrl: "http://map-service.internal/healthz"
        })
      )
    ).toThrow(/字段必须严格/);
    expect(() =>
      parseMapRuntimeVerificationAuditEnvelope(
        envelope({
          ...runtimeVerificationAuditReceipt(),
          freshnessMaxAgeSeconds: 29
        })
      )
    ).toThrow(/30-3600/);
    expect(() =>
      parseMapRuntimeVerificationAuditEnvelope(
        envelope({
          ...runtimeVerificationAuditReceipt(),
          freshUntil: "2026-08-07T12:30:00.001Z"
        })
      )
    ).toThrow(/精确相差 freshnessMaxAgeSeconds 秒/);
  });

  it("strictly parses a first execution and an exact replay receipt", () => {
    const expected = activationExpectation();
    const first = parseMapActivationExecutionEnvelope(
      envelope(activationReceipt()),
      expected,
      201
    );
    expect(first.activationGeneration).toBe(8);
    expect(first.runtimeReloadRequired).toBe(true);
    expect(first.onlineRolloutPerformed).toBe(false);

    const replay = parseMapActivationExecutionEnvelope(
      envelope(activationReceipt(true)),
      expected,
      200
    );
    expect(replay.idempotentReplay).toBe(true);

    expect(() =>
      parseMapActivationExecutionEnvelope(
        envelope({ ...activationReceipt(), activationGeneration: 9 }),
        expected,
        201
      )
    ).toThrow(/generation fence/);
    expect(() =>
      parseMapActivationExecutionEnvelope(
        envelope({ ...activationReceipt(), executedBy: "other@example.test" }),
        expected,
        201
      )
    ).toThrow(/principal/);
    expect(() =>
      parseMapActivationExecutionEnvelope(
        envelope({ ...activationReceipt(), runtimeReloadRequired: false }),
        expected,
        201
      )
    ).toThrow(/必须为 true/);
    expect(() =>
      parseMapActivationExecutionEnvelope(
        envelope(activationReceipt()),
        expected,
        200
      )
    ).toThrow(/idempotentReplay/);
  });

  it("strictly parses runtime verification evidence and rejects identity drift", () => {
    const expected = runtimeVerificationExpectation();
    const first = parseMapRuntimeVerificationEnvelope(
      envelope(runtimeVerificationReceipt()),
      expected,
      201
    );
    expect(first.mapServiceVerifiedBySystem).toBe(true);
    expect(first.manifestPathVerifiedBy).toBe("MAP_SERVICE_DB_BUNDLE_LOAD");
    expect(first.adapterVerifiedBySystem).toBe(false);
    expect(first.adapterAckCollected).toBe(false);
    expect(first.runtimeReloadRequired).toBe(false);
    expect(first.onlineRolloutPerformed).toBe(false);
    expect(first.freshnessMaxAgeSeconds).toBe(300);
    expect(first.fresh).toBe(true);

    const replay = parseMapRuntimeVerificationEnvelope(
      envelope(runtimeVerificationReceipt(true)),
      expected,
      200
    );
    expect(replay.idempotentReplay).toBe(true);

    const expiredReplay = parseMapRuntimeVerificationEnvelope(
      envelope({ ...runtimeVerificationReceipt(true), fresh: false }),
      expected,
      200
    );
    expect(expiredReplay.idempotentReplay).toBe(true);
    expect(expiredReplay.fresh).toBe(false);

    expect(() =>
      parseMapRuntimeVerificationEnvelope(
        envelope({ ...runtimeVerificationReceipt(), fresh: false }),
        expected,
        201
      )
    ).toThrow(/新 runtime verification 回执必须为 FRESH/);

    expect(() =>
      parseMapRuntimeVerificationEnvelope(
        envelope({
          ...runtimeVerificationReceipt(),
          observedMapService: {
            ...runtimeVerificationReceipt().observedMapService,
            activationGeneration: 7
          }
        }),
        expected,
        201
      )
    ).toThrow(/loaded identity/);
    expect(() =>
      parseMapRuntimeVerificationEnvelope(
        envelope({
          ...runtimeVerificationReceipt(),
          adapterAckCollected: true
        }),
        expected,
        201
      )
    ).toThrow(/adapterAckCollected 必须为 false/);
    expect(() =>
      parseMapRuntimeVerificationEnvelope(
        envelope({
          ...runtimeVerificationReceipt(),
          probeUrl: "http://map-service.internal/healthz"
        }),
        expected,
        201
      )
    ).toThrow(/字段必须严格/);
    expect(() =>
      parseMapRuntimeVerificationEnvelope(
        envelope({
          ...runtimeVerificationReceipt(),
          freshUntil: "2026-08-07T12:25:00Z"
        }),
        expected,
        201
      )
    ).toThrow(/freshUntil 必须晚于 verifiedAt/);
  });

  it("separates a replayed CLOSED window row from the current paused Site gate", () => {
    const first = parseMapMaintenanceMutationEnvelope(
      envelope({
        window: openWindow(),
        idempotentReplay: false,
        admissionPaused: true
      }),
      "open",
      201
    );
    expect(first.window.status).toBe("OPEN");

    const replay = parseMapMaintenanceMutationEnvelope(
      envelope({
        window: closedWindow(),
        idempotentReplay: true,
        // W1 was closed and W2 is now OPEN: the replayed row and the current
        // Site gate intentionally describe different moments/entities.
        admissionPaused: true
      }),
      "open",
      200
    );
    expect(replay.window.status).toBe("CLOSED");
    expect(replay.idempotentReplay).toBe(true);
    expect(replay.admissionPaused).toBe(true);

    expect(() =>
      parseMapMaintenanceMutationEnvelope(
        envelope({
          window: openWindow(),
          idempotentReplay: false,
          admissionPaused: true
        }),
        "open",
        200
      )
    ).toThrow(/状态与 idempotentReplay/);
  });
});

describe("Map Runtime Control requests", () => {
  it("keeps auth out of browser persistence and orders the dedicated Vite proxy first", () => {
    const hookSource = readFileSync(
      new URL("./useMapMaintenance.ts", import.meta.url),
      "utf8"
    );
    const componentSource = readFileSync(
      new URL("../components/MapMaintenanceControl.tsx", import.meta.url),
      "utf8"
    );
    const clientSource = readFileSync(
      new URL("./mapMaintenance.ts", import.meta.url),
      "utf8"
    );
    const appSource = readFileSync(new URL("../App.tsx", import.meta.url), "utf8");
    const executableSource = `${hookSource}\n${componentSource}`;
    for (const forbiddenCall of [
      /localStorage\s*\./,
      /sessionStorage\s*\./,
      /indexedDB\s*\./,
      /URLSearchParams\s*\(/,
      /window\.location/,
      /Date\.now\s*\(/
    ]) {
      expect(executableSource).not.toMatch(forbiddenCall);
    }
    expect(hookSource).toContain("const tokenRef = useRef<string | null>(null)");
    expect(hookSource).toMatch(
      /const attempt = pendingAttemptRef\.current;[\s\S]*return executeAttempt\(attempt\)/
    );
    expect(hookSource).toContain(
      "if (commandRef.current || pendingAttemptRef.current) return false"
    );
    expect(hookSource).toContain(
      "!attemptMatchesReadModel(retainedAttempt, loaded)"
    );
    expect(hookSource).toContain("if (replayingUnknownAttempt)");
    expect(hookSource).toContain("if (isAuthenticationRejection(reason))");
    expect(hookSource).toContain("if (!(await refresh())");
    expect(hookSource).toContain("siteCode: snapshot.siteCode");
    expect(hookSource).toContain("const abandonPendingAttempt = useCallback");
    expect(appSource).toContain("const mapMaintenance = useMapMaintenance()");
    expect(appSource).toContain(
      'window.addEventListener("beforeunload", protectPendingAttempt)'
    );
    expect(appSource).toContain("maintenance={mapMaintenance}");
    expect(componentSource).toContain("`PAUSE ${snapshot.siteCode}`");
    expect(componentSource).toContain(
      "`RESUME ${snapshot.siteCode} ${snapshot.window.windowId}`"
    );
    expect(componentSource).toContain(
      "`${activationOperation} ${snapshot.siteCode} ${selectedReadiness.target.mapVersion}`"
    );
    expect(componentSource).toContain("不会 reload 实例，也不会自动关闭维护窗口");
    expect(componentSource).toContain(
      "`VERIFY ${snapshot.siteCode} ${snapshot.active.activationGeneration}`"
    );
    expect(componentSource).toContain("本页没有 Restart 按钮");
    expect(componentSource).toContain("adapterAckCollected=false");
    expect(componentSource).toContain("runtimeReverificationRequired");
    expect(componentSource).toContain(
      "runtimeVerificationAllowsClose(snapshot.runtimeVerification)"
    );
    expect(componentSource).toContain(
      "runtimeVerificationNeedsProbe(snapshot.runtimeVerification)"
    );
    expect(componentSource).toContain("Runtime verification receipt history");
    expect(componentSource).toContain("旧回执重放不构成续期");
    expect(componentSource).toContain("disabled={commandProtected}");
    expect(componentSource).toContain("`ABANDON ${attempt.siteCode}`");
    expect(clientSource).toContain("/activation-commands`");
    expect(clientSource).toContain("/runtime-verifications`");
    expect(clientSource).toContain(
      'get("/runtime-verifications?limit=20", token, signal)'
    );
    expect(hookSource).toContain('attempt.operation === "verify"');
    expect(hookSource).toContain(
      "!runtimeVerificationAllowsClose(snapshot.runtimeVerification)"
    );
    expect(hookSource).toContain(
      "!runtimeVerificationNeedsProbe(runtimeVerification)"
    );
    expect(hookSource).toContain(
      "runtimeVerificationId:\n              snapshot.runtimeVerification.verificationId"
    );
    expect(clientSource).not.toMatch(/[`"]\/(?:activate|rollback)/i);

    const viteSource = readFileSync(
      new URL("../../vite.config.ts", import.meta.url),
      "utf8"
    );
    expect(viteSource).toContain("VITE_MAP_ACTIVATION_API_PROXY_TARGET");
    expect(viteSource.indexOf('"/api/v1/map-runtime"')).toBeLessThan(
      viteSource.indexOf('"/api":')
    );
  });

  it("serializes the exact frozen command bodies and ACTIVE CAS fence", () => {
    const parsedSnapshot = parseMapMaintenanceSnapshotEnvelope(envelope(snapshot()));
    expect(serializeOpenMapMaintenanceWindow({
      reason: "Drain existing work",
      changeReference: "CHG-42"
    })).toBe('{"reason":"Drain existing work","changeReference":"CHG-42"}');

    expect(
      serializeCloseMapMaintenanceWindow({
        reason: "Checks recorded",
        verificationReference: "RUNBOOK-42",
        expectedActive: activeIdentityFence(parsedSnapshot.active),
        runtimeVerificationId: VERIFICATION_ID
      })
    ).toBe(
      `{"reason":"Checks recorded","verificationReference":"RUNBOOK-42",` +
        `"expectedActive":{"mapVersionId":"${PREVIOUS_ID}",` +
        `"sourceSha256":"${"b".repeat(64)}","manifestSha256":"${"d".repeat(64)}",` +
        `"activationGeneration":7},"runtimeVerificationId":"${VERIFICATION_ID}"}`
    );

    const verification = runtimeVerificationExpectation();
    expect(serializeMapRuntimeVerification(verification)).toBe(
      `{"activationCommandId":"${EXECUTION_ID}","expectedActive":{` +
        `"mapVersionId":"${MAP_ID}","sourceSha256":"${"a".repeat(64)}",` +
        `"manifestSha256":"${"c".repeat(64)}","activationGeneration":8},` +
        '"adapterEvidenceReference":"RUNBOOK-ADAPTER-42",' +
        '"reason":"Adapter checks recorded after controlled restart"}'
    );
    expect(() =>
      serializeMapRuntimeVerification({
        ...verification,
        adapterEvidenceReference: "bad\nreference"
      })
    ).toThrow(/控制字符/);
    expect(() =>
      serializeMapRuntimeVerification({
        ...verification,
        expectedActive: null as never
      })
    ).toThrow(/不能为 null/);

    const execution = activationExpectation();
    expect(serializeMapActivationExecution(execution)).toBe(
      `{"operation":"ACTIVATE","target":{"mapVersionId":"${MAP_ID}",` +
        `"sourceSha256":"${"a".repeat(64)}","manifestSha256":"${"c".repeat(64)}"},` +
        `"expectedActive":{"mapVersionId":"${PREVIOUS_ID}",` +
        `"sourceSha256":"${"b".repeat(64)}","manifestSha256":"${"d".repeat(64)}",` +
        `"activationGeneration":7},"expectedPublished":{"mapVersionId":"${MAP_ID}",` +
        `"sourceSha256":"${"a".repeat(64)}","manifestSha256":"${"c".repeat(64)}"},` +
        '"approvalReference":"CAB-2026-42","reason":"Approved warehouse rollout"}'
    );
    expect(() =>
      serializeMapActivationExecution({
        ...execution,
        reason: "bad\ncontrol"
      })
    ).toThrow(/控制字符/);
    expect(
      serializeMapActivationExecution({
        ...execution,
        expectedPublished: null
      })
    ).toContain('"expectedPublished":null');
  });

  it("loads all read routes with memory-only raw Bearer headers", async () => {
    const fetchMock = vi.fn(async (input: RequestInfo | URL, init?: RequestInit) => {
      const url = String(input);
      expect(url).not.toContain("raw-token-42");
      expect(new Headers(init?.headers).get("Authorization")).toBe(
        "Bearer raw-token-42"
      );
      if (url.endsWith("/maintenance")) return response(snapshot());
      if (url.endsWith("/maintenance-windows")) {
        return response({ items: [openWindow()] });
      }
      if (url.endsWith("/activation-events")) {
        return response({ items: [event()] });
      }
      if (url.endsWith("/runtime-verifications?limit=20")) {
        return response({
          items: [
            runtimeVerificationAuditReceipt({
              windowId: "823e4567-e89b-42d3-a456-426614174000"
            })
          ]
        });
      }
      return new Response(null, { status: 404 });
    });
    vi.stubGlobal("fetch", fetchMock);

    const loaded = await loadMapMaintenanceReadModel(
      "raw-token-42",
      new AbortController().signal
    );
    expect(loaded.snapshot.principal).toBe("reader@example.test");
    expect(loaded.runtimeVerifications).toHaveLength(1);
    expect(loaded.runtimeVerifications[0]?.windowId).not.toBe(WINDOW_ID);
    expect(fetchMock).toHaveBeenCalledTimes(4);
  });

  it("fails the combined read generation closed on cross-Site receipt history", async () => {
    vi.stubGlobal(
      "fetch",
      vi.fn(async (input: RequestInfo | URL) => {
        const url = String(input);
        if (url.endsWith("/maintenance")) return response(snapshot());
        if (url.endsWith("/maintenance-windows")) {
          return response({ items: [openWindow()] });
        }
        if (url.endsWith("/activation-events")) {
          return response({ items: [event()] });
        }
        return response({
          items: [runtimeVerificationAuditReceipt({ siteCode: "SITE-B" })]
        });
      })
    );

    await expect(
      loadMapMaintenanceReadModel(
        "raw-token-42",
        new AbortController().signal
      )
    ).rejects.toThrow(/其他 Site 数据/);
  });

  it("forwards Idempotency-Key and reuses the exact supplied payload bytes", async () => {
    const openBody = serializeOpenMapMaintenanceWindow({
      reason: "Drain",
      changeReference: "CHG-42"
    });
    const closeBody = serializeCloseMapMaintenanceWindow({
      reason: "Resume",
      verificationReference: "RUNBOOK-42",
      expectedActive: null,
      runtimeVerificationId: null
    });
    const requests: RequestInit[] = [];
    vi.stubGlobal(
      "fetch",
      vi.fn(async (_input: RequestInfo | URL, init?: RequestInit) => {
        requests.push(init ?? {});
        return requests.length === 1
          ? response(
              {
                window: openWindow(),
                idempotentReplay: false,
                admissionPaused: true
              },
              201
            )
          : response({
              window: closedWindow(),
              idempotentReplay: false,
              admissionPaused: false
            });
      })
    );

    await openMapMaintenanceWindow(
      "operator-token",
      "stable-open-key",
      openBody,
      new AbortController().signal
    );
    await closeMapMaintenanceWindow(
      "operator-token",
      WINDOW_ID,
      "stable-close-key",
      closeBody,
      new AbortController().signal
    );

    expect(requests[0]?.body).toBe(openBody);
    expect(new Headers(requests[0]?.headers).get("Idempotency-Key")).toBe(
      "stable-open-key"
    );
    expect(requests[1]?.body).toBe(closeBody);
    expect(new Headers(requests[1]?.headers).get("Idempotency-Key")).toBe(
      "stable-close-key"
    );
  });

  it("posts a window-scoped activation command with exact replay bytes", async () => {
    const expected = activationExpectation();
    const rawBody = serializeMapActivationExecution(expected);
    const fetchMock = vi.fn(
      async (input: RequestInfo | URL, init?: RequestInit) => {
        expect(String(input)).toBe(
          `/api/v1/map-runtime/maintenance-windows/${WINDOW_ID}/activation-commands`
        );
        expect(init?.body).toBe(rawBody);
        expect(new Headers(init?.headers).get("Idempotency-Key")).toBe(
          "stable-activation-key"
        );
        expect(new Headers(init?.headers).get("Authorization")).toBe(
          "Bearer operator-token"
        );
        return response(activationReceipt(), 201);
      }
    );
    vi.stubGlobal("fetch", fetchMock);

    const receipt = await executeMapActivationCommand(
      "operator-token",
      WINDOW_ID,
      "stable-activation-key",
      rawBody,
      expected,
      new AbortController().signal
    );
    expect(receipt.commandId).toBe(EXECUTION_ID);
    expect(receipt.activationGeneration).toBe(8);
    expect(fetchMock).toHaveBeenCalledTimes(1);
  });

  it("posts a window-scoped runtime verification with exact replay bytes", async () => {
    const expected = runtimeVerificationExpectation();
    const rawBody = serializeMapRuntimeVerification(expected);
    const fetchMock = vi.fn(
      async (input: RequestInfo | URL, init?: RequestInit) => {
        expect(String(input)).toBe(
          `/api/v1/map-runtime/maintenance-windows/${WINDOW_ID}/runtime-verifications`
        );
        expect(init?.body).toBe(rawBody);
        expect(new Headers(init?.headers).get("Idempotency-Key")).toBe(
          "stable-verification-key"
        );
        expect(new Headers(init?.headers).get("Authorization")).toBe(
          "Bearer operator-token"
        );
        return response(runtimeVerificationReceipt(), 201);
      }
    );
    vi.stubGlobal("fetch", fetchMock);

    const receipt = await createMapRuntimeVerification(
      "operator-token",
      WINDOW_ID,
      "stable-verification-key",
      rawBody,
      expected,
      new AbortController().signal
    );
    expect(receipt.verificationId).toBe(VERIFICATION_ID);
    expect(receipt.observedMapService.activationGeneration).toBe(8);
    expect(fetchMock).toHaveBeenCalledTimes(1);
  });

  it("classifies all HTTP 4xx as definitive and 5xx as uncertain", async () => {
    vi.stubGlobal(
      "fetch",
      vi.fn(async () =>
        new Response(
          JSON.stringify({
            success: false,
            data: null,
            error: { code: "PERMISSION_DENIED", message: "denied" },
            requestId: "req-denied"
          }),
          { status: 403, headers: { "Content-Type": "application/json" } }
        )
      )
    );
    const rejected = await fetchMapMaintenanceSnapshot(
      "reader-token",
      new AbortController().signal
    ).catch((reason: unknown) => reason);
    expect(rejected).toBeInstanceOf(MapMaintenanceApiError);
    expect(isDefinitiveMaintenanceRejection(rejected)).toBe(true);
    expect(isAuthenticationRejection(rejected)).toBe(true);
    expect(mapMaintenanceErrorMessage(rejected)).toContain("req-denied");

    expect(
      isDefinitiveMaintenanceRejection(
        new MapMaintenanceApiError(503, "INTERNAL_ERROR", "failed", "req-5xx")
      )
    ).toBe(false);
    expect(
      isDefinitiveMaintenanceRejection(
        new MapMaintenanceApiError(408, "TIMEOUT", "unknown", "req-408")
      )
    ).toBe(false);
  });
});

// Compile-time assertion that the parser returns the exact public snapshot type.
const _snapshotTypeCheck: MapMaintenanceSnapshot =
  parseMapMaintenanceSnapshotEnvelope(envelope(snapshot()));
void _snapshotTypeCheck;
