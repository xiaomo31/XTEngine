#include "engine/renderer/passes/hiz_pyramid_pass.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

HiZPyramidPass::~HiZPyramidPass() { Shutdown(); }

rhi::Result HiZPyramidPass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    const auto r32Sup = device.QueryFormatSupport(rhi::Format::R32Float);
    const bool r32Ok = rhi::Has(r32Sup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled);

    // 始终创建 1x1 恒定 1.0f 回退纹理与 Clamp Sampler，供 Task/Compute 无条件绑定
    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.debugName = "HiZClampNearestSampler";
    rhi::Result r = device.CreateSampler(sd, clampSampler_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    rhi::TextureDesc ftd{};
    ftd.type = rhi::TextureType::Texture2D;
    ftd.format = r32Ok ? rhi::Format::R32Float : rhi::Format::RGBA8Unorm;
    ftd.extent = {1, 1, 1};
    ftd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    ftd.debugName = "HiZFallbackOneTex";
    r = device.CreateTexture(ftd, fallbackTex_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    r = device.CreateTextureView(
        {fallbackTex_, rhi::TextureViewType::Texture2D, ftd.format}, fallbackView_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    if (r32Ok) {
        const float oneDepth = 1.0f;
        rhi::UploadTextureDesc utd{};
        utd.texture = fallbackTex_;
        utd.extent = {1, 1, 1};
        utd.data = &oneDepth;
        utd.dataSize = sizeof(oneDepth);
        r = device.GetUploadManager()->UploadTexture(utd);
    } else {
        const uint8_t oneRgba[4] = {255u, 255u, 255u, 255u};
        rhi::UploadTextureDesc utd{};
        utd.texture = fallbackTex_;
        utd.extent = {1, 1, 1};
        utd.data = oneRgba;
        utd.dataSize = sizeof(oneRgba);
        r = device.GetUploadManager()->UploadTexture(utd);
    }
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    if (!caps.computeShader || !r32Ok) {
        supported_ = false;
        return rhi::Result::Success();
    }

    r = device.CreateShader(
        {rhi::ShaderStage::Compute, caps.shaderLanguage,
         compiled_shaders::SpvBytes(compiled_shaders::kHiZDownsampleCompSpv), "main",
         "HiZDownsampleCS"},
        cs_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::BindingLayoutItem, 4> items{{
        {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({items, "HiZDownsampleBL"}, bl_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::Handle<rhi::BindingLayout>, 1> layouts{bl_};
    r = device.CreatePipelineLayout({layouts, 32, "HiZDownsamplePL"}, pl_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    rhi::PipelineDesc pd{};
    pd.type = rhi::PipelineType::Compute;
    pd.computeShader = cs_;
    pd.layout = pl_;
    pd.debugName = "HiZDownsamplePSO";
    r = device.CreatePipeline(pd, pipeline_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    supported_ = true;
    return rhi::Result::Success();
}

void HiZPyramidPass::DestroyPyramids() {
    if (!device_) return;
    for (auto& slot : pyramids_) {
        for (auto& mv : slot.mipViews) {
            if (mv.IsValid()) {
                (void)device_->Destroy(mv);
            }
        }
        slot.mipViews.clear();
        if (slot.fullSampledView.IsValid()) {
            (void)device_->Destroy(slot.fullSampledView);
            slot.fullSampledView = {};
        }
        if (slot.texture.IsValid()) {
            (void)device_->Destroy(slot.texture);
            slot.texture = {};
        }
        slot.initializedOnce = false;
    }
    width_ = 0;
    height_ = 0;
    mipCount_ = 1;
}

void HiZPyramidPass::Shutdown() {
    if (!device_) return;
    DestroyPyramids();

    auto destroyH = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(pipeline_);
    destroyH(pl_);
    destroyH(bl_);
    destroyH(cs_);
    destroyH(fallbackView_);
    destroyH(fallbackTex_);
    destroyH(clampSampler_);

    supported_ = false;
    device_ = nullptr;
}

rhi::Result HiZPyramidPass::EnsurePyramids(uint32_t width, uint32_t height, bool& outResized) {
    outResized = false;
    if (!supported_ || !device_) return rhi::Result::Success();
    width = std::max<uint32_t>(1u, width);
    height = std::max<uint32_t>(1u, height);

    if (width == width_ && height == height_ && pyramids_[0].texture.IsValid() &&
        pyramids_[1].texture.IsValid()) {
        return rhi::Result::Success();
    }

    DestroyPyramids();
    outResized = true;

    const uint32_t maxDim = std::max(width, height);
    uint32_t mips = 1u;
    uint32_t d = maxDim;
    while (d > 1u && mips < kMaxMipLevels) {
        d >>= 1u;
        ++mips;
    }
    width_ = width;
    height_ = height;
    mipCount_ = mips;

    for (uint32_t s = 0; s < 2u; ++s) {
        auto& slot = pyramids_[s];
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::R32Float;
        td.extent = {width_, height_, 1};
        td.mipLevels = mipCount_;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = (s == 0u) ? "HiZPyramidA" : "HiZPyramidB";
        rhi::Result r = device_->CreateTexture(td, slot.texture);
        if (!r.ok()) {
            DestroyPyramids();
            return r;
        }

        rhi::TextureViewDesc fullVd{};
        fullVd.texture = slot.texture;
        fullVd.viewType = rhi::TextureViewType::Texture2D;
        fullVd.format = rhi::Format::R32Float;
        fullVd.baseMip = 0;
        fullVd.mipCount = mipCount_;
        fullVd.debugName = (s == 0u) ? "HiZPyramidAFullView" : "HiZPyramidBFullView";
        r = device_->CreateTextureView(fullVd, slot.fullSampledView);
        if (!r.ok()) {
            DestroyPyramids();
            return r;
        }

        slot.mipViews.resize(mipCount_);
        for (uint32_t m = 0; m < mipCount_; ++m) {
            rhi::TextureViewDesc mvd{};
            mvd.texture = slot.texture;
            mvd.viewType = rhi::TextureViewType::Texture2D;
            mvd.format = rhi::Format::R32Float;
            mvd.baseMip = m;
            mvd.mipCount = 1;
            mvd.debugName = "HiZMipView";
            r = device_->CreateTextureView(mvd, slot.mipViews[m]);
            if (!r.ok()) {
                DestroyPyramids();
                return r;
            }
        }
        slot.initializedOnce = false;
    }
    return rhi::Result::Success();
}

rhi::Result HiZPyramidPass::RecordBuild(rhi::CommandList& cmd,
                                        rhi::DescriptorCache& descriptorCache,
                                        rhi::Handle<rhi::TextureView> depthView,
                                        uint32_t pyramidIndex) const {
    if (!supported_ || !depthView.IsValid()) return rhi::Result::Success();
    const auto& slot = pyramids_[pyramidIndex & 1u];
    if (!slot.texture.IsValid() || slot.mipViews.size() < mipCount_) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState, "Hi-Z pyramid not allocated");
    }

    cmd.SetPipeline(pipeline_);

    // Mip 0: copy Depth -> Hi-Z mip 0
    {
        std::array<rhi::BindingItem, 4> items{};
        items[0].binding = 0;
        items[0].textureView = depthView;
        items[1].binding = 1;
        items[1].sampler = clampSampler_;
        items[2].binding = 2;
        items[2].textureView = slot.mipViews[0];
        items[3].binding = 3;
        items[3].textureView = slot.mipViews[0];

        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {bl_, items, "HiZMip0Set"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
        if (!r.ok()) return r;

        const uint32_t pc[8] = {width_, height_, width_, height_, 0u, 0u, 0u, 0u};
        cmd.SetBindingSet(0, set);
        cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
        cmd.Dispatch((width_ + 7u) / 8u, (height_ + 7u) / 8u, 1u);
    }

    // Mip 1 .. mipCount-1: conservative max-depth reduction within GENERAL layout
    uint32_t srcW = width_;
    uint32_t srcH = height_;
    for (uint32_t m = 1u; m < mipCount_; ++m) {
        const uint32_t dstW = std::max<uint32_t>(1u, srcW >> 1u);
        const uint32_t dstH = std::max<uint32_t>(1u, srcH >> 1u);

        rhi::BarrierDesc b{};
        b.texture = slot.texture;
        b.range = {m - 1u, 1u, 0u, 1u};
        b.before = rhi::ResourceState::StorageWrite;
        b.after = rhi::ResourceState::StorageRead;
        cmd.ResourceBarrier(b);

        std::array<rhi::BindingItem, 4> items{};
        items[0].binding = 0;
        items[0].textureView = depthView;
        items[1].binding = 1;
        items[1].sampler = clampSampler_;
        items[2].binding = 2;
        items[2].textureView = slot.mipViews[m - 1u];
        items[3].binding = 3;
        items[3].textureView = slot.mipViews[m];

        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {bl_, items, "HiZMipDownsampleSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
        if (!r.ok()) return r;

        const uint32_t pc[8] = {srcW, srcH, dstW, dstH, 1u, 0u, 0u, 0u};
        cmd.SetBindingSet(0, set);
        cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
        cmd.Dispatch((dstW + 7u) / 8u, (dstH + 7u) / 8u, 1u);

        srcW = dstW;
        srcH = dstH;
    }

    return rhi::Result::Success();
}

}  // namespace renderer::passes
