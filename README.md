# RHI v1.3 与渲染/窗口平台参考实现（Null / Vulkan 1.4 / RenderGraph / Bindless PBR / RayQuery / Meshlet / WSI 平台层）

依据 [docs/README.md](docs/README.md) 索引下的 [RHI设计文档.md](docs/RHI设计文档.md)、[渲染架构设计文档.md](docs/渲染架构设计文档.md) 与 [平台与窗口设计文档.md](docs/平台与窗口设计文档.md) 实现的现代 C++20 跨平台渲染硬件接口（RHI）、高层声明式帧图（`RenderGraph`）、GPU 驱动间接/Meshlet 渲染与游戏引擎窗口/输入/显示/电源平台层套件。

## 目录结构

- `docs/`：设计文档总览（[docs/README.md](docs/README.md)）及三篇按层拆分的设计文档
- `rhi/core/`：句柄、错误码、基础枚举、`Caps` 完整性校验、`FormatInfo`、全量描述结构、纯虚接口定义，以及持久化命令上下文 `CommandContext`、阶段拆分描述符缓存 `DescriptorCache` 与多队列水位安全资源池 `ResourcePool`（仅依赖 C++20 标准库，零原生 API 泄漏）
- `rhi/backends/device_factory.cpp`：后端路由分发（`Null` / `Vulkan` / `Auto`）
- `rhi/backends/null/`：完整覆盖 M1～M9 及主/次级命令缓冲（`Primary` / `Secondary`）契约的 Null 契约验证后端（含 `NullSwapChain`）
- `rhi/backends/vulkan/`：完整覆盖 M1～M9 全量高阶特性的真实 Vulkan 1.2/1.3/1.4 后端（支持 `VK_KHR_surface` / `VK_KHR_swapchain`、`VulkanSwapChain`、Timeline Semaphore、`vkQueueSubmit2`、批合并 `vkCmdPipelineBarrier2`、Dynamic Rendering、`Secondary` 录制汇入、`VkDescriptorPool` 多池轮转、M8 `VulkanBindlessHeap`（`VK_EXT_descriptor_indexing` + `VK_EXT_robustness2` `nullDescriptor`）、M9 光线追踪（`VK_KHR_acceleration_structure` 构建/在线更新/压缩、`VK_KHR_ray_tracing_pipeline` + `ShaderBindingTable` 局部记录更新、`VK_KHR_ray_query`）、M9 `VK_EXT_mesh_shader`（Task/Mesh 阶段与间接分发）、轻量 SPIR-V 二进制反射、后台线程异步管线编译 `CreatePipelineAsync`、`VK_EXT_custom_border_color`、`VK_EXT_vertex_attribute_divisor`、`VK_KHR_depth_stencil_resolve`、多计数器 `PipelineStatistics` 查询，以及 `VK_LAYER_KHRONOS_validation` + `VK_EXT_debug_utils` 调试诊断桥接）
- `rhi/platform/`：受控平台层（`window_host` 窗口模式/HiDPI/最小化/Headless 兜底、`vulkan_wsi` 表面桥接、`display_manager` 多显示器与毫赫兹刷新率/HDR 枚举、`input_system` 单调时间戳输入/Raw Mouse/Pointer Lock/失焦解锁/独立手柄、`text_clipboard` UTF-8 剪贴板/CJK IME 隔离/文件拖放、`power_present` RAII 防屏保休眠与直出检测）
- `shaders/` & `scripts/compile_shaders.py`：13 份独立 GLSL 450/460 源码（DepthPrepass、SceneLit、PostTonemap、HighEnd Bindless/Fallback PBR、RayQuery 阴影/AO、Meshlet PrepareIndirect/Task/DepthMesh/LitMesh）与离线构建/校验管线（`glslangValidator` + `spirv-val` 自动生成 `renderer/generated/compiled_shaders.h`，并在 `make ci` 校验源码与产物 SHA-256 一致性）
- `assets/models/pbr_showcase.glb` & `scripts/generate_sample_gltf.py`：内置标准 glTF 2.0 / GLB v2 多材质 PBR 展示模型（4 独立图元、888 三角形、8 张嵌入式 PNG 纹理）
- `renderer/`：零原生类型、帧内零 `WaitIdle` 的高层渲染模块：
  - `renderer/minimal_renderer.{h,cpp}`：最小绘制闭环
  - `renderer/assets/meshlet_builder.{h,cpp}`：贪心空间 + 顶点共享 + 法线对齐 Meshlet 切分器（≤64 顶点 / ≤64 三角形，计算每簇局部保守包围球与精确法线锥背面剔除参数）
  - `renderer/assets/gltf_loader.{h,cpp}`：零外部依赖 glTF 2.0 / GLB 资产加载器与内置图像解码器（JSON、Base64、外部 `.bin`、GLB v2、节点层级 TRS/矩阵变换、缺失法线/UV 自动补齐、完整 RFC 1951 Inflate PNG / BMP / PPM 解码）
  - `renderer/scene_renderer.{h,cpp}`：新一代高阶多通道端到端场景渲染器（支持内置程序化场景与真实 glTF 2.0 / GLB 模型，串联 `DepthPrepass`、逐图元 BLAS + 动态 TLAS 构建/更新、`R-01` 异步 Compute 视锥剔除/Meshlet 间接参数生成重叠、`RayQueryShadowPass` 光追阴影与接触 AO、Bindless 多材质 GGX 微表面 PBR `OpaqueScenePass` 多线程 `Secondary` 录制、ACES `PostProcessToneMap` 与自绘 `DebugHudOverlay`，并支持按 `Caps` 自动优雅降级）
  - `renderer/graph/render_graph.{h,cpp}`：声明式 `RenderGraph`（支持纹理/缓冲/`AccelerationStructure` 外部导入与 `BindlessHeap` 帧级注入、DAG 队列感知拓扑排序、`R-01` Async Compute 细粒度重叠与精确跨队列栅栏、WAW 强屏障、死通道剔除、外部资源/`SwapChain` 闭合、`TransientResourcePool` 内存别名、多线程并行录制）
  - `renderer/passes/gpu_driven_culler.{h,cpp}`：GPU-Driven Compute 视锥剔除 + `DrawIndexedIndirect` 调度器（含 `Caps` 驱动的确定性 CPU 视锥剔除回退路径）
  - `renderer/passes/meshlet_pass.{h,cpp}`：`R-03` 数据驱动 Task + Mesh Shader 两级 GPU-Driven 剔除与渲染一体化通道（Async Compute 粗粒度分片剔除产出 `DispatchMeshIndirect` + Task 32 线程逐实例/逐 Meshlet 包围球视锥剔除与法线锥背面剔除 + Mesh 64 线程从 SSBO 读取真实 Meshlet 顶点与打包三角形输出几何）
  - `renderer/passes/debug_hud_pass.{h,cpp}`：程序化 5x7 ASCII/CJK 标记字库与 Alpha 混合自绘调试统计 / 高阶特性指示（`BL` / `RT-SHD` / `MESH`）/ IME 预编辑文本框叠加通道
  - `renderer/scene/fps_camera.{h,cpp}`：平台无关 3D FPS 漫游相机、`[0, 1]` 深度透视/逆透视矩阵与 Gribb-Hartmann 世界视锥平面提取
