# XTEngine — 现代 C++20 跨平台 3D 游戏引擎与高阶 RHI 渲染架构（Null / Vulkan 1.4 / RenderGraph + GPU Profiler / GPU Compute 2D FFT 物理海洋水体・折射・焦散・白沫 / Hillaire 2020 物理多次散射大气 & 实时 3D 体积云 + 动态昼夜循环 / Nanite 同源 64-bit Visibility Buffer 零过绘管线 / 两阶段 Hi-Z + 3 级 GPU-Driven LOD & 10K 压力场景 / KTX2・ASTC 4×4/6×6/8×8 & BC7 硬件压缩纹理 / Bindless PBR+IBL+Clearcoat+Glass+Volume+Sheen+Anisotropy+Iridescence / SVGF 方差引导时空降噪 GI & 混合光追反射 / 局部聚光灯与点光源实时阴影 / glTF 骨骼动画 & GPU Compute 蒙皮 + 动态 BLAS Refit / Froxel 3D 体积雾光束 / 动态运动矢量 TAAU 超分 & DRS / 电影级运动模糊・物理散景景深 DOF・AgX & 3D LUT Color Grading / 内置零依赖交互式调试 UI & JSON 预设・拖放热重载 / RayQuery & 3 级 CSM 软阴影 / Clustered Forward+ 256 多光源 / GTAO / Compute 自动曝光 / `.hdr` IBL / 22 视图调试器 / Meshlet / Bloom / WSI 平台层）

**XTEngine**（原 `rhi` 仓库平滑升级）是依据 [docs/README.md](docs/README.md) 索引下的 [引擎架构设计文档.md](docs/引擎架构设计文档.md)（v3.2，**Phase 1 E1～E8、Phase 2 E9～E13 与 Phase 3 E14～E15 全部达成，E16～E18 蓝图已定稿**）、[RHI设计文档.md](docs/RHI设计文档.md)（v1.5）、[渲染架构设计文档.md](docs/渲染架构设计文档.md)（v1.25）、[高阶渲染管线技术实现文档.md](docs/高阶渲染管线技术实现文档.md)（v2.1，**M10～M27 已达成，M28 已规划**）与 [平台与窗口设计文档.md](docs/平台与窗口设计文档.md)（v1.6，含 Android 原生 `NativeActivity` APK、单文件 `.xtpak` 零解压直挂、双指捏合与 JNI 触觉反馈）实现的现代 C++20 跨平台 3D 游戏引擎与底层渲染硬件接口（RHI）、高层声明式帧图（`RenderGraph` + GPU Pass 级时间戳剖析器）、**`.xtpak` 资产归档 / World Partition 开放世界滞回流式 + HLOD / 4 槽位原子安全存档（E15）**、**GPU `256×256` 浅水波互动尾迹 / 海岛风动生态 Instancing / 屏幕空间 OBB 投影贴花（M27/E14）**、**Android 原生实机精品化（M26/E13：`PipelineCache` 持久自愈、DRS 闭环稳帧、60/90/120Hz 步调与双指捏合/微震）**、**零依赖中文 SDF 矢量字体 / Flex 弹性 UI / `.prefab.json` 反射覆写（E12）**、**AI NavMesh 寻路 / RVO 避障 / 行为树 / 3D Boids 生态（E11）**、**实时 CDLOD 海岛大地形 + GPU Compute 风动植被 + 共享精确高度场物理碰撞（M25/E10）**、**GPU Compute 粒子特效与深度软粒子（M24/E9）**、**GPU Compute 2D FFT 物理海洋水体**（Phillips 波谱 + 共享内存 128 点 Radix-2 蝶形逆 FFT + 精确解析法线/Jacobian 浪尖折叠白沫 + 160×160 径向自适应海面 + 屏幕空间水下折射/焦散/Beer-Lambert 吸收/SSR+SkyView+体积云反射/GGX 碎金高光/波峰次表面透射/海岸接触泡沫）、**Hillaire 2020 (UE5) 物理多次散射大气 + 实时 3D 光线步进体积云 + 动态昼夜循环**（启动期 Compute 预烘焙 Transmittance LUT / 64 方向球面积分 Multi-Scattering LUT / 可无缝平铺 `64³` 3D Perlin-Worley 云噪声，每帧 `192×108` Sky-View LUT 与半分辨率 Beer-Powder + 双瓣 Henyey-Greenstein 银边散射 + 时域重投影体积云，支持 `-18°..85°` 全时段晴空→黄金日落→星空深夜平滑过渡）、Nanite 同源 **64-bit `RG32Uint` Visibility Buffer**（单次几何光栅 + Compute 解析透视校正重心与偏导数 `textureGrad` 零过绘延迟材质着色，支持与 Forward+ 零重建热切换）、GPU 驱动两阶段 Hi-Z / 3 级 GPU-Driven 几何 LOD（10,000+ 实例压力场景）/ Meshlet 渲染、KTX2 v2 + 原生 ASTC（4×4/6×6/8×8）& BC7 硬件压缩纹理管线、完整 glTF 2.0（含 `KHR_materials_clearcoat` 清漆、`KHR_materials_transmission` 物理折射、`KHR_materials_volume` Beer-Lambert 有色厚玻璃吸收、`KHR_materials_sheen` 天鹅绒绒毛、`KHR_materials_anisotropy` 拉丝金属各向异性、`KHR_materials_iridescence` Airy 薄膜干涉 + 节点层级/骨骼关键帧动画与 GPU Compute 蒙皮）+ Radiance `.hdr` 资产与真实感 PBR 光照及电影级后处理链（SVGF 方差引导时空降噪实时动态 GI / 混合 SSR→RayQuery 硬件反射 / 局部聚光灯与点光源实时阴影 / Froxel 3D 体积雾光束 / 逐像素运动矢量 TAAU 时域超分 & DRS / Tile-based 运动模糊 / 物理散景景深 DOF / AgX & 3D LUT 色彩分级 / 3 级 CSM / 动态 BLAS Refit RayQuery / Clustered Forward+）、内置零依赖即时模式交互调试 UI（实时滑块调参・JSON 预设保存/加载・`.glb`/`.hdr`/`.json` 文件拖放热重载）、23 视图调试器及游戏引擎窗口/输入/显示/电源平台层套件。

## 目录结构

