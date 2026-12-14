# XTEngine 设计文档索引与架构边界

本目录存放仓库的核心架构设计文档，按代码分层一一对应，严格遵守**单一权威来源（Single Source of Truth）**与**单向依赖**原则。

## 1. 整体分层

```
+-----------------------------------------------------------------------+
|                   games/ (独立游戏项目 / 平台配置入口)                   |
+-----------------------------------+-----------------------------------+
                                    | 仅依赖 engine/ (E1~E18 已达成，禁止反向引用)
                                    v
+-----------------------------------------------------------------------+
|         engine/source/ (XTEngine 全量引擎源码，Phase 1~3 E1~E18 达成)    |
|  [上层运行时] core/ecs/assets/physics/animation/audio/script/editor/rt |
|              vfx/terrain/ai/ui/streaming/gameplay/net                  |
|                     规范: 引擎架构设计文档.md (ENG-)                    |
+-------------------+-----------------------------------+---------------+
                    | RenderScene 增量提取               | 窗口/输入/拖放
                    v                                   v
+---------------------------------------+   +---------------------------+
| engine/source/renderer/ + shaders/    |   | engine/source/rhi/platform|
| RenderGraph / VisBuf / Ocean / Clouds |   | Window / WSI / Display /  |
| Particles / Terrain / ReSTIR / 24 Views |   | Input / IME / Drop / Power|
| 规范: 渲染架构设计文档.md (RA-)         |   | 规范: 平台与窗口设计文档.md (WIN-) |
+-------------------+-------------------+   +-------------+-------------+
                    | 仅依赖 rhi/core（零原生类型）         | 受控 WSI 桥接
                    v                                     v
+-----------------------------------------------------------------------+
| engine/source/rhi/core/ + backends/ (RHI 抽象层与多后端实现)            |
| Device / CommandList / Queue / Bindless / RT / Mesh / SwapChain /     |
| CommandContext / DescriptorCache / ResourcePool / Null & Vulkan 后端   |
| 规范: RHI设计文档.md (RHI-)                                             |
+-----------------------------------------------------------------------+
```

## 2. 文档地图与目录归属

