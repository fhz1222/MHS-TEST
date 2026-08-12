const MAP_RUNTIME_URL = "/api/v1/map-runtime";
export const MAP_RUNTIME_COMPILER_VERSION =
  "mhs-map-compiler/0.2.0" as const;

const UUID_PATTERN =
  /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const SHA256_PATTERN = /^[0-9a-f]{64}$/;

const CATALOG_FIELDS = [
  "mapVersionId",
  "siteCode",
  "mapVersion",
  "mapName",
  "status",
  "sourceSha256",
  "compilerVersion",
  "manifestSha256"
] as const;
const ACTIVE_FIELDS = [...CATALOG_FIELDS, "activationGeneration"] as const;
const WINDOW_FIELDS = [
  "windowId",
  "siteCode",
  "status",
  "openedBy",
  "openReason",
  "changeReference",
  "openedAt",
  "closedBy",
  "closeReason",
  "verificationReference",
  "runtimeVerificationId",
  "closedAt"
] as const;
const BLOCKER_FIELDS = [
  "nonTerminalOrders",
  "pendingOutbox",
  "inFlightOutbox",
  "failedOutbox",
  "startingSimulations",
  "runningSimulations",
  "clear"
] as const;
const ACTION_FIELDS = ["target", "artifactReady", "eligible", "reasons"] as const;
const SNAPSHOT_FIELDS = [
  "siteCode",
  "principal",
  "window",
  "active",
  "previous",
  "currentPublished",
  "blockers",
  "actions",
  "observedAt",
  "runtimeVerification",
  "runtimeReloadRequired",
  "runtimeReverificationRequired",
  "onlineRolloutPerformed"
] as const;
const RUNTIME_VERIFICATION_FIELDS = [
  "status",
  "required",
  "satisfied",
  "verificationId",
  "activationCommandId",
  "mapServiceEvidence",
  "adapterEvidence",
  "adapterAckCollected",
  "verifiedAt",
  "freshnessMaxAgeSeconds",
  "freshUntil",
  "fresh"
] as const;
const EVENT_TARGET_FIELDS = [
  "mapVersionId",
  "mapVersion",
  "sourceSha256",
  "compilerVersion",
  "manifestSha256"
] as const;
const EVENT_FIELDS = [
  "activationEventId",
  "siteCode",
  "operation",
  "mode",
  "target",
  "previousMapVersionId",
  "generation",
  "activatedBy",
  "reason",
  "createdAt"
] as const;
const EXECUTION_RECEIPT_FIELDS = [
  "commandId",
  "activationEventId",
  "operation",
  "siteCode",
  "windowId",
  "target",
  "previousMapVersionId",
  "activationGeneration",
  "executedBy",
  "reason",
  "approvalReference",
  "executedAt",
  "idempotentReplay",
  "runtimeChanged",
  "runtimeReloadRequired",
  "onlineRolloutPerformed"
] as const;
const OBSERVED_MAP_SERVICE_FIELDS = [
  "mapVersionId",
  "mapVersion",
  "sourceSha256",
  "compilerVersion",
  "manifestSha256",
  "activationGeneration"
] as const;
const RUNTIME_VERIFICATION_AUDIT_FIELDS = [
  "verificationId",
  "windowId",
  "activationCommandId",
  "siteCode",
  "expectedActive",
  "observedMapService",
  "mapServiceInstanceId",
  "verifiedBy",
  "reason",
  "adapterEvidenceReference",
  "verifiedAt",
  "freshnessMaxAgeSeconds",
  "freshUntil",
  "fresh",
  "mapServiceVerifiedBySystem",
  "manifestPathVerifiedBy",
  "adapterEvidenceKind",
  "adapterVerifiedBySystem",
  "adapterAckCollected",
  "runtimeReloadRequired",
  "onlineRolloutPerformed"
] as const;
const RUNTIME_VERIFICATION_RECEIPT_FIELDS = [
  ...RUNTIME_VERIFICATION_AUDIT_FIELDS,
  "idempotentReplay"
] as const;

export type MapRuntimeCatalogStatus = "PUBLISHED" | "ARCHIVED";
export type MapMaintenanceWindowStatus = "OPEN" | "CLOSED";
export type MapActivationOperation = "ACTIVATE" | "ROLLBACK";
export type MapRuntimeVerificationStatus =
  | "NOT_REQUIRED"
  | "RELOAD_REQUIRED"
  | "FRESH"
  | "EXPIRED";

export interface MapRuntimeCatalogIdentity {
  mapVersionId: string;
  siteCode: string;
  mapVersion: string;
  mapName: string;
  status: MapRuntimeCatalogStatus;
  sourceSha256: string;
  compilerVersion: typeof MAP_RUNTIME_COMPILER_VERSION;
  manifestSha256: string;
}

export interface MapRuntimeDesiredActiveIdentity
  extends MapRuntimeCatalogIdentity {
  activationGeneration: number;
}

export interface MapActiveCatalogFence {
  mapVersionId: string;
  sourceSha256: string;
  manifestSha256: string;
  activationGeneration: number;
}

export interface MapRuntimeVerificationSnapshot {
  status: MapRuntimeVerificationStatus;
  required: boolean;
  satisfied: boolean;
  verificationId: string | null;
  activationCommandId: string | null;
  mapServiceEvidence: "LIVE_PROBE" | null;
  adapterEvidence: "EXTERNAL_REFERENCE" | null;
  adapterAckCollected: false;
  verifiedAt: string | null;
  freshnessMaxAgeSeconds: number | null;
  freshUntil: string | null;
  fresh: boolean;
}

export interface MapCatalogFence {
  mapVersionId: string;
  sourceSha256: string;
  manifestSha256: string;
}

export interface MapMaintenanceWindow {
  windowId: string;
  siteCode: string;
  status: MapMaintenanceWindowStatus;
  openedBy: string;
  openReason: string;
  changeReference: string;
  openedAt: string;
  closedBy: string | null;
  closeReason: string | null;
  verificationReference: string | null;
  runtimeVerificationId: string | null;
  closedAt: string | null;
}

export interface MapMaintenanceBlockers {
  nonTerminalOrders: number;
  pendingOutbox: number;
  inFlightOutbox: number;
  failedOutbox: number;
  startingSimulations: number;
  runningSimulations: number;
  clear: boolean;
}

export interface MapRuntimeActionReadiness {
  target: MapRuntimeCatalogIdentity | null;
  artifactReady: boolean;
  eligible: boolean;
  reasons: string[];
}

export interface MapMaintenanceSnapshot {
  siteCode: string;
  principal: string;
  window: MapMaintenanceWindow | null;
  active: MapRuntimeDesiredActiveIdentity | null;
  previous: MapRuntimeCatalogIdentity | null;
  currentPublished: MapRuntimeCatalogIdentity | null;
  blockers: MapMaintenanceBlockers;
  actions: {
    activate: MapRuntimeActionReadiness;
    rollback: MapRuntimeActionReadiness;
  };
  observedAt: string;
  runtimeVerification: MapRuntimeVerificationSnapshot;
  runtimeReloadRequired: boolean;
  runtimeReverificationRequired: boolean;
  onlineRolloutPerformed: false;
}

export interface MapActivationEventTarget {
  mapVersionId: string;
  mapVersion: string;
  sourceSha256: string;
  compilerVersion: string;
  manifestSha256: string;
}

export interface MapActivationEvent {
  activationEventId: string;
  siteCode: string;
  operation: MapActivationOperation;
  mode: "MAINTENANCE_WINDOW";
  target: MapActivationEventTarget;
  previousMapVersionId: string | null;
  generation: number;
  activatedBy: string;
  reason: string | null;
  createdAt: string;
}

