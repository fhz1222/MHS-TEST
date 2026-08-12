import {
  useEffect,
  useId,
  useMemo,
  useRef,
  useState,
  type KeyboardEvent,
  type PointerEvent as ReactPointerEvent
} from "react";
import {
  buildStructuredCanvasFloorScene,
  clientPointToStructuredCanvas,
  createStructuredCanvasViewport,
  DEFAULT_STRUCTURED_CANVAS_OBJECT_BUDGET,
  evaluateStructuredCanvasObjectBudget,
  roundStructuredCanvasCoordinate
} from "../map/structuredCanvasMath";

const VIEW_WIDTH = 920;
const VIEW_HEIGHT = 560;
const VIEW_PADDING = 76;
const DRAG_THRESHOLD_PX = 2;

export type MapStructuredCanvasMode =
  | "select"
  | "add-waypoint"
  | "connect-lane";

export type MapStructuredCanvasSourceState = "validated" | "unvalidated";

export interface MapStructuredCanvasWaypoint {
  editorId: string;
  code: string;
  floorId: string;
  x: number;
  y: number;
  type: string;
}

export interface MapStructuredCanvasLane {
  editorId: string;
  fromId: string;
  toId: string;
  direction?: "ONE_WAY" | "TWO_WAY";
  type?: string;
}

export interface MapStructuredCanvasLocation {
  editorId: string;
  code: string;
  waypointId: string;
  enabled?: boolean;
  type: string;
}

export type MapStructuredCanvasSelection =
  | { kind: "waypoint"; editorId: string }
  | { kind: "lane"; editorId: string }
  | { kind: "location"; editorId: string };

export interface MapStructuredWaypointPosition {
  editorId: string;
  floorId: string;
  x: number;
  y: number;
}

export interface MapStructuredLaneConnection {
  fromId: string;
  toId: string;
}

export interface MapStructuredCanvasProps {
  floorId: string;
  floorLabel?: string;
  waypoints: readonly MapStructuredCanvasWaypoint[];
  lanes: readonly MapStructuredCanvasLane[];
  locations: readonly MapStructuredCanvasLocation[];
  mode: MapStructuredCanvasMode;
  selection: MapStructuredCanvasSelection | null;
  onSelectionChange: (selection: MapStructuredCanvasSelection | null) => void;
  onMoveWaypoint: (position: MapStructuredWaypointPosition) => void;
  onAddWaypoint: (position: Omit<MapStructuredWaypointPosition, "editorId">) => void;
  onConnectWaypoints: (connection: MapStructuredLaneConnection) => void;
  objectBudget?: number;
  sourceState?: MapStructuredCanvasSourceState;
}

interface TransientDrag {
  pointerId: number;
  editorId: string;
  startCanvasX: number;
  startCanvasY: number;
  offsetX: number;
  offsetY: number;
  x: number;
  y: number;
  moved: boolean;
}

function activateWithKeyboard(
  event: KeyboardEvent<SVGGElement>,
  action: () => void
): void {
  if (event.key === "Enter" || event.key === " ") {
    event.preventDefault();
    action();
  }
}

function waypointFill(type: string): string {
  switch (type) {
    case "LOCATION":
      return "#2563eb";
    case "PARKING":
      return "#16a34a";
    case "CHARGER":
      return "#ca8a04";
    case "LIFT":
      return "#7c3aed";
    case "DOOR":
      return "#0891b2";
    case "WAITING":
      return "#db2777";
    default:
      return "#334155";
  }
}

function pointerCanvasPoint(event: ReactPointerEvent<SVGElement>) {
  const svg = event.currentTarget.ownerSVGElement;
  if (!svg) throw new Error("structured canvas pointer target has no SVG root");
  const rect = svg.getBoundingClientRect();
  return clientPointToStructuredCanvas(
    { x: event.clientX, y: event.clientY },
    rect,
    VIEW_WIDTH,
    VIEW_HEIGHT
  );
}

