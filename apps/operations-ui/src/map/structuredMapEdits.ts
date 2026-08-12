import {
  STRUCTURED_HISTORY_LIMIT,
  STRUCTURED_MAX_FLOORS,
  STRUCTURED_MAX_LANES,
  STRUCTURED_MAX_LOCATIONS,
  STRUCTURED_MAX_WAYPOINTS,
  structuredNumber,
  type EditorId,
  type StructuredCommand,
  type StructuredDraftSession,
  type StructuredEditResult,
  type StructuredHistoryEntry,
  type StructuredLane,
  type StructuredLocationType,
  type StructuredMapDocument,
  type StructuredNumber,
  type StructuredPathIndex,
  type StructuredWaypoint
} from "./structuredDraftTypes";
import { parseStructuredMap } from "./parseStructuredMap";
import { serializeStructuredMap } from "./serializeStructuredMap";
import {
  assertTopologyReferences,
  type SourceDraftTopology
} from "./mapTopology";

const IDENTIFIER = /^[A-Za-z0-9._:-]+$/;

function message(reason: unknown): string {
  return reason instanceof Error ? reason.message : "结构化地图编辑失败";
}

function requireText(value: string, label: string): void {
  if (value.trim().length === 0) throw new Error(`${label} 不能为空`);
}

function requireIdentifier(value: string, label: string): void {
  requireText(value, label);
  if (!IDENTIFIER.test(value)) throw new Error(`${label} 不是合法 mhs.map/v1 identifier`);
}

function requireNumber(
  number: StructuredNumber,
  label: string,
  maximumAbsolute: number,
  positive = false
): void {
  if (!Number.isFinite(number.value)) throw new Error(`${label} 必须是有限数`);
  if (Math.abs(number.value) >= maximumAbsolute || (positive && number.value <= 0)) {
    throw new Error(`${label} 超出 mhs.map/v1 数值范围`);
  }
}

function requireUnique(values: readonly string[], label: string): void {
  const seen = new Set<string>();
  for (const value of values) {
    if (seen.has(value)) throw new Error(`${label} 必须唯一: ${value}`);
    seen.add(value);
  }
}

