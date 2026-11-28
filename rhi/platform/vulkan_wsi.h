#pragma once

#include <cstdint>
#include <span>

#include "rhi/core/device.h"

namespace rhi::platform {

// 平台层 Vulkan WSI 扩展配置（保持 rhi::DeviceDesc 平台中立，见设计文档 1.2 & 4.0）
struct VulkanWsiConfig {
    bool enablePresentation = false;  // true 时启用 VK_KHR_surface + 平台扩展 + VK_KHR_swapchain
    std::span<const char* const> requiredInstanceExtensions;  // 例如 glfwGetRequiredInstanceExtensions()
};

// 在 CreateDevice(BackendType::Vulkan) 前配置 WSI 扩展需求；传入默认构造恢复离屏模式
void SetVulkanWsiConfig(const VulkanWsiConfig& config);
VulkanWsiConfig GetVulkanWsiConfig();

enum class NativeWindowSystem : uint32_t {
    None = 0,
    Xlib,
    Xcb,
    Wayland,
    Win32,
    MetalLayer,
};

struct NativeWindowDesc {
    NativeWindowSystem system = NativeWindowSystem::None;
    void* display = nullptr;  // Xlib Display* / XCB xcb_connection_t* / Wayland wl_display* / Win32 HINSTANCE
    void* window = nullptr;   // Xlib Window / XCB xcb_window_t / Wayland wl_surface* / Win32 HWND / CAMetalLayer*
};

// 平台层创建 VkSurfaceKHR（供未接入 GLFW/SDL 时从原生窗口句柄直接创建）；
// 若使用 GLFW/SDL，可直接调用 glfwCreateWindowSurface / SDL_Vulkan_CreateSurface 并传入 CreateVulkanSwapChain
[[nodiscard]] Result CreateVulkanSurfaceFromNativeWindow(Device& device,
                                                         const NativeWindowDesc& win,
                                                         void** outVkSurfaceKHR);

// 销毁由平台层创建的 VkSurfaceKHR（须在对应 SwapChain 销毁之后、Device::Shutdown 之前调用）
void DestroyVulkanSurface(Device& device, void* vkSurfaceKHR);

// 查询指定队列是否支持向该 VkSurfaceKHR 呈现（包装 vkGetPhysicalDeviceSurfaceSupportKHR）
[[nodiscard]] Result CheckQueueSurfaceSupport(Device& device, QueueType queueType,
                                              void* vkSurfaceKHR, bool* outSupported);

}  // namespace rhi::platform
