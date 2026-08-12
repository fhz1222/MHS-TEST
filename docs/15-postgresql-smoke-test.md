# PostgreSQL Smoke Test

## 目标

验证真实 PostgreSQL 链路可以支撑当前 C++ 调度内核闭环：

```text
db/schema.sql
  -> db/seed-demo.sql
  -> LibpqSqlExecutor
  -> PostgreSQL repositories
  -> KernelEngine
  -> create / dispatch / complete
```

同时验证 C++ Kernel HTTP 服务二进制可以通过真实本地 HTTP 进程完成最小闭环：

```text
amr_kernel_service
  -> /healthz
  -> create order
  -> dispatch dry-run
  -> POST /internal/v1/vda5050/state
  -> POST /internal/v1/vda5050/connection
  -> POST /internal/v1/recovery/vehicles/{vehicleId}/heartbeat-timeout
  -> query completed order
```

PostgreSQL 模式还会验证 RMF submission 的真实事务回滚：构造领域拓扑合法、但最后一条 `vdaEdgeId` 在数据库中不存在的路线，让失败发生在 order、vehicle、steps、segment、nodes 和前三条 edges 都已执行之后。正确结果是整个事务回滚，订单保持 `DISPATCHING`、车辆保持 `IDLE`、dispatch 保持 `PENDING`、没有 VDA5050 outbox；随后用相同 task/plan 的正确路线重试并完成订单。

`kernel-service-postgres-smoke` 默认仍使用文件 publisher fixture。PostgreSQL transactional outbox 的 migration、worker、PUBACK、重试和 lease 行为由本页后面的专项 smoke 验证，两者不要混为一条链路。

## 前置条件

- Docker Compose 可用，或已有可连接的 PostgreSQL 14+。
- CMake 可以找到 PostgreSQL/libpq 开发文件。
- 数据库已初始化 `db/schema.sql` 和 `db/seed-demo.sql`。
- 对已有 Docker volume，显式执行 outbox migration；init 脚本不会因为仓库 schema 更新自动重跑。

## 本地 Docker 流程

启动 PostgreSQL：

```bash
make postgres-up
```

查看状态：

```bash
make postgres-ps
```

查看初始化日志：

```bash
make postgres-logs
```

为已有数据库应用可重复执行的 migration：

```bash
make postgres-migrate
```

运行 smoke test：

```bash
make postgres-smoke
```

运行 C++ Kernel HTTP 服务进程级 smoke：

```bash
make kernel-service-smoke
```

默认使用 `AMR_STORAGE_BACKEND=memory`。如果要验证 PostgreSQL 持久化服务模式：

```bash
make postgres-up
make kernel-service-postgres-smoke
```

等价的手动命令是：

```bash
AMR_STORAGE_BACKEND=postgres make kernel-service-smoke
```

验证 PostgreSQL transactional outbox 与真实 EMQX broker：

```bash
make transactional-outbox-smoke
```

该命令会构建 C++、启动/复用 PostgreSQL 和 EMQX，在独立临时数据库中加载 schema/seed、重复执行 migration，并验证：

- Kernel 在 order、vehicle、steps、route、receipt 同一事务内入队，返回稳定 `messageId` 和 `PENDING` delivery phase。
- worker 以 QoS 1 发布并在 broker 确认后写入 `PUBLISHED`。
- broker 停止后保持同一 identity 并进入 retry，恢复后再次发布。
- 过期 lease 可回收；两个 worker 竞争时只有一个 claim 成功。
- 只有 history 完整、从未尝试、`attempt_count=0` 且无 `last_error` 的 PENDING/FAILED ORDER 可被安全 `SUPERSEDED`；`IN_FLIGHT`、有尝试/错误证据，或 assigned dispatch 缺少 ORDER history 会阻断重派，v1 -> v2 -> v1 仍保持 update 1/2/3 单调。
- 晚期 SQL 失败回滚全部聚合写入且不泄漏 outbox row。
- replay 返回同一 `messageId`；已发布消息不会被正常轮询再次领取。
- Durable cancel 覆盖 VDA5050 v3 payload/per-vehicle header、FAILED/requeue 或 ORDER history 缺失时仍交付不确定、ACK 在 publish 落库前到达时的 outbox settlement/同车队列解阻，以及 terminal replay/本地取消的连接与载货安全。

