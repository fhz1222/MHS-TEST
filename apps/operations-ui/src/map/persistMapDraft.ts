import { assertMapSourceSize, sourceByteLength } from "./draftTypes";
import { sha256Utf8Hex } from "./sha256";

export const MAP_VERSIONS_URL = "/api/v1/maps/versions";

const SHA256_PATTERN = /^[0-9a-f]{64}$/;
const UUID_PATTERN =
  /^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i;

export type PersistedMapDraftStatus =
  | "DRAFT"
  | "VALIDATED"
  | "PUBLISHED"
  | "ARCHIVED";

export interface PersistedMapDraftIdentity {
  mapVersionId: string;
  siteCode: string;
  mapVersion: string;
  mapName: string;
  status: PersistedMapDraftStatus;
  sourceSha256: string;
  sourceUrl: string;
}

export interface PersistedMapDraftReceipt extends PersistedMapDraftIdentity {
  idempotentReplay: boolean;
}

export interface PersistedMapDraftSummary extends PersistedMapDraftIdentity {
  sourceAvailable: boolean;
  compilerVersion: string | null;
  manifestSha256: string | null;
  createdBy: string;
  createdAt: string;
}

export interface PersistedMapDraftSource extends PersistedMapDraftSummary {
  canonicalSource: string;
}

export interface PersistedMapCompileReceipt
  extends Omit<PersistedMapDraftIdentity, "sourceUrl"> {
  compilerVersion: string;
  manifestSha256: string;
  idempotentReplay: boolean;
}

export interface PersistedMapDraftBinding extends PersistedMapDraftIdentity {
  compilerVersion: string | null;
  manifestSha256: string | null;
}

export class MapDraftPersistenceApiError extends Error {
  readonly status: number;
  readonly code: string;
  readonly requestId: string;

