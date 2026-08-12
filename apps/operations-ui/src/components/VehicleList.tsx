import type { VehicleSummary } from "../api/types";
import { StatusPill } from "./StatusPill";

function tone(status: string) {
  if (status === "ONLINE") return "good";
  if (status === "UNSTABLE") return "warn";
  return "bad";
}

export function VehicleList({ vehicles }: { vehicles: VehicleSummary[] }) {
  return (
    <section className="panel">
      <header className="panel__header">
        <h2>车辆</h2>
      </header>
      <div className="vehicle-list">
        {vehicles.length === 0 && <div className="empty-state">暂无车辆数据</div>}
        {vehicles.map((vehicle) => (
          <article className="vehicle-row" key={vehicle.vehicleId}>
            <div>
              <div className="vehicle-row__code">{vehicle.code}</div>
              <div className="vehicle-row__meta">
                {vehicle.floorCode} · 电量 {vehicle.batteryLevel}% · {vehicle.status}
              </div>
            </div>
            <StatusPill label={vehicle.connectionStatus} tone={tone(vehicle.connectionStatus)} />
          </article>
        ))}
      </div>
    </section>
  );
}
