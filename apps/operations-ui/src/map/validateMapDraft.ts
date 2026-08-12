import {
  assertMapSourceSize,
  MAP_COMPILER_VERSION,
  sourceByteLength,
  type MapDraftValidation,
  type MapValidationIssue
} from "./draftTypes";
import { sha256Utf8Hex } from "./sha256";

const mapValidationUrl =
  import.meta.env.VITE_MAP_VALIDATE_URL?.trim() || "/api/v1/maps/validate";
const SHA256_PATTERN = /^[0-9a-f]{64}$/;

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

function parseIssue(value: unknown, index: number): MapValidationIssue {
  const path = `data.issues[${index}]`;
  const issue = record(value, path);
  const severity = nonEmptyString(issue.severity, `${path}.severity`);
  if (severity !== "WARNING" && severity !== "ERROR") {
    throw new Error(`${path}.severity 必须是 WARNING 或 ERROR`);
  }
  const issuePath = nonEmptyString(issue.path, `${path}.path`);
  return {
    code: nonEmptyString(issue.code, `${path}.code`),
    path: issuePath,
    severity,
    message: nonEmptyString(issue.message, `${path}.message`)
  };
}

function failureMessage(response: Record<string, unknown>): string {
  if (response.data !== null) {
    throw new Error("地图校验失败 envelope 的 data 必须为 null");
  }
  const error = record(response.error, "API response.error");
  nonEmptyString(error.code, "API response.error.code");
  return nonEmptyString(error.message, "API response.error.message");
}

export function parseMapValidationEnvelope(payload: unknown): MapDraftValidation {
  const response = record(payload, "API response");
  if (
    !("success" in response) ||
    !("data" in response) ||
    !("error" in response) ||
    !("requestId" in response)
  ) {
    throw new Error("地图校验 API 响应缺少 success/data/error/requestId envelope");
  }
  nonEmptyString(response.requestId, "API response.requestId");
  if (response.success === false) {
    throw new Error(failureMessage(response));
  }
  if (response.success !== true || response.error !== null) {
    throw new Error("地图校验 API success/error envelope 非法");
  }

  const data = record(response.data, "API response.data");
  if (typeof data.valid !== "boolean" || !Array.isArray(data.issues)) {
    throw new Error("地图校验 data 必须包含 valid 和 issues");
  }
  const compilerVersion = nonEmptyString(
    data.compilerVersion,
    "data.compilerVersion"
  );
  if (compilerVersion !== MAP_COMPILER_VERSION) {
    throw new Error(`不支持地图校验 compiler ${compilerVersion}`);
  }
  const issues = data.issues.map(parseIssue);

  if (data.valid) {
    const canonicalSource = nonEmptyString(
      data.canonicalSource,
      "data.canonicalSource"
    );
    const sourceSha256 = nonEmptyString(data.sourceSha256, "data.sourceSha256");
    if (!SHA256_PATTERN.test(sourceSha256)) {
      throw new Error("data.sourceSha256 必须是 64 位小写十六进制");
    }
    if (issues.some((issue) => issue.severity === "ERROR")) {
      throw new Error("valid=true 的地图校验结果不能包含 ERROR");
    }
    return {
      valid: true,
      issues,
      canonicalSource,
      sourceSha256,
      compilerVersion
    };
  }

  if (data.canonicalSource !== null || data.sourceSha256 !== null) {
    throw new Error("valid=false 时 canonicalSource/sourceSha256 必须为 null");
  }
  if (!issues.some((issue) => issue.severity === "ERROR")) {
    throw new Error("valid=false 的地图校验结果必须包含 ERROR");
  }
  return {
    valid: false,
    issues,
    canonicalSource: null,
    sourceSha256: null,
    compilerVersion
  };
}

export async function validateMapDraft(
  sourceText: string,
  signal: AbortSignal
): Promise<MapDraftValidation> {
  assertMapSourceSize(sourceByteLength(sourceText));
  const response = await fetch(mapValidationUrl, {
    method: "POST",
    cache: "no-store",
    headers: {
      Accept: "application/json",
      "Content-Type": "application/json"
    },
    body: sourceText,
    signal
  });
  let payload: unknown;
  try {
    payload = await response.json();
  } catch {
    throw new Error(`${mapValidationUrl} 返回了非 JSON 响应 (${response.status})`);
  }
  const validation = parseMapValidationEnvelope(payload);
  if (!response.ok) {
    throw new Error(`${mapValidationUrl} 请求失败 (${response.status})`);
  }
  if (
    validation.valid &&
    validation.canonicalSource !== null &&
    validation.sourceSha256 !== null &&
    (await sha256Utf8Hex(validation.canonicalSource)) !== validation.sourceSha256
  ) {
    throw new Error("canonicalSource 与 sourceSha256 身份不一致");
  }
  return validation;
}
