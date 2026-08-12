# Gazebo 仿真方案

## 1. 目标

第一版必须建设 Gazebo 仿真环境，用于验证调度系统、Open-RMF 集成、VDA5050 Gateway、车辆掉线恢复和任务失败重派。

仿真不是独立 demo，而应尽量走真实系统链路：

```text
Host Interface
   -> Task Orchestrator
   -> Kernel Facade
   -> Open-RMF
   -> VDA5050 Gateway
   -> MQTT
   -> ROS 2 仿真车
   -> Gazebo
```

## 2. 仿真范围

MVP 支持：

- 单场地
- 多楼层逻辑建模
- 20 台仿真车
- 点到点搬运
- 取货、放货、等待动作
- VDA5050 3.0 state/order 模拟
- 车辆掉线
- 任务失败
- 车辆故障
- 拥堵场景

二期支持：

- 50 台车压测
- 100 台车容量测试
- 电梯/门仿真
- 复杂设备动作仿真
- 自动生成任务流

## 3. 仿真车架构

```text
VDA5050 MQTT Client
   |
VDA5050 Order Executor
   |
ROS 2 Navigation Adapter
   |
Gazebo Robot Model
```

第一版实现顺序采用两层拆分：

```text
C++ MockVehicleRuntime
   -> 解析 VDA5050 3.0 order JSON
   -> 按 nodes 顺序生成 VDA5050 state
   -> 驱动 KernelEngine 进度/完成状态测试

ROS 2/Gazebo Adapter
   -> 复用 MockVehicleRuntime 的 order/state 语义
   -> 负责 ROS 2 节点生命周期、Gazebo 位姿推进和故障注入
   -> 负责接入真实 MQTT session
```

这样做可以先验证调度闭环和订单状态机，再把运动学、Gazebo world 和 ROS 2 通信接入进来。

当前 C++ PoC 已提供 `Ros2GazeboMockVehicleAdapter` 边界：

- 输入：Kernel/Gateway 生成的 VDA5050 3.0 order JSON。
- 输出：VDA5050 state `MqttMessage`，topic 为 `vda5050/v3/{manufacturer}/{serialNumber}/state`。
- 输出：ROS pose topic 和 JSON payload，供后续真实 ROS 2 publisher 替换。
- 位姿来源：VDA5050 `nodePosition.x/y/theta`，不在适配层重新发明路径。
- 依赖策略：不直接依赖 ROS 2/Gazebo SDK，保证没有仿真环境时 C++ core 仍可编译测试。

当前 ROS 2 package skeleton：

```text
simulation/ros2_ws/src/amr_mock_vehicle
```

默认 topic 契约：

| Topic | 类型 | 方向 |
| --- | --- | --- |
| `/vda5050/v3/demo/sim_001/order` | `std_msgs/msg/String` | order JSON 输入 |
| `/vda5050/v3/demo/sim_001/state` | `std_msgs/msg/String` | state JSON 输出 |
| `/amr/sim_amr_001/pose` | `geometry_msgs/msg/PoseStamped` | 仿真位姿输出 |
| `/world/mvp_simple/set_pose` | `ros_gz_interfaces/srv/SetEntityPose` | Gazebo model pose 控制 |

当前 MQTT bridge 契约：

| MQTT topic | ROS 2 topic | 方向 |
| --- | --- | --- |
| `vda5050/v3/demo/sim-001/order` | `/vda5050/v3/demo/sim_001/order` | MQTT -> ROS 2 |
| `vda5050/v3/demo/sim-001/state` | `/vda5050/v3/demo/sim_001/state` | ROS 2 -> MQTT |

VDA5050 payload/MQTT 使用原始序列号 `sim-001`；ROS 2 topic 段将不合法的连字符稳定映射为下划线。

当前 Gazebo pose bridge：

```text
amr_mock_vehicle_node
  -> publishes /amr/sim_amr_001/pose
gazebo_pose_bridge_node
  -> subscribes /amr/sim_amr_001/pose
  -> calls /world/mvp_simple/set_pose
ros_gz_bridge parameter_bridge
  -> bridges ROS 2 SetEntityPose service to Gazebo Sim
vda5050_mqtt_bridge_node
  -> subscribes MQTT VDA5050 order topic
  -> publishes ROS 2 order string topic
  -> subscribes ROS 2 state string topic
  -> publishes MQTT VDA5050 state topic
```

仿真车职责：

- 订阅 VDA5050 order。
- 执行 nodes / edges。
- 发布 VDA5050 state。
- 发布 connection。
- 模拟 actionStates。
- 模拟电池变化。
- 根据故障注入进入失败或掉线状态。

## 4. Docker 运行形态

ROS 2/Gazebo 仿真环境通过 Docker Compose profile 启动，形态参考 EMQX：

```bash
make sim-image-build
make sim-up
make sim-shell
make sim-logs
make sim-run-gazebo-world
make sim-down
```

默认 profile：

```text
profile: simulation
service: ros2-gazebo
image: amr-scheduler-ros2-gazebo:latest
base image: osrf/ros:jazzy-simulation
```

设计原则：

- 默认 `docker compose up -d` 不启动仿真，避免本地基础设施启动过重。
- 通过 `SIM_ROS_GAZEBO_BASE_IMAGE` 切换 ROS 2/Gazebo 基础镜像，例如桌面工具需要 `osrf/ros:jazzy-desktop-full`。
- 容器挂载仓库到 `/workspace`，仿真 world/model 产物放在 `simulation/gazebo`。
- 第一版 Linux PoC 使用 host network，降低 ROS 2 DDS discovery 和 Gazebo transport 联调复杂度。
- C++ core 不直接依赖 ROS 2/Gazebo SDK；真实 ROS 2 node 在仿真容器内构建运行。
- 项目镜像预装 colcon、rosdep、ros_gz、Paho MQTT C++ 和 C++ 构建工具，避免每次联调手工安装依赖。

