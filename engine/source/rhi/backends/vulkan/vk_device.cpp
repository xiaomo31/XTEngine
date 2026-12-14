#include "vk_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>

namespace rhi::vulkan_backend {

namespace {

std::atomic<DeviceId> g_vkNextDeviceId{10000};
std::mutex g_adapterNameMutex;
std::deque<std::string> g_adapterNames;

const char* InternAdapterName(const char* name) {
    std::lock_guard<std::mutex> lock(g_adapterNameMutex);
    for (const auto& s : g_adapterNames) {
        if (s == name) return s.c_str();
    }
    g_adapterNames.emplace_back(name);
    return g_adapterNames.back().c_str();
}

uint64_t AlignUp64(uint64_t v, uint64_t a) {
    if (a <= 1) return v;
    return (v + a - 1) / a * a;
}

bool HasExtension(const std::vector<VkExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
}

bool HasLayer(const std::vector<VkLayerProperties>& layers, const char* name) {
    for (const auto& l : layers) {
        if (std::strcmp(l.layerName, name) == 0) return true;
    }
    return false;
}

VkBool32 DebugMessengerCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                VkFlags /*messageTypes*/,
                                const VkDebugUtilsMessengerCallbackDataEXT* cbData,
                                void* userData) {
    auto* dev = static_cast<VulkanDevice*>(userData);
    if (!dev || !cbData || !cbData->pMessage) return VK_FALSE;
    Severity rhiSev = Severity::Info;
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        rhiSev = Severity::Error;
    } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        rhiSev = Severity::Warning;
    }
    dev->GetDebugLayer()->ReportMessage(rhiSev, "vulkan-validation", cbData->pMessage);
    return VK_FALSE;
}

struct VkProbedDeviceInfo {
    VkPhysicalDeviceProperties props{};
    std::vector<VkExtensionProperties> devExts;
    VkPhysicalDeviceFeatures2 f2{};
    VkPhysicalDeviceVulkan12Features f12{};
    VkPhysicalDeviceVulkan13Features f13{};
    VkPhysicalDeviceRobustness2FeaturesEXT rob2{};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asFeat{};
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR rtFeat{};
    VkPhysicalDeviceRayQueryFeaturesKHR rqFeat{};
    VkPhysicalDeviceMeshShaderFeaturesEXT meshFeat{};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT borderFeat{};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT divFeat{};

    VkPhysicalDeviceDescriptorIndexingProperties diProps{};
    VkPhysicalDeviceDepthStencilResolveProperties dsrProps{};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps{};
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR rtProps{};
    VkPhysicalDeviceMeshShaderPropertiesEXT meshProps{};

    bool hasRobustness2 = false;
    bool hasDeferredHostOps = false;
    bool hasAccelStruct = false;
    bool hasRtPipeline = false;
    bool hasRayQuery = false;
    bool hasMeshShader = false;
    bool hasCustomBorder = false;
    bool hasVertexDivisor = false;
    Caps caps{};
};

