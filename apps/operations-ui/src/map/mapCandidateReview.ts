import { parseUiMap } from "./parseUiMap";
import type { UiMap } from "./types";

const MAP_VERSIONS_URL = "/api/v1/maps/versions";
export const MAP_CANDIDATE_COMPILER_VERSION =
  "mhs-map-compiler/0.2.0" as const;
const SHA256_PATTERN = /^[0-9a-f]{64}$/;
const UUID_PATTERN =
  /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;

const COMPILED_IDENTITY_FIELDS = [
  "mapVersionId",
  "siteCode",
  "mapVersion",
  "mapName",
  "status",
  "sourceSha256",
  "compilerVersion",
  "manifestSha256"
] as const;

export type CompiledMapStatus = "VALIDATED" | "PUBLISHED" | "ARCHIVED";
export type MapImpactLevel = "NONE" | "SOFT" | "MEDIUM" | "HARD";
export type MapImpactEntityType =
  | "FLOOR"
  | "WAYPOINT"
  | "SOURCE_LANE"
  | "DIRECTED_LANE"
  | "LOCATION"
  | "PROJECTION";

export interface CompiledMapCandidateIdentity {
  mapVersionId: string;
  siteCode: string;
  mapVersion: string;
  mapName: string;
  status: CompiledMapStatus;
  sourceSha256: string;
  compilerVersion: typeof MAP_CANDIDATE_COMPILER_VERSION;
  manifestSha256: string;
}

export interface ActiveMapCandidateIdentity
  extends CompiledMapCandidateIdentity {
  activationGeneration: number;
}

export interface LoadedMapCandidate {
  candidate: CompiledMapCandidateIdentity;
  uiMap: UiMap;
}

export interface MapImpactCollectionCounts {
  before: number;
  after: number;
  added: number;
  removed: number;
  modified: number;
}

export interface MapCandidateImpactSummary {
  floors: MapImpactCollectionCounts;
  waypoints: MapImpactCollectionCounts;
  sourceLanes: MapImpactCollectionCounts;
  directedLanes: MapImpactCollectionCounts;
  locations: MapImpactCollectionCounts;
  projection: { changed: boolean };
}

export interface MapCandidateImpactChange {
  entityType: MapImpactEntityType;
  entityId: string;
  changeType: "ADDED" | "REMOVED" | "MODIFIED";
  level: Exclude<MapImpactLevel, "NONE">;
  fields: string[];
}

export interface MapCandidateImpact {
  policyVersion: "mhs.map-impact/v1";
  candidate: CompiledMapCandidateIdentity;
  baseline: ActiveMapCandidateIdentity | null;
  currentPublished: CompiledMapCandidateIdentity | null;
  level: MapImpactLevel;
  summary: MapCandidateImpactSummary;
  totalChanges: number;
  changes: MapCandidateImpactChange[];
  changesTruncated: boolean;
  impactSha256: string;
  publishEligible: boolean;
}

export interface MapCandidateReview {
  preview: LoadedMapCandidate;
  impact: MapCandidateImpact;
}

export interface MapPublishActiveFence {
  mapVersionId: string;
  sourceSha256: string;
  manifestSha256: string;
  activationGeneration: number;
}

export interface MapPublishCatalogFence {
  mapVersionId: string;
  sourceSha256: string;
  manifestSha256: string;
}

export interface MapCandidatePublishReceipt {
  candidate: CompiledMapCandidateIdentity;
  impactSha256: string;
  idempotentReplay: boolean;
  runtimeChanged: false;
  active: ActiveMapCandidateIdentity | null;
}

export class MapCandidateReviewApiError extends Error {
  readonly status: number;
  readonly code: string;
  readonly requestId: string;