当前最小 Gazebo 资产：

| 资产 | 路径 | 说明 |
| --- | --- | --- |
| world | `simulation/gazebo/worlds/mvp_simple.world.sdf` | 包含地面、站点标记、路径线和两台 AMR |
| model | `simulation/gazebo/models/amr_box_model` | 简化盒式 AMR 模型 |

## 5. 地图生成

离线 Map Compiler 最小版已经从 `examples/maps/mvp-simple-map.json` 确定性输出：

- `rmf-nav-graph.yaml`：RMF traffic graph
- `vda5050-map.json`：显式 node/edge 双向映射
- `ui-map.json`：楼层、点、边和业务位置只读投影
- `gazebo-world.sdf`：站点标记与基础 world
- `manifest.json`：源 SHA、编译参数、计数和各产物 SHA-256

仓库 golden 位于 `examples/maps/compiled/mvp-simple/`。当前 PoC 用
`LOGICAL_FLATTENED_ELEVATION_Y` 将楼层 elevation 平移到单个二维图中，只用于验证
跨楼层拓扑和确定性产物；现有 EasyFullControl adapter 仍读取其独立运行时 graph，
V0.48 已支持在维护窗口选择 active manifest，并让 RMF adapter 在重启/受控滚动
加载时使用同一 RMF/VDA mapping；Gazebo 产物也纳入 strict bundle 校验。当前仍不会
在线热重载 Gazebo world，也没有多实例 ACK 切换或真实 lift session/supervisor。

统一地图模型中需要标记：

- 起始停车点
- 可生成任务的取货点
- 可生成任务的放货点
- 拥堵测试区域
- 窄通道
- 交叉口
- 单向环线

格式、CLI 和版本生命周期详见 `docs/21-map-compiler.md`。

## 6. 任务流生成

Simulation Center 应支持生成任务流：

```json
{
  "scenarioName": "mvp-20-vehicles-300-orders-per-hour",
  "vehicleCount": 20,
  "durationMinutes": 60,
  "ordersPerHour": 300,
  "pickupLocations": ["PICK-01", "PICK-02"],
  "dropoffLocations": ["DROP-01", "DROP-02"],
  "priorityDistribution": {
    "normal": 0.8,
    "high": 0.15,
    "urgent": 0.05
  }
}
```

任务生成模式：

- 固定频率
- 泊松分布
- 波峰波谷
- 高优先级插单
- 单点热点
- 多楼层混合

## 7. 故障注入

### 7.1 车辆掉线

参数：

- vehicleId
- offlineAt
- durationSeconds
- reconnectMode

模式：

- 完全停止 state 上报。
- connection 上报 offline。
- MQTT 断连。
- 重连后位置发生偏移。

### 7.2 任务失败

故障类型：

- PICK_FAILED
- DROP_FAILED
- ACTION_TIMEOUT
- PATH_BLOCKED
- VEHICLE_ERROR
- BATTERY_LOW

### 7.3 拥堵和阻塞

故障类型：

- 单车停在交叉口
- 窄通道阻塞
- 目标点占用
- 多车同时抢占热点区域

## 8. 指标采集

Simulation Center 需要采集：

- 订单总数
- 完成订单数
- 失败订单数
- 平均完成时间
- P95 完成时间
- 平均等待时间
- 车辆利用率
- 空驶距离
- 拥堵次数
- 死锁次数
- 重派次数
- 掉线恢复成功率
- 人工介入次数

## 9. MVP 压测场景

### 场景 A：基础吞吐

- 20 台车
- 300 单/小时
- 单楼层
- 无故障

验收：

- 订单完成率大于 98%。
- 无系统级死锁。
- 普通任务分配 P95 小于 3 秒。

### 场景 B：多楼层

- 20 台车
- 200 单/小时
- 多楼层逻辑路径
- 电梯 API 使用 mock

验收：

- 多楼层任务可完成。
- 电梯资源 mock 可预约和释放。

### 场景 C：车辆掉线

- 20 台车
- 每 10 分钟随机 1 台车掉线
- 掉线 30 秒后恢复

验收：

- 可恢复掉线自动对账成功率大于 95%。
- 不可确认状态进入 MANUAL_REQUIRED。

### 场景 D：任务失败重派

- 20 台车
- 随机 2% 任务失败

验收：

- 可重派任务在 5 秒内进入 RECOVERING。
- 成功重派后订单最终完成。

## 10. 仿真与真实系统一致性

仿真车和真实车应共享：

- VDA5050 Gateway
- MQTT topic 结构
- order/state 解析逻辑
- C++ MockVehicleRuntime 中的节点推进语义
- 地图 node/edge ID
- 订单状态机
- 异常恢复流程

允许不同：

- 车辆运动控制
- Gazebo 物理模型
- 传感器模拟
- 设备 Adapter mock

## 11. MVP 验收

- 可一键启动 Gazebo 仿真环境。
- 可生成 20 台仿真车。
- 可通过 Host Interface 创建任务。
- 任务通过完整链路下发到仿真车。
- 可注入车辆掉线。
- 可注入任务失败。
- 可输出压测报告。
