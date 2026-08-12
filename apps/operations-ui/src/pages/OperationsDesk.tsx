import { useOperationsData } from "../api/useOperationsData";
import { isActiveOrderStatus } from "../api/orderStatus";
import { IncidentPanel } from "../components/IncidentPanel";
import { MapViewport } from "../components/MapViewport";
import { MetricStrip } from "../components/MetricStrip";
import { OrderTable } from "../components/OrderTable";
import { VehicleList } from "../components/VehicleList";

export function OperationsDesk({
  onOpenMapStudio
}: {
  onOpenMapStudio: () => void;
}) {
  const {
    vehicles,
    orders,
    incidents,
    loading,
    error,
    lastUpdatedAt,
    refresh
  } = useOperationsData();
  const onlineVehicles = vehicles.filter(
    (vehicle) => vehicle.connectionStatus === "ONLINE"
  ).length;
  const activeOrders = orders.filter((order) =>
    isActiveOrderStatus(order.status)
  ).length;
  const recoveringOrders = orders.filter(
    (order) => order.status === "RECOVERING"
  ).length;
  const manualItems = incidents.filter(
    (incident) => incident.status === "MANUAL_REQUIRED"
  ).length;

  return (
    <>
      <header className="topbar">
        <div>
          <h1>Operations Desk</h1>
          <p>
            C++ Kernel · {lastUpdatedAt
              ? `更新于 ${lastUpdatedAt.toLocaleTimeString()}`
              : "等待数据"}
          </p>
        </div>
        <button
          className={`topbar__state ${error ? "topbar__state--error" : ""}`}
          onClick={() => void refresh()}
        >
          {loading ? "连接中" : error ? "API 离线 · 重试" : "实时监控"}
        </button>
      </header>

      {error && <div className="connection-banner">Kernel API 暂不可用：{error}</div>}

      <MetricStrip
        metrics={[
          { label: "在线车辆", value: `${onlineVehicles} / ${vehicles.length}` },
          { label: "执行中任务", value: String(activeOrders) },
          { label: "恢复中", value: String(recoveringOrders) },
          { label: "待人工", value: String(manualItems) }
        ]}
      />

      <div className="main-grid">
        <MapViewport
          vehicles={vehicles}
          connected={!error && !loading}
          onOpenMapStudio={onOpenMapStudio}
        />
        <div className="side-stack">
          <VehicleList vehicles={vehicles} />
          <IncidentPanel incidents={incidents} />
        </div>
      </div>

      <OrderTable orders={orders} />
    </>
  );
}
