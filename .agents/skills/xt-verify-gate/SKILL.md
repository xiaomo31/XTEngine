---
name: xt-verify-gate
description: 功能完成、Bug 修复、构建系统调整、提交或发布前，选择验证级别并如实汇报时使用。
---
# 分级验证与交付门禁

## Level 1：快速静态验证
- C++/架构：`make ci`
- Shader：`make shaders` 后 `make ci`
- 资源包：对应 xtcook verify
- Agent 规则：检查 Markdown、路径、触发条件和命令准确性

## Level 2：相关测试
运行受影响模块测试，记录测试名、命令/退出码、通过/失败/跳过数量和日志。

## Level 3：完整回归
项目文档提及 `make USE_GLFW=1 test`。执行前先检查 Makefile 实际包含的步骤；不得仅凭本 Skill 声称必然执行 44 套测试。

## Level 4：构建与平台
修改 CMake/Makefile/宏/源文件清单时执行适用的 CMake Preset、构建和 CTest；平台改动须在目标设备验证。

## 禁止事项
不得删测、放宽断言、隐藏警告、虚报测试或将桌面模拟说成 Android 真机验证。清理前确认目标影响。

## 强制报告
变更摘要；精确命令与退出状态；通过/失败/跳过；OS/GPU/驱动/设备；未覆盖项；剩余风险。