function assertDocumentInvariants(document: StructuredMapDocument): void {
  if (document.schemaVersion !== "mhs.map/v1") throw new Error("schemaVersion 不受支持");
  if (document.floors.length === 0) throw new Error("至少保留一个 floor");
  if (document.waypoints.length === 0) throw new Error("至少保留一个 waypoint");
  if (
    document.floors.length > STRUCTURED_MAX_FLOORS ||
    document.waypoints.length > STRUCTURED_MAX_WAYPOINTS ||
    document.lanes.length > STRUCTURED_MAX_LANES ||
    document.locations.length > STRUCTURED_MAX_LOCATIONS
  ) {
    throw new Error("结构化地图超过本地编辑对象预算");
  }

  requireIdentifier(document.site.code, "site.code");
  requireText(document.site.name, "site.name");
  requireText(document.site.timezone, "site.timezone");
  requireIdentifier(document.mapVersion.version, "mapVersion.version");
  requireText(document.mapVersion.name, "mapVersion.name");
  if (document.mapVersion.baseVersion !== null) {
    requireIdentifier(document.mapVersion.baseVersion, "mapVersion.baseVersion");
    if (document.mapVersion.baseVersion === document.mapVersion.version) {
      throw new Error("baseVersion 不能引用当前 version");
    }
  }

  const editorIds = [
    ...document.floors,
    ...document.waypoints,
    ...document.lanes,
    ...document.locations
  ].map((entity) => entity.editorId);
  requireUnique(editorIds, "editorId");
  requireUnique(document.floors.map((floor) => floor.code), "floor.code");
  requireUnique(document.waypoints.map((waypoint) => waypoint.code), "waypoint.code");
  requireUnique(document.waypoints.map((waypoint) => waypoint.vdaNodeId), "vdaNodeId");
  requireUnique(
    document.waypoints.map((waypoint) => waypoint.rmfWaypointName),
    "rmfWaypointName"
  );
  requireUnique(document.locations.map((location) => location.code), "location.code");

  const floorIds = new Set(document.floors.map((floor) => floor.editorId));
  const waypointIds = new Set(document.waypoints.map((waypoint) => waypoint.editorId));
  for (const floor of document.floors) {
    requireIdentifier(floor.code, `floor ${floor.editorId}.code`);
    requireText(floor.name, `floor ${floor.code}.name`);
    requireNumber(floor.elevation, `floor ${floor.code}.elevation`, 100000000);
  }
  for (const waypoint of document.waypoints) {
    requireIdentifier(waypoint.code, `waypoint ${waypoint.editorId}.code`);
    requireIdentifier(waypoint.vdaNodeId, `waypoint ${waypoint.code}.vdaNodeId`);
    requireIdentifier(
      waypoint.rmfWaypointName,
      `waypoint ${waypoint.code}.rmfWaypointName`
    );
    if (!floorIds.has(waypoint.floorId)) {
      throw new Error(`waypoint ${waypoint.code} 引用了未知 floor`);
    }
    requireNumber(waypoint.x, `waypoint ${waypoint.code}.x`, 100000000);
    requireNumber(waypoint.y, `waypoint ${waypoint.code}.y`, 100000000);
    requireNumber(waypoint.yaw, `waypoint ${waypoint.code}.yaw`, 1000000);
  }

  const edgeIds: string[] = [];
  const laneNames: string[] = [];
  const directedEndpoints = new Set<string>();
  for (const lane of document.lanes) {
    if (!waypointIds.has(lane.fromId) || !waypointIds.has(lane.toId)) {
      throw new Error(`lane ${lane.editorId} 引用了未知 waypoint`);
    }
    if (lane.fromId === lane.toId) throw new Error(`lane ${lane.editorId} 不能自环`);
    requireIdentifier(lane.vdaEdgeId, `lane ${lane.editorId}.vdaEdgeId`);
    requireIdentifier(lane.rmfLaneName, `lane ${lane.editorId}.rmfLaneName`);
    requireNumber(lane.length, `lane ${lane.vdaEdgeId}.length`, 100000000, true);
    if (lane.speedLimit !== null) {
      requireNumber(lane.speedLimit, `lane ${lane.vdaEdgeId}.speedLimit`, 10000, true);
    }
    edgeIds.push(lane.vdaEdgeId);
    laneNames.push(lane.rmfLaneName);
    const forward = `${lane.fromId}\u0000${lane.toId}`;
    if (directedEndpoints.has(forward)) throw new Error("存在重复的有向 lane 端点");
    directedEndpoints.add(forward);
    if (lane.direction === "TWO_WAY") {
      if (!lane.reverseVdaEdgeId || !lane.reverseRmfLaneName) {
        throw new Error(`TWO_WAY lane ${lane.vdaEdgeId} 缺少反向 identity`);
      }
      requireIdentifier(lane.reverseVdaEdgeId, `lane ${lane.vdaEdgeId}.reverseVdaEdgeId`);
      requireIdentifier(lane.reverseRmfLaneName, `lane ${lane.vdaEdgeId}.reverseRmfLaneName`);
      edgeIds.push(lane.reverseVdaEdgeId);
      laneNames.push(lane.reverseRmfLaneName);
      const reverse = `${lane.toId}\u0000${lane.fromId}`;
      if (directedEndpoints.has(reverse)) throw new Error("存在重复的有向 lane 端点");
      directedEndpoints.add(reverse);
    } else if (lane.reverseVdaEdgeId !== null || lane.reverseRmfLaneName !== null) {
      throw new Error(`ONE_WAY lane ${lane.vdaEdgeId} 不允许反向 identity`);
    }
  }
  requireUnique(edgeIds, "VDA edge identity");
  requireUnique(laneNames, "RMF lane identity");

  const waypointById = new Map(
    document.waypoints.map((waypoint) => [waypoint.editorId, waypoint])
  );
  const enabledWaypointIds = new Set<EditorId>();
  for (const location of document.locations) {
    requireIdentifier(location.code, `location ${location.editorId}.code`);
    requireText(location.name, `location ${location.code}.name`);
    const waypoint = waypointById.get(location.waypointId);
    if (!waypoint) throw new Error(`location ${location.code} 引用了未知 waypoint`);
    if (location.enabled) {
      if (enabledWaypointIds.has(location.waypointId)) {
        throw new Error(`waypoint ${waypoint.code} 已绑定 enabled location`);
      }
      enabledWaypointIds.add(location.waypointId);
    }
    if (
      (location.type === "CHARGER" && waypoint.type !== "CHARGER") ||
      (location.type === "PARKING" && waypoint.type !== "PARKING")
    ) {
      throw new Error(`location ${location.code} 与 waypoint 类型不匹配`);
    }
  }

  // Serialization is also the final raw-properties and reference safety check.
  serializeStructuredMap(document);
}

