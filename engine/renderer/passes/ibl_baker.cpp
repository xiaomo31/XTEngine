#include "engine/renderer/passes/ibl_baker.h"

#include <algorithm>
#include <array>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

namespace {
constexpr uint32_t kSkyW = 512;
constexpr uint32_t kSkyH = 256;
constexpr uint32_t kIrrW = 64;
constexpr uint32_t kIrrH = 32;
constexpr uint32_t kPreW = 128;
constexpr uint32_t kPreH = 64;
constexpr uint32_t kBrdfSize = 64;
}  // namespace

IblBaker::~IblBaker() { Shutdown(); }

rhi::Result IblBaker::Initialize(rhi::Device& device, const assets::LoadedHdrImage* externalHdr) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    const auto fmtSup = device.QueryFormatSupport(rhi::Format::RGBA16Float);
    if (!caps.computeShader ||
        !rhi::Has(fmtSup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled)) {
        supported_ = false;
        return rhi::Result::Success();
    }

    usesExternalHdr_ =
        (externalHdr != nullptr && externalHdr->width > 0 && externalHdr->height > 0 &&
         externalHdr->rgba32f.size() >=
             static_cast<size_t>(externalHdr->width) * externalHdr->height * 4u);
    skyW_ = usesExternalHdr_ ? externalHdr->width : kSkyW;
    skyH_ = usesExternalHdr_ ? externalHdr->height : kSkyH;

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Linear;
    sd.magFilter = rhi::Filter::Linear;
    sd.mipFilter = rhi::Filter::Linear;
    sd.addressU = rhi::AddressMode::Repeat;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.debugName = "IblEquirectSampler";
    rhi::Result r = device.CreateSampler(sd, envSampler_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    auto createTex2D = [&](uint32_t w, uint32_t h, uint32_t mips, rhi::TextureUsage extraUsage,
                           const char* name, rhi::Handle<rhi::Texture>& outTex,
                           rhi::Handle<rhi::TextureView>& outView) -> rhi::Result {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::RGBA16Float;
        td.extent = {w, h, 1};
        td.mipLevels = mips;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage | extraUsage;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = name;
        rhi::Result cr = device.CreateTexture(td, outTex);
        if (!cr.ok()) return cr;
        rhi::TextureViewDesc tvd{};
        tvd.texture = outTex;
        tvd.viewType = rhi::TextureViewType::Texture2D;
        tvd.format = rhi::Format::RGBA16Float;
        tvd.baseMip = 0;
        tvd.mipCount = mips;
        tvd.debugName = name;
        return device.CreateTextureView(tvd, outView);
    };

    r = createTex2D(skyW_, skyH_, 1,
                    usesExternalHdr_ ? rhi::TextureUsage::CopyDst : rhi::TextureUsage::None,
                    "IblSkyEnv", skyEnvTex_, skyEnvView_);
    if (!r.ok()) { Shutdown(); return r; }
    if (usesExternalHdr_) {
        pendingHdrHalfPixels_ = assets::PackRgba32fToRgba16f(*externalHdr);
    }
    r = createTex2D(kIrrW, kIrrH, 1, rhi::TextureUsage::None, "IblIrradiance", irradianceTex_,
                    irradianceView_);
    if (!r.ok()) { Shutdown(); return r; }
    r = createTex2D(kPreW, kPreH, kPrefilterMipLevels, rhi::TextureUsage::None, "IblPrefilter",
                    prefilterTex_, prefilterFullView_);
    if (!r.ok()) { Shutdown(); return r; }
    r = createTex2D(kBrdfSize, kBrdfSize, 1, rhi::TextureUsage::None, "IblBrdfLut", brdfLutTex_,
                    brdfLutView_);
    if (!r.ok()) { Shutdown(); return r; }

    prefilterMipViews_.resize(kPrefilterMipLevels);
    for (uint32_t m = 0; m < kPrefilterMipLevels; ++m) {
        rhi::TextureViewDesc mvd{};
        mvd.texture = prefilterTex_;
        mvd.viewType = rhi::TextureViewType::Texture2D;
        mvd.format = rhi::Format::RGBA16Float;
        mvd.baseMip = m;
        mvd.mipCount = 1;
        mvd.debugName = "IblPrefilterMipView";
        r = device.CreateTextureView(mvd, prefilterMipViews_[m]);
        if (!r.ok()) { Shutdown(); return r; }
    }

    const rhi::ShaderLanguage lang = caps.shaderLanguage;
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kIblSkyEnvCompSpv), "main", "IblSkyEnvCS"},
        skyCs_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kIblIrradianceCompSpv), "main",
         "IblIrradianceCS"},
        irrCs_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kIblPrefilterCompSpv), "main",
         "IblPrefilterCS"},
        prefilterCs_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kIblBrdfLutCompSpv), "main", "IblBrdfLutCS"},
        brdfCs_);
    if (!r.ok()) { Shutdown(); return r; }

    std::array<rhi::BindingLayoutItem, 1> woItems{{
        {0, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({woItems, "IblWriteOnlyBL"}, writeOnly1BL_);
    if (!r.ok()) { Shutdown(); return r; }

    std::array<rhi::BindingLayoutItem, 3> swItems{{
        {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({swItems, "IblSampleWriteBL"}, sampleWriteBL_);
    if (!r.ok()) { Shutdown(); return r; }

    std::array<rhi::Handle<rhi::BindingLayout>, 1> woLayouts{writeOnly1BL_};
    std::array<rhi::Handle<rhi::BindingLayout>, 1> swLayouts{sampleWriteBL_};
    r = device.CreatePipelineLayout({woLayouts, 16, "IblSkyPL"}, skyPL_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreatePipelineLayout({swLayouts, 0, "IblIrrPL"}, irrPL_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreatePipelineLayout({swLayouts, 16, "IblPrefilterPL"}, prefilterPL_);
    if (!r.ok()) { Shutdown(); return r; }
    r = device.CreatePipelineLayout({woLayouts, 0, "IblBrdfPL"}, brdfPL_);
    if (!r.ok()) { Shutdown(); return r; }

    auto makeComputePso = [&](rhi::Handle<rhi::Shader> cs, rhi::Handle<rhi::PipelineLayout> pl,
                              const char* name, rhi::Handle<rhi::Pipeline>& outPso) {
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Compute;
        pd.computeShader = cs;
        pd.layout = pl;
        pd.debugName = name;
        return device.CreatePipeline(pd, outPso);
    };

    r = makeComputePso(skyCs_, skyPL_, "IblSkyEnvPSO", skyPipeline_);
    if (!r.ok()) { Shutdown(); return r; }
    r = makeComputePso(irrCs_, irrPL_, "IblIrradiancePSO", irrPipeline_);
    if (!r.ok()) { Shutdown(); return r; }
    r = makeComputePso(prefilterCs_, prefilterPL_, "IblPrefilterPSO", prefilterPipeline_);
    if (!r.ok()) { Shutdown(); return r; }
    r = makeComputePso(brdfCs_, brdfPL_, "IblBrdfLutPSO", brdfPipeline_);
    if (!r.ok()) { Shutdown(); return r; }

    supported_ = true;
    return rhi::Result::Success();
}

void IblBaker::Shutdown() {
    if (!device_) return;
    auto destroyH = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };

    destroyH(brdfPipeline_);
    destroyH(prefilterPipeline_);
    destroyH(irrPipeline_);
    destroyH(skyPipeline_);

    destroyH(brdfPL_);
    destroyH(prefilterPL_);
    destroyH(irrPL_);
    destroyH(skyPL_);

    destroyH(sampleWriteBL_);
    destroyH(writeOnly1BL_);

    destroyH(brdfCs_);
    destroyH(prefilterCs_);
    destroyH(irrCs_);
    destroyH(skyCs_);

    for (auto& mv : prefilterMipViews_) destroyH(mv);
    prefilterMipViews_.clear();
    destroyH(brdfLutView_);
    destroyH(brdfLutTex_);
    destroyH(prefilterFullView_);
    destroyH(prefilterTex_);
    destroyH(irradianceView_);
    destroyH(irradianceTex_);
    destroyH(skyEnvView_);
    destroyH(skyEnvTex_);
    destroyH(envSampler_);

    supported_ = false;
    usesExternalHdr_ = false;
    skyW_ = kSkyW;
    skyH_ = kSkyH;
    pendingHdrHalfPixels_.clear();
    device_ = nullptr;
}

rhi::Result IblBaker::RecordBake(rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
                                 const float sunDir[3], float sunIntensity) {
    if (!supported_ || !device_) return rhi::Result::Success();

    // 1. 将 4 张 IBL 目标纹理全部转换至 StorageWrite (GENERAL)
    std::array<rhi::BarrierDesc, 4> initBarriers{};
    initBarriers[0].texture = skyEnvTex_;
    initBarriers[0].range = {0, 1, 0, 1};
    initBarriers[0].before = rhi::ResourceState::Undefined;
    initBarriers[0].after =
        usesExternalHdr_ ? rhi::ResourceState::CopyDst : rhi::ResourceState::StorageWrite;

    initBarriers[1].texture = irradianceTex_;
    initBarriers[1].range = {0, 1, 0, 1};
    initBarriers[1].before = rhi::ResourceState::Undefined;
    initBarriers[1].after = rhi::ResourceState::StorageWrite;

    initBarriers[2].texture = prefilterTex_;
    initBarriers[2].range = {0, kPrefilterMipLevels, 0, 1};
    initBarriers[2].before = rhi::ResourceState::Undefined;
    initBarriers[2].after = rhi::ResourceState::StorageWrite;

    initBarriers[3].texture = brdfLutTex_;
    initBarriers[3].range = {0, 1, 0, 1};
    initBarriers[3].before = rhi::ResourceState::Undefined;
    initBarriers[3].after = rhi::ResourceState::StorageWrite;
    cmd.ResourceBarriers(initBarriers);

    // 2. Pass 1: 外部 HDR 贴图在 CopyDst 屏障后立即上传并 Flush，否则运行程序化物理天空 Compute
    if (usesExternalHdr_) {
        rhi::UploadTextureDesc upHdr{};
        upHdr.texture = skyEnvTex_;
        upHdr.extent = {skyW_, skyH_, 1};
        upHdr.data = pendingHdrHalfPixels_.data();
        upHdr.dataSize = pendingHdrHalfPixels_.size() * sizeof(uint16_t);
        rhi::Result ur = device_->GetUploadManager()->UploadTexture(upHdr);
        if (!ur.ok()) return ur;
        rhi::Result fr = device_->GetUploadManager()->Flush(cmd);
        if (!fr.ok()) return fr;
        pendingHdrHalfPixels_.clear();
        pendingHdrHalfPixels_.shrink_to_fit();
    } else {
        std::array<rhi::BindingItem, 1> items{};
        items[0].binding = 0;
        items[0].textureView = skyEnvView_;
        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {writeOnly1BL_, items, "IblSkySet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
        if (!r.ok()) return r;

        const float pc[4] = {sunDir[0], sunDir[1], sunDir[2], sunIntensity};
        cmd.SetPipeline(skyPipeline_);
        cmd.SetBindingSet(0, set);
        cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
        cmd.Dispatch((skyW_ + 7u) / 8u, (skyH_ + 7u) / 8u, 1u);
    }

    // 转换 SkyEnv: (CopyDst | StorageWrite) -> ShaderRead
    {
        rhi::BarrierDesc b{};
        b.texture = skyEnvTex_;
        b.range = {0, 1, 0, 1};
        b.before =
            usesExternalHdr_ ? rhi::ResourceState::CopyDst : rhi::ResourceState::StorageWrite;
        b.after = rhi::ResourceState::ShaderRead;
        cmd.ResourceBarrier(b);
    }

    // 3. Pass 2: 漫反射辐照度卷积
    {
        std::array<rhi::BindingItem, 3> items{};
        items[0].binding = 0;
        items[0].textureView = skyEnvView_;
        items[1].binding = 1;
        items[1].sampler = envSampler_;
        items[2].binding = 2;
        items[2].textureView = irradianceView_;
        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {sampleWriteBL_, items, "IblIrrSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
        if (!r.ok()) return r;

        cmd.SetPipeline(irrPipeline_);
        cmd.SetBindingSet(0, set);
        cmd.Dispatch((kIrrW + 7u) / 8u, (kIrrH + 7u) / 8u, 1u);
    }

    // 4. Pass 3: 5 级粗糙度 GGX 镜面预滤波
    cmd.SetPipeline(prefilterPipeline_);
    for (uint32_t m = 0; m < kPrefilterMipLevels; ++m) {
        const uint32_t mw = std::max<uint32_t>(1u, kPreW >> m);
        const uint32_t mh = std::max<uint32_t>(1u, kPreH >> m);
        const float rough = static_cast<float>(m) / static_cast<float>(kPrefilterMipLevels - 1u);

        std::array<rhi::BindingItem, 3> items{};
        items[0].binding = 0;
        items[0].textureView = skyEnvView_;
        items[1].binding = 1;
        items[1].sampler = envSampler_;
        items[2].binding = 2;
        items[2].textureView = prefilterMipViews_[m];
        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {sampleWriteBL_, items, "IblPrefilterSet"}, {rhi::ShaderStageFlags::Compute, 0, true},
            set);
        if (!r.ok()) return r;

        const float pc[4] = {rough, 32.0f, 0.0f, 0.0f};
        cmd.SetBindingSet(0, set);
        cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
        cmd.Dispatch((mw + 7u) / 8u, (mh + 7u) / 8u, 1u);
    }

    // 5. Pass 4: Split-Sum BRDF 积分 LUT
    {
        std::array<rhi::BindingItem, 1> items{};
        items[0].binding = 0;
        items[0].textureView = brdfLutView_;
        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {writeOnly1BL_, items, "IblBrdfSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
        if (!r.ok()) return r;

        cmd.SetPipeline(brdfPipeline_);
        cmd.SetBindingSet(0, set);
        cmd.Dispatch((kBrdfSize + 7u) / 8u, (kBrdfSize + 7u) / 8u, 1u);
    }

    // 6. 将最终 3 张 IBL 贴图全部转换至 ShaderRead 供 Bindless PBR 着色器采样
    std::array<rhi::BarrierDesc, 3> readyBarriers{};
    readyBarriers[0].texture = irradianceTex_;
    readyBarriers[0].range = {0, 1, 0, 1};
    readyBarriers[0].before = rhi::ResourceState::StorageWrite;
    readyBarriers[0].after = rhi::ResourceState::ShaderRead;

    readyBarriers[1].texture = prefilterTex_;
    readyBarriers[1].range = {0, kPrefilterMipLevels, 0, 1};
    readyBarriers[1].before = rhi::ResourceState::StorageWrite;
    readyBarriers[1].after = rhi::ResourceState::ShaderRead;

    readyBarriers[2].texture = brdfLutTex_;
    readyBarriers[2].range = {0, 1, 0, 1};
    readyBarriers[2].before = rhi::ResourceState::StorageWrite;
    readyBarriers[2].after = rhi::ResourceState::ShaderRead;
    cmd.ResourceBarriers(readyBarriers);

    return rhi::Result::Success();
}

}  // namespace renderer::passes