VkProbedDeviceInfo ProbePhysicalDevice(const VkInstanceProcs& ip, VkPhysicalDevice pd) {
    VkProbedDeviceInfo info{};
    ip.vkGetPhysicalDeviceProperties(pd, &info.props);

    if (ip.vkEnumerateDeviceExtensionProperties) {
        uint32_t extCount = 0;
        if (ip.vkEnumerateDeviceExtensionProperties(pd, nullptr, &extCount, nullptr) == VK_SUCCESS &&
            extCount > 0) {
            info.devExts.resize(extCount);
            ip.vkEnumerateDeviceExtensionProperties(pd, nullptr, &extCount, info.devExts.data());
        }
    }

    info.hasRobustness2 = HasExtension(info.devExts, "VK_EXT_robustness2");
    info.hasDeferredHostOps = HasExtension(info.devExts, "VK_KHR_deferred_host_operations");
    info.hasAccelStruct = HasExtension(info.devExts, "VK_KHR_acceleration_structure");
    info.hasRtPipeline = HasExtension(info.devExts, "VK_KHR_ray_tracing_pipeline");
    info.hasRayQuery = HasExtension(info.devExts, "VK_KHR_ray_query");
    info.hasMeshShader = HasExtension(info.devExts, "VK_EXT_mesh_shader");
    info.hasCustomBorder = HasExtension(info.devExts, "VK_EXT_custom_border_color");
    info.hasVertexDivisor = HasExtension(info.devExts, "VK_EXT_vertex_attribute_divisor");

    void* featNext = nullptr;
    auto pushFeat = [&](auto& st, VkStructureType sType) {
        st.sType = sType;
        st.pNext = featNext;
        featNext = &st;
    };
    if (info.props.apiVersion >= VK_API_VERSION_1_3) {
        pushFeat(info.f13, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    }
    if (info.props.apiVersion >= VK_API_VERSION_1_2) {
        pushFeat(info.f12, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    }
    if (info.hasRobustness2) {
        pushFeat(info.rob2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT);
    }
    if (info.hasAccelStruct) {
        pushFeat(info.asFeat, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR);
    }
    if (info.hasRtPipeline) {
        pushFeat(info.rtFeat, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR);
    }
    if (info.hasRayQuery) {
        pushFeat(info.rqFeat, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR);
    }
    if (info.hasMeshShader) {
        pushFeat(info.meshFeat, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT);
    }
    if (info.hasCustomBorder) {
        pushFeat(info.borderFeat, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT);
    }
    if (info.hasVertexDivisor) {
        pushFeat(info.divFeat,
                 VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT);
    }

    info.f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    info.f2.pNext = featNext;
    if (ip.vkGetPhysicalDeviceFeatures2) {
        ip.vkGetPhysicalDeviceFeatures2(pd, &info.f2);
    }

    if (ip.vkGetPhysicalDeviceProperties2) {
        void* propNext = nullptr;
        auto pushProp = [&](auto& st, VkStructureType sType) {
            st.sType = sType;
            st.pNext = propNext;
            propNext = &st;
        };
        if (info.props.apiVersion >= VK_API_VERSION_1_2 ||
            HasExtension(info.devExts, "VK_EXT_descriptor_indexing")) {
            pushProp(info.diProps, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES);
        }
        if (info.props.apiVersion >= VK_API_VERSION_1_2 ||
            HasExtension(info.devExts, "VK_KHR_depth_stencil_resolve")) {
            pushProp(info.dsrProps,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES);
        }
        if (info.hasAccelStruct) {
            pushProp(info.asProps,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR);
        }
        if (info.hasRtPipeline) {
            pushProp(info.rtProps,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR);
        }
        if (info.hasMeshShader) {
            pushProp(info.meshProps, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT);
        }
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = propNext;
        ip.vkGetPhysicalDeviceProperties2(pd, &p2);
    }

    uint32_t qfCount = 0;
    ip.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, nullptr);
    std::vector<VkQueueFamilyProperties> qfs(qfCount);
    if (qfCount > 0) ip.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, qfs.data());

    bool hasCompute = false;
    bool hasTransfer = false;
    for (const auto& qf : qfs) {
        if ((qf.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0) hasCompute = true;
        if ((qf.queueFlags & VK_QUEUE_TRANSFER_BIT) != 0) hasTransfer = true;
    }

    Caps& c = info.caps;
    c.apiVersion = info.props.apiVersion;
    c.backendName = "Vulkan";
    c.shaderLanguage = ShaderLanguage::SPIRV;

    c.computeShader = hasCompute;
    c.dynamicRendering = (info.f13.dynamicRendering == VK_TRUE) ||
                         HasExtension(info.devExts, "VK_KHR_dynamic_rendering");
    c.timelineFence = (info.f12.timelineSemaphore == VK_TRUE) ||
                      HasExtension(info.devExts, "VK_KHR_timeline_semaphore");
    c.bufferDeviceAddress = (info.f12.bufferDeviceAddress == VK_TRUE);

    const auto& lim = info.props.limits;
    bool canBindless = (info.f12.descriptorIndexing == VK_TRUE &&
                        info.f12.descriptorBindingPartiallyBound == VK_TRUE &&
                        info.f12.runtimeDescriptorArray == VK_TRUE &&
                        info.f12.shaderSampledImageArrayNonUniformIndexing == VK_TRUE &&
                        info.f12.shaderStorageImageArrayNonUniformIndexing == VK_TRUE &&
                        info.f12.shaderStorageBufferArrayNonUniformIndexing == VK_TRUE);
    if (canBindless) {
        bool uab = (info.f12.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE &&
                    info.f12.descriptorBindingStorageImageUpdateAfterBind == VK_TRUE &&
                    info.f12.descriptorBindingStorageBufferUpdateAfterBind == VK_TRUE &&
                    info.f12.descriptorBindingUpdateUnusedWhilePending == VK_TRUE);
        c.bindless = true;
        c.bindlessPartiallyBound = true;
        c.bindlessUpdateAfterBind = uab;
        uint32_t rawSampled = uab ? info.diProps.maxDescriptorSetUpdateAfterBindSampledImages
                                  : lim.maxDescriptorSetSampledImages;
        uint32_t rawStorageTex = uab ? info.diProps.maxDescriptorSetUpdateAfterBindStorageImages
                                     : lim.maxDescriptorSetStorageImages;
        uint32_t rawSamplers = uab ? info.diProps.maxDescriptorSetUpdateAfterBindSamplers
                                   : lim.maxDescriptorSetSamplers;
        uint32_t rawBuffers = uab ? info.diProps.maxDescriptorSetUpdateAfterBindStorageBuffers
                                  : lim.maxDescriptorSetStorageBuffers;
        c.maxBindlessSampledTextures =
            std::min<uint32_t>(4096u, std::max<uint32_t>(64u, rawSampled) - 1u);
        c.maxBindlessStorageTextures =
            std::min<uint32_t>(4096u, std::max<uint32_t>(64u, rawStorageTex) - 1u);
        c.maxBindlessSamplers =
            std::min<uint32_t>(1024u, std::max<uint32_t>(32u, rawSamplers) - 1u);
        c.maxBindlessBuffers =
            std::min<uint32_t>(4096u, std::max<uint32_t>(64u, rawBuffers) - 1u);
        c.maxBindlessDescriptors = c.maxBindlessSampledTextures + c.maxBindlessStorageTextures +
                                   c.maxBindlessSamplers + c.maxBindlessBuffers;
    }

    const bool canAccelStruct =
        c.bufferDeviceAddress && info.hasDeferredHostOps && info.hasAccelStruct &&
        info.asFeat.accelerationStructure == VK_TRUE;
    const bool canRtPipeline =
        canAccelStruct && info.hasRtPipeline && info.rtFeat.rayTracingPipeline == VK_TRUE &&
        info.rtProps.maxRayRecursionDepth >= 1;
    const bool canRayQuery =
        canAccelStruct && info.hasRayQuery && info.rqFeat.rayQuery == VK_TRUE;
    if (canRtPipeline) {
        c.rayTracing = true;
        c.rayTracingIndirect = (info.rtFeat.rayTracingPipelineTraceRaysIndirect == VK_TRUE);
        c.maxRayRecursionDepth = info.rtProps.maxRayRecursionDepth;
        c.maxRayDispatchInvocations = info.rtProps.maxRayDispatchInvocationCount > 0
                                          ? info.rtProps.maxRayDispatchInvocationCount
                                          : kUnlimited;
        c.maxRayAttributeSize =
            info.rtProps.maxRayHitAttributeSize > 0 ? info.rtProps.maxRayHitAttributeSize : 32u;
    }
    if (canRayQuery) {
        c.rayQuery = true;
    }
    if (canRtPipeline || canRayQuery) {
        c.rayTracingUpdate = true;
        c.rayTracingCompaction = true;
    }

    if (info.hasMeshShader && info.meshFeat.meshShader == VK_TRUE &&
        info.meshProps.maxMeshOutputVertices >= 1 &&
        info.meshProps.maxMeshOutputPrimitives >= 1 &&
        info.meshProps.maxMeshWorkGroupSize[0] >= 1 &&
        info.meshProps.maxMeshWorkGroupSize[1] >= 1 &&
        info.meshProps.maxMeshWorkGroupSize[2] >= 1) {
        c.meshShader = true;
        c.taskShader = (info.meshFeat.taskShader == VK_TRUE);
        c.meshShaderIndirect = true;
        c.maxMeshOutputVertices = info.meshProps.maxMeshOutputVertices;
        c.maxMeshOutputPrimitives = info.meshProps.maxMeshOutputPrimitives;
        c.maxMeshWorkgroupSize[0] = info.meshProps.maxMeshWorkGroupSize[0];
        c.maxMeshWorkgroupSize[1] = info.meshProps.maxMeshWorkGroupSize[1];
        c.maxMeshWorkgroupSize[2] = info.meshProps.maxMeshWorkGroupSize[2];
    }

    c.indirectDraw = (info.f2.features.multiDrawIndirect == VK_TRUE);
    c.multiDrawIndirectCount =
        c.indirectDraw && (info.props.apiVersion >= VK_API_VERSION_1_2) &&
        (info.f12.drawIndirectCount == VK_TRUE);
    c.indirectDispatch = hasCompute;
    c.timestampQuery = (lim.timestampComputeAndGraphics == VK_TRUE && lim.timestampPeriod > 0.0f);
    c.occlusionQuery = true;
    c.pipelineStatisticsQuery = (info.f2.features.pipelineStatisticsQuery == VK_TRUE);
    c.asyncPipelineCompile = true;
    c.pipelineCachePersistence = true;
    c.copyQueue = hasTransfer;
    c.computeQueue = hasCompute;
    c.poolBindingSets = true;
    c.memoryAliasing = true;
    c.msaaResolve = true;
    c.depthResolve = ((info.dsrProps.supportedDepthResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) != 0);
    c.timestampAtBlit = (c.timestampQuery && c.copyQueue && info.f12.hostQueryReset == VK_TRUE);
    c.wireframe = (info.f2.features.fillModeNonSolid == VK_TRUE);
    c.pointFillMode = (info.f2.features.fillModeNonSolid == VK_TRUE);
    c.wideLines = (info.f2.features.wideLines == VK_TRUE);
    c.vertexAttributeDivisor =
        (info.hasVertexDivisor && info.divFeat.vertexAttributeInstanceRateDivisor == VK_TRUE);
    c.depthClamp = (info.f2.features.depthClamp == VK_TRUE);
    c.customBorderColor = (info.hasCustomBorder && info.borderFeat.customBorderColors == VK_TRUE &&
                           info.borderFeat.customBorderColorWithoutFormat == VK_TRUE);

    c.maxTexture2DDimension = std::max<uint32_t>(1, lim.maxImageDimension2D);
    c.maxTexture3DDimension = lim.maxImageDimension3D;
    c.maxTextureArrayLayers = std::max<uint32_t>(1, lim.maxImageArrayLayers);
    c.maxBufferSizeMB = 2048;
    c.maxStorageBufferRange = std::max<uint32_t>(1, lim.maxStorageBufferRange);
    c.maxUniformBufferRange = std::max<uint32_t>(1, lim.maxUniformBufferRange);
    c.maxFramebufferWidth = std::max<uint32_t>(1, lim.maxFramebufferWidth);
    c.maxFramebufferHeight = std::max<uint32_t>(1, lim.maxFramebufferHeight);
    c.maxVertexInputStride = std::max<uint32_t>(1, lim.maxVertexInputBindingStride);
    c.maxBindingSets = std::max<uint32_t>(1, lim.maxBoundDescriptorSets);
    c.maxBindingsPerSet = 64;
    c.maxPushConstantSize = std::max<uint32_t>(128, lim.maxPushConstantsSize);
    c.maxVertexBuffers = std::max<uint32_t>(1, lim.maxVertexInputBindings);
    c.maxColorAttachments = std::max<uint32_t>(1, lim.maxColorAttachments);
    c.supportedSampleCounts = (lim.framebufferColorSampleCounts & 0xFu) | 1u;
    if (c.computeShader) {
        c.maxComputeWorkgroupSize[0] = std::max<uint32_t>(1, lim.maxComputeWorkGroupSize[0]);
        c.maxComputeWorkgroupSize[1] = std::max<uint32_t>(1, lim.maxComputeWorkGroupSize[1]);
        c.maxComputeWorkgroupSize[2] = std::max<uint32_t>(1, lim.maxComputeWorkGroupSize[2]);
    }
    c.maxFramesInFlight = 3;
    if (c.timestampQuery) {
        double freq = 1e9 / static_cast<double>(lim.timestampPeriod);
        c.timestampFrequencyHz = static_cast<uint64_t>(std::max(1.0, freq));
    }
    c.maxQueriesPerPool = 4096;
    c.maxSamplerAnisotropy = (info.f2.features.samplerAnisotropy == VK_TRUE)
                                 ? std::max<uint32_t>(1, static_cast<uint32_t>(lim.maxSamplerAnisotropy))
                                 : 1;
    c.maxDrawIndirectCount = std::max<uint32_t>(1, lim.maxDrawIndirectCount);

    c.minUniformBufferOffsetAlignment =
        std::max<uint32_t>(1, static_cast<uint32_t>(lim.minUniformBufferOffsetAlignment));
    c.minStorageBufferOffsetAlignment =
        std::max<uint32_t>(1, static_cast<uint32_t>(lim.minStorageBufferOffsetAlignment));
    // Q-154: Vulkan 下 minBufferCopyOffsetAlignment 须 >= 4
    c.minBufferCopyOffsetAlignment = 4;
    c.minBufferCopyRowPitchAlignment = 1;
    c.optimalBufferCopyOffsetAlignment =
        std::max<uint32_t>(4, static_cast<uint32_t>(lim.optimalBufferCopyOffsetAlignment));
    c.optimalBufferCopyRowPitchAlignment =
        std::max<uint32_t>(1, static_cast<uint32_t>(lim.optimalBufferCopyRowPitchAlignment));
    return info;
}

Caps BuildCapsFromPhysicalDevice(const VkInstanceProcs& ip, VkPhysicalDevice pd) {
    return ProbePhysicalDevice(ip, pd).caps;
}

Result CreateTempVulkanInstance(const char* appName, bool enableWsiExts, bool enableDebugLayer,
                                std::span<const char* const> extraExts,
                                VkInstance& outInst, VkInstanceProcs& outIp) {
    const auto& g = LoadVulkanGlobalProcs();
    if (!g.loaded) {
        return Result::Failure(ErrorCode::Unsupported, "libvulkan runtime not available");
    }
    uint32_t apiVer = VK_API_VERSION_1_3;
    if (g.vkEnumerateInstanceVersion) {
        uint32_t v = 0;
        if (g.vkEnumerateInstanceVersion(&v) == VK_SUCCESS && v < apiVer) {
            apiVer = v;
        }
    }

    std::vector<VkLayerProperties> availLayers;
    if (enableDebugLayer && g.vkEnumerateInstanceLayerProperties) {
        uint32_t lcnt = 0;
        if (g.vkEnumerateInstanceLayerProperties(&lcnt, nullptr) == VK_SUCCESS && lcnt > 0) {
            availLayers.resize(lcnt);
            g.vkEnumerateInstanceLayerProperties(&lcnt, availLayers.data());
        }
    }
    std::vector<const char*> enabledLayers;
    if (enableDebugLayer && HasLayer(availLayers, "VK_LAYER_KHRONOS_validation")) {
        enabledLayers.push_back("VK_LAYER_KHRONOS_validation");
    }

    std::vector<VkExtensionProperties> availExts;
    if (g.vkEnumerateInstanceExtensionProperties) {
        uint32_t cnt = 0;
        if (g.vkEnumerateInstanceExtensionProperties(nullptr, &cnt, nullptr) == VK_SUCCESS && cnt > 0) {
            availExts.resize(cnt);
            g.vkEnumerateInstanceExtensionProperties(nullptr, &cnt, availExts.data());
        }
    }

    std::vector<const char*> enabledExts;
    auto addExtIfNeeded = [&](const char* name, bool required) -> Result {
        for (const char* existing : enabledExts) {
            if (std::strcmp(existing, name) == 0) return Result::Success();
        }
        if (!HasExtension(availExts, name)) {
            if (required) {
                return Result::Failure(ErrorCode::Unsupported,
                                       std::string("Required Vulkan instance extension missing: ") + name);
            }
            return Result::Success();
        }
        enabledExts.push_back(name);
        return Result::Success();
    };

    if (enableDebugLayer) {
        (void)addExtIfNeeded("VK_EXT_debug_utils", false);
    }
    if (enableWsiExts) {
        Result r = addExtIfNeeded("VK_KHR_surface", true);
        if (!r.ok()) return r;
#if defined(_WIN32)
        (void)addExtIfNeeded("VK_KHR_win32_surface", false);
#elif defined(__APPLE__)
        (void)addExtIfNeeded("VK_EXT_metal_surface", false);
#else
#if defined(__ANDROID__)
        (void)addExtIfNeeded("VK_KHR_android_surface", false);
#endif
        (void)addExtIfNeeded("VK_KHR_xcb_surface", false);
        (void)addExtIfNeeded("VK_KHR_xlib_surface", false);
        (void)addExtIfNeeded("VK_KHR_wayland_surface", false);
#endif
    }
    for (const char* ext : extraExts) {
        if (ext && ext[0] != '\0') {
            Result r = addExtIfNeeded(ext, true);
            if (!r.ok()) return r;
        }
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = (appName && appName[0]) ? appName : "RHI";
    appInfo.pEngineName = "RHI_v1";
    appInfo.apiVersion = apiVer;

    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &appInfo;
    ci.enabledLayerCount = static_cast<uint32_t>(enabledLayers.size());
    ci.ppEnabledLayerNames = enabledLayers.empty() ? nullptr : enabledLayers.data();
    ci.enabledExtensionCount = static_cast<uint32_t>(enabledExts.size());
    ci.ppEnabledExtensionNames = enabledExts.empty() ? nullptr : enabledExts.data();

    VkResult vr = g.vkCreateInstance(&ci, nullptr, &outInst);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateInstance");
    if (!LoadVulkanInstanceProcs(outInst, outIp)) {
        return Result::Failure(ErrorCode::InternalError, "Failed to load Vulkan instance procs");
    }
    return Result::Success();
}

}  // namespace

// ============================================================================
// EnumerateVulkanAdapters & CreateVulkanDevice
// ============================================================================
Result EnumerateVulkanAdapters(std::span<AdapterInfo> out, uint32_t* outCount) {
    if (!outCount) return Result::Failure(ErrorCode::InvalidArgument, "outCount is null");
    VkInstance inst = VK_NULL_HANDLE;
    VkInstanceProcs ip{};
    Result r = CreateTempVulkanInstance("RHI_Enum", false, false, {}, inst, ip);
    if (!r.ok()) {
        *outCount = 0;
        return r;
    }

    uint32_t pdCount = 0;
    VkResult vr = ip.vkEnumeratePhysicalDevices(inst, &pdCount, nullptr);
    if (vr != VK_SUCCESS) {
        ip.vkDestroyInstance(inst, nullptr);
        *outCount = 0;
        return VkResultToRhi(vr, "vkEnumeratePhysicalDevices");
    }
    if (out.empty()) {
        *outCount = pdCount;
        ip.vkDestroyInstance(inst, nullptr);
        return Result::Success();
    }
    if (*outCount < pdCount || out.size() < pdCount) {
        ip.vkDestroyInstance(inst, nullptr);
        return Result::Failure(ErrorCode::InvalidArgument, "AdapterInfo output buffer too small");
    }

    std::vector<VkPhysicalDevice> pds(pdCount);
    if (pdCount > 0) {
        vr = ip.vkEnumeratePhysicalDevices(inst, &pdCount, pds.data());
        if (vr != VK_SUCCESS) {
            ip.vkDestroyInstance(inst, nullptr);
            return VkResultToRhi(vr, "vkEnumeratePhysicalDevices");
        }
    }

    for (uint32_t i = 0; i < pdCount; ++i) {
        VkPhysicalDeviceProperties props{};
        ip.vkGetPhysicalDeviceProperties(pds[i], &props);
        VkPhysicalDeviceMemoryProperties mprops{};
        ip.vkGetPhysicalDeviceMemoryProperties(pds[i], &mprops);
        uint64_t vram = 0;
        for (uint32_t h = 0; h < mprops.memoryHeapCount; ++h) {
            if ((mprops.memoryHeaps[h].flags & 1u) != 0) {
                vram += mprops.memoryHeaps[h].size;
            }
        }
        AdapterInfo info{};
        info.adapterIndex = i;
        info.backend = BackendType::Vulkan;
        info.type = ToAdapterType(props.deviceType);
        info.name = InternAdapterName(props.deviceName);
        info.dedicatedMemoryBytes = vram;
        info.apiVersion = props.apiVersion;
        info.supportsPresent = true;
        info.capsPreview = BuildCapsFromPhysicalDevice(ip, pds[i]);
        out[i] = info;
    }
    *outCount = pdCount;
    ip.vkDestroyInstance(inst, nullptr);
    return Result::Success();
}

Result CreateVulkanDevice(const DeviceDesc& desc, std::unique_ptr<Device>& out) {
    out.reset();
    VkInstance inst = VK_NULL_HANDLE;
    VkInstanceProcs ip{};
    Result r = CreateTempVulkanInstance(desc.appName, desc.enablePresentation,
                                        desc.enableDebugLayer, desc.requiredInstanceExtensions,
                                        inst, ip);
    if (!r.ok()) return r;

    uint32_t pdCount = 0;
    VkResult vr = ip.vkEnumeratePhysicalDevices(inst, &pdCount, nullptr);
    if (vr != VK_SUCCESS || pdCount == 0) {
        ip.vkDestroyInstance(inst, nullptr);
        return vr != VK_SUCCESS ? VkResultToRhi(vr, "vkEnumeratePhysicalDevices")
                                : Result::Failure(ErrorCode::Unsupported, "No Vulkan physical devices");
    }
    if (desc.adapterIndex >= pdCount) {
        ip.vkDestroyInstance(inst, nullptr);
        return Result::Failure(ErrorCode::InvalidArgument, "adapterIndex out of range");
    }
    std::vector<VkPhysicalDevice> pds(pdCount);
    ip.vkEnumeratePhysicalDevices(inst, &pdCount, pds.data());
    VkPhysicalDevice pd = pds[desc.adapterIndex];

    VkProbedDeviceInfo probed = ProbePhysicalDevice(ip, pd);
    const auto& props = probed.props;
    Caps caps = probed.caps;
    r = ValidateCapsCompleteness(caps);
    if (!r.ok()) {
        ip.vkDestroyInstance(inst, nullptr);
        return r;
    }

    if (desc.framesInFlight == 0) {
        ip.vkDestroyInstance(inst, nullptr);
        return Result::Failure(ErrorCode::InvalidArgument, "framesInFlight must be >= 1");
    }
    if (desc.framesInFlight > caps.maxFramesInFlight) {
        ip.vkDestroyInstance(inst, nullptr);
        return Result::Failure(ErrorCode::Unsupported, "framesInFlight exceeds Caps.maxFramesInFlight");
    }

    std::vector<QueueType> reqQueues;
    if (desc.requestedQueues.empty()) {
        reqQueues.push_back(QueueType::Graphics);
    } else {
        std::set<QueueType> seen;
        for (QueueType qt : desc.requestedQueues) {
            if (!seen.insert(qt).second) {
                ip.vkDestroyInstance(inst, nullptr);
                return Result::Failure(ErrorCode::InvalidArgument, "Duplicate QueueType");
            }
            reqQueues.push_back(qt);
        }
    }

    uint32_t qfCount = 0;
    ip.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, nullptr);
    std::vector<VkQueueFamilyProperties> qfs(qfCount);
    ip.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, qfs.data());

    auto findFamily = [&](QueueType qt) -> std::optional<uint32_t> {
        VkFlags need = (qt == QueueType::Graphics)
                           ? VK_QUEUE_GRAPHICS_BIT
                           : (qt == QueueType::Compute ? VK_QUEUE_COMPUTE_BIT
                                                       : VK_QUEUE_TRANSFER_BIT);
        for (uint32_t i = 0; i < qfCount; ++i) {
            if ((qfs[i].queueFlags & need) != 0 &&
                (qt == QueueType::Graphics || (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0)) {
                return i;
            }
        }
        for (uint32_t i = 0; i < qfCount; ++i) {
            if ((qfs[i].queueFlags & need) != 0) return i;
        }
        return std::nullopt;
    };

    std::vector<std::tuple<QueueType, uint32_t, VkFlags>> assignedFamilies;
    std::set<uint32_t> uniqueFamilies;
    for (QueueType qt : reqQueues) {
        auto f = findFamily(qt);
        if (!f.has_value()) {
            ip.vkDestroyInstance(inst, nullptr);
            return Result::Failure(ErrorCode::Unsupported, "Requested queue family unavailable");
        }
        assignedFamilies.emplace_back(qt, *f, qfs[*f].queueFlags);
        uniqueFamilies.insert(*f);
    }

    float priority = 1.0f;
    std::vector<VkDeviceQueueCreateInfo> qcis;
    for (uint32_t fam : uniqueFamilies) {
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = fam;
        qci.queueCount = 1;
        qci.pQueuePriorities = &priority;
        qcis.push_back(qci);
    }

    const auto& devExts = probed.devExts;
    bool hasSwapchainExt = HasExtension(devExts, "VK_KHR_swapchain");
    std::vector<const char*> enabledDevExts;
    auto addDevExt = [&](const char* name) {
        for (const char* e : enabledDevExts) {
            if (std::strcmp(e, name) == 0) return;
        }
        if (HasExtension(devExts, name)) enabledDevExts.push_back(name);
    };

    bool swapchainExtEnabled = false;
    if (desc.enablePresentation) {
        if (!hasSwapchainExt) {
            ip.vkDestroyInstance(inst, nullptr);
            return Result::Failure(ErrorCode::Unsupported,
                                   "VK_KHR_swapchain not supported by selected physical device");
        }
        addDevExt("VK_KHR_swapchain");
        swapchainExtEnabled = true;
    }

    const bool isCore13 = (props.apiVersion >= VK_API_VERSION_1_3);
    struct VkDynamicRenderingFeatKHR_ABI {
        uint32_t sType;  // 1000044003
        void* pNext;
        VkBool32 dynamicRendering;
    } dynRendKhr{1000044003u, nullptr, VK_TRUE};

    struct VkSync2FeatKHR_ABI {
        uint32_t sType;  // 1000314002
        void* pNext;
        VkBool32 synchronization2;
    } sync2Khr{1000314002u, nullptr, VK_TRUE};

    struct VkTimelineSemFeatKHR_ABI {
        uint32_t sType;  // 1000207000
        void* pNext;
        VkBool32 timelineSemaphore;
    } timelineKhr{1000207000u, nullptr, VK_TRUE};

    VkPhysicalDeviceVulkan13Features enable13{};
    enable13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    enable13.dynamicRendering = caps.dynamicRendering ? VK_TRUE : VK_FALSE;
    enable13.synchronization2 = VK_TRUE;
    enable13.maintenance4 = probed.f13.maintenance4 ? VK_TRUE : VK_FALSE;

    VkPhysicalDeviceVulkan12Features enable12{};
    enable12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    enable12.timelineSemaphore = VK_TRUE;
    enable12.drawIndirectCount = caps.multiDrawIndirectCount ? VK_TRUE : VK_FALSE;
    enable12.bufferDeviceAddress = caps.bufferDeviceAddress ? VK_TRUE : VK_FALSE;
    enable12.hostQueryReset = probed.f12.hostQueryReset ? VK_TRUE : VK_FALSE;
    enable12.scalarBlockLayout = probed.f12.scalarBlockLayout ? VK_TRUE : VK_FALSE;
    enable12.vulkanMemoryModel = probed.f12.vulkanMemoryModel ? VK_TRUE : VK_FALSE;
    enable12.vulkanMemoryModelDeviceScope =
        probed.f12.vulkanMemoryModelDeviceScope ? VK_TRUE : VK_FALSE;
    if (caps.bindless) {
        enable12.descriptorIndexing = VK_TRUE;
        enable12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        enable12.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
        enable12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
        enable12.shaderUniformBufferArrayNonUniformIndexing =
            probed.f12.shaderUniformBufferArrayNonUniformIndexing;
        enable12.descriptorBindingPartiallyBound = VK_TRUE;
        enable12.descriptorBindingVariableDescriptorCount =
            probed.f12.descriptorBindingVariableDescriptorCount;
        enable12.runtimeDescriptorArray = VK_TRUE;
        if (caps.bindlessUpdateAfterBind) {
            enable12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
            enable12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
            enable12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
            enable12.descriptorBindingUniformBufferUpdateAfterBind =
                probed.f12.descriptorBindingUniformBufferUpdateAfterBind;
            enable12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
        }
    }

    void* featChain = nullptr;
    auto pushEnableFeat = [&](auto& st) {
        st.pNext = featChain;
        featChain = &st;
    };

    if (isCore13 && probed.f13.dynamicRendering == VK_TRUE) {
        pushEnableFeat(enable13);
        pushEnableFeat(enable12);
    } else {
        if (HasExtension(devExts, "VK_KHR_dynamic_rendering")) {
            addDevExt("VK_KHR_dynamic_rendering");
            caps.dynamicRendering = true;
            pushEnableFeat(dynRendKhr);
        }
        if (HasExtension(devExts, "VK_KHR_synchronization2")) {
            addDevExt("VK_KHR_synchronization2");
            pushEnableFeat(sync2Khr);
        }
        if (props.apiVersion >= VK_API_VERSION_1_2) {
            pushEnableFeat(enable12);
        } else if (HasExtension(devExts, "VK_KHR_timeline_semaphore")) {
            addDevExt("VK_KHR_timeline_semaphore");
            caps.timelineFence = true;
            pushEnableFeat(timelineKhr);
        }
    }

    VkPhysicalDeviceRobustness2FeaturesEXT enableRob2{};
    enableRob2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    if (probed.hasRobustness2 && probed.rob2.nullDescriptor == VK_TRUE) {
        addDevExt("VK_EXT_robustness2");
        enableRob2.nullDescriptor = VK_TRUE;
        pushEnableFeat(enableRob2);
    }

    VkPhysicalDeviceAccelerationStructureFeaturesKHR enableAs{};
    enableAs.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR enableRt{};
    enableRt.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR enableRq{};
    enableRq.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    if (caps.rayTracing || caps.rayQuery) {
        addDevExt("VK_KHR_deferred_host_operations");
        addDevExt("VK_KHR_acceleration_structure");
        enableAs.accelerationStructure = VK_TRUE;
        enableAs.descriptorBindingAccelerationStructureUpdateAfterBind =
            probed.asFeat.descriptorBindingAccelerationStructureUpdateAfterBind;
        pushEnableFeat(enableAs);

        if (caps.rayTracing) {
            addDevExt("VK_KHR_ray_tracing_pipeline");
            enableRt.rayTracingPipeline = VK_TRUE;
            enableRt.rayTracingPipelineTraceRaysIndirect =
                caps.rayTracingIndirect ? VK_TRUE : VK_FALSE;
            pushEnableFeat(enableRt);
        }

        if (caps.rayQuery) {
            addDevExt("VK_KHR_ray_query");
            enableRq.rayQuery = VK_TRUE;
            pushEnableFeat(enableRq);
        }
    }

    VkPhysicalDeviceMeshShaderFeaturesEXT enableMesh{};
    enableMesh.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
    if (caps.meshShader) {
        addDevExt("VK_EXT_mesh_shader");
        enableMesh.meshShader = VK_TRUE;
        enableMesh.taskShader = caps.taskShader ? VK_TRUE : VK_FALSE;
        pushEnableFeat(enableMesh);
    }

    VkPhysicalDeviceCustomBorderColorFeaturesEXT enableBorder{};
    enableBorder.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT;
    if (caps.customBorderColor) {
        addDevExt("VK_EXT_custom_border_color");
        enableBorder.customBorderColors = VK_TRUE;
        enableBorder.customBorderColorWithoutFormat = VK_TRUE;
        pushEnableFeat(enableBorder);
    }

    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT enableDiv{};
    enableDiv.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT;
    if (caps.vertexAttributeDivisor) {
        addDevExt("VK_EXT_vertex_attribute_divisor");
        enableDiv.vertexAttributeInstanceRateDivisor = VK_TRUE;
        enableDiv.vertexAttributeInstanceRateZeroDivisor =
            probed.divFeat.vertexAttributeInstanceRateZeroDivisor;
        pushEnableFeat(enableDiv);
    }

    VkPhysicalDeviceFeatures enable10{};
    enable10.multiDrawIndirect = caps.indirectDraw ? VK_TRUE : VK_FALSE;
    enable10.fillModeNonSolid = caps.wireframe ? VK_TRUE : VK_FALSE;
    enable10.wideLines = caps.wideLines ? VK_TRUE : VK_FALSE;
    enable10.depthClamp = caps.depthClamp ? VK_TRUE : VK_FALSE;
    enable10.samplerAnisotropy = (caps.maxSamplerAnisotropy > 1) ? VK_TRUE : VK_FALSE;
    enable10.pipelineStatisticsQuery = caps.pipelineStatisticsQuery ? VK_TRUE : VK_FALSE;
    enable10.fragmentStoresAndAtomics = probed.f2.features.fragmentStoresAndAtomics;
    enable10.vertexPipelineStoresAndAtomics = probed.f2.features.vertexPipelineStoresAndAtomics;
    enable10.shaderInt64 = probed.f2.features.shaderInt64;
    enable10.shaderSampledImageArrayDynamicIndexing =
        probed.f2.features.shaderSampledImageArrayDynamicIndexing;
    enable10.shaderStorageBufferArrayDynamicIndexing =
        probed.f2.features.shaderStorageBufferArrayDynamicIndexing;
    enable10.shaderStorageImageArrayDynamicIndexing =
        probed.f2.features.shaderStorageImageArrayDynamicIndexing;
    enable10.shaderUniformBufferArrayDynamicIndexing =
        probed.f2.features.shaderUniformBufferArrayDynamicIndexing;
    // M20：启用硬件块压缩纹理（ASTC LDR / BC7 / ETC2）
    enable10.textureCompressionETC2 = probed.f2.features.textureCompressionETC2;
    enable10.textureCompressionASTC_LDR = probed.f2.features.textureCompressionASTC_LDR;
    enable10.textureCompressionBC = probed.f2.features.textureCompressionBC;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = featChain;
    dci.queueCreateInfoCount = static_cast<uint32_t>(qcis.size());
    dci.pQueueCreateInfos = qcis.data();
    dci.enabledExtensionCount = static_cast<uint32_t>(enabledDevExts.size());
    dci.ppEnabledExtensionNames = enabledDevExts.data();
    dci.pEnabledFeatures = &enable10;

    VkDevice vkDev = VK_NULL_HANDLE;
    vr = ip.vkCreateDevice(pd, &dci, nullptr, &vkDev);
    if (vr != VK_SUCCESS) {
        ip.vkDestroyInstance(inst, nullptr);
        return VkResultToRhi(vr, "vkCreateDevice");
    }

    VkDeviceProcs dp{};
    if (!LoadVulkanDeviceProcs(ip, vkDev, dp)) {
        if (dp.vkDestroyDevice) dp.vkDestroyDevice(vkDev, nullptr);
        ip.vkDestroyInstance(inst, nullptr);
        return Result::Failure(ErrorCode::InternalError, "Failed to load Vulkan device procs");
    }

    AdapterInfo adapter{};
    adapter.adapterIndex = desc.adapterIndex;
    adapter.backend = BackendType::Vulkan;
    adapter.type = ToAdapterType(props.deviceType);
    adapter.name = InternAdapterName(props.deviceName);
    adapter.apiVersion = props.apiVersion;
    adapter.supportsPresent = hasSwapchainExt;
    adapter.capsPreview = caps;

    DeviceId newId = g_vkNextDeviceId.fetch_add(1, std::memory_order_acq_rel);
    auto vkDeviceObj = std::make_unique<VulkanDevice>(newId, inst, ip, pd, vkDev, dp, adapter, desc,
                                                      assignedFamilies, swapchainExtEnabled,
                                                      VK_NULL_HANDLE);
    out = std::move(vkDeviceObj);
    return Result::Success();
}

