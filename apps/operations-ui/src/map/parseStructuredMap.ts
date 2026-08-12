import {
  STRUCTURED_MAX_FLOORS,
  STRUCTURED_MAX_LANES,
  STRUCTURED_MAX_LOCATIONS,
  STRUCTURED_MAX_WAYPOINTS,
  type EditorId,
  type RawProperties,
  type StructuredFloor,
  type StructuredLane,
  type StructuredLaneDirection,
  type StructuredLaneType,
  type StructuredLocation,
  type StructuredLocationType,
  type StructuredMapDocument,
  type StructuredNumber,
  type StructuredWaypoint,
  type StructuredWaypointType
} from "./structuredDraftTypes";

class JsonCursor {
  index = 0;

  constructor(private readonly source: string) {}

  private skipWhitespace(): void {
    while (/\s/.test(this.source[this.index] ?? "")) this.index += 1;
  }

  private fail(message: string): never {
    throw new Error(`canonicalSource ${message} (byte ${this.index})`);
  }

  peek(): string {
    this.skipWhitespace();
    return this.source[this.index] ?? "";
  }

  expect(character: string): void {
    this.skipWhitespace();
    if (this.source[this.index] !== character) {
      this.fail(`应包含 ${JSON.stringify(character)}`);
    }
    this.index += 1;
  }

  readString(): string {
    this.skipWhitespace();
    const start = this.index;
    if (this.source[this.index] !== '"') this.fail("字符串字段格式非法");
    this.index += 1;
    while (this.index < this.source.length) {
      const character = this.source[this.index++];
      if (character === '"') {
        const raw = this.source.slice(start, this.index);
        try {
          const value: unknown = JSON.parse(raw);
          if (typeof value !== "string") this.fail("字符串字段格式非法");
          return value;
        } catch {
          this.fail("字符串转义非法");
        }
      }
      if (character === "\\") {
        const escaped = this.source[this.index++];
        if (escaped === "u") {
          const hex = this.source.slice(this.index, this.index + 4);
          if (!/^[0-9a-fA-F]{4}$/.test(hex)) this.fail("Unicode 转义非法");
          this.index += 4;
        } else if (!'"\\/bfnrt'.includes(escaped ?? "")) {
          this.fail("字符串转义非法");
        }
      } else if ((character?.charCodeAt(0) ?? 0) < 0x20) {
        this.fail("字符串包含控制字符");
      }
    }
    this.fail("字符串未闭合");
  }

  readNumber(): StructuredNumber {
    this.skipWhitespace();
    const start = this.index;
    if (this.source[this.index] === "-") this.index += 1;
    if (this.source[this.index] === "0") {
      this.index += 1;
    } else {
      const digitStart = this.index;
      while (/[0-9]/.test(this.source[this.index] ?? "")) this.index += 1;
      if (this.index === digitStart) this.fail("数值格式非法");
    }
    if (this.source[this.index] === ".") {
      this.index += 1;
      const fractionStart = this.index;
      while (/[0-9]/.test(this.source[this.index] ?? "")) this.index += 1;
      if (this.index === fractionStart) this.fail("数值小数格式非法");
    }
    if (this.source[this.index] === "e" || this.source[this.index] === "E") {
      this.index += 1;
      if (this.source[this.index] === "+" || this.source[this.index] === "-") {
        this.index += 1;
      }
      const exponentStart = this.index;
      while (/[0-9]/.test(this.source[this.index] ?? "")) this.index += 1;
      if (this.index === exponentStart) this.fail("数值指数格式非法");
    }
    const raw = this.source.slice(start, this.index);
    const value = Number(raw);
    if (!raw || !Number.isFinite(value)) this.fail("数值必须是有限数");
    return { raw, value };
  }

  readBoolean(): boolean {
    this.skipWhitespace();
    if (this.source.startsWith("true", this.index)) {
      this.index += 4;
      return true;
    }
    if (this.source.startsWith("false", this.index)) {
      this.index += 5;
      return false;
    }
    this.fail("布尔字段格式非法");
  }

  readNullableString(): string | null {
    this.skipWhitespace();
    if (this.source.startsWith("null", this.index)) {
      this.index += 4;
      return null;
    }
    return this.readString();
  }

