#include "vk_loader.h"

#include <mutex>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace rhi::vulkan_backend {

const VkGlobalProcs& LoadVulkanGlobalProcs() {
    static std::mutex s_mutex;
    static VkGlobalProcs s_procs{};
    static bool s_attempted = false;

    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_attempted) return s_procs;
    s_attempted = true;

#if defined(_WIN32)
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (!lib) return s_procs;
    s_procs.libraryHandle = lib;
    s_procs.vkGetInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr"));
#elif defined(__APPLE__)
    void* lib = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libMoltenVK.dylib", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return s_procs;
    s_procs.libraryHandle = lib;
    s_procs.vkGetInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
#else
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return s_procs;
    s_procs.libraryHandle = lib;
    s_procs.vkGetInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
#endif

    if (!s_procs.vkGetInstanceProcAddr) return s_procs;
    s_procs.vkEnumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        s_procs.vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    s_procs.vkEnumerateInstanceLayerProperties = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
        s_procs.vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties"));
    s_procs.vkEnumerateInstanceExtensionProperties = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        s_procs.vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    s_procs.vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        s_procs.vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    s_procs.loaded = (s_procs.vkCreateInstance != nullptr);
    return s_procs;
}

bool LoadVulkanInstanceProcs(VkInstance instance, VkInstanceProcs& out) {
    const auto& g = LoadVulkanGlobalProcs();
    if (!g.loaded || !instance) return false;
#define LOAD_IP(fn) out.fn = reinterpret_cast<PFN_##fn>(g.vkGetInstanceProcAddr(instance, #fn))
    LOAD_IP(vkDestroyInstance);
    LOAD_IP(vkEnumeratePhysicalDevices);
    LOAD_IP(vkGetPhysicalDeviceProperties);
    LOAD_IP(vkGetPhysicalDeviceProperties2);
    LOAD_IP(vkGetPhysicalDeviceFeatures2);
    LOAD_IP(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD_IP(vkGetPhysicalDeviceMemoryProperties);
    LOAD_IP(vkGetPhysicalDeviceFormatProperties);
    LOAD_IP(vkEnumerateDeviceExtensionProperties);
    LOAD_IP(vkCreateDevice);
    LOAD_IP(vkGetDeviceProcAddr);
    LOAD_IP(vkDestroySurfaceKHR);
    LOAD_IP(vkGetPhysicalDeviceSurfaceSupportKHR);
    LOAD_IP(vkGetPhysicalDeviceSurfaceFormatsKHR);
    LOAD_IP(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    LOAD_IP(vkGetPhysicalDeviceSurfacePresentModesKHR);
    LOAD_IP(vkCreateDebugUtilsMessengerEXT);
    LOAD_IP(vkDestroyDebugUtilsMessengerEXT);
#undef LOAD_IP
    if (!out.vkGetPhysicalDeviceProperties2) {
        out.vkGetPhysicalDeviceProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            g.vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2KHR"));
    }
    if (!out.vkGetPhysicalDeviceFeatures2) {
        out.vkGetPhysicalDeviceFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
            g.vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2KHR"));
    }
    return out.vkDestroyInstance && out.vkEnumeratePhysicalDevices && out.vkCreateDevice &&
           out.vkGetDeviceProcAddr;
}

bool LoadVulkanDeviceProcs(const VkInstanceProcs& ip, VkDevice device, VkDeviceProcs& out) {
    if (!ip.vkGetDeviceProcAddr || !device) return false;
#define LOAD_DP(fn) out.fn = reinterpret_cast<PFN_##fn>(ip.vkGetDeviceProcAddr(device, #fn))
    LOAD_DP(vkDestroyDevice);
    LOAD_DP(vkGetDeviceQueue);
    LOAD_DP(vkDeviceWaitIdle);
    LOAD_DP(vkQueueWaitIdle);
    LOAD_DP(vkAllocateMemory);
    LOAD_DP(vkFreeMemory);
    LOAD_DP(vkMapMemory);
    LOAD_DP(vkUnmapMemory);
    LOAD_DP(vkCreateBuffer);
    LOAD_DP(vkDestroyBuffer);
    LOAD_DP(vkGetBufferMemoryRequirements);
    LOAD_DP(vkBindBufferMemory);
    LOAD_DP(vkGetBufferDeviceAddress);
    LOAD_DP(vkCreateBufferView);
    LOAD_DP(vkDestroyBufferView);
    LOAD_DP(vkCreateImage);
    LOAD_DP(vkDestroyImage);
    LOAD_DP(vkGetImageMemoryRequirements);
    LOAD_DP(vkBindImageMemory);
    LOAD_DP(vkCreateImageView);
    LOAD_DP(vkDestroyImageView);
    LOAD_DP(vkCreateSampler);
    LOAD_DP(vkDestroySampler);
    LOAD_DP(vkCreateShaderModule);
    LOAD_DP(vkDestroyShaderModule);
    LOAD_DP(vkCreateDescriptorSetLayout);
    LOAD_DP(vkDestroyDescriptorSetLayout);
    LOAD_DP(vkCreatePipelineLayout);
    LOAD_DP(vkDestroyPipelineLayout);
    LOAD_DP(vkCreateDescriptorPool);
    LOAD_DP(vkDestroyDescriptorPool);
    LOAD_DP(vkAllocateDescriptorSets);
    LOAD_DP(vkFreeDescriptorSets);
    LOAD_DP(vkUpdateDescriptorSets);
    LOAD_DP(vkCreatePipelineCache);
    LOAD_DP(vkDestroyPipelineCache);
    LOAD_DP(vkGetPipelineCacheData);
    LOAD_DP(vkCreateGraphicsPipelines);
    LOAD_DP(vkCreateComputePipelines);
    LOAD_DP(vkDestroyPipeline);
    LOAD_DP(vkCreateQueryPool);
    LOAD_DP(vkDestroyQueryPool);
    LOAD_DP(vkGetQueryPoolResults);
    LOAD_DP(vkResetQueryPool);
    LOAD_DP(vkCreateCommandPool);
    LOAD_DP(vkDestroyCommandPool);
    LOAD_DP(vkAllocateCommandBuffers);
    LOAD_DP(vkFreeCommandBuffers);
    LOAD_DP(vkBeginCommandBuffer);
    LOAD_DP(vkEndCommandBuffer);
    LOAD_DP(vkResetCommandBuffer);
    LOAD_DP(vkCreateSemaphore);
    LOAD_DP(vkDestroySemaphore);
    LOAD_DP(vkGetSemaphoreCounterValue);
    LOAD_DP(vkWaitSemaphores);
    LOAD_DP(vkQueueSubmit2);
    LOAD_DP(vkCmdPipelineBarrier2);
    LOAD_DP(vkCmdBeginRendering);
    LOAD_DP(vkCmdEndRendering);
    LOAD_DP(vkCmdBindPipeline);
    LOAD_DP(vkCmdBindDescriptorSets);
    LOAD_DP(vkCmdPushConstants);
    LOAD_DP(vkCmdBindVertexBuffers);
    LOAD_DP(vkCmdBindIndexBuffer);
    LOAD_DP(vkCmdSetViewport);
    LOAD_DP(vkCmdSetScissor);
    LOAD_DP(vkCmdSetStencilReference);
    LOAD_DP(vkCmdSetBlendConstants);
    LOAD_DP(vkCmdDraw);
    LOAD_DP(vkCmdDrawIndexed);
    LOAD_DP(vkCmdDrawIndirect);
    LOAD_DP(vkCmdDrawIndexedIndirect);
    LOAD_DP(vkCmdDrawIndexedIndirectCount);
    if (!out.vkCmdDrawIndexedIndirectCount) {
        out.vkCmdDrawIndexedIndirectCount = reinterpret_cast<PFN_vkCmdDrawIndexedIndirectCount>(
            ip.vkGetDeviceProcAddr(device, "vkCmdDrawIndexedIndirectCountKHR"));
    }
    LOAD_DP(vkCmdDispatch);
    LOAD_DP(vkCmdDispatchIndirect);
    LOAD_DP(vkCmdDrawMeshTasksEXT);
    LOAD_DP(vkCmdDrawMeshTasksIndirectEXT);
    LOAD_DP(vkCmdCopyBuffer);
    LOAD_DP(vkCmdCopyImage);
    LOAD_DP(vkCmdCopyBufferToImage);
    LOAD_DP(vkCmdCopyImageToBuffer);
    LOAD_DP(vkCmdResolveImage);
    LOAD_DP(vkCmdFillBuffer);
    LOAD_DP(vkCmdResetQueryPool);
    LOAD_DP(vkCmdBeginQuery);
    LOAD_DP(vkCmdEndQuery);
    LOAD_DP(vkCmdWriteTimestamp);
    LOAD_DP(vkCreateSwapchainKHR);
    LOAD_DP(vkDestroySwapchainKHR);
    LOAD_DP(vkGetSwapchainImagesKHR);
    LOAD_DP(vkAcquireNextImageKHR);
    LOAD_DP(vkQueuePresentKHR);
    LOAD_DP(vkCreateAccelerationStructureKHR);
    LOAD_DP(vkDestroyAccelerationStructureKHR);
    LOAD_DP(vkGetAccelerationStructureBuildSizesKHR);
    LOAD_DP(vkGetAccelerationStructureDeviceAddressKHR);
    LOAD_DP(vkCmdBuildAccelerationStructuresKHR);
    LOAD_DP(vkCmdCopyAccelerationStructureKHR);
    LOAD_DP(vkCmdWriteAccelerationStructuresPropertiesKHR);
    LOAD_DP(vkCreateRayTracingPipelinesKHR);
    LOAD_DP(vkGetRayTracingShaderGroupHandlesKHR);
    LOAD_DP(vkCmdTraceRaysKHR);
    LOAD_DP(vkCmdTraceRaysIndirectKHR);
    LOAD_DP(vkCmdBeginDebugUtilsLabelEXT);
    LOAD_DP(vkCmdEndDebugUtilsLabelEXT);
#undef LOAD_DP
    // Vulkan 1.1/1.2 驱动（如部分 Android/Termux 加载器）可能仅暴露 *KHR 扩展入口
    if (!out.vkCmdBeginRendering)
        out.vkCmdBeginRendering = reinterpret_cast<PFN_vkCmdBeginRendering>(
            ip.vkGetDeviceProcAddr(device, "vkCmdBeginRenderingKHR"));
    if (!out.vkCmdEndRendering)
        out.vkCmdEndRendering = reinterpret_cast<PFN_vkCmdEndRendering>(
            ip.vkGetDeviceProcAddr(device, "vkCmdEndRenderingKHR"));
    if (!out.vkCmdPipelineBarrier2)
        out.vkCmdPipelineBarrier2 = reinterpret_cast<PFN_vkCmdPipelineBarrier2>(
            ip.vkGetDeviceProcAddr(device, "vkCmdPipelineBarrier2KHR"));
    if (!out.vkQueueSubmit2)
        out.vkQueueSubmit2 = reinterpret_cast<PFN_vkQueueSubmit2>(
            ip.vkGetDeviceProcAddr(device, "vkQueueSubmit2KHR"));
    if (!out.vkGetSemaphoreCounterValue)
        out.vkGetSemaphoreCounterValue = reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(
            ip.vkGetDeviceProcAddr(device, "vkGetSemaphoreCounterValueKHR"));
    if (!out.vkWaitSemaphores)
        out.vkWaitSemaphores = reinterpret_cast<PFN_vkWaitSemaphores>(
            ip.vkGetDeviceProcAddr(device, "vkWaitSemaphoresKHR"));
    if (!out.vkGetBufferDeviceAddress)
        out.vkGetBufferDeviceAddress = reinterpret_cast<PFN_vkGetBufferDeviceAddress>(
            ip.vkGetDeviceProcAddr(device, "vkGetBufferDeviceAddressKHR"));
    if (!out.vkCmdBeginDebugUtilsLabelEXT && ip.vkGetDeviceProcAddr) {
        const auto& g = LoadVulkanGlobalProcs();
        if (g.vkGetInstanceProcAddr) {
            out.vkCmdBeginDebugUtilsLabelEXT = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
                ip.vkGetDeviceProcAddr(device, "vkCmdBeginDebugUtilsLabelEXT"));
        }
    }
    return out.vkDestroyDevice && out.vkGetDeviceQueue && out.vkCreateBuffer && out.vkCreateImage;
}

}  // namespace rhi::vulkan_backend
