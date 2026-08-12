import { Plus, Redo2, RotateCcw, Trash2, Undo2 } from "lucide-react";
import {
  createContext,
  useCallback,
  useContext,
  useEffect,
  useId,
  useMemo,
  useRef,
  useState,
  type ReactNode
} from "react";
import { selectionForStructuredIssuePath } from "../map/serializeStructuredMap";
import type {
  StructuredCommand,
  StructuredDraftSession,
  StructuredFloor,
  StructuredLane,
  StructuredLocation,
  StructuredSelection,
  StructuredWaypoint
} from "../map/structuredDraftTypes";
import {
  MapStructuredCanvas,
  type MapStructuredCanvasMode,
  type MapStructuredCanvasSelection
} from "./MapStructuredCanvas";

const WAYPOINT_TYPES = [
  "NORMAL",
  "LOCATION",
  "CHARGER",
  "PARKING",
  "LIFT",
  "DOOR",
  "WAITING"
] as const;
const LANE_TYPES = ["NORMAL", "NARROW", "INTERSECTION", "LIFT", "DOOR"] as const;
const LOCATION_TYPES = [
  "PICKUP",
  "DROPOFF",
  "WORKSTATION",
  "STORAGE",
  "CHARGER",
  "PARKING"
] as const;

interface CommitContextValue {
  resetSignal: object;
  reportPending: (fieldId: string, pending: boolean) => void;
}

const CommitContext = createContext<CommitContextValue | null>(null);

interface CommitFieldProps {
  label: string;
  value: string | number;
  type?: "text" | "number";
  step?: string;
  allowEmpty?: boolean;
  onCommit: (value: string) => void;
}

function CommitField({
  label,
  value,
  type = "text",
  step,
  allowEmpty = false,
  onCommit
}: CommitFieldProps) {
  const commitContext = useContext(CommitContext);
  const fieldId = useId();
  const externalValue = String(value);
  const [draft, setDraft] = useState(externalValue);
  const skipNextCommit = useRef(false);

  useEffect(
    () => setDraft(externalValue),
    [externalValue, commitContext?.resetSignal]
  );
  useEffect(() => {
    commitContext?.reportPending(fieldId, draft !== externalValue);
    return () => commitContext?.reportPending(fieldId, false);
  }, [commitContext, draft, externalValue, fieldId]);

  const commit = () => {
    if (skipNextCommit.current) {
      skipNextCommit.current = false;
      setDraft(externalValue);
      return;
    }
    if (draft === externalValue) return;
    if (
      type === "number" &&
      ((!allowEmpty && draft.trim() === "") ||
        (draft.trim() !== "" && !Number.isFinite(Number(draft))))
    ) {
      setDraft(externalValue);
      return;
    }
    onCommit(draft);
  };

  return (
    <label className="structured-field">
      <span>{label}</span>
      <input
        aria-label={label}
        type={type}
        step={step}
        value={draft}
        onChange={(event) => setDraft(event.target.value)}
        onBlur={commit}
        onKeyDown={(event) => {
          if (event.key === "Enter") event.currentTarget.blur();
          if (event.key === "Escape") {
            event.preventDefault();
            skipNextCommit.current = true;
            setDraft(externalValue);
            event.currentTarget.blur();
          }
        }}
      />
    </label>
  );
}

function parseFinite(value: string): number | null {
  const parsed = Number(value);
  return value.trim() !== "" && Number.isFinite(parsed) ? parsed : null;
}

function ReadOnlyProperties({ raw }: { raw: string }) {
  return (
    <div className="structured-properties">
      <span>properties · Raw 模式编辑</span>
      <pre>{raw}</pre>
    </div>
  );
}

function EntityActions({
  onDelete,
  children
}: {
  onDelete: () => void;
  children?: ReactNode;
}) {
  return (
    <div className="structured-inspector__actions">
      {children}
      <button className="topbar__state structured-danger" onClick={onDelete}>
        <Trash2 size={14} />删除
      </button>
    </div>
  );
}

