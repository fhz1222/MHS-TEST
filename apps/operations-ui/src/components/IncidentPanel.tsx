import type { IncidentSummary } from "../api/types";
import { StatusPill } from "./StatusPill";

export function IncidentPanel({ incidents }: { incidents: IncidentSummary[] }) {
  return (
    <section className="panel">
      <header className="panel__header">
        <h2>恢复与告警</h2>
      </header>
      <div className="incident-list">
        {incidents.length === 0 && <div className="empty-state">当前无恢复事件</div>}
        {incidents.map((incident) => (
          <article className="incident" key={incident.incidentId}>
            <StatusPill label={incident.severity} tone={incident.severity === "WARN" ? "warn" : "bad"} />
            <div>
              <div className="incident__message">{incident.message}</div>
              <div className="incident__source">{incident.source}</div>
            </div>
          </article>
        ))}
      </div>
    </section>
  );
}
