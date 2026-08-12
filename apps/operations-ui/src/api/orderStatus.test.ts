import { describe, expect, it } from "vitest";
import { isActiveOrderStatus, orderToneByStatus } from "./orderStatus";
import type { OrderStatus } from "./types";

describe("order status presentation", () => {
  it("renders durable pause/resume request states as warnings", () => {
    expect(orderToneByStatus.PAUSE_REQUESTED).toBe("warn");
    expect(orderToneByStatus.RESUME_REQUESTED).toBe("warn");
  });

  it("counts acknowledgement-pending controls as active assignments", () => {
    expect(isActiveOrderStatus("PAUSE_REQUESTED")).toBe(true);
    expect(isActiveOrderStatus("RESUME_REQUESTED")).toBe(true);
    expect(isActiveOrderStatus("PAUSED")).toBe(false);
    expect(isActiveOrderStatus("CANCEL_REQUESTED")).toBe(false);
  });

  it("defines a tone for every public order status", () => {
    const statuses: OrderStatus[] = [
      "CREATED",
      "ACCEPTED",
      "DISPATCHING",
      "ASSIGNED",
      "GOING_TO_PICKUP",
      "PICKING",
      "GOING_TO_DROPOFF",
      "DROPPING",
      "COMPLETED",
      "PAUSE_REQUESTED",
      "PAUSED",
      "RESUME_REQUESTED",
      "CANCEL_REQUESTED",
      "CANCELED",
      "FAILED",
      "RECOVERING",
      "MANUAL_REQUIRED"
    ];

    expect(Object.keys(orderToneByStatus).sort()).toEqual(statuses.sort());
  });
});