// ============================================================================
// VulkanDevice 成员实现
// ============================================================================
VulkanDevice::VulkanDevice(DeviceId id, VkInstance instance, const VkInstanceProcs& ip,
                           VkPhysicalDevice physDev, VkDevice vkDev, const VkDeviceProcs& dp,
                           const AdapterInfo& adapter, const DeviceDesc& desc,
                           const std::vector<std::tuple<QueueType, uint32_t, VkFlags>>& queueFamilies,
                           bool swapchainExtEnabled, VkDebugUtilsMessengerEXT debugMessenger)
    : statsEnabled_(desc.enableStats),
      id_(id),
      instance_(instance),
      ip_(ip),
      debugMessenger_(debugMessenger),
      physDev_(physDev),
      vkDev_(vkDev),
      dp_(dp),
      adapterInfo_(adapter),
      caps_(adapter.capsPreview),
      defaultAutoBarriers_(desc.enableAutomaticBarriersDefault),
      debugLayer_(desc.enableDebugLayer),
      uploadManager_(this),
      readbackManager_(this),
      swapchainExtEnabled_(swapchainExtEnabled) {
    ip_.vkGetPhysicalDeviceMemoryProperties(physDev_, &memProps_);

    VkProbedDeviceInfo probed = ProbePhysicalDevice(ip_, physDev_);
    nullDescriptorEnabled_ = (probed.hasRobustness2 && probed.rob2.nullDescriptor == VK_TRUE);
    astcLdrEnabled_ = (probed.f2.features.textureCompressionASTC_LDR == VK_TRUE);
    bcEnabled_ = (probed.f2.features.textureCompressionBC == VK_TRUE);
    etc2Enabled_ = (probed.f2.features.textureCompressionETC2 == VK_TRUE);
    if (desc.enableDebugLayer && !debugMessenger_ && ip_.vkCreateDebugUtilsMessengerEXT) {
        VkDebugUtilsMessengerCreateInfoEXT dmci{};
        dmci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        dmci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dmci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dmci.pfnUserCallback = &DebugMessengerCallback;
        dmci.pUserData = this;
        (void)ip_.vkCreateDebugUtilsMessengerEXT(instance_, &dmci, nullptr, &debugMessenger_);
    }
    if (probed.rtProps.shaderGroupHandleSize > 0) {
        rtHandleSize_ = probed.rtProps.shaderGroupHandleSize;
    }
    if (probed.rtProps.shaderGroupBaseAlignment > 0) {
        rtBaseAlign_ = std::max<uint32_t>(64u, probed.rtProps.shaderGroupBaseAlignment);
    }
    if (probed.asProps.minAccelerationStructureScratchOffsetAlignment > 0) {
        asScratchAlign_ =
            std::max<uint32_t>(256u, probed.asProps.minAccelerationStructureScratchOffsetAlignment);
    }
    if (caps_.taskShader) {
        maxTaskWorkgroupSize_[0] = std::max<uint32_t>(1u, probed.meshProps.maxTaskWorkGroupSize[0]);
        maxTaskWorkgroupSize_[1] = std::max<uint32_t>(1u, probed.meshProps.maxTaskWorkGroupSize[1]);
        maxTaskWorkgroupSize_[2] = std::max<uint32_t>(1u, probed.meshProps.maxTaskWorkGroupSize[2]);
    }

    if (desc.enableDebugLayer && debugMessenger_ == VK_NULL_HANDLE &&
        ip_.vkCreateDebugUtilsMessengerEXT) {
        VkDebugUtilsMessengerCreateInfoEXT mci{};
        mci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mci.pfnUserCallback = DebugMessengerCallback;
        mci.pUserData = this;
        (void)ip_.vkCreateDebugUtilsMessengerEXT(instance_, &mci, nullptr, &debugMessenger_);
    }

    // 创建默认 VkPipelineCache
    VkPipelineCacheCreateInfo pcci{};
    pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    (void)dp_.vkCreatePipelineCache(vkDev_, &pcci, nullptr, &vkPipelineCache_);

    // 为每条队列创建真实 VkQueue + Vulkan 1.2 Timeline VkSemaphore
    uint32_t qid = 1;
    for (const auto& [qt, famIdx, qFlags] : queueFamilies) {
        VkQueue vkq = VK_NULL_HANDLE;
        dp_.vkGetDeviceQueue(vkDev_, famIdx, 0, &vkq);

        VkSemaphoreTypeCreateInfo tci{};
        tci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        tci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        tci.initialValue = 0;

        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        sci.pNext = &tci;
        VkSemaphore sem = VK_NULL_HANDLE;
        (void)dp_.vkCreateSemaphore(vkDev_, &sci, nullptr, &sem);

        queues_.push_back(
            std::make_unique<VulkanQueue>(this, qt, qid++, famIdx, qFlags, vkq, sem));
    }
}

