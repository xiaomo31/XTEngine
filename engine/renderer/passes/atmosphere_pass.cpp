#include "engine/renderer/passes/atmosphere_pass.h"
#include "engine/renderer/generated/compiled_shaders.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace renderer::passes {

AtmospherePass::~AtmospherePass() { Shutdown(); }

void AtmospherePass::EvaluatePhysicalSunColor(float sunElevationDeg, float outRgb[3],
                                              float& outDayFactor) noexcept {
    // Physical optical airmass approximation (Kasten-Young 1989) for Rayleigh + Mie + Ozone
    const float clampedEl = std::clamp(sunElevationDeg, -18.0f, 89.0f);
    const float dayF = std::clamp((clampedEl + 5.0f) / 18.0f, 0.0f, 1.0f);
    outDayFactor = dayF * dayF * (3.0f - 2.0f * dayF);

    if (clampedEl <= -4.0f) {
        // Moonlit night tint
        outRgb[0] = 0.20f;
        outRgb[1] = 0.28f;
        outRgb[2] = 0.48f;
        return;
    }

    const float elPos = std::max(0.5f, clampedEl);
    const float rad = elPos * 0.01745329252f;
    const float airmass =
        1.0f / (std::sin(rad) + 0.50572f * std::pow(elPos + 6.07995f, -1.6364f));
    const float m = std::min(airmass, 24.0f);

    // Optical depth per unit airmass: Rayleigh (blue scatters strongly) + Mie + Ozone
    const float tauR = m * (0.046f + 0.018f);
    const float tauG = m * (0.108f + 0.024f);
    const float tauB = m * (0.264f + 0.020f);

    const float fade = std::clamp((clampedEl + 4.0f) / 6.0f, 0.0f, 1.0f);
    const float tr = std::exp(-tauR) * fade + 0.20f * (1.0f - fade);
    const float tg = std::exp(-tauG) * fade + 0.28f * (1.0f - fade);
    const float tb = std::exp(-tauB) * fade + 0.48f * (1.0f - fade);

    const float peak = std::max({tr, tg, tb, 0.12f});
    outRgb[0] = std::clamp(tr / peak, 0.05f, 1.0f);
    outRgb[1] = std::clamp(tg / peak, 0.05f, 1.0f);
    outRgb[2] = std::clamp(tb / peak, 0.05f, 1.0f);
}

