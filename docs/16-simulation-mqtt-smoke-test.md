# Simulation MQTT Smoke Test

## 1. 验证目标

仿真与可靠投递链路分五类验证：

1. 无 Docker 的 C++ 逻辑闭环：验证 Kernel -> VDA5050 MQTT Gateway -> Mock Vehicle Adapter -> VDA5050 state -> Kernel。
2. EMQX + Paho MQTT C++ 真实传输闭环：通过真实 broker 发布 order、订阅 state，并驱动 Kernel 完成订单。
3. Docker 内 ROS 2/Gazebo 骨架 smoke：验证 EMQX、ROS 2/Gazebo 容器、`amr_mock_vehicle` package build 和两车 launch 可解析。
4. PostgreSQL transactional outbox smoke：验证 Kernel 事务入队、worker QoS 1/PUBACK、重试和 lease 恢复。
5. 真实 Open-RMF 联合 smoke：验证 navigation intent -> Kernel aggregate transaction -> outbox worker -> EMQX -> ROS mock vehicle -> fenced state -> RMF/Kernel 完成。

前四类用于分别锁定 VDA5050、MQTT topic、ROS 2 mock vehicle 和 Gazebo pose bridge 的工程入口；第五类由 `make rmf-real-smoke` 启动真实 Open-RMF runtime，详见 `docs/18-open-rmf-task-api-smoke-test.md`。

## 2. 本机逻辑闭环

不需要 Docker、ROS 2、Gazebo 或 EMQX：

```bash
make cpp-demo-sim-mqtt-loop
make cpp-demo-sim-mqtt-reassign-loop
```

预期输出包含：

```json
{
  "finalStatus": "COMPLETED",
  "publishTopic": "vda5050/v3/demo/sim-001/order",
  "stateTopic": "vda5050/v3/demo/sim-001/state"
}
```

该 demo 使用 `InMemoryMqttSession` 模拟 MQTT broker：

```text
KernelEngine dispatch_order
  -> Vda5050MqttGateway publish order
  -> Ros2GazeboMockVehicleAdapter accept order
  -> adapter tick emits VDA5050 state
  -> Vda5050MqttGateway inbound subscription
  -> apply_vda5050_inbound_to_kernel
  -> TransportOrder COMPLETED
```

重派闭环 demo 会额外验证：

```text
sim_amr_001 emits VEHICLE_ERROR state
  -> apply_vda5050_inbound_to_kernel
  -> KernelEngine::handle_task_failure_recovery
  -> REASSIGN_VEHICLE
  -> Vda5050MqttGateway republishes reassigned order
  -> sim_amr_002 accepts order
  -> sim_amr_002 emits VDA5050 states
  -> TransportOrder COMPLETED on sim_amr_002
```

预期输出包含：

```json
{
  "failureDecision": "REASSIGN_VEHICLE",
  "reassignedVehicleId": "sim_amr_002",
  "finalStatus": "COMPLETED"
}
```

## 3. 真实 MQTT 闭环

需要 Docker；脚本会启动独立 EMQX 和仿真容器，在镜像内使用 Paho MQTT C++ 构建并执行闭环：

```bash
make mqtt-real-smoke
```

预期结果包含：

```json
{
  "transport": "paho-mqtt-cpp",
  "appliedStates": 5,
  "finalStatus": "COMPLETED"
}
```

如果默认宿主机端口已占用，smoke 会自动选择空闲端口；结束后停止本次启动的容器。

该命令通过 `Vda5050MqttGateway` 直接发布，验证的是 transport/inbound 闭环，不经过 PostgreSQL outbox worker。

### 3.1 Transactional outbox 真实 broker smoke

需要 Docker、宿主机 `mosquitto_pub`/`mosquitto_sub`，并且 CMake 能构建 PostgreSQL worker：

```bash
make transactional-outbox-smoke
```

