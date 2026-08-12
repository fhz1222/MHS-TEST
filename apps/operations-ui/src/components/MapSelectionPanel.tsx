import { X } from "lucide-react";
import type {
  MapTopologyModel,
  TopologySelection
} from "../map/mapTopology";

function DetailRow({ label, value }: { label: string; value: React.ReactNode }) {
  return (
    <div className="map-detail__row">
      <dt>{label}</dt>
      <dd>{value}</dd>
    </div>
  );
}

function Properties({ value }: { value: Record<string, unknown> }) {
  if (Object.keys(value).length === 0) return <span className="muted">无</span>;
  return <pre className="map-detail__properties">{JSON.stringify(value, null, 2)}</pre>;
}

interface MapSelectionPanelProps {
  topology: MapTopologyModel;
  selection: TopologySelection | null;
  onClear: () => void;
}

export function MapSelectionPanel({
  topology,
  selection,
  onClear
}: MapSelectionPanelProps) {
  if (!selection) {
    return (
      <aside className="panel map-detail">
        <header className="panel__header"><h2>对象详情</h2></header>
        <div className="map-detail__empty">
          选择画布中的 waypoint、lane 或 location 查看
          {topology.sourceKind === "SOURCE_DRAFT"
            ? " Source 字段。"
            : " compiler identity。"}
        </div>
      </aside>
    );
  }

  const title =
    selection.kind === "lane" ? selection.laneId : selection.code;
  let body: React.ReactNode;

  if (selection.kind === "waypoint") {
    const waypoint = topology.waypoints.find(
      (item) => item.code === selection.code
    );
    body = waypoint ? (
      <dl className="map-detail__list">
        <DetailRow label="类型" value={waypoint.type} />
        <DetailRow label="楼层" value={waypoint.floorCode} />
        {waypoint.projectedPosition ? (
          <>
            <DetailRow
              label="Compiler 投影坐标"
              value={`${waypoint.projectedPosition.x}, ${waypoint.projectedPosition.y}`}
            />
            <DetailRow
              label="源坐标"
              value={`${waypoint.sourcePosition.x}, ${waypoint.sourcePosition.y}, yaw ${waypoint.yaw}`}
            />
          </>
        ) : (
          <DetailRow
            label="当前楼层源坐标"
            value={`${waypoint.sourcePosition.x}, ${waypoint.sourcePosition.y}, yaw ${waypoint.yaw}`}
          />
        )}
        <DetailRow label="VDA node" value={waypoint.vdaNodeId} />
        <DetailRow label="RMF waypoint" value={waypoint.rmfWaypointName} />
        <DetailRow label="属性" value={<Properties value={waypoint.properties} />} />
      </dl>
    ) : <div className="map-detail__empty">对象已不在当前地图中。</div>;
  } else if (selection.kind === "lane") {
    const lane = topology.lanes.find(
      (item) => item.vdaEdgeId === selection.laneId
    );
    body = lane ? (
      <dl className="map-detail__list">
        <DetailRow label="类型" value={lane.type} />
        <DetailRow label="端点" value={`${lane.from} → ${lane.to}`} />
        <DetailRow label="方向" value={lane.direction} />
        <DetailRow label="长度" value={`${lane.length} m`} />
        <DetailRow label="限速" value={lane.speedLimit === undefined ? "未设置" : `${lane.speedLimit} m/s`} />
        <DetailRow label="VDA edge" value={lane.vdaEdgeId} />
        {lane.reverseVdaEdgeId && <DetailRow label="反向 VDA edge" value={lane.reverseVdaEdgeId} />}
        {lane.rmfLaneName && <DetailRow label="RMF lane" value={lane.rmfLaneName} />}
        {lane.reverseRmfLaneName && <DetailRow label="反向 RMF lane" value={lane.reverseRmfLaneName} />}
        <DetailRow label="属性" value={<Properties value={lane.properties} />} />
      </dl>
    ) : <div className="map-detail__empty">对象已不在当前地图中。</div>;
  } else {
    const location = topology.locations.find(
      (item) => item.code === selection.code
    );
    body = location ? (
      <dl className="map-detail__list">
        <DetailRow label="名称" value={location.name} />
        <DetailRow label="类型" value={location.type} />
        <DetailRow label="Waypoint" value={location.waypointCode} />
        <DetailRow label="状态" value={location.enabled ? "ENABLED" : "DISABLED"} />
        <DetailRow label="属性" value={<Properties value={location.properties} />} />
      </dl>
    ) : <div className="map-detail__empty">对象已不在当前地图中。</div>;
  }

  return (
    <aside className="panel map-detail">
      <header className="panel__header map-detail__header">
        <div>
          <div className="map-detail__kind">
            {topology.sourceKind === "SOURCE_DRAFT" ? "SOURCE" : "ACTIVE"}
            {` ${selection.kind.toUpperCase()}`}
          </div>
          <h2>{title}</h2>
        </div>
        <button className="icon-button" aria-label="关闭详情" onClick={onClear}>
          <X size={16} />
        </button>
      </header>
      {body}
    </aside>
  );
}
