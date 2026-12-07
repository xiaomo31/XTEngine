#pragma once

#include "engine/rhi/core/types.h"

namespace rhi {

// ============================================================================
// 4.1 Caps
// ============================================================================
struct Caps {
    uint32_t apiVersion = 0;
    const char* backendName = "";
    ShaderLanguage shaderLanguage = ShaderLanguage::Unknown;

    // 功能位（默认 false 表示未填充/不支持）
    bool computeShader = false;
    bool bindless = false;
    bool bindlessUpdateAfterBind = false;
    bool bindlessPartiallyBound = false;
    bool dynamicRendering = false;
    bool bufferDeviceAddress = false;
    bool rayTracing = false;
    bool rayTracingUpdate = false;
    bool rayTracingCompaction = false;
    bool rayTracingIndirect = false;
    bool rayQuery = false;
    bool meshShader = false;
    bool meshShaderIndirect = false;
    bool taskShader = false;
    bool timelineFence = false;
    bool indirectDraw = false;
    bool multiDrawIndirectCount = false;
    bool indirectDispatch = false;
    bool timestampQuery = false;
    bool occlusionQuery = false;
    bool pipelineStatisticsQuery = false;
    bool asyncPipelineCompile = false;
    bool pipelineCachePersistence = false;
    bool copyQueue = false;
    bool computeQueue = false;
    bool poolBindingSets = false;
    bool memoryAliasing = false;
    bool msaaResolve = false;
    bool depthResolve = false;
    bool timestampAtBlit = false;
    bool wireframe = false;
    bool pointFillMode = false;
    bool wideLines = false;
    bool vertexAttributeDivisor = false;
    bool depthClamp = false;
    bool customBorderColor = false;

    // 上限（0 = 不支持或未填充；kUnlimited = 无额外限制）
    uint32_t maxTexture2DDimension = 0;
    uint32_t maxTexture3DDimension = 0;
    uint32_t maxTextureArrayLayers = 0;
    uint32_t maxBufferSizeMB = 0;
    uint32_t maxStorageBufferRange = 0;
    uint32_t maxUniformBufferRange = 0;
    uint32_t maxFramebufferWidth = 0;
    uint32_t maxFramebufferHeight = 0;
    uint32_t maxVertexInputStride = 0;
    uint32_t maxBindingSets = 0;
    uint32_t maxBindingsPerSet = 0;
    uint32_t maxPushConstantSize = 0;
    uint32_t maxVertexBuffers = 0;
    uint32_t maxColorAttachments = 0;
    uint32_t supportedSampleCounts = 1;  // bit0=1x, bit1=2x, bit2=4x, bit3=8x
    uint32_t maxComputeWorkgroupSize[3] = {0, 0, 0};
    uint32_t maxFramesInFlight = 0;
    uint64_t timestampFrequencyHz = 0;
    uint32_t maxQueriesPerPool = 0;
    uint32_t maxBindlessDescriptors = 0;
    uint32_t maxBindlessSampledTextures = 0;
    uint32_t maxBindlessStorageTextures = 0;
    uint32_t maxBindlessSamplers = 0;
    uint32_t maxBindlessBuffers = 0;
    uint32_t maxSamplerAnisotropy = 1;
    uint32_t maxDrawIndirectCount = 1;
    uint32_t maxRayRecursionDepth = 0;
    uint32_t maxRayDispatchInvocations = kUnlimited;
    uint32_t maxRayPayloadSize = kUnlimited;
    uint32_t maxRayAttributeSize = kUnlimited;
    uint32_t maxSbtRecords = kUnlimited;
    uint32_t maxMeshOutputVertices = 0;
    uint32_t maxMeshOutputPrimitives = 0;
    uint32_t maxMeshWorkgroupSize[3] = {0, 0, 0};

    // 对齐（字节；0 表示后端未填充）
    uint32_t minUniformBufferOffsetAlignment = 0;
    uint32_t minStorageBufferOffsetAlignment = 0;
    uint32_t minBufferCopyOffsetAlignment = 0;
    uint32_t minBufferCopyRowPitchAlignment = 0;
    uint32_t optimalBufferCopyOffsetAlignment = 0;
    uint32_t optimalBufferCopyRowPitchAlignment = 0;
};

// ============================================================================
// 4.0 AdapterInfo 与 DeviceDesc
// ============================================================================
struct AdapterInfo {
    uint32_t adapterIndex = 0;
    BackendType backend = BackendType::Null;
    AdapterType type = AdapterType::Other;
    const char* name = "";
    uint64_t dedicatedMemoryBytes = 0;
    uint32_t apiVersion = 0;
    bool supportsPresent = false;
    Caps capsPreview;
};

struct DeviceDesc {
    BackendType backend = BackendType::Auto;
    uint32_t adapterIndex = 0;
    uint32_t framesInFlight = 2;
    bool enableAutomaticBarriersDefault = true;
    bool enableDebugLayer = false;
    bool enableStats = false;
    bool enablePresentation = false;
    std::span<const QueueType> requestedQueues;
    std::span<const char* const> requiredInstanceExtensions;  // 呈现场合由平台窗口宿主提供给后端
    const char* appName = "";
};

// 校验 Caps 完整性（4.0 & C-45）；不满足返回 ErrorCode::InvalidState
[[nodiscard]] Result ValidateCapsCompleteness(const Caps& caps);

}  // namespace rhi