- `docs/`：设计文档总览（[docs/README.md](docs/README.md)）、三篇按层拆分的核心架构设计文档、M10～M23 深入技术规格（[高阶渲染管线技术实现文档.md](docs/高阶渲染管线技术实现文档.md)）及 **XTEngine** 全功能游戏引擎架构蓝图（[引擎架构设计文档.md](docs/引擎架构设计文档.md)）
- `engine/rhi/core/`：句柄、错误码、基础枚举、`Caps` 完整性校验（含 `multiDrawIndirectCount`）、`FormatInfo`、全量描述结构（含 `ReadbackDesc` 异步缓冲回读）、纯虚接口定义（含 `DrawIndexedIndirectCount`），以及持久化命令上下文 `CommandContext`、阶段拆分描述符缓存 `DescriptorCache` 与多队列水位安全资源池 `ResourcePool`（仅依赖 C++20 标准库，零原生 API 泄漏）
- `engine/rhi/backends/device_factory.cpp`：后端路由分发（`Null` / `Vulkan` / `Auto`）
- `engine/rhi/backends/null/`：完整覆盖 M1～M9、v1.4 扩展（`DrawIndexedIndirectCount` 与 `ReadbackDesc::srcBuffer` 异步缓冲回读）及主/次级命令缓冲（`Primary` / `Secondary`）契约的 Null 契约验证后端（含 `NullSwapChain`）
- `engine/rhi/backends/vulkan/`：完整覆盖 M1～M9 与 v1.4/v1.5 扩展的真实 Vulkan 1.2/1.3/1.4 后端（支持 `VK_KHR_surface` / `VK_KHR_swapchain`、`VulkanSwapChain`、Timeline Semaphore、`vkQueueSubmit2`、批合并 `vkCmdPipelineBarrier2`、Dynamic Rendering、`Secondary` 录制汇入、`vkCmdDrawIndexedIndirectCount`（Core + `*KHR` 回退）、异步 Buffer-to-Buffer `ReadbackManager`、`VkDescriptorPool` 多池轮转、M8 `VulkanBindlessHeap`（`VK_EXT_descriptor_indexing` + `VK_EXT_robustness2` `nullDescriptor`）、M9 光线追踪（`VK_KHR_acceleration_structure` 构建/在线更新/压缩、`VK_KHR_ray_tracing_pipeline` + `ShaderBindingTable` 局部记录更新、以及可独立于光追管线启用的 `VK_KHR_ray_query` 以原生适配 Adreno 等移动 GPU）、M9 `VK_EXT_mesh_shader`（Task/Mesh 阶段与间接分发）、轻量 SPIR-V 二进制反射、后台线程异步管线编译 `CreatePipelineAsync`、`VK_EXT_custom_border_color`、`VK_EXT_vertex_attribute_divisor`、`VK_KHR_depth_stencil_resolve`、多计数器 `PipelineStatistics` 查询，以及 `VK_LAYER_KHRONOS_validation` + `VK_EXT_debug_utils` 调试诊断桥接）
- `engine/rhi/platform/`：受控平台层（`window_host` 窗口模式/HiDPI/最小化/Headless 兜底、`vulkan_wsi` 表面桥接、`display_manager` 多显示器与毫赫兹刷新率/HDR 枚举、`input_system` 单调时间戳输入/Raw Mouse/Pointer Lock/失焦解锁/独立手柄、`text_clipboard` UTF-8 剪贴板/CJK IME 隔离/文件拖放、`power_present` RAII 防屏保休眠与直出检测）
- `engine/third_party/`：引擎内聚第三方依赖与最小二进制精确 Vulkan 1.3 C ABI 声明（`vulkan/vulkan_abi.h`，仅由 `engine/rhi/{backends,platform}/` 私有包含，受 `scripts/ci_check.py` 隔离守卫）
- `engine/shaders/` & `scripts/compile_shaders.py`：91 份独立 GLSL 450/460 着色器产物（含 M27/E14 互动浅水波尾迹/海岛生态 Instancing/屏幕空间 OBB 投影贴花 6 份着色器、E12 `hud_sdf.{vert,frag}` 单 DrawCall SDF 矢量字体着色器、M25/E10 CDLOD 地形与风动植被 6 份着色器、M24/E9 GPU Compute 粒子 4 份着色器、M23 GPU Compute FFT 物理海洋 `ocean_spectrum_init.comp` / `ocean_spectrum_evolve.comp` / `ocean_fft_ifft.comp` / `ocean_normal_foam.comp` / `ocean_water.{vert,frag}` 6 份着色器、M22 Hillaire 2020 大气透射/多次散射/SkyView LUT 与 3D Perlin-Worley 体积云 5 份 Compute 着色器、M21 Visibility Buffer 4 份、DepthPrepass、AlphaMask DepthPrepass、SceneLit、PostTonemap+Bloom+AutoExposure+AgX/ACES/3D LUT Color Grading/CA/FilmGrain、Skybox、HighEnd Bindless/MRT/Fallback PBR+IBL+TBN+AO+Emissive+DoubleSided+AlphaMask/Blend+Unlit+Clearcoat+Snell 物理玻璃折射+Volume+Sheen+Anisotropy+Iridescence+Clustered 多光源+局部阴影、M13 GPU Compute 线性混合骨骼蒙皮 `skinning.comp`、M14/M16 逐像素动态运动矢量 `velocity.{vert,frag}` 与 Catmull-Rom 运动矢量补偿 TAAU 时域超分 `taa_resolve.comp`、M14/M17 Froxel 3D 体积雾 `volumetric_inject.comp`（CSM/RayQuery 双变体，含局部聚光/点光阴影光束）+ `volumetric_integrate.comp` + `volumetric_apply.comp`、M15/M19 半分辨率实时动态全局光照 `gi_trace.comp`（SSGI/RayQuery 双变体）+ `gi_denoise.comp` + `gi_svgf_atrous.comp` + `gi_composite.comp`、M16 电影级后处理 `motion_blur_tile.comp` + `motion_blur.comp` + `dof_coc.comp` + `dof_bokeh.comp` + `dof_composite.comp`、M17/M19 混合硬件光追反射 `ssr_trace.comp`（SSR/RayQuery 双变体）+ `ssr_svgf.comp` 与局部光源阴影 `local_light_shadow_depth.vert` + `local_light_shadow.comp`（Atlas/RayQuery 双变体）、RayQuery 4-tap 软阴影/AO 与双边降噪、M12 3 级 CSM 级联阴影与 9-tap PCF 解析、M12 16×9×24 Clustered Forward+ 光源分簇剔除、M12 Hi-Z SSR 粗糙度双边合成、屏幕空间 GTAO 与 3×3 深度双边合成、256-bin Log2 亮度直方图与时域自动曝光、Meshlet PrepareIndirect/Task(Hi-Z)/DepthMesh/LitMesh、Hi-Z 保守最大深度降采样、两阶段 Hi-Z + 3 级 LOD Compute 剔除、Compute IBL 天空/辐照度/预滤波/BRDF LUT、Mip-Chain Bloom 降采样/升采样）与离线构建/校验管线（`glslangValidator` + `spirv-val` 自动生成 `engine/renderer/generated/compiled_shaders.h`，并在 `make ci` 校验源码与产物 SHA-256 一致性）
- `assets/models/`、`assets/env/` & `scripts/generate_{sample_gltf,animated_gltf,m15_showcase,sample_hdr}.py`：内置标准 glTF 2.0 / GLB v2 展示资产（`pbr_showcase.glb`、`gltf_materials_showcase.glb`、M13 骨骼蒙皮+层级动画展示资产 `animated_robot_showcase.glb`、M15 实时全局光照+清漆+折射水晶球展示资产 `gi_clearcoat_glass_showcase.glb`）及 Radiance `.hdr`（RGBE RLE）黄金时段棚拍环境贴图 `assets/env/studio_sunset.hdr`
- `engine/renderer/`：零原生类型、帧内零 `WaitIdle` 的高层渲染模块：
  - `engine/renderer/minimal_renderer.{h,cpp}`：最小绘制闭环
  - `engine/renderer/assets/meshlet_builder.{h,cpp}`：48B 含切线 `SceneVertex`、正交切线自动生成 `ComputeVertexTangents` 与贪心空间/顶点共享/法线对齐 Meshlet 切分器（≤64 顶点 / ≤64 三角形，计算每簇局部保守包围球与精确法线锥背面剔除参数）
  - `engine/renderer/assets/gltf_loader.{h,cpp}`：零外部依赖 glTF 2.0 / GLB 资产加载器与内置图像解码器（JSON、Base64、外部 `.bin`、GLB v2、节点层级 TRS/矩阵变换、骨骼蒙皮与关键帧动画、缺失法线/UV/切线自动补齐，完整解析 `baseColor` / `metallicRoughness` / `normalTexture+scale` / `occlusionTexture+strength` / `emissiveTexture+factor` / `alphaMode`(`OPAQUE`/`MASK`/`BLEND`) / `alphaCutoff` / `doubleSided` / `KHR_materials_emissive_strength` / `KHR_materials_unlit` / `KHR_materials_clearcoat` / `KHR_materials_transmission` / `KHR_materials_ior`，以及 RFC 1951 Inflate PNG / BMP / TGA / PPM 解码）
  - `engine/renderer/assets/hdr_loader.{h,cpp}`：零外部依赖 Radiance `.hdr`（RGBE 未压缩 / 旧 RLE / 新式自适应扫描线 RLE）解析、编码与 IEEE-754 half-float（`RGBA16Float`）打包器
  - `engine/renderer/assets/ktx2_loader.{h,cpp}`：M20 零外部依赖 KTX2 v2 容器编解码器与原生 ASTC（4×4/6×6/8×8，含 Void-Extent 实色块 + 4×4 权重网格插值块）及 BC7（Mode 6）块压缩编码器，支持按硬件 `Caps` 自动协商并验证 sRGB/Linear 完整 Mip 链上传
  - `engine/renderer/passes/gtao_pass.{h,cpp}`：M10 屏幕空间地平线环境光遮蔽（GTAO 4 方向×4 步长 IGN 旋转）+ 3×3 深度感知双边模糊与 ShadowAO 合成通道
  - `engine/renderer/passes/csm_shadow_pass.{h,cpp}`：M12 3 级纹素对齐级联阴影贴图（CSM）与 9-tap IGN 旋转 PCF 软阴影解析通道（无光追硬件通用）
  - `engine/renderer/passes/local_shadow_pass.{h,cpp}`：M17 局部聚光灯/点光源实时阴影通道（自动挑选最多 4 盏 Clustered 主光源，支持硬件 RayQuery 2-tap IGN 全向/聚光软阴影与无光追通用 2×2 `1024×1024` 透视阴影图集 4-tap PCF，并同步接入 Froxel 体积雾雕琢 3D 阴影光束）
  - `engine/renderer/passes/clustered_light_pass.{h,cpp}`：M12 16×9×24 3D 视锥对数深度分簇 Forward+ 光源剔除通道（最多 256 盏动态点光源与聚光灯）
  - `engine/renderer/passes/ssr_pass.{h,cpp}`：M12 + M17 Hi-Z 层级加速屏幕空间反射（SSR）+ 硬件 RayQuery TLAS 混合反射回退（屏幕外/边缘/背向相机无缝光追 + `RT-REFL` 来源诊断视图）与粗糙度感知 3×3 双边合成通道
  - `engine/renderer/passes/skinning_pass.{h,cpp}`：M13 GPU Compute 线性混合骨骼蒙皮通道（每帧零阻塞原地形变顶点缓冲与动态 BLAS 位置缓冲）
  - `engine/renderer/passes/velocity_pass.{h,cpp}`：M14 逐像素动态运动矢量通道（`RG16Float`，复用只读深度零过绘捕获相机运动与 GPU 骨骼蒙皮/刚体形变速度）
  - `engine/renderer/passes/visbuffer_pass.{h,cpp}`：M21 Nanite 同源 64-bit Visibility Buffer 通道（单次几何光栅写入 `RG32Uint` `InstanceID+PrimID+LOD` 与 `D32Float` 深度，配合 8×8 Compute 解析透视校正重心坐标与屏幕空间偏导数 `textureGrad` 完成零 Quad 过绘全特性 Bindless PBR + Surface MRT 着色）
  - `engine/renderer/passes/volumetric_fog_pass.{h,cpp}`：M14 `96×54×48` 3D Froxel 体积雾与实时光束通道（支持 RayQuery TLAS 与 3 级 CSM 实时阴影光束、Clustered Forward+ 彩色聚光/点光、3D 时域重投影与 Beer-Lambert 能量守恒前向积分）
  - `engine/renderer/passes/gi_pass.{h,cpp}`：M15 半分辨率实时动态全局光照通道（6 射线黄金比例 IGN 余弦半球步进 + 可选 RayQuery TLAS 3D 遮挡验证、5×5 深度/法线边保持双边空间滤波与运动矢量时域累积、全分辨率漫反射合成）
  - `engine/renderer/passes/cinematic_post_pass.{h,cpp}`：M16 电影级相机后处理套件（16×16 TileMax + 3×3 NeighborMax + McGuire 深度感知双向动态运动模糊、薄透镜有符号 CoC + 半分辨率 16-tap Vogel Disk 物理散景景深 DOF 与 CoC 热力图、4 套 `16×16×16` `Texture3D` 色彩分级 LUT 银行：`Neutral`/`FilmicWarm`/`CyberTealOrange`/`NoirMonochrome`）
  - `engine/renderer/scene/gltf_animator.{h,cpp}`：M13 glTF 2.0 节点层级与骨骼关键帧动画求值器（`STEP`/`LINEAR` 最短弧 SLERP/`CUBICSPLINE` Hermite 样条、统一骨骼调色板与暂停/倍速控制）
  - `engine/renderer/scene_renderer.{h,cpp}`：新一代高阶多通道端到端场景渲染器（支持内置程序化场景与完整材质 glTF 2.0 / GLB 模型，串联 `DepthPrepass`（含 AlphaMask 镂空深度剔除与双面管线）、两阶段 Hi-Z 深度金字塔与零闪现补绘、`RA-R-02` `DrawIndexedIndirectCount`、异步非阻塞 GPU 真实剔除统计回读、逐图元 BLAS + 动态 TLAS 构建/更新、`R-01` 异步 Compute 视锥剔除/Meshlet 间接参数生成重叠、4-tap IGN `RayQueryShadowPass` 软阴影与 `ShadowDenoisePass` 3×3 深度感知双边降噪、Bindless 多材质 GGX 微表面 PBR + Compute Split-Sum IBL + TBN 法线贴图 + 动态多点光源 `OpaqueScenePass`、`SkyboxPass`、按相机距离由远及近排序的 `TransparentPass`、`TaaResolvePass`、`BloomMipChainPass`、ACES `PostProcessToneMap` 与自绘 `DebugHudOverlay`，并支持按 `Caps` 自动优雅降级）
  - `engine/renderer/graph/gpu_profiler.{h,cpp}`：M11 帧环零阻塞 GPU Pass 级时间戳剖析器（3 帧槽独立 `QueryPool(Timestamp)`、全队列水位安全非阻塞收割、逐 Pass EMA 平滑耗时、64 帧 CPU/GPU 耗时历史环与 Chrome Tracing / Perfetto JSON 导出）
  - `engine/renderer/graph/render_graph.{h,cpp}`：声明式 `RenderGraph`（支持纹理/缓冲/`AccelerationStructure` 外部导入与 `BindlessHeap` 帧级注入、DAG 队列感知拓扑排序、`R-01` Async Compute 细粒度重叠与精确跨队列栅栏、WAW 强屏障、死通道剔除、外部资源/`SwapChain` 闭合、`TransientResourcePool` 内存别名、多线程并行录制、无锁时间戳注入与 Graphviz DOT / Mermaid DAG 拓扑导出）
  - `engine/renderer/passes/gpu_driven_culler.{h,cpp}`：GPU-Driven Compute 视锥/两阶段 Hi-Z 剔除 + `DrawIndexedIndirect` / `DrawIndexedIndirectCount` 调度器（含 `Caps` 驱动的确定性 CPU 视锥剔除回退路径）
  - `engine/renderer/passes/hiz_pyramid_pass.{h,cpp}`：乒乓双份保守 max-depth Hi-Z 金字塔构建通道（`R32Float` 最多 8 级 mip，全程在 `GENERAL` 布局内完成逐级屏障降采样）
  - `engine/renderer/passes/ibl_baker.{h,cpp}`：启动期一次性 Compute IBL 预计算烘焙器（512×256 程序化物理天空盒 SkyEnv → 余弦加权漫反射辐照度图 → 5 级 GGX 镜面预滤波环境图 → Split-Sum BRDF LUT）
  - `engine/renderer/passes/atmosphere_pass.{h,cpp}`：M22 Hillaire 2020 (UE5) 物理多次散射大气与实时 3D 体积云通道（启动期 Compute 预烘焙 `256×64` Transmittance LUT、`32×32` Multi-Scattering LUT 与 `64×64×64` 无缝可平铺 3D Perlin-Worley 云噪声，每帧 `192×108` 非线性纬度 Sky-View LUT 与半分辨率 Beer-Powder + 双瓣 Henyey-Greenstein + 乒乓时域重投影体积云）
  - `engine/renderer/passes/ocean_pass.{h,cpp}`：M23 GPU Compute 2D Radix-2 FFT 物理海洋水体通道（Phillips/JONSWAP 波谱初始化、每帧色散演进 + 共享内存 128 点水平/垂直蝶形逆 FFT 位移场、解析法线与 Jacobian 浪尖折叠白沫、160×160 径向自适应网格绘制、水下折射/焦散/Beer-Lambert 吸收、SSR + Hillaire SkyView/体积云反射、GGX 碎金高光、波峰次表面透射、海岸接触泡沫及第 20 种 `WATER` 调试视图）
  - `engine/renderer/passes/skybox_pass.{h,cpp}`：全屏远平面（`z=1.0`，只读深度 Early-Z 零过绘）天空盒背景渲染通道，支持 M22 Hillaire Sky-View LUT + 透射衰减太阳盘 + 体积云混合、`IblBaker` `SkyEnv` 与无 Compute 解析大气天空三级路径及 `CLOUDS` 第 19 诊断视图
  - `engine/renderer/passes/post_process_pass.{h,cpp}`：后处理与降噪通道集合（3×3 深度感知双边阴影降噪、5 级半分辨率 Karis + Tent Mip-Chain Bloom、深度重投影 + 3×3 AABB 钳位 TAA 解析）
  - `engine/renderer/passes/meshlet_pass.{h,cpp}`：`R-03` 数据驱动 Task + Mesh Shader 两级 GPU-Driven 剔除与渲染一体化通道（Async Compute 粗粒度分片剔除产出 `DispatchMeshIndirect` + Task 32 线程逐实例/逐 Meshlet 视锥/法线锥/两阶段 Hi-Z 遮挡剔除 + Mesh 64 线程从 SSBO 读取 48B 顶点含切线输出几何）
  - `engine/renderer/passes/debug_hud_pass.{h,cpp}`：程序化 5x7 ASCII/CJK 标记字库与 Alpha 混合自绘调试统计 / 高阶特性指示（`BL` / `RT` / `AO` / `AE` / `VIEW`）/ 右上角实时 GPU Pass 耗时条形图与 60 帧耗时波形（含 16.67ms 60FPS 参考线）/ IME 预编辑文本框叠加通道，并支持零拷贝合批 `DebugUiContext` 交互 UI 顶点（单 DrawCall 渲染）
  - `engine/renderer/ui/debug_ui.{h,cpp}`：M18 内置零外部依赖即时模式交互调试 UI（可拖动/可折叠/可滚动悬浮面板、折叠分组、Checkbox、连续拖拽滑块、枚举选择器、双列按钮、操作 Toast 与鼠标/滚轮输入捕获隔离）
  - `engine/renderer/scene_preset.{h,cpp}`：M18 零外部依赖渲染预设 JSON 序列化/反序列化与文件存取（支持全部光照/光追/体积雾/DOF/调色/资产路径参数与越界安全钳制）
  - `engine/renderer/scene/fps_camera.{h,cpp}`：平台无关 3D FPS 漫游相机、`[0, 1]` 深度透视/逆透视矩阵、TAA Halton(2,3) 抖动投影与 Gribb-Hartmann 世界视锥平面提取