function uniqueIdentifier(base: string, used: ReadonlySet<string>): string {
  if (!used.has(base)) return base;
  for (let suffix = 2; ; suffix += 1) {
    const candidate = `${base}-${suffix}`;
    if (!used.has(candidate)) return candidate;
  }
}

function entityId(sequence: number): EditorId {
  return `editor-${sequence}`;
}

function laneLength(document: StructuredMapDocument, fromId: EditorId, toId: EditorId): number {
  const from = document.waypoints.find((waypoint) => waypoint.editorId === fromId);
  const to = document.waypoints.find((waypoint) => waypoint.editorId === toId);
  if (!from || !to) throw new Error("lane 端点引用未知 waypoint");
  const fromFloor = document.floors.find((floor) => floor.editorId === from.floorId);
  const toFloor = document.floors.find((floor) => floor.editorId === to.floorId);
  if (!fromFloor || !toFloor) throw new Error("waypoint 引用未知 floor");
  const length = Math.hypot(
    to.x.value - from.x.value,
    to.y.value - from.y.value,
    toFloor.elevation.value - fromFloor.elevation.value
  );
  if (length <= 0) throw new Error("几何长度为零，不能生成 lane length");
  return length;
}

function replaceById<T extends { editorId: EditorId }>(
  values: readonly T[],
  id: EditorId,
  replace: (value: T) => T,
  label: string
): T[] {
  let found = false;
  const result = values.map((value) => {
    if (value.editorId !== id) return value;
    found = true;
    return replace(value);
  });
  if (!found) throw new Error(`找不到 ${label} ${id}`);
  return result;
}

interface AppliedCommand {
  document: StructuredMapDocument;
  nextEditorId: number;
}

