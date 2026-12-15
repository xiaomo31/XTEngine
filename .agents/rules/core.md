---
trigger: always_on
description: XTEngine 全局工程原则、事实来源、架构红线与专项 Skill 路由
---

# XTEngine 核心规则

## 1. 事实来源
优先级：当前源码与构建配置 → 自动化测试及真实执行结果 → 当前设计文档 → README/路线图/注释 → Agent 推断。
- 不得仅凭目录、类名或 README 声称功能已实现。
- 区分源码存在、可编译、测试通过、目标平台验证、生产验证。
- 未执行命令不得报告为已执行；未覆盖平台必须说明。
- 源码与文档冲突时，定位并报告冲突，不自行编造结论。
- 不得将规划中的 World Model、AI Intelligence、数字孪生描述为现有功能。

## 2. 仓库地图（以实际仓库为准）
- `engine/source/`：C++20 引擎本体。
- `engine/shaders/`：GLSL 源文件。
- `engine/docs/`：架构、平台、RHI 与渲染文档。
- `engine/tests/`：测试代码。
- `engine/scripts/`、`engine/tools/`：工程脚本与工具。
- `games/sunset_harbor/`：游戏项目。
- `build/`、`dist/`：构建缓存与分发产物。
目录不符时以实际仓库为准并报告。

## 3. 架构原则
- 保持模块依赖方向清晰，禁止未经论证的反向依赖和循环依赖。
- 平台原生 API 封装在对应实现边界内。
- 引擎与游戏保持清晰接入边界。
- 资产 URI 遵循当前 VFS 契约，修改前核实实际 scheme。
- 不得通过放宽 CI、删除测试或屏蔽警告掩盖问题。
- 不得用全管线 GPU 等待掩盖资源生命周期或屏障错误；特殊场景须说明并验证。
- 外部依赖逐项评估许可证、体积、维护、平台支持、性能和替代方案；零重型依赖不等于拒绝所有成熟库。

## 4. 变更流程
确认目标与验收 → 阅读源码/文档/构建/测试 → 分析调用方、所有权、线程和 GPU 生命周期 → 最小修改 → 匹配验证 → 检查 diff/status → 如实汇报。

## 5. Skill 路由
- 跨模块接口/依赖/CI：`xt-arch-guard`
- RHI/Renderer/RenderGraph/GLSL：`xt-shader-rendergraph`
- 玩法/XTScript/Prefab/热重载：`xt-gameplay-xtscript`
- 资源合包与平台发布：`xt-cook-package`
- 测试与交付验收：`xt-verify-gate`
- 世界身份/语义/时空/来源模型：`xt-world-model`
- AI 感知/推理/规划/工具与安全：`xt-ai-world-intelligence`
- 现实数据接入与数字孪生：`xt-digital-twin`

## 6. 规划型模块
后三个 Skill 是目标设计规范，不代表已有实现。模块落地前先产出设计、接口草案、迁移路径和验收测试；未经批准不得批量创建空壳模块。