  readObject(
    readers: Record<string, () => void>,
    required: readonly string[] = Object.keys(readers)
  ): void {
    this.expect("{");
    const seen = new Set<string>();
    if (this.peek() !== "}") {
      while (true) {
        const key = this.readString();
        if (seen.has(key)) this.fail(`包含重复字段 ${key}`);
        seen.add(key);
        this.expect(":");
        const reader = readers[key];
        if (!reader) this.fail(`包含未知字段 ${key}`);
        reader();
        if (this.peek() !== ",") break;
        this.index += 1;
      }
    }
    this.expect("}");
    for (const key of required) {
      if (!seen.has(key)) this.fail(`缺少字段 ${key}`);
    }
  }

  readArray<T>(reader: () => T): T[] {
    this.expect("[");
    const values: T[] = [];
    if (this.peek() !== "]") {
      while (true) {
        values.push(reader());
        if (this.peek() !== ",") break;
        this.index += 1;
      }
    }
    this.expect("]");
    return values;
  }

  readRawObject(): RawProperties {
    this.skipWhitespace();
    if (this.source[this.index] !== "{") this.fail("properties 必须是对象");
    const start = this.index;
    this.skipValue(0);
    return { raw: this.source.slice(start, this.index) };
  }

  private skipValue(depth: number): void {
    if (depth > 32) this.fail("JSON 深度超过结构化编辑上限");
    this.skipWhitespace();
    const character = this.source[this.index];
    if (character === '"') {
      this.readString();
      return;
    }
    if (character === "{") {
      this.index += 1;
      const keys = new Set<string>();
      if (this.peek() !== "}") {
        while (true) {
          const key = this.readString();
          if (keys.has(key)) this.fail(`properties 包含重复字段 ${key}`);
          keys.add(key);
          this.expect(":");
          this.skipValue(depth + 1);
          if (this.peek() !== ",") break;
          this.index += 1;
        }
      }
      this.expect("}");
      return;
    }
    if (character === "[") {
      this.index += 1;
      if (this.peek() !== "]") {
        while (true) {
          this.skipValue(depth + 1);
          if (this.peek() !== ",") break;
          this.index += 1;
        }
      }
      this.expect("]");
      return;
    }
    if (character === "t" || character === "f") {
      this.readBoolean();
      return;
    }
    if (character === "n" && this.source.startsWith("null", this.index)) {
      this.index += 4;
      return;
    }
    this.readNumber();
  }

  finish(): void {
    this.skipWhitespace();
    if (this.index !== this.source.length) this.fail("末尾包含额外内容");
  }
}

function enumeration<T extends string>(
  value: string,
  allowed: readonly T[],
  label: string
): T {
  if (!allowed.includes(value as T)) throw new Error(`${label} 枚举值不受支持`);
  return value as T;
}

function uniqueByCode<T extends { code: string }>(
  values: T[],
  label: string
): Map<string, T> {
  const result = new Map<string, T>();
  for (const value of values) {
    if (result.has(value.code)) throw new Error(`${label} code 重复: ${value.code}`);
    result.set(value.code, value);
  }
  return result;
}

interface ParsedWaypoint extends Omit<StructuredWaypoint, "editorId" | "floorId"> {
  floorCode: string;
}

interface ParsedLane extends Omit<StructuredLane, "editorId" | "fromId" | "toId"> {
  from: string;
  to: string;
}

interface ParsedLocation extends Omit<StructuredLocation, "editorId" | "waypointId"> {
  waypointCode: string;
}

export interface ParsedStructuredMap {
  document: StructuredMapDocument;
  nextEditorId: number;
}

export function assertRawProperties(raw: string): void {
  const cursor = new JsonCursor(raw);
  cursor.readRawObject();
  cursor.finish();
}