VulkanDevice::~VulkanDevice() {
    if (!isShutdown_.load(std::memory_order_acquire)) {
        (void)Shutdown();
    }
}

Result VulkanDevice::CheckUsable() const {
    if (isShutdown_.load(std::memory_order_acquire)) {
        return Result::Failure(ErrorCode::InvalidState, "VulkanDevice has been shut down");
    }
    ErrorCode fatal = fatalCode_.load(std::memory_order_acquire);
    if (fatal != ErrorCode::Ok) {
        std::lock_guard<std::mutex> lock(errorMutex_);
        return Result::Failure(fatal, fatalMessage_);
    }
    return Result::Success();
}

void VulkanDevice::SetFatalError(ErrorCode code, const std::string& msg) {
    ErrorCode expected = ErrorCode::Ok;
    if (fatalCode_.compare_exchange_strong(expected, code, std::memory_order_acq_rel)) {
        std::lock_guard<std::mutex> lock(errorMutex_);
        fatalMessage_ = msg;
        debugLayer_.ReportMessage(Severity::Error, "vulkan", msg.c_str());
    }
}

Result VulkanDevice::GetLastError() const {
    ErrorCode fatal = fatalCode_.load(std::memory_order_acquire);
    if (fatal == ErrorCode::Ok) return Result::Success();
    std::lock_guard<std::mutex> lock(errorMutex_);
    return Result::Failure(fatal, fatalMessage_);
}

FormatSupport VulkanDevice::QueryFormatSupport(Format f) const {
    switch (f) {
        case Format::ASTC4x4Unorm:
        case Format::ASTC4x4UnormSrgb:
        case Format::ASTC6x6Unorm:
        case Format::ASTC6x6UnormSrgb:
        case Format::ASTC8x8Unorm:
        case Format::ASTC8x8UnormSrgb:
            if (!astcLdrEnabled_) return FormatSupport::None;
            break;
        case Format::BC1Unorm:
        case Format::BC3Unorm:
        case Format::BC4Unorm:
        case Format::BC5Unorm:
        case Format::BC6HUFloat:
        case Format::BC7Unorm:
        case Format::BC7UnormSrgb:
            if (!bcEnabled_) return FormatSupport::None;
            break;
        case Format::ETC2RGB8Unorm:
        case Format::ETC2RGBA8Unorm:
        case Format::EACR11Unorm:
        case Format::EACRG11Unorm:
            if (!etc2Enabled_) return FormatSupport::None;
            break;
        default:
            break;
    }
    VkFormat vf = ToVkFormat(f);
    if (vf == VK_FORMAT_UNDEFINED) return FormatSupport::None;
    VkFormatProperties fp{};
    ip_.vkGetPhysicalDeviceFormatProperties(physDev_, vf, &fp);
    VkFlags opt = fp.optimalTilingFeatures;
    FormatSupport sup = FormatSupport::None;
    if (opt & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) sup |= FormatSupport::Sampled;
    if (opt & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) sup |= FormatSupport::Storage;
    if (opt & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) sup |= FormatSupport::ColorAttachment;
    if (opt & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) sup |= FormatSupport::DepthStencil;
    if (opt & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) sup |= FormatSupport::CopySrc;
    if (opt & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) sup |= FormatSupport::CopyDst;
    return sup;
}

FormatInfo VulkanDevice::GetFormatInfo(Format f, TextureAspect aspect) const {
    return GetStaticFormatInfo(f, aspect);
}

const ShaderReflection* VulkanDevice::GetReflection(Handle<Shader> h) const {
    if (isShutdown_.load(std::memory_order_acquire)) return nullptr;
    auto* s = shaders_.Get(h, id_);
    return s ? &s->reflection : nullptr;
}

uint32_t VulkanDevice::FindMemoryTypeIndex(uint32_t typeBits, VkFlags requiredProps) const {
    for (uint32_t i = 0; i < memProps_.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) != 0 &&
            (memProps_.memoryTypes[i].propertyFlags & requiredProps) == requiredProps) {
            return i;
        }
    }
    // 回退：放宽到任意匹配 typeBits 的类型
    for (uint32_t i = 0; i < memProps_.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) != 0) return i;
    }
    return UINT32_MAX;
}

uint32_t VulkanDevice::CaptureQueueWatermarks(VkQueueWatermark out[kMaxQueues]) const {
    uint32_t n = 0;
    for (const auto& q : queues_) {
        if (n < kMaxQueues) out[n++] = {q.get(), q->GetLastSubmittedValue()};
    }
    return n;
}

VulkanQueue* VulkanDevice::FindQueueById(uint32_t qid) const {
    for (const auto& q : queues_) {
        if (q->GetQueueId() == qid) return q.get();
    }
    return nullptr;
}

VulkanQueue* VulkanDevice::FindQueueByType(QueueType qt) const {
    for (const auto& q : queues_) {
        if (q->GetQueueType() == qt) return q.get();
    }
    return nullptr;
}

bool VulkanDevice::IsIssuedQueueSubmitToken(const SubmissionToken& t) const {
    if (!t.IsValid() || t.deviceId != id_) return false;
    VulkanQueue* q = FindQueueById(t.queueId);
    return q && t.value <= q->GetLastSubmittedValue();
}

bool VulkanDevice::IsTokenComplete(const SubmissionToken& t) const {
    if (isShutdown_.load(std::memory_order_acquire) ||
        fatalCode_.load(std::memory_order_acquire) != ErrorCode::Ok) {
        return false;
    }
    if (!IsIssuedQueueSubmitToken(t)) return false;
    VulkanQueue* q = FindQueueById(t.queueId);
    return q && q->GetCompletedValue() >= t.value;
}

Result VulkanDevice::WaitForToken(const SubmissionToken& t, uint64_t timeoutNs) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!IsIssuedQueueSubmitToken(t)) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid queue SubmissionToken");
    }
    VulkanQueue* q = FindQueueById(t.queueId);
    return q->GetVulkanFence().Wait(t.value, timeoutNs);
}

