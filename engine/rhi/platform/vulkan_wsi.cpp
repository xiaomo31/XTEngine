#include "engine/rhi/platform/vulkan_wsi.h"

#include <mutex>
#include <string>
#include <vector>

#include "vulkan/vulkan_abi.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace rhi::platform {

namespace {

PFN_vkGetInstanceProcAddr LoadVkGetInstanceProcAddr() {
    static std::mutex s_mutex;
    static PFN_vkGetInstanceProcAddr s_fn = nullptr;
    static bool s_attempted = false;

    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_attempted) return s_fn;
    s_attempted = true;

#if defined(_WIN32)
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (lib) {
        s_fn = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            GetProcAddress(lib, "vkGetInstanceProcAddr"));
    }
#elif defined(__APPLE__)
    void* lib = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libMoltenVK.dylib", RTLD_NOW | RTLD_LOCAL);
    if (lib) {
        s_fn = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
    }
#else
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (lib) {
        s_fn = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
    }
#endif
    return s_fn;
}

Result VkWsiResultToRhi(VkResult vr, const char* op) {
    if (vr == VK_SUCCESS) return Result::Success();
    ErrorCode ec = ErrorCode::InternalError;
    if (vr == VK_ERROR_EXTENSION_NOT_PRESENT) ec = ErrorCode::Unsupported;
    else if (vr == VK_ERROR_DEVICE_LOST || static_cast<int32_t>(vr) == -1000000000) ec = ErrorCode::DeviceLost;
    else if (vr == VK_ERROR_OUT_OF_HOST_MEMORY || vr == VK_ERROR_OUT_OF_DEVICE_MEMORY) ec = ErrorCode::OutOfMemory;
    return Result::Failure(ec, std::string(op) + " failed (VkResult=" + std::to_string(vr) + ")");
}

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
struct VkAndroidSurfaceCreateInfoKHR_ABI {
    uint32_t sType;  // 1000008000
    const void* pNext;
    uint32_t flags;
    void* window;  // ANativeWindow*
};

using PFN_CreateGenericSurface = VkResult (*)(VkInstance, const void*,
                                              const VkAllocationCallbacks*, VkSurfaceKHR*);

}  // namespace

Result CreateVulkanSurfaceFromNativeWindow(Device& device, const NativeWindowDesc& win,
                                           void** outVkSurfaceKHR) {
    if (!outVkSurfaceKHR) {
        return Result::Failure(ErrorCode::InvalidArgument, "outVkSurfaceKHR is null");
    }
    *outVkSurfaceKHR = nullptr;
    if (device.IsLost()) return device.GetLastError();

    NativeHandle instNh = device.GetNativeHandle(NativeTypeTag::VulkanInstance);
    if (!instNh.handle) {
        return Result::Failure(ErrorCode::Unsupported, "Device does not expose VulkanInstance");
    }
    if (!win.window || win.system == NativeWindowSystem::None) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid NativeWindowDesc");
    }

    auto getInstProc = LoadVkGetInstanceProcAddr();
    if (!getInstProc) {
        return Result::Failure(ErrorCode::Unsupported, "libvulkan runtime not available");
    }
    VkInstance inst = reinterpret_cast<VkInstance>(instNh.handle);
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkResult vr = VK_ERROR_EXTENSION_NOT_PRESENT;

    switch (win.system) {
        case NativeWindowSystem::Xlib: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                getInstProc(inst, "vkCreateXlibSurfaceKHR"));
            if (!fn) return Result::Failure(ErrorCode::Unsupported, "VK_KHR_xlib_surface not enabled");
            VkXlibSurfaceCreateInfoKHR_ABI ci{1000004000u, nullptr, 0, win.display,
                                              reinterpret_cast<unsigned long>(win.window)};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::Xcb: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                getInstProc(inst, "vkCreateXcbSurfaceKHR"));
            if (!fn) return Result::Failure(ErrorCode::Unsupported, "VK_KHR_xcb_surface not enabled");
            VkXcbSurfaceCreateInfoKHR_ABI ci{
                1000005000u, nullptr, 0, win.display,
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(win.window))};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::Wayland: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                getInstProc(inst, "vkCreateWaylandSurfaceKHR"));
            if (!fn) {
                return Result::Failure(ErrorCode::Unsupported, "VK_KHR_wayland_surface not enabled");
            }
            VkWaylandSurfaceCreateInfoKHR_ABI ci{1000006000u, nullptr, 0, win.display, win.window};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::Win32: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                getInstProc(inst, "vkCreateWin32SurfaceKHR"));
            if (!fn) return Result::Failure(ErrorCode::Unsupported, "VK_KHR_win32_surface not enabled");
            VkWin32SurfaceCreateInfoKHR_ABI ci{1000009000u, nullptr, 0, win.display, win.window};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::MetalLayer: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                getInstProc(inst, "vkCreateMetalSurfaceEXT"));
            if (!fn) return Result::Failure(ErrorCode::Unsupported, "VK_EXT_metal_surface not enabled");
            VkMetalSurfaceCreateInfoEXT_ABI ci{1000217000u, nullptr, 0, win.window};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        case NativeWindowSystem::Android: {
            auto fn = reinterpret_cast<PFN_CreateGenericSurface>(
                getInstProc(inst, "vkCreateAndroidSurfaceKHR"));
            if (!fn) {
                return Result::Failure(ErrorCode::Unsupported, "VK_KHR_android_surface not enabled");
            }
            VkAndroidSurfaceCreateInfoKHR_ABI ci{1000008000u, nullptr, 0, win.window};
            vr = fn(inst, &ci, nullptr, &surface);
            break;
        }
        default:
            return Result::Failure(ErrorCode::InvalidArgument, "Unknown NativeWindowSystem");
    }

    if (vr != VK_SUCCESS) {
        return VkWsiResultToRhi(vr, "vkCreate*SurfaceKHR");
    }
    *outVkSurfaceKHR = surface;
    return Result::Success();
}

