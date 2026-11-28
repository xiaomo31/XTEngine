#include "rhi/platform/vulkan_wsi.h"

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "rhi/backends/vulkan/vk_internal.h"

namespace rhi::platform {

namespace {

std::mutex g_wsiConfigMutex;
bool g_wsiEnablePresentation = false;
std::vector<std::string> g_wsiExtStorage;
std::vector<const char*> g_wsiExtPtrs;

// 平台表面创建结构（符合 Khronos Vulkan WSI 规范布局，用于无平台 SDK 头文件时动态调用）
struct VkXlibSurfaceCreateInfoKHR_ABI {
    uint32_t sType;  // 1000004000
    const void* pNext;
    uint32_t flags;
    void* dpy;
    unsigned long window;
};
struct VkXcbSurfaceCreateInfoKHR_ABI {
    uint32_t sType;  // 1000005000
    const void* pNext;
    uint32_t flags;
    void* connection;
    uint32_t window;
};
struct VkWaylandSurfaceCreateInfoKHR_ABI {
    uint32_t sType;  // 1000006000
    const void* pNext;
    uint32_t flags;
    void* display;
    void* surface;
};
struct VkWin32SurfaceCreateInfoKHR_ABI {
    uint32_t sType;  // 1000009000
    const void* pNext;
    uint32_t flags;
    void* hinstance;
    void* hwnd;
};
struct VkMetalSurfaceCreateInfoEXT_ABI {
    uint32_t sType;  // 1000217000
    const void* pNext;
    uint32_t flags;
    const void* pLayer;
};

using PFN_CreateGenericSurface = VkResult (*)(VkInstance, const void*,
                                              const VkAllocationCallbacks*, VkSurfaceKHR*);

}  // namespace

void SetVulkanWsiConfig(const VulkanWsiConfig& config) {
    std::lock_guard<std::mutex> lock(g_wsiConfigMutex);
    g_wsiEnablePresentation = config.enablePresentation;
    g_wsiExtStorage.clear();
    g_wsiExtPtrs.clear();
    for (const char* ext : config.requiredInstanceExtensions) {
        if (ext && ext[0] != '\0') {
            g_wsiExtStorage.emplace_back(ext);
        }
    }
    g_wsiExtPtrs.reserve(g_wsiExtStorage.size());
    for (const auto& s : g_wsiExtStorage) {
        g_wsiExtPtrs.push_back(s.c_str());
    }
}

VulkanWsiConfig GetVulkanWsiConfig() {
    std::lock_guard<std::mutex> lock(g_wsiConfigMutex);
    VulkanWsiConfig cfg{};
    cfg.enablePresentation = g_wsiEnablePresentation;
    cfg.requiredInstanceExtensions = g_wsiExtPtrs;
    return cfg;
}

Result CreateVulkanSurfaceFromNativeWindow(Device& device, const NativeWindowDesc& win,
                                           void** outVkSurfaceKHR) {
    if (!outVkSurfaceKHR) {
        return Result::Failure(ErrorCode::InvalidArgument, "outVkSurfaceKHR is null");
    }
    *outVkSurfaceKHR = nullptr;
    auto* vkd = dynamic_cast<vulkan_backend::VulkanDevice*>(&device);
    if (!vkd) {
        return Result::Failure(ErrorCode::Unsupported, "Device is not VulkanDevice");
    }
    Result r = vkd->CheckUsable();
    if (!r.ok()) return r;
    if (!win.window || win.system == NativeWindowSystem::None) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid NativeWindowDesc");
    }

    const auto& gp = vulkan_backend::LoadVulkanGlobalProcs();
    VkInstance inst = vkd->GetVkInstance();
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkResult vr = VK_ERROR_EXTENSION_NOT_PRESENT;

