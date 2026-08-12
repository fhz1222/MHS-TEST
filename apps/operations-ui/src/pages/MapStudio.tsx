import { AlertTriangle, RefreshCw } from "lucide-react";
import { useMemo, useState } from "react";
import { MapDraftWorkbench } from "../components/MapDraftWorkbench";
import { MapMaintenanceControl } from "../components/MapMaintenanceControl";
import { MapTopologyBrowser } from "../components/MapTopologyBrowser";
import { StatusPill } from "../components/StatusPill";
import { useUiMap } from "../map/useUiMap";
import { adaptUiMapTopology } from "../map/mapTopology";
import type { MapMaintenanceController } from "../map/useMapMaintenance";

type MapStudioMode = "active" | "draft" | "maintenance";

function shortSha(value: string) {
  return `${value.slice(0, 10)}…${value.slice(-6)}`;
}

export function MapStudio({
  maintenance,
  onDraftDirtyChange
}: {
  maintenance: MapMaintenanceController;
  onDraftDirtyChange?: (dirty: boolean) => void;
}) {
  const [mode, setMode] = useState<MapStudioMode>("active");
  const { loadedMap, loading, empty, error, refresh } = useUiMap();
  const map = loadedMap?.map ?? null;
  const topology = useMemo(
    () => (map ? adaptUiMapTopology(map) : null),
    [map]
  );

  return (
    <>
      <header className="topbar">
        <div>
          <h1>Map Studio</h1>
          <p>
            {mode === "active"
              ? "ACTIVE Runtime 地图读模型"
              : mode === "draft"
                ? "Source-first 本地草稿校验工作台"
                : "维护准入、激活准备度与审批引用执行"}
          </p>
        </div>
        {mode === "active" && (
          <button
            className="topbar__state map-refresh"
            onClick={() => void refresh()}
            disabled={loading}
          >
            <RefreshCw size={14} className={loading ? "spin" : ""} />
            {loading ? "加载中" : "重新加载"}
          </button>
        )}
      </header>

      <section className="map-mode-switch" aria-label="Map Studio 模式">
        <div className="segmented-control">
          <button
            className={`segmented-control__item map-mode-switch__item ${
              mode === "active" ? "segmented-control__item--active" : ""
            }`}
            aria-pressed={mode === "active"}
            onClick={() => setMode("active")}
          >
            ACTIVE Runtime
          </button>
          <button
            className={`segmented-control__item map-mode-switch__item ${
              mode === "draft" ? "segmented-control__item--active" : ""
            }`}
            aria-pressed={mode === "draft"}
            onClick={() => setMode("draft")}
          >
            Draft
          </button>
          <button
            className={`segmented-control__item map-mode-switch__item ${
              mode === "maintenance" ? "segmented-control__item--active" : ""
            }`}
            aria-pressed={mode === "maintenance"}
            onClick={() => setMode("maintenance")}
          >
            维护
          </button>
        </div>
        <span>
          {mode === "active"
            ? "严格消费当前 runtime bundle"
            : mode === "draft"
              ? "独立于 ACTIVE，可粘贴或导入 mhs.map/v1"
              : "独立 control service；维护窗口内执行 desired ACTIVE 切换"}
        </span>
      </section>

      <div className="map-mode-content" hidden={mode !== "draft"}>
        <MapDraftWorkbench onDirtyChange={onDraftDirtyChange} />
      </div>

      <div className="map-mode-content" hidden={mode !== "maintenance"}>
        <MapMaintenanceControl maintenance={maintenance} />
      </div>

      <div className="map-mode-content" hidden={mode !== "active"}>
          {error && (
            <section className="map-load-state map-load-state--error" role="alert">
              <AlertTriangle size={22} />
              <div>
                <strong>地图加载失败</strong>
                <p>{error}</p>
              </div>
              <button className="topbar__state" onClick={() => void refresh()}>重试</button>
            </section>
          )}

          {!error && loading && !loadedMap && (
            <section className="map-load-state" aria-live="polite">
              <RefreshCw size={22} className="spin" />
              <div><strong>正在加载当前地图</strong><p>校验 schema、compiler 与 runtime identity…</p></div>
            </section>
          )}

          {!loading && empty && (
            <section className="map-load-state map-load-state--empty" aria-live="polite">
              <div className="map-load-state__empty-icon">∅</div>
              <div>
                <strong>当前 Site 尚未激活地图</strong>
                <p>仍可切换到 Draft，独立校验和预览原始 mhs.map/v1。</p>
              </div>
              <button className="topbar__state" onClick={() => setMode("draft")}>打开 Draft</button>
            </section>
          )}

          {loadedMap && map && topology && (
            <>
              <section className="map-identity" aria-label="地图身份">
                <div>
                  <span>Site</span>
                  <strong>{map.site.code}</strong>
                  <small>{map.site.name}</small>
                </div>
                <div>
                  <span>Map version</span>
                  <strong>{map.mapVersion}</strong>
                  <small>{map.compilerVersion}</small>
                </div>
                <div>
                  <span>Runtime fence</span>
                  <strong>generation {loadedMap.runtime.activationGeneration}</strong>
                  <small>{shortSha(loadedMap.runtime.manifestSha256)}</small>
                </div>
                <div className="map-identity__source">
                  <span>数据来源</span>
                  <StatusPill label="ACTIVE RUNTIME" tone="good" />
                  <small title={loadedMap.sourceUrl}>{loadedMap.sourceUrl}</small>
                </div>
              </section>
              <MapTopologyBrowser topology={topology} />
            </>
          )}
      </div>
    </>
  );
}
