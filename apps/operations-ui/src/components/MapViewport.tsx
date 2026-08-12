import { Map as MapIcon } from "lucide-react";
import type { VehicleSummary } from "../api/types";
import { StatusPill } from "./StatusPill";

interface MapViewportProps {
  vehicles: VehicleSummary[];
  connected: boolean;
  onOpenMapStudio: () => void;
}

export function MapViewport({
  vehicles,
  connected,
  onOpenMapStudio
}: MapViewportProps) {
  return (
    <section className="map-shell" aria-label="运行时地图入口">
      <div className="map-toolbar">
        <strong>运行时地图</strong>
        <span className="map-toolbar__hint">地图事实由 Map API 提供</span>
      </div>
      <div className="operations-map-cta">
        <div className="operations-map-cta__icon"><MapIcon size={26} /></div>
        <h2>在 Map Studio 查看在线拓扑</h2>
        <p>
          旧的示意点线图已移除。Map Studio 只展示当前激活 bundle 的 compiler 0.2
          artifact，并校验 manifest 与 activation generation。
        </p>
        <button className="operations-map-cta__button" onClick={onOpenMapStudio}>
          打开 Map Studio
        </button>
        <div className="operations-map-positions" aria-label="车辆坐标摘要">
          <strong>车辆坐标摘要</strong>
          {vehicles.length === 0 && <span>暂无车辆数据</span>}
          {vehicles.slice(0, 4).map((vehicle) => (
            <span key={vehicle.vehicleId}>
              {vehicle.code} · {vehicle.floorCode || "未知楼层"} · ({vehicle.x}, {vehicle.y})
            </span>
          ))}
        </div>
      </div>
      <div className="map-footer">
        <StatusPill
          label={connected ? "KERNEL API: LIVE" : "KERNEL API: OFFLINE"}
          tone={connected ? "good" : "bad"}
        />
        <StatusPill label="车辆更新: HTTP POLLING" />
      </div>
    </section>
  );
}
