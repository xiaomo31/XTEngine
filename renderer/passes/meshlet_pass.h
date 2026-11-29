#pragma once

#include <cstdint>

#include "rhi/core/rhi.h"

namespace renderer::passes {

// R-03: Task + Mesh Shader 与 GPU-Driven 视锥剔除一体化渲染通道抽象
// 支持两级层级剔除：
//   1. Async Compute 粗粒度分片视锥剔除 -> 产出 DispatchMeshIndirect 参数缓冲；
//   2. Task Shader 32 线程细粒度逐实例/Meshlet 包围球视锥剔除 -> EmitMeshTasksEXT；
//   3. Mesh Shader 程序化/簇化生成立方体 Meshlet 顶点与图元 -> DepthPrepass / PBR 片元着色。
// 当 Caps.meshShader 或 Caps.taskShader 不支持时自动标记回退，由调用方无缝切换至传统顶点管线。
class MeshletPass {
public:
    static constexpr uint32_t kTaskGroupSize = 32;
    static constexpr uint64_t kIndirectArgsBufferBytes = 48;  // 3 * uvec4 (slice0, slice1, full)

    MeshletPass() = default;
    ~MeshletPass();

    [[nodiscard]] rhi::Result Initialize(
        rhi::Device& device, rhi::Format hdrFormat, rhi::Format depthFormat,
        rhi::Handle<rhi::BindingLayout> set0FrameBL,
        rhi::Handle<rhi::BindingLayout> set1ShadingBL,
        rhi::Handle<rhi::BindingLayout> set2BindlessBL,
        rhi::Handle<rhi::Shader> litFragmentShader, bool forceFallback = false);

    void Shutdown();

    bool IsMeshletActive() const noexcept { return meshletActive_; }
    bool IsIndirectMeshActive() const noexcept { return indirectMeshActive_; }

    // Async Compute 粗粒度分片视锥剔除：填充 3 组 16B 对齐的 DispatchMeshIndirect 参数槽位
    [[nodiscard]] rhi::Result RecordPrepareIndirectPass(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> frustumUbo, rhi::Handle<rhi::Buffer> instanceBuffer,
        rhi::Handle<rhi::Buffer> outDispatchArgsBuffer, uint32_t slice0Start,
        uint32_t slice0Count, uint32_t slice1Start, uint32_t slice1Count,
        uint32_t fullCount) const;

    // 在 RenderPass 内录制 DepthPrepass Meshlet 批次（Task 视锥剔除 + Mesh 深度几何）
    void RecordDepthSlice(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                          uint32_t firstInstance, uint32_t instanceCount,
                          bool disableTaskFrustumCull = false) const;

    // 在 RenderPass 内录制不透明着色 Meshlet 批次（支持 Primary/Secondary 与 DispatchMeshIndirect）
    void RecordOpaqueSlice(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                           rhi::Handle<rhi::BindingSet> set1,
                           rhi::Handle<rhi::BindlessHeap> bindlessHeap,
                           uint32_t firstInstance, uint32_t instanceCount,
                           rhi::Handle<rhi::Buffer> indirectArgsBuffer = {},
                           uint64_t indirectByteOffset = 0) const;

private:
    rhi::Device* device_ = nullptr;
    bool meshletActive_ = false;
    bool indirectMeshActive_ = false;
    bool usesBindlessSet2_ = false;

    rhi::Handle<rhi::Shader> prepareCs_{};
    rhi::Handle<rhi::BindingLayout> prepareBL_{};
    rhi::Handle<rhi::PipelineLayout> preparePL_{};
    rhi::Handle<rhi::Pipeline> preparePipeline_{};

    rhi::Handle<rhi::Shader> taskShader_{};
    rhi::Handle<rhi::Shader> depthMeshShader_{};
    rhi::Handle<rhi::Shader> litMeshShader_{};
    rhi::Handle<rhi::PipelineLayout> depthPL_{};
    rhi::Handle<rhi::Pipeline> depthPipeline_{};
    rhi::Handle<rhi::PipelineLayout> opaquePL_{};
    rhi::Handle<rhi::Pipeline> opaquePipeline_{};
};

}  // namespace renderer::passes