function WaypointInspector({
  waypoint,
  session,
  command
}: {
  waypoint: StructuredWaypoint;
  session: StructuredDraftSession;
  command: (command: StructuredCommand) => void;
}) {
  const update = (patch: Extract<StructuredCommand, { kind: "waypoint.update" }>["patch"]) =>
    command({ kind: "waypoint.update", editorId: waypoint.editorId, patch });
  return (
    <>
      <CommitField label="Waypoint code" value={waypoint.code} onCommit={(code) => update({ code })} />
      <label className="structured-field">
        <span>Floor</span>
        <select value={waypoint.floorId} onChange={(event) => update({ floorId: event.target.value })}>
          {session.document.floors.map((floor) => (
            <option key={floor.editorId} value={floor.editorId}>{floor.code} · {floor.name}</option>
          ))}
        </select>
      </label>
      <div className="structured-field-grid">
        <CommitField label="x (m)" type="number" step="0.0001" value={waypoint.x.value} onCommit={(value) => {
          const x = parseFinite(value); if (x !== null) update({ x });
        }} />
        <CommitField label="y (m)" type="number" step="0.0001" value={waypoint.y.value} onCommit={(value) => {
          const y = parseFinite(value); if (y !== null) update({ y });
        }} />
      </div>
      <CommitField label="yaw (rad)" type="number" step="0.000001" value={waypoint.yaw.value} onCommit={(value) => {
        const yaw = parseFinite(value); if (yaw !== null) update({ yaw });
      }} />
      <label className="structured-field"><span>Type</span>
        <select value={waypoint.type} onChange={(event) => update({ type: event.target.value as StructuredWaypoint["type"] })}>
          {WAYPOINT_TYPES.map((type) => <option key={type}>{type}</option>)}
        </select>
      </label>
      <CommitField label="VDA node ID" value={waypoint.vdaNodeId} onCommit={(vdaNodeId) => update({ vdaNodeId })} />
      <CommitField label="RMF waypoint" value={waypoint.rmfWaypointName} onCommit={(rmfWaypointName) => update({ rmfWaypointName })} />
      <ReadOnlyProperties raw={waypoint.properties.raw} />
      <EntityActions onDelete={() => command({ kind: "waypoint.delete", editorId: waypoint.editorId })}>
        <button className="topbar__state" onClick={() => command({ kind: "location.add", waypointId: waypoint.editorId })}>
          <Plus size={14} />绑定 Location
        </button>
      </EntityActions>
    </>
  );
}

function LaneInspector({
  lane,
  session,
  command
}: {
  lane: StructuredLane;
  session: StructuredDraftSession;
  command: (command: StructuredCommand) => void;
}) {
  const update = (patch: Extract<StructuredCommand, { kind: "lane.update" }>["patch"]) =>
    command({ kind: "lane.update", editorId: lane.editorId, patch });
  const waypointOptions = session.document.waypoints.map((waypoint) => (
    <option key={waypoint.editorId} value={waypoint.editorId}>{waypoint.code}</option>
  ));
  return (
    <>
      <label className="structured-field"><span>From</span>
        <select value={lane.fromId} onChange={(event) => update({ fromId: event.target.value })}>{waypointOptions}</select>
      </label>
      <label className="structured-field"><span>To</span>
        <select value={lane.toId} onChange={(event) => update({ toId: event.target.value })}>{waypointOptions}</select>
      </label>
      <label className="structured-field"><span>Direction</span>
        <select value={lane.direction} onChange={(event) => update({ direction: event.target.value as StructuredLane["direction"] })}>
          <option>ONE_WAY</option><option>TWO_WAY</option>
        </select>
      </label>
      <div className="structured-field-grid">
        <CommitField label="Length (m)" type="number" step="0.0001" value={lane.length.value} onCommit={(value) => {
          const length = parseFinite(value); if (length !== null) update({ length });
        }} />
        <CommitField label="Speed (m/s)" type="number" step="0.0001" allowEmpty value={lane.speedLimit?.value ?? ""} onCommit={(value) => {
          if (value.trim() === "") update({ speedLimit: null });
          else { const speedLimit = parseFinite(value); if (speedLimit !== null) update({ speedLimit }); }
        }} />
      </div>
      <label className="structured-field"><span>Type</span>
        <select value={lane.type} onChange={(event) => update({ type: event.target.value as StructuredLane["type"] })}>
          {LANE_TYPES.map((type) => <option key={type}>{type}</option>)}
        </select>
      </label>
      <CommitField label="VDA edge ID" value={lane.vdaEdgeId} onCommit={(vdaEdgeId) => update({ vdaEdgeId })} />
      <CommitField label="RMF lane" value={lane.rmfLaneName} onCommit={(rmfLaneName) => update({ rmfLaneName })} />
      {lane.direction === "TWO_WAY" && (
        <>
          <CommitField label="Reverse VDA edge ID" value={lane.reverseVdaEdgeId ?? ""} onCommit={(reverseVdaEdgeId) => update({ reverseVdaEdgeId })} />
          <CommitField label="Reverse RMF lane" value={lane.reverseRmfLaneName ?? ""} onCommit={(reverseRmfLaneName) => update({ reverseRmfLaneName })} />
        </>
      )}
      <ReadOnlyProperties raw={lane.properties.raw} />
      <EntityActions onDelete={() => command({ kind: "lane.delete", editorId: lane.editorId })}>
        <button className="topbar__state" onClick={() => command({ kind: "lane.recalculate-length", editorId: lane.editorId })}>
          <RotateCcw size={14} />按几何重算
        </button>
      </EntityActions>
    </>
  );
}