export interface MapActivationExecutionInput {
  operation: MapActivationOperation;
  target: MapCatalogFence;
  expectedActive: MapActiveCatalogFence | null;
  expectedPublished: MapCatalogFence | null;
  approvalReference: string;
  reason: string;
}

export interface MapActivationExecutionExpectation
  extends MapActivationExecutionInput {
  siteCode: string;
  windowId: string;
  executedBy: string;
}

export interface MapActivationExecutionReceipt {
  commandId: string;
  activationEventId: string;
  operation: MapActivationOperation;
  siteCode: string;
  windowId: string;
  target: MapCatalogFence;
  previousMapVersionId: string | null;
  activationGeneration: number;
  executedBy: string;
  reason: string;
  approvalReference: string;
  executedAt: string;
  idempotentReplay: boolean;
  runtimeChanged: true;
  runtimeReloadRequired: true;
  onlineRolloutPerformed: false;
}

export interface MapRuntimeObservedMapServiceIdentity
  extends MapActiveCatalogFence {
  mapVersion: string;
  compilerVersion: typeof MAP_RUNTIME_COMPILER_VERSION;
}

export interface MapRuntimeVerificationInput {
  activationCommandId: string;
  expectedActive: MapActiveCatalogFence;
  adapterEvidenceReference: string;
  reason: string;
}

export interface MapRuntimeVerificationExpectation
  extends MapRuntimeVerificationInput {
  siteCode: string;
  windowId: string;
  verifiedBy: string;
  expectedMapVersion: string;
  expectedCompilerVersion: typeof MAP_RUNTIME_COMPILER_VERSION;
}

export interface MapRuntimeVerificationAuditReceipt {
  verificationId: string;
  windowId: string;
  activationCommandId: string;
  siteCode: string;
  expectedActive: MapActiveCatalogFence;
  observedMapService: MapRuntimeObservedMapServiceIdentity;
  mapServiceInstanceId: string;
  verifiedBy: string;
  reason: string;
  adapterEvidenceReference: string;
  verifiedAt: string;
  freshnessMaxAgeSeconds: number;
  freshUntil: string;
  fresh: boolean;
  mapServiceVerifiedBySystem: true;
  manifestPathVerifiedBy: "MAP_SERVICE_DB_BUNDLE_LOAD";
  adapterEvidenceKind: "EXTERNAL_REFERENCE";
  adapterVerifiedBySystem: false;
  adapterAckCollected: false;
  runtimeReloadRequired: false;
  onlineRolloutPerformed: false;
}

export interface MapRuntimeVerificationReceipt
  extends MapRuntimeVerificationAuditReceipt {
  idempotentReplay: boolean;
}

export interface MapMaintenanceWindowMutationReceipt {
  window: MapMaintenanceWindow;
  idempotentReplay: boolean;
  admissionPaused: boolean;
}

export interface OpenMapMaintenanceWindowInput {
  reason: string;
  changeReference: string;
}

export interface CloseMapMaintenanceWindowInput {
  reason: string;
  verificationReference: string;
  expectedActive: MapActiveCatalogFence | null;
  runtimeVerificationId: string | null;
}

export interface MapMaintenanceReadModel {
  snapshot: MapMaintenanceSnapshot;
  windows: MapMaintenanceWindow[];
  events: MapActivationEvent[];
  runtimeVerifications: MapRuntimeVerificationAuditReceipt[];
}

export function runtimeVerificationAllowsClose(
  verification: MapRuntimeVerificationSnapshot
): boolean {
  return (
    verification.status === "NOT_REQUIRED" ||
    (verification.status === "FRESH" &&
      verification.required &&
      verification.satisfied &&
      verification.fresh &&
      verification.verificationId !== null)
  );
}

export function runtimeVerificationNeedsProbe(
  verification: MapRuntimeVerificationSnapshot
): boolean {
  return (
    (verification.status === "RELOAD_REQUIRED" ||
      verification.status === "EXPIRED") &&
    verification.required &&
    !verification.satisfied &&
    !verification.fresh &&
    verification.activationCommandId !== null
  );
}

export class MapMaintenanceApiError extends Error {
  readonly status: number;
  readonly code: string;
  readonly requestId: string;

