#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "rhi/core/rhi.h"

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

class IndirectDrawDispatcher {
public:
    IndirectDrawDispatcher() = default;
    ~IndirectDrawDispatcher();

    [[nodiscard]] rhi::Result Initialize(rhi::Device& device, rhi::Format colorTargetFormat,
                                         bool forceCpuFallback = false);

    void Shutdown();

    bool IsGpuDrivenActive() const noexcept { return gpuDrivenActive_; }

    static bool TestSphereFrustumCpu(const GpuInstanceInput& inst,
                                     const FrustumPlanes& frustum) noexcept;

    // 录制 Compute 视锥剔除通道；若处于手动屏障模式可将 emitExplicitBarrier 设为 true 插入 StorageWrite -> IndirectArgument
    [[nodiscard]] rhi::Result RecordCullPass(rhi::CommandList& cmd,
                                             const GpuCullDispatchDesc& desc,
                                             const FrustumPlanes& frustum,
                                             bool emitExplicitBarrier = false);

    // 在 RenderPass 内录制批次绘制：GPU-Driven 模式下单次 DrawIndexedIndirect；回退模式下 CPU 视锥剔除逐可见实例 DrawIndexed
    [[nodiscard]] rhi::Result RecordDrawBatch(
        rhi::CommandList& cmd, rhi::Handle<rhi::Buffer> vertexBuffer,
        rhi::Handle<rhi::Buffer> indexBuffer, const GpuCullDispatchDesc& desc,
        std::span<const GpuInstanceInput> cpuInstancesForFallback,
        const FrustumPlanes& frustum, uint32_t* outCpuVisibleCount = nullptr);

private:
    rhi::Device* device_ = nullptr;
    bool initialized_ = false;
    bool gpuDrivenActive_ = false;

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
};

}  // namespace renderer::gpu_driven