function applyCommand(
  document: StructuredMapDocument,
  command: StructuredCommand,
  nextEditorId: number
): AppliedCommand {
  let next = document;
  let nextId = nextEditorId;
  const allocate = () => entityId(nextId++);

  switch (command.kind) {
    case "metadata.update": {
      const patch = command.patch;
      next = {
        ...document,
        site: {
          code: patch.siteCode ?? document.site.code,
          name: patch.siteName ?? document.site.name,
          timezone: patch.timezone ?? document.site.timezone
        },
        mapVersion: {
          version: patch.version ?? document.mapVersion.version,
          name: patch.mapName ?? document.mapVersion.name,
          baseVersion:
            "baseVersion" in patch
              ? patch.baseVersion ?? null
              : document.mapVersion.baseVersion
        }
      };
      break;
    }
    case "floor.add": {
      if (document.floors.length >= STRUCTURED_MAX_FLOORS) {
        throw new Error("floor 已达到本地编辑上限");
      }
      const used = new Set(document.floors.map((floor) => floor.code));
      const code = uniqueIdentifier(`F${document.floors.length + 1}`, used);
      next = {
        ...document,
        floors: [...document.floors, {
          editorId: allocate(),
          code,
          name: code,
          elevation: structuredNumber(0, 4)
        }]
      };
      break;
    }
    case "floor.update":
      next = {
        ...document,
        floors: replaceById(document.floors, command.editorId, (floor) => ({
          ...floor,
          ...command.patch,
          elevation:
            command.patch.elevation === undefined
              ? floor.elevation
              : structuredNumber(command.patch.elevation, 4)
        }), "floor")
      };
      break;
    case "floor.delete": {
      if (document.floors.length === 1) throw new Error("至少保留一个 floor");
      const floor = document.floors.find((value) => value.editorId === command.editorId);
      if (!floor) throw new Error(`找不到 floor ${command.editorId}`);
      const references = document.waypoints.filter(
        (waypoint) => waypoint.floorId === command.editorId
      );
      if (references.length > 0) {
        throw new Error(`floor ${floor.code} 仍被 ${references.length} 个 waypoint 引用`);
      }
      next = {
        ...document,
        floors: document.floors.filter((value) => value.editorId !== command.editorId)
      };
      break;
    }
    case "waypoint.add": {
      if (document.waypoints.length >= STRUCTURED_MAX_WAYPOINTS) {
        throw new Error("waypoint 已达到本地编辑上限");
      }
      if (!document.floors.some((floor) => floor.editorId === command.floorId)) {
        throw new Error("新增 waypoint 引用了未知 floor");
      }
      const usedCodes = new Set(document.waypoints.map((waypoint) => waypoint.code));
      const code = uniqueIdentifier(`WP-${document.waypoints.length + 1}`, usedCodes);
      const usedNodes = new Set(document.waypoints.map((waypoint) => waypoint.vdaNodeId));
      const usedRmf = new Set(document.waypoints.map((waypoint) => waypoint.rmfWaypointName));
      next = {
        ...document,
        waypoints: [...document.waypoints, {
          editorId: allocate(),
          code,
          floorId: command.floorId,
          x: structuredNumber(command.x, 4),
          y: structuredNumber(command.y, 4),
          yaw: structuredNumber(0, 6),
          type: "NORMAL",
          vdaNodeId: uniqueIdentifier(`N-${code}`, usedNodes),
          rmfWaypointName: uniqueIdentifier(code, usedRmf),
          properties: { raw: "{}" }
        }]
      };
      break;
    }
    case "waypoint.update":
      next = {
        ...document,
        waypoints: replaceById(document.waypoints, command.editorId, (waypoint) => ({
          ...waypoint,
          ...command.patch,
          x: command.patch.x === undefined ? waypoint.x : structuredNumber(command.patch.x, 4),
          y: command.patch.y === undefined ? waypoint.y : structuredNumber(command.patch.y, 4),
          yaw:
            command.patch.yaw === undefined
              ? waypoint.yaw
              : structuredNumber(command.patch.yaw, 6)
        }), "waypoint")
      };
      break;
    case "waypoint.delete": {
      if (document.waypoints.length === 1) throw new Error("至少保留一个 waypoint");
      const waypoint = document.waypoints.find(
        (value) => value.editorId === command.editorId
      );
      if (!waypoint) throw new Error(`找不到 waypoint ${command.editorId}`);
      const laneReferences = document.lanes.filter(
        (lane) => lane.fromId === command.editorId || lane.toId === command.editorId
      ).length;
      const locationReferences = document.locations.filter(
        (location) => location.waypointId === command.editorId
      ).length;
      if (laneReferences + locationReferences > 0) {
        throw new Error(
          `waypoint ${waypoint.code} 仍被 ${laneReferences} 条 lane 和 ${locationReferences} 个 location 引用`
        );
      }
      next = {
        ...document,
        waypoints: document.waypoints.filter(
          (value) => value.editorId !== command.editorId
        )
      };
      break;
    }
    case "lane.add": {
      if (document.lanes.length >= STRUCTURED_MAX_LANES) {
        throw new Error("lane 已达到本地编辑上限");
      }
      if (command.fromId === command.toId) throw new Error("lane 不能自环");
      const from = document.waypoints.find((waypoint) => waypoint.editorId === command.fromId);
      const to = document.waypoints.find((waypoint) => waypoint.editorId === command.toId);
      if (!from || !to) throw new Error("新增 lane 引用了未知 waypoint");
      const usedEdges = new Set(
        document.lanes.flatMap((lane) =>
          lane.reverseVdaEdgeId ? [lane.vdaEdgeId, lane.reverseVdaEdgeId] : [lane.vdaEdgeId]
        )
      );
      const usedNames = new Set(
        document.lanes.flatMap((lane) =>
          lane.reverseRmfLaneName ? [lane.rmfLaneName, lane.reverseRmfLaneName] : [lane.rmfLaneName]
        )
      );
      const crossFloor = from.floorId !== to.floorId;
      next = {
        ...document,
        lanes: [...document.lanes, {
          editorId: allocate(),
          fromId: command.fromId,
          toId: command.toId,
          direction: "ONE_WAY",
          length: structuredNumber(laneLength(document, command.fromId, command.toId), 4),
          speedLimit: null,
          type: crossFloor ? "LIFT" : "NORMAL",
          vdaEdgeId: uniqueIdentifier(`E-${from.code}-${to.code}`, usedEdges),
          reverseVdaEdgeId: null,
          rmfLaneName: uniqueIdentifier(`${from.code}_to_${to.code}`, usedNames),
          reverseRmfLaneName: null,
          properties: { raw: "{}" }
        }]
      };
      break;
    }
    case "lane.update": {
      const usedEdges = new Set(
        document.lanes.flatMap((lane) =>
          lane.reverseVdaEdgeId ? [lane.vdaEdgeId, lane.reverseVdaEdgeId] : [lane.vdaEdgeId]
        )
      );
      const usedNames = new Set(
        document.lanes.flatMap((lane) =>
          lane.reverseRmfLaneName ? [lane.rmfLaneName, lane.reverseRmfLaneName] : [lane.rmfLaneName]
        )
      );
      next = {
        ...document,
        lanes: replaceById(document.lanes, command.editorId, (lane) => {
          usedEdges.delete(lane.vdaEdgeId);
          if (lane.reverseVdaEdgeId) usedEdges.delete(lane.reverseVdaEdgeId);
          usedNames.delete(lane.rmfLaneName);
          if (lane.reverseRmfLaneName) usedNames.delete(lane.reverseRmfLaneName);
          const updated: StructuredLane = {
            ...lane,
            ...command.patch,
            length:
              command.patch.length === undefined
                ? lane.length
                : structuredNumber(command.patch.length, 4),
            speedLimit:
              command.patch.speedLimit === undefined
                ? lane.speedLimit
                : command.patch.speedLimit === null
                  ? null
                  : structuredNumber(command.patch.speedLimit, 4)
          };
          if (updated.direction === "ONE_WAY") {
            updated.reverseVdaEdgeId = null;
            updated.reverseRmfLaneName = null;
          } else {
            const from = document.waypoints.find((value) => value.editorId === updated.fromId);
            const to = document.waypoints.find((value) => value.editorId === updated.toId);
            if (!from || !to) throw new Error("lane 引用了未知 waypoint");
            updated.reverseVdaEdgeId =
              command.patch.reverseVdaEdgeId ??
              lane.reverseVdaEdgeId ??
              uniqueIdentifier(`E-${to.code}-${from.code}`, usedEdges);
            updated.reverseRmfLaneName =
              command.patch.reverseRmfLaneName ??
              lane.reverseRmfLaneName ??
              uniqueIdentifier(`${to.code}_to_${from.code}`, usedNames);
          }
          return updated;
        }, "lane")
      };
      break;
    }
    case "lane.recalculate-length":
      next = {
        ...document,
        lanes: replaceById(document.lanes, command.editorId, (lane) => ({
          ...lane,
          length: structuredNumber(laneLength(document, lane.fromId, lane.toId), 4)
        }), "lane")
      };
      break;
    case "lane.delete": {
      if (!document.lanes.some((lane) => lane.editorId === command.editorId)) {
        throw new Error(`找不到 lane ${command.editorId}`);
      }
      next = {
        ...document,
        lanes: document.lanes.filter((lane) => lane.editorId !== command.editorId)
      };
      break;
    }
    case "location.add": {
      if (document.locations.length >= STRUCTURED_MAX_LOCATIONS) {
        throw new Error("location 已达到本地编辑上限");
      }
      const waypoint = document.waypoints.find(
        (value) => value.editorId === command.waypointId
      );
      if (!waypoint) throw new Error("新增 location 引用了未知 waypoint");
      const type: StructuredLocationType =
        waypoint.type === "CHARGER"
          ? "CHARGER"
          : waypoint.type === "PARKING"
            ? "PARKING"
            : "WORKSTATION";
      const usedCodes = new Set(document.locations.map((location) => location.code));
      const code = uniqueIdentifier(`LOC-${waypoint.code}`, usedCodes);
      const enabled = !document.locations.some(
        (location) => location.waypointId === waypoint.editorId && location.enabled
      );
      next = {
        ...document,
        locations: [...document.locations, {
          editorId: allocate(),
          code,
          name: code,
          type,
          waypointId: waypoint.editorId,
          enabled,
          properties: { raw: "{}" }
        }]
      };
      break;
    }
    case "location.update":
      next = {
        ...document,
        locations: replaceById(document.locations, command.editorId, (location) => ({
          ...location,
          ...command.patch
        }), "location")
      };
      break;
    case "location.delete": {
      if (!document.locations.some((location) => location.editorId === command.editorId)) {
        throw new Error(`找不到 location ${command.editorId}`);
      }
      next = {
        ...document,
        locations: document.locations.filter(
          (location) => location.editorId !== command.editorId
        )
      };
      break;
    }
  }

  assertDocumentInvariants(next);
  return { document: next, nextEditorId: nextId };
}

