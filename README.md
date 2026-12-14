# XTEngine

现代 **C++20** 零重型外部依赖跨平台 3D 游戏引擎与高阶 RHI 渲染架构，已完成 **Phase 1–3 全量 18 个引擎里程碑（E1–E18）** 与 **M1–M28 全量高阶渲染管线**，支持 **Linux 桌面** 与 **Android 原生零 Java `NativeActivity` APK** 双端实机运行。

## 核心特性

- **RHI & 渲染管线（`engine/source/rhi/`, `engine/source/renderer/`, `engine/shaders/`）**：
  - Null / Vulkan 1.4 后端、声明式 `RenderGraph`（DAG 异步计算重叠 + 瞬态别名 + GPU Profiler）、94 份 GLSL 450/460 着色器（`glslangValidator` + `spirv-val` CI 校验）。
  - 64-bit Visibility Buffer、两阶段 Hi-Z + 3 级 GPU-Driven LOD / Meshlet、KTX2 (ASTC/BC7)、完整 glTF 2.0 高阶 PBR（Clearcoat/Glass/Volume/Sheen/Anisotropy/Iridescence）与 GPU 骨骼蒙皮。
  - Hillaire 2020 大气与 3D 体积云、GPU Compute 2D FFT 物理海洋与浅水波互动尾迹、CDLOD 海岛地形与风动生态/草丛、GPU 软粒子、投影贴花、SVGF GI & 混合光追反射、硬件 `RayQuery` ReSTIR DI 千光源软阴影、TAAU/DRS/MotionBlur/DOF/AgX 与 24 种调试视图。
- **游戏引擎运行时（`engine/source/`）**：
  - Sparse-Set ECS & `RenderSceneBridge`、`JobSystem`、`VFS`（`assets://`、`game://`、`user://` + `.xtpak` 归档）、组件反射、异步流式资产与 `.prefab.json`。
  - 确定性 3D 物理（BVH / SI 刚体 / 关节 / 多核 XPBD 布料 / KCC / M23 海洋浮力）、动画状态机/混合树/2-Bone IK、无锁 3D 空间音频（`AAudio` / `ALSA` / `Null`）、`NavMesh`/行为树/3D Boids、中文 SDF 矢量字体 & Flex UI。
  - C++ `.so` 热重载 + 零依赖嵌入式脚本 VM `XTScript`、任务/中文分支对话、World Partition 流式分区、4 槽位原子存档、零依赖 POSIX UDP 局域网 ECS 联机同步与内置 3D 场景编辑器（PIE）。
- **跨平台解耦与独立发包**：
  - `engine/source/runtime/app_entry.h` + `entry/{desktop_main.cpp,android_main.cpp}` 通过 `CreateGameEntry()` 与游戏逻辑彻底解耦，`engine/scripts/ci_check.py` 强制四层单向依赖、零原生泄漏与零 `WaitIdle`。

## 目录结构

```text
XTEngine/
├── engine/                       # 自包含引擎本体（源码、着色器、共享资产、文档、测试、工具、脚本）
│   ├── source/                   # 全部 C++20 引擎模块（-Iengine/source 直接按模块名包含）
│   │   ├── rhi/                  # RHI 抽象核心、Null/Vulkan 后端与 WSI 平台层
│   │   ├── renderer/             # RenderGraph、Passes、资产解码与 SceneRenderer
│   │   ├── core/ ecs/ assets/ physics/ animation/ audio/ script/ gameplay/
│   │   ├── vfx/ terrain/ ai/ ui/ editor/ streaming/ net/ runtime/
│   │   └── third_party/          # 最小 vendored 头文件（含 Vulkan 1.3 C ABI）
│   ├── shaders/                  # 94 份 GLSL 450/460 着色器源码
│   ├── assets/                   # 引擎内置共享展示与测试资产（env/、models/，挂载为 assets://）
│   ├── docs/                     # 架构与技术设计文档（见 engine/docs/README.md）
│   ├── tests/                    # 44 套引擎契约与 Adreno/Lavapipe 双端 Vulkan 测试
│   ├── tools/                    # xtcook_main.cpp（.xtpak 离线多目录合包与校验 CLI）
│   └── scripts/                  # CI 静态守卫、着色器编译、资产生成与多平台打包脚本
├── games/
│   └── sunset_harbor/            # 旗舰 3D 开放世界游戏（src/、modules/、content/、platforms/{android,linux}/）
├── build/                        # (.gitignore) 编译中间缓存与开发测试二进制
├── dist/                         # (.gitignore) 各平台最终可分发安装包与 SHA256SUMS.txt
├── Makefile
├── CMakeLists.txt
└── CMakePresets.json
```

## 快速开始

### 构建与全量测试

```bash
# 编译并运行 CI 契约检查、94 份 Shader 校验、全部 44 套测试与 sunset_harbor 冒烟
make USE_GLFW=1 test

# 仅执行静态架构契约与 Shader 校验
make ci

# 启动 Sunset Harbor（支持 P 切 3D 编辑器、Tab 显隐 UI、E 登船、H 热重载 .so）
make USE_GLFW=1 build/sunset_harbor
DISPLAY=:0 ./build/sunset_harbor

# 使用 CMake Presets 构建
cmake --preset linux-release && cmake --build --preset linux-release
ctest --test-dir build/cmake-linux-release --output-on-failure
```

### 多平台打包（输出至 `dist/<game>/<platform>/`）

```bash
# Linux 自包含免安装绿包与 .tar.gz（脱离仓库直接运行 ./run.sh，自动挂载同目录 .xtpak 与 .so）
make USE_GLFW=1 package-linux
./dist/sunset_harbor/linux/sunset_harbor/run.sh --frames 6

# Android arm64-v8a 签名 APK（零 Java NativeActivity + 16KB 对齐 + 单文件 harbor.xtpak）
make package-android              # 兼容别名: make android-apk

# 一键打包全部已支持平台（Linux + Android）
make USE_GLFW=1 package

# 仅清理中间缓存 build/（保留 dist/ 成品包）；连同 dist/ 全清请用 make distclean
make clean
```

### 工具命令

```bash
# 重新编译并校验全部 GLSL 着色器 -> engine/source/renderer/generated/compiled_shaders.h
make shaders

# 离线多目录合包与校验 .xtpak
./build/xtcook pack games/sunset_harbor/content build/harbor.xtpak --add engine/assets ""
./build/xtcook verify build/harbor.xtpak
```

## 设计文档

详细架构边界、接口契约与里程碑记录请参阅 **[engine/docs/README.md](engine/docs/README.md)**：

- [引擎架构设计文档](engine/docs/引擎架构设计文档.md)（`ENG-`）
- [RHI 设计文档](engine/docs/RHI设计文档.md)（`RHI-`）
- [渲染架构设计文档](engine/docs/渲染架构设计文档.md)（`RA-`）
- [高阶渲染管线技术实现文档](engine/docs/高阶渲染管线技术实现文档.md)（`RA-` M10–M28）
- [平台与窗口设计文档](engine/docs/平台与窗口设计文档.md)（`WIN-`）