void DestroyVulkanSurface(Device& device, void* vkSurfaceKHR) {
    if (!vkSurfaceKHR) return;
    NativeHandle instNh = device.GetNativeHandle(NativeTypeTag::VulkanInstance);
    auto getInstProc = LoadVkGetInstanceProcAddr();
    if (!instNh.handle || !getInstProc) return;
    VkInstance inst = reinterpret_cast<VkInstance>(instNh.handle);
    auto destroyFn = reinterpret_cast<PFN_vkDestroySurfaceKHR>(
        getInstProc(inst, "vkDestroySurfaceKHR"));
    if (destroyFn) {
        destroyFn(inst, reinterpret_cast<VkSurfaceKHR>(vkSurfaceKHR), nullptr);
    }
}

Result CheckQueueSurfaceSupport(Device& device, QueueType queueType, void* vkSurfaceKHR,
                                bool* outSupported) {
    if (!outSupported || !vkSurfaceKHR) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid arguments");
    }
    *outSupported = false;
    if (device.IsLost()) return device.GetLastError();

    NativeHandle instNh = device.GetNativeHandle(NativeTypeTag::VulkanInstance);
    NativeHandle pdNh = device.GetNativeHandle(NativeTypeTag::VulkanPhysicalDevice);
    if (!instNh.handle || !pdNh.handle) {
        return Result::Failure(ErrorCode::Unsupported, "Device is not VulkanDevice");
    }
    if (!device.GetQueue(queueType)) {
        return Result::Failure(ErrorCode::Unsupported, "Requested queue not present on device");
    }

    auto getInstProc = LoadVkGetInstanceProcAddr();
    if (!getInstProc) {
        return Result::Failure(ErrorCode::Unsupported, "libvulkan runtime not available");
    }
    VkInstance inst = reinterpret_cast<VkInstance>(instNh.handle);
    VkPhysicalDevice pd = reinterpret_cast<VkPhysicalDevice>(pdNh.handle);

    auto getQfsFn = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        getInstProc(inst, "vkGetPhysicalDeviceQueueFamilyProperties"));
    auto getSurfSupFn = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(
        getInstProc(inst, "vkGetPhysicalDeviceSurfaceSupportKHR"));
    if (!getQfsFn || !getSurfSupFn) {
        return Result::Failure(ErrorCode::Unsupported, "VK_KHR_surface not enabled");
    }

    uint32_t qfCount = 0;
    getQfsFn(pd, &qfCount, nullptr);
    std::vector<VkQueueFamilyProperties> qfs(qfCount);
    if (qfCount > 0) getQfsFn(pd, &qfCount, qfs.data());

    VkFlags need = (queueType == QueueType::Graphics)
                       ? VK_QUEUE_GRAPHICS_BIT
                       : (queueType == QueueType::Compute ? VK_QUEUE_COMPUTE_BIT
                                                          : VK_QUEUE_TRANSFER_BIT);
    uint32_t chosenFamily = UINT32_MAX;
    for (uint32_t i = 0; i < qfCount; ++i) {
        if ((qfs[i].queueFlags & need) != 0 &&
            (queueType == QueueType::Graphics || (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0)) {
            chosenFamily = i;
            break;
        }
    }
    if (chosenFamily == UINT32_MAX) {
        for (uint32_t i = 0; i < qfCount; ++i) {
            if ((qfs[i].queueFlags & need) != 0) {
                chosenFamily = i;
                break;
            }
        }
    }
    if (chosenFamily == UINT32_MAX) {
        return Result::Failure(ErrorCode::Unsupported, "Requested queue family unavailable");
    }

    VkBool32 supported = VK_FALSE;
    VkResult vr = getSurfSupFn(pd, chosenFamily, reinterpret_cast<VkSurfaceKHR>(vkSurfaceKHR),
                               &supported);
    if (vr != VK_SUCCESS) {
        return VkWsiResultToRhi(vr, "vkGetPhysicalDeviceSurfaceSupportKHR");
    }
    *outSupported = (supported == VK_TRUE);
    return Result::Success();
}

}  // namespace rhi::platform
