import type {
  ApiEnvelope,
  ListResponse,
  TransportOrderSummary,
  VehicleSummary
} from "./types";

const apiBaseUrl = (import.meta.env.VITE_API_BASE_URL ?? "").replace(/\/$/, "");

async function get<T>(path: string, signal?: AbortSignal): Promise<T> {
  const response = await fetch(`${apiBaseUrl}${path}`, {
    headers: { Accept: "application/json" },
    signal
  });
  const envelope = (await response.json()) as ApiEnvelope<T>;
  if (!response.ok || !envelope.success) {
    throw new Error(envelope.error?.message ?? `Kernel API returned ${response.status}`);
  }
  return envelope.data;
}

function normalizeVehicle(vehicle: VehicleSummary): VehicleSummary {
  return { ...vehicle, currentOrderId: vehicle.currentOrderId || null };
}

function normalizeOrder(order: TransportOrderSummary): TransportOrderSummary {
  return { ...order, assignedVehicleId: order.assignedVehicleId || null };
}

export async function listVehicles(signal?: AbortSignal): Promise<VehicleSummary[]> {
  const response = await get<ListResponse<VehicleSummary>>("/api/v1/vehicles", signal);
  return response.items.map(normalizeVehicle);
}

export async function listOrders(
  signal?: AbortSignal
): Promise<TransportOrderSummary[]> {
  const response = await get<ListResponse<TransportOrderSummary>>(
    "/api/v1/transport-orders",
    signal
  );
  return response.items.map(normalizeOrder);
}