- `engine/`：**XTEngine** 顶层游戏引擎运行时层（**Phase 1 E1～E8 与 Phase 2 E9～E13 全部达成**，严格遵循 `ENG-C-01` 零原生图形/窗口类型、帧内零 `WaitIdle`、音频回调零锁/零堆分配 `ENG-C-09`，仅依赖 `engine/renderer/` 与 `engine/rhi/platform/` 抽象契约，独立构建为 `libxtengine.a`）：
  - `engine/core/`：`math.h`（`Vec3`/`Quat`/`Mat3`/`Mat4`/`Aabb`）、`job_system.{h,cpp}`（Work-Helping 防死锁多线程作业系统）、`event_bus.h`（类型安全同步+延迟事件总线）、`vfs.{h,cpp}`（`assets://`/`res://`/`user://` 虚拟文件系统与二进制读写）、`fixed_clock.h`（确定性固定步长与防死亡螺旋时钟）与 `reflect.{h,cpp}`（零依赖 C++20 组件反射注册表、`ENG_REFLECT_*` 宏、覆盖全部 21 类 ECS 组件与通用反射 JSON 序列化/差量比对）
  - `engine/assets/`：`asset_types.h`（128-bit 确定性 `AssetId` 与类型句柄）、`file_watcher.{h,cpp}`（跨平台零依赖轮询文件监听）、`asset_manager.{h,cpp}`（`JobSystem` 后台异步解码 glTF/KTX2/HDR + 2ms 帧预算主线程 GPU Mega-Buffer/BLAS 上传、占位→就绪无缝切换、引用计数 GC 回收与磁盘热重载）与 `prefab.{h,cpp}`（E12 全反射驱动 `.prefab.json` 层级预制体存取、实例化、最小覆写差量 `overridesJson` 与原型同步传播 `ENG-C-14`）
  - `engine/vfx/`：E9 `particle_system.{h,cpp}`（`ParticleEmitterComponent` 17 字段反射、池容量封顶 `ENG-C-11` 与船体浪花/暴雨/光爆 GPU Compute 粒子桥接）
  - `engine/terrain/`：E10 `terrain_system.{h,cpp}`（程序化五岛日落海岛群、高度场物理/渲染同源 `ENG-C-12` 与 CDLOD 地形/风动植被调度）
  - `engine/ai/`：E11 `nav_mesh.{h,cpp}`（`INavWorld`/`NavWorld` 静态物理+地形烘焙、确定性 A\* + Funnel 拉直与 RVO 避障）、`behavior_tree.{h,cpp}`（平铺行为树与黑板）、`boids_system.{h,cpp}`（3D Reynolds 海鸥群 `JobSystem` 并行）与 `ai_system.{h,cpp}`
  - `engine/ui/`：E12 `ttf_sdf_font.{h,cpp}`（零外部依赖 TrueType `glyf`/`cmap` 4&12 解析、非零环绕精确 SDF 栅格化、内置矢量 SDF 兜底、安全 UTF-8 解码与 $O(1)$ 动态 LRU `R8Unorm` 字形图集）与 `flex_ui.{h,cpp}`（Flex 弹性布局、`SafeAreaInsets` 与单 DrawCall 双语游戏 UI 画布 `UiCanvas`）
  - `engine/ecs/`：`entity.h`（64-bit 代际安全 `EntityId`）、`sparse_set.h`（`O(1)` 连续内存容器）、`components.h`（`Tag`/`Transform`/`Hierarchy`/`MeshRenderer`/`Light`/`Camera`/`Atmosphere`/`Ocean`/`RigidBody`/`Collider`/`Buoyancy`/`CharacterController`/`Animator`/`BoneAttachment`/`AudioSource`/`AudioListener`/`ScriptBehavior`）、`world.{h,cpp}`（拓扑缓存 10K 3 级层级稳态 `0.45 ms` 矩阵更新、环检测与零依赖 `.scene.json` 无损序列化）及 `render_scene_bridge.{h,cpp}`（零 `WaitIdle` 增量实体/流式 glTF 占位切换/插值/多光源/大气/海洋渲染桥接与反向槽位映射）
  - `engine/physics/`：`dynamic_bvh.{h,cpp}`（SAH 动态膨胀 AABB 树、宽相查询与射线加速）、`ocean_height_field.{h,cpp}`（镜像 M23 `ocean_water.vert` 双倍频周期双线性波浪采样器）、`narrow_phase.{h,cpp}`（Sphere/OBB/Capsule/StaticMesh 精确碰撞与 SAT 4 点裁剪接触流形）及 `physics_world.{h,cpp}`（`IPhysicsWorld` 抽象与内置 8 迭代 Sequential Impulse 确定性刚体求解、休眠唤醒、多点阿基米德 M23 FFT 海洋浮力与 Capsule Sweep-and-Slide 角色控制器 KCC）
  - `engine/animation/`：`pose.{h,cpp}`（glTF 2.0 蒙皮骨架与 15 骨骼人形 `Skeleton`/`LocalPose`/`BoneMask`/`AnimationClip`）、`blend_tree.{h,cpp}`（`BlendTree1D` 相位同步混合、`BlendTree2D` Johansen 梯度带混合、`AnimationStateMachine` 平滑 Cross-Fade/遮罩叠加层与事件帧）、`ik_solver.{h,cpp}`（解析余弦定理 2-Bone IK、解剖限位 LookAt IK 与物理 Raycast 双脚台阶贴合 IK）、`procedural_humanoid.{h,cpp}` 与 `animation_system.{h,cpp}`（ECS 动画状态机/IK 驱动与子实体骨骼绑定同步）
  - `engine/audio/`：`spsc_queue.h`（Wait-Free 无锁单生产者单消费者音频指令环）、`wav_codec.{h,cpp}`（零依赖 PCM/Float WAV 编解码与 6 轨程序化港口声库）、`audio_mixer.{h,cpp}`（64 声部 / 4 混音总线实时零分配混音器、反距离衰减、等功率声像、八度空气吸收 LPF、物理多普勒频移与软限幅）、`backends/`（动态 `dlopen` 加载 Android `AAudioBackend` / Linux `AlsaAudioBackend` 及确定性 `NullAudioBackend`）与 `audio_engine.{h,cpp}`（ECS 3D 声源/监听同步、速度多普勒追踪与一次性 3D 音效）
  - `engine/script/`：`gameplay_abi.h`（版本化纯 C ABI 玩法宿主函数表，支持单头文件零静态库链接秒级编译 `.so`）与 `hot_reload_manager.{h,cpp}`（影子拷贝 `.so` 防缓存/防 `SIGBUS`、`FileWatcher` 亚秒热重载、世界 JSON 快照两阶段事务切换与损坏二进制/ABI 失配/`onLoad` 失败自动回滚）
  - `engine/editor/`：`undo_stack.{h,cpp}`（可逆命令栈 + E7 `ReflectedComponentCommand` 通用反射属性撤回）、`gizmo_3d.{h,cpp}`（零额外 Pass 屏幕投影 Move/Rotate/Scale 三轴 3D Transform Gizmo 与选中角标）及 `editor_context.{h,cpp}`（复用 M21 Visibility Buffer 的 1×1 像素级异步鼠标拾取 + Physics BVH 射线回退、Hierarchy 父子树/立体声 VU 表/动态库状态、物理/浮力/KCC/动画 FSM & IK/3D 音频/自动反射 `SCRIPT BEHAVIOR (E7)` 实时 Inspector 与 Play-In-Editor 无损快照沙箱）
  - `engine/streaming/`：E15 `world_partition.{h,cpp}`（开放世界 2D 网格滞回防抖分区流式、`JobSystem` 后台异步解析 `.prefab.json`、`< 1.5 ms` 分片激活、远景 HLOD 代理自动切换与延迟零 `WaitIdle` 回收）与 `save_game.{h,cpp}`（`XTSAVE01` 4 槽位 AutoSave + Manual 1–3 原子写盘、IEEE CRC32 + FastLz 压缩、断电 `.tmp` 隔离与事务性暂存世界校验）
  - `engine/runtime/`：`engine_app.{h,cpp}`（整合 `ReflectionRegistry`、`FixedClock`、`JobSystem`、`EventBus`、`VFS`、`AssetManager`、`World`、`PhysicsWorld`、`AnimationSystem`、`AudioEngine`、`HotReloadManager`、`ParticleSystem`、`TerrainSystem`、`AiSystem`、`SdfFontAtlas`、`WorldPartitionSystem`、`SaveGameManager`、`RenderSceneBridge`、`EditorContext`、`SceneRenderer` 与 `WindowHost` 的统一应用主循环基类）与 `mobile_polish.{h,cpp}`（E13 Vulkan `PipelineCacheStore` VFS 持久化/损坏自愈、`FramePacer` 60/90/120Hz 帧步调与 DRS 预算联动、`PinchGestureRecognizer`、`HudCollapseStateMachine`、Android JNI 触觉微震与进程 RSS 监控）