function historyEntry(session: StructuredDraftSession): StructuredHistoryEntry {
  return {
    document: session.document,
    isEntry: session.atEntry
  };
}

function capHistory(values: StructuredHistoryEntry[]): StructuredHistoryEntry[] {
  return values.slice(-STRUCTURED_HISTORY_LIMIT);
}

export function openStructuredSession(
  canonicalSource: string,
  entrySourceText: string,
  entryRevision: number,
  sourceSha256 = ""
): StructuredDraftSession {
  if (!Number.isSafeInteger(entryRevision) || entryRevision < 0) {
    throw new Error("entryRevision 必须是非负安全整数");
  }
  const parsed = parseStructuredMap(canonicalSource);
  assertDocumentInvariants(parsed.document);
  const serialized = serializeStructuredMap(parsed.document);
  return {
    atEntry: true,
    currentSourceText: entrySourceText,
    document: parsed.document,
    entryRevision,
    entrySourceText,
    future: [],
    nextEditorId: parsed.nextEditorId,
    past: [],
    pathIndex:
      canonicalSource === entrySourceText ? serialized.pathIndex : {},
    sourceSha256,
    validatedRevision: entryRevision,
    error: null
  };
}

export function rebaseStructuredSession(
  _session: StructuredDraftSession,
  canonicalSource: string,
  currentSourceText: string,
  revision: number,
  sourceSha256 = ""
): StructuredDraftSession {
  return openStructuredSession(
    canonicalSource,
    currentSourceText,
    revision,
    sourceSha256
  );
}