export function parseStructuredMap(canonicalSource: string): ParsedStructuredMap {
  const cursor = new JsonCursor(canonicalSource);
  let nextEditorId = 1;
  const allocate = (): EditorId => `editor-${nextEditorId++}`;

  let schemaVersion = "";
  let siteCode = "";
  let siteName = "";
  let timezone = "";
  let version = "";
  let mapName = "";
  let baseVersion: string | null = null;
  let floors: StructuredFloor[] = [];
  let parsedWaypoints: ParsedWaypoint[] = [];
  let parsedLanes: ParsedLane[] = [];
  let parsedLocations: ParsedLocation[] = [];

  const readProperties = (set: (value: RawProperties) => void) => {
    set(cursor.readRawObject());
  };
  const readFloor = (): StructuredFloor => {
    let code = "";
    let name = "";
    let elevation: StructuredNumber = { raw: "0", value: 0 };
    cursor.readObject({
      code: () => { code = cursor.readString(); },
      name: () => { name = cursor.readString(); },
      elevation: () => { elevation = cursor.readNumber(); }
    });
    return { editorId: allocate(), code, name, elevation };
  };
  const readWaypoint = (): ParsedWaypoint => {
    let code = "";
    let floorCode = "";
    let x: StructuredNumber = { raw: "0", value: 0 };
    let y: StructuredNumber = { raw: "0", value: 0 };
    let yaw: StructuredNumber = { raw: "0", value: 0 };
    let type: StructuredWaypointType = "NORMAL";
    let vdaNodeId = "";
    let rmfWaypointName = "";
    let properties: RawProperties = { raw: "{}" };
    cursor.readObject(
      {
        code: () => { code = cursor.readString(); },
        floorCode: () => { floorCode = cursor.readString(); },
        x: () => { x = cursor.readNumber(); },
        y: () => { y = cursor.readNumber(); },
        yaw: () => { yaw = cursor.readNumber(); },
        type: () => {
          type = enumeration(cursor.readString(), [
            "NORMAL", "LOCATION", "CHARGER", "PARKING", "LIFT", "DOOR", "WAITING"
          ] as const, "waypoint.type");
        },
        vdaNodeId: () => { vdaNodeId = cursor.readString(); },
        rmfWaypointName: () => { rmfWaypointName = cursor.readString(); },
        properties: () => readProperties((value) => { properties = value; })
      },
      ["code", "floorCode", "x", "y", "yaw", "type", "vdaNodeId", "rmfWaypointName"]
        .concat("properties")
    );
    return { code, floorCode, x, y, yaw, type, vdaNodeId, rmfWaypointName, properties };
  };
  const readLane = (): ParsedLane => {
    let from = "";
    let to = "";
    let direction: StructuredLaneDirection = "ONE_WAY";
    let length: StructuredNumber = { raw: "0", value: 0 };
    let speedLimit: StructuredNumber | null = null;
    let type: StructuredLaneType = "NORMAL";
    let vdaEdgeId = "";
    let reverseVdaEdgeId: string | null = null;
    let rmfLaneName = "";
    let reverseRmfLaneName: string | null = null;
    let sawReverseVdaEdgeId = false;
    let sawReverseRmfLaneName = false;
    let properties: RawProperties = { raw: "{}" };
    cursor.readObject(
      {
        from: () => { from = cursor.readString(); },
        to: () => { to = cursor.readString(); },
        direction: () => {
          direction = enumeration(cursor.readString(), ["ONE_WAY", "TWO_WAY"] as const, "lane.direction");
        },
        length: () => { length = cursor.readNumber(); },
        speedLimit: () => { speedLimit = cursor.readNumber(); },
        type: () => {
          type = enumeration(cursor.readString(), [
            "NORMAL", "NARROW", "INTERSECTION", "LIFT", "DOOR"
          ] as const, "lane.type");
        },
        vdaEdgeId: () => { vdaEdgeId = cursor.readString(); },
        reverseVdaEdgeId: () => {
          sawReverseVdaEdgeId = true;
          reverseVdaEdgeId = cursor.readString();
        },
        rmfLaneName: () => { rmfLaneName = cursor.readString(); },
        reverseRmfLaneName: () => {
          sawReverseRmfLaneName = true;
          reverseRmfLaneName = cursor.readString();
        },
        properties: () => readProperties((value) => { properties = value; })
      },
      ["from", "to", "direction", "length", "type", "vdaEdgeId", "rmfLaneName", "properties"]
    );
    const parsedDirection = direction as StructuredLaneDirection;
    if (parsedDirection === "TWO_WAY" && (!reverseVdaEdgeId || !reverseRmfLaneName)) {
      throw new Error("TWO_WAY lane 缺少反向 identity");
    }
    if (
      parsedDirection === "ONE_WAY" &&
      (sawReverseVdaEdgeId || sawReverseRmfLaneName)
    ) {
      throw new Error("ONE_WAY lane 不允许反向 identity");
    }
    if (parsedDirection === "ONE_WAY") {
      reverseVdaEdgeId = null;
      reverseRmfLaneName = null;
    }
    return {
      from, to, direction: parsedDirection, length, speedLimit, type, vdaEdgeId,
      reverseVdaEdgeId, rmfLaneName, reverseRmfLaneName, properties
    };
  };
  const readLocation = (): ParsedLocation => {
    let code = "";
    let name = "";
    let type: StructuredLocationType = "WORKSTATION";
    let waypointCode = "";
    let enabled = true;
    let properties: RawProperties = { raw: "{}" };
    cursor.readObject(
      {
        code: () => { code = cursor.readString(); },
        name: () => { name = cursor.readString(); },
        type: () => {
          type = enumeration(cursor.readString(), [
            "PICKUP", "DROPOFF", "WORKSTATION", "STORAGE", "CHARGER", "PARKING"
          ] as const, "location.type");
        },
        waypointCode: () => { waypointCode = cursor.readString(); },
        enabled: () => { enabled = cursor.readBoolean(); },
        properties: () => readProperties((value) => { properties = value; })
      },
      ["code", "name", "type", "waypointCode", "enabled", "properties"]
    );
    return { code, name, type, waypointCode, enabled, properties };
  };

  cursor.readObject({
    schemaVersion: () => { schemaVersion = cursor.readString(); },
    site: () => cursor.readObject({
      code: () => { siteCode = cursor.readString(); },
      name: () => { siteName = cursor.readString(); },
      timezone: () => { timezone = cursor.readString(); }
    }),
    mapVersion: () => cursor.readObject(
      {
        version: () => { version = cursor.readString(); },
        name: () => { mapName = cursor.readString(); },
        baseVersion: () => { baseVersion = cursor.readNullableString(); }
      },
      ["version", "name"]
    ),
    floors: () => { floors = cursor.readArray(readFloor); },
    waypoints: () => { parsedWaypoints = cursor.readArray(readWaypoint); },
    lanes: () => { parsedLanes = cursor.readArray(readLane); },
    locations: () => { parsedLocations = cursor.readArray(readLocation); }
  });
  cursor.finish();
  if (schemaVersion !== "mhs.map/v1") throw new Error("structured editor 只支持 mhs.map/v1");
  if (floors.length === 0 || parsedWaypoints.length === 0) {
    throw new Error("structured editor 需要至少一个 floor 和 waypoint");
  }
  if (
    floors.length > STRUCTURED_MAX_FLOORS ||
    parsedWaypoints.length > STRUCTURED_MAX_WAYPOINTS ||
    parsedLanes.length > STRUCTURED_MAX_LANES ||
    parsedLocations.length > STRUCTURED_MAX_LOCATIONS
  ) {
    throw new Error("地图超过本地图形编辑对象预算，请继续使用 Raw 模式");
  }

  const floorByCode = uniqueByCode(floors, "floor");
  const waypoints: StructuredWaypoint[] = parsedWaypoints.map((waypoint) => {
    const floor = floorByCode.get(waypoint.floorCode);
    if (!floor) throw new Error(`waypoint ${waypoint.code} 引用了未知 floor`);
    const { floorCode: _floorCode, ...rest } = waypoint;
    return { ...rest, editorId: allocate(), floorId: floor.editorId };
  });
  const waypointByCode = uniqueByCode(waypoints, "waypoint");
  const lanes: StructuredLane[] = parsedLanes.map((lane) => {
    const from = waypointByCode.get(lane.from);
    const to = waypointByCode.get(lane.to);
    if (!from || !to) throw new Error(`lane ${lane.vdaEdgeId} 引用了未知 waypoint`);
    const { from: _from, to: _to, ...rest } = lane;
    return { ...rest, editorId: allocate(), fromId: from.editorId, toId: to.editorId };
  });
  const locations: StructuredLocation[] = parsedLocations.map((location) => {
    const waypoint = waypointByCode.get(location.waypointCode);
    if (!waypoint) throw new Error(`location ${location.code} 引用了未知 waypoint`);
    const { waypointCode: _waypointCode, ...rest } = location;
    return { ...rest, editorId: allocate(), waypointId: waypoint.editorId };
  });
  uniqueByCode(locations, "location");

  return {
    document: {
      schemaVersion: "mhs.map/v1",
      site: { code: siteCode, name: siteName, timezone },
      mapVersion: { version, name: mapName, baseVersion },
      floors,
      waypoints,
      lanes,
      locations
    },
    nextEditorId
  };
}
