#include "engine/renderer/passes/restir_di_pass.h"

#include <algorithm>
#include <array>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

RestirDiPass::~RestirDiPass() { Shutdown(); }

rhi::Result RestirDiPass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const auto& caps = device.GetCaps();
    const auto rgba16Sup = device.QueryFormatSupport(rhi::Format::RGBA16Float);
    if (!caps.computeShader || !caps.rayQuery ||
        !rhi::Has(rgba16Sup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled)) {
        // ENG-C-20: Non-RayQuery adapters degrade cleanly to Clustered Forward+ + Shadow Atlas
        return rhi::Result::Success();
    }

    const auto lang = caps.shaderLanguage;

    rhi::SamplerDesc psd{};
    psd.minFilter = rhi::Filter::Nearest;
    psd.magFilter = rhi::Filter::Nearest;
    psd.mipFilter = rhi::Filter::Nearest;
    psd.addressU = rhi::AddressMode::ClampToEdge;
    psd.addressV = rhi::AddressMode::ClampToEdge;
    psd.debugName = "RestirPointClampSampler";
    rhi::Result r = device.CreateSampler(psd, pointSampler_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    // 1. RestirInitialPass (8-candidate stratified RIS + initial RayQuery visibility)
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kRestirDiInitialCompSpv), "main",
             "RestirDiInitialCS"},
            initialCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::BindingLayoutItem, 7> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::AccelerationStructure, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
        }};
        r = device.CreateBindingLayout({items, "RestirDiInitialBL"}, initialBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{initialBL_};
        r = device.CreatePipelineLayout({ls, 16, "RestirDiInitialPL"}, initialPL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = initialCs_;
        pso.layout = initialPL_;
        pso.debugName = "RestirDiInitialPSO";
        r = device.CreatePipeline(pso, initialPipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 2. RestirTemporalSpatialPass (Temporal M<=20 reprojection + 4-tap spatial reuse)
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kRestirDiReuseCompSpv), "main",
             "RestirDiReuseCS"},
            reuseCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::BindingLayoutItem, 11> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {7, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {8, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {9, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {10, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "RestirDiReuseBL"}, reuseBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{reuseBL_};
        r = device.CreatePipelineLayout({ls, 16, "RestirDiReusePL"}, reusePL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = reuseCs_;
        pso.layout = reusePL_;
        pso.debugName = "RestirDiReusePSO";
        r = device.CreatePipeline(pso, reusePipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 3. RestirResolvePass (Full-res bilateral pick + IGN soft-shadow RayQuery + HDR composite / RESTIR view)
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kRestirDiResolveCompSpv), "main",
             "RestirDiResolveCS"},
            resolveCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::BindingLayoutItem, 9> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {7, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {8, rhi::BindingType::AccelerationStructure, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
        }};
        r = device.CreateBindingLayout({items, "RestirDiResolveBL"}, resolveBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{resolveBL_};
        r = device.CreatePipelineLayout({ls, 32, "RestirDiResolvePL"}, resolvePL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = resolveCs_;
        pso.layout = resolvePL_;
        pso.debugName = "RestirDiResolvePSO";
        r = device.CreatePipeline(pso, resolvePipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    supported_ = true;
    return rhi::Result::Success();
}

void RestirDiPass::DestroyTargets() {
    if (!device_) return;
    if (initialReservoirBuf_.IsValid()) {
        device_->Destroy(initialReservoirBuf_);
        initialReservoirBuf_ = {};
    }
    for (uint32_t i = 0u; i < 2u; ++i) {
        if (historyReservoirBuf_[i].IsValid()) {
            device_->Destroy(historyReservoirBuf_[i]);
            historyReservoirBuf_[i] = {};
        }
        if (geoHistory_[i].view.IsValid()) {
            device_->Destroy(geoHistory_[i].view);
            geoHistory_[i].view = {};
        }
        if (geoHistory_[i].texture.IsValid()) {
            device_->Destroy(geoHistory_[i].texture);
            geoHistory_[i].texture = {};
        }
        geoHistory_[i].initializedOnce = false;
    }
    halfW_ = 0u;
    halfH_ = 0u;
    reservoirBufferBytes_ = 0u;
}

void RestirDiPass::Shutdown() {
    DestroyTargets();
    if (device_) {
        if (resolvePipeline_.IsValid()) device_->Destroy(resolvePipeline_);
        if (resolvePL_.IsValid()) device_->Destroy(resolvePL_);
        if (resolveBL_.IsValid()) device_->Destroy(resolveBL_);
        if (resolveCs_.IsValid()) device_->Destroy(resolveCs_);
        if (reusePipeline_.IsValid()) device_->Destroy(reusePipeline_);
        if (reusePL_.IsValid()) device_->Destroy(reusePL_);
        if (reuseBL_.IsValid()) device_->Destroy(reuseBL_);
        if (reuseCs_.IsValid()) device_->Destroy(reuseCs_);
        if (initialPipeline_.IsValid()) device_->Destroy(initialPipeline_);
        if (initialPL_.IsValid()) device_->Destroy(initialPL_);
        if (initialBL_.IsValid()) device_->Destroy(initialBL_);
        if (initialCs_.IsValid()) device_->Destroy(initialCs_);
        if (pointSampler_.IsValid()) device_->Destroy(pointSampler_);
    }
    resolvePipeline_ = {};
    resolvePL_ = {};
    resolveBL_ = {};
    resolveCs_ = {};
    reusePipeline_ = {};
    reusePL_ = {};
    reuseBL_ = {};
    reuseCs_ = {};
    initialPipeline_ = {};
    initialPL_ = {};
    initialBL_ = {};
    initialCs_ = {};
    pointSampler_ = {};
    supported_ = false;
    device_ = nullptr;
}

rhi::Result RestirDiPass::EnsureTargets(uint32_t fullWidth, uint32_t fullHeight, bool& outResized) {
    outResized = false;
    if (!supported_ || !device_) return rhi::Result::Success();

    const uint32_t hw = std::max(1u, (fullWidth + 1u) / 2u);
    const uint32_t hh = std::max(1u, (fullHeight + 1u) / 2u);
    if (hw == halfW_ && hh == halfH_ && initialReservoirBuf_.IsValid()) {
        return rhi::Result::Success();
    }

    DestroyTargets();
    halfW_ = hw;
    halfH_ = hh;
    reservoirBufferBytes_ = static_cast<uint64_t>(hw) * static_cast<uint64_t>(hh) *
                            sizeof(RestirReservoirGpu);

    rhi::BufferDesc bd{};
    bd.size = reservoirBufferBytes_;
    bd.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst;
    bd.memory = rhi::MemoryType::GpuOnly;
    bd.debugName = "RestirInitialReservoirBuf";
    rhi::Result r = device_->CreateBuffer(bd, initialReservoirBuf_);
    if (!r.ok()) {
        DestroyTargets();
        return r;
    }

    for (uint32_t i = 0u; i < 2u; ++i) {
        bd.debugName = (i == 0u) ? "RestirHistoryReservoirBuf0" : "RestirHistoryReservoirBuf1";
        r = device_->CreateBuffer(bd, historyReservoirBuf_[i]);
        if (!r.ok()) {
            DestroyTargets();
            return r;
        }

        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.extent = {hw, hh, 1u};
        td.format = rhi::Format::RGBA16Float;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = (i == 0u) ? "RestirGeoHistory0" : "RestirGeoHistory1";
        r = device_->CreateTexture(td, geoHistory_[i].texture);
        if (!r.ok()) {
            DestroyTargets();
            return r;
        }
        r = device_->CreateTextureView(
            {geoHistory_[i].texture, rhi::TextureViewType::Texture2D, rhi::Format::RGBA16Float},
            geoHistory_[i].view);
        if (!r.ok()) {
            DestroyTargets();
            return r;
        }
        geoHistory_[i].initializedOnce = false;
    }

    outResized = true;
    return rhi::Result::Success();
}

rhi::Result RestirDiPass::RecordInitial(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> clusterLightBuf,
    uint64_t clusterLightBufBytes, rhi::Handle<rhi::TextureView> depthView,
    rhi::Handle<rhi::TextureView> surfaceView,
    rhi::Handle<rhi::AccelerationStructure> sceneTlas, uint32_t lightCount,
    uint32_t frameIndex) const {
    if (!supported_ || !initialReservoirBuf_.IsValid() || !sceneTlas.IsValid()) {
        return rhi::Result::Success();
    }

    std::array<rhi::BindingItem, 7> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = clusterLightBuf;
    items[1].size = clusterLightBufBytes;
    items[2].binding = 2;
    items[2].textureView = depthView;
    items[3].binding = 3;
    items[3].textureView = surfaceView;
    items[4].binding = 4;
    items[4].sampler = pointSampler_;
    items[5].binding = 5;
    items[5].buffer = initialReservoirBuf_;
    items[5].size = reservoirBufferBytes_;
    items[6].binding = 6;
    items[6].accelerationStructure = sceneTlas;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {initialBL_, items, "RestirDiInitialSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    cmd.SetPipeline(initialPipeline_);
    cmd.SetBindingSet(0, set);
    const uint32_t pc[4] = {halfW_, halfH_, std::min(lightCount, kMaxLights), frameIndex};
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((halfW_ + 7u) / 8u, (halfH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result RestirDiPass::RecordTemporalSpatial(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> clusterLightBuf,
    uint64_t clusterLightBufBytes, rhi::Handle<rhi::TextureView> depthView,
    rhi::Handle<rhi::TextureView> surfaceView, rhi::Handle<rhi::TextureView> velocityView,
    rhi::Handle<rhi::TextureView> fallbackZeroView, uint32_t prevSlot, uint32_t currSlot,
    bool historyValid, uint32_t lightCount, uint32_t frameIndex) const {
    if (!supported_ || !initialReservoirBuf_.IsValid()) return rhi::Result::Success();

    const uint32_t pIdx = prevSlot & 1u;
    const uint32_t cIdx = currSlot & 1u;
    const bool useVelocity = velocityView.IsValid();
    const rhi::Handle<rhi::TextureView> velBind = useVelocity ? velocityView : fallbackZeroView;
    const rhi::Handle<rhi::TextureView> prevGeoBind =
        historyValid ? geoHistory_[pIdx].view : fallbackZeroView;

    std::array<rhi::BindingItem, 11> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = clusterLightBuf;
    items[1].size = clusterLightBufBytes;
    items[2].binding = 2;
    items[2].buffer = initialReservoirBuf_;
    items[2].size = reservoirBufferBytes_;
    items[3].binding = 3;
    items[3].buffer = historyReservoirBuf_[pIdx];
    items[3].size = reservoirBufferBytes_;
    items[4].binding = 4;
    items[4].buffer = historyReservoirBuf_[cIdx];
    items[4].size = reservoirBufferBytes_;
    items[5].binding = 5;
    items[5].textureView = depthView;
    items[6].binding = 6;
    items[6].textureView = surfaceView;
    items[7].binding = 7;
    items[7].textureView = velBind;
    items[8].binding = 8;
    items[8].textureView = prevGeoBind;
    items[9].binding = 9;
    items[9].sampler = pointSampler_;
    items[10].binding = 10;
    items[10].textureView = geoHistory_[cIdx].view;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {reuseBL_, items, "RestirDiReuseSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    cmd.SetPipeline(reusePipeline_);
    cmd.SetBindingSet(0, set);
    const uint32_t flags = (historyValid ? 1u : 0u) | (useVelocity ? 2u : 0u) |
                           ((frameIndex & 0xFFFFu) << 16u);
    const uint32_t pc[4] = {halfW_, halfH_, std::min(lightCount, kMaxLights), flags};
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((halfW_ + 7u) / 8u, (halfH_ + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result RestirDiPass::RecordResolve(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> clusterLightBuf,
    uint64_t clusterLightBufBytes, rhi::Handle<rhi::TextureView> litHdrView,
    rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> surfaceView,
    rhi::Handle<rhi::TextureView> outHdrView,
    rhi::Handle<rhi::AccelerationStructure> sceneTlas, uint32_t currSlot, uint32_t fullWidth,
    uint32_t fullHeight, uint32_t lightCount, uint32_t frameIndex, float intensity,
    uint32_t debugMode, float softDiskScale, float maxFirefly) const {
    if (!supported_ || !initialReservoirBuf_.IsValid() || !sceneTlas.IsValid()) {
        return rhi::Result::Success();
    }

    const uint32_t cIdx = currSlot & 1u;
    std::array<rhi::BindingItem, 9> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = clusterLightBuf;
    items[1].size = clusterLightBufBytes;
    items[2].binding = 2;
    items[2].buffer = historyReservoirBuf_[cIdx];
    items[2].size = reservoirBufferBytes_;
    items[3].binding = 3;
    items[3].textureView = litHdrView;
    items[4].binding = 4;
    items[4].textureView = depthView;
    items[5].binding = 5;
    items[5].textureView = surfaceView;
    items[6].binding = 6;
    items[6].sampler = pointSampler_;
    items[7].binding = 7;
    items[7].textureView = outHdrView;
    items[8].binding = 8;
    items[8].accelerationStructure = sceneTlas;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {resolveBL_, items, "RestirDiResolveSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    cmd.SetPipeline(resolvePipeline_);
    cmd.SetBindingSet(0, set);
    struct ResolvePC {
        uint32_t halfWidth;
        uint32_t halfHeight;
        uint32_t lightCount;
        uint32_t frameIndex;
        float intensity;
        uint32_t debugMode;
        float softDiskScale;
        float maxFirefly;
    };
    static_assert(sizeof(ResolvePC) == 32);
    const ResolvePC pc{halfW_,
                       halfH_,
                       std::min(lightCount, kMaxLights),
                       frameIndex,
                       std::clamp(intensity, 0.0f, 4.0f),
                       debugMode,
                       std::clamp(softDiskScale, 0.005f, 0.15f),
                       std::clamp(maxFirefly, 1.0f, 128.0f)};
    cmd.SetPushConstants(0, std::as_bytes(std::span(&pc, 1)));
    cmd.Dispatch((fullWidth + 7u) / 8u, (fullHeight + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
