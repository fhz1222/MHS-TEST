import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { listOrders, listVehicles } from "./client";
import type {
  IncidentSummary,
  TransportOrderSummary,
  VehicleSummary
} from "./types";

const configuredPollIntervalMs = Number(
  import.meta.env.VITE_POLL_INTERVAL_MS ?? 2000
);
const pollIntervalMs =
  Number.isFinite(configuredPollIntervalMs) && configuredPollIntervalMs >= 250
    ? configuredPollIntervalMs
    : 2000;

function deriveIncidents(
  vehicles: VehicleSummary[],
  orders: TransportOrderSummary[]
): IncidentSummary[] {
  const incidents: IncidentSummary[] = [];

  for (const vehicle of vehicles) {
    if (vehicle.connectionStatus === "UNSTABLE") {
      incidents.push({
        incidentId: `vehicle-unstable-${vehicle.vehicleId}`,
        severity: "WARN",
        source: vehicle.vehicleId,
        message: "车辆状态不稳定，等待下一次心跳",
        status: "OPEN"
      });
    } else if (vehicle.connectionStatus === "OFFLINE") {
      incidents.push({
        incidentId: `vehicle-offline-${vehicle.vehicleId}`,
        severity: "ERROR",
        source: vehicle.vehicleId,
        message: "车辆已离线，路径释放应保持暂停",
        status: "RECOVERING"
      });
    }

    if (vehicle.status === "MANUAL_REQUIRED") {
      incidents.push({
        incidentId: `vehicle-manual-${vehicle.vehicleId}`,
        severity: "CRITICAL",
        source: vehicle.vehicleId,
        message: "车辆状态需要人工确认",
        status: "MANUAL_REQUIRED"
      });
    }
  }

  for (const order of orders) {
    if (order.status === "RECOVERING") {
      incidents.push({
        incidentId: `order-recovery-${order.orderId}`,
        severity: "WARN",
        source: order.orderId,
        message: order.progress.currentStep || "订单正在执行自动恢复",
        status: "RECOVERING"
      });
    } else if (order.status === "MANUAL_REQUIRED" || order.status === "FAILED") {
      incidents.push({
        incidentId: `order-manual-${order.orderId}`,
        severity: order.status === "MANUAL_REQUIRED" ? "CRITICAL" : "ERROR",
        source: order.orderId,
        message: order.progress.currentStep || "订单执行失败",
        status: order.status === "MANUAL_REQUIRED" ? "MANUAL_REQUIRED" : "OPEN"
      });
    }
  }

  return incidents;
}

export function useOperationsData() {
  const [vehicles, setVehicles] = useState<VehicleSummary[]>([]);
  const [orders, setOrders] = useState<TransportOrderSummary[]>([]);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState<string | null>(null);
  const [lastUpdatedAt, setLastUpdatedAt] = useState<Date | null>(null);
  const activeController = useRef<AbortController | null>(null);

  const refresh = useCallback(async () => {
    activeController.current?.abort();
    const controller = new AbortController();
    activeController.current = controller;
    try {
      const [nextVehicles, nextOrders] = await Promise.all([
        listVehicles(controller.signal),
        listOrders(controller.signal)
      ]);
      setVehicles(nextVehicles);
      setOrders(nextOrders);
      setError(null);
      setLastUpdatedAt(new Date());
    } catch (reason) {
      if (!controller.signal.aborted) {
        setError(reason instanceof Error ? reason.message : "Kernel API unavailable");
      }
    } finally {
      if (!controller.signal.aborted) {
        setLoading(false);
      }
    }
  }, []);

  useEffect(() => {
    void refresh();
    const timer = window.setInterval(() => void refresh(), pollIntervalMs);
    return () => {
      window.clearInterval(timer);
      activeController.current?.abort();
    };
  }, [refresh]);

  const incidents = useMemo(
    () => deriveIncidents(vehicles, orders),
    [vehicles, orders]
  );

  return {
    vehicles,
    orders,
    incidents,
    loading,
    error,
    lastUpdatedAt,
    refresh
  };
}
