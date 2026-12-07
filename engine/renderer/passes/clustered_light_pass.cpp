#include "engine/renderer/passes/clustered_light_pass.h"

#include <array>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

ClusteredLightPass::~ClusteredLightPass() { Shutdown(); }

rhi::Result ClusteredLightPass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    if (!device.GetCaps().computeShader) {
        supported_ = false;
        return rhi::Result::Success();
    }

    rhi::BufferDesc lbd{};
    lbd.size = static_cast<uint64_t>(kMaxLights) * sizeof(ClusterLightGpu);
    lbd.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst;
    lbd.memory = rhi::MemoryType::GpuOnly;
    lbd.debugName = "ClusteredLightTableBuf";
    rhi::Result r = device.CreateBuffer(lbd, lightBuffer_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    rhi::BufferDesc gbd{};
    gbd.size = static_cast<uint64_t>(kTotalClusters) * sizeof(uint32_t) * 2ull;
    gbd.usage = rhi::BufferUsage::Storage;
    gbd.memory = rhi::MemoryType::GpuOnly;
    gbd.debugName = "ClusteredLightGridBuf";
    r = device.CreateBuffer(gbd, clusterGridBuffer_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    rhi::BufferDesc ibd{};
    ibd.size = static_cast<uint64_t>(kTotalClusters) * kMaxLightsPerCluster * sizeof(uint32_t);
    ibd.usage = rhi::BufferUsage::Storage;
    ibd.memory = rhi::MemoryType::GpuOnly;
    ibd.debugName = "ClusteredLightIndexBuf";
    r = device.CreateBuffer(ibd, clusterIndexBuffer_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    const rhi::ShaderLanguage lang = device.GetCaps().shaderLanguage;
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kClusterLightCullCompSpv), "main",
         "ClusterLightCullCS"},
        cullCs_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::BindingLayoutItem, 4> entries{{
        {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({entries, "ClusterLightCullBL"}, cullBL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::Handle<rhi::BindingLayout>, 1> sets{cullBL_};
    r = device.CreatePipelineLayout({sets, 0, "ClusterLightCullPL"}, cullPL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    rhi::PipelineDesc pd{};
    pd.type = rhi::PipelineType::Compute;
    pd.computeShader = cullCs_;
    pd.layout = cullPL_;
    pd.debugName = "ClusterLightCullPSO";
    r = device.CreatePipeline(pd, cullPipeline_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    supported_ = true;
    return rhi::Result::Success();
}

void ClusteredLightPass::Shutdown() {
    if (!device_) return;
    auto destroyIf = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyIf(cullPipeline_);
    destroyIf(cullPL_);
    destroyIf(cullBL_);
    destroyIf(cullCs_);
    destroyIf(clusterIndexBuffer_);
    destroyIf(clusterGridBuffer_);
    destroyIf(lightBuffer_);
    supported_ = false;
    device_ = nullptr;
}

rhi::Result ClusteredLightPass::RecordCull(rhi::CommandList& cmd,
                                           rhi::DescriptorCache& descriptorCache,
                                           rhi::Handle<rhi::Buffer> cullUbo) const {
    if (!supported_ || !cullPipeline_.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState,
                                    "ClusteredLightPass not initialized");
    }

    std::array<rhi::BindingItem, 4> items{};
    items[0].binding = 0;
    items[0].buffer = cullUbo;
    items[1].binding = 1;
    items[1].buffer = lightBuffer_;
    items[2].binding = 2;
    items[2].buffer = clusterGridBuffer_;
    items[3].binding = 3;
    items[3].buffer = clusterIndexBuffer_;

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::StageSplitBindingHint hint{rhi::ShaderStageFlags::Compute, 0, false};
    rhi::Result r =
        descriptorCache.AcquireStageSplitSet({cullBL_, items, "ClusterLightCullBS"}, hint, bs);
    if (!r.ok()) return r;

    cmd.SetPipeline(cullPipeline_);
    cmd.SetBindingSet(0, bs);
    cmd.Dispatch((kTotalClusters + 63u) / 64u, 1u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
