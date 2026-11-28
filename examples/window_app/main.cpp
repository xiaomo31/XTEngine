#include <iostream>
#include <memory>

#include "renderer/minimal_renderer.h"
#include "rhi/core/rhi.h"
#include "rhi/platform/null_swapchain.h"
#include "rhi/platform/vulkan_swapchain.h"
#include "rhi/platform/vulkan_wsi.h"
#include "rhi/platform/window_host.h"

int main() {
    // 1. 创建平台窗口宿主（编译期自动选择 GLFW / SDL2，无窗口库时回退 Headless）
    rhi::platform::WindowDesc winDesc{};
    winDesc.width = 1280;
    winDesc.height = 720;
    winDesc.title = "RHI v1.0 Window Loop Demo";
    winDesc.headlessMaxFrames = 5;

    std::unique_ptr<rhi::platform::WindowHost> host;
    rhi::Result r = rhi::platform::CreateWindowHost(winDesc, host);
    if (!r.ok()) {
        std::cerr << "CreateWindowHost failed: " << r.message << "\n";
        return 1;
    }

    const bool hasRealWindow = (host->GetBackend() != rhi::platform::WindowBackend::Headless);
    const char* winName = (host->GetBackend() == rhi::platform::WindowBackend::Glfw)
                              ? "GLFW"
                              : (host->GetBackend() == rhi::platform::WindowBackend::Sdl2
                                     ? "SDL2"
                                     : "Headless");
    std::cout << "[WindowApp] Window backend: " << winName << "\n";

    // 2. 配置 Vulkan WSI 扩展并创建 RHI Device
    rhi::DeviceDesc devDesc{};
    devDesc.framesInFlight = 2;
    devDesc.enableStats = true;
    devDesc.appName = "RHI_Window_Demo";

    if (hasRealWindow) {
        rhi::platform::VulkanWsiConfig wsi{};
        wsi.enablePresentation = true;
        wsi.requiredInstanceExtensions = host->GetRequiredVulkanExtensions();
        rhi::platform::SetVulkanWsiConfig(wsi);
        devDesc.backend = rhi::BackendType::Vulkan;
    } else {
        devDesc.backend = rhi::BackendType::Null;
    }

    std::unique_ptr<rhi::Device> device;
    r = rhi::CreateDevice(devDesc, device);
    if (!r.ok()) {
        std::cerr << "CreateDevice failed: " << r.message << "\n";
        return 1;
    }
    std::cout << "[WindowApp] RHI Device: " << device->GetAdapterInfo().name
              << " (apiVersion=" << device->GetCaps().apiVersion
              << ", dynamicRendering=" << (device->GetCaps().dynamicRendering ? "on" : "off") << ")\n";

    // 3. 平台层创建 Surface 与 SwapChain（所有权移交 Device）
    rhi::Handle<rhi::SwapChain> swapChain{};
    const rhi::Extent2D fbSize = host->GetFramebufferSize();
    if (hasRealWindow) {
        void* vkSurface = nullptr;
        r = host->CreateVulkanSurface(*device, &vkSurface);
        if (!r.ok()) {
            std::cerr << "CreateVulkanSurface failed: " << r.message << "\n";
            (void)device->Shutdown();
            return 1;
        }
        bool canPresent = false;
        r = rhi::platform::CheckQueueSurfaceSupport(*device, rhi::QueueType::Graphics, vkSurface,
                                                    &canPresent);
        if (!r.ok() || !canPresent) {
            std::cerr << "Graphics queue does not support presenting to surface\n";
            rhi::platform::DestroyVulkanSurface(*device, vkSurface);
            (void)device->Shutdown();
            return 1;
        }
        rhi::platform::VulkanSwapChainCreateDesc scDesc{};
        scDesc.vkSurfaceKHR = vkSurface;
        scDesc.width = fbSize.width;
        scDesc.height = fbSize.height;
        scDesc.imageCount = 2;
        scDesc.format = rhi::Format::BGRA8Unorm;
        scDesc.presentMode = rhi::PresentMode::Fifo;
        scDesc.ownsSurface = true;  // 保证 SwapChain 先于 VkSurfaceKHR 与 VkInstance 销毁
        r = rhi::platform::CreateVulkanSwapChain(*device, scDesc, swapChain);
    } else {
        rhi::platform::NullSwapChainCreateDesc scDesc{};
        scDesc.width = fbSize.width;
        scDesc.height = fbSize.height;
        scDesc.imageCount = 2;
        scDesc.format = rhi::Format::RGBA8Unorm;
        r = rhi::platform::CreateNullSwapChain(*device, scDesc, swapChain);
    }
    if (!r.ok()) {
        std::cerr << "CreateSwapChain failed: " << r.message << "\n";
        (void)device->Shutdown();
        return 1;
    }

    // 4. 初始化渲染器（renderer 层零原生类型）
    renderer::MinimalRenderer renderer(*device, swapChain);
    r = renderer.Initialize();
    if (!r.ok()) {
        std::cerr << "MinimalRenderer::Initialize failed: " << r.message << "\n";
        (void)device->Shutdown();
        return 1;
    }

    // 5. 窗口主循环（含最小化跳过、Resize 与 SwapChainOutOfDate 恢复）
    uint64_t frameIndex = 0;
    while (true) {
        host->PollEvents();
        if (host->ShouldClose()) break;

        rhi::SwapChain* sc = device->GetSwapChain(swapChain);
        if (host->ConsumeResized()) {
            rhi::Extent2D sz = host->GetFramebufferSize();
            (void)sc->Resize(sz.width, sz.height);
        }
        // 最小化时跳过绘制（4.9 & Q-129）
        if (sc->GetExtent().width == 0 || sc->GetExtent().height == 0) {
            continue;
        }

        r = renderer.RenderFrame(frameIndex);
        if (r.code == rhi::ErrorCode::Timeout || r.code == rhi::ErrorCode::NotReady) {
            continue;
        }
        if (r.code == rhi::ErrorCode::SwapChainOutOfDate) {
            rhi::Extent2D sz = host->GetFramebufferSize();
            (void)sc->Resize(sz.width, sz.height);
            continue;
        }
        if (r.code == rhi::ErrorCode::DeviceLost) {
            std::cerr << "[WindowApp] Device lost detected (see spec 5.15 recovery protocol)\n";
            break;
        }
        if (!r.ok()) {
            std::cerr << "[WindowApp] RenderFrame error: " << r.message << "\n";
            break;
        }
        ++frameIndex;
    }

    std::cout << "[WindowApp] Rendered " << frameIndex << " frames cleanly.\n";

    // 6. 显式退出协议（WaitIdle -> Shutdown -> reset，见 3.3 & C-28）
    renderer.ShutdownResources();
    (void)device->WaitIdle();
    (void)device->Shutdown();
    device.reset();
    host.reset();
    return 0;
}