- `tools/xtcook_main.cpp`：E15 零依赖 `.xtpak` 离线打包与校验 CLI（`build/xtcook pack/list/verify`，支持 `FastLz` 无损压缩与全量 TOC/Payload CRC32 校验）
- `examples/gameplay_module/harbor_gameplay.cpp`：E7/E8 实时热重载 C++ 玩法动态库示范（编译至 `build/libharbor_gameplay.so`，实现 `HarborBeaconPulse` 航标灯脉冲、`OrreryHarmonicDriver` 星象仪谐波/3D 音频音高反射调制与 `SeaCrystalCollectible` 5 处海上信标收集玩法，支持运行期原地重编亚秒热生效）
- `examples/engine_demo/main.cpp`：XTEngine E8 端到端可玩 3D 日落海岛港口示范工程（整合 E1～E7 与 M1～M23：可操控 15 骨骼关节 KCC 角色、`E` 键登船驾驶带白帆与 6 点 M23 FFT 海洋浮力的木帆船、`SeaCrystalCollectible` 5 处海上信标收集、3D 空间海浪/浮标钟/脚步/溅水音频、`T` 动态昼夜与 `N` 四套天气海况预设、自动热重载 `build/libharbor_gameplay.so`，清爽游玩态 HUD 支持 `P` 键一键无损切换至全功能内置 3D 场景编辑器）
- `examples/window_app/main.cpp`：端到端高阶场景窗口主循环示例（默认启用 `SceneRendererConfig::HighEnd()`，支持 `--gltf <path>`、`--hdr <path>`、`--width <w>`、`--height <h>`、`--orbit` / `--no-orbit`、`--hiz`、`--ibl`、`--skybox`、`--normal-map`、`--point-lights`、`--soft-shadows`、`--bloom`、`--taa`、`--srgb`、`--mipmaps`、`--gtao`、`--auto-exposure`、`--csm`、`--prefer-csm`、`--clustered-lights`、`--ssr`、`--volumetric-fog`、`--fog-density <f>`、`--fog-anisotropy <f>`、`--gi`、`--gi-intensity <f>`、`--no-motion-vectors`、`--anim-speed <f>`、`--pause-anim`、`--no-anim`、`--ultra`、`--debug-view <final|depth|normal|albedo|rm|shadow|ao|meshlet|ssr|clusters|velocity|volumetric|gi>`、`--no-profiler`、`--dump-graph <dot>`、`--dump-trace <json>` 参数；真窗口模式默认开启自动环绕，支持左键/触屏拖拽旋转视角、`WASD`/`QE`/滚轮漫游、`O`/`Space` 开关自动环绕、`1`～`9` 切换 BL/RT/MESH/GTAO/AE/CSM/SSR/CLUSTER/FOG、`I` 开关实时 GI、`M`/`N` 暂停与切换动画倍速、`V`/`0` 切换/重置 13 种调试视图、`P` 开关 GPU 剖析面板、`G` 导出拓扑/Trace 与 `Esc` 退出）
- `scripts/ci_check.py`：`T-01` 原生类型与 `WaitIdle` CI 静态契约扫描脚本
- `tests/`：
  - `test_m1_core_device` / `test_m2_m3_barriers_transfer` / `test_m4_m7_pipeline_query_lost` / `test_m8_m9_bindless_transient_rt`：RHI 核心契约套件
  - `test_vulkan_backend`：真实 Vulkan 后端 M1～M9 全量端到端测试（开启 `VK_LAYER_KHRONOS_validation` 零报错验证）
  - `test_graphics_architecture`：《渲染架构设计文档》M1～M5 全契约与真实 Vulkan 多线程 Secondary / RenderGraph / GPU-Driven 端到端测试
  - `test_window_platform`：《平台与窗口设计文档》M1～M5 全契约自动化测试
  - `test_scene_renderer`：`SceneRenderer` 与 `RenderGraph` 端到端集成测试
  - `test_asset_pipeline`：着色器编译产物、Meshlet 切分完整性、glTF 2.0/GLB 与内置图像解码及真实 Vulkan glTF 端到端测试
  - `test_hiz_occlusion_culling`：`RA-R-02` `DrawIndexedIndirectCount` 与 `ReadbackManager` Buffer 异步回读契约测试，以及 Vertex + `DrawIndexedIndirectCount` 与 Meshlet Task+Mesh 双路径两阶段 Hi-Z 遮挡剔除、零闪现补绘与异步 GPU 真实统计回读像素一致验证
  - `test_lighting_postprocess`：Compute IBL、TBN 法线贴图（含 Vertex/Meshlet 一致性）、动态多点光源零阻塞切换、4-tap 软阴影 + 3×3 双边降噪、5 级 Mip-Chain Bloom、TAA 时域收敛及全栈 Resize 稳定性真实 Vulkan 端到端测试
  - `test_m10_photoreal_quality`：M10 真实感画质闭环测试（Radiance `.hdr` RLE/Raw 编解码与 `studio_sunset.hdr` 外部 IBL/Skybox、硬件 `RGBA8UnormSrgb` 与 Mipmap/各向异性过滤、GTAO 独立与叠加 RayQuery 接触遮蔽、Compute 自动曝光亮暗场景收敛及全栈 Resize 稳定性）
  - `test_m11_profiler_debug_views`：M11 GPU Pass 级时间戳剖析器（Null + Adreno 840 + Lavapipe）、Graphviz DOT / Mermaid / Chrome Tracing JSON 导出与 8 种 `DebugViewMode` 像素级往返一致性测试
  - `test_m12_ssr_csm_clustered`：M12 3 级 CSM 级联阴影（无光追硬件路径）、Clustered Forward+ 64 盏动态点光/聚光灯与分簇热力图、Hi-Z SSR 屏幕空间反射及全栈 24-Pass Resize 稳定性双端实测
  - `test_m13_animation_skinning`：M13 glTF 2.0 节点层级/蒙皮/关键帧（`STEP`/`LINEAR`/`CUBICSPLINE`）单测、GPU Compute 骨骼蒙皮形变/循环/暂停一致性、RayQuery 动态 BLAS 重建与 3 级 CSM 实时移动阴影追踪及 `--ultra` 全栈（含 Lavapipe Mesh Shader）与 Resize 验证
  - `test_m14_volumetric_motion_vectors`：M14 逐像素动态运动矢量（静止相机下捕获骨骼/陀螺环形变速度）、运动矢量补偿 TAA 抗残影验证、Froxel 3D 体积雾（RayQuery TLAS 与 3 级 CSM 双路径实时光束 + Clustered 聚光灯锥）及 30-Pass `--ultra` 双端 Resize 零验证错误实测
  - `test_m15_gi_clearcoat_transmission`：M15 glTF 2.0 清漆/折射解析单测、SSGI+RayQuery 实时动态冷暖彩色间接光渗色与动态响应、双层 Clearcoat 高光与 Snell 物理玻璃折射验证及 35-Pass `--ultra`（含 Lavapipe Mesh Shader）双端 Resize 零验证错误实测
  - `test_m16_cinematic_postprocess`：M16 AgX/AgX-Punchy/ACES 色调映射与 4 套 3D Color Grading LUT、Tile-based 逐像素动态运动模糊（含静态快路径）、物理散景景深 DOF 与 CoC 热力图、TAAU 67%/50% 时域超分与 40-Pass `--cinematic` 全栈双端 Resize 零验证错误实测
  - `test_m17_hybrid_rt_reflections_local_shadows`：M17 混合 SSR→RayQuery 硬件光追反射（含 `RT-REFL` 来源诊断视图）、RayQuery 与 2×2 透视阴影图集双路径局部光源实时阴影、Froxel 3D 体积雾局部聚光灯阴影光束及 43-Pass `--cinematic` 全栈双端 Resize 零验证错误实测
  - `test_m18_interactive_debug_ui`：M18 零依赖即时模式 `DebugUiContext` 交互/拖拽/折叠/滚动/输入捕获契约、`ScenePreset` JSON 往返序列化与文件 I/O、Vulkan 零重建实时调参（太阳角/调色/雾）与交互 UI 合批绘制像素验证及平台 FileDrop 热重载回调链路验证
  - `test_m19_svgf_advanced_materials`：M19 glTF 2.0 四大高级材质扩展（`volume`/`sheen`/`anisotropy`/`iridescence`）解析与 GPU 实机渲染像素验证、SVGF 方差引导时空降噪（GI 3 级 À-Trous Wavelet + 混合 RT 反射降噪 + `VARIANCE` 调试视图）及 45-Pass `--cinematic` 全栈双端 Resize 零验证错误实测
  - `test_m20_ktx2_lod_stress`：M20 KTX2 v2 编解码往返与真机硬件 ASTC（4×4/6×6/8×8，UNORM & sRGB）+ BC7 完整 Mip 链解码精度验证、`SceneRenderer` 压缩 PBR 纹理 4×～15.5× 显存节省对比、GPU-Driven 3 级几何 LOD 实时挑选/LOD Bias 响应/`LOD` 第 17 调试视图像素验证及 10,000 实例两阶段 Hi-Z + `DrawIndexedIndirectCount` + 3 级 CSM 压力场景 Resize 实测
  - `test_m21_visibility_buffer`：M21 Visibility Buffer 与 Forward+ 零重建热切换像素级一致性对比、glTF 2.0 高阶材质 + Surface MRT（SSR/GI/SVGF）集成、`VIS-BUF` 第 18 逐三角形马赛克调试视图以及 10,000 实例 3 级 LOD + 两阶段 Hi-Z 压力场景实机对比与 Resize 验证
  - `test_m22_atmosphere_clouds`：M22 Hillaire 2020 多次散射大气正午蓝天→黄金日落→星空深夜物理色温演化与零重建热切换、实时 3D 光线步进体积云覆盖率/密度响应/时域收敛稳定性与第 19 诊断视图 `CLOUDS`，以及 Visibility Buffer + 物理大气 + 体积云 + 动态昼夜循环 + `ScenePreset` JSON 往返 + 动态 Resize 全栈双端验证
  - `test_m23_fft_ocean`：M23 GPU Compute 2D Radix-2 FFT 物理海洋零重建热切换与波浪色散演进动画、动态风速重建 Phillips 频谱 / 浪高 / 浑浊度响应与第 20 诊断视图 `WATER`，以及 Visibility Buffer + Hillaire 大气 + 3D 体积云 + FFT 海洋正午/日落海天联动 + `ScenePreset` JSON 往返 + 动态 Resize 全栈双端验证
  - `test_e1_engine_core_ecs`：XTEngine E1 核心运行时与 ECS 契约套件（`JobSystem` 并发与防死锁嵌套 Wait、`EventBus`、`VFS`、`FixedClock` 防死亡螺旋、64-bit 代际安全 `EntityId`、环检测与 10,000 实体 3 级层级 `0.45 ms` 基准、`.scene.json` 全组件无损往返）
  - `test_e1_render_scene_bridge`：XTEngine E1 零重建动态实体池与 `RenderSceneBridge` 真实 Vulkan 端到端测试（Cube/Sphere/Cylinder/Plane 四图元动态增删、父子运动插值、多光源注入、销毁槽位复用、运行期 JSON 热重载与动态 Resize 像素验证）
  - `test_e2_async_asset_streaming`：XTEngine E2 异步流式资产管线真实 Vulkan 端到端测试（128-bit `AssetId` 去重、`JobSystem` 并发解码 4 个 `.glb` + `.hdr` + ASTC4x4 KTX2、帧预算 GPU Mega-Buffer + BLAS 流式上传、占位立方体→真实 glTF 像素级无缝切换、6 轮加载卸载零泄漏回收、`FileWatcher` 磁盘热重载像素验证与 `.scene.json` 往返）
  - `test_e3_editor_gizmo_pie`：XTEngine E3 内置 3D 场景编辑器真实 Vulkan 端到端测试（1×1 Visibility Buffer 异步像素拾取与解析射线 100% 一致性及天空未命中、3D Gizmo 三轴拖拽与 Undo/Redo 命令栈、删除恢复、PIE 编辑态 100% 逐字节无损回滚与单 DrawCall 编辑器/Gizmo 叠加像素校验）
  - `test_e4_physics_buoyancy`：XTEngine E4 物理引擎、角色控制器与 M23 FFT 海洋浮力真实 Vulkan 端到端测试（Dynamic BVH + Sphere/OBB/Capsule 射线与掩码校验、300 步刚体堆叠逐比特确定性与休眠/撞击唤醒、200 动态刚体 `< 2.0 ms/step` 性能基准、KCC 0.26m 自动迈台阶/24° 静态网格爬坡/65° 陡坡与高墙阻挡、解析波浪多点浮力摇摆与 `.scene.json` 往返、以及真实 GPU M23 FFT 海洋位移场非阻塞回读驱动小艇起伏 + PIE 无损回滚）
  - `test_e5_animation_fsm_ik`：XTEngine E5 动画状态机、混合树、骨骼遮罩与 2-Bone IK 真实 Vulkan 端到端测试（1D Idle/Walk/Run 相位同步混合、2D 5 点 Johansen 梯度带混合、FSM 平滑 Cross-Fade 与脚步/挥手事件帧、上身 `BoneMask` 100% 下肢隔离、解析 2-Bone IK `< 0.0002 mm` 精度与 LookAt 解剖限位、物理 Raycast `0.24m` 台阶双脚贴合 IK 与 `.scene.json` 无损往返、以及通过 `SetExternalBonePalette` 驱动真实 M13 GPU Compute 蒙皮 glTF 机械臂像素校验）
  - `test_e6_spatial_audio`：XTEngine E6 3D 空间音频引擎契约与硬件探测套件（Wait-Free SPSC 队列 40,000 次并发无锁 FIFO 校验、零依赖 WAV PCM16 往返编解码与 VFS 流式加载及 6 轨程序化港口声库校验、3D 等功率立体声像 / 反距离衰减 / 八度空气吸收 LPF / 渲染 PCM 物理多普勒频移实测、4 混音总线静音与 ECS `AudioSource`/`AudioListener` `.scene.json` 无损往返，以及 Android `libaaudio.so` 48kHz 真机硬件输出与 `NullAudio` 生命周期校验）
  - `test_e7_reflect_hotreload`：XTEngine E7 组件反射与 C++ `.so` 玩法热重载契约套件（16 类内置 ECS 组件反射注册/跨组件属性读写与 `onPostEdit`、通用反射 JSON 往返与 `ReflectedComponentCommand` Undo/Redo、`ScriptBehaviorComponent` `.scene.json` 无损往返、现场编译 `v1 → v2` `.so` 影子拷贝热重载亚毫秒切换与世界状态零丢失、损坏二进制 / ABI 失配 / `onLoad` 失败三重事务回滚恢复，以及 `build/libharbor_gameplay.so` 实测联动）
  - `test_e8_playable_demo`：XTEngine E8 端到端可玩 3D 示范与全引擎长稳压测套件（完整 KCC 漫游/脚步 3D 音频/帆船驾驶 9.9m/海上信标收集/途中 `.so` 热重载保活流程 + 真实 Vulkan 1280×720 120 帧全栈压测：同步运行 M1～M23 与 E1～E7、60 代 GPU FFT 海洋高度回读驱动 `0.55m` 帆船起伏、1×1 VisBuf 拾取、日落→暴风夜→正午动态渲染、动态 Resize、PIE 100% 无损回滚，并在 Adreno 840 实测均帧 `8.86 ms` 验证 60+ FPS 目标）
  - `test_e9_gpu_particles`：XTEngine E9 / M24 GPU Compute 粒子特效与深度软粒子双端实机验证套件（`ParticleEmitterComponent` 17 字段反射与 `.scene.json` 无损往返、`ParticleSystem` `ENG-C-11` 32,768 池容量封顶、Workgroup 64× 共享内存原子归约仿真与 `DrawIndirect` Alpha+Additive 软粒子渲染、实机深度遮挡 0 漏画、`PARTICLES` 第 21 诊断视图、24K 压测与动态 Resize，Adreno 840 日落港全套 VFX 实测 `0.44 ms` 且与 Lavapipe 像素一致）
  - `test_e10_terrain_foliage`：XTEngine E10 / M25 实时 CDLOD 海岛地形、GPU Compute 风动植被与共享精确高度场物理双端实机验证套件（`TerrainComponent` 7 字段反射与 `.scene.json` 无损往返、`ENG-C-12` 500 随机子格点 CPU/GPU 误差 `0.000 mm` 与 2D DDA Raycast 误差 `0.0067 mm`、动态刚体稳态落点 `-0.47 mm` 与 KCC 沿西沙滩坡道平滑爬坡、CDLOD 4 层生态混合 + 万株风动 5 叶草丛 + `TERRAIN` 第 22 诊断视图 + 零 `WaitIdle` 动态种子重建与 Resize，Adreno 840 实测 `TerrainFoliagePass = 1.55 ms` 且与 Lavapipe 像素一致）
  - `test_e11_navmesh_ai_boids`：XTEngine E11 AI 导航（NavMesh + A\* + Funnel + RVO）、行为树与 3D Boids 生态验证套件（`NavAgentComponent`/`BoidAgentComponent` 反射与 `.scene.json` 无损往返、102×88 港口+岛屿 NavMesh 烘焙 `2.30 ms`、`ENG-C-13` 确定性寻路与深水/陡坡过滤 + 不可达优雅失败、RVO 对向无碰避让、行为树驱动守望者 NPC 巡逻↔挥手迎宾切换及 64 只海鸥 Boids 并行更新实测 `0.041–0.078 ms/tick < 0.3 ms`）
  - `test_e12_sdf_ui_prefab`：XTEngine E12 零依赖 TrueType/SDF 中英文矢量字体、Flex 弹性布局 UI 与 `.prefab.json` 反射覆写验证套件（UTF-8 解码与畸形字节安全容错、系统拉丁+中文 TTF 精确 SDF 栅格化与 16 槽 LRU 淘汰压测、Flex 弹性布局与 `SafeAreaInsets` 命中检测、第 21 类反射组件 `PrefabInstanceComponent` `.scene.json` 往返与原型同步传播 `ENG-C-14`，以及 Adreno 840 & Lavapipe 双端单 DrawCall 双语 SDF UI 渲染、帧内零 `WaitIdle` 动态图集重上传与动态 Resize 像素一致验证）
  - `test_e13_mobile_polish`：XTEngine E13 Android 原生实机精品化验证套件（Vulkan `PipelineCache` 含 GPU/UUID/校验和持久化热启与比特翻转/异卡 UUID/截断三重损坏静默自愈 `ENG-C-15`、Adreno 840 实测 542.9 KB 缓存 `53.3 ms << 400 ms`、M16/E13 DRS `0.70↔1.0` 闭环收敛与 60/90/120Hz `FramePacer`、双指捏合缩放/一键沉浸折叠 HUD/触觉微震以及 5 轮模拟 Android 后台暂停/表面重建/3D 音频无缝恢复零泄漏压测）
  - `test_e14_wake_ecology_decals`：XTEngine E14 / M27 GPU `256×256` 浅水波互动尾迹（300 帧 CFL 零 NaN 稳态）、95 株海岛风动生态 Instancing 与物理/NavMesh 100% 同源（`ENG-C-16`）、CDLOD 地形接影融合、屏幕空间 256 枚 OBB 投影贴花与 `WAKE` 第 23 诊断视图双端验证套件
  - `test_e15_pak_streaming_savegame`：XTEngine E15 零依赖 `.xtpak` 资产归档（`xtcook` + `FastLz` + `Vfs::MountPak`/`MountPakMemory` 优先级热覆写 + 1-bit CRC32 损坏拦截）、`WorldPartitionSystem` 3×3 九宫格滞回流式与 HLOD 切换（零 `WaitIdle`/零泄漏）以及 `SaveGameManager` 4 槽位原子存档/断电 `.tmp` 隔离与 1-bit 损坏保护双端验证套件

