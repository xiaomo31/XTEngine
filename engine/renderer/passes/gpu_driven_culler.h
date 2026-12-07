#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "engine/rhi/core/rhi.h"

namespace renderer::gpu_driven {

struct alignas(16) DrawIndexedIndirectCmd {
    uint32_t indexCount = 0;
    uint32_t instanceCount = 0;
    uint32_t firstIndex = 0;
    int32_t vertexOffset = 0;
    uint32_t firstInstance = 0;
};
static_assert(sizeof(DrawIndexedIndirectCmd) == 32,
              "DrawIndexedIndirectCmd is 16-byte aligned (32 bytes stride)");

struct alignas(16) GpuInstanceInput {
    float centerAndRadius[4] = {0.0f, 0.0f, 0.0f, 1.0f};  // xyz = 球心, w = 半径
    float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};            // rgba 实例颜色
    uint32_t indexCount = 0;
    uint32_t firstIndex = 0;
    int32_t vertexOffset = 0;
    uint32_t firstInstance = 0;
};
static_assert(sizeof(GpuInstanceInput) == 48, "GpuInstanceInput must match std430 layout");

struct alignas(16) FrustumPlanes {
    // 6 个平面 (nx, ny, nz, d)，满足 dot(n, center) + d >= -radius 视为视锥内可见
    float planes[6][4] = {
        {1.0f, 0.0f, 0.0f, 1.0f},   {-1.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 1.0f, 0.0f, 1.0f},   {0.0f, -1.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f, 1.0f},   {0.0f, 0.0f, -1.0f, 1.0f},
    };
    uint32_t instanceCount = 0;
    uint32_t pad[3] = {0, 0, 0};
};
static_assert(sizeof(FrustumPlanes) == 112, "FrustumPlanes must match std140 layout");

struct GpuCullDispatchDesc {
    rhi::Handle<rhi::Buffer> instanceDataBuffer;    // ReadOnly Storage
    rhi::Handle<rhi::Buffer> drawArgsOutputBuffer;  // Storage | Indirect (接收 Compute 剔除结果)
    rhi::Handle<rhi::Buffer> drawCountBuffer;       // Storage | Indirect (可选可见计数缓冲)
    uint32_t maxDrawCount = 0;
    bool useMultiDrawIndirectCount = false;
};

struct alignas(16) GpuCullStats {
    uint32_t visibleInstances = 0;
    uint32_t frustumCulled = 0;
    uint32_t hizCulled = 0;
    uint32_t visibleMeshlets = 0;
    uint32_t lod0Count = 0;
    uint32_t lod1Count = 0;
    uint32_t lod2Count = 0;
    uint32_t pad0 = 0;
};
static_assert(sizeof(GpuCullStats) == 32, "GpuCullStats must match 32-byte std430 layout");

struct alignas(16) HiZCullUniformBlock {
    float planes[6][4] = {};
    float viewProj[16] = {};
    float prevViewProj[16] = {};
    float cameraPosAndNear[4] = {0.0f, 0.0f, 0.0f, 0.1f};
    float hizParams[4] = {1.0f, 1.0f, 1.0f, 0.0f};  // [w, h, mipCount, enabled]
    uint32_t countsAndFlags[4] = {0u, 0u, 0u, 0u};  // [instanceCount, phase, compact, twoPhase]
    uint32_t lodRanges[3][4] = {};                  // [lod]: [indexCount, firstIndex, vertexOffset, pad]
    float lodParams[4] = {0.085f, 0.032f, 1.0f, 0.0f};  // [lod0Thresh, lod1Thresh, lodBias, lodEnabled]
};
static_assert(sizeof(HiZCullUniformBlock) == 336, "HiZCullUniformBlock must match std140 layout");

