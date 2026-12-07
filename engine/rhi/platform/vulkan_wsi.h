#pragma once

#include <cstdint>

#include "engine/rhi/core/device.h"

namespace rhi::platform {

enum class NativeWindowSystem : uint32_t {
    None = 0,
    Xlib,
    Xcb,
    Wayland,
    Win32,
    MetalLayer,
    Android,
};

struct NativeWindowDesc {
    NativeWindowSystem system = NativeWindowSystem::None;
    void* display = nullptr;  // Xlib Display* / XCB xcb_connection_t* / Wayland wl_display* / Win32 HINSTANCE
    void* window = nullptr;   // Xlib Window / XCB xcb_window_t / Wayland wl_surface* / Win32 HWND / CAMetalLayer* / ANativeWindow*
};

// 平台层创建 VkSurfaceKHR（供未接入 GLFW/SDL 时从原生窗口句柄直接创建）；
// 若使用 GLFW/SDL，可直接通过 WindowHost::CreateVulkanSurface 创建并传入 Device::CreateSwapChain
[[nodiscard]] Result CreateVulkanSurfaceFromNativeWindow(Device& device,
                                                         const NativeWindowDesc& win,
                                                         void** outVkSurfaceKHR);

// 销毁由平台层创建的 VkSurfaceKHR（须在对应 SwapChain 销毁之后、Device::Shutdown 之前调用）
void DestroyVulkanSurface(Device& device, void* vkSurfaceKHR);

// 查询指定队列是否支持向该 VkSurfaceKHR 呈现（包装 vkGetPhysicalDeviceSurfaceSupportKHR）
[[nodiscard]] Result CheckQueueSurfaceSupport(Device& device, QueueType queueType,
                                              void* vkSurfaceKHR, bool* outSupported);

}  // namespace rhi::platform
