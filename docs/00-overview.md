# AMR 调度系统需求总览

## 1. 产品定位

本系统是一套面向混合工业场景的 AMR 调度系统。工程形态参考 openTCS，调度与交通协同能力基于 Open-RMF，车辆通信协议只支持 VDA5050 3.0，车端和仿真侧基于 ROS 2，第一版需要支持 Gazebo 仿真。

系统目标不是简单封装 Open-RMF，也不是照搬 openTCS，而是形成一套可产品化的 FMS：

- 业务系统通过标准 Host Interface 下发搬运单。
- 系统内部进行任务编排、车辆匹配、任务分配和异常恢复。
- Open-RMF 负责任务分配、交通协同、多楼层路径和共享资源协调。
- VDA5050 3.0 Gateway 负责与 AMR 通信，下发节点、边和动作。
- Map Studio 目标是提供类似 openTCS Model Editor 的地图编辑和管理能力；当前
  V0.54 已完成 compiler、维护窗口 runtime activation、ACTIVE 只读视图、
  source-first 结构化/图形化编辑、P5A-D1 持久化草稿和 P5A-D2 显式编译。P5A-D1 通过独立 C++
  authoring service，只允许当前 valid 且经浏览器 SHA-256 复核的服务端 canonical
  保存为不可变 `DRAFT`；PostgreSQL 保留 exact canonical bytes，前端支持 Site 目录、
  Save 和经双重 identity 复核后的 source reopen。P5A-D2 从数据库 exact canonical
  source 同步生成 server-owned 五产物，原子写目录成功后才把 `DRAFT` 转为
  `VALIDATED`；失败保留可重试 DRAFT，不向客户端泄露绝对 URI。P5A-E 又完成
  source/manifest-fenced strict candidate UI-map、ACTIVE impact 与 confirmed catalog
  publish；repository CAS 归档旧 PUBLISHED，但 receipt 固定 `runtimeChanged=false`。
  维护窗口 Activate、durable publication audit/RBAC 和在线 rollout 继续作为独立后续阶段。
- Operations Desk 提供类似 openTCS Operations Desk 的监控和人工干预能力。

## 2. 目标场景

系统面向混合场景，包含仓储、产线、楼宇和设备协同搬运。主要任务包括：

- 取货、放货
- 多楼层搬运
- 设备对接
- 等待
- 扫码
- 称重
- 叫梯
- 开门
- 与 PLC、立库、输送线、机械臂、呼叫终端等系统协同

第一版只预留设备 Adapter API，电梯、门、PLC 等具体协议后续实现。

## 3. 规模目标

| 阶段 | 车辆规模 | 峰值任务量 | 说明 |
| --- | ---: | ---: | --- |
| MVP / 一期 | 20 台 | 约 300 单/小时 | 每车每小时 15 单 |
| 二期 / 扩展 | 50 台 | 约 750 单/小时 | 引入拥堵治理和分区调度 |
| 远期 | 100 台 | 约 1500 单/小时 | 需要仿真压测、分区调度、死锁治理 |

## 4. 总体架构

```text
WMS / MES / ERP / PLC / 立库 / 输送线 / 呼叫终端
        |
Host Interface API
        |
Task Orchestrator
        |
Kernel Facade
        |
Open-RMF Runtime
  - Task Dispatcher
  - Traffic Schedule
  - Fleet Adapter
  - Door / Lift / Workcell Adapter
        |
VDA5050 3.0 Fleet Gateway
        |
MQTT
        |
AMR / ROS 2 / Gazebo 仿真车
```

## 5. 核心设计原则

### 5.1 业务主控不直接依赖 RMF

WMS、MES、ERP 和现场终端只调用系统自定义 Host Interface。Open-RMF 被封装在 Kernel Facade 之后，避免上游系统直接耦合 ROS 2、RMF 消息、RMF task 类型或 RMF 地图格式。

### 5.2 统一地图模型是主模型

系统应维护自己的统一地图模型，再由 Map Compiler 编译为：

- Open-RMF traffic graph / building map
- VDA5050 node / edge / action 映射
- Operations Desk 可视化地图
- Gazebo 仿真地图

地图主模型不能直接绑定 RMF 格式，也不能直接绑定某个车厂地图格式。

### 5.3 VDA5050 3.0 是唯一车辆协议

第一版只支持 VDA5050 3.0。车辆允许分段释放路径，因此系统需要支持局部路径下发、路径追加、路径取消、路径对账和状态恢复。

### 5.4 异常恢复优先级高于全局最优

第一版重点保障任务失败重派和车辆掉线恢复，要求达到秒级响应。高密度全局最优、复杂波次和吞吐极限优化放到二期。

### 5.5 仿真从第一版开始建设

第一版必须支持 Gazebo 仿真。仿真能力不只是演示用途，还要用于：

- 地图校验
- 调度策略验证
- 多车冲突压测
- 掉线恢复测试
- 任务失败重派测试
- 百车扩展前的容量评估

## 6. 模块清单

| 模块 | 职责 |
| --- | --- |
| Kernel Facade | 调度主控、RMF 封装、订单状态机、事件总线、异常恢复 |
| Task Orchestrator | 搬运单解析、动作序列编排、优先级、插单、取消、重派 |
| Open-RMF Runtime | 任务分配、交通协同、多楼层路径、共享资源调度 |
| VDA5050 Gateway | MQTT 通信、order 下发、state 接收、分段路径释放 |
| Map Studio | 拓扑地图编辑、SLAM 背景导入、版本管理、在线改图 |
| Map Compiler | 地图编译、格式转换、校验、发布 |
| Operations Desk | 监控、告警、任务干预、车辆干预、交通状态展示 |
| Host Interface | WMS/MES/ERP/呼叫终端接口、状态回调 |
| Device Adapter API | 电梯、门、PLC、立库、输送线、机械臂等设备预留接口 |
| Simulation Center | Gazebo 场景、仿真车辆、故障注入、压测 |

## 7. MVP 范围

MVP 必须包含：

- 20 台车规模
- VDA5050 3.0 over MQTT
- ROS 2 / Gazebo 仿真接入
- 多楼层拓扑地图
- SLAM 地图背景导入
- 地图编辑、校验、发布、回滚
- RMF 任务分配和交通协同
- 分段路径释放
- WMS/MES 搬运单接口
- 状态回调
- 任务优先级
- 插单、取消、重派、暂停、恢复
- 人工放行
- 车辆掉线恢复
- 任务失败重派
- 电梯、门、PLC 预留 Adapter API

MVP 暂不要求：

- 复杂波次优化
- 多租户 SaaS
- 全自动在线改图
- 多协议车辆接入
- 车端遥控驾驶
- 100 台高密度全局最优调度

## 8. 后续阶段

### 二期

- 拥堵感知调度
- 交叉口预约
- 窄通道互斥
- 巷道会车控制
- 单向环线优化
- 停车位分配
- 空车 reposition
- 充电调度
- 分区调度

### 三期

- 100 台车容量验证
- 大规模仿真压测
- 死锁预测和自动恢复
- 多场地管理
- 多项目配置模板
- 调度策略插件化
- 设备协议适配库
