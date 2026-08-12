# Dry-run 最小调度闭环

## 1. 目标

本页描述一个不依赖 PostgreSQL、MQTT、Open-RMF 和 Gazebo 的 dry-run fixture，用来快速验证代码边界和数据结构。项目已经另外具备这些真实集成；不要把本页的文件输出当作生产发布链路。

语言边界：

- C++ dry-run 是正式实现方向的起点。
- Python dry-run 只作为测试夹具和对照原型保留。

闭环如下：

```text
示例搬运单
  -> kernel-service 创建 TransportOrder
  -> 生成 MOVE/PICK/MOVE/DROP TaskStep
  -> 分配 sim_amr_001
  -> 生成 RouteSegment
  -> 生成 VDA5050 3.0 order
  -> 通过 file publisher 写入 .outbox/vda5050-orders
  -> mock vehicle 生成 VDA5050 state
  -> kernel 根据 state 标记订单完成
```

## 2. 运行

```bash
make demo-dispatch
```

运行完整 dry-run 闭环：

```bash
make demo-closed-loop
```

运行 C++ 版本完整 dry-run 闭环：

```bash
make cpp-demo
```

运行 C++ VDA5050 file publisher：

```bash
make cpp-demo-publish
```

运行 C++ KernelEngine 闭环：

```bash
make cpp-demo-kernel
```

如果只想基于最近一次 outbox order 生成 mock state：

```bash
make demo-mock-state
```

输出包含：

- 订单状态
- 任务步骤
- 路径片段
- VDA5050 order publish result
- VDA5050 order outbox 文件路径
- mock vehicle state
- completed order

## 3. 当前行为

当前 demo 使用固定示例地图：

```text
PARK-01 -> PICK-01 -> LIFT-F1 -> LIFT-F2 -> DROP-01
```

在 `PICK-01` 节点生成 `pick` action，在 `DROP-01` 节点生成 `drop` action。

## 4. 后续替换点

| 当前 dry-run | 后续真实实现 |
| --- | --- |
| 内存 ORDERS | PostgreSQL repository |
| 固定 sim_amr_001 | RMF task award 结果 |
| 固定示例路径 | RMF traffic plan |
| file publisher 写 `.outbox` 文件 | Kernel 聚合事务写 PostgreSQL outbox，worker QoS 1 发布到 MQTT |
| 本地 mock state | VDA5050 state subscription |
| `complete_order_from_vda_state` | Gateway state event -> Kernel state transition |

## 5. Publisher 模式

下面变量只属于 Python dry-run fixture；默认发布模式为：

```bash
VDA5050_PUBLISHER=file
```

fixture 在安装 Mosquitto client 且 MQTT Broker 可用后也可切换为直接 CLI 发布：

```bash
VDA5050_PUBLISHER=mqtt-cli
MQTT_HOST=localhost
MQTT_PORT=1883
MQTT_TOPIC_PREFIX=vda5050/v3
```

该 CLI 模式同样不是生产可靠投递。C++ 主链路使用 `VDA5050_PUBLISH_MODE=postgres-outbox`、`vda5050_outbox` 和 `amr_vda5050_outbox_worker`；运行、迁移和投递边界见 [Transactional Outbox](./19-vda5050-transactional-outbox.md)。worker 提供 at-least-once，`PUBLISHED` 只表示 broker PUBACK，车辆是否执行仍由 VDA5050 state 判定。`file` 模式继续只作为确定性 fixture。