  constructor(status: number, code: string, message: string, requestId: string) {
    super(message);
    this.name = "MapMaintenanceApiError";
    this.status = status;
    this.code = code;
    this.requestId = requestId;
  }
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function record(value: unknown, path: string): Record<string, unknown> {
  if (!isRecord(value)) throw new Error(`${path} 必须是对象`);
  return value;
}

function exactRecord(
  value: unknown,
  path: string,
  fields: readonly string[]
): Record<string, unknown> {
  const parsed = record(value, path);
  const actual = Object.keys(parsed).sort();
  const expected = [...fields].sort();
  if (
    actual.length !== expected.length ||
    actual.some((field, index) => field !== expected[index])
  ) {
    throw new Error(`${path} 字段必须严格为 ${expected.join(", ")}`);
  }
  return parsed;
}

function text(value: unknown, path: string): string {
  if (typeof value !== "string") throw new Error(`${path} 必须是字符串`);
  return value;
}

function nonBlankString(value: unknown, path: string): string {
  const parsed = text(value, path);
  if (parsed.length === 0 || parsed.trim().length === 0) {
    throw new Error(`${path} 必须是非空字符串`);
  }
  return parsed;
}

function optionalString(value: unknown, path: string): string | null {
  return value === null ? null : text(value, path);
}

function bool(value: unknown, path: string): boolean {
  if (typeof value !== "boolean") throw new Error(`${path} 必须是 boolean`);
  return value;
}

function nonNegativeInteger(value: unknown, path: string): number {
  if (!Number.isSafeInteger(value) || (value as number) < 0) {
    throw new Error(`${path} 必须是非负安全整数`);
  }
  return value as number;
}

function positiveInteger(value: unknown, path: string): number {
  const parsed = nonNegativeInteger(value, path);
  if (parsed === 0) throw new Error(`${path} 必须大于零`);
  return parsed;
}

function boundedInteger(
  value: unknown,
  path: string,
  minimum: number,
  maximum: number
): number {
  const parsed = nonNegativeInteger(value, path);
  if (parsed < minimum || parsed > maximum) {
    throw new Error(`${path} 必须在 ${minimum}-${maximum} 之间`);
  }
  return parsed;
}

function uuid(value: unknown, path: string): string {
  const parsed = nonBlankString(value, path);
  if (!UUID_PATTERN.test(parsed)) throw new Error(`${path} 必须是小写 UUID`);
  return parsed;
}

function optionalUuid(value: unknown, path: string): string | null {
  return value === null ? null : uuid(value, path);
}

function sha256(value: unknown, path: string): string {
  const parsed = nonBlankString(value, path);
  if (!SHA256_PATTERN.test(parsed)) {
    throw new Error(`${path} 必须是小写 SHA-256`);
  }
  return parsed;
}

function dateTime(value: unknown, path: string): string {
  const parsed = nonBlankString(value, path);
  if (!/^\d{4}-\d{2}-\d{2}T/.test(parsed) || !Number.isFinite(Date.parse(parsed))) {
    throw new Error(`${path} 必须是有效 date-time`);
  }
  return parsed;
}

function assertFreshnessDeadline(
  verifiedAt: string,
  freshnessMaxAgeSeconds: number,
  freshUntil: string,
  path: string
): void {
  const verifiedAtMilliseconds = Date.parse(verifiedAt);
  const freshUntilMilliseconds = Date.parse(freshUntil);
  if (freshUntilMilliseconds <= verifiedAtMilliseconds) {
    throw new Error(`${path}.freshUntil 必须晚于 verifiedAt`);
  }
  if (
    freshUntilMilliseconds - verifiedAtMilliseconds !==
    freshnessMaxAgeSeconds * 1000
  ) {
    throw new Error(
      `${path}.freshUntil 必须与 verifiedAt 精确相差 freshnessMaxAgeSeconds 秒`
    );
  }
}

function compilerVersion(
  value: unknown,
  path: string
): typeof MAP_RUNTIME_COMPILER_VERSION {
  if (value !== MAP_RUNTIME_COMPILER_VERSION) {
    throw new Error(`${path} 必须是 ${MAP_RUNTIME_COMPILER_VERSION}`);
  }
  return value;
}

function catalogStatus(value: unknown, path: string): MapRuntimeCatalogStatus {
  if (value !== "PUBLISHED" && value !== "ARCHIVED") {
    throw new Error(`${path} 必须是 PUBLISHED 或 ARCHIVED`);
  }
  return value;
}

function activationOperation(
  value: unknown,
  path: string
): MapActivationOperation {
  if (value !== "ACTIVATE" && value !== "ROLLBACK") {
    throw new Error(`${path} 必须是 ACTIVATE 或 ROLLBACK`);
  }
  return value;
}

function runtimeVerificationStatus(
  value: unknown,
  path: string
): MapRuntimeVerificationStatus {
  if (
    value !== "NOT_REQUIRED" &&
    value !== "RELOAD_REQUIRED" &&
    value !== "FRESH" &&
    value !== "EXPIRED"
  ) {
    throw new Error(
      `${path} 必须是 NOT_REQUIRED、RELOAD_REQUIRED、FRESH 或 EXPIRED`
    );
  }
  return value;
}

function catalogIdentity(
  value: unknown,
  path: string
): MapRuntimeCatalogIdentity {
  const data = exactRecord(value, path, CATALOG_FIELDS);
  return {
    mapVersionId: uuid(data.mapVersionId, `${path}.mapVersionId`),
    siteCode: nonBlankString(data.siteCode, `${path}.siteCode`),
    mapVersion: text(data.mapVersion, `${path}.mapVersion`),
    mapName: text(data.mapName, `${path}.mapName`),
    status: catalogStatus(data.status, `${path}.status`),
    sourceSha256: sha256(data.sourceSha256, `${path}.sourceSha256`),
    compilerVersion: compilerVersion(data.compilerVersion, `${path}.compilerVersion`),
    manifestSha256: sha256(data.manifestSha256, `${path}.manifestSha256`)
  };
}

function desiredActiveIdentity(
  value: unknown,
  path: string
): MapRuntimeDesiredActiveIdentity {
  const data = exactRecord(value, path, ACTIVE_FIELDS);
  return {
    mapVersionId: uuid(data.mapVersionId, `${path}.mapVersionId`),
    siteCode: nonBlankString(data.siteCode, `${path}.siteCode`),
    mapVersion: text(data.mapVersion, `${path}.mapVersion`),
    mapName: text(data.mapName, `${path}.mapName`),
    status: catalogStatus(data.status, `${path}.status`),
    sourceSha256: sha256(data.sourceSha256, `${path}.sourceSha256`),
    compilerVersion: compilerVersion(data.compilerVersion, `${path}.compilerVersion`),
    manifestSha256: sha256(data.manifestSha256, `${path}.manifestSha256`),
    activationGeneration: positiveInteger(
      data.activationGeneration,
      `${path}.activationGeneration`
    )
  };
}

function nullableCatalogIdentity(
  value: unknown,
  path: string
): MapRuntimeCatalogIdentity | null {
  return value === null ? null : catalogIdentity(value, path);
}

function nullableDesiredActiveIdentity(
  value: unknown,
  path: string
): MapRuntimeDesiredActiveIdentity | null {
  return value === null ? null : desiredActiveIdentity(value, path);
}

function runtimeVerificationSnapshot(
  value: unknown,
  path: string
): MapRuntimeVerificationSnapshot {
  const data = exactRecord(value, path, RUNTIME_VERIFICATION_FIELDS);
  const parsed: MapRuntimeVerificationSnapshot = {
    status: runtimeVerificationStatus(data.status, `${path}.status`),
    required: bool(data.required, `${path}.required`),
    satisfied: bool(data.satisfied, `${path}.satisfied`),
    verificationId: optionalUuid(data.verificationId, `${path}.verificationId`),
    activationCommandId: optionalUuid(
      data.activationCommandId,
      `${path}.activationCommandId`
    ),
    mapServiceEvidence:
      data.mapServiceEvidence === null || data.mapServiceEvidence === "LIVE_PROBE"
        ? data.mapServiceEvidence
        : (() => {
            throw new Error(`${path}.mapServiceEvidence 必须是 LIVE_PROBE 或 null`);
          })(),
    adapterEvidence:
      data.adapterEvidence === null ||
      data.adapterEvidence === "EXTERNAL_REFERENCE"
        ? data.adapterEvidence
        : (() => {
            throw new Error(
              `${path}.adapterEvidence 必须是 EXTERNAL_REFERENCE 或 null`
            );
          })(),
    adapterAckCollected: (() => {
      if (data.adapterAckCollected !== false) {
        throw new Error(`${path}.adapterAckCollected 必须为 false`);
      }
      return false as const;
    })(),
    verifiedAt:
      data.verifiedAt === null
        ? null
        : dateTime(data.verifiedAt, `${path}.verifiedAt`),
    freshnessMaxAgeSeconds:
      data.freshnessMaxAgeSeconds === null
        ? null
        : boundedInteger(
            data.freshnessMaxAgeSeconds,
            `${path}.freshnessMaxAgeSeconds`,
            30,
            3600
          ),
    freshUntil:
      data.freshUntil === null
        ? null
        : dateTime(data.freshUntil, `${path}.freshUntil`),
    fresh: bool(data.fresh, `${path}.fresh`)
  };

  const durableEvidencePresent =
    parsed.verificationId !== null &&
    parsed.mapServiceEvidence === "LIVE_PROBE" &&
    parsed.adapterEvidence === "EXTERNAL_REFERENCE" &&
    parsed.verifiedAt !== null &&
    parsed.freshnessMaxAgeSeconds !== null &&
    parsed.freshUntil !== null;
  const noDurableEvidence =
    parsed.verificationId === null &&
    parsed.mapServiceEvidence === null &&
    parsed.adapterEvidence === null &&
    parsed.verifiedAt === null &&
    parsed.freshnessMaxAgeSeconds === null &&
    parsed.freshUntil === null;

  if (parsed.required !== (parsed.activationCommandId !== null)) {
    throw new Error(`${path}.activationCommandId 与 required 不一致`);
  }
  if (
    durableEvidencePresent &&
    parsed.verifiedAt &&
    parsed.freshnessMaxAgeSeconds !== null &&
    parsed.freshUntil
  ) {
    assertFreshnessDeadline(
      parsed.verifiedAt,
      parsed.freshnessMaxAgeSeconds,
      parsed.freshUntil,
      path
    );
  }

  if (
    parsed.status === "NOT_REQUIRED" &&
    (!noDurableEvidence || parsed.required || parsed.satisfied || parsed.fresh)
  ) {
    throw new Error(`${path}.NOT_REQUIRED 状态字段不一致`);
  }
  if (
    parsed.status === "RELOAD_REQUIRED" &&
    (!noDurableEvidence || !parsed.required || parsed.satisfied || parsed.fresh)
  ) {
    throw new Error(`${path}.RELOAD_REQUIRED 状态字段不一致`);
  }
  if (
    parsed.status === "FRESH" &&
    (!durableEvidencePresent || !parsed.required || !parsed.satisfied || !parsed.fresh)
  ) {
    throw new Error(`${path}.FRESH 状态字段不一致`);
  }
  if (
    parsed.status === "EXPIRED" &&
    (!durableEvidencePresent || !parsed.required || parsed.satisfied || parsed.fresh)
  ) {
    throw new Error(`${path}.EXPIRED 状态字段不一致`);
  }
  return parsed;
}

function maintenanceWindow(value: unknown, path: string): MapMaintenanceWindow {
  const data = exactRecord(value, path, WINDOW_FIELDS);
  const parsed: MapMaintenanceWindow = {
    windowId: uuid(data.windowId, `${path}.windowId`),
    siteCode: nonBlankString(data.siteCode, `${path}.siteCode`),
    status:
      data.status === "OPEN" || data.status === "CLOSED"
        ? data.status
        : (() => {
            throw new Error(`${path}.status 必须是 OPEN 或 CLOSED`);
          })(),
    openedBy: nonBlankString(data.openedBy, `${path}.openedBy`),
    openReason: nonBlankString(data.openReason, `${path}.openReason`),
    changeReference: nonBlankString(
      data.changeReference,
      `${path}.changeReference`
    ),
    openedAt: dateTime(data.openedAt, `${path}.openedAt`),
    closedBy: optionalString(data.closedBy, `${path}.closedBy`),
    closeReason: optionalString(data.closeReason, `${path}.closeReason`),
    verificationReference: optionalString(
      data.verificationReference,
      `${path}.verificationReference`
    ),
    runtimeVerificationId: optionalUuid(
      data.runtimeVerificationId,
      `${path}.runtimeVerificationId`
    ),
    closedAt:
      data.closedAt === null ? null : dateTime(data.closedAt, `${path}.closedAt`)
  };
  const closedFields = [
    parsed.closedBy,
    parsed.closeReason,
    parsed.verificationReference,
    parsed.runtimeVerificationId,
    parsed.closedAt
  ];
  if (parsed.status === "OPEN" && closedFields.some((field) => field !== null)) {
    throw new Error(`${path} OPEN 窗口的关闭字段必须全部为 null`);
  }
  if (
    parsed.status === "CLOSED" &&
    [
      parsed.closedBy,
      parsed.closeReason,
      parsed.verificationReference,
      parsed.closedAt
    ].some(
      (field) => field === null || (typeof field === "string" && field.trim() === "")
    )
  ) {
    throw new Error(`${path} CLOSED 窗口必须包含完整关闭记录`);
  }
  return parsed;
}

function blockers(value: unknown, path: string): MapMaintenanceBlockers {
  const data = exactRecord(value, path, BLOCKER_FIELDS);
  const parsed: MapMaintenanceBlockers = {
    nonTerminalOrders: nonNegativeInteger(
      data.nonTerminalOrders,
      `${path}.nonTerminalOrders`
    ),
    pendingOutbox: nonNegativeInteger(data.pendingOutbox, `${path}.pendingOutbox`),
    inFlightOutbox: nonNegativeInteger(
      data.inFlightOutbox,
      `${path}.inFlightOutbox`
    ),
    failedOutbox: nonNegativeInteger(data.failedOutbox, `${path}.failedOutbox`),
    startingSimulations: nonNegativeInteger(
      data.startingSimulations,
      `${path}.startingSimulations`
    ),
    runningSimulations: nonNegativeInteger(
      data.runningSimulations,
      `${path}.runningSimulations`
    ),
    clear: bool(data.clear, `${path}.clear`)
  };
  const countsClear = [
    parsed.nonTerminalOrders,
    parsed.pendingOutbox,
    parsed.inFlightOutbox,
    parsed.failedOutbox,
    parsed.startingSimulations,
    parsed.runningSimulations
  ].every((count) => count === 0);
  if (parsed.clear !== countsClear) {
    throw new Error(`${path}.clear 与 blocker 计数不一致`);
  }
  return parsed;
}

function actionReadiness(
  value: unknown,
  path: string
): MapRuntimeActionReadiness {
  const data = exactRecord(value, path, ACTION_FIELDS);
  if (!Array.isArray(data.reasons)) throw new Error(`${path}.reasons 必须是数组`);
  const reasons = data.reasons.map((reason, index) =>
    nonBlankString(reason, `${path}.reasons[${index}]`)
  );
  if (new Set(reasons).size !== reasons.length) {
    throw new Error(`${path}.reasons 不得重复`);
  }
  const parsed: MapRuntimeActionReadiness = {
    target: nullableCatalogIdentity(data.target, `${path}.target`),
    artifactReady: bool(data.artifactReady, `${path}.artifactReady`),
    eligible: bool(data.eligible, `${path}.eligible`),
    reasons
  };
  if (parsed.eligible !== (parsed.reasons.length === 0)) {
    throw new Error(`${path}.eligible 与 reasons 不一致`);
  }
  if (parsed.target === null && parsed.artifactReady) {
    throw new Error(`${path} 无 target 时 artifactReady 必须为 false`);
  }
  if (parsed.eligible && (!parsed.target || !parsed.artifactReady)) {
    throw new Error(`${path} eligible 时必须存在已校验 artifact target`);
  }
  return parsed;
}

function sameCatalogIdentity(
  left: MapRuntimeCatalogIdentity | null,
  right: MapRuntimeCatalogIdentity | null
): boolean {
  if (left === null || right === null) return left === right;
  return CATALOG_FIELDS.every((field) => left[field] === right[field]);
}

function successfulEnvelope(payload: unknown, path: string): Record<string, unknown> {
  const root = exactRecord(payload, path, ["success", "data", "error", "requestId"]);
  if (root.success !== true) throw new Error(`${path}.success 必须为 true`);
  if (root.error !== null) throw new Error(`${path}.error 必须为 null`);
  nonBlankString(root.requestId, `${path}.requestId`);
  return root;
}

export function parseMapMaintenanceSnapshotEnvelope(
  payload: unknown
): MapMaintenanceSnapshot {
  const root = successfulEnvelope(payload, "maintenance");
  const data = exactRecord(root.data, "maintenance.data", SNAPSHOT_FIELDS);
  const siteCode = nonBlankString(data.siteCode, "maintenance.data.siteCode");
  const runtimeVerification = runtimeVerificationSnapshot(
    data.runtimeVerification,
    "maintenance.data.runtimeVerification"
  );
  const parsed: MapMaintenanceSnapshot = {
    siteCode,
    principal: nonBlankString(data.principal, "maintenance.data.principal"),
    window:
      data.window === null
        ? null
        : maintenanceWindow(data.window, "maintenance.data.window"),
    active: nullableDesiredActiveIdentity(data.active, "maintenance.data.active"),
    previous: nullableCatalogIdentity(data.previous, "maintenance.data.previous"),
    currentPublished: nullableCatalogIdentity(
      data.currentPublished,
      "maintenance.data.currentPublished"
    ),
    blockers: blockers(data.blockers, "maintenance.data.blockers"),
    actions: (() => {
      const actions = exactRecord(data.actions, "maintenance.data.actions", [
        "activate",
        "rollback"
      ]);
      return {
        activate: actionReadiness(
          actions.activate,
          "maintenance.data.actions.activate"
        ),
        rollback: actionReadiness(
          actions.rollback,
          "maintenance.data.actions.rollback"
        )
      };
    })(),
    observedAt: dateTime(data.observedAt, "maintenance.data.observedAt"),
    runtimeVerification,
    runtimeReloadRequired: bool(
      data.runtimeReloadRequired,
      "maintenance.data.runtimeReloadRequired"
    ),
    runtimeReverificationRequired: bool(
      data.runtimeReverificationRequired,
      "maintenance.data.runtimeReverificationRequired"
    ),
    onlineRolloutPerformed: (() => {
      if (data.onlineRolloutPerformed !== false) {
        throw new Error("maintenance.data.onlineRolloutPerformed 必须为 false");
      }
      return false as const;
    })()
  };

  for (const [name, identity] of [
    ["active", parsed.active],
    ["previous", parsed.previous],
    ["currentPublished", parsed.currentPublished]
  ] as const) {
    if (identity && identity.siteCode !== siteCode) {
      throw new Error(`maintenance.data.${name}.siteCode 与快照 Site 不一致`);
    }
  }
  if (parsed.window) {
    if (parsed.window.siteCode !== siteCode || parsed.window.status !== "OPEN") {
      throw new Error("maintenance.data.window 必须是当前 Site 的 OPEN 窗口");
    }
  }
  if (
    parsed.runtimeReloadRequired !==
    (parsed.runtimeVerification.status === "RELOAD_REQUIRED")
  ) {
    throw new Error(
      "maintenance.data.runtimeReloadRequired 与 runtimeVerification 状态不一致"
    );
  }
  if (
    parsed.runtimeReverificationRequired !==
    (parsed.runtimeVerification.status === "EXPIRED")
  ) {
    throw new Error(
      "maintenance.data.runtimeReverificationRequired 与 runtimeVerification 状态不一致"
    );
  }
  if (
    parsed.runtimeVerification.required &&
    (!parsed.window || !parsed.active)
  ) {
    throw new Error(
      "maintenance.data.runtimeVerification.required 需要 OPEN window 和 ACTIVE identity"
    );
  }
  if (
    parsed.currentPublished &&
    parsed.currentPublished.status !== "PUBLISHED"
  ) {
    throw new Error("maintenance.data.currentPublished.status 必须为 PUBLISHED");
  }
  if (
    !sameCatalogIdentity(
      parsed.actions.activate.target,
      parsed.currentPublished
    ) ||
    !sameCatalogIdentity(parsed.actions.rollback.target, parsed.previous)
  ) {
    throw new Error("maintenance.data.actions target 与数据库 catalog identity 不一致");
  }
  return parsed;
}

export function parseMapMaintenanceWindowListEnvelope(
  payload: unknown
): MapMaintenanceWindow[] {
  const root = successfulEnvelope(payload, "maintenanceWindows");
  const data = exactRecord(root.data, "maintenanceWindows.data", ["items"]);
  if (!Array.isArray(data.items) || data.items.length > 100) {
    throw new Error("maintenanceWindows.data.items 必须是不超过 100 项的数组");
  }
  return data.items.map((item, index) =>
    maintenanceWindow(item, `maintenanceWindows.data.items[${index}]`)
  );
}

function activationEventTarget(
  value: unknown,
  path: string
): MapActivationEventTarget {
  const data = exactRecord(value, path, EVENT_TARGET_FIELDS);
  return {
    mapVersionId: uuid(data.mapVersionId, `${path}.mapVersionId`),
    mapVersion: text(data.mapVersion, `${path}.mapVersion`),
    sourceSha256: sha256(data.sourceSha256, `${path}.sourceSha256`),
    compilerVersion: nonBlankString(
      data.compilerVersion,
      `${path}.compilerVersion`
    ),
    manifestSha256: sha256(data.manifestSha256, `${path}.manifestSha256`)
  };
}

function activationEvent(value: unknown, path: string): MapActivationEvent {
  const data = exactRecord(value, path, EVENT_FIELDS);
  return {
    activationEventId: uuid(data.activationEventId, `${path}.activationEventId`),
    siteCode: nonBlankString(data.siteCode, `${path}.siteCode`),
    operation:
      data.operation === "ACTIVATE" || data.operation === "ROLLBACK"
        ? data.operation
        : (() => {
            throw new Error(`${path}.operation 必须是 ACTIVATE 或 ROLLBACK`);
          })(),
    mode: (() => {
      if (data.mode !== "MAINTENANCE_WINDOW") {
        throw new Error(`${path}.mode 必须是 MAINTENANCE_WINDOW`);
      }
      return "MAINTENANCE_WINDOW" as const;
    })(),
    target: activationEventTarget(data.target, `${path}.target`),
    previousMapVersionId:
      data.previousMapVersionId === null
        ? null
        : uuid(data.previousMapVersionId, `${path}.previousMapVersionId`),
    generation: positiveInteger(data.generation, `${path}.generation`),
    activatedBy: nonBlankString(data.activatedBy, `${path}.activatedBy`),
    reason: optionalString(data.reason, `${path}.reason`),
    createdAt: dateTime(data.createdAt, `${path}.createdAt`)
  };
}

export function parseMapActivationEventListEnvelope(
  payload: unknown
): MapActivationEvent[] {
  const root = successfulEnvelope(payload, "activationEvents");
  const data = exactRecord(root.data, "activationEvents.data", ["items"]);
  if (!Array.isArray(data.items) || data.items.length > 100) {
    throw new Error("activationEvents.data.items 必须是不超过 100 项的数组");
  }
  return data.items.map((item, index) =>
    activationEvent(item, `activationEvents.data.items[${index}]`)
  );
}

export function parseMapRuntimeVerificationAuditEnvelope(
  payload: unknown
): MapRuntimeVerificationAuditReceipt {
  const root = successfulEnvelope(payload, "runtimeVerificationAudit");
  return runtimeVerificationAudit(
    root.data,
    "runtimeVerificationAudit.data"
  );
}

export function parseMapRuntimeVerificationListEnvelope(
  payload: unknown
): MapRuntimeVerificationAuditReceipt[] {
  const root = successfulEnvelope(payload, "runtimeVerifications");
  const data = exactRecord(root.data, "runtimeVerifications.data", ["items"]);
  if (!Array.isArray(data.items) || data.items.length > 100) {
    throw new Error(
      "runtimeVerifications.data.items 必须是不超过 100 项的数组"
    );
  }
  const items = data.items.map((item, index) =>
    runtimeVerificationAudit(
      item,
      `runtimeVerifications.data.items[${index}]`
    )
  );
  const identities = new Set<string>();
  items.forEach((item, index) => {
    if (identities.has(item.verificationId)) {
      throw new Error("runtimeVerifications.data.items 不得包含重复 verificationId");
    }
    identities.add(item.verificationId);
    const previous = items[index - 1];
    if (previous && Date.parse(previous.verifiedAt) < Date.parse(item.verifiedAt)) {
      throw new Error("runtimeVerifications.data.items 必须按 verifiedAt newest-first");
    }
  });
  return items;
}

export function parseMapMaintenanceMutationEnvelope(
  payload: unknown,
  operation: "open" | "close",
  status: number
): MapMaintenanceWindowMutationReceipt {
  const root = successfulEnvelope(payload, "maintenanceMutation");
  const data = exactRecord(root.data, "maintenanceMutation.data", [
    "window",
    "idempotentReplay",
    "admissionPaused"
  ]);
  const parsed: MapMaintenanceWindowMutationReceipt = {
    window: maintenanceWindow(data.window, "maintenanceMutation.data.window"),
    idempotentReplay: bool(
      data.idempotentReplay,
      "maintenanceMutation.data.idempotentReplay"
    ),
    admissionPaused: bool(
      data.admissionPaused,
      "maintenanceMutation.data.admissionPaused"
    )
  };
  if (operation === "open") {
    if (
      (status === 201 &&
        (parsed.idempotentReplay || parsed.window.status !== "OPEN")) ||
      (status === 200 && !parsed.idempotentReplay) ||
      (status !== 200 && status !== 201)
    ) {
      throw new Error("open 回执状态与 idempotentReplay 不一致");
    }
  } else if (status !== 200 || parsed.window.status !== "CLOSED") {
    throw new Error("close 回执必须是 HTTP 200 的 CLOSED 窗口");
  }
  return parsed;
}

export function parseMapActivationExecutionEnvelope(
  payload: unknown,
  expected: MapActivationExecutionExpectation,
  status: number
): MapActivationExecutionReceipt {
  const root = successfulEnvelope(payload, "activationExecution");
  const data = exactRecord(
    root.data,
    "activationExecution.data",
    EXECUTION_RECEIPT_FIELDS
  );
  const path = "activationExecution.data";
  const target = parseCatalogFence(data.target, `${path}.target`);
  const parsed: MapActivationExecutionReceipt = {
    commandId: uuid(data.commandId, `${path}.commandId`),
    activationEventId: uuid(
      data.activationEventId,
      `${path}.activationEventId`
    ),
    operation: activationOperation(data.operation, `${path}.operation`),
    siteCode: nonBlankString(data.siteCode, `${path}.siteCode`),
    windowId: uuid(data.windowId, `${path}.windowId`),
    target,
    previousMapVersionId:
      data.previousMapVersionId === null
        ? null
        : uuid(data.previousMapVersionId, `${path}.previousMapVersionId`),
    activationGeneration: positiveInteger(
      data.activationGeneration,
      `${path}.activationGeneration`
    ),
    executedBy: nonBlankString(data.executedBy, `${path}.executedBy`),
    reason: nonBlankString(data.reason, `${path}.reason`),
    approvalReference: nonBlankString(
      data.approvalReference,
      `${path}.approvalReference`
    ),
    executedAt: dateTime(data.executedAt, `${path}.executedAt`),
    idempotentReplay: bool(data.idempotentReplay, `${path}.idempotentReplay`),
    runtimeChanged: (() => {
      if (data.runtimeChanged !== true) {
        throw new Error(`${path}.runtimeChanged 必须为 true`);
      }
      return true as const;
    })(),
    runtimeReloadRequired: (() => {
      if (data.runtimeReloadRequired !== true) {
        throw new Error(`${path}.runtimeReloadRequired 必须为 true`);
      }
      return true as const;
    })(),
    onlineRolloutPerformed: (() => {
      if (data.onlineRolloutPerformed !== false) {
        throw new Error(`${path}.onlineRolloutPerformed 必须为 false`);
      }
      return false as const;
    })()
  };

  const expectedPreviousId = expected.expectedActive?.mapVersionId ?? null;
  const expectedGeneration =
    (expected.expectedActive?.activationGeneration ?? 0) + 1;
  if (
    parsed.operation !== expected.operation ||
    parsed.siteCode !== expected.siteCode ||
    parsed.windowId !== expected.windowId ||
    parsed.executedBy !== expected.executedBy ||
    parsed.target.mapVersionId !== expected.target.mapVersionId ||
    parsed.target.sourceSha256 !== expected.target.sourceSha256 ||
    parsed.target.manifestSha256 !== expected.target.manifestSha256
  ) {
    throw new Error(
      "activation execution 回执与已确认的操作、principal 或 target identity 不一致"
    );
  }
  if (
    parsed.previousMapVersionId !== expectedPreviousId ||
    parsed.activationGeneration !== expectedGeneration
  ) {
    throw new Error("activation execution 回执与 expectedActive generation fence 不一致");
  }
  if (
    parsed.reason !== expected.reason ||
    parsed.approvalReference !== expected.approvalReference
  ) {
    throw new Error("activation execution 回执与已确认的审计字段不一致");
  }
  if (
    (status === 201 && parsed.idempotentReplay) ||
    (status === 200 && !parsed.idempotentReplay) ||
    (status !== 200 && status !== 201)
  ) {
    throw new Error("activation execution 回执状态与 idempotentReplay 不一致");
  }
  return parsed;
}

function observedMapServiceIdentity(
  value: unknown,
  path: string
): MapRuntimeObservedMapServiceIdentity {
  const data = exactRecord(value, path, OBSERVED_MAP_SERVICE_FIELDS);
  return {
    mapVersionId: uuid(data.mapVersionId, `${path}.mapVersionId`),
    mapVersion: text(data.mapVersion, `${path}.mapVersion`),
    sourceSha256: sha256(data.sourceSha256, `${path}.sourceSha256`),
    compilerVersion: compilerVersion(
      data.compilerVersion,
      `${path}.compilerVersion`
    ),
    manifestSha256: sha256(data.manifestSha256, `${path}.manifestSha256`),
    activationGeneration: positiveInteger(
      data.activationGeneration,
      `${path}.activationGeneration`
    )
  };
}

function sameActiveFence(
  left: MapActiveCatalogFence,
  right: MapActiveCatalogFence
): boolean {
  return (
    left.mapVersionId === right.mapVersionId &&
    left.sourceSha256 === right.sourceSha256 &&
    left.manifestSha256 === right.manifestSha256 &&
    left.activationGeneration === right.activationGeneration
  );
}

function runtimeVerificationAuditFromData(
  data: Record<string, unknown>,
  path: string
): MapRuntimeVerificationAuditReceipt {
  const parsed: MapRuntimeVerificationAuditReceipt = {
    verificationId: uuid(data.verificationId, `${path}.verificationId`),
    windowId: uuid(data.windowId, `${path}.windowId`),
    activationCommandId: uuid(
      data.activationCommandId,
      `${path}.activationCommandId`
    ),
    siteCode: nonBlankString(data.siteCode, `${path}.siteCode`),
    expectedActive: parseActiveCatalogFence(
      data.expectedActive,
      `${path}.expectedActive`
    ),
    observedMapService: observedMapServiceIdentity(
      data.observedMapService,
      `${path}.observedMapService`
    ),
    mapServiceInstanceId: nonBlankString(
      data.mapServiceInstanceId,
      `${path}.mapServiceInstanceId`
    ),
    verifiedBy: nonBlankString(data.verifiedBy, `${path}.verifiedBy`),
    reason: nonBlankString(data.reason, `${path}.reason`),
    adapterEvidenceReference: nonBlankString(
      data.adapterEvidenceReference,
      `${path}.adapterEvidenceReference`
    ),
    verifiedAt: dateTime(data.verifiedAt, `${path}.verifiedAt`),
    freshnessMaxAgeSeconds: boundedInteger(
      data.freshnessMaxAgeSeconds,
      `${path}.freshnessMaxAgeSeconds`,
      30,
      3600
    ),
    freshUntil: dateTime(data.freshUntil, `${path}.freshUntil`),
    fresh: bool(data.fresh, `${path}.fresh`),
    mapServiceVerifiedBySystem: (() => {
      if (data.mapServiceVerifiedBySystem !== true) {
        throw new Error(`${path}.mapServiceVerifiedBySystem 必须为 true`);
      }
      return true as const;
    })(),
    manifestPathVerifiedBy: (() => {
      if (data.manifestPathVerifiedBy !== "MAP_SERVICE_DB_BUNDLE_LOAD") {
        throw new Error(
          `${path}.manifestPathVerifiedBy 必须为 MAP_SERVICE_DB_BUNDLE_LOAD`
        );
      }
      return "MAP_SERVICE_DB_BUNDLE_LOAD" as const;
    })(),
    adapterEvidenceKind: (() => {
      if (data.adapterEvidenceKind !== "EXTERNAL_REFERENCE") {
        throw new Error(
          `${path}.adapterEvidenceKind 必须为 EXTERNAL_REFERENCE`
        );
      }
      return "EXTERNAL_REFERENCE" as const;
    })(),
    adapterVerifiedBySystem: (() => {
      if (data.adapterVerifiedBySystem !== false) {
        throw new Error(`${path}.adapterVerifiedBySystem 必须为 false`);
      }
      return false as const;
    })(),
    adapterAckCollected: (() => {
      if (data.adapterAckCollected !== false) {
        throw new Error(`${path}.adapterAckCollected 必须为 false`);
      }
      return false as const;
    })(),
    runtimeReloadRequired: (() => {
      if (data.runtimeReloadRequired !== false) {
        throw new Error(`${path}.runtimeReloadRequired 必须为 false`);
      }
      return false as const;
    })(),
    onlineRolloutPerformed: (() => {
      if (data.onlineRolloutPerformed !== false) {
        throw new Error(`${path}.onlineRolloutPerformed 必须为 false`);
      }
      return false as const;
    })()
  };

  if (!sameActiveFence(parsed.observedMapService, parsed.expectedActive)) {
    throw new Error(
      `${path}.observedMapService loaded identity 与 expectedActive identity 不一致`
    );
  }
  assertFreshnessDeadline(
    parsed.verifiedAt,
    parsed.freshnessMaxAgeSeconds,
    parsed.freshUntil,
    path
  );
  return parsed;
}

function runtimeVerificationAudit(
  value: unknown,
  path: string
): MapRuntimeVerificationAuditReceipt {
  return runtimeVerificationAuditFromData(
    exactRecord(value, path, RUNTIME_VERIFICATION_AUDIT_FIELDS),
    path
  );
}

export function parseMapRuntimeVerificationEnvelope(
  payload: unknown,
  expected: MapRuntimeVerificationExpectation,
  status: number
): MapRuntimeVerificationReceipt {
  const root = successfulEnvelope(payload, "runtimeVerification");
  const data = exactRecord(
    root.data,
    "runtimeVerification.data",
    RUNTIME_VERIFICATION_RECEIPT_FIELDS
  );
  const path = "runtimeVerification.data";
  const parsed: MapRuntimeVerificationReceipt = {
    ...runtimeVerificationAuditFromData(data, path),
    idempotentReplay: bool(data.idempotentReplay, `${path}.idempotentReplay`)
  };

  if (
    parsed.windowId !== expected.windowId ||
    parsed.activationCommandId !== expected.activationCommandId ||
    parsed.siteCode !== expected.siteCode ||
    parsed.verifiedBy !== expected.verifiedBy ||
    parsed.reason !== expected.reason ||
    parsed.adapterEvidenceReference !== expected.adapterEvidenceReference ||
    !sameActiveFence(parsed.expectedActive, expected.expectedActive)
  ) {
    throw new Error(
      "runtime verification 回执与已确认的 window、principal、ACTIVE fence 或审计字段不一致"
    );
  }
  if (
    !sameActiveFence(parsed.observedMapService, expected.expectedActive) ||
    parsed.observedMapService.mapVersion !== expected.expectedMapVersion ||
    parsed.observedMapService.compilerVersion !== expected.expectedCompilerVersion
  ) {
    throw new Error(
      "runtime verification 回执的 Map Service loaded identity 与 expectedActive 不一致"
    );
  }
  if (
    (status === 201 && parsed.idempotentReplay) ||
    (status === 200 && !parsed.idempotentReplay) ||
    (status !== 200 && status !== 201)
  ) {
    throw new Error("runtime verification 回执状态与 idempotentReplay 不一致");
  }
  if (!parsed.fresh && !parsed.idempotentReplay) {
    throw new Error("新 runtime verification 回执必须为 FRESH");
  }
  return parsed;
}

function validateCommandString(
  value: string,
  field: string,
  maximum: number
): string {
  if (
    typeof value !== "string" ||
    value.length === 0 ||
    new TextEncoder().encode(value).length > maximum ||
    value.trim().length === 0 ||
    /[\u0000-\u001f\u007f]/.test(value)
  ) {
    throw new Error(
      `${field} 必须为 1-${maximum} UTF-8 bytes、不能全为空白或包含控制字符`
    );
  }
  return value;
}

function activeFence(
  value: MapActiveCatalogFence | null
): MapActiveCatalogFence | null {
  if (value === null) return null;
  return {
    mapVersionId: uuid(value.mapVersionId, "expectedActive.mapVersionId"),
    sourceSha256: sha256(value.sourceSha256, "expectedActive.sourceSha256"),
    manifestSha256: sha256(value.manifestSha256, "expectedActive.manifestSha256"),
    activationGeneration: positiveInteger(
      value.activationGeneration,
      "expectedActive.activationGeneration"
    )
  };
}

function parseActiveCatalogFence(
  value: unknown,
  path: string
): MapActiveCatalogFence {
  const data = exactRecord(value, path, [
    "mapVersionId",
    "sourceSha256",
    "manifestSha256",
    "activationGeneration"
  ]);
  return {
    mapVersionId: uuid(data.mapVersionId, `${path}.mapVersionId`),
    sourceSha256: sha256(data.sourceSha256, `${path}.sourceSha256`),
    manifestSha256: sha256(data.manifestSha256, `${path}.manifestSha256`),
    activationGeneration: positiveInteger(
      data.activationGeneration,
      `${path}.activationGeneration`
    )
  };
}

function parseCatalogFence(value: unknown, path: string): MapCatalogFence {
  const data = exactRecord(value, path, [
    "mapVersionId",
    "sourceSha256",
    "manifestSha256"
  ]);
  return {
    mapVersionId: uuid(data.mapVersionId, `${path}.mapVersionId`),
    sourceSha256: sha256(data.sourceSha256, `${path}.sourceSha256`),
    manifestSha256: sha256(data.manifestSha256, `${path}.manifestSha256`)
  };
}

export function serializeOpenMapMaintenanceWindow(
  input: OpenMapMaintenanceWindowInput
): string {
  return JSON.stringify({
    reason: validateCommandString(input.reason, "reason", 1024),
    changeReference: validateCommandString(
      input.changeReference,
      "changeReference",
      256
    )
  });
}

export function serializeCloseMapMaintenanceWindow(
  input: CloseMapMaintenanceWindowInput
): string {
  return JSON.stringify({
    reason: validateCommandString(input.reason, "reason", 1024),
    verificationReference: validateCommandString(
      input.verificationReference,
      "verificationReference",
      256
    ),
    expectedActive: activeFence(input.expectedActive),
    runtimeVerificationId:
      input.runtimeVerificationId === null
        ? null
        : uuid(input.runtimeVerificationId, "runtimeVerificationId")
  });
}

export function serializeMapRuntimeVerification(
  input: MapRuntimeVerificationInput
): string {
  const expectedActive = activeFence(input.expectedActive);
  if (!expectedActive) {
    throw new Error("expectedActive 不能为 null");
  }
  return JSON.stringify({
    activationCommandId: uuid(
      input.activationCommandId,
      "activationCommandId"
    ),
    expectedActive,
    adapterEvidenceReference: validateCommandString(
      input.adapterEvidenceReference,
      "adapterEvidenceReference",
      256
    ),
    reason: validateCommandString(input.reason, "reason", 1024)
  });
}

export function serializeMapActivationExecution(
  input: MapActivationExecutionInput
): string {
  return JSON.stringify({
    operation: activationOperation(input.operation, "operation"),
    target: parseCatalogFence(input.target, "target"),
    expectedActive: activeFence(input.expectedActive),
    expectedPublished:
      input.expectedPublished === null
        ? null
        : parseCatalogFence(input.expectedPublished, "expectedPublished"),
    approvalReference: validateCommandString(
      input.approvalReference,
      "approvalReference",
      256
    ),
    reason: validateCommandString(input.reason, "reason", 1024)
  });
}

export function createMapMaintenanceIdempotencyKey(
  operation: "open" | "close" | "activate" | "rollback" | "verify"
): string {
  const generated = globalThis.crypto?.randomUUID?.();
  if (!generated) throw new Error("浏览器不支持安全的 UUID 幂等键生成");
  return `map-maintenance-${operation}-${generated}`;
}

export function activeIdentityFence(
  active: MapRuntimeDesiredActiveIdentity | null
): MapActiveCatalogFence | null {
  if (!active) return null;
  return {
    mapVersionId: active.mapVersionId,
    sourceSha256: active.sourceSha256,
    manifestSha256: active.manifestSha256,
    activationGeneration: active.activationGeneration
  };
}

export function catalogIdentityFence(
  identity: MapRuntimeCatalogIdentity
): MapCatalogFence {
  return {
    mapVersionId: identity.mapVersionId,
    sourceSha256: identity.sourceSha256,
    manifestSha256: identity.manifestSha256
  };
}

function authorization(token: string): string {
  if (
    token.length === 0 ||
    [...token].some((character) => {
      const code = character.charCodeAt(0);
      return code < 0x21 || code > 0x7e;
    })
  ) {
    throw new Error("Bearer token 必须是非空 visible-ASCII，且不能包含空格");
  }
  return `Bearer ${token}`;
}

function validateIdempotencyKey(key: string): string {
  if (
    key.length === 0 ||
    key.length > 128 ||
    [...key].some((character) => {
      const code = character.charCodeAt(0);
      return code < 0x21 || code > 0x7e;
    })
  ) {
    throw new Error("Idempotency-Key 必须是 1-128 个 visible-ASCII 字符");
  }
  return key;
}

async function responsePayload(response: Response): Promise<unknown> {
  try {
    return await response.json();
  } catch {
    throw new MapMaintenanceApiError(
      response.status,
      "INVALID_RESPONSE",
      `Map Runtime Control 返回了无法解析的 HTTP ${response.status} 响应`,
      "unknown"
    );
  }
}

function apiError(payload: unknown, status: number): MapMaintenanceApiError {
  try {
    const root = record(payload, "errorEnvelope");
    const error = record(root.error, "errorEnvelope.error");
    if (root.success !== false || ("data" in root && root.data !== null)) {
      throw new Error("invalid error envelope");
    }
    return new MapMaintenanceApiError(
      status,
      nonBlankString(error.code, "errorEnvelope.error.code"),
      nonBlankString(error.message, "errorEnvelope.error.message"),
      nonBlankString(root.requestId, "errorEnvelope.requestId")
    );
  } catch {
    return new MapMaintenanceApiError(
      status,
      "INVALID_ERROR_ENVELOPE",
      `Map Runtime Control 返回了不符合契约的 HTTP ${status} 错误`,
      "unknown"
    );
  }
}

async function get(
  path: string,
  token: string,
  signal: AbortSignal
): Promise<{ payload: unknown; status: number }> {
  const response = await fetch(`${MAP_RUNTIME_URL}${path}`, {
    method: "GET",
    headers: {
      Accept: "application/json",
      Authorization: authorization(token)
    },
    cache: "no-store",
    signal
  });
  const payload = await responsePayload(response);
  if (!response.ok) throw apiError(payload, response.status);
  return { payload, status: response.status };
}

async function post(
  path: string,
  token: string,
  idempotencyKey: string,
  rawBody: string,
  signal: AbortSignal
): Promise<{ payload: unknown; status: number }> {
  const response = await fetch(`${MAP_RUNTIME_URL}${path}`, {
    method: "POST",
    headers: {
      Accept: "application/json",
      Authorization: authorization(token),
      "Content-Type": "application/json",
      "Idempotency-Key": validateIdempotencyKey(idempotencyKey)
    },
    body: rawBody,
    cache: "no-store",
    signal
  });
  const payload = await responsePayload(response);
  if (!response.ok) throw apiError(payload, response.status);
  return { payload, status: response.status };
}

export async function fetchMapMaintenanceSnapshot(
  token: string,
  signal: AbortSignal
): Promise<MapMaintenanceSnapshot> {
  const response = await get("/maintenance", token, signal);
  if (response.status !== 200) throw new Error("maintenance 必须返回 HTTP 200");
  return parseMapMaintenanceSnapshotEnvelope(response.payload);
}

export async function fetchMapMaintenanceWindows(
  token: string,
  signal: AbortSignal
): Promise<MapMaintenanceWindow[]> {
  const response = await get("/maintenance-windows", token, signal);
  if (response.status !== 200) {
    throw new Error("maintenance-windows 必须返回 HTTP 200");
  }
  return parseMapMaintenanceWindowListEnvelope(response.payload);
}

export async function fetchMapActivationEvents(
  token: string,
  signal: AbortSignal
): Promise<MapActivationEvent[]> {
  const response = await get("/activation-events", token, signal);
  if (response.status !== 200) {
    throw new Error("activation-events 必须返回 HTTP 200");
  }
  return parseMapActivationEventListEnvelope(response.payload);
}

export async function fetchMapRuntimeVerifications(
  token: string,
  signal: AbortSignal
): Promise<MapRuntimeVerificationAuditReceipt[]> {
  const response = await get("/runtime-verifications?limit=20", token, signal);
  if (response.status !== 200) {
    throw new Error("runtime-verifications 必须返回 HTTP 200");
  }
  return parseMapRuntimeVerificationListEnvelope(response.payload);
}

export async function loadMapMaintenanceReadModel(
  token: string,
  signal: AbortSignal
): Promise<MapMaintenanceReadModel> {
  const [snapshot, windows, events, runtimeVerifications] = await Promise.all([
    fetchMapMaintenanceSnapshot(token, signal),
    fetchMapMaintenanceWindows(token, signal),
    fetchMapActivationEvents(token, signal),
    fetchMapRuntimeVerifications(token, signal)
  ]);
  if (
    windows.some((window) => window.siteCode !== snapshot.siteCode) ||
    events.some((event) => event.siteCode !== snapshot.siteCode) ||
    runtimeVerifications.some(
      (verification) => verification.siteCode !== snapshot.siteCode
    )
  ) {
    throw new Error("维护历史、激活事件或 runtime verification 包含其他 Site 数据");
  }
  return { snapshot, windows, events, runtimeVerifications };
}

export async function openMapMaintenanceWindow(
  token: string,
  idempotencyKey: string,
  rawBody: string,
  signal: AbortSignal
): Promise<MapMaintenanceWindowMutationReceipt> {
  const response = await post(
    "/maintenance-windows",
    token,
    idempotencyKey,
    rawBody,
    signal
  );
  return parseMapMaintenanceMutationEnvelope(response.payload, "open", response.status);
}

export async function closeMapMaintenanceWindow(
  token: string,
  windowId: string,
  idempotencyKey: string,
  rawBody: string,
  signal: AbortSignal
): Promise<MapMaintenanceWindowMutationReceipt> {
  const parsedWindowId = uuid(windowId, "windowId");
  const response = await post(
    `/maintenance-windows/${encodeURIComponent(parsedWindowId)}/close`,
    token,
    idempotencyKey,
    rawBody,
    signal
  );
  return parseMapMaintenanceMutationEnvelope(response.payload, "close", response.status);
}

export async function executeMapActivationCommand(
  token: string,
  windowId: string,
  idempotencyKey: string,
  rawBody: string,
  expected: MapActivationExecutionExpectation,
  signal: AbortSignal
): Promise<MapActivationExecutionReceipt> {
  const parsedWindowId = uuid(windowId, "windowId");
  if (parsedWindowId !== expected.windowId) {
    throw new Error("activation execution windowId 与回执预期不一致");
  }
  const response = await post(
    `/maintenance-windows/${encodeURIComponent(parsedWindowId)}/activation-commands`,
    token,
    idempotencyKey,
    rawBody,
    signal
  );
  return parseMapActivationExecutionEnvelope(
    response.payload,
    expected,
    response.status
  );
}

export async function createMapRuntimeVerification(
  token: string,
  windowId: string,
  idempotencyKey: string,
  rawBody: string,
  expected: MapRuntimeVerificationExpectation,
  signal: AbortSignal
): Promise<MapRuntimeVerificationReceipt> {
  const parsedWindowId = uuid(windowId, "windowId");
  if (parsedWindowId !== expected.windowId) {
    throw new Error("runtime verification windowId 与回执预期不一致");
  }
  const response = await post(
    `/maintenance-windows/${encodeURIComponent(parsedWindowId)}/runtime-verifications`,
    token,
    idempotencyKey,
    rawBody,
    signal
  );
  return parseMapRuntimeVerificationEnvelope(
    response.payload,
    expected,
    response.status
  );
}