function LocationInspector({
  location,
  session,
  command
}: {
  location: StructuredLocation;
  session: StructuredDraftSession;
  command: (command: StructuredCommand) => void;
}) {
  const update = (patch: Extract<StructuredCommand, { kind: "location.update" }>["patch"]) =>
    command({ kind: "location.update", editorId: location.editorId, patch });
  return (
    <>
      <CommitField label="Location code" value={location.code} onCommit={(code) => update({ code })} />
      <CommitField label="Name" value={location.name} onCommit={(name) => update({ name })} />
      <label className="structured-field"><span>Type</span>
        <select value={location.type} onChange={(event) => update({ type: event.target.value as StructuredLocation["type"] })}>
          {LOCATION_TYPES.map((type) => <option key={type}>{type}</option>)}
        </select>
      </label>
      <label className="structured-field"><span>Waypoint</span>
        <select value={location.waypointId} onChange={(event) => update({ waypointId: event.target.value })}>
          {session.document.waypoints.map((waypoint) => <option key={waypoint.editorId} value={waypoint.editorId}>{waypoint.code}</option>)}
        </select>
      </label>
      <label className="structured-check">
        <input type="checkbox" checked={location.enabled} onChange={(event) => update({ enabled: event.target.checked })} />
        <span>Enabled destination</span>
      </label>
      <ReadOnlyProperties raw={location.properties.raw} />
      <EntityActions onDelete={() => command({ kind: "location.delete", editorId: location.editorId })} />
    </>
  );
}

export interface MapStructuredEditorProps {
  session: StructuredDraftSession;
  sourceValidated: boolean;
  issuePath: string | null;
  onIssueHandled: () => void;
  onPendingChange: (pending: boolean) => void;
  onCommand: (command: StructuredCommand) => void;
  onUndo: () => void;
  onRedo: () => void;
  onShowRaw: () => void;
}