// ============================================================================
// Buffer / BufferView / MapBuffer
// ============================================================================
Result VulkanDevice::CreateBuffer(const BufferDesc& desc, Handle<Buffer>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;

    if (desc.size == 0 || desc.usage == BufferUsage::None) {
        return Result::Failure(ErrorCode::InvalidArgument, "Buffer size/usage invalid");
    }
    if (desc.initialState != ResourceState::Undefined &&
        desc.initialState != ResourceState::Common) {
        return Result::Failure(ErrorCode::InvalidArgument, "Buffer initialState invalid");
    }
    if (Has(desc.usage, BufferUsage::DeviceAddress) && !caps_.bufferDeviceAddress) {
        return Result::Failure(ErrorCode::Unsupported, "BufferUsage::DeviceAddress unsupported");
    }
    const bool hasAccelStruct = caps_.rayTracing || caps_.rayQuery;
    if (Has(desc.usage, BufferUsage::AccelerationStructureInput) && !hasAccelStruct) {
        return Result::Failure(ErrorCode::Unsupported,
                               "BufferUsage::AccelerationStructureInput requires Caps.rayTracing or Caps.rayQuery");
    }
    if (desc.memory == MemoryType::Upload && Has(desc.usage, BufferUsage::CopyDst)) {
        return Result::Failure(ErrorCode::InvalidArgument, "Upload buffer cannot have CopyDst");
    }
    if (desc.memory == MemoryType::Readback && desc.usage != BufferUsage::CopyDst) {
        return Result::Failure(ErrorCode::InvalidArgument, "Readback buffer only allows CopyDst");
    }

    uint64_t allocSize = desc.size;
    if (Has(desc.usage, BufferUsage::Uniform)) {
        allocSize = AlignUp64(allocSize, caps_.minUniformBufferOffsetAlignment);
    }

    const bool needsDeviceAddr =
        caps_.bufferDeviceAddress &&
        (Has(desc.usage, BufferUsage::DeviceAddress) ||
         (hasAccelStruct && Has(desc.usage, BufferUsage::AccelerationStructureInput)) ||
         (caps_.rayTracingIndirect && Has(desc.usage, BufferUsage::Indirect)));

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = allocSize;
    bci.usage = ToVkBufferUsage(desc.usage);
    if (needsDeviceAddr) bci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    bci.sharingMode = (desc.sharing == SharingMode::Concurrent) ? VK_SHARING_MODE_CONCURRENT
                                                                : VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer vkBuf = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateBuffer(vkDev_, &bci, nullptr, &vkBuf);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateBuffer");

    VkMemoryRequirements req{};
    dp_.vkGetBufferMemoryRequirements(vkDev_, vkBuf, &req);

    VkFlags memFlags = (desc.memory == MemoryType::GpuOnly)
                           ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
                           : (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    uint32_t memIdx = FindMemoryTypeIndex(req.memoryTypeBits, memFlags);
    if (memIdx == UINT32_MAX) {
        dp_.vkDestroyBuffer(vkDev_, vkBuf, nullptr);
        return Result::Failure(ErrorCode::OutOfMemory, "No suitable Vulkan memory type for Buffer");
    }

    VkMemoryAllocateFlagsInfo flagsInfo{};
    flagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;
    if (needsDeviceAddr) {
        mai.pNext = &flagsInfo;
    }

    VkDeviceMemory mem = VK_NULL_HANDLE;
    vr = dp_.vkAllocateMemory(vkDev_, &mai, nullptr, &mem);
    if (vr != VK_SUCCESS) {
        dp_.vkDestroyBuffer(vkDev_, vkBuf, nullptr);
        return VkResultToRhi(vr, "vkAllocateMemory(Buffer)");
    }

    vr = dp_.vkBindBufferMemory(vkDev_, vkBuf, mem, 0);
    if (vr != VK_SUCCESS) {
        dp_.vkFreeMemory(vkDev_, mem, nullptr);
        dp_.vkDestroyBuffer(vkDev_, vkBuf, nullptr);
        return VkResultToRhi(vr, "vkBindBufferMemory");
    }

    auto obj = std::make_unique<VkBufferObj>();
    obj->buffer = vkBuf;
    obj->memory = mem;
    obj->info.size = desc.size;
    obj->info.usage = desc.usage;
    obj->info.memory = desc.memory;
    obj->info.structuredStride = desc.structuredStride;
    if (needsDeviceAddr && dp_.vkGetBufferDeviceAddress) {
        VkBufferDeviceAddressInfo dai{};
        dai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        dai.buffer = vkBuf;
        obj->internalDeviceAddress = dp_.vkGetBufferDeviceAddress(vkDev_, &dai);
        if (Has(desc.usage, BufferUsage::DeviceAddress)) {
            obj->info.deviceAddress = obj->internalDeviceAddress;
        }
    }
    obj->sharing = desc.sharing;
    if (desc.debugName) obj->debugName = desc.debugName;

    out = buffers_.Allocate(id_, std::move(obj));
    if (statsEnabled_) statResourceBytes_.fetch_add(req.size, std::memory_order_relaxed);
    return Result::Success();
}

Result VulkanDevice::AllocateInternalDeviceBuffer(uint64_t sizeBytes, VkFlags vkUsage,
                                                  VkFlags memProps, bool poolOwned, bool sbtOwned,
                                                  Handle<Buffer>& out) {
    out = {};
    uint64_t allocSize = std::max<uint64_t>(sizeBytes, 64);
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = allocSize;
    bci.usage = vkUsage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer vkBuf = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateBuffer(vkDev_, &bci, nullptr, &vkBuf);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateBuffer(Internal)");

    VkMemoryRequirements req{};
    dp_.vkGetBufferMemoryRequirements(vkDev_, vkBuf, &req);
    uint32_t memIdx = FindMemoryTypeIndex(req.memoryTypeBits, memProps);
    if (memIdx == UINT32_MAX) {
        dp_.vkDestroyBuffer(vkDev_, vkBuf, nullptr);
        return Result::Failure(ErrorCode::OutOfMemory, "No suitable memory for internal buffer");
    }

    VkMemoryAllocateFlagsInfo flagsInfo{};
    flagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;
    if ((vkUsage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0) {
        mai.pNext = &flagsInfo;
    }

    VkDeviceMemory mem = VK_NULL_HANDLE;
    vr = dp_.vkAllocateMemory(vkDev_, &mai, nullptr, &mem);
    if (vr != VK_SUCCESS) {
        dp_.vkDestroyBuffer(vkDev_, vkBuf, nullptr);
        return VkResultToRhi(vr, "vkAllocateMemory(Internal)");
    }

    vr = dp_.vkBindBufferMemory(vkDev_, vkBuf, mem, 0);
    if (vr != VK_SUCCESS) {
        dp_.vkFreeMemory(vkDev_, mem, nullptr);
        dp_.vkDestroyBuffer(vkDev_, vkBuf, nullptr);
        return VkResultToRhi(vr, "vkBindBufferMemory(Internal)");
    }

    auto obj = std::make_unique<VkBufferObj>();
    obj->buffer = vkBuf;
    obj->memory = mem;
    obj->info.size = allocSize;
    obj->info.usage = BufferUsage::CopySrc | BufferUsage::DeviceAddress;
    obj->info.memory = (memProps & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0 ? MemoryType::Upload
                                                                             : MemoryType::GpuOnly;
    if ((vkUsage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0 && dp_.vkGetBufferDeviceAddress) {
        VkBufferDeviceAddressInfo dai{};
        dai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        dai.buffer = vkBuf;
        obj->internalDeviceAddress = dp_.vkGetBufferDeviceAddress(vkDev_, &dai);
        obj->info.deviceAddress = obj->internalDeviceAddress;
    }
    if (sbtOwned && (memProps & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0) {
        void* ptr = nullptr;
        if (dp_.vkMapMemory(vkDev_, mem, 0, VK_WHOLE_SIZE, 0, &ptr) == VK_SUCCESS) {
            obj->mapped = true;
            obj->mappedPtr = ptr;
            std::memset(ptr, 0, static_cast<size_t>(allocSize));
        }
    }

    out = buffers_.Allocate(id_, std::move(obj), poolOwned, false, sbtOwned);
    if (statsEnabled_) statResourceBytes_.fetch_add(req.size, std::memory_order_relaxed);
    return Result::Success();
}

void VulkanDevice::ReleaseInternalDeviceBuffer(Handle<Buffer> h) {
    if (!h.IsValid()) return;
    VkQueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    (void)buffers_.MarkPendingDelete(h, id_, wms, wmCount, true);
}

Result VulkanDevice::CreateBufferView(const BufferViewDesc& desc, Handle<BufferView>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    ErrorCode ec = buffers_.Validate(desc.buffer, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* buf = buffers_.Get(desc.buffer, id_);
    if (!Has(buf->info.usage, BufferUsage::Storage)) {
        return Result::Failure(ErrorCode::ValidationFailed, "BufferView requires Storage usage");
    }
    bool hasFormat = (desc.format != Format::Undefined);
    bool hasStride = (desc.stride != 0);
    if (hasFormat == hasStride) {
        return Result::Failure(ErrorCode::InvalidArgument, "Set exactly one of format or stride");
    }
    uint64_t sz = (desc.size == 0) ? (buf->info.size - desc.offset) : desc.size;
    if (desc.offset >= buf->info.size || sz == 0 || desc.offset + sz > buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "BufferView range out of bounds");
    }

    VkBufferView vkView = VK_NULL_HANDLE;
    if (hasFormat) {
        VkBufferViewCreateInfo bvci{};
        bvci.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
        bvci.buffer = buf->buffer;
        bvci.format = ToVkFormat(desc.format);
        bvci.offset = desc.offset;
        bvci.range = sz;
        VkResult vr = dp_.vkCreateBufferView(vkDev_, &bvci, nullptr, &vkView);
        if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateBufferView");
    }

    auto obj = std::make_unique<VkBufferViewObj>();
    obj->view = vkView;
    obj->buffer = desc.buffer;
    obj->offset = desc.offset;
    obj->size = sz;
    obj->format = desc.format;
    obj->stride = desc.stride;
    out = bufferViews_.Allocate(id_, std::move(obj));
    return Result::Success();
}

BufferInfo VulkanDevice::GetBufferInfo(Handle<Buffer> h) const {
    if (isShutdown_.load(std::memory_order_acquire)) return {};
    auto* b = buffers_.Get(h, id_);
    return b ? b->info : BufferInfo{};
}

Result VulkanDevice::MapBuffer(Handle<Buffer> h, void** outMapped) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!outMapped) return Result::Failure(ErrorCode::InvalidArgument, "outMapped is null");
    *outMapped = nullptr;

    ErrorCode ec = buffers_.Validate(h, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* b = buffers_.Get(h, id_);
    if (b->info.memory != MemoryType::Upload) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "MapBuffer only allows MemoryType::Upload");
    }
    if (b->mapped) return Result::Failure(ErrorCode::AlreadyInUse, "Buffer already mapped");

    void* ptr = nullptr;
    VkResult vr = dp_.vkMapMemory(vkDev_, b->memory, 0, VK_WHOLE_SIZE, 0, &ptr);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkMapMemory");
    b->mapped = true;
    b->mappedPtr = ptr;
    *outMapped = ptr;
    return Result::Success();
}

void VulkanDevice::UnmapBuffer(Handle<Buffer> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return;
    auto* b = buffers_.Get(h, id_);
    if (!b || b->info.memory != MemoryType::Upload || !b->mapped) return;
    dp_.vkUnmapMemory(vkDev_, b->memory);
    b->mapped = false;
    b->mappedPtr = nullptr;
}

// ============================================================================
// Texture / TextureView / Sampler / QueryPool / CommandList
// ============================================================================
Result VulkanDevice::CreateTexture(const TextureDesc& desc, Handle<Texture>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (desc.format == Format::Undefined || desc.usage == TextureUsage::None ||
        Has(desc.usage, TextureUsage::Present) || desc.extent.width == 0 ||
        desc.extent.height == 0 || desc.extent.depth == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid TextureDesc");
    }
    if (desc.memory != MemoryType::GpuOnly) {
        return Result::Failure(ErrorCode::Unsupported, "Textures require MemoryType::GpuOnly");
    }

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    if (!desc.allowedViewFormats.empty()) ici.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (desc.type == TextureType::Cube) ici.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ici.imageType = ToVkImageType(desc.type);
    ici.format = ToVkFormat(desc.format);
    ici.extent = {desc.extent.width, desc.extent.height, desc.extent.depth};
    ici.mipLevels = desc.mipLevels;
    ici.arrayLayers = desc.arrayLayers;
    ici.samples = static_cast<VkSampleCountFlagBits>(desc.sampleCount);
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = ToVkImageUsage(desc.usage);
    ici.sharingMode = (desc.sharing == SharingMode::Concurrent) ? VK_SHARING_MODE_CONCURRENT
                                                                : VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage img = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateImage(vkDev_, &ici, nullptr, &img);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateImage");

    VkMemoryRequirements req{};
    dp_.vkGetImageMemoryRequirements(vkDev_, img, &req);
    uint32_t memIdx = FindMemoryTypeIndex(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memIdx == UINT32_MAX) {
        dp_.vkDestroyImage(vkDev_, img, nullptr);
        return Result::Failure(ErrorCode::OutOfMemory, "No suitable Vulkan memory type for Image");
    }

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    vr = dp_.vkAllocateMemory(vkDev_, &mai, nullptr, &mem);
    if (vr != VK_SUCCESS) {
        dp_.vkDestroyImage(vkDev_, img, nullptr);
        return VkResultToRhi(vr, "vkAllocateMemory(Image)");
    }
    vr = dp_.vkBindImageMemory(vkDev_, img, mem, 0);
    if (vr != VK_SUCCESS) {
        dp_.vkFreeMemory(vkDev_, mem, nullptr);
        dp_.vkDestroyImage(vkDev_, img, nullptr);
        return VkResultToRhi(vr, "vkBindImageMemory");
    }

    auto obj = std::make_unique<VkTextureObj>();
    obj->image = img;
    obj->memory = mem;
    obj->info.format = desc.format;
    obj->info.type = desc.type;
    obj->info.extent = desc.extent;
    obj->info.mipLevels = desc.mipLevels;
    obj->info.arrayLayers = desc.arrayLayers;
    obj->info.sampleCount = desc.sampleCount;
    obj->info.usage = desc.usage;
    obj->sharing = desc.sharing;
    obj->allowedViewFormats.assign(desc.allowedViewFormats.begin(), desc.allowedViewFormats.end());
    if (desc.debugName) obj->debugName = desc.debugName;

    out = textures_.Allocate(id_, std::move(obj));
    if (statsEnabled_) statResourceBytes_.fetch_add(req.size, std::memory_order_relaxed);
    return Result::Success();
}

Result VulkanDevice::CreateTextureView(const TextureViewDesc& desc, Handle<TextureView>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    ErrorCode ec = textures_.Validate(desc.texture, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* tex = textures_.Get(desc.texture, id_);

    Format vf = (desc.format == Format::Undefined) ? tex->info.format : desc.format;
    if (vf != tex->info.format) {
        if (std::find(tex->allowedViewFormats.begin(), tex->allowedViewFormats.end(), vf) ==
            tex->allowedViewFormats.end()) {
            return Result::Failure(ErrorCode::Unsupported, "View format not in allowedViewFormats");
        }
    }
    uint32_t mipCnt = (desc.mipCount == 0) ? (tex->info.mipLevels - desc.baseMip) : desc.mipCount;
    uint32_t layerCnt = (desc.arrayLayerCount == 0) ? (tex->info.arrayLayers - desc.baseArrayLayer)
                                                    : desc.arrayLayerCount;
    if (desc.baseMip + mipCnt > tex->info.mipLevels ||
        desc.baseArrayLayer + layerCnt > tex->info.arrayLayers) {
        return Result::Failure(ErrorCode::InvalidArgument, "TextureView subresource out of bounds");
    }

    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = tex->image;
    ivci.viewType = ToVkImageViewType(desc.viewType);
    ivci.format = ToVkFormat(vf);
    ivci.subresourceRange.aspectMask = ToVkImageAspect(vf, desc.aspect);
    ivci.subresourceRange.baseMipLevel = desc.baseMip;
    ivci.subresourceRange.levelCount = mipCnt;
    ivci.subresourceRange.baseArrayLayer = desc.baseArrayLayer;
    ivci.subresourceRange.layerCount = layerCnt;

    VkImageView view = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateImageView(vkDev_, &ivci, nullptr, &view);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateImageView");

    auto obj = std::make_unique<VkTextureViewObj>();
    obj->view = view;
    obj->texture = desc.texture;
    obj->viewType = desc.viewType;
    obj->format = vf;
    obj->aspect = desc.aspect;
    obj->baseMip = desc.baseMip;
    obj->mipCount = mipCnt;
    obj->baseArrayLayer = desc.baseArrayLayer;
    obj->arrayLayerCount = layerCnt;
    out = textureViews_.Allocate(id_, std::move(obj));
    return Result::Success();
}

TextureInfo VulkanDevice::GetTextureInfo(Handle<Texture> h) const {
    if (isShutdown_.load(std::memory_order_acquire)) return {};
    auto* t = textures_.Get(h, id_);
    return t ? t->info : TextureInfo{};
}

Result VulkanDevice::CreateSampler(const SamplerDesc& desc, Handle<Sampler>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (desc.minLod > desc.maxLod || desc.maxAnisotropy < 1) {
        return Result::Failure(ErrorCode::InvalidArgument, "Invalid SamplerDesc");
    }
    if (desc.maxAnisotropy > caps_.maxSamplerAnisotropy) {
        return Result::Failure(ErrorCode::Unsupported, "maxAnisotropy exceeds Caps");
    }
    if (desc.border == BorderColor::Custom && !caps_.customBorderColor) {
        return Result::Failure(ErrorCode::Unsupported, "BorderColor::Custom unsupported");
    }

    VkSamplerCustomBorderColorCreateInfoEXT cbci{};
    cbci.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT;
    cbci.customBorderColor.float32[0] = desc.customBorderColor.r;
    cbci.customBorderColor.float32[1] = desc.customBorderColor.g;
    cbci.customBorderColor.float32[2] = desc.customBorderColor.b;
    cbci.customBorderColor.float32[3] = desc.customBorderColor.a;
    cbci.format = VK_FORMAT_UNDEFINED;

    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    if (desc.border == BorderColor::Custom) sci.pNext = &cbci;
    sci.magFilter = ToVkFilter(desc.magFilter);
    sci.minFilter = ToVkFilter(desc.minFilter);
    sci.mipmapMode = ToVkMipmapMode(desc.mipFilter);
    sci.addressModeU = ToVkAddressMode(desc.addressU);
    sci.addressModeV = ToVkAddressMode(desc.addressV);
    sci.addressModeW = ToVkAddressMode(desc.addressW);
    sci.mipLodBias = desc.mipLodBias;
    sci.anisotropyEnable = (desc.maxAnisotropy > 1) ? VK_TRUE : VK_FALSE;
    sci.maxAnisotropy = static_cast<float>(desc.maxAnisotropy);
    sci.compareEnable = desc.enableCompare ? VK_TRUE : VK_FALSE;
    sci.compareOp = ToVkCompareOp(desc.compare);
    sci.minLod = desc.minLod;
    sci.maxLod = desc.maxLod;
    sci.borderColor = ToVkBorderColor(desc.border);

    VkSampler samp = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateSampler(vkDev_, &sci, nullptr, &samp);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateSampler");

    auto obj = std::make_unique<VkSamplerObj>();
    obj->sampler = samp;
    out = samplers_.Allocate(id_, std::move(obj));
    return Result::Success();
}

namespace {
VkFlags ToVkPipelineStatisticFlags(PipelineStatisticFlags s, uint32_t* outCount) {
    VkFlags vk = 0;
    uint32_t cnt = 0;
    auto addBit = [&](PipelineStatisticFlags rf, VkFlags vf) {
        if (Has(s, rf)) {
            vk |= vf;
            ++cnt;
        }
    };
    addBit(PipelineStatisticFlags::InputAssemblyVertices, 0x00000001u);
    addBit(PipelineStatisticFlags::InputAssemblyPrimitives, 0x00000002u);
    addBit(PipelineStatisticFlags::VertexShaderInvocations, 0x00000004u);
    addBit(PipelineStatisticFlags::ClipperInvocations, 0x00000020u);
    addBit(PipelineStatisticFlags::ClipperPrimitivesOut, 0x00000040u);
    addBit(PipelineStatisticFlags::FragmentShaderInvocations, 0x00000080u);
    addBit(PipelineStatisticFlags::ComputeShaderInvocations, 0x00000400u);
    if (outCount) *outCount = cnt;
    return vk;
}
}  // namespace

Result VulkanDevice::CreateQueryPool(const QueryPoolDesc& desc, Handle<QueryPool>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (desc.count == 0) return Result::Failure(ErrorCode::InvalidArgument, "QueryPool count == 0");
    if (desc.count > caps_.maxQueriesPerPool) {
        return Result::Failure(ErrorCode::Unsupported, "QueryPool count exceeds Caps");
    }
    if (desc.type == QueryType::Timestamp && !caps_.timestampQuery) {
        return Result::Failure(ErrorCode::Unsupported, "Timestamp queries unsupported");
    }
    if (desc.type == QueryType::PipelineStatistics) {
        if (!caps_.pipelineStatisticsQuery) {
            return Result::Failure(ErrorCode::Unsupported, "PipelineStatistics unsupported");
        }
        if (desc.statistics == PipelineStatisticFlags::None) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "PipelineStatistics requires non-zero statistics flags");
        }
    }

    VkQueryPoolCreateInfo qpci{};
    qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryCount = desc.count;
    if (desc.type == QueryType::Timestamp) qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    else if (desc.type == QueryType::Occlusion) qpci.queryType = VK_QUERY_TYPE_OCCLUSION;
    else {
        qpci.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
        qpci.pipelineStatistics = ToVkPipelineStatisticFlags(desc.statistics, nullptr);
    }

    VkQueryPool qp = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateQueryPool(vkDev_, &qpci, nullptr, &qp);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateQueryPool");

    auto obj = std::make_unique<VkQueryPoolObj>();
    obj->pool = qp;
    obj->type = desc.type;
    obj->count = desc.count;
    obj->statistics = desc.statistics;
    out = queryPools_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result VulkanDevice::GetQueryResults(Handle<QueryPool> h, uint32_t first,
                                     std::span<QueryResult> out, uint64_t timeoutNs) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (timeoutNs == UINT64_MAX) {
        return Result::Failure(ErrorCode::InvalidArgument, "GetQueryResults forbids UINT64_MAX");
    }
    ErrorCode ec = queryPools_.Validate(h, id_);
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* qp = queryPools_.Get(h, id_);
    if (first > qp->count || out.size() > qp->count - first) {
        return Result::Failure(ErrorCode::InvalidArgument, "Query range out of bounds");
    }
    if (out.empty()) return Result::Success();

    if (qp->lastWriteQueue && qp->lastWriteValue > 0 &&
        qp->lastWriteQueue->GetCompletedValue() < qp->lastWriteValue) {
        if (timeoutNs == 0) {
            for (auto& q : out) q = QueryResult{};
            return Result::Success();
        }
        Result wr = qp->lastWriteQueue->GetTimelineFence()->Wait(qp->lastWriteValue, timeoutNs);
        if (!wr.ok()) return wr;
    }

    uint32_t valuesPerQuery = 1;
    if (qp->type == QueryType::PipelineStatistics) {
        ToVkPipelineStatisticFlags(qp->statistics, &valuesPerQuery);
        valuesPerQuery = std::max<uint32_t>(1u, valuesPerQuery);
    }
    const size_t u64PerSlot = static_cast<size_t>(valuesPerQuery) + 1;
    std::vector<uint64_t> raw(out.size() * u64PerSlot, 0);
    VkFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    VkResult vr = dp_.vkGetQueryPoolResults(
        vkDev_, qp->pool, first, static_cast<uint32_t>(out.size()),
        raw.size() * sizeof(uint64_t), raw.data(),
        static_cast<VkDeviceSize>(u64PerSlot * sizeof(uint64_t)), flags);
    if (vr != VK_SUCCESS && vr != VK_NOT_READY) {
        return VkResultToRhi(vr, "vkGetQueryPoolResults");
    }
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = QueryResult{};
        const uint64_t* base = raw.data() + i * u64PerSlot;
        out[i].available = (base[valuesPerQuery] != 0);
        if (!out[i].available) continue;
        if (qp->type != QueryType::PipelineStatistics) {
            out[i].value = base[0];
        } else {
            size_t k = 0;
            if (Has(qp->statistics, PipelineStatisticFlags::InputAssemblyVertices))
                out[i].pipelineStats.inputAssemblyVertices = base[k++];
            if (Has(qp->statistics, PipelineStatisticFlags::InputAssemblyPrimitives))
                out[i].pipelineStats.inputAssemblyPrimitives = base[k++];
            if (Has(qp->statistics, PipelineStatisticFlags::VertexShaderInvocations))
                out[i].pipelineStats.vertexShaderInvocations = base[k++];
            if (Has(qp->statistics, PipelineStatisticFlags::ClipperInvocations))
                out[i].pipelineStats.clipperInvocations = base[k++];
            if (Has(qp->statistics, PipelineStatisticFlags::ClipperPrimitivesOut))
                out[i].pipelineStats.clipperPrimitivesOut = base[k++];
            if (Has(qp->statistics, PipelineStatisticFlags::FragmentShaderInvocations))
                out[i].pipelineStats.fragmentShaderInvocations = base[k++];
            if (Has(qp->statistics, PipelineStatisticFlags::ComputeShaderInvocations))
                out[i].pipelineStats.computeShaderInvocations = base[k++];
            out[i].value = base[0];
        }
    }
    return Result::Success();
}