## 构建与运行

默认构建并运行全部 41 套契约/Vulkan 端到端测试、`xtcook`、`libharbor_gameplay.so`、`window_app` 与 `engine_demo`：

```bash
make test
# 打包并校验单文件 .xtpak 资产归档，并直接从 .xtpak 启动日落港示范：
./build/xtcook pack assets build/harbor.xtpak --prefix assets
./build/xtcook verify build/harbor.xtpak
./build/engine_demo --pak build/harbor.xtpak --frames 6
# 在多 ICD 环境中按需指定 Lavapipe 覆盖全特性（Mesh/Task + RayTracingPipeline + RayQuery）：
VK_ICD_FILENAMES=$PREFIX/share/vulkan/icd.d/lvp_icd.aarch64.json ./build/test_vulkan_backend
# 启动 XTEngine 交互式引擎示范（支持 +/- 实时增删 ECS 实体，S/L 读写 .scene.json，Tab 显隐检查器）：
make USE_GLFW=1 build/engine_demo
DISPLAY=:0 ./build/engine_demo

# 在 Termux 中原地编译并签名独立 Android 原生窗口 APK（零 Java NativeActivity + VK_KHR_android_surface + 单文件 assets/harbor.xtpak 零解压直挂）：
make android-apk
# 输出签名安装包：build/XTEngine.apk（可复制到 /sdcard/Download/XTEngine.apk 点击安装，支持多点触控虚拟摇杆、拖拽视角、多槽原子存档与原生 AAudio 3D 音效）
```

