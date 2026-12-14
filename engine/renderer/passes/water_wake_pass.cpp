#include "engine/renderer/passes/water_wake_pass.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

rhi::Result WaterWakePass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    const auto fmtSup = device.QueryFormatSupport(rhi::Format::RGBA16Float);
    if (!caps.computeShader ||
        !rhi::Has(fmtSup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled)) {
        return rhi::Result::Success();
    }

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.addressW = rhi::AddressMode::ClampToEdge;
    sd.debugName = "WaterWakeClampNearest";
    rhi::Result r = device.CreateSampler(sd, clampNearestSampler_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    for (uint32_t i = 0u; i < 2u; ++i) {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::RGBA16Float;
        td.extent = {kGridSize, kGridSize, 1u};
        td.mipLevels = 1u;
        td.arrayLayers = 1u;
        td.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = (i == 0u) ? "WaterWakePing0" : "WaterWakePing1";
        r = device.CreateTexture(td, wakeTex_[i]);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::TextureViewDesc tvd{};
        tvd.texture = wakeTex_[i];
        tvd.viewType = rhi::TextureViewType::Texture2D;
        tvd.format = rhi::Format::RGBA16Float;
        r = device.CreateTextureView(tvd, wakeView_[i]);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    r = device.CreateShader(
        {rhi::ShaderStage::Compute, caps.shaderLanguage,
         compiled_shaders::SpvBytes(compiled_shaders::kWaterWakeSimCompSpv), "main",
         "WaterWakeSimCS"},
        simCs_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::BindingLayoutItem, 4> items{{
        {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({items, "WaterWakeSimBL"}, simBL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{simBL_};
    r = device.CreatePipelineLayout({lays, 0, "WaterWakeSimPL"}, simPL_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    rhi::PipelineDesc pd{};
    pd.type = rhi::PipelineType::Compute;
    pd.computeShader = simCs_;
    pd.layout = simPL_;
    pd.debugName = "WaterWakeSimPSO";
    r = device.CreatePipeline(pd, simPso_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    supported_ = true;
    initialized_[0] = false;
    initialized_[1] = false;
    resetPending_ = true;
    currentSlot_ = 0u;
    originX_ = 0.0f;
    originZ_ = 0.0f;
    return rhi::Result::Success();
}

void WaterWakePass::Shutdown() {
    if (!device_) return;
    auto destroyH = [&](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(simPso_);
    destroyH(simPL_);
    destroyH(simBL_);
    destroyH(simCs_);
    destroyH(clampNearestSampler_);
    for (uint32_t i = 0u; i < 2u; ++i) {
        destroyH(wakeView_[i]);
        destroyH(wakeTex_[i]);
        initialized_[i] = false;
    }
    supported_ = false;
    resetPending_ = true;
    currentSlot_ = 0u;
    device_ = nullptr;
}

WaterWakeSimUniformBlock WaterWakePass::PrepareFrameStep(
    float centerX, float centerZ, float dtSeconds, float timeSec,
    std::span<const WaterWakeSourceGpu> sources, uint32_t& outWriteSlot) {
    WaterWakeSimUniformBlock ubo{};

    // Snap rolling window origin to integer texel grid (0.25m) to prevent bilinear smearing
    const float snappedX = std::floor(centerX / kTexelSize + 0.5f) * kTexelSize;
    const float snappedZ = std::floor(centerZ / kTexelSize + 0.5f) * kTexelSize;

    const bool doReset = resetPending_ || (!initialized_[0] && !initialized_[1]);
    float shiftX = 0.0f;
    float shiftZ = 0.0f;
    if (doReset) {
        originX_ = snappedX;
        originZ_ = snappedZ;
        resetPending_ = false;
    } else {
        shiftX = std::round((snappedX - originX_) / kTexelSize);
        shiftZ = std::round((snappedZ - originZ_) / kTexelSize);
        // Clamp extreme camera teleportation to clean reset
        if (std::fabs(shiftX) >= static_cast<float>(kGridSize - 16u) ||
            std::fabs(shiftZ) >= static_cast<float>(kGridSize - 16u)) {
            originX_ = snappedX;
            originZ_ = snappedZ;
            shiftX = 0.0f;
            shiftZ = 0.0f;
            ubo.foamDecayCount[2] = 1.0f;
        } else {
            originX_ += shiftX * kTexelSize;
            originZ_ += shiftZ * kTexelSize;
        }
    }

    const float clampedDt = std::clamp(dtSeconds, 0.0f, 1.0f / 60.0f);
    ubo.originSizeDt[0] = originX_;
    ubo.originSizeDt[1] = originZ_;
    ubo.originSizeDt[2] = kWorldSize;
    ubo.originSizeDt[3] = clampedDt;

    ubo.shiftWaveDamp[0] = shiftX;
    ubo.shiftWaveDamp[1] = shiftZ;
    ubo.shiftWaveDamp[2] = 4.2f;   // Wave propagation speed c (m/s), CFL clamped in shader
    ubo.shiftWaveDamp[3] = 1.45f;  // Viscous energy damping

    const uint32_t count =
        std::min(static_cast<uint32_t>(sources.size()), kMaxSources);
    ubo.foamDecayCount[0] = 0.62f;
    ubo.foamDecayCount[1] = static_cast<float>(count);
    if (doReset) ubo.foamDecayCount[2] = 1.0f;
    ubo.foamDecayCount[3] = timeSec;

    for (uint32_t i = 0u; i < count; ++i) {
        const auto& s = sources[i];
        ubo.sourcesPosRadius[i][0] = s.worldX;
        ubo.sourcesPosRadius[i][1] = s.worldZ;
        ubo.sourcesPosRadius[i][2] = std::clamp(s.radius, 0.15f, 8.0f);
        ubo.sourcesPosRadius[i][3] = std::clamp(s.strength, 0.0f, 4.0f);

        ubo.sourcesVelFoam[i][0] = s.velX;
        ubo.sourcesVelFoam[i][1] = s.velZ;
        ubo.sourcesVelFoam[i][2] = std::clamp(s.foamIntensity, 0.0f, 2.5f);
        ubo.sourcesVelFoam[i][3] = std::max(s.minSpeedThreshold, 0.05f);
    }

    outWriteSlot = 1u - currentSlot_;
    currentSlot_ = outWriteSlot;
    return ubo;
}

rhi::Result WaterWakePass::RecordSimulate(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                          rhi::Handle<rhi::Buffer> wakeUbo, uint32_t writeSlot) {
    if (!supported_ || !simPso_.IsValid()) return rhi::Result::Success();

    const uint32_t curr = writeSlot & 1u;
    const uint32_t prev = 1u - curr;

    // RenderGraph manages curr (WriteStorage -> ReadSampled); ensure prev is in ShaderRead on boot
    if (!initialized_[prev]) {
        rhi::BarrierDesc pre{};
        pre.texture = wakeTex_[prev];
        pre.range = {0, 1, 0, 1};
        pre.before = rhi::ResourceState::Undefined;
        pre.after = rhi::ResourceState::ShaderRead;
        cl.ResourceBarriers({&pre, 1});
        initialized_[prev] = true;
    }

    std::array<rhi::BindingItem, 4> items{};
    items[0].binding = 0;
    items[0].buffer = wakeUbo;
    items[0].size = sizeof(WaterWakeSimUniformBlock);
    items[1].binding = 1;
    items[1].textureView = wakeView_[prev];
    items[2].binding = 2;
    items[2].textureView = wakeView_[curr];
    items[3].binding = 3;
    items[3].sampler = clampNearestSampler_;

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::Result r = descCache.AcquireStageSplitSet(
        {simBL_, items, "WaterWakeSimBS"}, {rhi::ShaderStageFlags::Compute, 0, true}, bs);
    if (!r.ok()) return r;

    cl.SetPipeline(simPso_);
    cl.SetBindingSet(0, bs);
    cl.Dispatch((kGridSize + 7u) / 8u, (kGridSize + 7u) / 8u, 1u);
    initialized_[curr] = true;

    return rhi::Result::Success();
}

}  // namespace renderer::passes