export function applyStructuredCommand(
  session: StructuredDraftSession,
  command: StructuredCommand
): StructuredEditResult {
  try {
    const applied = applyCommand(session.document, command, session.nextEditorId);
    const serialized = serializeStructuredMap(applied.document);
    return {
      session: {
        ...session,
        currentSourceText: serialized.workingSource,
        atEntry: false,
        document: applied.document,
        nextEditorId: applied.nextEditorId,
        past: capHistory([...session.past, historyEntry(session)]),
        future: [],
        pathIndex: serialized.pathIndex,
        sourceSha256: "",
        validatedRevision: -1,
        error: null
      },
      sourceText: serialized.workingSource
    };
  } catch (reason) {
    return {
      session: { ...session, error: message(reason) },
      sourceText: null
    };
  }
}

export function undoStructuredCommand(
  session: StructuredDraftSession
): StructuredEditResult {
  const previous = session.past[session.past.length - 1];
  if (!previous) {
    return {
      session: { ...session, error: "没有可撤销的结构化编辑" },
      sourceText: null
    };
  }
  const previousSerialization = previous.isEntry
    ? null
    : serializeStructuredMap(previous.document);
  const nextSession: StructuredDraftSession = {
    ...session,
    atEntry: previous.isEntry,
    currentSourceText: previous.isEntry
      ? session.entrySourceText
      : previousSerialization!.workingSource,
    document: previous.document,
    past: session.past.slice(0, -1),
    future: capHistory([...session.future, historyEntry(session)]),
    pathIndex: previousSerialization?.pathIndex ?? {},
    sourceSha256: "",
    validatedRevision: -1,
    error: null
  };
  return { session: nextSession, sourceText: nextSession.currentSourceText };
}