脚本启动/复用 PostgreSQL 和 EMQX，在临时数据库中重复应用
`001-vda5050-transactional-outbox.sql` 与
`002-durable-control-commands.sql`，以
`VDA5050_PUBLISH_MODE=postgres-outbox` 启动 Kernel，并验证稳定
`messageId`、`PENDING -> IN_FLIGHT -> PUBLISHED`、broker 故障重试、过期
lease 回收、双 worker claim 互斥、交付不确定重派阻断、v1 -> v2 -> v1
安全 supersede/单调 updateId 和聚合事务失败不泄漏消息。只有从未尝试、
`attempt_count=0` 且无 `last_error` 的 PENDING/FAILED ORDER 可失效；IN_FLIGHT 或
任何有尝试/错误证据的 ORDER 均阻断，requeue 不能擦除该证据。assigned dispatch
完全缺少对应 ORDER history 时也阻断，因为缺行不是未投递证明。

同一入口还执行 durable cancel 专项：交付不确定 ORDER 整体拒绝；已发布 ORDER
生成稳定 `cancelOrder` action/control/outbox identity 和每车递增 header；VDA5050
v3 payload 使用 `actions`、`blockingType=NONE` 和目标 `orderId` 参数。exact
replay、Kernel 重启、broker/worker 恢复都不改变 payload；ACK 按持久化 command
的最新已发布 ORDER snapshot 和精确 actionId fencing，actionType 可省略；终态 ACK
会 settle 未决 INSTANT_ACTION 并解除同车队列。`FAILED` 保持 assignment 并进入
`MANUAL_REQUIRED`；`FINISHED` 跳过未完成 step 并解除订单占用，但不清除
`loaded`，载货/errors 车辆进入 `MANUAL_REQUIRED`。安全本地取消仅适用于 history
完整且无任何投递尝试/错误证据的 ORDER；本地路径也保留 loaded，载货车辆进入
`MANUAL_REQUIRED`。

投递语义为 at-least-once。worker 的 `PUBLISHED` 仅表示 QoS 1 publish 已获 broker 确认；车辆接收、进度和完成仍必须由 VDA5050 state 确认。

### 3.2 真实 RMF + outbox + EMQX 联合 smoke

```bash
make rmf-real-smoke
```

该入口不使用 adapter 直发 order 或 file fixture 驱动车辆。EasyFullControl adapter 提交连续 `navigationSequence=1..N` 的 fragment/aggregate intent；Kernel 分配 VDA5050 update、原子写入 `RMF_NAVIGATION_INTENT` receipt 和 outbox；worker 将 fragment 发布到 EMQX。ROS bridge 的 state 方向明确拆为：

```text
mock vehicle -> ROS state_raw -> MQTT state
             -> EMQX -> ROS canonical state -> RMF adapter -> Kernel HTTP
```

这样本地 raw state 不会直接回灌 adapter。bridge 在 ROS publisher/subscription 建立后比较 namespace/remap 已解析的 order/input/output topic，要求三条启用的 ROS 通道两两不同；MQTT order/state topic 也必须不同。即使两个原始参数字符串不同，只要 remap 后指向同一 resolved topic 也会 fail fast。联合 smoke 使用 state input/output 的 remap 冲突验证防环。

bridge 只声明一次 MQTT 配置并在同一 session 上注册一组 order/state subscription；定时健康检查处理初始 broker 未就绪和运行中断线。若 broker connect 已成功但任一 subscription/SUBACK 失败，该部分 session 会先断开，下一轮重新执行完整 connect + resubscribe，不会把“仅连接、未完整订阅”误判为健康。离线或 publish 失败时只覆盖保留 latest raw state，重连后重发，只有 publish 成功才清除。联合 smoke 在 bridge 已连接后真实停止 EMQX，离线期发布 raw-state probe，再启动 EMQX 并等待 reconnect 与 latest buffer flush；这验证的是 bridge 恢复，不是 PUBACK 歧义窗口。

该 smoke 还验证：

- adapter 对 Kernel 永久 state 4xx（注入未知 `(lastNodeId, lastNodeSequenceId)` occurrence 返回 `409`）只丢弃当前 payload、不发 RMF execution event，然后继续消费后续合法 state，队列不再被 poison message 阻塞；`408/425/429`、5xx 和 transport failure 仍按可重试处理。
- 最终 state 在 order、dispatch snapshot 和 vehicle 写入之后，于晚期 `task_steps` `SUCCEEDED` insert 触发真实 SQL 故障；整个 state aggregate transaction 回滚，adapter 将同一 payload 放回队首，后续重试成功并仅提交一份一致终态。
- adapter 在新 fragment 与已提交 aggregate 共享边界身份一致时，把 fragment 首 waypoint 规范化为已提交 waypoint 的全部字段，处理 role-dependent yaw；Kernel 仍对历史 aggregate prefix 与 fragment 对应 suffix 的 waypoint/lane 全字段逐项严格比较，不同边界或任何改写均拒绝。