Result VulkanDevice::CreateCommandList(const CommandListDesc& desc, Handle<CommandList>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    VulkanQueue* q = FindQueueByType(desc.queueType);
    if (!q) return Result::Failure(ErrorCode::Unsupported, "QueueType unavailable on VulkanDevice");

    if (desc.level == CommandListLevel::Secondary) {
        if (desc.queueType != QueueType::Graphics) {
            return Result::Failure(ErrorCode::Unsupported,
                                   "Secondary CommandList only supported on Graphics queue");
        }
        if (!desc.inheritance) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "Secondary CommandList requires RenderPassInheritanceDesc");
        }
        const auto& inh = *desc.inheritance;
        if (inh.colorFormats.empty() && inh.depthStencilFormat == Format::Undefined) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "RenderPassInheritanceDesc requires at least one attachment format");
        }
        if (inh.sampleCount == 0 || (inh.sampleCount & (inh.sampleCount - 1)) != 0) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "RenderPassInheritanceDesc sampleCount must be power of two");
        }
    }

    bool autoBar = defaultAutoBarriers_;
    if (desc.automaticBarriers == AutomaticBarrierMode::Enabled) autoBar = true;
    else if (desc.automaticBarriers == AutomaticBarrierMode::Disabled) autoBar = false;

    auto obj = std::make_unique<VulkanCommandList>(this, desc, autoBar, q->GetFamilyIndex());
    out = commandLists_.Allocate(id_, std::move(obj));
    return Result::Success();
}

