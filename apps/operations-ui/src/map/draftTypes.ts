import type { SourceDraftTopology } from "./mapTopology";
import type { StructuredDraftSession } from "./structuredDraftTypes";

export const MAX_MAP_SOURCE_BYTES = 4 * 1024 * 1024;
export const MAP_COMPILER_VERSION = "mhs-map-compiler/0.2.0" as const;

export type MapValidationSeverity = "WARNING" | "ERROR";

export interface MapValidationIssue {
  code: string;
  path: string;
  severity: MapValidationSeverity;
  message: string;
}

export interface MapDraftValidation {
  valid: boolean;
  issues: MapValidationIssue[];
  canonicalSource: string | null;
  sourceSha256: string | null;
  compilerVersion: typeof MAP_COMPILER_VERSION;
}

export interface MapDraftPreview {
  schemaVersion: "mhs.map/v1";
  site: {
    code: string;
    name: string;
    timezone: string;
  };
  mapVersion: string;
  mapName: string;
  sourceSha256: string;
  topology: SourceDraftTopology;
}

export type MapDraftPhase = "idle" | "validating" | "validated" | "failed";

export interface MapDraftState {
  sourceText: string;
  baselineText: string;
  revision: number;
  requestRevision: number | null;
  phase: MapDraftPhase;
  validation: MapDraftValidation | null;
  preview: MapDraftPreview | null;
  requestError: string | null;
  structured: StructuredDraftSession | null;
  structuredError: string | null;
}

export function sourceByteLength(sourceText: string): number {
  return new TextEncoder().encode(sourceText).byteLength;
}

export function decodeMapSourceBytes(bytes: ArrayBuffer): string {
  try {
    return new TextDecoder("utf-8", {
      fatal: true,
      ignoreBOM: true
    }).decode(bytes);
  } catch {
    throw new Error("地图源文件必须是有效 UTF-8");
  }
}

export function assertMapSourceSize(byteLength: number): void {
  if (byteLength > MAX_MAP_SOURCE_BYTES) {
    throw new Error("地图源文件不能超过 4 MiB");
  }
}