  constructor(status: number, code: string, message: string, requestId: string) {
    super(message);
    this.name = "MapCandidateReviewApiError";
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
  const data = record(value, path);
  const actual = Object.keys(data).sort();
  const expected = [...fields].sort();
  if (
    actual.length !== expected.length ||
    actual.some((field, index) => field !== expected[index])
  ) {
    throw new Error(`${path} 字段必须严格为 ${expected.join(", ")}`);
  }
  return data;
}

function nonEmptyString(value: unknown, path: string): string {
  if (typeof value !== "string" || value.length === 0) {
    throw new Error(`${path} 必须是非空字符串`);
  }
  return value;
}

function text(value: unknown, path: string): string {
  if (typeof value !== "string") throw new Error(`${path} 必须是字符串`);
  return value;
}

function boolean(value: unknown, path: string): boolean {
  if (typeof value !== "boolean") throw new Error(`${path} 必须是 boolean`);
  return value;
}

function unsignedInteger(value: unknown, path: string): number {
  if (!Number.isSafeInteger(value) || (value as number) < 0) {
    throw new Error(`${path} 必须是非负安全整数`);
  }
  return value as number;
}

function positiveInteger(value: unknown, path: string): number {
  const parsed = unsignedInteger(value, path);
  if (parsed === 0) throw new Error(`${path} 必须大于零`);
  return parsed;
}

function mapVersionId(value: unknown, path: string): string {
  const parsed = nonEmptyString(value, path);
  if (!UUID_PATTERN.test(parsed)) throw new Error(`${path} 必须是 UUID`);
  return parsed;
}

function sha256(value: unknown, path: string): string {
  const parsed = nonEmptyString(value, path);
  if (!SHA256_PATTERN.test(parsed)) {
    throw new Error(`${path} 必须是 64 位小写十六进制 SHA-256`);
  }
  return parsed;
}

function compiledStatus(value: unknown, path: string): CompiledMapStatus {
  const parsed = nonEmptyString(value, path);
  if (
    parsed !== "VALIDATED" &&
    parsed !== "PUBLISHED" &&
    parsed !== "ARCHIVED"
  ) {
    throw new Error(`${path} 必须是 compiled map status`);
  }
  return parsed;
}

function compilerVersion(
  value: unknown,
  path: string
): typeof MAP_CANDIDATE_COMPILER_VERSION {
  const parsed = nonEmptyString(value, path);
  if (parsed !== MAP_CANDIDATE_COMPILER_VERSION) {
    throw new Error(`${path} 必须是 ${MAP_CANDIDATE_COMPILER_VERSION}`);
  }
  return parsed;
}

function impactLevel(value: unknown, path: string): MapImpactLevel {
  const parsed = nonEmptyString(value, path);
  if (
    parsed !== "NONE" &&
    parsed !== "SOFT" &&
    parsed !== "MEDIUM" &&
    parsed !== "HARD"
  ) {
    throw new Error(`${path} 必须是 NONE/SOFT/MEDIUM/HARD`);
  }
  return parsed;
}

function compiledIdentity(
  value: unknown,
  path: string
): CompiledMapCandidateIdentity {
  const data = exactRecord(value, path, COMPILED_IDENTITY_FIELDS);
  return compiledIdentityData(data, path);
}

function compiledIdentityData(
  data: Record<string, unknown>,
  path: string
): CompiledMapCandidateIdentity {
  return {
    mapVersionId: mapVersionId(data.mapVersionId, `${path}.mapVersionId`),
    siteCode: nonEmptyString(data.siteCode, `${path}.siteCode`),
    mapVersion: nonEmptyString(data.mapVersion, `${path}.mapVersion`),
    mapName: text(data.mapName, `${path}.mapName`),
    status: compiledStatus(data.status, `${path}.status`),
    sourceSha256: sha256(data.sourceSha256, `${path}.sourceSha256`),
    compilerVersion: compilerVersion(data.compilerVersion, `${path}.compilerVersion`),
    manifestSha256: sha256(data.manifestSha256, `${path}.manifestSha256`)
  };
}

function activeIdentity(
  value: unknown,
  path: string
): ActiveMapCandidateIdentity {
  const data = exactRecord(value, path, [
    ...COMPILED_IDENTITY_FIELDS,
    "activationGeneration"
  ]);
  const identity = compiledIdentityData(data, path);
  if (identity.status !== "PUBLISHED" && identity.status !== "ARCHIVED") {
    throw new Error(`${path}.status 必须是 PUBLISHED 或 ARCHIVED`);
  }
  return {
    ...identity,
    activationGeneration: positiveInteger(
      data.activationGeneration,
      `${path}.activationGeneration`
    )
  };
}

function nullable<T>(
  value: unknown,
  parser: (value: unknown, path: string) => T,
  path: string
): T | null {
  return value === null ? null : parser(value, path);
}

function collectionCounts(
  value: unknown,
  path: string
): MapImpactCollectionCounts {
  const data = exactRecord(value, path, [
    "before",
    "after",
    "added",
    "removed",
    "modified"
  ]);
  const counts = {
    before: unsignedInteger(data.before, `${path}.before`),
    after: unsignedInteger(data.after, `${path}.after`),
    added: unsignedInteger(data.added, `${path}.added`),
    removed: unsignedInteger(data.removed, `${path}.removed`),
    modified: unsignedInteger(data.modified, `${path}.modified`)
  };
  if (
    counts.removed > counts.before ||
    counts.added > counts.after ||
    counts.modified > counts.before - counts.removed ||
    counts.modified > counts.after - counts.added ||
    counts.before - counts.removed + counts.added !== counts.after
  ) {
    throw new Error(`${path} before/after 与 added/removed 不一致`);
  }
  return counts;
}

function impactSummary(
  value: unknown,
  path: string
): MapCandidateImpactSummary {
  const data = exactRecord(value, path, [
    "floors",
    "waypoints",
    "sourceLanes",
    "directedLanes",
    "locations",
    "projection"
  ]);
  const projection = exactRecord(
    data.projection,
    `${path}.projection`,
    ["changed"]
  );
  return {
    floors: collectionCounts(data.floors, `${path}.floors`),
    waypoints: collectionCounts(data.waypoints, `${path}.waypoints`),
    sourceLanes: collectionCounts(data.sourceLanes, `${path}.sourceLanes`),
    directedLanes: collectionCounts(
      data.directedLanes,
      `${path}.directedLanes`
    ),
    locations: collectionCounts(data.locations, `${path}.locations`),
    projection: {
      changed: boolean(projection.changed, `${path}.projection.changed`)
    }
  };
}

function impactEntityType(value: unknown, path: string): MapImpactEntityType {
  const parsed = nonEmptyString(value, path);
  if (
    parsed !== "FLOOR" &&
    parsed !== "WAYPOINT" &&
    parsed !== "SOURCE_LANE" &&
    parsed !== "DIRECTED_LANE" &&
    parsed !== "LOCATION" &&
    parsed !== "PROJECTION"
  ) {
    throw new Error(`${path} entity type 不受支持`);
  }
  return parsed;
}

function impactChange(
  value: unknown,
  path: string
): MapCandidateImpactChange {
  const data = exactRecord(value, path, [
    "entityType",
    "entityId",
    "changeType",
    "level",
    "fields"
  ]);
  const parsedChangeType = nonEmptyString(data.changeType, `${path}.changeType`);
  if (
    parsedChangeType !== "ADDED" &&
    parsedChangeType !== "REMOVED" &&
    parsedChangeType !== "MODIFIED"
  ) {
    throw new Error(`${path}.changeType 不受支持`);
  }
  const parsedLevel = impactLevel(data.level, `${path}.level`);
  if (parsedLevel === "NONE") throw new Error(`${path}.level 不能是 NONE`);
  if (!Array.isArray(data.fields)) throw new Error(`${path}.fields 必须是数组`);
  const fields = data.fields.map((field, index) =>
    nonEmptyString(field, `${path}.fields[${index}]`)
  );
  if (new Set(fields).size !== fields.length) {
    throw new Error(`${path}.fields 不能重复`);
  }
  if (fields.some((field, index) => index > 0 && fields[index - 1] >= field)) {
    throw new Error(`${path}.fields 必须按字典序严格排序`);
  }
  if (fields.length === 0) {
    throw new Error(`${path}.fields 不能为空`);
  }
  return {
    entityType: impactEntityType(data.entityType, `${path}.entityType`),
    entityId: nonEmptyString(data.entityId, `${path}.entityId`),
    changeType: parsedChangeType,
    level: parsedLevel,
    fields
  };
}

function compareStrings(left: string, right: string): number {
  return left < right ? -1 : left > right ? 1 : 0;
}

function compareStringLists(left: string[], right: string[]): number {
  const common = Math.min(left.length, right.length);
  for (let index = 0; index < common; index += 1) {
    const compared = compareStrings(left[index], right[index]);
    if (compared !== 0) return compared;
  }
  return left.length - right.length;
}

function compareImpactChanges(
  left: MapCandidateImpactChange,
  right: MapCandidateImpactChange
): number {
  return (
    compareStrings(left.entityType, right.entityType) ||
    compareStrings(left.entityId, right.entityId) ||
    compareStrings(left.changeType, right.changeType) ||
    compareStringLists(left.fields, right.fields)
  );
}

function assertChangeSummaryMatches(
  changes: MapCandidateImpactChange[],
  summary: MapCandidateImpactSummary,
  truncated: boolean
): void {
  const byEntity: Record<
    Exclude<MapImpactEntityType, "PROJECTION">,
    MapImpactCollectionCounts
  > = {
    FLOOR: summary.floors,
    WAYPOINT: summary.waypoints,
    SOURCE_LANE: summary.sourceLanes,
    DIRECTED_LANE: summary.directedLanes,
    LOCATION: summary.locations
  };
  const observed = new Map<
    Exclude<MapImpactEntityType, "PROJECTION">,
    { added: number; removed: number; modified: number }
  >();
  let projectionChanges = 0;
  for (const change of changes) {
    if (change.entityType === "PROJECTION") {
      projectionChanges += 1;
      continue;
    }
    const counts = observed.get(change.entityType) ?? {
      added: 0,
      removed: 0,
      modified: 0
    };
    if (change.changeType === "ADDED") counts.added += 1;
    if (change.changeType === "REMOVED") counts.removed += 1;
    if (change.changeType === "MODIFIED") counts.modified += 1;
    observed.set(change.entityType, counts);
  }
  for (const [entityType, expected] of Object.entries(byEntity) as Array<
    [keyof typeof byEntity, MapImpactCollectionCounts]
  >) {
    const actual = observed.get(entityType) ?? {
      added: 0,
      removed: 0,
      modified: 0
    };
    const fields = ["added", "removed", "modified"] as const;
    if (
      fields.some((field) =>
        truncated ? actual[field] > expected[field] : actual[field] !== expected[field]
      )
    ) {
      throw new Error(`${entityType} changes 与 summary 不一致`);
    }
  }
  if (
    projectionChanges > 1 ||
    (!truncated && projectionChanges !== (summary.projection.changed ? 1 : 0)) ||
    (projectionChanges === 1 && !summary.projection.changed)
  ) {
    throw new Error("PROJECTION changes 与 summary 不一致");
  }
}

function parseSuccessEnvelope(payload: unknown, status: number): unknown {
  const envelope = exactRecord(payload, "API response", [
    "success",
    "data",
    "error",
    "requestId"
  ]);
  const requestId = nonEmptyString(envelope.requestId, "API response.requestId");
  if (envelope.success === false) {
    if (envelope.data !== null) {
      throw new Error("候选地图失败 envelope 的 data 必须为 null");
    }
    const error = record(envelope.error, "API response.error");
    throw new MapCandidateReviewApiError(
      status,
      nonEmptyString(error.code, "API response.error.code"),
      nonEmptyString(error.message, "API response.error.message"),
      requestId
    );
  }
  if (envelope.success !== true || envelope.error !== null) {
    throw new Error("候选地图 API success/error envelope 非法");
  }
  return envelope.data;
}

async function requestData(url: string, init: RequestInit): Promise<unknown> {
  const response = await fetch(url, { cache: "no-store", ...init });
  let payload: unknown;
  try {
    payload = await response.json();
  } catch {
    throw new Error(`${url} 返回了非 JSON 响应 (${response.status})`);
  }
  const data = parseSuccessEnvelope(payload, response.status);
  if (!response.ok) {
    throw new Error(`${url} 请求失败 (${response.status})`);
  }
  if (response.status !== 200) {
    throw new Error(`${url} 成功响应必须使用 HTTP 200`);
  }
  return data;
}

function candidateUrl(id: string, suffix: "ui-map" | "impact" | "publish") {
  return `${MAP_VERSIONS_URL}/${encodeURIComponent(
    mapVersionId(id, "mapVersionId")
  )}/${suffix}`;
}

function identityHeaders(candidate: CompiledMapCandidateIdentity) {
  return {
    Accept: "application/json",
    "X-Map-Source-Sha256": sha256(
      candidate.sourceSha256,
      "X-Map-Source-Sha256"
    ),
    "X-Map-Manifest-Sha256": sha256(
      candidate.manifestSha256,
      "X-Map-Manifest-Sha256"
    )
  };
}

export function sameCompiledIdentity(
  left: CompiledMapCandidateIdentity,
  right: CompiledMapCandidateIdentity,
  includeStatus = true
): boolean {
  return (
    left.mapVersionId === right.mapVersionId &&
    left.siteCode === right.siteCode &&
    left.mapVersion === right.mapVersion &&
    left.mapName === right.mapName &&
    (!includeStatus || left.status === right.status) &&
    left.sourceSha256 === right.sourceSha256 &&
    left.compilerVersion === right.compilerVersion &&
    left.manifestSha256 === right.manifestSha256
  );
}

function sameActiveIdentity(
  left: ActiveMapCandidateIdentity | null,
  right: ActiveMapCandidateIdentity | null
): boolean {
  if (left === null || right === null) return left === right;
  return (
    // Publishing can archive the catalog row that remains ACTIVE. Status is
    // therefore lifecycle metadata, not part of the runtime pointer fence.
    sameCompiledIdentity(left, right, false) &&
    left.activationGeneration === right.activationGeneration
  );
}

export function isCurrentPublishReview(
  review: MapCandidateReview | null,
  current: CompiledMapCandidateIdentity | null
): review is MapCandidateReview {
  return Boolean(
    review &&
      current &&
      current.status === "VALIDATED" &&
      review.impact.publishEligible &&
      sameCompiledIdentity(review.preview.candidate, current) &&
      sameCompiledIdentity(review.impact.candidate, current)
  );
}

function assertCandidateMatchesExpected(
  actual: CompiledMapCandidateIdentity,
  expected: CompiledMapCandidateIdentity,
  path: string
): void {
  if (!sameCompiledIdentity(actual, expected)) {
    throw new Error(`${path} 与所选 catalog candidate identity 不一致`);
  }
}

export function parseMapCandidatePreviewEnvelope(
  payload: unknown,
  expected?: CompiledMapCandidateIdentity,
  responseStatus = 200
): LoadedMapCandidate {
  if (responseStatus !== 200) {
    throw new Error("Candidate UI map 成功响应必须使用 HTTP 200");
  }
  const data = exactRecord(
    parseSuccessEnvelope(payload, responseStatus),
    "API response.data",
    ["candidate", "uiMap"]
  );
  const candidate = compiledIdentity(data.candidate, "API response.data.candidate");
  const uiMap = parseUiMap(data.uiMap);
  if (
    candidate.siteCode !== uiMap.site.code ||
    candidate.mapVersion !== uiMap.mapVersion ||
    candidate.sourceSha256 !== uiMap.sourceSha256 ||
    candidate.compilerVersion !== uiMap.compilerVersion
  ) {
    throw new Error("candidate identity 与 uiMap identity 不一致");
  }
  if (expected) {
    assertCandidateMatchesExpected(candidate, expected, "candidate preview");
  }
  return { candidate, uiMap };
}

export function parseMapCandidateImpactEnvelope(
  payload: unknown,
  expected?: CompiledMapCandidateIdentity,
  responseStatus = 200
): MapCandidateImpact {
  if (responseStatus !== 200) {
    throw new Error("Candidate impact 成功响应必须使用 HTTP 200");
  }
  const data = exactRecord(
    parseSuccessEnvelope(payload, responseStatus),
    "API response.data",
    [
      "policyVersion",
      "candidate",
      "baseline",
      "currentPublished",
      "level",
      "summary",
      "totalChanges",
      "changes",
      "changesTruncated",
      "impactSha256",
      "publishEligible"
    ]
  );
  if (data.policyVersion !== "mhs.map-impact/v1") {
    throw new Error("API response.data.policyVersion 不受支持");
  }
  const candidate = compiledIdentity(data.candidate, "API response.data.candidate");
  const summary = impactSummary(data.summary, "API response.data.summary");
  const totalChanges = unsignedInteger(
    data.totalChanges,
    "API response.data.totalChanges"
  );
  if (!Array.isArray(data.changes)) {
    throw new Error("API response.data.changes 必须是数组");
  }
  if (data.changes.length > 256) {
    throw new Error("API response.data.changes 超过 256 条响应上限");
  }
  const changes = data.changes.map((change, index) =>
    impactChange(change, `API response.data.changes[${index}]`)
  );
  const changesTruncated = boolean(
    data.changesTruncated,
    "API response.data.changesTruncated"
  );
  if (
    (!changesTruncated && changes.length !== totalChanges) ||
    (changesTruncated &&
      (changes.length !== 256 || totalChanges <= changes.length))
  ) {
    throw new Error("changes/totalChanges/changesTruncated 不一致");
  }
  if (
    changes.some(
      (change, index) =>
        index > 0 && compareImpactChanges(changes[index - 1], change) >= 0
    )
  ) {
    throw new Error("changes 必须按确定性 identity/field 顺序严格排序");
  }
  const entityKeys = changes.map(
    (change) => `${change.entityType.length}:${change.entityType}${change.entityId}`
  );
  if (new Set(entityKeys).size !== entityKeys.length) {
    throw new Error("changes 不能重复同一 entity identity");
  }
  const countedChanges = [
    summary.floors,
    summary.waypoints,
    summary.sourceLanes,
    summary.directedLanes,
    summary.locations
  ].reduce(
    (total, counts) =>
      total + counts.added + counts.removed + counts.modified,
    summary.projection.changed ? 1 : 0
  );
  if (countedChanges !== totalChanges) {
    throw new Error("summary counts 与 totalChanges 不一致");
  }
  assertChangeSummaryMatches(changes, summary, changesTruncated);
  const baseline = nullable(data.baseline, activeIdentity, "API response.data.baseline");
  const currentPublished = nullable(
    data.currentPublished,
    compiledIdentity,
    "API response.data.currentPublished"
  );
  if (currentPublished && currentPublished.status !== "PUBLISHED") {
    throw new Error("API response.data.currentPublished.status 必须是 PUBLISHED");
  }
  const level = impactLevel(data.level, "API response.data.level");
  if ((totalChanges === 0) !== (level === "NONE")) {
    throw new Error("impact level 与 totalChanges 不一致");
  }
  const levelRank: Record<MapImpactLevel, number> = {
    NONE: 0,
    SOFT: 1,
    MEDIUM: 2,
    HARD: 3
  };
  if (changes.some((change) => levelRank[change.level] > levelRank[level])) {
    throw new Error("change level 不能高于总体 impact level");
  }
  if (
    !changesTruncated &&
    changes.reduce(
      (maximum, change) => Math.max(maximum, levelRank[change.level]),
      0
    ) !== levelRank[level]
  ) {
    throw new Error("总体 impact level 必须等于完整 changes 的最高级别");
  }
  const publishEligible = boolean(
    data.publishEligible,
    "API response.data.publishEligible"
  );
  const parsed: MapCandidateImpact = {
    policyVersion: "mhs.map-impact/v1",
    candidate,
    baseline,
    currentPublished,
    level,
    summary,
    totalChanges,
    changes,
    changesTruncated,
    impactSha256: sha256(data.impactSha256, "API response.data.impactSha256"),
    publishEligible
  };
  if (parsed.publishEligible !== (parsed.candidate.status === "VALIDATED")) {
    throw new Error("publishEligible 必须与 candidate VALIDATED 状态严格一致");
  }
  if (
    parsed.baseline?.siteCode !== undefined &&
    parsed.baseline.siteCode !== parsed.candidate.siteCode
  ) {
    throw new Error("ACTIVE baseline 与 candidate Site 不一致");
  }
  if (
    parsed.currentPublished?.siteCode !== undefined &&
    parsed.currentPublished.siteCode !== parsed.candidate.siteCode
  ) {
    throw new Error("current PUBLISHED 与 candidate Site 不一致");
  }
  if (
    parsed.candidate.status === "PUBLISHED" &&
    (!parsed.currentPublished ||
      !sameCompiledIdentity(parsed.candidate, parsed.currentPublished))
  ) {
    throw new Error("PUBLISHED candidate 必须等于 currentPublished identity");
  }
  if (expected) {
    assertCandidateMatchesExpected(parsed.candidate, expected, "candidate impact");
  }
  return parsed;
}

export function parseMapCandidatePublishReceiptEnvelope(
  payload: unknown,
  expected: CompiledMapCandidateIdentity,
  impactSha256: string,
  expectedActive: ActiveMapCandidateIdentity | null,
  responseStatus = 200
): MapCandidatePublishReceipt {
  if (responseStatus !== 200) {
    throw new Error("地图 Publish 成功响应必须使用 HTTP 200");
  }
  const data = exactRecord(
    parseSuccessEnvelope(payload, responseStatus),
    "API response.data",
    [
      "candidate",
      "impactSha256",
      "idempotentReplay",
      "runtimeChanged",
      "active"
    ]
  );
  const candidate = compiledIdentity(data.candidate, "API response.data.candidate");
  if (candidate.status !== "PUBLISHED") {
    throw new Error("Publish receipt candidate 必须是 PUBLISHED");
  }
  if (!sameCompiledIdentity(candidate, expected, false)) {
    throw new Error("Publish receipt 与确认的 candidate identity 不一致");
  }
  const parsedImpactSha = sha256(
    data.impactSha256,
    "API response.data.impactSha256"
  );
  if (parsedImpactSha !== sha256(impactSha256, "confirmed impactSha256")) {
    throw new Error("Publish receipt 与确认的 impact identity 不一致");
  }
  const runtimeChanged = boolean(
    data.runtimeChanged,
    "API response.data.runtimeChanged"
  );
  if (runtimeChanged) throw new Error("Publish receipt 不得声称 runtime changed");
  const active = nullable(data.active, activeIdentity, "API response.data.active");
  if (!sameActiveIdentity(active, expectedActive)) {
    throw new Error("Publish receipt ACTIVE identity 与确认的 runtime fence 不一致");
  }
  return {
    candidate,
    impactSha256: parsedImpactSha,
    idempotentReplay: boolean(
      data.idempotentReplay,
      "API response.data.idempotentReplay"
    ),
    runtimeChanged: false,
    active
  };
}

export async function loadMapCandidateReview(
  candidate: CompiledMapCandidateIdentity,
  signal: AbortSignal
): Promise<MapCandidateReview> {
  const headers = identityHeaders(candidate);
  const [previewData, impactData] = await Promise.all([
    requestData(candidateUrl(candidate.mapVersionId, "ui-map"), {
      method: "GET",
      headers,
      signal
    }),
    requestData(candidateUrl(candidate.mapVersionId, "impact"), {
      method: "GET",
      headers,
      signal
    })
  ]);
  const previewPayload = {
    success: true,
    data: previewData,
    error: null,
    requestId: "local-preview-envelope"
  };
  const impactPayload = {
    success: true,
    data: impactData,
    error: null,
    requestId: "local-impact-envelope"
  };
  const preview = parseMapCandidatePreviewEnvelope(previewPayload, candidate);
  const impact = parseMapCandidateImpactEnvelope(impactPayload, candidate);
  if (!sameCompiledIdentity(preview.candidate, impact.candidate)) {
    throw new Error("candidate preview 与 impact identity 不一致");
  }
  return { preview, impact };
}

function publishActiveFence(
  active: ActiveMapCandidateIdentity | null
): MapPublishActiveFence | null {
  return active
    ? {
        mapVersionId: active.mapVersionId,
        sourceSha256: active.sourceSha256,
        manifestSha256: active.manifestSha256,
        activationGeneration: active.activationGeneration
      }
    : null;
}

function publishCatalogFence(
  published: CompiledMapCandidateIdentity | null
): MapPublishCatalogFence | null {
  return published
    ? {
        mapVersionId: published.mapVersionId,
        sourceSha256: published.sourceSha256,
        manifestSha256: published.manifestSha256
      }
    : null;
}

export async function publishMapCandidate(
  review: MapCandidateReview,
  signal: AbortSignal
): Promise<MapCandidatePublishReceipt> {
  const candidate = review.impact.candidate;
  if (!isCurrentPublishReview(review, candidate)) {
    throw new Error("当前候选版本不具备 Publish 条件，请重新评估 impact");
  }
  const body = {
    impactSha256: review.impact.impactSha256,
    expectedActive: publishActiveFence(review.impact.baseline),
    expectedPublished: publishCatalogFence(review.impact.currentPublished)
  };
  const response = await fetch(candidateUrl(candidate.mapVersionId, "publish"), {
    cache: "no-store",
    method: "POST",
    headers: {
      ...identityHeaders(candidate),
      "Content-Type": "application/json"
    },
    body: JSON.stringify(body),
    signal
  });
  let payload: unknown;
  try {
    payload = await response.json();
  } catch {
    throw new Error(`Publish 返回了非 JSON 响应 (${response.status})`);
  }
  if (!response.ok) {
    parseSuccessEnvelope(payload, response.status);
    throw new Error(`Publish 请求失败 (${response.status})`);
  }
  return parseMapCandidatePublishReceiptEnvelope(
    payload,
    candidate,
    review.impact.impactSha256,
    review.impact.baseline,
    response.status
  );
}