Result VulkanDevice::CreateTransientPool(const TransientPoolDesc& desc,
                                         Handle<TransientResourcePool>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    bool expected = false;
    if (!hasActiveTransientPool_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return Result::Failure(ErrorCode::InvalidState, "Only one active TransientPool per Device");
    }
    auto obj = std::make_unique<VulkanTransientPool>(this, desc);
    out = transientPools_.Allocate(id_, std::move(obj));
    return Result::Success();
}

uint32_t VulkanDevice::AllocateSwapChainQueueId() {
    std::lock_guard<std::mutex> lock(scMutex_);
    uint32_t id = nextScQueueId_++;
    scLastIssued_[id] = 0;
    return id;
}

SubmissionToken VulkanDevice::IssueSwapChainToken(uint32_t scQueueId, VkSemaphore binarySem) {
    std::lock_guard<std::mutex> lock(scMutex_);
    FenceValue v = ++scLastIssued_[scQueueId];
    scPendingSemaphores_[{scQueueId, v}] = binarySem;
    return SubmissionToken{id_, scQueueId, v};
}

VkSemaphore VulkanDevice::ConsumeSwapChainBinarySemaphore(const SubmissionToken& t) {
    std::lock_guard<std::mutex> lock(scMutex_);
    auto it = scPendingSemaphores_.find({t.queueId, t.value});
    if (it == scPendingSemaphores_.end()) return VK_NULL_HANDLE;
    VkSemaphore sem = it->second;
    scPendingSemaphores_.erase(it);
    return sem;
}

void VulkanDevice::SetSwapChainRenderFinishedSemaphores(Handle<SwapChain> sc,
                                                        const std::vector<VkSemaphore>& sems) {
    std::lock_guard<std::mutex> lock(scMutex_);
    scRenderFinishedSems_[sc.index] = sems;
}

void VulkanDevice::ClearSwapChainRenderFinishedSemaphores(Handle<SwapChain> sc) {
    std::lock_guard<std::mutex> lock(scMutex_);
    scRenderFinishedSems_.erase(sc.index);
}

VkSemaphore VulkanDevice::FindSwapChainRenderFinishedSemaphore(Handle<SwapChain> sc,
                                                               uint32_t imageIndex) const {
    std::lock_guard<std::mutex> lock(scMutex_);
    auto it = scRenderFinishedSems_.find(sc.index);
    if (it == scRenderFinishedSems_.end() || imageIndex >= it->second.size()) return VK_NULL_HANDLE;
    return it->second[imageIndex];
}

void VulkanDevice::BindTokenToPresentSemaphore(const SubmissionToken& tok, VkSemaphore sem) {
    std::lock_guard<std::mutex> lock(scMutex_);
    tokenPresentWaitSems_[{tok.queueId, tok.value}] = sem;
}

VkSemaphore VulkanDevice::ConsumePresentWaitSemaphore(const SubmissionToken& tok) {
    std::lock_guard<std::mutex> lock(scMutex_);
    auto it = tokenPresentWaitSems_.find({tok.queueId, tok.value});
    if (it == tokenPresentWaitSems_.end()) return VK_NULL_HANDLE;
    VkSemaphore sem = it->second;
    tokenPresentWaitSems_.erase(it);
    return sem;
}

Result VulkanDevice::RegisterSwapChainImage(VkImage img, Format fmt, Extent2D ext,
                                            TextureUsage usage, Handle<Texture>& outTex,
                                            Handle<TextureView>& outView) {
    auto obj = std::make_unique<VkTextureObj>();
    obj->image = img;
    obj->ownsImage = false;
    obj->ownsMemory = false;
    obj->isSwapChainImage = true;
    obj->info.format = fmt;
    obj->info.type = TextureType::Texture2D;
    obj->info.extent = {ext.width, ext.height, 1};
    obj->info.mipLevels = 1;
    obj->info.arrayLayers = 1;
    obj->info.sampleCount = 1;
    obj->info.usage = usage;
    outTex = textures_.Allocate(id_, std::move(obj), false, true);

    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = img;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = ToVkFormat(fmt);
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    VkResult vr = dp_.vkCreateImageView(vkDev_, &ivci, nullptr, &view);
    if (vr != VK_SUCCESS) return VkResultToRhi(vr, "vkCreateImageView(SwapChain)");

    auto vobj = std::make_unique<VkTextureViewObj>();
    vobj->view = view;
    vobj->texture = outTex;
    vobj->format = fmt;
    outView = textureViews_.Allocate(id_, std::move(vobj), false, true);
    return Result::Success();
}

void VulkanDevice::UnregisterSwapChainImage(Handle<Texture> tex, Handle<TextureView> view) {
    textureViews_.ForceReleaseHandle(view, id_, [&](VkTextureViewObj& v) {
        if (v.view) dp_.vkDestroyImageView(vkDev_, v.view, nullptr);
    });
    textures_.ForceReleaseHandle(tex, id_);
}

// ============================================================================
// Getters & Stats
// ============================================================================
Queue* VulkanDevice::GetQueue(QueueType qt) {
    return isShutdown_.load(std::memory_order_acquire) ? nullptr : FindQueueByType(qt);
}
CommandList* VulkanDevice::GetCommandList(Handle<CommandList> h) {
    return isShutdown_.load(std::memory_order_acquire) ? nullptr : commandLists_.Get(h, id_);
}
BindlessHeap* VulkanDevice::GetBindlessHeap(Handle<BindlessHeap> h) {
    return isShutdown_.load(std::memory_order_acquire) ? nullptr : bindlessHeaps_.Get(h, id_);
}
TransientResourcePool* VulkanDevice::GetTransientPool(Handle<TransientResourcePool> h) {
    return isShutdown_.load(std::memory_order_acquire) ? nullptr : transientPools_.Get(h, id_);
}
RayTracingPipeline* VulkanDevice::GetRayTracingPipeline(Handle<RayTracingPipeline> h) {
    return isShutdown_.load(std::memory_order_acquire) ? nullptr : rtPipelines_.Get(h, id_);
}
ShaderBindingTable* VulkanDevice::GetShaderBindingTable(Handle<ShaderBindingTable> h) {
    return isShutdown_.load(std::memory_order_acquire) ? nullptr : sbts_.Get(h, id_);
}
AccelerationStructure* VulkanDevice::GetAccelerationStructure(Handle<AccelerationStructure> h) {
    return isShutdown_.load(std::memory_order_acquire) ? nullptr : accelStructs_.Get(h, id_);
}
SwapChain* VulkanDevice::GetSwapChain(Handle<SwapChain> h) {
    return isShutdown_.load(std::memory_order_acquire) ? nullptr : swapChains_.Get(h, id_);
}

StatsSnapshot VulkanDevice::GetStats() const {
    StatsSnapshot s{};
    if (isShutdown_.load(std::memory_order_acquire) || !statsEnabled_) return s;
    s.enabled = true;
    s.memory.resourceBytes = statResourceBytes_.load(std::memory_order_relaxed);
    s.memory.stagingBytes = uploadManager_.GetPendingBytes();
    s.memory.pendingDeletes =
        buffers_.PendingDeleteCount() + bufferViews_.PendingDeleteCount() +
        textures_.PendingDeleteCount() + textureViews_.PendingDeleteCount() +
        samplers_.PendingDeleteCount() + shaders_.PendingDeleteCount() +
        bindingLayouts_.PendingDeleteCount() + pipelineLayouts_.PendingDeleteCount() +
        pipelines_.PendingDeleteCount() + bindingSets_.PendingDeleteCount() +
        queryPools_.PendingDeleteCount() + commandLists_.PendingDeleteCount() +
        swapChains_.PendingDeleteCount() + bindlessHeaps_.PendingDeleteCount() +
        transientPools_.PendingDeleteCount() + accelStructs_.PendingDeleteCount() +
        rtPipelines_.PendingDeleteCount() + sbts_.PendingDeleteCount();
    s.pipelines.cacheHits = statCacheHits_.load(std::memory_order_relaxed);
    s.pipelines.compiles = statCompiles_.load(std::memory_order_relaxed);
    s.pipelines.asyncCompiles = statAsyncCompiles_.load(std::memory_order_relaxed);
    s.pipelines.failedCompiles = statFailedCompiles_.load(std::memory_order_relaxed);
    s.pipelines.livePipelines = statLivePipelines_.load(std::memory_order_relaxed);
    s.frame.barriers = statBarriers_.load(std::memory_order_relaxed);
    s.frame.drawCalls = statDrawCalls_.load(std::memory_order_relaxed);
    s.frame.dispatchCalls = statDispatchCalls_.load(std::memory_order_relaxed);
    return s;
}

void VulkanDevice::ResetStats() {
    statCacheHits_.store(0, std::memory_order_relaxed);
    statCompiles_.store(0, std::memory_order_relaxed);
    statAsyncCompiles_.store(0, std::memory_order_relaxed);
    statFailedCompiles_.store(0, std::memory_order_relaxed);
    statBarriers_.store(0, std::memory_order_relaxed);
    statDrawCalls_.store(0, std::memory_order_relaxed);
    statDispatchCalls_.store(0, std::memory_order_relaxed);
}

// ============================================================================
// Destroy / CollectGarbage / WaitIdle / Shutdown
// ============================================================================
void VulkanDevice::DestroyBufferNative(VkBufferObj& b) {
    if (b.mapped && b.memory) {
        dp_.vkUnmapMemory(vkDev_, b.memory);
        b.mapped = false;
    }
    if (b.buffer) dp_.vkDestroyBuffer(vkDev_, b.buffer, nullptr);
    if (b.ownsMemory && b.memory) dp_.vkFreeMemory(vkDev_, b.memory, nullptr);
    b.buffer = VK_NULL_HANDLE;
    b.memory = VK_NULL_HANDLE;
}

void VulkanDevice::DestroyTextureNative(VkTextureObj& t) {
    if (t.ownsImage && t.image) dp_.vkDestroyImage(vkDev_, t.image, nullptr);
    if (t.ownsMemory && t.memory) dp_.vkFreeMemory(vkDev_, t.memory, nullptr);
    t.image = VK_NULL_HANDLE;
    t.memory = VK_NULL_HANDLE;
}

