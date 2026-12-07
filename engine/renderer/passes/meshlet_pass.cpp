#include "engine/renderer/passes/meshlet_pass.h"

#include <array>
#include <span>
#include <vector>

#include "engine/renderer/assets/meshlet_builder.h"
#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

MeshletPass::~MeshletPass() { Shutdown(); }

rhi::Result MeshletPass::Initialize(
    rhi::Device& device, rhi::Format hdrFormat, rhi::Format depthFormat,
    rhi::Handle<rhi::BindingLayout> set0FrameBL,
    rhi::Handle<rhi::BindingLayout> set1ShadingBL,
    rhi::Handle<rhi::BindingLayout> set2BindlessBL,
    rhi::Handle<rhi::Shader> litFragmentShader, bool forceFallback,
    rhi::Format surfaceMrtFormat) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    if (forceFallback || !caps.meshShader || !caps.taskShader ||
        caps.maxMeshOutputVertices < assets::kMaxMeshletVertices ||
        caps.maxMeshOutputPrimitives < assets::kMaxMeshletTriangles ||
        caps.maxMeshWorkgroupSize[0] < assets::kMaxMeshletVertices) {
        meshletActive_ = false;
        indirectMeshActive_ = false;
        return rhi::Result::Success();
    }

    if (!set0FrameBL.IsValid() || !set1ShadingBL.IsValid() || !litFragmentShader.IsValid()) {
        return rhi::Result::Failure(
            rhi::ErrorCode::InvalidArgument,
            "MeshletPass requires valid set0/set1 BindingLayouts and litFragmentShader");
    }

    const auto lang = caps.shaderLanguage;
    rhi::Result r = device.CreateShader(
        {rhi::ShaderStage::Task, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kMeshletTaskSpv), "main",
         "MeshletCullTask"},
        taskShader_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    r = device.CreateShader(
        {rhi::ShaderStage::Mesh, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kMeshletDepthMeshSpv), "main",
         "MeshletDepthMS"},
        depthMeshShader_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    r = device.CreateShader(
        {rhi::ShaderStage::Mesh, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kMeshletLitMeshSpv), "main",
         "MeshletLitMS"},
        litMeshShader_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::Handle<rhi::BindingLayout>, 1> depthLayouts{set0FrameBL};
    r = device.CreatePipelineLayout({depthLayouts, 16, "MeshletDepthPL"}, depthPL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    usesBindlessSet2_ = set2BindlessBL.IsValid();
    std::vector<rhi::Handle<rhi::BindingLayout>> opaqueLayouts{set0FrameBL, set1ShadingBL};
    if (usesBindlessSet2_) {
        opaqueLayouts.push_back(set2BindlessBL);
    }
    r = device.CreatePipelineLayout({opaqueLayouts, 16, "MeshletOpaquePL"}, opaquePL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    // 1. DepthPrepass Task + Mesh PSO（无颜色附件，写出深度）
    rhi::PipelineDesc depthPso{};
    depthPso.type = rhi::PipelineType::Mesh;
    depthPso.taskShader = taskShader_;
    depthPso.meshShader = depthMeshShader_;
    depthPso.layout = depthPL_;
    depthPso.rasterizer.cullMode = rhi::CullMode::Back;
    depthPso.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
    depthPso.depthStencil.depthTest = true;
    depthPso.depthStencil.depthWrite = true;
    depthPso.depthStencil.depthCompare = rhi::CompareOp::Less;
    depthPso.depthFormat = depthFormat;
    depthPso.debugName = "MeshletDepthPrepassPSO";
    r = device.CreatePipeline(depthPso, depthPipeline_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    // 2. OpaqueScene Task + Mesh + PBR Fragment PSO（只读深度 LessEqual Early-Z，支持可选 Surface MRT）
    std::vector<rhi::Format> hdrFormats{hdrFormat};
    if (surfaceMrtFormat != rhi::Format::Undefined) {
        hdrFormats.push_back(surfaceMrtFormat);
    }
    rhi::PipelineDesc opaquePso{};
    opaquePso.type = rhi::PipelineType::Mesh;
    opaquePso.taskShader = taskShader_;
    opaquePso.meshShader = litMeshShader_;
    opaquePso.fragmentShader = litFragmentShader;
    opaquePso.layout = opaquePL_;
    opaquePso.rasterizer.cullMode = rhi::CullMode::Back;
    opaquePso.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
    opaquePso.depthStencil.depthTest = true;
    opaquePso.depthStencil.depthWrite = false;
    opaquePso.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
    opaquePso.renderTargetFormats = hdrFormats;
    opaquePso.depthFormat = depthFormat;
    opaquePso.debugName = "MeshletOpaquePbrPSO";
    r = device.CreatePipeline(opaquePso, opaquePipeline_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    // 3. Async Compute 粗粒度分片间接参数生成管线（可选，依赖 Caps.meshShaderIndirect）
    if (caps.meshShaderIndirect && caps.computeShader) {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kMeshletPrepareIndirectCompSpv),
             "main", "MeshletPrepareIndirectCS"},
            prepareCs_);
        if (r.ok()) {
            std::array<rhi::BindingLayoutItem, 3> prepItems{{
                {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
                {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute,
                 false, {}},
                {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            }};
            r = device.CreateBindingLayout({prepItems, "MeshletPrepareIndirectBL"}, prepareBL_);
        }
        if (r.ok()) {
            std::array<rhi::Handle<rhi::BindingLayout>, 1> prepLayouts{prepareBL_};
            r = device.CreatePipelineLayout({prepLayouts, 32, "MeshletPrepareIndirectPL"},
                                            preparePL_);
        }
        if (r.ok()) {
            rhi::PipelineDesc cpDesc{};
            cpDesc.type = rhi::PipelineType::Compute;
            cpDesc.computeShader = prepareCs_;
            cpDesc.layout = preparePL_;
            cpDesc.debugName = "MeshletPrepareIndirectPSO";
            r = device.CreatePipeline(cpDesc, preparePipeline_);
        }
        indirectMeshActive_ = r.ok() && preparePipeline_.IsValid();
    } else {
        indirectMeshActive_ = false;
    }

    meshletActive_ = true;
    return rhi::Result::Success();
}

void MeshletPass::Shutdown() {
    if (!device_) return;

    // 严格遵守 C-28 销毁顺序：先 PSO -> PipelineLayout -> BindingLayout -> Shader
    if (preparePipeline_.IsValid()) {
        (void)device_->Destroy(preparePipeline_);
        preparePipeline_ = {};
    }
    if (opaquePipeline_.IsValid()) {
        (void)device_->Destroy(opaquePipeline_);
        opaquePipeline_ = {};
    }
    if (depthPipeline_.IsValid()) {
        (void)device_->Destroy(depthPipeline_);
        depthPipeline_ = {};
    }
    if (preparePL_.IsValid()) {
        (void)device_->Destroy(preparePL_);
        preparePL_ = {};
    }
    if (opaquePL_.IsValid()) {
        (void)device_->Destroy(opaquePL_);
        opaquePL_ = {};
    }
    if (depthPL_.IsValid()) {
        (void)device_->Destroy(depthPL_);
        depthPL_ = {};
    }
    if (prepareBL_.IsValid()) {
        (void)device_->Destroy(prepareBL_);
        prepareBL_ = {};
    }
    if (prepareCs_.IsValid()) {
        (void)device_->Destroy(prepareCs_);
        prepareCs_ = {};
    }
    if (litMeshShader_.IsValid()) {
        (void)device_->Destroy(litMeshShader_);
        litMeshShader_ = {};
    }
    if (depthMeshShader_.IsValid()) {
        (void)device_->Destroy(depthMeshShader_);
        depthMeshShader_ = {};
    }
    if (taskShader_.IsValid()) {
        (void)device_->Destroy(taskShader_);
        taskShader_ = {};
    }

    meshletActive_ = false;
    indirectMeshActive_ = false;
    usesBindlessSet2_ = false;
    device_ = nullptr;
}

rhi::Result MeshletPass::RecordPrepareIndirectPass(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> frustumUbo, rhi::Handle<rhi::Buffer> instanceBuffer,
    rhi::Handle<rhi::Buffer> outDispatchArgsBuffer, uint32_t slice0Start, uint32_t slice0Count,
    uint32_t slice1Start, uint32_t slice1Count, uint32_t fullCount, uint32_t slice0Clusters,
    uint32_t slice1Clusters, uint32_t fullClusters) const {
    if (!meshletActive_ || !indirectMeshActive_) {
        return rhi::Result::Success();
    }
    if (!frustumUbo.IsValid() || !instanceBuffer.IsValid() || !outDispatchArgsBuffer.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "MeshletPass::RecordPrepareIndirectPass invalid buffer");
    }

    std::array<rhi::BindingItem, 3> items{};
    items[0].binding = 0;
    items[0].buffer = frustumUbo;
    items[1].binding = 1;
    items[1].buffer = instanceBuffer;
    items[2].binding = 2;
    items[2].buffer = outDispatchArgsBuffer;

    rhi::Handle<rhi::BindingSet> prepSet{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {prepareBL_, items, "MeshletPrepareIndirectSet"},
        {rhi::ShaderStageFlags::Compute, 0, true}, prepSet);
    if (!r.ok()) return r;

    const uint32_t pc[8] = {
        slice0Start,   slice0Count,    slice1Start,    slice1Count,
        fullCount,     slice0Clusters, slice1Clusters, fullClusters,
    };

    cmd.SetPipeline(preparePipeline_);
    cmd.SetBindingSet(0, prepSet);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch(1, 1, 1);
    return rhi::Result::Success();
}

void MeshletPass::RecordDepthSliceWithFlags(rhi::CommandList& cmd,
                                            rhi::Handle<rhi::BindingSet> set0,
                                            uint32_t firstCluster, uint32_t clusterCount,
                                            uint32_t cullFlags) const {
    if (!meshletActive_ || clusterCount == 0u) return;

    const uint32_t pc[4] = {firstCluster, clusterCount, cullFlags, 0u};
    const uint32_t groupsX = (clusterCount + kTaskGroupSize - 1u) / kTaskGroupSize;

    cmd.SetPipeline(depthPipeline_);
    cmd.SetBindingSet(0, set0);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.DispatchMesh(groupsX, 1u, 1u);
}

void MeshletPass::RecordDepthSlice(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                                   uint32_t firstCluster, uint32_t clusterCount,
                                   bool disableTaskFrustumCull, bool disableConeCull) const {
    const uint32_t flags = (disableTaskFrustumCull ? kFlagDisableFrustum : 0u) |
                           (disableConeCull ? kFlagDisableCone : 0u);
    RecordDepthSliceWithFlags(cmd, set0, firstCluster, clusterCount, flags);
}

void MeshletPass::RecordOpaqueSliceWithFlags(rhi::CommandList& cmd,
                                             rhi::Handle<rhi::BindingSet> set0,
                                             rhi::Handle<rhi::BindingSet> set1,
                                             rhi::Handle<rhi::BindlessHeap> bindlessHeap,
                                             uint32_t firstCluster, uint32_t clusterCount,
                                             uint32_t cullFlags,
                                             rhi::Handle<rhi::Buffer> indirectArgsBuffer,
                                             uint64_t indirectByteOffset) const {
    if (!meshletActive_ || clusterCount == 0u) return;

    const uint32_t pc[4] = {firstCluster, clusterCount, cullFlags, 0u};

    cmd.SetPipeline(opaquePipeline_);
    cmd.SetBindingSet(0, set0);
    cmd.SetBindingSet(1, set1);
    if (usesBindlessSet2_ && bindlessHeap.IsValid()) {
        cmd.SetBindlessHeap(2, 0, bindlessHeap);
    }
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));

    if (indirectMeshActive_ && indirectArgsBuffer.IsValid()) {
        cmd.DispatchMeshIndirect(indirectArgsBuffer, indirectByteOffset);
    } else {
        const uint32_t groupsX = (clusterCount + kTaskGroupSize - 1u) / kTaskGroupSize;
        cmd.DispatchMesh(groupsX, 1u, 1u);
    }
}

void MeshletPass::RecordOpaqueSlice(rhi::CommandList& cmd, rhi::Handle<rhi::BindingSet> set0,
                                    rhi::Handle<rhi::BindingSet> set1,
                                    rhi::Handle<rhi::BindlessHeap> bindlessHeap,
                                    uint32_t firstCluster, uint32_t clusterCount,
                                    rhi::Handle<rhi::Buffer> indirectArgsBuffer,
                                    uint64_t indirectByteOffset, bool disableConeCull) const {
    RecordOpaqueSliceWithFlags(cmd, set0, set1, bindlessHeap, firstCluster, clusterCount,
                               disableConeCull ? kFlagDisableCone : 0u, indirectArgsBuffer,
                               indirectByteOffset);
}

}  // namespace renderer::passes