| 文档 | 编号前缀 | 覆盖目录 | 核心职责 | 明确不管什么 |
| --- | --- | --- | --- | --- |
| [引擎架构设计文档.md](./引擎架构设计文档.md) | `ENG-` | `engine/source/`、`engine/{tests,tools,scripts,docs}/`（v3.5.3） | 顶层游戏引擎运行时架构：Sparse-Set ECS、JobSystem、固定步长主循环、`RenderScene` 增量解耦、异步流式资产管线、物理与 M23 海洋浮力、动画状态机/IK、3D 空间音频、反射/热重载、内置 3D 场景编辑器、GPU 粒子、CDLOD 地形植被、NavMesh/AI/Boids、中文 SDF UI/Prefab、Android 实机精品化、互动水波/生态/贴花、`.xtpak`/World Partition/存档、`XTScript` VM/任务对话、物理关节/XPBD 布料、ReSTIR/局域网 ECS 联机同步与 `app_entry` 跨平台入口工厂 | RHI 底层接口、Shader 具体着色算法、原生 WSI 细节 |
| [RHI设计文档.md](./RHI设计文档.md) | `RHI-` | `engine/source/rhi/{core,backends}/` | 底层 RHI 接口与句柄/错误码契约、`CommandList` 主次级状态机与 `DrawIndexedIndirectCount`、两阶段屏障与跨 API 映射、异步纹理/缓冲回读、`rhi/core` 工具层（`CommandContext` / `DescriptorCache` / `ResourcePool`）、Null / Vulkan / D3D12 / Metal 后端约束、M1～M9 验收与决策档案 | 场景图、材质、帧图调度、窗口/输入事件 |
| [渲染架构设计文档.md](./渲染架构设计文档.md) | `RA-` | `engine/source/renderer/`、`engine/shaders/` | 声明式 `RenderGraph`（DAG 拓扑、`R-01` 异步计算重叠、AS 调度、瞬态别名）、GPU-Driven / 两阶段 Hi-Z 遮挡剔除（`R-02`）/ `R-03` `MeshletPass`、glTF 2.0 + Meshlet 资产与着色器管线、多通道 `SceneRenderer` 基础架构契约、能力回退策略与全里程碑总览 | RHI 底层接口签名、原生 API 映射、系统窗口与输入 |
| [高阶渲染管线技术实现文档.md](./高阶渲染管线技术实现文档.md) | `RA-` | `engine/source/renderer/`、`engine/shaders/`（v2.2：M10～M28 全量达成！） | M10～M28 全部高阶渲染子系统的深入技术规格与数学/工程实现（KTX2/ASTC/BC7、3 级 GPU LOD、64-bit Visibility Buffer `textureGrad`、Hillaire 2020 物理多次散射大气 & 3D 体积云、Compute 2D Radix-2 FFT 物理海洋、GPU Compute 软粒子、CDLOD 海岛地形与万株风动植被、`PipelineCache`/DRS 移动端稳帧、M27 浅水波互动尾迹/生态 Instancing/贴花、M28 硬件光追 ReSTIR DI 多光源时空蓄水池重采样、SVGF/GI/混合 RT 反射/局部阴影/Froxel 体积雾、160B 影视级 PBR 扩展、TAAU/电影级后处理、24 视图调试器与双端实机性能基线） | RHI 底层接口签名、窗口/输入系统规范 |
| [平台与窗口设计文档.md](./平台与窗口设计文档.md) | `WIN-` | `engine/source/rhi/platform/`、`engine/source/runtime/entry/`、`games/<name>/platforms/`（v1.7） | 窗口模式与 HiDPI、WSI 表面桥接（含 `VK_KHR_android_surface`）、引擎通用 `desktop_main`/`android_main` 解耦入口、各游戏专属 `platforms/{android,linux}/` 工程配置与 `dist/<game>/<platform>/` 统一打包、多点触控/双指捏合与 JNI 触觉反馈、多显示器与 HDR/毫赫兹刷新率枚举、单调时间戳输入/Raw Mouse/指针锁定/独立手柄、UTF-8 剪贴板/CJK IME 隔离/拖放、RAII 电源抑制与 DRM-KMS 直出 | 渲染管线逻辑、RHI 资源/命令抽象、原生系统 UI 控件 |

## 3. 跨文档编号命名空间

各文档各自维护独立的 `C-*`（契约）、`T-*`（验收测试）、`Q-*`（决策）、`R-*`（遗留项）、`M*`/`E*`（里程碑）编号序列，互不冲突：

- **文档内部引用**：使用裸编号（如 `C-09`、`R-03`、`E1`）。
- **跨文档引用**：必须加前缀——`RHI-`、`RA-`、`WIN-`、`ENG-`（如 `RHI-C-48`、`RA-R-02`、`WIN-C-05`、`ENG-C-05`）。
- **代码与测试注释**：默认指向所在模块对应的文档（`engine/rhi/core`、`engine/rhi/backends` → `RHI-`；`engine/renderer/`、`engine/shaders/` → `RA-`；`engine/rhi/platform/` → `WIN-`；`engine/` → `ENG-`）；跨模块引用须加前缀。

## 4. 文档维护原则

1. **禁止跨文档复制规范正文**：RHI 接口签名、状态机、错误码表和跨 API 屏障表只在 [RHI设计文档.md](./RHI设计文档.md) 维护，其他文档只写本层视角摘要并通过相对链接引用。
2. **链接一律使用仓库相对路径**：禁止写入本机绝对路径（`file:///...`）。
3. **接口语义与契约同步更新**：修改任何公共接口、状态机或跨层边界时，须在同一次 PR 中同步更新对应文档的接口章节、契约矩阵与附录 C 变更记录。