- `examples/window_app/main.cpp`：端到端高阶场景窗口主循环示例（默认启用 `SceneRendererConfig::HighEnd()`，支持 `--gltf <path>` 加载任意 `.glb`/`.gltf` 模型与运行时 `1`/`2`/`3` 热键动态切换 Bindless / 光追阴影 / Meshlet 管线，串联 `WindowHost`、`DisplayManager`、`InputController`/`GamepadSubsystem`、`TextAndClipboardService` 与 `PlatformPowerAndPresent`）
- `scripts/ci_check.py`：`T-01` 原生类型与 `WaitIdle` CI 静态契约扫描脚本
- `tests/`：
  - `test_m1_core_device` / `test_m2_m3_barriers_transfer` / `test_m4_m7_pipeline_query_lost` / `test_m8_m9_bindless_transient_rt`：RHI 核心契约套件
  - `test_vulkan_backend`：真实 Vulkan 后端 M1～M9 全量端到端测试（开启 `VK_LAYER_KHRONOS_validation` 零报错验证 SPIR-V 反射、异步 PSO、属性除数、MSAA 深度解析、管线统计、自定义边界色、Bindless 四表动态索引与 `nullDescriptor`、Task+Mesh 着色器、BLAS 压缩 + TLAS 更新 + `RayTracingPipeline`/SBT + `RayQuery`）
  - `test_graphics_architecture`：《渲染架构设计文档》M1～M5 全契约与真实 Vulkan 多线程 Secondary / RenderGraph / GPU-Driven 端到端测试
  - `test_window_platform`：《平台与窗口设计文档》M1～M5 全契约自动化测试
  - `test_scene_renderer`：`SceneRenderer` 与 `RenderGraph` 端到端集成测试（覆盖 `R-01` Async Compute 重叠、`RenderGraph` `AccelerationStructure` 依赖屏障与跨队列同步、真实 Vulkan `VK_LAYER_KHRONOS_validation` 零报错下的 Bindless 多材质 GGX PBR + 动态 TLAS `RayQuery` 阴影/AO + `R-03` Task/Meshlet 与 Vertex 管线像素级一致性、稳态 100% 池/缓存命中率及受限 `Caps` 自动降级）
  - `test_asset_pipeline`：着色器编译产物、Meshlet 切分完整性（含 768 面高密度球体与法线锥校验）、glTF 2.0/GLB 与内置 PNG/BMP/PPM 图像解码，以及真实 Vulkan 下 `assets/models/pbr_showcase.glb` 的 Bindless PBR + 逐图元 BLAS/TLAS `RayQuery` 阴影 + 多簇 Task/Meshlet 像素级一致端到端测试

## 构建与运行

默认构建并运行全部契约测试、真实 Vulkan 测试与 `window_app`：

```bash
make test
```

重新编译并校验全部 `shaders/` 下的 GLSL 着色器（需安装 `glslangValidator` 与 `spirv-val`）：

```bash
make shaders
```

以自定义 glTF / GLB 模型运行 `window_app`（在已安装 GLFW 或 SDL2 开发库的桌面环境中可叠加 `USE_GLFW=1` 或 `USE_SDL2=1` 开启原生窗口）：

```bash
./build/window_app --gltf assets/models/pbr_showcase.glb
# 或开启桌面窗口：
make USE_GLFW=1 all && ./build/window_app --gltf assets/models/pbr_showcase.glb
```

使用 CMake（自动探测本机 GLFW / SDL2）：

```bash
cmake -B build && cmake --build build && ctest --test-dir build --output-on-failure
./build/window_app --gltf assets/models/pbr_showcase.glb
```
