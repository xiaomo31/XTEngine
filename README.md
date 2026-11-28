# RHI v1.0 参考实现（含 Null、Vulkan 1.3 后端与 GLFW/SDL2 窗口主循环）

依据《RHI 设计文档 v1.0（正式冻结）》实现的 C++20 抽象层、Null 契约后端、Vulkan 1.3 后端、受控平台层 WSI/SwapChain/窗口宿主（GLFW/SDL2/Headless）、最小渲染器与自动化测试套件。

## 目录结构

- `rhi/core/`：句柄、错误码、基础枚举、`Caps` 完整性校验、`FormatInfo`、全量描述结构（仅依赖标准库）
- `rhi/api/`：全部纯虚接口定义（仅依赖 `rhi/core`）
- `rhi/backends/device_factory.cpp`：后端路由分发（`Null` / `Vulkan` / `Auto`）
- `rhi/backends/null/`：完整覆盖 M1～M9 契约的 Null 后端
- `rhi/backends/vulkan/`：真实 Vulkan 1.3 后端（支持 `VK_KHR_surface` / `VK_KHR_swapchain`、Timeline Semaphore、`vkQueueSubmit2`、`vkCmdPipelineBarrier2`、Dynamic Rendering）
- `rhi/platform/`：受控平台层 `NullSwapChain`、`VulkanSwapChain`、`vulkan_wsi` 表面桥接与 `window_host`（自动适配 GLFW / SDL2 / Headless）
- `renderer/`：M2 最小绘制闭环 `MinimalRenderer`（零原生类型、帧内零 `WaitIdle`）
- `examples/window_app/main.cpp`：完整窗口主循环示例（含最小化跳过、Resize、`SwapChainOutOfDate` 与 `DeviceLost` 处理）
- `scripts/ci_check.py`：T-01 原生类型与 `WaitIdle` CI 扫描脚本
- `tests/`：M1～M9 Null 契约测试 + `test_vulkan_backend` 真实 Vulkan 1.3 端到端测试

## 构建与运行

默认构建并运行全部测试（含 `window_app`）：

```bash
make test
```

在已安装 GLFW 或 SDL2 开发库的桌面环境中开启窗口模式：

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
