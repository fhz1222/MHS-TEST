import { useMemo } from "react";
import { buildMapScene, createMapViewport } from "../map/buildMapScene";
import type {
  MapTopologyModel,
  TopologySelection
} from "../map/mapTopology";

const VIEW_WIDTH = 920;
const VIEW_HEIGHT = 560;
const VIEW_PADDING = 76;

interface MapStudioCanvasProps {
  topology: MapTopologyModel;
  floorCode: string;
  selection: TopologySelection | null;
  onSelect: (selection: TopologySelection | null) => void;
}

function activateWithKeyboard(
  event: React.KeyboardEvent<SVGGElement>,
  action: () => void
) {
  if (event.key === "Enter" || event.key === " ") {
    event.preventDefault();
    action();
  }
}

function waypointTone(type: string): string {
  return `studio-waypoint--${type.toLowerCase()}`;
}

export function MapStudioCanvas({
  topology,
  floorCode,
  selection,
  onSelect
}: MapStudioCanvasProps) {
  const scene = useMemo(
    () => buildMapScene(topology, floorCode),
    [floorCode, topology]
  );
  const pointFor = useMemo(
    () =>
      createMapViewport(
        scene.waypoints,
        VIEW_WIDTH,
        VIEW_HEIGHT,
        VIEW_PADDING
      ).pointFor,
    [scene.waypoints]
  );

  if (scene.waypoints.length === 0) {
    return <div className="map-studio-empty">该楼层没有 waypoint</div>;
  }

  return (
    <div className="studio-canvas-wrap">
      <svg
        className="studio-canvas"
        viewBox={`0 0 ${VIEW_WIDTH} ${VIEW_HEIGHT}`}
        role="group"
        aria-label={`${floorCode} ${
          topology.coordinateFrame === "FLOOR_SOURCE"
            ? "楼层源坐标"
            : "Compiler 投影坐标"
        }拓扑地图，${scene.waypoints.length} 个 waypoint`}
        onClick={() => onSelect(null)}
      >
        <defs>
          <pattern id="studio-grid" width="28" height="28" patternUnits="userSpaceOnUse">
            <path d="M 28 0 L 0 0 0 28" className="studio-grid-line" />
          </pattern>
          <marker
            id="studio-arrow"
            viewBox="0 0 10 10"
            refX="8"
            refY="5"
            markerWidth="7"
            markerHeight="7"
            orient="auto-start-reverse"
          >
            <path d="M 0 0 L 10 5 L 0 10 z" className="studio-arrow" />
          </marker>
        </defs>
        <rect width={VIEW_WIDTH} height={VIEW_HEIGHT} fill="url(#studio-grid)" />

        {scene.lanes.map((lane) => {
          const from = scene.waypointByCode.get(lane.from);
          const to = scene.waypointByCode.get(lane.to);
          if (!from || !to) return null;
          const selected =
            selection?.kind === "lane" &&
            selection.laneId === lane.vdaEdgeId;
          const start = pointFor(from);
          const end = pointFor(to);
          return (
            <g
              className={`studio-lane ${selected ? "studio-lane--selected" : ""}`}
              key={lane.vdaEdgeId}
              role="button"
              tabIndex={0}
              aria-pressed={selected}
              aria-label={`Lane ${lane.from} 到 ${lane.to}`}
              onClick={(event) => {
                event.stopPropagation();
                onSelect({ kind: "lane", laneId: lane.vdaEdgeId });
              }}
              onKeyDown={(event) =>
                activateWithKeyboard(event, () =>
                  onSelect({ kind: "lane", laneId: lane.vdaEdgeId })
                )
              }
            >
              <line
                className="studio-lane__visible"
                x1={start.x}
                y1={start.y}
                x2={end.x}
                y2={end.y}
                markerStart={lane.direction === "TWO_WAY" ? "url(#studio-arrow)" : undefined}
                markerEnd="url(#studio-arrow)"
              />
              <line
                className="studio-lane__hit"
                x1={start.x}
                y1={start.y}
                x2={end.x}
                y2={end.y}
              />
            </g>
          );
        })}

        {scene.portals.map((portal) => {
          const { lane, localWaypoint, remoteFloorCode } = portal;
          const point = pointFor(localWaypoint);
          const selected =
            selection?.kind === "lane" &&
            selection.laneId === lane.vdaEdgeId;
          return (
            <g
              className={`studio-portal ${selected ? "studio-portal--selected" : ""}`}
              key={lane.vdaEdgeId}
              role="button"
              tabIndex={0}
              aria-pressed={selected}
              aria-label={`跨楼层 Lane ${lane.from} 到 ${lane.to}`}
              onClick={(event) => {
                event.stopPropagation();
                onSelect({ kind: "lane", laneId: lane.vdaEdgeId });
              }}
              onKeyDown={(event) =>
                activateWithKeyboard(event, () =>
                  onSelect({ kind: "lane", laneId: lane.vdaEdgeId })
                )
              }
            >
              <circle cx={point.x} cy={point.y} r="27" />
              <text x={point.x} y={point.y + 5}>↕ {remoteFloorCode}</text>
            </g>
          );
        })}

        {scene.waypoints.map((waypoint) => {
          const point = pointFor(waypoint);
          const selected =
            selection?.kind === "waypoint" && selection.code === waypoint.code;
          return (
            <g
              className={`studio-waypoint ${waypointTone(waypoint.type)} ${
                selected ? "studio-waypoint--selected" : ""
              }`}
              key={waypoint.code}
              role="button"
              tabIndex={0}
              aria-pressed={selected}
              aria-label={`Waypoint ${waypoint.code}, ${waypoint.type}`}
              onClick={(event) => {
                event.stopPropagation();
                onSelect({ kind: "waypoint", code: waypoint.code });
              }}
              onKeyDown={(event) =>
                activateWithKeyboard(event, () =>
                  onSelect({ kind: "waypoint", code: waypoint.code })
                )
              }
            >
              <circle cx={point.x} cy={point.y} r="10" />
              <text className="studio-waypoint__label" x={point.x} y={point.y + 29}>
                {waypoint.code}
              </text>
            </g>
          );
        })}

        {scene.locations.map((location, index) => {
          const waypoint = scene.waypointByCode.get(location.waypointCode);
          if (!waypoint) return null;
          const point = pointFor(waypoint);
          const labelWidth = Math.max(76, location.code.length * 7 + 22);
          const labelX = point.x - labelWidth / 2;
          const labelY = point.y - 50 - (index % 2) * 25;
          const selected =
            selection?.kind === "location" && selection.code === location.code;
          return (
            <g
              className={`studio-location ${
                location.enabled ? "" : "studio-location--disabled"
              } ${selected ? "studio-location--selected" : ""}`}
              key={location.code}
              role="button"
              tabIndex={0}
              aria-pressed={selected}
              aria-label={`Location ${location.code}, ${location.type}`}
              onClick={(event) => {
                event.stopPropagation();
                onSelect({ kind: "location", code: location.code });
              }}
              onKeyDown={(event) =>
                activateWithKeyboard(event, () =>
                  onSelect({ kind: "location", code: location.code })
                )
              }
            >
              <line x1={point.x} y1={point.y - 11} x2={point.x} y2={labelY + 22} />
              <rect x={labelX} y={labelY} width={labelWidth} height="24" rx="5" />
              <text x={point.x} y={labelY + 16}>{location.code}</text>
            </g>
          );
        })}
      </svg>
      <div className="studio-legend" aria-label="地图图例">
        <span><i className="legend-dot legend-dot--normal" />Waypoint</span>
        <span><i className="legend-dot legend-dot--location" />业务点</span>
        <span><i className="legend-line" />Lane</span>
        <span><i className="legend-portal">↕</i>跨楼层</span>
      </div>
    </div>
  );
}
