# RHI v1.1 与渲染/窗口平台参考实现（Null / Vulkan 1.3 / RenderGraph / GPU-Driven / WSI 平台层）

依据《Rhi 设计文档.md》、《图形API 设计文档.md》与《窗口系统 设计文档.md》实现的现代 C++20 跨平台渲染硬件接口（RHI）、高层声明式帧图（`RenderGraph`）、GPU 驱动间接渲染（`IndirectDrawDispatcher`）与游戏引擎窗口/输入/显示/电源平台层套件。

## 目录结构

- `rhi/core/`：句柄、错误码、基础枚举、`Caps` 完整性校验、`FormatInfo`、全量描述结构、纯虚接口定义，以及持久化命令上下文 `CommandContext`、阶段拆分描述符缓存 `DescriptorCache` 与多队列水位安全资源池 `ResourcePool`（仅依赖 C++20 标准库，零原生 API 泄漏）
- `rhi/backends/device_factory.cpp`：后端路由分发（`Null` / `Vulkan` / `Auto`）
- `rhi/backends/null/`：完整覆盖 M1～M9 及主/次级命令缓冲（`Primary` / `Secondary`）契约的 Null 契约验证后端（含 `NullSwapChain`）
- `rhi/backends/vulkan/`：完整覆盖 M1～M9 全量高阶特性的真实 Vulkan 1.2/1.3/1.4 后端（支持 `VK_KHR_surface` / `VK_KHR_swapchain`、`VulkanSwapChain`、Timeline Semaphore、`vkQueueSubmit2`、批合并 `vkCmdPipelineBarrier2`、Dynamic Rendering、`Secondary` 录制汇入、`VkDescriptorPool` 多池轮转、M8 `VulkanBindlessHeap`（`VK_EXT_descriptor_indexing` + `VK_EXT_robustness2` `nullDescriptor`）、M9 光线追踪（`VK_KHR_acceleration_structure` 构建/在线更新/压缩、`VK_KHR_ray_tracing_pipeline` + `ShaderBindingTable` 局部记录更新、`VK_KHR_ray_query`）、M9 `VK_EXT_mesh_shader`（Task/Mesh 阶段与间接分发）、轻量 SPIR-V 二进制反射、后台线程异步管线编译 `CreatePipelineAsync`、`VK_EXT_custom_border_color`、`VK_EXT_vertex_attribute_divisor`、`VK_KHR_depth_stencil_resolve`、多计数器 `PipelineStatistics` 查询，以及 `VK_LAYER_KHRONOS_validation` + `VK_EXT_debug_utils` 调试诊断桥接）
- `rhi/platform/`：受控平台层（`window_host` 窗口模式/HiDPI/最小化/Headless 兜底、`vulkan_wsi` 表面桥接、`display_manager` 多显示器与毫赫兹刷新率/HDR 枚举、`input_system` 单调时间戳输入/Raw Mouse/Pointer Lock/失焦解锁/独立手柄、`text_clipboard` UTF-8 剪贴板/CJK IME 隔离/文件拖放、`power_present` RAII 防屏保休眠与直出检测）
- `renderer/`：零原生类型、帧内零 `WaitIdle` 的高层渲染模块：
  - `renderer/minimal_renderer.{h,cpp}`：最小绘制闭环
  - `renderer/scene_renderer.{h,cpp}`：新一代多通道端到端场景渲染器（串联 `DepthPrepass` + `R-01` 异步 Compute 视锥剔除重叠 + Early-Z `OpaqueScenePass` 多线程 `Secondary` 录制 + ACES `PostProcessToneMap` + 自绘 `DebugHudOverlay`）
  - `renderer/graph/render_graph.{h,cpp}`：声明式 `RenderGraph`（DAG 队列感知拓扑排序、`R-01` Async Compute 细粒度重叠与精确跨队列栅栏、死通道剔除、外部资源/`SwapChain` 闭合、`TransientResourcePool` 内存别名、多线程并行录制）
  - `renderer/passes/gpu_driven_culler.{h,cpp}`：GPU-Driven Compute 视锥剔除 + `DrawIndexedIndirect` 调度器（含 `Caps` 驱动的确定性 CPU 视锥剔除回退路径）
  - `renderer/passes/debug_hud_pass.{h,cpp}`：程序化 5x7 ASCII/CJK 标记字库与 Alpha 混合自绘调试统计 / IME 预编辑文本框叠加通道
  - `renderer/scene/fps_camera.{h,cpp}`：平台无关 3D FPS 漫游相机、`[0, 1]` 深度透视矩阵与 Gribb-Hartmann 世界视锥平面提取
- `examples/window_app/main.cpp`：端到端场景窗口主循环示例（串联 `WindowHost`、`DisplayManager`、`InputController`/`GamepadSubsystem` FPS 漫游、`TextAndClipboardService` 自绘 IME 叠加、`PlatformPowerAndPresent` 与 `SceneRenderer`）
- `scripts/ci_check.py`：`T-01` 原生类型与 `WaitIdle` CI 静态契约扫描脚本
- `tests/`：
  - `test_m1_core_device` / `test_m2_m3_barriers_transfer` / `test_m4_m7_pipeline_query_lost` / `test_m8_m9_bindless_transient_rt`：RHI 核心契约套件
  - `test_vulkan_backend`：真实 Vulkan 后端 M1～M9 全量端到端测试（开启 `VK_LAYER_KHRONOS_validation` 零报错验证 SPIR-V 反射、异步 PSO、属性除数、MSAA 深度解析、管线统计、自定义边界色、Bindless 四表动态索引与 `nullDescriptor`、Task+Mesh 着色器、BLAS 压缩 + TLAS 更新 + `RayTracingPipeline`/SBT + `RayQuery`）
  - `test_graphics_architecture`：《图形API 设计文档》M1～M5 全契约与真实 Vulkan 多线程 Secondary / RenderGraph / GPU-Driven 端到端测试
  - `test_window_platform`：《窗口系统 设计文档》M1～M5 全契约自动化测试
  - `test_scene_renderer`：`SceneRenderer` 端到端集成测试（验证 `R-01` Async Compute 重叠、`FpsCamera` 视锥裁剪、真实 Vulkan GPU-Driven + 多线程 Secondary 与 CPU 回退逐字节像素一致、自绘 HUD/IME 叠加、稳态 100% 池/缓存命中率及 `Caps` 回退）

## 构建与运行

默认构建并运行全部契约测试、真实 Vulkan 测试与 `window_app`：

```bash
make test
```

在已安装 GLFW 或 SDL2 开发库的桌面环境中开启原生窗口模式：

```bash
make USE_GLFW=1 all && ./build/window_app
# 或
make USE_SDL2=1 all && ./build/window_app
```

使用 CMake（自动探测本机 GLFW / SDL2）：

```bash
cmake -B build && cmake --build build && ctest --test-dir build --output-on-failure
./build/window_app
```