Result VulkanDevice::Destroy(Handle<Buffer> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return buffers_.MarkPendingDelete(h, id_, wms, n);
}
Result VulkanDevice::Destroy(Handle<BufferView> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return bufferViews_.MarkPendingDelete(h, id_, wms, n);
}
Result VulkanDevice::Destroy(Handle<Texture> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return textures_.MarkPendingDelete(h, id_, wms, n);
}
Result VulkanDevice::Destroy(Handle<TextureView> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return textureViews_.MarkPendingDelete(h, id_, wms, n);
}
Result VulkanDevice::Destroy(Handle<Sampler> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return samplers_.MarkPendingDelete(h, id_, wms, n, false, [](VkSamplerObj& s) {
        if (s.immutableLayoutRefs.load(std::memory_order_acquire) > 0) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Sampler still referenced as immutableSampler in BindingLayout");
        }
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<Shader> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return shaders_.MarkPendingDelete(h, id_, wms, n, false, [](VkShaderObj& s) {
        if (s.pipelineRefs.load(std::memory_order_acquire) > 0) {
            return Result::Failure(ErrorCode::ValidationFailed, "Shader still referenced by Pipeline");
        }
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<PipelineLayout> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return pipelineLayouts_.MarkPendingDelete(h, id_, wms, n, false, [&](VkPipelineLayoutObj& pl) {
        if (pl.pipelineRefs.load(std::memory_order_acquire) > 0) {
            return Result::Failure(ErrorCode::ValidationFailed, "PipelineLayout still referenced");
        }
        for (auto bl : pl.bindingLayouts) {
            if (auto* b = bindingLayouts_.Get(bl, id_)) b->refCount.fetch_sub(1);
        }
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<BindingLayout> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return bindingLayouts_.MarkPendingDelete(h, id_, wms, n, false, [&](VkBindingLayoutObj& bl) {
        if (bl.refCount.load(std::memory_order_acquire) > 0) {
            return Result::Failure(ErrorCode::ValidationFailed, "BindingLayout still referenced");
        }
        for (auto sh : bl.immutableSamplerHandles) {
            if (auto* s = samplers_.Get(sh, id_)) {
                s->immutableLayoutRefs.fetch_sub(1, std::memory_order_acq_rel);
            }
        }
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<Pipeline> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return pipelines_.MarkPendingDelete(h, id_, wms, n, false, [&](VkPipelineObj& p) {
        ReleasePipelineEntryRefs(p);
        if (statsEnabled_) statLivePipelines_.fetch_sub(1, std::memory_order_relaxed);
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<BindingSet> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return bindingSets_.MarkPendingDelete(h, id_, wms, n, false, [&](VkBindingSetObj& bs) {
        if (auto* bl = bindingLayouts_.Get(bs.layout, id_)) bl->refCount.fetch_sub(1);
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<QueryPool> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return queryPools_.MarkPendingDelete(h, id_, wms, n);
}
Result VulkanDevice::Destroy(Handle<CommandList> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return commandLists_.MarkPendingDelete(h, id_, wms, n);
}
Result VulkanDevice::Destroy(Handle<SwapChain> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return swapChains_.MarkPendingDelete(h, id_, wms, n);
}
Result VulkanDevice::Destroy(Handle<BindlessHeap> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return bindlessHeaps_.MarkPendingDelete(h, id_, wms, n);
}
Result VulkanDevice::Destroy(Handle<TransientResourcePool> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return transientPools_.MarkPendingDelete(h, id_, wms, n, false, [&](VulkanTransientPool& p) {
        p.ForceFinalizeOnDestroy();
        hasActiveTransientPool_.store(false, std::memory_order_release);
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<AccelerationStructure> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return accelStructs_.MarkPendingDelete(h, id_, wms, n, false, [&](VkAccelerationStructureObj& as) {
        ReleaseInternalDeviceBuffer(as.backingBuffer);
        as.backingBuffer = {};
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<RayTracingPipeline> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return rtPipelines_.MarkPendingDelete(h, id_, wms, n, false, [&](VkRayTracingPipelineObj& rt) {
        if (rt.sbtRefs.load(std::memory_order_acquire) > 0) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "RayTracingPipeline still referenced by live ShaderBindingTable");
        }
        if (auto* pl = pipelineLayouts_.Get(rt.layout, id_)) {
            pl->pipelineRefs.fetch_sub(1, std::memory_order_acq_rel);
        }
        for (auto sh : rt.shaders) {
            if (auto* s = shaders_.Get(sh, id_)) {
                s->pipelineRefs.fetch_sub(1, std::memory_order_acq_rel);
            }
        }
        return Result::Success();
    });
}
Result VulkanDevice::Destroy(Handle<ShaderBindingTable> h) {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkQueueWatermark wms[kMaxQueues];
    uint32_t n = CaptureQueueWatermarks(wms);
    return sbts_.MarkPendingDelete(h, id_, wms, n, false, [&](VkShaderBindingTableObj& sbt) {
        if (auto* rt = rtPipelines_.Get(sbt.pipeline, id_)) {
            rt->sbtRefs.fetch_sub(1, std::memory_order_acq_rel);
        }
        ReleaseInternalDeviceBuffer(sbt.internalBuffer);
        sbt.internalBuffer = {};
        sbt.mappedBase = nullptr;
        return Result::Success();
    });
}

void VulkanDevice::CollectGarbage() {
    if (isShutdown_.load(std::memory_order_acquire)) return;
    bindlessHeaps_.ForEachAlive([](uint32_t, Handle<BindlessHeap>, VulkanBindlessHeap& heap) {
        heap.ReclaimPending();
    });
    sbts_.CollectGarbage([&](VkShaderBindingTableObj& sbt) { DestroyShaderBindingTableNative(sbt); });
    rtPipelines_.CollectGarbage(
        [&](VkRayTracingPipelineObj& rt) { DestroyRayTracingPipelineNative(rt); });
    accelStructs_.CollectGarbage(
        [&](VkAccelerationStructureObj& as) { DestroyAccelerationStructureNative(as); });
    bindlessHeaps_.CollectGarbage([](VulkanBindlessHeap& bh) { bh.DestroyNative(); });
    bufferViews_.CollectGarbage([&](VkBufferViewObj& v) {
        if (v.view) dp_.vkDestroyBufferView(vkDev_, v.view, nullptr);
    });
    textureViews_.CollectGarbage([&](VkTextureViewObj& v) {
        if (v.view) dp_.vkDestroyImageView(vkDev_, v.view, nullptr);
    });
    buffers_.CollectGarbage([&](VkBufferObj& b) { DestroyBufferNative(b); });
    textures_.CollectGarbage([&](VkTextureObj& t) { DestroyTextureNative(t); });
    samplers_.CollectGarbage([&](VkSamplerObj& s) {
        if (s.sampler) dp_.vkDestroySampler(vkDev_, s.sampler, nullptr);
    });
    bindingSets_.CollectGarbage([&](VkBindingSetObj& bs) { bs.poolChunk.reset(); });
    pipelines_.CollectGarbage([](VkPipelineObj&) {});
    pipelineLayouts_.CollectGarbage([&](VkPipelineLayoutObj& pl) {
        if (pl.layout) dp_.vkDestroyPipelineLayout(vkDev_, pl.layout, nullptr);
    });
    bindingLayouts_.CollectGarbage([&](VkBindingLayoutObj& bl) {
        if (bl.layout) dp_.vkDestroyDescriptorSetLayout(vkDev_, bl.layout, nullptr);
    });
    shaders_.CollectGarbage([&](VkShaderObj& s) {
        if (s.module) dp_.vkDestroyShaderModule(vkDev_, s.module, nullptr);
    });
    queryPools_.CollectGarbage([&](VkQueryPoolObj& qp) {
        if (qp.pool) dp_.vkDestroyQueryPool(vkDev_, qp.pool, nullptr);
    });
    commandLists_.CollectGarbage([](VulkanCommandList&) {});
    swapChains_.CollectGarbage([](SwapChain&) {});
    transientPools_.CollectGarbage([](VulkanTransientPool&) {});
}

Result VulkanDevice::WaitIdle() {
    if (isShutdown_.load(std::memory_order_acquire)) return Result::Failure(ErrorCode::InvalidState);
    VkResult vr = dp_.vkDeviceWaitIdle(vkDev_);
    CollectGarbage();
    return VkResultToRhi(vr, "vkDeviceWaitIdle");
}

Result VulkanDevice::Shutdown() {
    bool expected = false;
    if (!isShutdown_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return Result::Success();
    }

    // 先等待在飞异步管线后台任务安全退出
    std::vector<std::shared_ptr<VkPipelineCacheEntry>> liveCacheEntries;
    {
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        for (auto& [k, e] : pipelineCache_) {
            if (e) {
                e->cancelled.store(true, std::memory_order_release);
                liveCacheEntries.push_back(e);
            }
        }
    }
    for (auto& e : liveCacheEntries) {
        if (e->asyncFuture.valid()) {
            e->asyncFuture.wait();
        }
    }
    liveCacheEntries.clear();

    if (vkDev_) (void)dp_.vkDeviceWaitIdle(vkDev_);

    uploadManager_.DestroyPendingStaging();
    sbts_.ClearAll([&](VkShaderBindingTableObj& sbt) { DestroyShaderBindingTableNative(sbt); });
    rtPipelines_.ClearAll([&](VkRayTracingPipelineObj& rt) { DestroyRayTracingPipelineNative(rt); });
    accelStructs_.ClearAll(
        [&](VkAccelerationStructureObj& as) { DestroyAccelerationStructureNative(as); });
    bindlessHeaps_.ClearAll([](VulkanBindlessHeap& bh) { bh.DestroyNative(); });
    swapChains_.ClearAll([](SwapChain&) {});
    transientPools_.ClearAll([](VulkanTransientPool&) {});
    commandLists_.ClearAll([](VulkanCommandList&) {});
    queryPools_.ClearAll([&](VkQueryPoolObj& qp) {
        if (qp.pool) dp_.vkDestroyQueryPool(vkDev_, qp.pool, nullptr);
    });
    bindingSets_.ClearAll([&](VkBindingSetObj& bs) { bs.poolChunk.reset(); });
    {
        std::lock_guard<std::mutex> lock(descPoolMutex_);
        activeDescPool_.reset();
    }
    pipelines_.ClearAll([&](VkPipelineObj& p) { ReleasePipelineEntryRefs(p); });
    {
        std::lock_guard<std::mutex> lock(pipelineCacheMutex_);
        for (auto& [k, e] : pipelineCache_) {
            if (e && e->pipeline) {
                dp_.vkDestroyPipeline(vkDev_, e->pipeline, nullptr);
                e->pipeline = VK_NULL_HANDLE;
            }
        }
        pipelineCache_.clear();
    }
    pipelineLayouts_.ClearAll([&](VkPipelineLayoutObj& pl) {
        if (pl.layout) dp_.vkDestroyPipelineLayout(vkDev_, pl.layout, nullptr);
    });
    bindingLayouts_.ClearAll([&](VkBindingLayoutObj& bl) {
        if (bl.layout) dp_.vkDestroyDescriptorSetLayout(vkDev_, bl.layout, nullptr);
    });
    shaders_.ClearAll([&](VkShaderObj& s) {
        if (s.module) dp_.vkDestroyShaderModule(vkDev_, s.module, nullptr);
    });
    samplers_.ClearAll([&](VkSamplerObj& s) {
        if (s.sampler) dp_.vkDestroySampler(vkDev_, s.sampler, nullptr);
    });
    bufferViews_.ClearAll([&](VkBufferViewObj& v) {
        if (v.view) dp_.vkDestroyBufferView(vkDev_, v.view, nullptr);
    });
    textureViews_.ClearAll([&](VkTextureViewObj& v) {
        if (v.view) dp_.vkDestroyImageView(vkDev_, v.view, nullptr);
    });
    buffers_.ClearAll([&](VkBufferObj& b) { DestroyBufferNative(b); });
    textures_.ClearAll([&](VkTextureObj& t) { DestroyTextureNative(t); });

    if (vkPipelineCache_) {
        dp_.vkDestroyPipelineCache(vkDev_, vkPipelineCache_, nullptr);
        vkPipelineCache_ = VK_NULL_HANDLE;
    }
    queues_.clear();
    if (vkDev_) {
        dp_.vkDestroyDevice(vkDev_, nullptr);
        vkDev_ = VK_NULL_HANDLE;
    }
    if (debugMessenger_ && instance_ && ip_.vkDestroyDebugUtilsMessengerEXT) {
        ip_.vkDestroyDebugUtilsMessengerEXT(instance_, debugMessenger_, nullptr);
        debugMessenger_ = VK_NULL_HANDLE;
    }
    if (instance_) {
        ip_.vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
    return Result::Success();
}

NativeHandle VulkanDevice::GetNativeHandle(NativeTypeTag tag) {
    NativeHandle nh{tag, nullptr};
    switch (tag) {
        case NativeTypeTag::VulkanInstance: nh.handle = instance_; break;
        case NativeTypeTag::VulkanPhysicalDevice: nh.handle = physDev_; break;
        case NativeTypeTag::VulkanDevice: nh.handle = vkDev_; break;
        case NativeTypeTag::VulkanQueue:
            if (auto* q = FindQueueByType(QueueType::Graphics)) nh.handle = q->GetVkQueue();
            break;
        default: break;
    }
    return nh;
}

Result VulkanDevice::QueryExtension(const char* name, uint32_t /*version*/, void** out) {
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!name || !out) return Result::Failure(ErrorCode::InvalidArgument);
    *out = nullptr;
    return Result::Failure(ErrorCode::Unsupported, "Requested Vulkan extension not exposed");
}

Result VulkanDevice::WrapNativeTexture(const NativeTextureImportDesc& desc, Handle<Texture>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!desc.native.handle || desc.native.type != NativeTypeTag::VulkanImage) {
        return Result::Failure(ErrorCode::InvalidArgument, "WrapNativeTexture requires VulkanImage");
    }
    auto obj = std::make_unique<VkTextureObj>();
    obj->image = reinterpret_cast<VkImage>(desc.native.handle);
    obj->ownsImage = desc.transferOwnership;
    obj->ownsMemory = false;
    obj->info.format = desc.format;
    obj->info.type = desc.type;
    obj->info.extent = desc.extent;
    obj->info.mipLevels = desc.mipLevels;
    obj->info.arrayLayers = desc.arrayLayers;
    obj->info.sampleCount = desc.sampleCount;
    obj->info.usage = desc.usage;
    obj->sharing = desc.sharing;
    out = textures_.Allocate(id_, std::move(obj));
    return Result::Success();
}

}  // namespace rhi::vulkan_backend
