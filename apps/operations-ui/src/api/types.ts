export type OrderStatus =
  | "CREATED"
  | "ACCEPTED"
  | "DISPATCHING"
  | "ASSIGNED"
  | "GOING_TO_PICKUP"
  | "PICKING"
  | "GOING_TO_DROPOFF"
  | "DROPPING"
  | "COMPLETED"
  | "PAUSE_REQUESTED"
  | "PAUSED"
  | "RESUME_REQUESTED"
  | "CANCEL_REQUESTED"
  | "CANCELED"
  | "FAILED"
  | "RECOVERING"
  | "MANUAL_REQUIRED";

export type VehicleStatus =
  | "IDLE"
  | "EXECUTING"
  | "GOING_TO_PICKUP"
  | "PICKING"
  | "GOING_TO_DROPOFF"
  | "DROPPING"
  | "CHARGING"
  | "PAUSED"
  | "OFFLINE"
  | "ERROR"
  | "MAINTENANCE"
  | "MANUAL_REQUIRED";

export interface VehicleSummary {
  vehicleId: string;
  fleetId: string;
  code: string;
  manufacturer: string;
  serialNumber: string;
  model: string;
  status: VehicleStatus;
  connectionStatus: "ONLINE" | "UNSTABLE" | "OFFLINE";
  batteryLevel: number;
  floorCode: string;
  currentOrderId: string | null;
  x: number;
  y: number;
  yaw: number;
  loaded: boolean;
}

export interface OrderProgress {
  currentStep: string;
  currentNodeId: string;
  currentNodeSequenceId: number;
  completedSteps: number;
  totalSteps: number;
}

export interface TransportOrderSummary {
  orderId: string;
  externalOrderId: string;
  status: OrderStatus;
  assignedVehicleId: string | null;
  pickupLocationCode: string;
  dropoffLocationCode: string;
  siteCode?: string;
  mapVersion?: string;
  sourceSha256?: string;
  manifestSha256?: string;
  mapActivationGeneration?: number;
  priority: number;
  progress: OrderProgress;
}

export interface IncidentSummary {
  incidentId: string;
  severity: "INFO" | "WARN" | "ERROR" | "CRITICAL";
  source: string;
  message: string;
  status: "OPEN" | "RECOVERING" | "RESOLVED" | "MANUAL_REQUIRED";
}

export interface ApiEnvelope<T> {
  success: boolean;
  data: T;
  error: { code: string; message: string } | null;
  requestId: string;
}

export interface ListResponse<T> {
  items: T[];
}