Kernel 只接受当前车辆、当前 order/update 和 aggregate route
`(lastNodeId, lastNodeSequenceId)` occurrence 精确匹配的 state。同 ID 不同 sequence
不会误推进；重复 nodeId/edgeId 的回环与折返合法并由 sequenceId 区分。

## 4. Docker 仿真 Smoke

需要 Docker 和 docker compose：

```bash
make sim-image-build
make sim-docker-smoke
```

`make sim-docker-smoke` 会执行：

```text
docker compose --profile emqx up -d emqx
docker compose --profile simulation up -d ros2-gazebo
wait EMQX ready
wait ROS 2/Gazebo tools ready
colcon build --packages-select amr_mock_vehicle
ros2 launch amr_mock_vehicle mock_fleet_mqtt_gazebo.launch.xml --show-args
docker compose stop ros2-gazebo emqx
```

如果希望 smoke 后保留容器用于继续联调：

```bash
make sim-docker-smoke-keep
```

## 5. 两车联调入口

启动 EMQX 和仿真容器：

```bash
make emqx-up
make sim-up
make sim-build
```

启动 Gazebo world：

```bash
make sim-run-gazebo-world
```

启动两台 mock AMR、两条 MQTT bridge 和两条 Gazebo pose bridge：

```bash
make sim-run-mock-fleet-mqtt-gazebo
```

当前两车 topic；每辆车另有一个仅供 mock vehicle 输出的 ROS `state_raw` topic，bridge 从 MQTT 回投的 `state` 是 canonical topic：

| Vehicle | MQTT order/state | ROS raw/canonical state | ROS pose |
| --- | --- | --- | --- |
| sim_amr_001 | `vda5050/v3/demo/sim-001/{order,state}` | `/vda5050/v3/demo/sim_001/{state_raw,state}` | `/amr/sim_amr_001/pose` |
| sim_amr_002 | `vda5050/v3/demo/sim-002/{order,state}` | `/vda5050/v3/demo/sim_002/{state_raw,state}` | `/amr/sim_amr_002/pose` |

## 6. 当前限制

- Docker smoke 只验证 package build 和 launch 参数解析，不启动长时间运行的 Gazebo UI。
- `cpp-demo-sim-mqtt-reassign-loop` 使用内存 direct Gateway，验证恢复决策和车辆切换，不验证 PostgreSQL `SUPERSEDED`/`IN_FLIGHT` guard；该 guard 与跨车辆单调 updateId 由 C++ outbox 测试覆盖。
- 真实 MQTT smoke 已验证 Paho MQTT C++/EMQX 传输，但车辆执行仍复用确定性的 C++ `Ros2GazeboMockVehicleAdapter`，不启动长时间 Gazebo world。
- Transactional outbox smoke 会订阅并核对实际 MQTT payload，再通过 Kernel state endpoint 闭合订单；它不等于真实车辆执行测试。
- `make rmf-real-smoke` 已验证真实 EasyFullControl adapter 无 order publisher、Kernel outbox 唯一产生 command，以及 PostgreSQL + EMQX + ROS bridge 的联合执行闭环；更新数量按实际 callback 为连续 `1..N`，测试不写死固定 N。
- Durable `cancelOrder` 下发与车辆确认已覆盖；compiler 0.2、目录发布和维护窗口
  Runtime Map Activation V1 由 `make map-postgres-smoke` 覆盖，严格 adapter mapping
  由 `make rmf-real-smoke` 覆盖，本 smoke 不重复执行地图控制面，也不重复执行已由
  `make transactional-outbox-smoke` 和 `make rmf-real-smoke` 验收的 durable
  pause/resume。这里尚未覆盖多实例在线地图 ACK 热切换、`clearInstantActions` 历史清理、broker
  已接收但 PUBACK 响应丢失、PUBACK 后 `PUBLISHED` 落库前 worker 退出等精确故障
  窗口、完整 metrics/alert、生产部署安全和多车 traffic negotiation。
