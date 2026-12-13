#include "engine/renderer/passes/post_process_pass.h"

#include <algorithm>
#include <array>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

PostProcessPass::~PostProcessPass() { Shutdown(); }

rhi::Result PostProcessPass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    const auto rgba8Sup = device.QueryFormatSupport(rhi::Format::RGBA8Unorm);
    const auto rgba16Sup = device.QueryFormatSupport(rhi::Format::RGBA16Float);
    const bool rgba8StorageOk =
        rhi::Has(rgba8Sup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled);
    const bool rgba16StorageOk =
        rhi::Has(rgba16Sup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled);

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Linear;
    sd.magFilter = rhi::Filter::Linear;
    sd.mipFilter = rhi::Filter::Linear;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.debugName = "PostClampLinearSampler";
    rhi::Result r = device.CreateSampler(sd, clampLinearSampler_);
    if (!r.ok()) { Shutdown(); return r; }

    // 1x1 纯黑回退纹理（Bloom 禁用时绑定至 PostProcessToneMap）
    rhi::TextureDesc ftd{};
    ftd.type = rhi::TextureType::Texture2D;
    ftd.format = rhi::Format::RGBA8Unorm;
    ftd.extent = {1, 1, 1};
    ftd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    ftd.debugName = "PostFallbackBlackTex";
    r = device.CreateTexture(ftd, fallbackBlackTex_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreateTextureView(
        {fallbackBlackTex_, rhi::TextureViewType::Texture2D, rhi::Format::RGBA8Unorm},
        fallbackBlackView_);
    if (!r.ok()) { Shutdown(); return r; }

    const uint8_t blackPx[4] = {0u, 0u, 0u, 255u};
    rhi::UploadTextureDesc utd{};
    utd.texture = fallbackBlackTex_;
    utd.extent = {1, 1, 1};
    utd.data = blackPx;
    utd.dataSize = sizeof(blackPx);
    r = device.GetUploadManager()->UploadTexture(utd);
    if (!r.ok()) { Shutdown(); return r; }

    // 恒定 1.0 曝光回退 SSBO（Auto-Exposure 禁用时绑定至 PostProcessToneMap Set 0 Binding 3）
    {
        const float initExp[4] = {1.0f, 0.18f, 1.0f, 0.0f};
        rhi::BufferDesc ebd{};
        ebd.size = sizeof(initExp);
        ebd.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst;
        ebd.memory = rhi::MemoryType::GpuOnly;
        ebd.debugName = "PostFallbackExposureBuf";
        r = device.CreateBuffer(ebd, fallbackExposureBuf_);
        if (!r.ok()) { Shutdown(); return r; }
        r = device.GetUploadManager()->UploadBuffer({fallbackExposureBuf_, 0, sizeof(initExp)},
                                                    std::as_bytes(std::span(initExp)));
        if (!r.ok()) { Shutdown(); return r; }
    }

    if (!caps.computeShader) {
        return rhi::Result::Success();
    }

    const rhi::ShaderLanguage lang = caps.shaderLanguage;

    // 1. Shadow Bilateral Denoise
    if (rgba8StorageOk) {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kShadowDenoiseCompSpv), "main",
             "ShadowDenoiseCS"},
            shadowDenoiseCs_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 4> items{{
            {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "ShadowDenoiseBL"}, shadowDenoiseBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{shadowDenoiseBL_};
        r = device.CreatePipelineLayout({ls, 0, "ShadowDenoisePL"}, shadowDenoisePL_);
        if (!r.ok()) { Shutdown(); return r; }
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Compute;
        pd.computeShader = shadowDenoiseCs_;
        pd.layout = shadowDenoisePL_;
        pd.debugName = "ShadowDenoisePSO";
        r = device.CreatePipeline(pd, shadowDenoisePipeline_);
        if (!r.ok()) { Shutdown(); return r; }
        shadowDenoiseSupported_ = true;
    }

    // 2. Mip-Chain Bloom & TAA Resolve (RGBA16Float storage+sampled)
    if (rgba16StorageOk) {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kBloomDownsampleCompSpv), "main",
             "BloomDownCS"},
            bloomDownCs_);
        if (!r.ok()) { Shutdown(); return r; }
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kBloomUpsampleCompSpv), "main",
             "BloomUpCS"},
            bloomUpCs_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 4> bdItems{{
            {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({bdItems, "BloomDownBL"}, bloomDownBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> bdLs{bloomDownBL_};
        r = device.CreatePipelineLayout({bdLs, 32, "BloomDownPL"}, bloomDownPL_);
        if (!r.ok()) { Shutdown(); return r; }
        rhi::PipelineDesc bdPso{};
        bdPso.type = rhi::PipelineType::Compute;
        bdPso.computeShader = bloomDownCs_;
        bdPso.layout = bloomDownPL_;
        bdPso.debugName = "BloomDownPSO";
        r = device.CreatePipeline(bdPso, bloomDownPipeline_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 2> buItems{{
            {0, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({buItems, "BloomUpBL"}, bloomUpBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> buLs{bloomUpBL_};
        r = device.CreatePipelineLayout({buLs, 32, "BloomUpPL"}, bloomUpPL_);
        if (!r.ok()) { Shutdown(); return r; }
        rhi::PipelineDesc buPso{};
        buPso.type = rhi::PipelineType::Compute;
        buPso.computeShader = bloomUpCs_;
        buPso.layout = bloomUpPL_;
        buPso.debugName = "BloomUpPSO";
        r = device.CreatePipeline(buPso, bloomUpPipeline_);
        if (!r.ok()) { Shutdown(); return r; }
        bloomSupported_ = true;

        // TAA Resolve
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kTaaResolveCompSpv), "main",
             "TaaResolveCS"},
            taaCs_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 7> taaItems{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({taaItems, "TaaResolveBL"}, taaBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> taaLs{taaBL_};
        r = device.CreatePipelineLayout({taaLs, 16, "TaaResolvePL"}, taaPL_);
        if (!r.ok()) { Shutdown(); return r; }
        rhi::PipelineDesc taaPso{};
        taaPso.type = rhi::PipelineType::Compute;
        taaPso.computeShader = taaCs_;
        taaPso.layout = taaPL_;
        taaPso.debugName = "TaaResolvePSO";
        r = device.CreatePipeline(taaPso, taaPipeline_);
        if (!r.ok()) { Shutdown(); return r; }
        taaSupported_ = true;
    }

    // 3. Compute Auto-Exposure (256-bin log2 luminance histogram + temporal eye adaptation)
    {
        const float initExp[4] = {1.0f, 0.18f, 1.0f, 0.0f};
        rhi::BufferDesc ebd{};
        ebd.size = sizeof(initExp);
        ebd.usage =
            rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst | rhi::BufferUsage::CopySrc;
        ebd.memory = rhi::MemoryType::GpuOnly;
        ebd.debugName = "AutoExposureStateBuf";
        r = device.CreateBuffer(ebd, exposureBuf_);
        if (!r.ok()) { Shutdown(); return r; }
        r = device.GetUploadManager()->UploadBuffer({exposureBuf_, 0, sizeof(initExp)},
                                                    std::as_bytes(std::span(initExp)));
        if (!r.ok()) { Shutdown(); return r; }

        std::array<uint32_t, 256> zeroHist{};
        rhi::BufferDesc hbd{};
        hbd.size = sizeof(zeroHist);
        hbd.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst;
        hbd.memory = rhi::MemoryType::GpuOnly;
        hbd.debugName = "AutoExposureHistogramBuf";
        r = device.CreateBuffer(hbd, histogramBuf_);
        if (!r.ok()) { Shutdown(); return r; }
        r = device.GetUploadManager()->UploadBuffer({histogramBuf_, 0, sizeof(zeroHist)},
                                                    std::as_bytes(std::span(zeroHist)));
        if (!r.ok()) { Shutdown(); return r; }

        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kAutoExposureHistogramCompSpv), "main",
             "AutoExpHistCS"},
            aeHistCs_);
        if (!r.ok()) { Shutdown(); return r; }
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kAutoExposureAdaptCompSpv), "main",
             "AutoExpAdaptCS"},
            aeAdaptCs_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 3> hItems{{
            {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({hItems, "AutoExpHistBL"}, aeHistBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> hLs{aeHistBL_};
        r = device.CreatePipelineLayout({hLs, 16, "AutoExpHistPL"}, aeHistPL_);
        if (!r.ok()) { Shutdown(); return r; }
        rhi::PipelineDesc hPso{};
        hPso.type = rhi::PipelineType::Compute;
        hPso.computeShader = aeHistCs_;
        hPso.layout = aeHistPL_;
        hPso.debugName = "AutoExpHistPSO";
        r = device.CreatePipeline(hPso, aeHistPipeline_);
        if (!r.ok()) { Shutdown(); return r; }

        std::array<rhi::BindingLayoutItem, 2> aItems{{
            {0, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({aItems, "AutoExpAdaptBL"}, aeAdaptBL_);
        if (!r.ok()) { Shutdown(); return r; }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> aLs{aeAdaptBL_};
        r = device.CreatePipelineLayout({aLs, 32, "AutoExpAdaptPL"}, aeAdaptPL_);
        if (!r.ok()) { Shutdown(); return r; }
        rhi::PipelineDesc aPso{};
        aPso.type = rhi::PipelineType::Compute;
        aPso.computeShader = aeAdaptCs_;
        aPso.layout = aeAdaptPL_;
        aPso.debugName = "AutoExpAdaptPSO";
        r = device.CreatePipeline(aPso, aeAdaptPipeline_);
        if (!r.ok()) { Shutdown(); return r; }

        autoExposureSupported_ = true;
    }

    return rhi::Result::Success();
}

void PostProcessPass::DestroyBloomTargets() {
    if (!device_) return;
    for (auto& mv : bloomMipViews_) {
        if (mv.IsValid()) (void)device_->Destroy(mv);
    }
    bloomMipViews_.clear();
    if (bloomMip0View_.IsValid()) {
        (void)device_->Destroy(bloomMip0View_);
        bloomMip0View_ = {};
    }
    if (bloomTex_.IsValid()) {
        (void)device_->Destroy(bloomTex_);
        bloomTex_ = {};
    }
    bloomBaseW_ = 0;
    bloomBaseH_ = 0;
    bloomMipCount_ = 1;
}

void PostProcessPass::DestroyTaaTargets() {
    if (!device_) return;
    for (auto& slot : taaHistory_) {
        if (slot.view.IsValid()) {
            (void)device_->Destroy(slot.view);
            slot.view = {};
        }
        if (slot.texture.IsValid()) {
            (void)device_->Destroy(slot.texture);
            slot.texture = {};
        }
        slot.initializedOnce = false;
    }
    taaW_ = 0;
    taaH_ = 0;
}

void PostProcessPass::Shutdown() {
    if (!device_) return;
    DestroyBloomTargets();
    DestroyTaaTargets();

    auto destroyH = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(aeAdaptPipeline_);
    destroyH(aeHistPipeline_);
    destroyH(aeAdaptPL_);
    destroyH(aeHistPL_);
    destroyH(aeAdaptBL_);
    destroyH(aeHistBL_);
    destroyH(aeAdaptCs_);
    destroyH(aeHistCs_);
    destroyH(exposureBuf_);
    destroyH(histogramBuf_);
    destroyH(fallbackExposureBuf_);

    destroyH(taaPipeline_);
    destroyH(taaPL_);
    destroyH(taaBL_);
    destroyH(taaCs_);

    destroyH(bloomUpPipeline_);
    destroyH(bloomDownPipeline_);
    destroyH(bloomUpPL_);
    destroyH(bloomDownPL_);
    destroyH(bloomUpBL_);
    destroyH(bloomDownBL_);
    destroyH(bloomUpCs_);
    destroyH(bloomDownCs_);

    destroyH(shadowDenoisePipeline_);
    destroyH(shadowDenoisePL_);
    destroyH(shadowDenoiseBL_);
    destroyH(shadowDenoiseCs_);

    destroyH(fallbackBlackView_);
    destroyH(fallbackBlackTex_);
    destroyH(clampLinearSampler_);

    shadowDenoiseSupported_ = false;
    bloomSupported_ = false;
    taaSupported_ = false;
    autoExposureSupported_ = false;
    device_ = nullptr;
}

rhi::Result PostProcessPass::EnsureTargets(uint32_t width, uint32_t height, bool needBloom,
                                           bool needTaa, bool& outResized) {
    outResized = false;
    if (!device_) return rhi::Result::Success();
    width = std::max<uint32_t>(1u, width);
    height = std::max<uint32_t>(1u, height);

    if (needBloom && bloomSupported_) {
        const uint32_t bw = std::max<uint32_t>(1u, width >> 1u);
        const uint32_t bh = std::max<uint32_t>(1u, height >> 1u);
        if (bw != bloomBaseW_ || bh != bloomBaseH_ || !bloomTex_.IsValid()) {
            DestroyBloomTargets();
            outResized = true;

            uint32_t mips = 1u;
            uint32_t d = std::min(bw, bh);
            while (d > 2u && mips < kMaxBloomMips) {
                d >>= 1u;
                ++mips;
            }
            bloomBaseW_ = bw;
            bloomBaseH_ = bh;
            bloomMipCount_ = mips;

            rhi::TextureDesc td{};
            td.type = rhi::TextureType::Texture2D;
            td.format = rhi::Format::RGBA16Float;
            td.extent = {bloomBaseW_, bloomBaseH_, 1};
            td.mipLevels = bloomMipCount_;
            td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage;
            td.memory = rhi::MemoryType::GpuOnly;
            td.debugName = "BloomMipChain";
            rhi::Result r = device_->CreateTexture(td, bloomTex_);
            if (!r.ok()) { DestroyBloomTargets(); return r; }

            rhi::TextureViewDesc m0vd{};
            m0vd.texture = bloomTex_;
            m0vd.viewType = rhi::TextureViewType::Texture2D;
            m0vd.format = rhi::Format::RGBA16Float;
            m0vd.baseMip = 0;
            m0vd.mipCount = 1;
            m0vd.debugName = "BloomMip0SampledView";
            r = device_->CreateTextureView(m0vd, bloomMip0View_);
            if (!r.ok()) { DestroyBloomTargets(); return r; }

            bloomMipViews_.resize(bloomMipCount_);
            for (uint32_t m = 0; m < bloomMipCount_; ++m) {
                rhi::TextureViewDesc mvd{};
                mvd.texture = bloomTex_;
                mvd.viewType = rhi::TextureViewType::Texture2D;
                mvd.format = rhi::Format::RGBA16Float;
                mvd.baseMip = m;
                mvd.mipCount = 1;
                mvd.debugName = "BloomMipStorageView";
                r = device_->CreateTextureView(mvd, bloomMipViews_[m]);
                if (!r.ok()) { DestroyBloomTargets(); return r; }
            }
        }
    }

    if (needTaa && taaSupported_) {
        if (width != taaW_ || height != taaH_ || !taaHistory_[0].texture.IsValid() ||
            !taaHistory_[1].texture.IsValid()) {
            DestroyTaaTargets();
            outResized = true;
            taaW_ = width;
            taaH_ = height;

            for (uint32_t s = 0; s < 2u; ++s) {
                rhi::TextureDesc td{};
                td.type = rhi::TextureType::Texture2D;
                td.format = rhi::Format::RGBA16Float;
                td.extent = {taaW_, taaH_, 1};
                td.mipLevels = 1;
                td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage;
                td.memory = rhi::MemoryType::GpuOnly;
                td.debugName = (s == 0u) ? "TaaHistoryA" : "TaaHistoryB";
                rhi::Result r = device_->CreateTexture(td, taaHistory_[s].texture);
                if (!r.ok()) { DestroyTaaTargets(); return r; }

                rhi::TextureViewDesc tvd{};
                tvd.texture = taaHistory_[s].texture;
                tvd.viewType = rhi::TextureViewType::Texture2D;
                tvd.format = rhi::Format::RGBA16Float;
                tvd.baseMip = 0;
                tvd.mipCount = 1;
                tvd.debugName = (s == 0u) ? "TaaHistoryAView" : "TaaHistoryBView";
                r = device_->CreateTextureView(tvd, taaHistory_[s].view);
                if (!r.ok()) { DestroyTaaTargets(); return r; }
                taaHistory_[s].initializedOnce = false;
            }
        }
    }

    return rhi::Result::Success();
}

rhi::Result PostProcessPass::RecordShadowDenoise(rhi::CommandList& cmd,
                                                 rhi::DescriptorCache& descriptorCache,
                                                 rhi::Handle<rhi::TextureView> rawShadowView,
                                                 rhi::Handle<rhi::TextureView> depthView,
                                                 rhi::Handle<rhi::TextureView> outDenoisedView,
                                                 uint32_t width, uint32_t height) const {
    if (!shadowDenoiseSupported_ || !rawShadowView.IsValid() || !depthView.IsValid() ||
        !outDenoisedView.IsValid()) {
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 4> items{};
    items[0].binding = 0;
    items[0].textureView = rawShadowView;
    items[1].binding = 1;
    items[1].textureView = depthView;
    items[2].binding = 2;
    items[2].sampler = clampLinearSampler_;
    items[3].binding = 3;
    items[3].textureView = outDenoisedView;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {shadowDenoiseBL_, items, "ShadowDenoiseSet"}, {rhi::ShaderStageFlags::Compute, 0, true},
        set);
    if (!r.ok()) return r;

    cmd.SetPipeline(shadowDenoisePipeline_);
    cmd.SetBindingSet(0, set);
    cmd.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result PostProcessPass::RecordBloom(rhi::CommandList& cmd,
                                         rhi::DescriptorCache& descriptorCache,
                                         rhi::Handle<rhi::TextureView> hdrInputView,
                                         uint32_t srcWidth, uint32_t srcHeight, float threshold,
                                         float knee) const {
    if (!bloomSupported_ || !bloomTex_.IsValid() || !hdrInputView.IsValid()) {
        return rhi::Result::Success();
    }

    struct BloomDownPc {
        uint32_t srcW, srcH, dstW, dstH;
        float threshold, knee;
        uint32_t mode, pad;
    };
    struct BloomUpPc {
        uint32_t lowW, lowH, highW, highH;
        float blendWeight, pad0, pad1, pad2;
    };

    // 1. Mip 0: Bright-pass + Karis average downsample from HDR scene
    cmd.SetPipeline(bloomDownPipeline_);
    {
        std::array<rhi::BindingItem, 4> items{};
        items[0].binding = 0;
        items[0].textureView = hdrInputView;
        items[1].binding = 1;
        items[1].sampler = clampLinearSampler_;
        items[2].binding = 2;
        items[2].textureView = bloomMipViews_[0];
        items[3].binding = 3;
        items[3].textureView = bloomMipViews_[0];

        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {bloomDownBL_, items, "BloomDownMip0Set"}, {rhi::ShaderStageFlags::Compute, 0, true},
            set);
        if (!r.ok()) return r;

        BloomDownPc pc{srcWidth, srcHeight, bloomBaseW_, bloomBaseH_, threshold, knee, 0u, 0u};
        cmd.SetBindingSet(0, set);
        cmd.SetPushConstants(0, std::as_bytes(std::span(&pc, 1)));
        cmd.Dispatch((bloomBaseW_ + 7u) / 8u, (bloomBaseH_ + 7u) / 8u, 1u);
    }

    // 2. Mip 1..N-1: Box downsample within GENERAL layout
    std::vector<std::pair<uint32_t, uint32_t>> mipDims;
    mipDims.reserve(bloomMipCount_);
    mipDims.push_back({bloomBaseW_, bloomBaseH_});
    for (uint32_t m = 1u; m < bloomMipCount_; ++m) {
        const auto [pw, ph] = mipDims[m - 1u];
        const uint32_t dw = std::max<uint32_t>(1u, pw >> 1u);
        const uint32_t dh = std::max<uint32_t>(1u, ph >> 1u);
        mipDims.push_back({dw, dh});

        rhi::BarrierDesc b{};
        b.texture = bloomTex_;
        b.range = {m - 1u, 1u, 0u, 1u};
        b.before = rhi::ResourceState::StorageWrite;
        b.after = rhi::ResourceState::StorageRead;
        cmd.ResourceBarrier(b);

        std::array<rhi::BindingItem, 4> items{};
        items[0].binding = 0;
        items[0].textureView = hdrInputView;
        items[1].binding = 1;
        items[1].sampler = clampLinearSampler_;
        items[2].binding = 2;
        items[2].textureView = bloomMipViews_[m - 1u];
        items[3].binding = 3;
        items[3].textureView = bloomMipViews_[m];

        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {bloomDownBL_, items, "BloomDownMipSet"}, {rhi::ShaderStageFlags::Compute, 0, true},
            set);
        if (!r.ok()) return r;

        BloomDownPc pc{pw, ph, dw, dh, threshold, knee, 1u, 0u};
        cmd.SetBindingSet(0, set);
        cmd.SetPushConstants(0, std::as_bytes(std::span(&pc, 1)));
        cmd.Dispatch((dw + 7u) / 8u, (dh + 7u) / 8u, 1u);
    }

    // 3. Upsample N-2..0: 3x3 tent filter + additive blend back into mip 0
    if (bloomMipCount_ > 1u) {
        cmd.SetPipeline(bloomUpPipeline_);
        for (int m = static_cast<int>(bloomMipCount_) - 2; m >= 0; --m) {
            const uint32_t lowIdx = static_cast<uint32_t>(m + 1);
            const uint32_t highIdx = static_cast<uint32_t>(m);

            rhi::BarrierDesc b{};
            b.texture = bloomTex_;
            b.range = {lowIdx, 1u, 0u, 1u};
            b.before = rhi::ResourceState::StorageWrite;
            b.after = rhi::ResourceState::StorageRead;
            cmd.ResourceBarrier(b);

            std::array<rhi::BindingItem, 2> items{};
            items[0].binding = 0;
            items[0].textureView = bloomMipViews_[lowIdx];
            items[1].binding = 1;
            items[1].textureView = bloomMipViews_[highIdx];

            rhi::Handle<rhi::BindingSet> set{};
            rhi::Result r = descriptorCache.AcquireStageSplitSet(
                {bloomUpBL_, items, "BloomUpMipSet"}, {rhi::ShaderStageFlags::Compute, 0, true},
                set);
            if (!r.ok()) return r;

            BloomUpPc pc{mipDims[lowIdx].first,  mipDims[lowIdx].second,
                         mipDims[highIdx].first, mipDims[highIdx].second,
                         0.85f,                  0.0f,
                         0.0f,                   0.0f};
            cmd.SetBindingSet(0, set);
            cmd.SetPushConstants(0, std::as_bytes(std::span(&pc, 1)));
            cmd.Dispatch((mipDims[highIdx].first + 7u) / 8u, (mipDims[highIdx].second + 7u) / 8u,
                         1u);
        }
    }

    return rhi::Result::Success();
}

rhi::Result PostProcessPass::RecordTaaResolve(rhi::CommandList& cmd,
                                              rhi::DescriptorCache& descriptorCache,
                                              rhi::Handle<rhi::Buffer> cameraUbo,
                                              rhi::Handle<rhi::TextureView> currHdrView,
                                              rhi::Handle<rhi::TextureView> depthView,
                                              uint32_t prevHistoryIdx, uint32_t currHistoryIdx,
                                              bool historyValid, float blendAlpha,
                                              rhi::Handle<rhi::TextureView> velocityView,
                                              bool debugVelocityOnly) const {
    if (!taaSupported_ || !taaHistory_[0].view.IsValid() || !taaHistory_[1].view.IsValid()) {
        return rhi::Result::Success();
    }

    const rhi::Handle<rhi::TextureView> prevHistView =
        historyValid ? taaHistory_[prevHistoryIdx & 1u].view : fallbackBlackView_;
    const rhi::Handle<rhi::TextureView> currOutView = taaHistory_[currHistoryIdx & 1u].view;
    const bool hasVel = velocityView.IsValid();
    const rhi::Handle<rhi::TextureView> velBindView = hasVel ? velocityView : fallbackBlackView_;

    std::array<rhi::BindingItem, 7> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].textureView = currHdrView;
    items[2].binding = 2;
    items[2].textureView = prevHistView;
    items[3].binding = 3;
    items[3].textureView = depthView;
    items[4].binding = 4;
    items[4].sampler = clampLinearSampler_;
    items[5].binding = 5;
    items[5].textureView = currOutView;
    items[6].binding = 6;
    items[6].textureView = velBindView;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {taaBL_, items, "TaaResolveSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    const float velMode = debugVelocityOnly ? 2.0f : (hasVel ? 1.0f : 0.0f);
    const float pc[4] = {blendAlpha, historyValid ? 1.0f : 0.0f, 1.25f, velMode};
    cmd.SetPipeline(taaPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((taaW_ + 7u) / 8u, (taaH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result PostProcessPass::RecordAutoExposure(rhi::CommandList& cmd,
                                                rhi::DescriptorCache& descriptorCache,
                                                rhi::Handle<rhi::TextureView> hdrInputView,
                                                uint32_t width, uint32_t height, float dtSeconds,
                                                float keyValue, float minExposure,
                                                float maxExposure, float adaptSpeed,
                                                bool resetAdaptation) const {
    if (!autoExposureSupported_ || !hdrInputView.IsValid() || !histogramBuf_.IsValid() ||
        !exposureBuf_.IsValid() || width == 0 || height == 0) {
        return rhi::Result::Success();
    }

    constexpr float kMinLogLum = -8.0f;
    constexpr float kLogLumRange = 14.0f;
    constexpr float kInvLogLumRange = 1.0f / kLogLumRange;

    // 1. 256-bin log2 亮度直方图统计
    {
        std::array<rhi::BindingItem, 3> items{};
        items[0].binding = 0;
        items[0].textureView = hdrInputView;
        items[1].binding = 1;
        items[1].sampler = clampLinearSampler_;
        items[2].binding = 2;
        items[2].buffer = histogramBuf_;

        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {aeHistBL_, items, "AutoExpHistSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
        if (!r.ok()) return r;

        // Half-res hardware bilinear 2x2 downsample cuts histogram bandwidth & atomics 4x
        const uint32_t histW = std::max<uint32_t>(1u, (width + 1u) >> 1u);
        const uint32_t histH = std::max<uint32_t>(1u, (height + 1u) >> 1u);
        struct HistPc {
            uint32_t width, height;
            float minLogLum, invLogLumRange;
        } pc{histW, histH, kMinLogLum, kInvLogLumRange};

        cmd.SetPipeline(aeHistPipeline_);
        cmd.SetBindingSet(0, set);
        cmd.SetPushConstants(0, std::as_bytes(std::span(&pc, 1)));
        cmd.Dispatch((histW + 15u) / 16u, (histH + 15u) / 16u, 1u);
    }

    // 显式屏障：Histogram 原子写 -> Adapt 读并就地清零
    {
        rhi::BarrierDesc hb{};
        hb.buffer = histogramBuf_;
        hb.before = rhi::ResourceState::StorageReadWrite;
        hb.after = rhi::ResourceState::StorageReadWrite;
        cmd.ResourceBarrier(hb);
    }

    // 2. 单工作组百分位裁剪 + 目标曝光计算 + 时域平滑适应
    {
        std::array<rhi::BindingItem, 2> items{};
        items[0].binding = 0;
        items[0].buffer = histogramBuf_;
        items[1].binding = 1;
        items[1].buffer = exposureBuf_;

        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {aeAdaptBL_, items, "AutoExpAdaptSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
        if (!r.ok()) return r;

        struct AdaptPc {
            float minLogLum, logLumRange, dtSeconds, adaptSpeed;
            float keyValue, minExposure, maxExposure, resetFlag;
        } pc{kMinLogLum,
             kLogLumRange,
             std::clamp(dtSeconds, 1e-4f, 0.25f),
             adaptSpeed,
             keyValue,
             minExposure,
             maxExposure,
             resetAdaptation ? 1.0f : 0.0f};

        cmd.SetPipeline(aeAdaptPipeline_);
        cmd.SetBindingSet(0, set);
        cmd.SetPushConstants(0, std::as_bytes(std::span(&pc, 1)));
        cmd.Dispatch(1u, 1u, 1u);
    }

    return rhi::Result::Success();
}

}  // namespace renderer::passes
