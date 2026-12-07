#include "engine/rhi/core/caps.h"

namespace rhi {

Result ValidateCapsCompleteness(const Caps& c) {
    if (c.shaderLanguage == ShaderLanguage::Unknown) {
        return Result::Failure(ErrorCode::InvalidState, "Caps.shaderLanguage must not be Unknown");
    }
    if (c.maxFramesInFlight < 1) {
        return Result::Failure(ErrorCode::InvalidState, "Caps.maxFramesInFlight must be >= 1");
    }

    // 六类对齐字段均须 >= 1
    if (c.minUniformBufferOffsetAlignment < 1 ||
        c.minStorageBufferOffsetAlignment < 1 ||
        c.minBufferCopyOffsetAlignment < 1 ||
        c.minBufferCopyRowPitchAlignment < 1 ||
        c.optimalBufferCopyOffsetAlignment < 1 ||
        c.optimalBufferCopyRowPitchAlignment < 1) {
        return Result::Failure(ErrorCode::InvalidState, "All Caps alignment fields must be >= 1");
    }

    // 必填上限字段 > 0
    if (c.maxTexture2DDimension == 0 ||
        c.maxTextureArrayLayers == 0 ||
        c.maxBufferSizeMB == 0 ||
        c.maxBindingSets == 0 ||
        c.maxBindingsPerSet == 0 ||
        c.maxPushConstantSize == 0 ||
        c.maxVertexBuffers == 0 ||
        c.maxVertexInputStride == 0 ||
        c.maxColorAttachments == 0 ||
        c.maxFramebufferWidth == 0 ||
        c.maxFramebufferHeight == 0 ||
        c.maxStorageBufferRange == 0 ||
        c.maxUniformBufferRange == 0) {
        return Result::Failure(ErrorCode::InvalidState, "Required Caps upper-bound fields must be > 0");
    }

    if ((c.supportedSampleCounts & 1u) == 0) {
        return Result::Failure(ErrorCode::InvalidState, "Caps.supportedSampleCounts must include 1x");
    }
    if (c.maxSamplerAnisotropy < 1 || c.maxDrawIndirectCount < 1) {
        return Result::Failure(ErrorCode::InvalidState,
                               "Caps.maxSamplerAnisotropy and maxDrawIndirectCount must be >= 1");
    }
    if (c.multiDrawIndirectCount && !c.indirectDraw) {
        return Result::Failure(ErrorCode::InvalidState,
                               "multiDrawIndirectCount=true requires indirectDraw=true");
    }

    // Compute 能力一致性
    if (c.computeShader) {
        if (c.maxComputeWorkgroupSize[0] == 0 ||
            c.maxComputeWorkgroupSize[1] == 0 ||
            c.maxComputeWorkgroupSize[2] == 0) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "computeShader=true requires maxComputeWorkgroupSize[0..2] > 0");
        }
    }

    // Bindless 能力一致性
    if ((c.bindlessUpdateAfterBind || c.bindlessPartiallyBound) && !c.bindless) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind/bindlessPartiallyBound require bindless=true");
    }
    if (c.bindless) {
        if (c.maxBindingsPerSet < 4) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "bindless=true requires maxBindingsPerSet >= 4");
        }
        if (c.maxBindlessDescriptors == 0) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "bindless=true requires maxBindlessDescriptors > 0");
        }
        if (c.maxBindlessSampledTextures == 0 &&
            c.maxBindlessStorageTextures == 0 &&
            c.maxBindlessSamplers == 0 &&
            c.maxBindlessBuffers == 0) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "bindless=true requires at least one maxBindless* > 0");
        }
    }

    // RayTracing / RayQuery 能力一致性（允许移动端 GPU 仅暴露 AS + RayQuery 而不支持 RayTracingPipeline）
    const bool hasAccelStruct = c.rayTracing || c.rayQuery;
    if ((c.rayTracingUpdate || c.rayTracingCompaction) && !hasAccelStruct) {
        return Result::Failure(ErrorCode::InvalidState,
                               "rayTracingUpdate/rayTracingCompaction require rayTracing=true or rayQuery=true");
    }
    if (c.rayTracingIndirect && !c.rayTracing) {
        return Result::Failure(ErrorCode::InvalidState,
                               "rayTracingIndirect requires rayTracing=true");
    }
    if (c.rayQuery && !c.bufferDeviceAddress) {
        return Result::Failure(ErrorCode::InvalidState,
                               "rayQuery=true requires bufferDeviceAddress=true");
    }
    if (c.rayTracing) {
        if (!c.bufferDeviceAddress || c.maxRayRecursionDepth < 1) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "rayTracing=true requires bufferDeviceAddress=true and maxRayRecursionDepth >= 1");
        }
    }

    // Mesh / Task 能力一致性
    if ((c.taskShader || c.meshShaderIndirect) && !c.meshShader) {
        return Result::Failure(ErrorCode::InvalidState,
                               "taskShader/meshShaderIndirect require meshShader=true");
    }
    if (c.meshShader) {
        if (c.maxMeshOutputVertices < 1 || c.maxMeshOutputPrimitives < 1 ||
            c.maxMeshWorkgroupSize[0] == 0 ||
            c.maxMeshWorkgroupSize[1] == 0 ||
            c.maxMeshWorkgroupSize[2] == 0) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "meshShader=true requires output and workgroup size caps > 0");
        }
    }

    // Query 能力一致性
    if (c.timestampQuery || c.occlusionQuery || c.pipelineStatisticsQuery) {
        if (c.maxQueriesPerPool == 0) {
            return Result::Failure(ErrorCode::InvalidState,
                                   "Query features require maxQueriesPerPool > 0");
        }
    }
    if (c.timestampQuery && c.timestampFrequencyHz == 0) {
        return Result::Failure(ErrorCode::InvalidState,
                               "timestampQuery=true requires timestampFrequencyHz > 0");
    }
    if (c.timestampAtBlit && (!c.timestampQuery || !c.copyQueue)) {
        return Result::Failure(ErrorCode::InvalidState,
                               "timestampAtBlit=true requires timestampQuery=true && copyQueue=true");
    }

    return Result::Success();
}

}  // namespace rhi
