import type { TransportOrderSummary } from "../api/types";
import { orderToneByStatus } from "../api/orderStatus";
import { StatusPill } from "./StatusPill";

export function OrderTable({ orders }: { orders: TransportOrderSummary[] }) {
  return (
    <section className="panel">
      <header className="panel__header">
        <h2>任务</h2>
      </header>
      <table className="data-table">
        <thead>
          <tr>
            <th>外部单号</th>
            <th>状态</th>
            <th>车辆</th>
            <th>起点</th>
            <th>终点</th>
            <th>优先级</th>
            <th>当前步骤</th>
          </tr>
        </thead>
        <tbody>
          {orders.length === 0 && (
            <tr>
              <td colSpan={7} className="empty-state">暂无订单数据</td>
            </tr>
          )}
          {orders.map((order) => (
            <tr key={order.orderId}>
              <td>{order.externalOrderId}</td>
              <td>
                <StatusPill
                  label={order.status}
                  tone={orderToneByStatus[order.status]}
                />
              </td>
              <td>{order.assignedVehicleId ?? "-"}</td>
              <td>{order.pickupLocationCode}</td>
              <td>{order.dropoffLocationCode}</td>
              <td>{order.priority}</td>
              <td>{order.progress.currentStep || "-"}</td>
            </tr>
          ))}
        </tbody>
      </table>
    </section>
  );
}
