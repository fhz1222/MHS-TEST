interface Metric {
  label: string;
  value: string;
}

interface MetricStripProps {
  metrics: Metric[];
}

export function MetricStrip({ metrics }: MetricStripProps) {
  return (
    <section className="metric-strip" aria-label="关键指标">
      {metrics.map((metric) => (
        <div className="metric" key={metric.label}>
          <div className="metric__value">{metric.value}</div>
          <div className="metric__label">{metric.label}</div>
        </div>
      ))}
    </section>
  );
}