export function MapStructuredEditor({
  session,
  sourceValidated,
  issuePath,
  onIssueHandled,
  onPendingChange,
  onCommand,
  onUndo,
  onRedo,
  onShowRaw
}: MapStructuredEditorProps) {
  const document = session.document;
  const [floorId, setFloorId] = useState(document.floors[0]?.editorId ?? "");
  const [selection, setSelection] = useState<StructuredSelection | null>(
    document.floors[0] ? { kind: "floor", editorId: document.floors[0].editorId } : null
  );
  const [mode, setMode] = useState<MapStructuredCanvasMode>("select");
  const [laneFromId, setLaneFromId] = useState(document.waypoints[0]?.editorId ?? "");
  const [laneToId, setLaneToId] = useState(document.waypoints[1]?.editorId ?? document.waypoints[0]?.editorId ?? "");
  const [pendingFields, setPendingFields] = useState<Set<string>>(() => new Set());
  const reportPending = useCallback((fieldId: string, pending: boolean) => {
    setPendingFields((current) => {
      if (current.has(fieldId) === pending) return current;
      const next = new Set(current);
      if (pending) next.add(fieldId);
      else next.delete(fieldId);
      return next;
    });
  }, []);
  const commitContext = useMemo(
    () => ({ resetSignal: session, reportPending }),
    [reportPending, session]
  );
  const sourceIsValidated = sourceValidated && pendingFields.size === 0;

  useEffect(() => {
    onPendingChange(pendingFields.size > 0);
  }, [onPendingChange, pendingFields.size]);

  useEffect(() => () => onPendingChange(false), [onPendingChange]);

  useEffect(() => {
    const firstFloorId = document.floors[0]?.editorId ?? "";
    setFloorId(firstFloorId);
    setSelection(firstFloorId ? { kind: "floor", editorId: firstFloorId } : null);
    setMode("select");
    setLaneFromId(document.waypoints[0]?.editorId ?? "");
    setLaneToId(
      document.waypoints[1]?.editorId ?? document.waypoints[0]?.editorId ?? ""
    );
  }, [session.entryRevision]);

  useEffect(() => {
    if (!document.floors.some((floor) => floor.editorId === floorId)) {
      const next = document.floors[0]?.editorId ?? "";
      setFloorId(next);
      setSelection(next ? { kind: "floor", editorId: next } : null);
    }
  }, [document.floors, floorId]);

  useEffect(() => {
    if (!selection) return;
    const exists =
      selection.kind === "floor"
        ? document.floors.some((item) => item.editorId === selection.editorId)
        : selection.kind === "waypoint"
          ? document.waypoints.some((item) => item.editorId === selection.editorId)
          : selection.kind === "lane"
            ? document.lanes.some((item) => item.editorId === selection.editorId)
            : document.locations.some((item) => item.editorId === selection.editorId);
    if (!exists) setSelection(null);
  }, [document, selection]);

  useEffect(() => {
    if (!document.waypoints.some((item) => item.editorId === laneFromId)) {
      setLaneFromId(document.waypoints[0]?.editorId ?? "");
    }
    if (!document.waypoints.some((item) => item.editorId === laneToId)) {
      setLaneToId(document.waypoints[1]?.editorId ?? document.waypoints[0]?.editorId ?? "");
    }
  }, [document.waypoints, laneFromId, laneToId]);

  const floor = document.floors.find((item) => item.editorId === floorId) ?? document.floors[0];
  const selectedEntity = useMemo(() => {
    if (!selection) return null;
    if (selection.kind === "floor") return document.floors.find((item) => item.editorId === selection.editorId) ?? null;
    if (selection.kind === "waypoint") return document.waypoints.find((item) => item.editorId === selection.editorId) ?? null;
    if (selection.kind === "lane") return document.lanes.find((item) => item.editorId === selection.editorId) ?? null;
    return document.locations.find((item) => item.editorId === selection.editorId) ?? null;
  }, [document, selection]);
  const canvasSelection: MapStructuredCanvasSelection | null =
    selection?.kind === "floor" ? null : selection as MapStructuredCanvasSelection | null;

  const navigateTo = (next: StructuredSelection | null) => {
    setSelection(next);
    if (!next) return;
    if (next.kind === "floor") {
      setFloorId(next.editorId);
      return;
    }
    const waypointId =
      next.kind === "waypoint"
        ? next.editorId
        : next.kind === "lane"
          ? document.lanes.find((item) => item.editorId === next.editorId)?.fromId
          : document.locations.find((item) => item.editorId === next.editorId)?.waypointId;
    const targetFloor = document.waypoints.find((item) => item.editorId === waypointId)?.floorId;
    if (targetFloor) setFloorId(targetFloor);
  };

  useEffect(() => {
    if (!issuePath) return;
    const target = selectionForStructuredIssuePath(session.pathIndex, issuePath);
    if (target) navigateTo(target);
    onIssueHandled();
  }, [issuePath]);

  if (!floor) return null;

  return (
    <CommitContext.Provider value={commitContext}>
    <div className="structured-editor">
      <section className="panel structured-metadata">
        <header className="panel__header">
          <div><h2>Source metadata</h2><small>字段失焦时写回 working source</small></div>
          <span className={`structured-source-state ${sourceIsValidated ? "structured-source-state--valid" : ""}`}>
            {sourceIsValidated
              ? "SERVER VALIDATED"
              : pendingFields.size > 0
                ? "FIELD DRAFT · NOT COMMITTED"
                : "LOCAL EDIT · UNVALIDATED"}
          </span>
        </header>
        <div className="structured-metadata__fields">
          <CommitField label="Site code" value={document.site.code} onCommit={(siteCode) => onCommand({ kind: "metadata.update", patch: { siteCode } })} />
          <CommitField label="Site name" value={document.site.name} onCommit={(siteName) => onCommand({ kind: "metadata.update", patch: { siteName } })} />
          <CommitField label="Timezone" value={document.site.timezone} onCommit={(timezone) => onCommand({ kind: "metadata.update", patch: { timezone } })} />
          <CommitField label="Version" value={document.mapVersion.version} onCommit={(version) => onCommand({ kind: "metadata.update", patch: { version } })} />
          <CommitField label="Map name" value={document.mapVersion.name} onCommit={(mapName) => onCommand({ kind: "metadata.update", patch: { mapName } })} />
          <CommitField label="Base version" value={document.mapVersion.baseVersion ?? ""} onCommit={(baseVersion) => onCommand({ kind: "metadata.update", patch: { baseVersion: baseVersion.trim() || null } })} />
        </div>
      </section>

      <section className="structured-toolbar" aria-label="结构化编辑工具栏">
        <div className="structured-floor-tabs">
          {document.floors.map((item) => (
            <button
              key={item.editorId}
              className={item.editorId === floor.editorId ? "structured-floor-tab structured-floor-tab--active" : "structured-floor-tab"}
              onClick={() => { setFloorId(item.editorId); setSelection({ kind: "floor", editorId: item.editorId }); }}
            >{item.code}</button>
          ))}
          <button className="structured-floor-tab" title="添加楼层" onClick={() => onCommand({ kind: "floor.add" })}><Plus size={14} /></button>
        </div>
        <div className="structured-toolbar__actions">
          <div className="segmented-control">
            {([
              ["select", "选择/拖拽"],
              ["add-waypoint", "添加点"],
              ["connect-lane", "连接 Lane"]
            ] as const).map(([value, label]) => (
              <button key={value} className={mode === value ? "segmented-control__item segmented-control__item--active" : "segmented-control__item"} onClick={() => setMode(value)}>{label}</button>
            ))}
          </div>
          <button className="icon-button" title="Undo" aria-label="Undo structured edit" disabled={session.past.length === 0} onClick={onUndo}><Undo2 size={16} /></button>
          <button className="icon-button" title="Redo" aria-label="Redo structured edit" disabled={session.future.length === 0} onClick={onRedo}><Redo2 size={16} /></button>
          <button className="topbar__state" onClick={onShowRaw}>查看 Raw</button>
        </div>
      </section>

      {session.error && <div className="draft-file-error" role="alert">{session.error}</div>}

      <div className="structured-editor__grid">
        <MapStructuredCanvas
          floorId={floor.editorId}
          floorLabel={`${floor.code} · ${floor.name}`}
          waypoints={document.waypoints.map((item) => ({ ...item, x: item.x.value, y: item.y.value }))}
          lanes={document.lanes}
          locations={document.locations}
          mode={mode}
          selection={canvasSelection}
          sourceState={sourceIsValidated ? "validated" : "unvalidated"}
          onSelectionChange={(next) => setSelection(next)}
          onMoveWaypoint={({ editorId, x, y }) => onCommand({ kind: "waypoint.update", editorId, patch: { x, y } })}
          onAddWaypoint={({ floorId: targetFloorId, x, y }) => onCommand({ kind: "waypoint.add", floorId: targetFloorId, x, y })}
          onConnectWaypoints={({ fromId, toId }) => onCommand({ kind: "lane.add", fromId, toId })}
        />

        <aside className="panel structured-inspector">
          <header className="panel__header">
            <div><span className="map-detail__kind">{selection?.kind.toUpperCase() ?? "SOURCE"}</span>
              <h2>{"code" in (selectedEntity ?? {}) ? String((selectedEntity as { code: string }).code) : selection?.kind === "lane" ? "Lane" : "请选择对象"}</h2>
            </div>
          </header>
          <div className="structured-inspector__body">
            <label className="structured-field">
              <span>Entity navigator</span>
              <select
                value={selection ? `${selection.kind}|${selection.editorId}` : ""}
                onChange={(event) => {
                  const [kind, editorId] = event.target.value.split("|");
                  if (!kind || !editorId) navigateTo(null);
                  else navigateTo({ kind: kind as StructuredSelection["kind"], editorId } as StructuredSelection);
                }}
              >
                <option value="">请选择对象</option>
                <optgroup label="Floors">
                  {document.floors.map((item) => <option key={item.editorId} value={`floor|${item.editorId}`}>{item.code}</option>)}
                </optgroup>
                <optgroup label="Waypoints">
                  {document.waypoints.map((item) => <option key={item.editorId} value={`waypoint|${item.editorId}`}>{item.code}</option>)}
                </optgroup>
                <optgroup label="Lanes">
                  {document.lanes.map((item) => {
                    const from = document.waypoints.find((waypoint) => waypoint.editorId === item.fromId)?.code ?? "?";
                    const to = document.waypoints.find((waypoint) => waypoint.editorId === item.toId)?.code ?? "?";
                    return <option key={item.editorId} value={`lane|${item.editorId}`}>{from} → {to}</option>;
                  })}
                </optgroup>
                <optgroup label="Locations">
                  {document.locations.map((item) => <option key={item.editorId} value={`location|${item.editorId}`}>{item.code}</option>)}
                </optgroup>
              </select>
            </label>
            {!selection || !selectedEntity ? (
              <p className="map-detail__empty">在画布或楼层标签选择对象。拖拽只在 pointer-up 时生成一次四位小数编辑。</p>
            ) : selection.kind === "floor" ? (
              <>
                <CommitField label="Floor code" value={(selectedEntity as StructuredFloor).code} onCommit={(code) => onCommand({ kind: "floor.update", editorId: selection.editorId, patch: { code } })} />
                <CommitField label="Name" value={(selectedEntity as StructuredFloor).name} onCommit={(name) => onCommand({ kind: "floor.update", editorId: selection.editorId, patch: { name } })} />
                <CommitField label="Elevation (m)" type="number" step="0.0001" value={(selectedEntity as StructuredFloor).elevation.value} onCommit={(value) => {
                  const elevation = parseFinite(value); if (elevation !== null) onCommand({ kind: "floor.update", editorId: selection.editorId, patch: { elevation } });
                }} />
                <EntityActions onDelete={() => onCommand({ kind: "floor.delete", editorId: selection.editorId })} />
              </>
            ) : selection.kind === "waypoint" ? (
              <WaypointInspector waypoint={selectedEntity as StructuredWaypoint} session={session} command={onCommand} />
            ) : selection.kind === "lane" ? (
              <LaneInspector lane={selectedEntity as StructuredLane} session={session} command={onCommand} />
            ) : (
              <LocationInspector location={selectedEntity as StructuredLocation} session={session} command={onCommand} />
            )}
            <details className="structured-create-lane">
              <summary>精确新增 / 跨楼层 Lane</summary>
              <div>
                <label className="structured-field"><span>From</span>
                  <select value={laneFromId} onChange={(event) => setLaneFromId(event.target.value)}>
                    {document.waypoints.map((item) => <option key={item.editorId} value={item.editorId}>{item.code}</option>)}
                  </select>
                </label>
                <label className="structured-field"><span>To</span>
                  <select value={laneToId} onChange={(event) => setLaneToId(event.target.value)}>
                    {document.waypoints.map((item) => <option key={item.editorId} value={item.editorId}>{item.code}</option>)}
                  </select>
                </label>
                <button
                  className="topbar__state"
                  disabled={!laneFromId || !laneToId || laneFromId === laneToId}
                  onClick={() => onCommand({ kind: "lane.add", fromId: laneFromId, toId: laneToId })}
                ><Plus size={14} />新增 Lane</button>
              </div>
            </details>
          </div>
        </aside>
      </div>
    </div>
    </CommitContext.Provider>
  );
}
