import { Activity, Map, Route, Settings } from "lucide-react";
import { useEffect, useState } from "react";
import { useMapMaintenance } from "./map/useMapMaintenance";
import { MapStudio } from "./pages/MapStudio";
import { OperationsDesk } from "./pages/OperationsDesk";

type Page = "operations" | "map-studio";

export function App() {
  const [page, setPage] = useState<Page>("operations");
  const [mapStudioDirty, setMapStudioDirty] = useState(false);
  // Keep the exact in-memory Idempotency-Key/body attempt alive even when the
  // operator navigates away from Map Studio inside this single-page app.
  const mapMaintenance = useMapMaintenance();
  const mapMaintenanceProtected =
    mapMaintenance.commandPhase === "submitting" ||
    mapMaintenance.pendingAttempt !== null;

  useEffect(() => {
    if (!mapMaintenanceProtected) return;
    const protectPendingAttempt = (event: BeforeUnloadEvent) => {
      event.preventDefault();
      event.returnValue = "";
    };
    window.addEventListener("beforeunload", protectPendingAttempt);
    return () => window.removeEventListener("beforeunload", protectPendingAttempt);
  }, [mapMaintenanceProtected]);

  const navigate = (nextPage: Page) => {
    if (nextPage === page) return;
    if (
      page === "map-studio" &&
      mapMaintenanceProtected &&
      !window.confirm(
        "维护命令仍在提交或结果未知。原 Idempotency-Key/payload 会继续保留在本页内存中；确认暂时离开 Map Studio 吗？"
      )
    ) {
      return;
    }
    if (
      page === "map-studio" &&
      mapStudioDirty &&
      !window.confirm("本地地图草稿尚未保存，确认离开并丢弃改动吗？")
    ) {
      return;
    }
    if (page === "map-studio") setMapStudioDirty(false);
    setPage(nextPage);
  };

  return (
    <div className="app-shell">
      <aside className="sidebar">
        <div className="brand">AMR FMS</div>
        <nav className="nav" aria-label="主导航">
          <button
            className={`nav__item ${page === "operations" ? "nav__item--active" : ""}`}
            title="运维台"
            aria-current={page === "operations" ? "page" : undefined}
            onClick={() => navigate("operations")}
          >
            <Activity size={18} />
            <span>运维台</span>
          </button>
          <button
            className={`nav__item ${page === "map-studio" ? "nav__item--active" : ""}`}
            title="Map Studio"
            aria-current={page === "map-studio" ? "page" : undefined}
            onClick={() => navigate("map-studio")}
          >
            <Map size={18} />
            <span>Map Studio</span>
          </button>
          <button className="nav__item" title="任务（规划中）" disabled>
            <Route size={18} />
            <span>任务</span>
          </button>
          <button className="nav__item" title="系统（规划中）" disabled>
            <Settings size={18} />
            <span>系统</span>
          </button>
        </nav>
      </aside>

      <main className="workspace">
        {page === "operations" ? (
          <OperationsDesk onOpenMapStudio={() => navigate("map-studio")} />
        ) : (
          <MapStudio
            maintenance={mapMaintenance}
            onDraftDirtyChange={setMapStudioDirty}
          />
        )}
      </main>
    </div>
  );
}
