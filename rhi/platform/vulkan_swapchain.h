#pragma once

#include "rhi/core/device.h"

namespace rhi::platform {

struct VulkanSwapChainCreateDesc {
    void* vkSurfaceKHR = nullptr;  // 平台窗口系统或 CreateVulkanSurfaceFromNativeWindow 创建的 VkSurfaceKHR
    uint32_t width = 1280;
    uint32_t height = 720;
    uint32_t imageCount = 2;
    Format format = Format::BGRA8Unorm;
    PresentMode presentMode = PresentMode::Fifo;
    TextureUsage extraUsage = TextureUsage::None;
    bool ownsSurface = false;  // true 时随 SwapChain 销毁自动调用 vkDestroySurfaceKHR（保证先于 VkInstance 释放）
};

// 受控平台适配层唯一出口：创建 Vulkan SwapChain 并经 Device::RegisterSwapChain 移交所有权
[[nodiscard]] Result CreateVulkanSwapChain(Device& device, const VulkanSwapChainCreateDesc& desc,
                                           Handle<SwapChain>& out);

}  // namespace rhi::platform