重新编译并校验全部 `engine/shaders/` 下的 GLSL 着色器（需安装 `glslangValidator` 与 `spirv-val`）：

```bash
make shaders
```

以自定义 glTF / GLB 模型或 `--ultra` 全特性模式运行 `window_app`（在已安装 GLFW 或 SDL2 开发库的桌面环境中可叠加 `USE_GLFW=1` 或 `USE_SDL2=1` 开启原生窗口）：

```bash
./build/window_app --gltf assets/models/gi_clearcoat_glass_showcase.glb --hdr assets/env/studio_sunset.hdr --ultra
# 开启桌面 / Termux:X11 原生窗口（真窗口默认开启自动环绕与交互式调试 UI 面板，Tab/H 显隐面板，支持拖放 .glb/.hdr/.json 热重载与一键保存/加载预设，1-9/I/R/L/B/F/T/C/U 零重建切换特性，M/N 控制动画，V 切 15 种调试视图）：
make USE_GLFW=1 build/window_app
DISPLAY=:0 ./build/window_app --gltf assets/models/gi_clearcoat_glass_showcase.glb --hdr assets/env/studio_sunset.hdr --cinematic --render-scale 0.75 --ui
```

使用 CMake（自动探测本机 GLFW / SDL2）：

```bash
cmake -B build && cmake --build build && ctest --test-dir build --output-on-failure
./build/window_app --gltf assets/models/pbr_showcase.glb --ultra
```
