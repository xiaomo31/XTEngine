---
name: xt-gameplay-xtscript
description: 开发 sunset_harbor 玩法、XTScript、Prefab、ECS 反射、任务/对话、存档、流式玩法接入或 C++ 热重载模块时使用。
---
# Gameplay、XTScript 与 Prefab

## 改动前
先读 `references/xtscript-syntax.md` 与 `references/prefab-schema.md`。若内容未填充或过期，检查 `engine/source/script/`、`ecs/`、`assets/`、`gameplay/` 和现有游戏资产。禁止根据其他引擎语法臆造。

## 边界与兼容
- 通过当前正式游戏入口和公开 API 接入。
- 资产路径遵循实际 VFS 契约，不硬编码绝对路径。
- 组件字段变更检查反射、序列化、Prefab、存档和流式加载。
- 热重载模块不得依赖重载后失效的静态状态/裸指针；明确状态所有权与恢复策略。
- 中文文本使用 UTF-8，布局适配分辨率和字体回退。
- 明确新旧 Schema 兼容、默认值、未知字段、往返测试和卸载行为。

## 验证
至少 `make ci`；修改玩法、脚本绑定、反射、Prefab 或存档结构时执行相关测试与游戏冒烟；涉及资产分发时调用 `xt-cook-package`。参考文档只允许从真实源码/样例/测试提取，并标注证据来源。
