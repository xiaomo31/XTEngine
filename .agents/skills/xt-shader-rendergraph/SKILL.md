---
name: xt-shader-rendergraph
description: 修改 RHI、Renderer、RenderGraph、GPU 资源/同步、GLSL、可见性缓冲或 GPU-driven 渲染时使用。
---
# XTEngine 着色器与渲染管线

## 改动前
查阅当前 RHI/RA 文档、受影响 Pass、资源声明、Descriptor、RHI 后端和测试；核实 Vulkan 版本、扩展、设备能力及生成文件流程。

## RHI / RenderGraph
- Pass 明确声明资源读写、阶段、访问类型和生命周期。
- 屏障从资源依赖推导；不得用全局等待掩盖错误。
- 资源别名须证明生命周期不重叠。
- 异步计算须有队列同步和性能证据。
- 主要 Pass 接入 GPU 统计和适用调试视图。
- 修改公共 RHI 契约时检查全部实际后端（当前规则提及 Null 与 Vulkan，以源码为准）。

## Shader / 布局
- 只修改 Shader 源文件，生成文件由项目流程维护。
- 核对 C++/GLSL 字段偏移、大小、对齐、数组步长和矩阵布局，使用 static_assert 或等效测试。
- RayQuery/光追等可选能力须有设备检测和回退。
- 避免未初始化变量、越界和设备特定假设。移动 GPU 限制以规范和实测为准。

## 验证
Shader 修改执行 `make shaders`、`make ci`；Pass/Descriptor/屏障/RHI 修改运行受影响测试及可用 Vulkan 验证层。Lavapipe 不能替代移动 GPU 真机测试。报告设备、驱动、命令、结果和未覆盖硬件。
