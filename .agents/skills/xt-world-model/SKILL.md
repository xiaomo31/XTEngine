---
name: xt-world-model
description: 设计或实现稳定身份、语义 Schema、实体关系、空间/时间状态、数据来源、世界快照、查询与事件历史时使用。
---
# World Model（规划型规范）

> 规划提案，不代表当前仓库已有实现。

## 职责边界
World Model 是游戏、AI、数字孪生和工具共享的世界描述层，不取代 ECS 或 Renderer。ECS 管高频实时状态与模拟；World Model 管稳定身份、类型语义、关系、时空上下文和来源；Renderer 负责可视化；AI 查询并提出受控命令；Connector 映射外部数据。

## 设计前必须回答
World/Scene/ECS World 边界；稳定 UUID 与运行时 Entity 映射；Schema 版本化；关系存储与查询成本；坐标系/单位/原点；模拟时间/墙钟/采样/事件时间；观测/仿真/预测区分；来源/置信度传播；快照/事件回放一致性；线程安全与事务边界。

## 建议概念（非既有 API）
WorldIdentity、EntityBinding、SemanticType、PropertySchema、Relation、SpatialFrame、TemporalStamp、Observation、StateEstimate、Provenance、WorldSnapshot、WorldEvent。

## 不变量
运行时 EntityId 不等于跨会话身份；不同时间域不可直接比较；不同坐标系不可直接相加；观测/模拟/预测/控制目标必须区分；来源信息不得静默丢失；无限历史不得塞进高频 ECS 组件；对外查询不得暴露内部可变裸指针。

## 最小垂直切片
先做稳定 UUID↔ECS 映射、简单 Schema、带来源/时间戳观测、查询 API、序列化往返测试。随后再做关系图、空间索引、事件日志和快照迁移。

## 验收
保存加载身份稳定；销毁重建不误复用；Schema 迁移有测试；坐标/单位错误可检测；观测与预测可区分；快照恢复查询一致；不依赖 Renderer 可创建/查询/保存/恢复 World。