    switch (win.system) {
        case NativeWindowSystem::Xlib: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                gp.vkGetInstanceProcAddr(inst, "vkCreateXlibSurfaceKHR"));
            if (!fn) return Result::Failure(ErrorCode::Unsupported, "VK_KHR_xlib_surface not enabled");
            VkXlibSurfaceCreateInfoKHR_ABI ci{1000004000u, nullptr, 0, win.display,
                                              reinterpret_cast<unsigned long>(win.window)};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::Xcb: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                gp.vkGetInstanceProcAddr(inst, "vkCreateXcbSurfaceKHR"));
            if (!fn) return Result::Failure(ErrorCode::Unsupported, "VK_KHR_xcb_surface not enabled");
            VkXcbSurfaceCreateInfoKHR_ABI ci{
                1000005000u, nullptr, 0, win.display,
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(win.window))};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::Wayland: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                gp.vkGetInstanceProcAddr(inst, "vkCreateWaylandSurfaceKHR"));
            if (!fn) {
                return Result::Failure(ErrorCode::Unsupported, "VK_KHR_wayland_surface not enabled");
            }
            VkWaylandSurfaceCreateInfoKHR_ABI ci{1000006000u, nullptr, 0, win.display, win.window};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::Win32: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                gp.vkGetInstanceProcAddr(inst, "vkCreateWin32SurfaceKHR"));
            if (!fn) return Result::Failure(ErrorCode::Unsupported, "VK_KHR_win32_surface not enabled");
            VkWin32SurfaceCreateInfoKHR_ABI ci{1000009000u, nullptr, 0, win.display, win.window};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::MetalLayer: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                gp.vkGetInstanceProcAddr(inst, "vkCreateMetalSurfaceEXT"));
            if (!fn) return Result::Failure(ErrorCode::Unsupported, "VK_EXT_metal_surface not enabled");
            VkMetalSurfaceCreateInfoEXT_ABI ci{1000217000u, nullptr, 0, win.window};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        default:
            return Result::Failure(ErrorCode::InvalidArgument, "Unknown NativeWindowSystem");
    }

    if (vr != VK_SUCCESS) {
        return vulkan_backend::VkResultToRhi(vr, "vkCreate*SurfaceKHR");
    }
    *outVkSurfaceKHR = surface;
    return Result::Success();
}

void DestroyVulkanSurface(Device& device, void* vkSurfaceKHR) {
    if (!vkSurfaceKHR) return;
    auto* vkd = dynamic_cast<vulkan_backend::VulkanDevice*>(&device);
    if (!vkd || !vkd->GetVkInstance() || !vkd->Ip().vkDestroySurfaceKHR) return;
    vkd->Ip().vkDestroySurfaceKHR(vkd->GetVkInstance(),
                                  reinterpret_cast<VkSurfaceKHR>(vkSurfaceKHR), nullptr);
}

Result CheckQueueSurfaceSupport(Device& device, QueueType queueType, void* vkSurfaceKHR,
                                bool* outSupported) {
    if (!outSupported || !vkSurfaceKHR) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid arguments");
    }
    *outSupported = false;
    auto* vkd = dynamic_cast<vulkan_backend::VulkanDevice*>(&device);
    if (!vkd) return Result::Failure(ErrorCode::Unsupported, "Device is not VulkanDevice");
    Result r = vkd->CheckUsable();
    if (!r.ok()) return r;
    if (!vkd->Ip().vkGetPhysicalDeviceSurfaceSupportKHR) {
        return Result::Failure(ErrorCode::Unsupported, "VK_KHR_surface not enabled");
    }
    auto* q = vkd->FindQueueByType(queueType);
    if (!q) return Result::Failure(ErrorCode::Unsupported, "Requested queue not present on device");

    VkBool32 supported = VK_FALSE;
    VkResult vr = vkd->Ip().vkGetPhysicalDeviceSurfaceSupportKHR(
        vkd->GetVkPhysicalDevice(), q->GetFamilyIndex(),
        reinterpret_cast<VkSurfaceKHR>(vkSurfaceKHR), &supported);
    if (vr != VK_SUCCESS) {
        return vulkan_backend::VkResultToRhi(vr, "vkGetPhysicalDeviceSurfaceSupportKHR");
    }
    *outSupported = (supported == VK_TRUE);
    return Result::Success();
}

}  // namespace rhi::platform
