---
name: xt-ai-world-intelligence
description: 设计或实现 AI 对三维世界的感知、实体 grounding、语义/空间推理、任务规划、工具调用、权限控制与执行回滚时使用。
---
# AI World Intelligence（规划型规范）

> 规划提案。现有 NavMesh、Behavior Tree、Boids 等传统游戏 AI 不等于完整 World Intelligence。

## 分层职责
World Model 提供可查询状态；Perception 产生观测；Grounding 将感知绑定到稳定身份并保留置信度；Reasoning 进行语义/空间/时间推理；Planning 生成步骤；Tools 通过受控 API 操作；Safety 管权限、审批、审计、回滚和速率限制。

## Agent 不变量
- 不得直接写 ECS 内存、组件存储或 Renderer 内部状态。
- 所有写操作经 World Command API。
- 命令包含对象、动作、参数、前置条件、发起者和幂等键。
- 执行前校验权限、状态版本和物理/业务约束。
- 高风险现实控制默认需要人工确认。
- 预测必须标注预测，不伪装成观测。
- 工具调用可审计；失败返回结构化错误。
- 支持事务、补偿操作或明确标注不可逆。

## 概念接口（非既有 API）
QueryWorld、ObserveWorld、ExplainState、PlanAction、ValidateCommand、ExecuteCommand、Undo/Compensate。

## 传统 AI 复用
NavMesh、A*、RVO、Behavior Tree、Boids 和动画系统作为可调用能力保留。低延迟/安全控制优先确定性算法，不为引入 LLM 而删除传统算法。

## 最小垂直切片
先做只读 Agent：查询实体与关系，回答对象是什么/在哪里/状态如何；每个结论附来源、时间和置信度；不确定时承认未知；禁止写世界。第二阶段再做 Plan→Validate→Approve→Execute。

## 验收
结论可追溯；grounding 有置信度/拒答策略；无权限命令被拒绝；过期状态可识别；重复命令无重复副作用；模型不可用不影响核心模拟；工具不能绕过物理约束。
