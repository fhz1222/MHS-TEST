import { useEffect, useMemo, useState } from "react";
import { buildMapScene } from "../map/buildMapScene";
import type {
  MapTopologyModel,
  TopologySelection
} from "../map/mapTopology";
import { MapSelectionPanel } from "./MapSelectionPanel";
import { MapStudioCanvas } from "./MapStudioCanvas";

export function MapTopologyBrowser({
  topology
}: {
  topology: MapTopologyModel;
}) {
  const [floorCode, setFloorCode] = useState<string | null>(
    topology.floors[0]?.code ?? null
  );
  const [selection, setSelection] = useState<TopologySelection | null>(null);

  useEffect(() => {
    setFloorCode((current) =>
      current && topology.floors.some((floor) => floor.code === current)
        ? current
        : topology.floors[0]?.code ?? null
    );
    setSelection(null);
  }, [topology]);

  const floorStats = useMemo(() => {
    if (!floorCode) return null;
    const scene = buildMapScene(topology, floorCode);
    return {
      waypoints: scene.waypoints.length,
      lanes: scene.lanes.length,
      portals: scene.portals.length,
      locations: scene.locations.length
    };
  }, [floorCode, topology]);

  if (!floorCode) {
    return <div className="map-studio-empty">地图没有可预览楼层</div>;
  }

  return (
    <>
      <section className="map-studio-toolbar" aria-label="地图工具栏">
        <div className="segmented-control" aria-label="楼层选择">
          {topology.floors.map((floor) => (
            <button
              className={`segmented-control__item ${
                floor.code === floorCode ? "segmented-control__item--active" : ""
              }`}
              key={floor.code}
              onClick={() => {
                setFloorCode(floor.code);
                setSelection(null);
              }}
              aria-pressed={floor.code === floorCode}
              title={`${floor.name} · elevation ${floor.elevation}m`}
            >
              {floor.code}
            </button>
          ))}
        </div>
        {floorStats && (
          <div className="map-studio-toolbar__stats">
            <span>
              {topology.coordinateFrame === "FLOOR_SOURCE"
                ? "楼层源坐标"
                : "Compiler 投影坐标"}
            </span>
            <span>{floorStats.waypoints} waypoints</span>
            <span>{floorStats.lanes} lanes</span>
            <span>{floorStats.portals} portals</span>
            <span>{floorStats.locations} locations</span>
          </div>
        )}
      </section>

      <div className="map-studio-grid">
        <section className="panel map-studio-stage" aria-label="地图画布">
          <MapStudioCanvas
            topology={topology}
            floorCode={floorCode}
            selection={selection}
            onSelect={setSelection}
          />
        </section>
        <MapSelectionPanel
          topology={topology}
          selection={selection}
          onClear={() => setSelection(null)}
        />
      </div>
    </>
  );
}
