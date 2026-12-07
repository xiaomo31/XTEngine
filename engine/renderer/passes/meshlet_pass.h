#pragma once

#include <cstdint>

#include "engine/rhi/core/rhi.h"

namespace renderer::passes {

// R-03: 数据驱动两级 GPU-Driven Task + Mesh Shader 渲染通道抽象
// 支持任意三角网格切分出的 Meshlet 簇（64 顶点 / 64 图元上限）：
//   1. Async Compute 粗粒度分片视锥剔除 -> 产出 DispatchMeshIndirect 参数缓冲；
//   2. Task Shader 32 线程细粒度逐实例与逐 Meshlet 包围球视锥剔除 + 法线锥背面剔除 -> EmitMeshTasksEXT；
//   3. Mesh Shader 64 线程从 SSBO 读取真实 Meshlet 顶点与打包三角形索引 -> DepthPrepass / PBR 片元着色。
// 当 Caps.meshShader 或 Caps.taskShader 不支持时自动标记回退，由调用方无缝切换至传统顶点管线。
class MeshletPass {
public:
    static constexpr uint32_t kTaskGroupSize = 32;
    static constexpr uint64_t kIndirectArgsBufferBytes = 48;  // 3 * uvec4 (slice0, slice1, full)

    // 对应 engine/shaders/meshlet_cull.task push_constant.flags
    static constexpr uint32_t kFlagDisableFrustum = 1u << 0u;
    static constexpr uint32_t kFlagDisableCone = 1u << 1u;
    static constexpr uint32_t kFlagHiZPhase1 = 1u << 2u;
    static constexpr uint32_t kFlagHiZPhase2 = 1u << 3u;
    static constexpr uint32_t kFlagUsePrecomputedVis = 1u << 4u;
    static constexpr uint32_t kFlagRecordStats = 1u << 5u;
    static constexpr uint32_t kFlagSinglePhaseHiZ = 1u << 6u;

    MeshletPass() = default;
    ~MeshletPass();

    [[nodiscard]] rhi::Result Initialize(
        rhi::Device& device, rhi::Format hdrFormat, rhi::Format depthFormat,
        rhi::Handle<rhi::BindingLayout> set0FrameBL,
        rhi::Handle<rhi::BindingLayout> set1ShadingBL,
        rhi::Handle<rhi::BindingLayout> set2BindlessBL,
        rhi::Handle<rhi::Shader> litFragmentShader, bool forceFallback = false,
        rhi::Format surfaceMrtFormat = rhi::Format::Undefined);

    void Shutdown();

    bool IsMeshletActive() const noexcept { return meshletActive_; }
    bool IsIndirectMeshActive() const noexcept { return indirectMeshActive_; }

    // Async Compute 粗粒度分片视锥剔除：填充 3 组 16B 对齐的 DispatchMeshIndirect 参数槽位
    [[nodiscard]] rhi::Result RecordPrepareIndirectPass(
        rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
        rhi::Handle<rhi::Buffer> frustumUbo, rhi::Handle<rhi::Buffer> instanceBuffer,
        rhi::Handle<rhi::Buffer> outDispatchArgsBuffer, uint32_t slice0Start,
        uint32_t slice0Count, uint32_t slice1Start, uint32_t slice1Count, uint32_t fullCount,
        uint32_t slice0Clusters = 0, uint32_t slice1Clusters = 0,
        uint32_t fullClusters = 0) const;

    // 在 RenderPass 内录制 DepthPrepass Meshlet 批次（支持显式剔除标志位：Hi-Z Phase1/Phase2 与统计）
    void RecordDepthSliceWithFlags(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                                   uint32_t firstCluster, uint32_t clusterCount,
                                   uint32_t cullFlags) const;

    void RecordDepthSlice(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                          uint32_t firstCluster, uint32_t clusterCount,
                          bool disableTaskFrustumCull = false,
                          bool disableConeCull = false) const;

    // 在 RenderPass 内录制不透明着色 Meshlet 批次（支持 Primary/Secondary、DispatchMeshIndirect 与预计算可见性）
    void RecordOpaqueSliceWithFlags(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                                    rhi::Handle<rhi::BindingSet> set1,
                                    rhi::Handle<rhi::BindlessHeap> bindlessHeap,
                                    uint32_t firstCluster, uint32_t clusterCount,
                                    uint32_t cullFlags,
                                    rhi::Handle<rhi::Buffer> indirectArgsBuffer = {},
                                    uint64_t indirectByteOffset = 0) const;

    void RecordOpaqueSlice(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                           rhi::Handle<rhi::BindingSet> set1,
                           rhi::Handle<rhi::BindlessHeap> bindlessHeap,
                           uint32_t firstCluster, uint32_t clusterCount,
                           rhi::Handle<rhi::Buffer> indirectArgsBuffer = {},
                           uint64_t indirectByteOffset = 0,
                           bool disableConeCull = false) const;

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
