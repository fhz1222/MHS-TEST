import type { OrderStatus } from "./types";

export type OrderStatusTone = "neutral" | "good" | "warn" | "bad";

export const orderToneByStatus: Record<OrderStatus, OrderStatusTone> = {
  CREATED: "neutral",
  ACCEPTED: "neutral",
  DISPATCHING: "neutral",
  ASSIGNED: "good",
  GOING_TO_PICKUP: "good",
  PICKING: "good",
  GOING_TO_DROPOFF: "good",
  DROPPING: "good",
  COMPLETED: "good",
  PAUSE_REQUESTED: "warn",
  PAUSED: "warn",
  RESUME_REQUESTED: "warn",
  CANCEL_REQUESTED: "warn",
  CANCELED: "neutral",
  FAILED: "bad",
  RECOVERING: "warn",
  MANUAL_REQUIRED: "bad"
};

const activeOrderStatuses = new Set<OrderStatus>([
  "DISPATCHING",
  "ASSIGNED",
  "GOING_TO_PICKUP",
  "PICKING",
  "GOING_TO_DROPOFF",
  "DROPPING",
  // Both request states still own the assigned vehicle. PAUSE_REQUESTED may
  // still be moving, while RESUME_REQUESTED remains paused until its exact
  // stopPause acknowledgement arrives.
  "PAUSE_REQUESTED",
  "RESUME_REQUESTED"
]);

export function isActiveOrderStatus(status: OrderStatus): boolean {
  return activeOrderStatuses.has(status);
}
