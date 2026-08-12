import {
  assertRuntimeMatchesMap,
  isRuntimeUiMapPayload,
  parseRuntimeIdentity,
  parseUiMap,
  unwrapApiData
} from "./parseUiMap";
import type { LoadedUiMap } from "./types";

const runtimeMapUrl =
  import.meta.env.VITE_UI_MAP_URL?.trim() ||
  "/api/v1/maps/current/ui-map";

export class RuntimeMapNotFoundError extends Error {
  constructor(message = "当前 Site 尚未激活地图") {
    super(message);
    this.name = "RuntimeMapNotFoundError";
  }
}

async function requestJson(url: string, signal: AbortSignal): Promise<unknown> {
  const response = await fetch(url, {
    cache: "no-store",
    headers: { Accept: "application/json" },
    signal
  });
  let payload: unknown;
  try {
    payload = await response.json();
  } catch {
    throw new Error(`${url} 返回了非 JSON 响应 (${response.status})`);
  }
  if (!response.ok) {
    const data = payload as { error?: { code?: unknown; message?: unknown } };
    if (data?.error?.code === "MAP_RUNTIME_NOT_FOUND") {
      throw new RuntimeMapNotFoundError(
        typeof data?.error?.message === "string" ? data.error.message : undefined
      );
    }
    const message = data?.error?.message;
    throw new Error(
      typeof message === "string"
        ? message
        : `${url} 请求失败 (${response.status})`
    );
  }
  return payload;
}

export function parseRuntimePayload(
  payload: unknown,
  sourceUrl: string
): LoadedUiMap {
  const data = unwrapApiData(payload);
  if (!isRuntimeUiMapPayload(data)) {
    throw new Error("当前地图 API 缺少 runtime/uiMap identity envelope");
  }
  const runtime = parseRuntimeIdentity(data.runtime);
  const map = parseUiMap(data.uiMap);
  assertRuntimeMatchesMap(runtime, map);
  return {
    map,
    runtime,
    sourceUrl
  };
}

export async function loadUiMap(signal: AbortSignal): Promise<LoadedUiMap> {
  return parseRuntimePayload(await requestJson(runtimeMapUrl, signal), runtimeMapUrl);
}