export function redoStructuredCommand(
  session: StructuredDraftSession
): StructuredEditResult {
  const next = session.future[session.future.length - 1];
  if (!next) {
    return {
      session: { ...session, error: "没有可重做的结构化编辑" },
      sourceText: null
    };
  }
  const nextSerialization = next.isEntry
    ? null
    : serializeStructuredMap(next.document);
  const nextSession: StructuredDraftSession = {
    ...session,
    atEntry: next.isEntry,
    currentSourceText: next.isEntry
      ? session.entrySourceText
      : nextSerialization!.workingSource,
    document: next.document,
    past: capHistory([...session.past, historyEntry(session)]),
    future: session.future.slice(0, -1),
    pathIndex: nextSerialization?.pathIndex ?? {},
    sourceSha256: "",
    validatedRevision: -1,
    error: null
  };
  return { session: nextSession, sourceText: nextSession.currentSourceText };
}

export function structuredDocumentToTopology(
  document: StructuredMapDocument
): SourceDraftTopology {
  const floorById = new Map(document.floors.map((floor) => [floor.editorId, floor]));
  const waypointById = new Map(
    document.waypoints.map((waypoint) => [waypoint.editorId, waypoint])
  );
  const topology: SourceDraftTopology = {
    coordinateFrame: "FLOOR_SOURCE",
    schemaVersion: "mhs.map/v1",
    sourceKind: "SOURCE_DRAFT",
    floors: document.floors.map((floor) => ({
      code: floor.code,
      name: floor.name,
      elevation: floor.elevation.value
    })),
    waypoints: document.waypoints.map((waypoint) => {
      const floor = floorById.get(waypoint.floorId);
      if (!floor) throw new Error(`waypoint ${waypoint.code} 引用了未知 floor`);
      const position = { x: waypoint.x.value, y: waypoint.y.value };
      return {
        code: waypoint.code,
        floorCode: floor.code,
        displayPosition: position,
        sourcePosition: position,
        properties: {},
        rmfWaypointName: waypoint.rmfWaypointName,
        type: waypoint.type,
        vdaNodeId: waypoint.vdaNodeId,
        yaw: waypoint.yaw.value
      };
    }),
    lanes: document.lanes.map((lane) => {
      const from = waypointById.get(lane.fromId);
      const to = waypointById.get(lane.toId);
      if (!from || !to) throw new Error(`lane ${lane.editorId} 引用了未知 waypoint`);
      return {
        direction: lane.direction,
        from: from.code,
        length: lane.length.value,
        properties: {},
        ...(lane.reverseRmfLaneName
          ? { reverseRmfLaneName: lane.reverseRmfLaneName }
          : {}),
        ...(lane.reverseVdaEdgeId
          ? { reverseVdaEdgeId: lane.reverseVdaEdgeId }
          : {}),
        rmfLaneName: lane.rmfLaneName,
        ...(lane.speedLimit ? { speedLimit: lane.speedLimit.value } : {}),
        to: to.code,
        type: lane.type,
        vdaEdgeId: lane.vdaEdgeId
      };
    }),
    locations: document.locations.map((location) => {
      const waypoint = waypointById.get(location.waypointId);
      if (!waypoint) throw new Error(`location ${location.code} 引用了未知 waypoint`);
      return {
        code: location.code,
        enabled: location.enabled,
        name: location.name,
        properties: {},
        type: location.type,
        waypointCode: waypoint.code
      };
    })
  };
  assertTopologyReferences(topology);
  return topology;
}

export function currentStructuredPathIndex(
  session: StructuredDraftSession
): StructuredPathIndex {
  return session.pathIndex;
}