struct GpuHiZCullPassDesc {
    rhi::Handle<rhi::Buffer> cullUboBuffer;         // Upload/Uniform buffer holding HiZCullUniformBlock
    rhi::Handle<rhi::Buffer> instanceDataBuffer;    // ReadOnly Storage
    rhi::Handle<rhi::Buffer> drawArgsOutputBuffer;  // Storage | Indirect
    rhi::Handle<rhi::Buffer> drawCountBuffer;       // Storage | Indirect | CopyDst
    rhi::Handle<rhi::Buffer> occludedListBuffer;    // Storage | CopyDst ([0]=count, [1..]=indices)
    rhi::Handle<rhi::Buffer> statsBuffer;           // Storage | CopyDst | CopySrc (GpuCullStats)
    rhi::Handle<rhi::TextureView> hizTextureView;   // SampledTexture (prevHiZ or currHiZ or 1x1 fallback)
    rhi::Handle<rhi::Sampler> hizClampSampler;      // Nearest ClampToEdge sampler
    uint32_t dispatchItemCount = 0;
    bool clearDrawCount = true;
    bool clearOccludedCount = false;
    bool clearStats = false;
};

class IndirectDrawDispatcher {
public:
    IndirectDrawDispatcher() = default;
    ~IndirectDrawDispatcher();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device, rhi::Format colorTargetFormat,
                                         bool forceCpuFallback = false);

    void Shutdown();

    bool IsGpuDrivenActive() const noexcept { return gpuDrivenActive_; }
    bool IsMultiDrawIndirectCountActive() const noexcept {
        return gpuDrivenActive_ && multiDrawIndirectCountActive_;
    }

    static bool TestSphereFrustumCpu(const GpuInstanceInput& inst,
                                     const FrustumPlanes& frustum) noexcept;

    // 录制 Compute 视锥剔除通道；若处于手动屏障模式可将 emitExplicitBarrier 设为 true 插入 StorageWrite -> IndirectArgument
    [[nodiscard]] rhi::Result RecordCullPass(rhi::CommandList& cmd,
                                             const GpuCullDispatchDesc& desc,
                                             const FrustumPlanes& frustum,
                                             bool emitExplicitBarrier = false);

    // 方向二：录制两阶段 Frustum + Hi-Z 遮挡剔除与紧凑 DrawIndexedIndirectCount 输出通道
    [[nodiscard]] rhi::Result RecordHiZCullPass(rhi::CommandList& cmd,
                                                rhi::DescriptorCache& descriptorCache,
                                                const GpuHiZCullPassDesc& desc) const;

    // 在 RenderPass 内录制批次绘制：GPU-Driven 模式下单次 DrawIndexedIndirect / DrawIndexedIndirectCount；回退模式下 CPU 视锥剔除逐可见实例 DrawIndexed
    [[nodiscard]] rhi::Result RecordDrawBatch(
        rhi::CommandList& cmd, rhi::Handle<rhi::Buffer> vertexBuffer,
        rhi::Handle<rhi::Buffer> indexBuffer, const GpuCullDispatchDesc& desc,
        std::span<const GpuInstanceInput> cpuInstancesForFallback,
        const FrustumPlanes& frustum, uint32_t* outCpuVisibleCount = nullptr);

private:
    rhi::Device* device_ = nullptr;
    bool initialized_ = false;
    bool gpuDrivenActive_ = false;
    bool multiDrawIndirectCountActive_ = false;

    std::unique_ptr<rhi::DescriptorCache> descriptorCache_;

    rhi::Handle<rhi::Shader> instVs_{};
    rhi::Handle<rhi::Shader> instFs_{};
    rhi::Handle<rhi::BindingLayout> gfxBindingLayout_{};
    rhi::Handle<rhi::PipelineLayout> gfxPipelineLayout_{};
    rhi::Handle<rhi::Pipeline> gfxPipeline_{};

    rhi::Handle<rhi::Shader> cullCs_{};
    rhi::Handle<rhi::BindingLayout> cullBindingLayout_{};
    rhi::Handle<rhi::PipelineLayout> cullPipelineLayout_{};
    rhi::Handle<rhi::Pipeline> cullPipeline_{};
    rhi::Handle<rhi::Buffer> cullUniformBuffer_{};
    rhi::Handle<rhi::Buffer> internalCountBuffer_{};

    rhi::Handle<rhi::Shader> hizCullCs_{};
    rhi::Handle<rhi::BindingLayout> hizCullBL_{};
    rhi::Handle<rhi::PipelineLayout> hizCullPL_{};
    rhi::Handle<rhi::Pipeline> hizCullPipeline_{};
};

}  // namespace renderer::gpu_driven
