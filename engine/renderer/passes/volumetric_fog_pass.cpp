#include "engine/renderer/passes/volumetric_fog_pass.h"

#include <array>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

VolumetricFogPass::~VolumetricFogPass() { Shutdown(); }

rhi::Result VolumetricFogPass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const auto& caps = device.GetCaps();
    if (!caps.computeShader || caps.maxTexture3DDimension < kGridX) {
        return rhi::Result::Success();
    }

    const auto lang = caps.shaderLanguage;

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Linear;
    sd.magFilter = rhi::Filter::Linear;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.addressW = rhi::AddressMode::ClampToEdge;
    sd.debugName = "VolumetricLinearClampSampler";
    rhi::Result r = device.CreateSampler(sd, linearClampSampler_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    // 1. 创建双份乒乓 3D 散射/消光体积（96x54x48 RGBA16Float）与 1 份积分查找体积
    rhi::TextureDesc volDesc{};
    volDesc.type = rhi::TextureType::Texture3D;
    volDesc.format = rhi::Format::RGBA16Float;
    volDesc.extent = {kGridX, kGridY, kGridZ};
    volDesc.mipLevels = 1;
    volDesc.arrayLayers = 1;
    volDesc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    volDesc.memory = rhi::MemoryType::GpuOnly;

    for (uint32_t i = 0; i < 2; ++i) {
        volDesc.debugName = (i == 0) ? "VolumetricScatter3D_A" : "VolumetricScatter3D_B";
        r = device.CreateTexture(volDesc, scatterVol_[i].texture);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::TextureViewDesc tvd{};
        tvd.texture = scatterVol_[i].texture;
        tvd.viewType = rhi::TextureViewType::Texture3D;
        tvd.format = rhi::Format::RGBA16Float;
        tvd.aspect = rhi::TextureAspect::All;
        tvd.debugName = (i == 0) ? "VolumetricScatter3DView_A" : "VolumetricScatter3DView_B";
        r = device.CreateTextureView(tvd, scatterVol_[i].view);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        scatterVol_[i].initializedOnce = false;
    }

    volDesc.debugName = "VolumetricIntegrated3D";
    r = device.CreateTexture(volDesc, integratedVol_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }
    rhi::TextureViewDesc itvd{};
    itvd.texture = integratedVol_;
    itvd.viewType = rhi::TextureViewType::Texture3D;
    itvd.format = rhi::Format::RGBA16Float;
    itvd.aspect = rhi::TextureAspect::All;
    itvd.debugName = "VolumetricIntegrated3DView";
    r = device.CreateTextureView(itvd, integratedVolView_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    // 2. 创建回退缓冲/纹理（允许在无 CSM 或无 Clustered 光源模式下独立运行体积雾）
    {
        std::array<float, 96> zeroUbo{};
        rhi::BufferDesc cbd{};
        cbd.size = sizeof(zeroUbo);
        cbd.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
        cbd.memory = rhi::MemoryType::GpuOnly;
        cbd.debugName = "VolumetricFallbackCsmUBO";
        r = device.CreateBuffer(cbd, fallbackCsmUbo_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        r = device.GetUploadManager()->UploadBuffer({fallbackCsmUbo_, 0, sizeof(zeroUbo)},
                                                    std::as_bytes(std::span(zeroUbo)));
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<float, 16> zeroLight{};
        rhi::BufferDesc lbd{};
        lbd.size = sizeof(zeroLight);
        lbd.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst;
        lbd.memory = rhi::MemoryType::GpuOnly;
        lbd.debugName = "VolumetricFallbackLightSSBO";
        r = device.CreateBuffer(lbd, fallbackLightBuf_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        r = device.GetUploadManager()->UploadBuffer({fallbackLightBuf_, 0, sizeof(zeroLight)},
                                                    std::as_bytes(std::span(zeroLight)));
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        const uint8_t whitePx[4] = {255u, 255u, 255u, 255u};
        rhi::TextureDesc ftd{};
        ftd.type = rhi::TextureType::Texture2D;
        ftd.format = rhi::Format::RGBA8Unorm;
        ftd.extent = {1, 1, 1};
        ftd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        ftd.debugName = "VolumetricFallbackShadow2D";
        r = device.CreateTexture(ftd, fallbackDepth2D_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        r = device.CreateTextureView(
            {fallbackDepth2D_, rhi::TextureViewType::Texture2D, rhi::Format::RGBA8Unorm},
            fallbackDepth2DView_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::UploadTextureDesc ut{};
        ut.texture = fallbackDepth2D_;
        ut.extent = {1, 1, 1};
        ut.data = whitePx;
        ut.dataSize = sizeof(whitePx);
        r = device.GetUploadManager()->UploadTexture(ut);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 3. Pass 1A: VolumetricInject (CSM / 无光追通用管线)
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kVolumetricInjectCsmCompSpv), "main",
             "VolumetricInjectCsmCS"},
            injectCsmCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 12> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {7, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {8, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {9, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {10, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {11, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "VolumetricInjectCsmBL"}, injectCsmBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{injectCsmBL_};
        r = device.CreatePipelineLayout({ls, 0, "VolumetricInjectCsmPL"}, injectCsmPL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = injectCsmCs_;
        pso.layout = injectCsmPL_;
        pso.debugName = "VolumetricInjectCsmPSO";
        r = device.CreatePipeline(pso, injectCsmPipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 4. Pass 1B: VolumetricInject (RayQuery TLAS 实时光束管线，按 Caps.rayQuery 启用)
    if (caps.rayQuery) {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kVolumetricInjectRtCompSpv), "main",
             "VolumetricInjectRtCS"},
            injectRtCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 11> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {7, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {8, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {9, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {10, rhi::BindingType::AccelerationStructure, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
        }};
        r = device.CreateBindingLayout({items, "VolumetricInjectRtBL"}, injectRtBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{injectRtBL_};
        r = device.CreatePipelineLayout({ls, 0, "VolumetricInjectRtPL"}, injectRtPL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = injectRtCs_;
        pso.layout = injectRtPL_;
        pso.debugName = "VolumetricInjectRtPSO";
        r = device.CreatePipeline(pso, injectRtPipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rtInjectSupported_ = true;
    }

    // 5. Pass 2: VolumetricIntegrate
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kVolumetricIntegrateCompSpv), "main",
             "VolumetricIntegrateCS"},
            integrateCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 5> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "VolumetricIntegrateBL"}, integrateBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{integrateBL_};
        r = device.CreatePipelineLayout({ls, 0, "VolumetricIntegratePL"}, integratePL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = integrateCs_;
        pso.layout = integratePL_;
        pso.debugName = "VolumetricIntegratePSO";
        r = device.CreatePipeline(pso, integratePipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    // 6. Pass 3: VolumetricApply
    {
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, lang,
             compiled_shaders::SpvBytes(compiled_shaders::kVolumetricApplyCompSpv), "main",
             "VolumetricApplyCS"},
            applyCs_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }

        std::array<rhi::BindingLayoutItem, 7> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "VolumetricApplyBL"}, applyBL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        std::array<rhi::Handle<rhi::BindingLayout>, 1> ls{applyBL_};
        r = device.CreatePipelineLayout({ls, 16, "VolumetricApplyPL"}, applyPL_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
        rhi::PipelineDesc pso{};
        pso.type = rhi::PipelineType::Compute;
        pso.computeShader = applyCs_;
        pso.layout = applyPL_;
        pso.debugName = "VolumetricApplyPSO";
        r = device.CreatePipeline(pso, applyPipeline_);
        if (!r.ok()) {
            Shutdown();
            return r;
        }
    }

    supported_ = true;
    return rhi::Result::Success();
}

void VolumetricFogPass::Shutdown() {
    if (!device_) return;
    auto destroy = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroy(applyPipeline_);
    destroy(applyPL_);
    destroy(applyBL_);
    destroy(applyCs_);
    destroy(integratePipeline_);
    destroy(integratePL_);
    destroy(integrateBL_);
    destroy(integrateCs_);
    destroy(injectRtPipeline_);
    destroy(injectRtPL_);
    destroy(injectRtBL_);
    destroy(injectRtCs_);
    destroy(injectCsmPipeline_);
    destroy(injectCsmPL_);
    destroy(injectCsmBL_);
    destroy(injectCsmCs_);
    destroy(fallbackDepth2DView_);
    destroy(fallbackDepth2D_);
    destroy(fallbackLightBuf_);
    destroy(fallbackCsmUbo_);
    destroy(integratedVolView_);
    destroy(integratedVol_);
    for (auto& s : scatterVol_) {
        destroy(s.view);
        destroy(s.texture);
        s.initializedOnce = false;
    }
    destroy(linearClampSampler_);
    rtInjectSupported_ = false;
    supported_ = false;
    device_ = nullptr;
}

rhi::Result VolumetricFogPass::RecordInject(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::Buffer> cameraUbo, rhi::Handle<rhi::Buffer> fogUbo,
    rhi::Handle<rhi::Buffer> csmUbo, rhi::Handle<rhi::Buffer> clusterLightBuf, uint32_t prevSlot,
    uint32_t currSlot, bool historyValid,
    const std::array<rhi::Handle<rhi::TextureView>, 3>& csmCascadeViews,
    rhi::Handle<rhi::AccelerationStructure> sceneTlas, bool useRayQuery,
    rhi::Handle<rhi::TextureView> localShadowAtlasView,
    rhi::Handle<rhi::Buffer> localShadowUbo) const {
    if (!supported_) return rhi::Result::Success();

    const bool runRt = useRayQuery && rtInjectSupported_ && sceneTlas.IsValid();
    const rhi::Handle<rhi::Buffer> activeCsmUbo = csmUbo.IsValid() ? csmUbo : fallbackCsmUbo_;
    const rhi::Handle<rhi::Buffer> activeLights =
        clusterLightBuf.IsValid() ? clusterLightBuf : fallbackLightBuf_;
    // 始终绑定另一槽位作只读采样（避免同帧同纹理既作 Sampled 又作 Storage 的布局冲突）
    (void)historyValid;
    const rhi::Handle<rhi::TextureView> prevView = scatterVol_[prevSlot & 1u].view;
    const rhi::Handle<rhi::TextureView> c0 =
        csmCascadeViews[0].IsValid() ? csmCascadeViews[0] : fallbackDepth2DView_;
    const rhi::Handle<rhi::TextureView> c1 =
        csmCascadeViews[1].IsValid() ? csmCascadeViews[1] : fallbackDepth2DView_;
    const rhi::Handle<rhi::TextureView> c2 =
        csmCascadeViews[2].IsValid() ? csmCascadeViews[2] : fallbackDepth2DView_;

    rhi::Handle<rhi::BindingSet> set{};
    if (runRt) {
        std::array<rhi::BindingItem, 11> items{};
        items[0].binding = 0;
        items[0].buffer = cameraUbo;
        items[1].binding = 1;
        items[1].buffer = fogUbo;
        items[2].binding = 2;
        items[2].buffer = activeCsmUbo;
        items[3].binding = 3;
        items[3].buffer = activeLights;
        items[4].binding = 4;
        items[4].textureView = prevView;
        items[5].binding = 5;
        items[5].textureView = c0;
        items[6].binding = 6;
        items[6].textureView = c1;
        items[7].binding = 7;
        items[7].textureView = c2;
        items[8].binding = 8;
        items[8].sampler = linearClampSampler_;
        items[9].binding = 9;
        items[9].textureView = scatterVol_[currSlot & 1u].view;
        items[10].binding = 10;
        items[10].accelerationStructure = sceneTlas;

        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {injectRtBL_, items, "VolumetricInjectRtSet"}, {rhi::ShaderStageFlags::Compute, 0, true},
            set);
        if (!r.ok()) return r;
        cmd.SetPipeline(injectRtPipeline_);
    } else {
        const rhi::Handle<rhi::TextureView> activeLocalAtlas =
            localShadowAtlasView.IsValid() ? localShadowAtlasView : fallbackDepth2DView_;
        const rhi::Handle<rhi::Buffer> activeLocalUbo =
            localShadowUbo.IsValid() ? localShadowUbo : fallbackCsmUbo_;
        std::array<rhi::BindingItem, 12> items{};
        items[0].binding = 0;
        items[0].buffer = cameraUbo;
        items[1].binding = 1;
        items[1].buffer = fogUbo;
        items[2].binding = 2;
        items[2].buffer = activeCsmUbo;
        items[3].binding = 3;
        items[3].buffer = activeLights;
        items[4].binding = 4;
        items[4].textureView = prevView;
        items[5].binding = 5;
        items[5].textureView = c0;
        items[6].binding = 6;
        items[6].textureView = c1;
        items[7].binding = 7;
        items[7].textureView = c2;
        items[8].binding = 8;
        items[8].sampler = linearClampSampler_;
        items[9].binding = 9;
        items[9].textureView = scatterVol_[currSlot & 1u].view;
        items[10].binding = 10;
        items[10].textureView = activeLocalAtlas;
        items[11].binding = 11;
        items[11].buffer = activeLocalUbo;

        rhi::Result r = descriptorCache.AcquireStageSplitSet(
            {injectCsmBL_, items, "VolumetricInjectCsmSet"},
            {rhi::ShaderStageFlags::Compute, 0, true}, set);
        if (!r.ok()) return r;
        cmd.SetPipeline(injectCsmPipeline_);
    }

    cmd.SetBindingSet(0, set);
    cmd.Dispatch((kGridX + 3u) / 4u, (kGridY + 3u) / 4u, (kGridZ + 3u) / 4u);
    return rhi::Result::Success();
}

rhi::Result VolumetricFogPass::RecordIntegrate(rhi::CommandList& cmd,
                                               rhi::DescriptorCache& descriptorCache,
                                               rhi::Handle<rhi::Buffer> cameraUbo,
                                               rhi::Handle<rhi::Buffer> fogUbo,
                                               uint32_t currSlot) const {
    if (!supported_) return rhi::Result::Success();

    std::array<rhi::BindingItem, 5> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = fogUbo;
    items[2].binding = 2;
    items[2].textureView = scatterVol_[currSlot & 1u].view;
    items[3].binding = 3;
    items[3].sampler = linearClampSampler_;
    items[4].binding = 4;
    items[4].textureView = integratedVolView_;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {integrateBL_, items, "VolumetricIntegrateSet"}, {rhi::ShaderStageFlags::Compute, 0, true},
        set);
    if (!r.ok()) return r;

    cmd.SetPipeline(integratePipeline_);
    cmd.SetBindingSet(0, set);
    cmd.Dispatch((kGridX + 7u) / 8u, (kGridY + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result VolumetricFogPass::RecordApply(rhi::CommandList& cmd,
                                           rhi::DescriptorCache& descriptorCache,
                                           rhi::Handle<rhi::Buffer> cameraUbo,
                                           rhi::Handle<rhi::Buffer> fogUbo,
                                           rhi::Handle<rhi::TextureView> litHdrView,
                                           rhi::Handle<rhi::TextureView> depthView,
                                           rhi::Handle<rhi::TextureView> outHdrView, uint32_t width,
                                           uint32_t height, float strength,
                                           bool debugVolumetricOnly) const {
    if (!supported_) return rhi::Result::Success();

    std::array<rhi::BindingItem, 7> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = fogUbo;
    items[2].binding = 2;
    items[2].textureView = litHdrView;
    items[3].binding = 3;
    items[3].textureView = depthView;
    items[4].binding = 4;
    items[4].textureView = integratedVolView_;
    items[5].binding = 5;
    items[5].sampler = linearClampSampler_;
    items[6].binding = 6;
    items[6].textureView = outHdrView;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {applyBL_, items, "VolumetricApplySet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    const float pc[4] = {strength, debugVolumetricOnly ? 1.0f : 0.0f, 0.0f, 0.0f};
    cmd.SetPipeline(applyPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