  constructor(status: number, code: string, message: string, requestId: string) {
    super(message);
    this.name = "MapDraftPersistenceApiError";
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

function nonEmptyString(value: unknown, path: string): string {
  if (typeof value !== "string" || value.length === 0) {
    throw new Error(`${path} 必须是非空字符串`);
  }
  return value;
}

function string(value: unknown, path: string): string {
  if (typeof value !== "string") throw new Error(`${path} 必须是字符串`);
  return value;
}

function boolean(value: unknown, path: string): boolean {
  if (typeof value !== "boolean") throw new Error(`${path} 必须是 boolean`);
  return value;
}

function nullableNonEmptyString(value: unknown, path: string): string | null {
  if (value === null) return null;
  return nonEmptyString(value, path);
}

function nullableSourceSha256(value: unknown, path: string): string | null {
  if (value === null) return null;
  return sourceSha256(value, path);
}

function mapVersionId(value: unknown, path: string): string {
  const parsed = nonEmptyString(value, path);
  if (!UUID_PATTERN.test(parsed)) throw new Error(`${path} 必须是 UUID`);
  return parsed;
}

function sourceSha256(value: unknown, path: string): string {
  const parsed = nonEmptyString(value, path);
  if (!SHA256_PATTERN.test(parsed)) {
    throw new Error(`${path} 必须是 64 位小写十六进制 SHA-256`);
  }
  return parsed;
}

function status(value: unknown, path: string): PersistedMapDraftStatus {
  const parsed = nonEmptyString(value, path);
  if (
    parsed !== "DRAFT" &&
    parsed !== "VALIDATED" &&
    parsed !== "PUBLISHED" &&
    parsed !== "ARCHIVED"
  ) {
    throw new Error(`${path} 地图状态不受支持`);
  }
  return parsed;
}

function expectedSourceUrl(id: string): string {
  return `${MAP_VERSIONS_URL}/${encodeURIComponent(id)}/source`;
}

function expectedCompileUrl(id: string): string {
  return `${MAP_VERSIONS_URL}/${encodeURIComponent(id)}/compile`;
}

function sourceUrl(value: unknown, id: string, path: string): string {
  const parsed = nonEmptyString(value, path);
  if (parsed !== expectedSourceUrl(id)) {
    throw new Error(`${path} 与 mapVersionId 不一致`);
  }
  return parsed;
}

function identity(
  value: unknown,
  path: string
): PersistedMapDraftIdentity {
  const data = record(value, path);
  const id = mapVersionId(data.mapVersionId, `${path}.mapVersionId`);
  return {
    mapVersionId: id,
    siteCode: nonEmptyString(data.siteCode, `${path}.siteCode`),
    mapVersion: nonEmptyString(data.mapVersion, `${path}.mapVersion`),
    mapName: string(data.mapName, `${path}.mapName`),
    status: status(data.status, `${path}.status`),
    sourceSha256: sourceSha256(data.sourceSha256, `${path}.sourceSha256`),
    sourceUrl: sourceUrl(data.sourceUrl, id, `${path}.sourceUrl`)
  };
}

function summary(value: unknown, path: string): PersistedMapDraftSummary {
  const data = record(value, path);
  const parsed = identity(data, path);
  const createdAt = nonEmptyString(data.createdAt, `${path}.createdAt`);
  if (!Number.isFinite(Date.parse(createdAt))) {
    throw new Error(`${path}.createdAt 必须是有效时间`);
  }
  const parsedSummary = {
    ...parsed,
    sourceAvailable: boolean(data.sourceAvailable, `${path}.sourceAvailable`),
    compilerVersion: nullableNonEmptyString(
      data.compilerVersion,
      `${path}.compilerVersion`
    ),
    manifestSha256: nullableSourceSha256(
      data.manifestSha256,
      `${path}.manifestSha256`
    ),
    // Legacy versions may predate actor attribution. Keep the catalog usable
    // while still rejecting non-string wire values.
    createdBy: string(data.createdBy, `${path}.createdBy`),
    createdAt
  };
  if (
    parsedSummary.status === "DRAFT" &&
    (parsedSummary.compilerVersion !== null ||
      parsedSummary.manifestSha256 !== null)
  ) {
    throw new Error(`${path} DRAFT 不能携带 compiler identity`);
  }
  return parsedSummary;
}

function compileReceipt(value: unknown, path: string): PersistedMapCompileReceipt {
  const data = record(value, path);
  const parsed = {
    mapVersionId: mapVersionId(data.mapVersionId, `${path}.mapVersionId`),
    siteCode: nonEmptyString(data.siteCode, `${path}.siteCode`),
    mapVersion: nonEmptyString(data.mapVersion, `${path}.mapVersion`),
    mapName: string(data.mapName, `${path}.mapName`),
    status: status(data.status, `${path}.status`),
    sourceSha256: sourceSha256(data.sourceSha256, `${path}.sourceSha256`),
    compilerVersion: nonEmptyString(data.compilerVersion, `${path}.compilerVersion`),
    manifestSha256: sourceSha256(data.manifestSha256, `${path}.manifestSha256`),
    idempotentReplay: boolean(data.idempotentReplay, `${path}.idempotentReplay`)
  };
  if (parsed.status === "DRAFT") {
    throw new Error(`${path}.status 编译成功后不能仍为 DRAFT`);
  }
  if (!parsed.idempotentReplay && parsed.status !== "VALIDATED") {
    throw new Error(`${path}.status 首次编译必须为 VALIDATED`);
  }
  return parsed;
}

interface ParsedEnvelope {
  data: unknown;
  requestId: string;
}

interface RequestedData extends ParsedEnvelope {
  status: number;
}

function parseEnvelope(payload: unknown, responseStatus: number): ParsedEnvelope {
  const envelope = record(payload, "API response");
  if (
    !("success" in envelope) ||
    !("data" in envelope) ||
    !("error" in envelope) ||
    !("requestId" in envelope)
  ) {
    throw new Error("地图草稿 API 响应缺少 success/data/error/requestId envelope");
  }
  const requestId = nonEmptyString(envelope.requestId, "API response.requestId");
  if (envelope.success === false) {
    if (envelope.data !== null) {
      throw new Error("地图草稿失败 envelope 的 data 必须为 null");
    }
    const error = record(envelope.error, "API response.error");
    throw new MapDraftPersistenceApiError(
      responseStatus,
      nonEmptyString(error.code, "API response.error.code"),
      nonEmptyString(error.message, "API response.error.message"),
      requestId
    );
  }
  if (envelope.success !== true || envelope.error !== null) {
    throw new Error("地图草稿 API success/error envelope 非法");
  }
  return { data: envelope.data, requestId };
}

async function responsePayload(response: Response, url: string): Promise<unknown> {
  try {
    return await response.json();
  } catch {
    throw new Error(`${url} 返回了非 JSON 响应 (${response.status})`);
  }
}

async function requestData(
  url: string,
  init: RequestInit
): Promise<RequestedData> {
  const response = await fetch(url, { cache: "no-store", ...init });
  const parsed = parseEnvelope(await responsePayload(response, url), response.status);
  if (!response.ok) {
    throw new Error(`${url} 请求失败 (${response.status}, ${parsed.requestId})`);
  }
  return { ...parsed, status: response.status };
}

function requireReceiptStatus(
  receipt: PersistedMapDraftReceipt,
  responseStatus: number
): void {
  if (
    (responseStatus === 201 && receipt.idempotentReplay === false) ||
    (responseStatus === 200 && receipt.idempotentReplay === true)
  ) {
    return;
  }
  throw new Error("持久化 DRAFT HTTP status 与 idempotentReplay 不一致");
}

export function parsePersistedMapDraftReceiptEnvelope(
  payload: unknown,
  responseStatus = 200
): PersistedMapDraftReceipt {
  const parsed = parseEnvelope(payload, responseStatus);
  const data = record(parsed.data, "API response.data");
  const receipt = {
    ...identity(data, "API response.data"),
    idempotentReplay: boolean(
      data.idempotentReplay,
      "API response.data.idempotentReplay"
    )
  };
  requireReceiptStatus(receipt, responseStatus);
  return receipt;
}

export function parsePersistedMapDraftCatalogEnvelope(
  payload: unknown,
  responseStatus = 200
): PersistedMapDraftSummary[] {
  const parsed = parseEnvelope(payload, responseStatus);
  const data = record(parsed.data, "API response.data");
  if (!Array.isArray(data.items)) {
    throw new Error("API response.data.items 必须是数组");
  }
  const items = data.items.map((item, index) =>
    summary(item, `API response.data.items[${index}]`)
  );
  const ids = new Set<string>();
  for (const item of items) {
    if (ids.has(item.mapVersionId)) {
      throw new Error("地图草稿 catalog 包含重复 mapVersionId");
    }
    ids.add(item.mapVersionId);
  }
  return items;
}

export function parsePersistedMapDraftSourceEnvelope(
  payload: unknown,
  responseStatus = 200
): PersistedMapDraftSource {
  const parsed = parseEnvelope(payload, responseStatus);
  const data = record(parsed.data, "API response.data");
  return {
    ...summary(data, "API response.data"),
    canonicalSource: nonEmptyString(
      data.canonicalSource,
      "API response.data.canonicalSource"
    )
  };
}

export function parsePersistedMapCompileReceiptEnvelope(
  payload: unknown,
  responseStatus = 200
): PersistedMapCompileReceipt {
  if (responseStatus !== 200) {
    throw new Error("地图编译成功响应必须使用 HTTP 200");
  }
  return compileReceipt(
    parseEnvelope(payload, responseStatus).data,
    "API response.data"
  );
}

export async function persistMapDraft(
  canonicalSource: string,
  expectedSourceSha256: string,
  signal: AbortSignal
): Promise<PersistedMapDraftReceipt> {
  assertMapSourceSize(sourceByteLength(canonicalSource));
  const expectedSha = sourceSha256(
    expectedSourceSha256,
    "X-Map-Source-Sha256"
  );
  if ((await sha256Utf8Hex(canonicalSource)) !== expectedSha) {
    throw new Error("待保存 canonicalSource 与 sourceSha256 身份不一致");
  }
  const response = await requestData(MAP_VERSIONS_URL, {
    method: "POST",
    headers: {
      Accept: "application/json",
      "Content-Type": "application/json",
      "X-Map-Source-Sha256": expectedSha
    },
    body: canonicalSource,
    signal
  });
  const receipt = {
    ...identity(response.data, "API response.data"),
    idempotentReplay: boolean(
      record(response.data, "API response.data").idempotentReplay,
      "API response.data.idempotentReplay"
    )
  };
  requireReceiptStatus(receipt, response.status);
  if (receipt.sourceSha256 !== expectedSha) {
    throw new Error("持久化 DRAFT receipt 与请求 sourceSha256 不一致");
  }
  return receipt;
}

export async function listPersistedMapDrafts(
  signal: AbortSignal
): Promise<PersistedMapDraftSummary[]> {
  const { data } = await requestData(MAP_VERSIONS_URL, {
    method: "GET",
    headers: { Accept: "application/json" },
    signal
  });
  const value = record(data, "API response.data");
  if (!Array.isArray(value.items)) {
    throw new Error("API response.data.items 必须是数组");
  }
  const items = value.items.map((item, index) =>
    summary(item, `API response.data.items[${index}]`)
  );
  const ids = new Set<string>();
  for (const item of items) {
    if (ids.has(item.mapVersionId)) {
      throw new Error("地图草稿 catalog 包含重复 mapVersionId");
    }
    ids.add(item.mapVersionId);
  }
  return items;
}

export async function loadPersistedMapDraftSource(
  id: string,
  signal: AbortSignal,
  expectedSourceSha256?: string
): Promise<PersistedMapDraftSource> {
  const parsedId = mapVersionId(id, "mapVersionId");
  const url = expectedSourceUrl(parsedId);
  const { data } = await requestData(url, {
    method: "GET",
    headers: { Accept: "application/json" },
    signal
  });
  const source = {
    ...summary(data, "API response.data"),
    canonicalSource: nonEmptyString(
      record(data, "API response.data").canonicalSource,
      "API response.data.canonicalSource"
    )
  };
  if (source.mapVersionId !== parsedId) {
    throw new Error("持久化 DRAFT source 与请求 mapVersionId 不一致");
  }
  if (
    expectedSourceSha256 !== undefined &&
    source.sourceSha256 !==
      sourceSha256(expectedSourceSha256, "catalog sourceSha256")
  ) {
    throw new Error("持久化 DRAFT source 与 catalog sourceSha256 不一致");
  }
  if (!source.sourceAvailable) {
    throw new Error("持久化 DRAFT source 响应错误地标记为不可用");
  }
  if ((await sha256Utf8Hex(source.canonicalSource)) !== source.sourceSha256) {
    throw new Error("持久化 DRAFT canonicalSource 与 sourceSha256 身份不一致");
  }
  return source;
}

export async function compilePersistedMapDraft(
  id: string,
  expectedSourceSha256: string,
  signal: AbortSignal
): Promise<PersistedMapCompileReceipt> {
  const parsedId = mapVersionId(id, "mapVersionId");
  const expectedSha = sourceSha256(
    expectedSourceSha256,
    "X-Map-Source-Sha256"
  );
  const url = expectedCompileUrl(parsedId);
  const response = await requestData(url, {
    method: "POST",
    headers: {
      Accept: "application/json",
      "X-Map-Source-Sha256": expectedSha
    },
    signal
  });
  if (response.status !== 200) {
    throw new Error("地图编译成功响应必须使用 HTTP 200");
  }
  const receipt = compileReceipt(response.data, "API response.data");
  if (receipt.mapVersionId !== parsedId) {
    throw new Error("地图编译 receipt 与请求 mapVersionId 不一致");
  }
  if (receipt.sourceSha256 !== expectedSha) {
    throw new Error("地图编译 receipt 与请求 sourceSha256 不一致");
  }
  return receipt;
}

export type MapDraftPersistenceRequestPhase =
  | "idle"
  | "loading"
  | "failed";

export interface MapDraftPersistenceState {
  catalog: PersistedMapDraftSummary[];
  catalogPhase: MapDraftPersistenceRequestPhase;
  catalogError: string | null;
  catalogRequestId: number;
  savePhase: MapDraftPersistenceRequestPhase;
  saveError: string | null;
  saveRequestId: number;
  saveRevision: number | null;
  reopenPhase: MapDraftPersistenceRequestPhase;
  reopenError: string | null;
  reopenRequestId: number;
  reopenRevision: number | null;
  compilePhase: MapDraftPersistenceRequestPhase;
  compileError: string | null;
  compileRequestId: number;
  compileTarget: Pick<PersistedMapDraftIdentity, "mapVersionId" | "sourceSha256"> | null;
  compileReceipt: PersistedMapCompileReceipt | null;
  boundDraft: PersistedMapDraftBinding | null;
  boundRevision: number | null;
  boundSourceText: string | null;
  receipt: PersistedMapDraftReceipt | null;
}

export type MapDraftPersistenceAction =
  | { type: "catalog-started"; requestId: number }
  | {
      type: "catalog-completed";
      requestId: number;
      items: PersistedMapDraftSummary[];
    }
  | { type: "catalog-failed"; requestId: number; message: string }
  | { type: "save-started"; requestId: number; revision: number }
  | {
      type: "save-completed";
      requestId: number;
      revision: number;
      currentRevision: number;
      boundRevision: number;
      boundSourceText: string;
      receipt: PersistedMapDraftReceipt;
    }
  | { type: "save-failed"; requestId: number; message: string }
  | {
      type: "reopen-started";
      requestId: number;
      revision: number;
    }
  | {
      type: "reopen-completed";
      requestId: number;
      startRevision: number;
      currentRevision: number;
      loadedRevision: number;
      source: PersistedMapDraftSource;
    }
  | {
      type: "reopen-failed";
      requestId: number;
      startRevision: number;
      currentRevision: number;
      message: string;
    }
  | {
      type: "compile-started";
      requestId: number;
      target: Pick<PersistedMapDraftIdentity, "mapVersionId" | "sourceSha256">;
    }
  | {
      type: "compile-completed";
      requestId: number;
      target: Pick<PersistedMapDraftIdentity, "mapVersionId" | "sourceSha256">;
      receipt: PersistedMapCompileReceipt;
    }
  | {
      type: "compile-failed";
      requestId: number;
      target: Pick<PersistedMapDraftIdentity, "mapVersionId" | "sourceSha256">;
      message: string;
    };

export function createMapDraftPersistenceState(): MapDraftPersistenceState {
  return {
    catalog: [],
    catalogPhase: "idle",
    catalogError: null,
    catalogRequestId: 0,
    savePhase: "idle",
    saveError: null,
    saveRequestId: 0,
    saveRevision: null,
    reopenPhase: "idle",
    reopenError: null,
    reopenRequestId: 0,
    reopenRevision: null,
    compilePhase: "idle",
    compileError: null,
    compileRequestId: 0,
    compileTarget: null,
    compileReceipt: null,
    boundDraft: null,
    boundRevision: null,
    boundSourceText: null,
    receipt: null
  };
}

function message(reason: unknown): string {
  return reason instanceof Error ? reason.message : "持久化地图草稿请求失败";
}

export function persistenceFailureMessage(reason: unknown): string {
  return message(reason);
}

export function mapDraftPersistenceReducer(
  state: MapDraftPersistenceState,
  action: MapDraftPersistenceAction
): MapDraftPersistenceState {
  switch (action.type) {
    case "catalog-started":
      return {
        ...state,
        catalogPhase: "loading",
        catalogError: null,
        catalogRequestId: action.requestId
      };
    case "catalog-completed": {
      if (action.requestId !== state.catalogRequestId) return state;
      const boundDraft = state.boundDraft;
      const boundCatalogVersion = boundDraft
        ? action.items.find(
            (item) =>
              item.mapVersionId === boundDraft.mapVersionId &&
              item.sourceSha256 === boundDraft.sourceSha256
          )
        : undefined;
      return {
        ...state,
        catalog: action.items,
        catalogPhase: "idle",
        catalogError: null,
        boundDraft:
          boundDraft && boundCatalogVersion
            ? {
                ...boundDraft,
                status: boundCatalogVersion.status,
                compilerVersion: boundCatalogVersion.compilerVersion,
                manifestSha256: boundCatalogVersion.manifestSha256
              }
            : boundDraft
      };
    }
    case "catalog-failed":
      if (action.requestId !== state.catalogRequestId) return state;
      return {
        ...state,
        catalogPhase: "failed",
        catalogError: action.message
      };
    case "save-started":
      return {
        ...state,
        savePhase: "loading",
        saveError: null,
        saveRequestId: action.requestId,
        saveRevision: action.revision
      };
    case "save-completed":
      if (
        action.requestId !== state.saveRequestId ||
        action.revision !== state.saveRevision
      ) {
        return state;
      }
      if (action.currentRevision !== action.revision) {
        return {
          ...state,
          savePhase: "idle",
          saveError: null,
          saveRevision: null
        };
      }
      return {
        ...state,
        savePhase: "idle",
        saveError: null,
        saveRevision: null,
        boundDraft: {
          ...action.receipt,
          compilerVersion: null,
          manifestSha256: null
        },
        boundRevision: action.boundRevision,
        boundSourceText: action.boundSourceText,
        receipt: action.receipt
      };
    case "save-failed":
      if (action.requestId !== state.saveRequestId) return state;
      return {
        ...state,
        savePhase: "failed",
        saveError: action.message,
        saveRevision: null
      };
    case "reopen-started":
      return {
        ...state,
        reopenPhase: "loading",
        reopenError: null,
        reopenRequestId: action.requestId,
        reopenRevision: action.revision
      };
    case "reopen-completed":
      if (
        action.requestId !== state.reopenRequestId ||
        action.startRevision !== state.reopenRevision
      ) {
        return state;
      }
      if (action.currentRevision !== action.startRevision) {
        return {
          ...state,
          reopenPhase: "idle",
          reopenError: null,
          reopenRevision: null
        };
      }
      return {
        ...state,
        reopenPhase: "idle",
        reopenError: null,
        reopenRevision: null,
        boundDraft: action.source,
        boundRevision: action.loadedRevision,
        boundSourceText: action.source.canonicalSource,
        receipt: null
      };
    case "reopen-failed":
      if (
        action.requestId !== state.reopenRequestId ||
        action.startRevision !== state.reopenRevision
      ) {
        return state;
      }
      if (action.currentRevision !== action.startRevision) {
        return {
          ...state,
          reopenPhase: "idle",
          reopenError: null,
          reopenRevision: null
        };
      }
      return {
        ...state,
        reopenPhase: "failed",
        reopenError: action.message,
        reopenRevision: null
      };
    case "compile-started":
      return {
        ...state,
        compilePhase: "loading",
        compileError: null,
        compileRequestId: action.requestId,
        compileTarget: action.target
      };
    case "compile-completed": {
      if (
        action.requestId !== state.compileRequestId ||
        state.compileTarget?.mapVersionId !== action.target.mapVersionId ||
        state.compileTarget.sourceSha256 !== action.target.sourceSha256 ||
        action.receipt.mapVersionId !== action.target.mapVersionId ||
        action.receipt.sourceSha256 !== action.target.sourceSha256
      ) {
        return state;
      }
      const catalog = state.catalog.map((item) =>
        item.mapVersionId === action.target.mapVersionId &&
        item.sourceSha256 === action.target.sourceSha256
          ? {
              ...item,
              status: action.receipt.status,
              compilerVersion: action.receipt.compilerVersion,
              manifestSha256: action.receipt.manifestSha256
            }
          : item
      );
      const boundDraft =
        state.boundDraft?.mapVersionId === action.target.mapVersionId &&
        state.boundDraft.sourceSha256 === action.target.sourceSha256
          ? {
              ...state.boundDraft,
              status: action.receipt.status,
              compilerVersion: action.receipt.compilerVersion,
              manifestSha256: action.receipt.manifestSha256
            }
          : state.boundDraft;
      return {
        ...state,
        catalog,
        compilePhase: "idle",
        compileError: null,
        compileTarget: null,
        compileReceipt: action.receipt,
        boundDraft
      };
    }
    case "compile-failed":
      if (
        action.requestId !== state.compileRequestId ||
        state.compileTarget?.mapVersionId !== action.target.mapVersionId ||
        state.compileTarget.sourceSha256 !== action.target.sourceSha256
      ) {
        return state;
      }
      return {
        ...state,
        compilePhase: "failed",
        compileError: action.message,
        compileTarget: null
      };
  }
}