export function MapStructuredCanvas({
  floorId,
  floorLabel,
  waypoints,
  lanes,
  locations,
  mode,
  selection,
  onSelectionChange,
  onMoveWaypoint,
  onAddWaypoint,
  onConnectWaypoints,
  objectBudget = DEFAULT_STRUCTURED_CANVAS_OBJECT_BUDGET,
  sourceState = "unvalidated"
}: MapStructuredCanvasProps) {
  const markerPrefix = useId().replace(/:/g, "");
  const gridId = `${markerPrefix}-structured-grid`;
  const arrowId = `${markerPrefix}-structured-arrow`;
  const scene = useMemo(
    () =>
      buildStructuredCanvasFloorScene(
        floorId,
        waypoints,
        lanes,
        locations
      ),
    [floorId, lanes, locations, waypoints]
  );
  const budget = useMemo(
    () =>
      evaluateStructuredCanvasObjectBudget(
        {
          waypoints: scene.waypoints.length,
          lanes: scene.lanes.length + scene.portals.length,
          locations: scene.locations.length
        },
        objectBudget
      ),
    [
      objectBudget,
      scene.lanes.length,
      scene.locations.length,
      scene.portals.length,
      scene.waypoints.length
    ]
  );
  const viewport = useMemo(
    () =>
      createStructuredCanvasViewport(
        scene.waypoints,
        VIEW_WIDTH,
        VIEW_HEIGHT,
        VIEW_PADDING
      ),
    [scene.waypoints]
  );
  const [connectionStartId, setConnectionStartId] = useState<string | null>(null);
  const [transientDrag, setTransientDrag] = useState<TransientDrag | null>(null);
  const transientDragRef = useRef<TransientDrag | null>(null);

  const updateTransientDrag = (next: TransientDrag | null) => {
    transientDragRef.current = next;
    setTransientDrag(next);
  };

  useEffect(() => {
    setConnectionStartId(null);
    updateTransientDrag(null);
  }, [floorId, mode]);

  useEffect(() => {
    if (
      connectionStartId &&
      !scene.waypointById.has(connectionStartId)
    ) {
      setConnectionStartId(null);
    }
    const drag = transientDragRef.current;
    if (drag && !scene.waypointById.has(drag.editorId)) {
      updateTransientDrag(null);
    }
  }, [connectionStartId, scene.waypointById]);

  const sourcePointFromPointer = (event: ReactPointerEvent<SVGElement>) =>
    viewport.sourcePointFor(pointerCanvasPoint(event));

  const displayedSourcePoint = (waypoint: MapStructuredCanvasWaypoint) =>
    transientDrag?.editorId === waypoint.editorId
      ? { x: transientDrag.x, y: transientDrag.y }
      : waypoint;

  const displayedCanvasPoint = (waypoint: MapStructuredCanvasWaypoint) =>
    viewport.pointFor(displayedSourcePoint(waypoint));

  const handleWaypointActivation = (waypointId: string) => {
    onSelectionChange({ kind: "waypoint", editorId: waypointId });
    if (mode !== "connect-lane") return;
    if (!connectionStartId) {
      setConnectionStartId(waypointId);
      return;
    }
    if (connectionStartId === waypointId) {
      setConnectionStartId(null);
      return;
    }
    onConnectWaypoints({ fromId: connectionStartId, toId: waypointId });
    setConnectionStartId(null);
  };

  const handleWaypointPointerDown = (
    event: ReactPointerEvent<SVGGElement>,
    waypoint: MapStructuredCanvasWaypoint
  ) => {
    event.stopPropagation();
    if (event.button !== 0) return;
    onSelectionChange({ kind: "waypoint", editorId: waypoint.editorId });
    if (mode !== "select") return;
    const canvasPoint = pointerCanvasPoint(event);
    const sourcePoint = viewport.sourcePointFor(canvasPoint);
    const next: TransientDrag = {
      pointerId: event.pointerId,
      editorId: waypoint.editorId,
      startCanvasX: canvasPoint.x,
      startCanvasY: canvasPoint.y,
      offsetX: waypoint.x - sourcePoint.x,
      offsetY: waypoint.y - sourcePoint.y,
      x: waypoint.x,
      y: waypoint.y,
      moved: false
    };
    updateTransientDrag(next);
    event.currentTarget.setPointerCapture(event.pointerId);
  };

  const handleWaypointPointerMove = (
    event: ReactPointerEvent<SVGGElement>
  ) => {
    const drag = transientDragRef.current;
    if (!drag || drag.pointerId !== event.pointerId) return;
    event.stopPropagation();
    const canvasPoint = pointerCanvasPoint(event);
    const sourcePoint = viewport.sourcePointFor(canvasPoint);
    updateTransientDrag({
      ...drag,
      x: sourcePoint.x + drag.offsetX,
      y: sourcePoint.y + drag.offsetY,
      moved:
        drag.moved ||
        Math.hypot(
          canvasPoint.x - drag.startCanvasX,
          canvasPoint.y - drag.startCanvasY
        ) >= DRAG_THRESHOLD_PX
    });
  };

  const handleWaypointPointerUp = (
    event: ReactPointerEvent<SVGGElement>
  ) => {
    const drag = transientDragRef.current;
    if (!drag || drag.pointerId !== event.pointerId) return;
    event.stopPropagation();
    const canvasPoint = pointerCanvasPoint(event);
    const sourcePoint = viewport.sourcePointFor(canvasPoint);
    const moved =
      drag.moved ||
      Math.hypot(
        canvasPoint.x - drag.startCanvasX,
        canvasPoint.y - drag.startCanvasY
      ) >= DRAG_THRESHOLD_PX;
    updateTransientDrag(null);
    if (event.currentTarget.hasPointerCapture(event.pointerId)) {
      event.currentTarget.releasePointerCapture(event.pointerId);
    }
    if (!moved) return;
    onMoveWaypoint({
      editorId: drag.editorId,
      floorId,
      x: roundStructuredCanvasCoordinate(sourcePoint.x + drag.offsetX),
      y: roundStructuredCanvasCoordinate(sourcePoint.y + drag.offsetY)
    });
  };

  const cancelWaypointDrag = (event: ReactPointerEvent<SVGGElement>) => {
    const drag = transientDragRef.current;
    if (!drag || drag.pointerId !== event.pointerId) return;
    updateTransientDrag(null);
    if (event.currentTarget.hasPointerCapture(event.pointerId)) {
      event.currentTarget.releasePointerCapture(event.pointerId);
    }
  };

  const handleBlankPointerUp = (event: ReactPointerEvent<SVGRectElement>) => {
    if (event.button !== 0) return;
    if (mode === "add-waypoint") {
      const sourcePoint = sourcePointFromPointer(event);
      onAddWaypoint({
        floorId,
        x: roundStructuredCanvasCoordinate(sourcePoint.x),
        y: roundStructuredCanvasCoordinate(sourcePoint.y)
      });
      return;
    }
    setConnectionStartId(null);
    onSelectionChange(null);
  };

  const modeLabel =
    mode === "add-waypoint"
      ? "ADD WAYPOINT"
      : mode === "connect-lane"
        ? "CONNECT LANE"
        : "SELECT / DRAG";
  const effectiveSourceState = transientDrag?.moved
    ? "unvalidated"
    : sourceState;
  const sourceLabel =
    effectiveSourceState === "validated"
      ? "SERVER VALIDATED"
      : "LOCAL SOURCE · UNVALIDATED";

  return (
    <section
      className="structured-canvas-shell"
      aria-label={`${floorLabel ?? floorId} Source-only 结构化地图编辑画布，${sourceLabel}`}
      data-source-boundary={
        effectiveSourceState === "validated"
          ? "SERVER_VALIDATED"
          : "LOCAL_UNVALIDATED"
      }
    >
      <header
        className="structured-canvas-status"
        style={{
          display: "flex",
          alignItems: "center",
          justifyContent: "space-between",
          gap: 12,
          border: `1px solid ${
            effectiveSourceState === "validated" ? "#bbf7d0" : "#fde68a"
          }`,
          borderRadius: "8px 8px 0 0",
          padding: "8px 12px",
          background:
            effectiveSourceState === "validated" ? "#f0fdf4" : "#fffbeb",
          color:
            effectiveSourceState === "validated" ? "#166534" : "#92400e",
          fontSize: 12
        }}
      >
        <span><strong>{sourceLabel}</strong></span>
        <span>
          {modeLabel} · {budget.count}/{budget.limit} objects
          {scene.portals.length > 0 ? ` · ${scene.portals.length} cross-floor portals` : ""}
          {connectionStartId ? " · 请选择 Lane 终点" : ""}
        </span>
      </header>

      {budget.exceeded ? (
        <div
          className="structured-canvas-budget-error"
          role="alert"
          style={{
            minHeight: 240,
            display: "grid",
            placeItems: "center",
            border: "1px solid #fecaca",
            borderTop: 0,
            padding: 24,
            background: "#fef2f2",
            color: "#991b1b",
            textAlign: "center"
          }}
        >
          当前楼层有 {budget.count.toLocaleString()} 个可交互对象，超过画布预算
          {" "}{budget.limit.toLocaleString()}。原始 Source 与权威校验仍可继续使用。
        </div>
      ) : (
        <svg
          className="structured-canvas"
          viewBox={`0 0 ${VIEW_WIDTH} ${VIEW_HEIGHT}`}
          preserveAspectRatio="xMidYMid meet"
          role="group"
          aria-label={`${floorLabel ?? floorId} ${sourceLabel}，${scene.waypoints.length} 个 waypoint`}
          style={{
            display: "block",
            width: "100%",
            aspectRatio: `${VIEW_WIDTH} / ${VIEW_HEIGHT}`,
            maxHeight: "calc(100vh - 310px)",
            minHeight: 400,
            border: "1px solid #d7dee7",
            borderTop: 0,
            background: "#f8fafc",
            touchAction: "none"
          }}
        >
          <defs>
            <pattern id={gridId} width="28" height="28" patternUnits="userSpaceOnUse">
              <path d="M 28 0 L 0 0 0 28" fill="none" stroke="#e5eaf0" strokeWidth="1" />
            </pattern>
            <marker
              id={arrowId}
              viewBox="0 0 10 10"
              refX="8"
              refY="5"
              markerWidth="7"
              markerHeight="7"
              orient="auto-start-reverse"
            >
              <path d="M 0 0 L 10 5 L 0 10 z" fill="#64748b" />
            </marker>
          </defs>
          <rect
            width={VIEW_WIDTH}
            height={VIEW_HEIGHT}
            fill={`url(#${gridId})`}
            onPointerUp={handleBlankPointerUp}
            style={{ cursor: mode === "add-waypoint" ? "crosshair" : "default" }}
          />

          {scene.lanes.map((lane) => {
            const from = scene.waypointById.get(lane.fromId);
            const to = scene.waypointById.get(lane.toId);
            if (!from || !to) return null;
            const start = displayedCanvasPoint(from);
            const end = displayedCanvasPoint(to);
            const selected =
              selection?.kind === "lane" && selection.editorId === lane.editorId;
            const selectLane = () =>
              onSelectionChange({ kind: "lane", editorId: lane.editorId });
            return (
              <g
                key={lane.editorId}
                role="button"
                tabIndex={0}
                aria-pressed={selected}
                aria-label={`Lane ${from.code} 到 ${to.code}`}
                onClick={(event) => {
                  event.stopPropagation();
                  selectLane();
                }}
                onKeyDown={(event) => activateWithKeyboard(event, selectLane)}
                style={{ cursor: "pointer", outline: "none" }}
              >
                <line
                  x1={start.x}
                  y1={start.y}
                  x2={end.x}
                  y2={end.y}
                  stroke={selected ? "#2563eb" : "#64748b"}
                  strokeWidth={selected ? 6 : 4}
                  strokeLinecap="round"
                  markerStart={lane.direction === "TWO_WAY" ? `url(#${arrowId})` : undefined}
                  markerEnd={`url(#${arrowId})`}
                />
                <line
                  x1={start.x}
                  y1={start.y}
                  x2={end.x}
                  y2={end.y}
                  stroke="transparent"
                  strokeWidth="18"
                />
              </g>
            );
          })}

          {scene.portals.map(({ lane, localWaypoint, remoteWaypoint }, index) => {
            const local = displayedCanvasPoint(localWaypoint);
            const offsetX = local.x > VIEW_WIDTH - 105 ? -46 : 46;
            const offsetY = index % 2 === 0 ? -35 : 35;
            const portal = { x: local.x + offsetX, y: local.y + offsetY };
            const selected =
              selection?.kind === "lane" && selection.editorId === lane.editorId;
            const selectLane = () =>
              onSelectionChange({ kind: "lane", editorId: lane.editorId });
            return (
              <g
                key={`portal-${lane.editorId}`}
                role="button"
                tabIndex={0}
                aria-pressed={selected}
                aria-label={`跨楼层 Lane ${localWaypoint.code} 到 ${remoteWaypoint.code}`}
                onClick={(event) => {
                  event.stopPropagation();
                  selectLane();
                }}
                onKeyDown={(event) => activateWithKeyboard(event, selectLane)}
                style={{ cursor: "pointer", outline: "none" }}
              >
                <line
                  x1={local.x}
                  y1={local.y}
                  x2={portal.x}
                  y2={portal.y}
                  stroke={selected ? "#7c3aed" : "#8b5cf6"}
                  strokeDasharray="4 3"
                  strokeWidth={selected ? 4 : 2}
                />
                <circle
                  cx={portal.x}
                  cy={portal.y}
                  r="18"
                  fill={selected ? "#ede9fe" : "#ffffff"}
                  stroke="#7c3aed"
                  strokeDasharray="4 3"
                  strokeWidth={selected ? 4 : 2}
                />
                <text
                  x={portal.x}
                  y={portal.y + 4}
                  fill="#6d28d9"
                  fontSize="13"
                  fontWeight="800"
                  textAnchor="middle"
                  pointerEvents="none"
                >↕</text>
                <text
                  x={portal.x}
                  y={portal.y + 32}
                  fill="#6d28d9"
                  fontSize="10"
                  fontWeight="700"
                  textAnchor="middle"
                  stroke="#f8fafc"
                  strokeWidth="3"
                  paintOrder="stroke"
                  pointerEvents="none"
                >{remoteWaypoint.code}</text>
              </g>
            );
          })}

          {scene.waypoints.map((waypoint) => {
            const point = displayedCanvasPoint(waypoint);
            const selected =
              selection?.kind === "waypoint" &&
              selection.editorId === waypoint.editorId;
            const connectionStart = connectionStartId === waypoint.editorId;
            return (
              <g
                key={waypoint.editorId}
                role="button"
                tabIndex={0}
                aria-pressed={selected}
                aria-label={`Waypoint ${waypoint.code}, ${waypoint.type}`}
                transform={`translate(${point.x} ${point.y})`}
                onPointerDown={(event) => handleWaypointPointerDown(event, waypoint)}
                onPointerMove={handleWaypointPointerMove}
                onPointerUp={handleWaypointPointerUp}
                onPointerCancel={cancelWaypointDrag}
                onLostPointerCapture={cancelWaypointDrag}
                onClick={(event) => {
                  event.stopPropagation();
                  if (mode !== "select") handleWaypointActivation(waypoint.editorId);
                }}
                onKeyDown={(event) =>
                  activateWithKeyboard(event, () =>
                    handleWaypointActivation(waypoint.editorId)
                  )
                }
                style={{
                  cursor:
                    mode === "select"
                      ? transientDrag?.editorId === waypoint.editorId
                        ? "grabbing"
                        : "grab"
                      : mode === "connect-lane"
                        ? "crosshair"
                        : "pointer",
                  outline: "none"
                }}
              >
                <circle
                  r="10"
                  fill={waypointFill(waypoint.type)}
                  stroke={
                    connectionStart
                      ? "#f97316"
                      : selected
                        ? "#0f172a"
                        : "#ffffff"
                  }
                  strokeWidth={connectionStart || selected ? 5 : 3}
                />
                <text
                  y="29"
                  fill="#334155"
                  fontSize="11"
                  fontWeight="650"
                  textAnchor="middle"
                  stroke="#f8fafc"
                  strokeWidth="4"
                  paintOrder="stroke"
                  pointerEvents="none"
                >
                  {waypoint.code}
                </text>
              </g>
            );
          })}

          {scene.locations.map((location, index) => {
            const waypoint = scene.waypointById.get(location.waypointId);
            if (!waypoint) return null;
            const point = displayedCanvasPoint(waypoint);
            const width = Math.max(76, location.code.length * 7 + 22);
            const x = point.x - width / 2;
            const y = point.y - 50 - (index % 2) * 25;
            const selected =
              selection?.kind === "location" &&
              selection.editorId === location.editorId;
            const selectLocation = () =>
              onSelectionChange({
                kind: "location",
                editorId: location.editorId
              });
            return (
              <g
                key={location.editorId}
                role="button"
                tabIndex={0}
                aria-pressed={selected}
                aria-label={`Location ${location.code}, ${location.type}`}
                opacity={location.enabled === false ? 0.5 : 1}
                onClick={(event) => {
                  event.stopPropagation();
                  selectLocation();
                }}
                onKeyDown={(event) =>
                  activateWithKeyboard(event, selectLocation)
                }
                style={{ cursor: "pointer", outline: "none" }}
              >
                <line
                  x1={point.x}
                  y1={point.y - 11}
                  x2={point.x}
                  y2={y + 22}
                  stroke="#0284c7"
                  strokeWidth="1.5"
                />
                <rect
                  x={x}
                  y={y}
                  width={width}
                  height="24"
                  rx="5"
                  fill={selected ? "#e0f2fe" : "#ffffff"}
                  stroke="#0284c7"
                  strokeWidth={selected ? 3 : 1.5}
                />
                <text
                  x={point.x}
                  y={y + 16}
                  fill="#075985"
                  fontSize="11"
                  fontWeight="700"
                  textAnchor="middle"
                  pointerEvents="none"
                >
                  {location.code}
                </text>
              </g>
            );
          })}

          {scene.waypoints.length === 0 && (
            <text
              x={VIEW_WIDTH / 2}
              y={VIEW_HEIGHT / 2}
              fill="#64748b"
              fontSize="13"
              textAnchor="middle"
              pointerEvents="none"
            >
              {mode === "add-waypoint"
                ? "点击空白区域添加第一个 waypoint"
                : "该楼层暂无 waypoint"}
            </text>
          )}

          {transientDrag && (
            <text
              x="14"
              y={VIEW_HEIGHT - 15}
              fill="#334155"
              fontFamily="ui-monospace, monospace"
              fontSize="11"
              pointerEvents="none"
            >
              x {transientDrag.x.toFixed(4)} · y {transientDrag.y.toFixed(4)}
            </text>
          )}
        </svg>
      )}
    </section>
  );
}