rhi::Result AtmospherePass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    const auto hdrSup = device.QueryFormatSupport(rhi::Format::RGBA16Float);
    const auto rgba8Sup = device.QueryFormatSupport(rhi::Format::RGBA8Unorm);
    if (!caps.computeShader ||
        !rhi::Has(hdrSup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled) ||
        !rhi::Has(rgba8Sup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled)) {
        return rhi::Result::Success();
    }

    const rhi::ShaderLanguage lang = caps.shaderLanguage;
    rhi::Result r = rhi::Result::Success();

    // 1. Samplers
    rhi::SamplerDesc csd{};
    csd.minFilter = rhi::Filter::Linear;
    csd.magFilter = rhi::Filter::Linear;
    csd.mipFilter = rhi::Filter::Nearest;
    csd.addressU = rhi::AddressMode::ClampToEdge;
    csd.addressV = rhi::AddressMode::ClampToEdge;
    csd.addressW = rhi::AddressMode::ClampToEdge;
    csd.debugName = "AtmoClampLinear";
    r = device.CreateSampler(csd, clampLinearSampler_);
    if (!r.ok()) return r;

    rhi::SamplerDesc wsd = csd;
    wsd.addressU = rhi::AddressMode::Repeat;
    wsd.addressV = rhi::AddressMode::Repeat;
    wsd.addressW = rhi::AddressMode::Repeat;
    wsd.debugName = "CloudWrapLinear3D";
    r = device.CreateSampler(wsd, wrapLinearSampler_);
    if (!r.ok()) return r;

    // 2. Persistent LUTs & 64^3 3D Cloud Noise
    auto makeTex2D = [&](uint32_t w, uint32_t h, const char* name, rhi::Handle<rhi::Texture>& tex,
                         rhi::Handle<rhi::TextureView>& view) -> rhi::Result {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::RGBA16Float;
        td.extent = {w, h, 1};
        td.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = name;
        rhi::Result tr = device.CreateTexture(td, tex);
        if (!tr.ok()) return tr;
        rhi::TextureViewDesc tvd{};
        tvd.texture = tex;
        tvd.viewType = rhi::TextureViewType::Texture2D;
        tvd.format = rhi::Format::RGBA16Float;
        return device.CreateTextureView(tvd, view);
    };

    r = makeTex2D(kTransmittanceW, kTransmittanceH, "AtmoTransmittanceLUT", transmittanceTex_,
                  transmittanceView_);
    if (!r.ok()) return r;
    r = makeTex2D(kMultiScatterDim, kMultiScatterDim, "AtmoMultiScatterLUT", multiScatterTex_,
                  multiScatterView_);
    if (!r.ok()) return r;
    r = makeTex2D(kSkyViewW, kSkyViewH, "AtmoSkyViewLUT", skyViewTex_, skyViewView_);
    if (!r.ok()) return r;

    {
        rhi::TextureDesc ntd{};
        ntd.type = rhi::TextureType::Texture3D;
        ntd.format = rhi::Format::RGBA8Unorm;
        ntd.extent = {kCloudNoiseDim, kCloudNoiseDim, kCloudNoiseDim};
        ntd.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
        ntd.memory = rhi::MemoryType::GpuOnly;
        ntd.debugName = "VolCloudNoise3D";
        r = device.CreateTexture(ntd, cloudNoiseTex_);
        if (!r.ok()) return r;
        rhi::TextureViewDesc ntvd{};
        ntvd.texture = cloudNoiseTex_;
        ntvd.viewType = rhi::TextureViewType::Texture3D;
        ntvd.format = rhi::Format::RGBA8Unorm;
        r = device.CreateTextureView(ntvd, cloudNoiseView_);
        if (!r.ok()) return r;
    }

    auto createComputePso = [&](rhi::Handle<rhi::Shader> cs, rhi::Handle<rhi::PipelineLayout> pl,
                                const char* name, rhi::Handle<rhi::Pipeline>& outPso) {
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Compute;
        pd.computeShader = cs;
        pd.layout = pl;
        pd.debugName = name;
        return device.CreatePipeline(pd, outPso);
    };

    // 3. Pipelines
    // 3.1 Transmittance LUT
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kAtmosphereTransmittanceCompSpv), "main",
         "AtmoTransCS"},
        transCs_);
    if (!r.ok()) return r;
    std::array<rhi::BindingLayoutItem, 1> tItems{{
        {0, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({tItems, "AtmoTransBL"}, transBL_);
    if (!r.ok()) return r;
    std::array<rhi::Handle<rhi::BindingLayout>, 1> tLays{transBL_};
    r = device.CreatePipelineLayout({tLays, 0, "AtmoTransPL"}, transPL_);
    if (!r.ok()) return r;
    r = createComputePso(transCs_, transPL_, "AtmoTransPSO", transPso_);
    if (!r.ok()) return r;

    // 3.2 Multi-Scattering LUT
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kAtmosphereMultiScatterCompSpv), "main",
         "AtmoMultiCS"},
        multiCs_);
    if (!r.ok()) return r;
    std::array<rhi::BindingLayoutItem, 3> mItems{{
        {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({mItems, "AtmoMultiBL"}, multiBL_);
    if (!r.ok()) return r;
    std::array<rhi::Handle<rhi::BindingLayout>, 1> mLays{multiBL_};
    r = device.CreatePipelineLayout({mLays, 0, "AtmoMultiPL"}, multiPL_);
    if (!r.ok()) return r;
    r = createComputePso(multiCs_, multiPL_, "AtmoMultiPSO", multiPso_);
    if (!r.ok()) return r;

    // 3.3 Sky-View LUT
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kAtmosphereSkyViewCompSpv), "main",
         "AtmoSkyViewCS"},
        skyViewCs_);
    if (!r.ok()) return r;
    std::array<rhi::BindingLayoutItem, 5> svItems{{
        {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {4, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({svItems, "AtmoSkyViewBL"}, skyViewBL_);
    if (!r.ok()) return r;
    std::array<rhi::Handle<rhi::BindingLayout>, 1> svLays{skyViewBL_};
    r = device.CreatePipelineLayout({svLays, 0, "AtmoSkyViewPL"}, skyViewPL_);
    if (!r.ok()) return r;
    r = createComputePso(skyViewCs_, skyViewPL_, "AtmoSkyViewPSO", skyViewPso_);
    if (!r.ok()) return r;

    // 3.4 3D Cloud Noise Bake
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kCloudNoiseBakeCompSpv), "main",
         "CloudNoiseBakeCS"},
        cloudNoiseCs_);
    if (!r.ok()) return r;
    std::array<rhi::BindingLayoutItem, 1> cnItems{{
        {0, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({cnItems, "CloudNoiseBL"}, cloudNoiseBL_);
    if (!r.ok()) return r;
    std::array<rhi::Handle<rhi::BindingLayout>, 1> cnLays{cloudNoiseBL_};
    r = device.CreatePipelineLayout({cnLays, 0, "CloudNoisePL"}, cloudNoisePL_);
    if (!r.ok()) return r;
    r = createComputePso(cloudNoiseCs_, cloudNoisePL_, "CloudNoisePSO", cloudNoisePso_);
    if (!r.ok()) return r;

    // 3.5 Volumetric Clouds Ray-March
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kVolumetricCloudsCompSpv), "main",
         "VolumetricCloudsCS"},
        cloudsCs_);
    if (!r.ok()) return r;
    std::array<rhi::BindingLayoutItem, 9> clItems{{
        {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {5, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {6, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {7, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {8, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({clItems, "VolCloudsBL"}, cloudsBL_);
    if (!r.ok()) return r;
    std::array<rhi::Handle<rhi::BindingLayout>, 1> clLays{cloudsBL_};
    r = device.CreatePipelineLayout({clLays, 0, "VolCloudsPL"}, cloudsPL_);
    if (!r.ok()) return r;
    r = createComputePso(cloudsCs_, cloudsPL_, "VolCloudsPSO", cloudsPso_);
    if (!r.ok()) return r;

    supported_ = true;
    baked_ = false;
    return rhi::Result::Success();
}

void AtmospherePass::DestroyCloudTargets() {
    if (!device_) return;
    for (auto& slot : cloudHistory_) {
        if (slot.view.IsValid()) {
            (void)device_->Destroy(slot.view);
            slot.view = {};
        }
        if (slot.texture.IsValid()) {
            (void)device_->Destroy(slot.texture);
            slot.texture = {};
        }
        slot.initialized = false;
    }
    cloudW_ = 0;
    cloudH_ = 0;
}

void AtmospherePass::Shutdown() {
    if (!device_) return;
    DestroyCloudTargets();
    auto destroy = [&](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroy(cloudsPso_);
    destroy(cloudsPL_);
    destroy(cloudsBL_);
    destroy(cloudsCs_);
    destroy(cloudNoisePso_);
    destroy(cloudNoisePL_);
    destroy(cloudNoiseBL_);
    destroy(cloudNoiseCs_);
    destroy(skyViewPso_);
    destroy(skyViewPL_);
    destroy(skyViewBL_);
    destroy(skyViewCs_);
    destroy(multiPso_);
    destroy(multiPL_);
    destroy(multiBL_);
    destroy(multiCs_);
    destroy(transPso_);
    destroy(transPL_);
    destroy(transBL_);
    destroy(transCs_);
    destroy(cloudNoiseView_);
    destroy(cloudNoiseTex_);
    destroy(skyViewView_);
    destroy(skyViewTex_);
    destroy(multiScatterView_);
    destroy(multiScatterTex_);
    destroy(transmittanceView_);
    destroy(transmittanceTex_);
    destroy(wrapLinearSampler_);
    destroy(clampLinearSampler_);
    supported_ = false;
    baked_ = false;
    device_ = nullptr;
}

rhi::Result AtmospherePass::EnsureCloudTargets(uint32_t fullWidth, uint32_t fullHeight,
                                               bool& outResized) {
    outResized = false;
    if (!supported_ || !device_) return rhi::Result::Success();

    const uint32_t halfW = std::max<uint32_t>(32u, (fullWidth + 1u) / 2u);
    const uint32_t halfH = std::max<uint32_t>(32u, (fullHeight + 1u) / 2u);
    if (cloudW_ == halfW && cloudH_ == halfH && cloudHistory_[0].texture.IsValid() &&
        cloudHistory_[1].texture.IsValid()) {
        return rhi::Result::Success();
    }

    DestroyCloudTargets();
    for (uint32_t i = 0; i < 2u; ++i) {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::RGBA16Float;
        td.extent = {halfW, halfH, 1};
        td.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = (i == 0u) ? "VolCloudHistory0" : "VolCloudHistory1";
        rhi::Result r = device_->CreateTexture(td, cloudHistory_[i].texture);
        if (!r.ok()) return r;

        rhi::TextureViewDesc tvd{};
        tvd.texture = cloudHistory_[i].texture;
        tvd.viewType = rhi::TextureViewType::Texture2D;
        tvd.format = rhi::Format::RGBA16Float;
        r = device_->CreateTextureView(tvd, cloudHistory_[i].view);
        if (!r.ok()) return r;
        cloudHistory_[i].initialized = false;
    }

    cloudW_ = halfW;
    cloudH_ = halfH;
    outResized = true;
    return rhi::Result::Success();
}

rhi::Result AtmospherePass::RecordInitialBake(rhi::CommandList& cmd,
                                              rhi::DescriptorCache& descriptorCache) const {
    if (!supported_ || !device_) return rhi::Result::Success();

    // 1. Transition Transmittance, MultiScatter, SkyView & CloudNoise3D -> StorageWrite
    std::array<rhi::BarrierDesc, 4> bStart{};
    bStart[0].texture = transmittanceTex_;
    bStart[0].range = {0, 1, 0, 1};
    bStart[0].before = rhi::ResourceState::Undefined;
    bStart[0].after = rhi::ResourceState::StorageWrite;

    bStart[1].texture = multiScatterTex_;
    bStart[1].range = {0, 1, 0, 1};
    bStart[1].before = rhi::ResourceState::Undefined;
    bStart[1].after = rhi::ResourceState::StorageWrite;

    bStart[2].texture = cloudNoiseTex_;
    bStart[2].range = {0, 1, 0, 1};
    bStart[2].before = rhi::ResourceState::Undefined;
    bStart[2].after = rhi::ResourceState::StorageWrite;

    bStart[3].texture = skyViewTex_;
    bStart[3].range = {0, 1, 0, 1};
    bStart[3].before = rhi::ResourceState::Undefined;
    bStart[3].after = rhi::ResourceState::ShaderRead;
    cmd.ResourceBarriers(bStart);

    // 2. Bake Transmittance LUT (256x64)
    {
        std::array<rhi::BindingItem, 1> items{};
        items[0].binding = 0;
        items[0].textureView = transmittanceView_;
        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireOrUpdateSet({transBL_, items, "AtmoTransSet"}, 0, set);
        if (!r.ok()) return r;
        cmd.SetPipeline(transPso_);
        cmd.SetBindingSet(0, set);
        cmd.Dispatch((kTransmittanceW + 7u) / 8u, (kTransmittanceH + 7u) / 8u, 1u);
    }

    // 3. Bake 64x64x64 3D Perlin-Worley Cloud Noise (runs in parallel with Transmittance!)
    {
        std::array<rhi::BindingItem, 1> items{};
        items[0].binding = 0;
        items[0].textureView = cloudNoiseView_;
        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r =
            descriptorCache.AcquireOrUpdateSet({cloudNoiseBL_, items, "CloudNoiseSet"}, 0, set);
        if (!r.ok()) return r;
        cmd.SetPipeline(cloudNoisePso_);
        cmd.SetBindingSet(0, set);
        cmd.Dispatch((kCloudNoiseDim + 3u) / 4u, (kCloudNoiseDim + 3u) / 4u,
                     (kCloudNoiseDim + 3u) / 4u);
    }

    // 4. Transition Transmittance & CloudNoise -> ShaderRead before MultiScatter
    std::array<rhi::BarrierDesc, 2> bMid{};
    bMid[0].texture = transmittanceTex_;
    bMid[0].range = {0, 1, 0, 1};
    bMid[0].before = rhi::ResourceState::StorageWrite;
    bMid[0].after = rhi::ResourceState::ShaderRead;
    bMid[1].texture = cloudNoiseTex_;
    bMid[1].range = {0, 1, 0, 1};
    bMid[1].before = rhi::ResourceState::StorageWrite;
    bMid[1].after = rhi::ResourceState::ShaderRead;
    cmd.ResourceBarriers(bMid);

    // 5. Bake Multi-Scattering LUT (32x32)
    {
        std::array<rhi::BindingItem, 3> items{};
        items[0].binding = 0;
        items[0].textureView = transmittanceView_;
        items[1].binding = 1;
        items[1].sampler = clampLinearSampler_;
        items[2].binding = 2;
        items[2].textureView = multiScatterView_;
        rhi::Handle<rhi::BindingSet> set{};
        rhi::Result r = descriptorCache.AcquireOrUpdateSet({multiBL_, items, "AtmoMultiSet"}, 0, set);
        if (!r.ok()) return r;
        cmd.SetPipeline(multiPso_);
        cmd.SetBindingSet(0, set);
        cmd.Dispatch((kMultiScatterDim + 7u) / 8u, (kMultiScatterDim + 7u) / 8u, 1u);
    }

    // 6. Transition MultiScatter -> ShaderRead
    rhi::BarrierDesc bEnd{};
    bEnd.texture = multiScatterTex_;
    bEnd.range = {0, 1, 0, 1};
    bEnd.before = rhi::ResourceState::StorageWrite;
    bEnd.after = rhi::ResourceState::ShaderRead;
    cmd.ResourceBarrier(bEnd);

    return rhi::Result::Success();
}

rhi::Result AtmospherePass::RecordSkyViewPass(rhi::CommandList& cmd,
                                              rhi::DescriptorCache& descriptorCache,
                                              rhi::Handle<rhi::Buffer> atmoUbo) const {
    if (!supported_ || !device_ || !atmoUbo.IsValid()) return rhi::Result::Success();

    std::array<rhi::BindingItem, 5> items{};
    items[0].binding = 0;
    items[0].buffer = atmoUbo;
    items[1].binding = 1;
    items[1].textureView = transmittanceView_;
    items[2].binding = 2;
    items[2].textureView = multiScatterView_;
    items[3].binding = 3;
    items[3].sampler = clampLinearSampler_;
    items[4].binding = 4;
    items[4].textureView = skyViewView_;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {skyViewBL_, items, "AtmoSkyViewSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    cmd.SetPipeline(skyViewPso_);
    cmd.SetBindingSet(0, set);
    cmd.Dispatch((kSkyViewW + 7u) / 8u, (kSkyViewH + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result AtmospherePass::RecordVolumetricCloudsPass(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> atmoUbo,
    rhi::Handle<rhi::TextureView> depthView, uint32_t prevSlot, uint32_t currSlot) const {
    if (!supported_ || !device_ || cloudW_ == 0u || cloudH_ == 0u) return rhi::Result::Success();

    const uint32_t pIdx = prevSlot & 1u;
    const uint32_t cIdx = currSlot & 1u;
    const rhi::Handle<rhi::TextureView> prevView =
        cloudHistory_[pIdx].initialized ? cloudHistory_[pIdx].view : skyViewView_;

    std::array<rhi::BindingItem, 9> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = atmoUbo;
    items[2].binding = 2;
    items[2].textureView = cloudNoiseView_;
    items[3].binding = 3;
    items[3].textureView = skyViewView_;
    items[4].binding = 4;
    items[4].textureView = depthView;
    items[5].binding = 5;
    items[5].textureView = prevView;
    items[6].binding = 6;
    items[6].sampler = wrapLinearSampler_;
    items[7].binding = 7;
    items[7].sampler = clampLinearSampler_;
    items[8].binding = 8;
    items[8].textureView = cloudHistory_[cIdx].view;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {cloudsBL_, items, "VolCloudsSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    cmd.SetPipeline(cloudsPso_);
    cmd.SetBindingSet(0, set);
    cmd.Dispatch((cloudW_ + 7u) / 8u, (cloudH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