该 smoke 证明的是 at-least-once 到 broker 的边界。进程若在 PUBACK 后、数据库写入 `PUBLISHED` 前崩溃，消息仍可能重发；`PUBLISHED` 不表示车辆已执行。

`postgres-smoke` 会先构建 C++，再运行：

```bash
python3 scripts/run_postgres_smoke.py
```

脚本会等待 PostgreSQL TCP 端口可连接，然后执行：

```bash
./build/cpp/amr_demo_postgres
```

## 连接参数

默认参数：

```text
POSTGRES_HOST=localhost
POSTGRES_PORT=5432
POSTGRES_DB=amr_scheduler
POSTGRES_USER=amr
POSTGRES_PASSWORD=amr_password
POSTGRES_CONNECT_TIMEOUT_SECONDS=5
POSTGRES_SMOKE_WAIT_SECONDS=20
KERNEL_SERVICE_SMOKE_HOST=127.0.0.1
KERNEL_SERVICE_SMOKE_PORT=0
KERNEL_SERVICE_SMOKE_WAIT_SECONDS=10
KERNEL_SERVICE_POSTGRES_WAIT_SECONDS=20
```

连接外部数据库时可以覆盖这些环境变量。

## 验收标准

- `make cpp-build` 成功构建 `amr_demo_postgres`。
- `scripts/run_postgres_smoke.py` 能连接 PostgreSQL。
- `amr_demo_postgres` 能完成：
  - 注册/更新 demo 车辆。
  - 创建搬运单。
  - 分配 `sim_amr_001`。
  - 生成并保存 VDA5050 3.0 order。
  - 应用 mock VDA5050 state。
  - 将订单更新为 `COMPLETED`。
- `make kernel-service-smoke` 能启动 `amr_kernel_service` 进程，并通过 HTTP 完成订单闭环。
- `make kernel-service-postgres-smoke` 会先等待 PostgreSQL TCP 可达，再用 `AMR_STORAGE_BACKEND=postgres` 启动同一套 HTTP 服务 smoke。
- Kernel service smoke 会通过 RMF 内部 HTTP 接口生成官方 Task API 请求、应用外部 award/route，验证 `rmf_task_id`、`rmf_plan_id`、route、VDA5050 文件 fixture 和最终订单状态。
- 完全相同的 APPLIED submission 重试返回 `200` 和 `idempotentReplay=true`；改变 plan 的 submission 返回 `409 RMF_SUBMISSION_CONFLICT`。
- 晚期 `route_edges.insert` 约束失败返回 `500 INTERNAL_ERROR`，HTTP 回读确认 order/vehicle/dispatch/outbox 无部分状态，修正路线后同一连接可继续提交。
- 上述失败订单 SQL 聚合回滚断言由 `make kernel-service-postgres-smoke` 覆盖；新版 `make rmf-real-smoke` 聚焦真实 RMF + outbox worker + EMQX 闭环。
- `make transactional-outbox-smoke` 验证 `vda5050_outbox` migration、真实 durable enqueue、QoS 1/PUBACK、重试、lease 回收、worker claim 互斥、安全重派 supersede/交付不确定 guard，以及 durable cancel ACK settlement。
- 2026-08-03 已在 PostgreSQL 16 容器中完成上述真实持久化 smoke。

## 常见失败

| 现象 | 可能原因 |
| --- | --- |
| `amr_demo_postgres was not built` | 缺少 PostgreSQL/libpq 开发文件 |
| `PostgreSQL is not reachable` | PostgreSQL 未启动或端口不正确 |
| `pickup_location_id violates not-null constraint` | 没有加载 `db/seed-demo.sql` |
| `fleet_id violates not-null constraint` | 没有 seed `sim_fleet` |
| `lane_id violates not-null constraint` | seed 地图缺少对应 VDA edge |
| `relation "vda5050_outbox" does not exist` | 已有 volume 尚未运行 `make postgres-migrate` |
| `mosquitto_pub` / `mosquitto_sub` is required | transactional outbox smoke 的宿主机缺少 Mosquitto client CLI |
