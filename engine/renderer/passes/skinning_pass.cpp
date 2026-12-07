#include "engine/renderer/passes/skinning_pass.h"

#include <array>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

SkinningPass::~SkinningPass() { Shutdown(); }

rhi::Result SkinningPass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    if (!caps.computeShader) {
        supported_ = false;
        return rhi::Result::Success();
    }

    rhi::Result r = device.CreateShader(
        {rhi::ShaderStage::Compute, caps.shaderLanguage,
         compiled_shaders::SpvBytes(compiled_shaders::kSkinningCompSpv), "main", "SkinningCS"},
        skinCs_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::BindingLayoutItem, 6> entries{{
        {0, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {4, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {5, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({entries, "SkinningBL"}, skinBL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::Handle<rhi::BindingLayout>, 1> sets{skinBL_};
    r = device.CreatePipelineLayout({sets, 16, "SkinningPL"}, skinPL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    rhi::PipelineDesc pd{};
    pd.type = rhi::PipelineType::Compute;
    pd.computeShader = skinCs_;
    pd.layout = skinPL_;
    pd.debugName = "SkinningPSO";
    r = device.CreatePipeline(pd, skinPipeline_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    supported_ = true;
    return rhi::Result::Success();
}

void SkinningPass::Shutdown() {
    if (!device_) return;
    auto destroyIf = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyIf(skinPipeline_);
    destroyIf(skinPL_);
    destroyIf(skinBL_);
    destroyIf(skinCs_);
    supported_ = false;
    device_ = nullptr;
}

rhi::Result SkinningPass::RecordSkinning(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> restVertexBuf, rhi::Handle<rhi::Buffer> skinInputBuf,
    rhi::Handle<rhi::Buffer> bonePaletteBuf, rhi::Handle<rhi::Buffer> normParamBuf,
    rhi::Handle<rhi::Buffer> outSceneVertexBuf, rhi::Handle<rhi::Buffer> outBlasPosBuf,
    uint32_t vertexCount, uint32_t boneCount, bool writeBlasPositions) const {
    if (!supported_ || !skinPipeline_.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState, "SkinningPass not initialized");
    }
    if (vertexCount == 0u) return rhi::Result::Success();

    const rhi::Handle<rhi::Buffer> blasTarget =
        (writeBlasPositions && outBlasPosBuf.IsValid()) ? outBlasPosBuf : outSceneVertexBuf;

    std::array<rhi::BindingItem, 6> items{};
    items[0].binding = 0;
    items[0].buffer = restVertexBuf;
    items[1].binding = 1;
    items[1].buffer = skinInputBuf;
    items[2].binding = 2;
    items[2].buffer = bonePaletteBuf;
    items[3].binding = 3;
    items[3].buffer = normParamBuf;
    items[4].binding = 4;
    items[4].buffer = outSceneVertexBuf;
    items[5].binding = 5;
    items[5].buffer = blasTarget;

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::StageSplitBindingHint hint{rhi::ShaderStageFlags::Compute, 0, false};
    rhi::Result r =
        descriptorCache.AcquireStageSplitSet({skinBL_, items, "SkinningBS"}, hint, bs);
    if (!r.ok()) return r;

    const uint32_t pc[4] = {vertexCount, boneCount, writeBlasPositions ? 1u : 0u, 0u};
    cmd.SetPipeline(skinPipeline_);
    cmd.SetBindingSet(0, bs);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((vertexCount + 63u) / 64u, 1u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
