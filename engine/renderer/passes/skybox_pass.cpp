#include "engine/renderer/passes/skybox_pass.h"

#include <array>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

SkyboxPass::~SkyboxPass() { Shutdown(); }

rhi::Result SkyboxPass::Initialize(rhi::Device& device, rhi::Format hdrFormat,
                                   rhi::Format depthFormat) {
    Shutdown();
    device_ = &device;

    const rhi::ShaderLanguage lang = device.GetCaps().shaderLanguage;
    rhi::Result r = device.CreateShader(
        {rhi::ShaderStage::Vertex, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kSkyboxVertSpv), "main", "SkyboxVS"},
        vs_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kSkyboxFragSpv), "main", "SkyboxFS"},
        fs_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::BindingLayoutItem, 5> items{{
        {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {2, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {3, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
    }};
    r = device.CreateBindingLayout({items, "SkyboxSet0BL"}, bl_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::Handle<rhi::BindingLayout>, 1> layouts{bl_};
    r = device.CreatePipelineLayout({layouts, 16, "SkyboxPL"}, pl_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }

    std::array<rhi::Format, 1> hdrFormats{hdrFormat};
    rhi::PipelineDesc pso{};
    pso.type = rhi::PipelineType::Graphics;
    pso.vertexShader = vs_;
    pso.fragmentShader = fs_;
    pso.layout = pl_;
    pso.rasterizer.cullMode = rhi::CullMode::None;
    pso.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
    pso.depthStencil.depthTest = true;
    pso.depthStencil.depthWrite = false;
    pso.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
    pso.renderTargetFormats = hdrFormats;
    pso.depthFormat = depthFormat;
    pso.debugName = "SkyboxHdrPSO";
    r = device.CreatePipeline(pso, pipeline_);
    if (!r.ok()) {
        Shutdown();
        return r;
    }
    return rhi::Result::Success();
}

void SkyboxPass::Shutdown() {
    if (!device_) return;
    auto destroyH = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(pipeline_);
    destroyH(pl_);
    destroyH(bl_);
    destroyH(fs_);
    destroyH(vs_);
    device_ = nullptr;
}

rhi::Result SkyboxPass::Record(rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
                               rhi::Handle<rhi::Buffer> cameraUbo,
                               rhi::Handle<rhi::TextureView> skyEnvView,
                               rhi::Handle<rhi::Sampler> skySampler, bool useEnvTex, float exposure,
                               float sunIntensity, bool useAtmosphereLut,
                               rhi::Handle<rhi::TextureView> transmittanceView,
                               rhi::Handle<rhi::TextureView> volCloudsView,
                               float cloudBlend) const {
    if (!pipeline_.IsValid()) return rhi::Result::Success();

    const rhi::Handle<rhi::TextureView> transV =
        transmittanceView.IsValid() ? transmittanceView : skyEnvView;
    const rhi::Handle<rhi::TextureView> cloudV =
        volCloudsView.IsValid() ? volCloudsView : skyEnvView;

    std::array<rhi::BindingItem, 5> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].textureView = skyEnvView;
    items[2].binding = 2;
    items[2].sampler = skySampler;
    items[3].binding = 3;
    items[3].textureView = transV;
    items[4].binding = 4;
    items[4].textureView = cloudV;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {bl_, items, "SkyboxSet0"}, {rhi::ShaderStageFlags::Fragment, 0, true}, set);
    if (!r.ok()) return r;

    const float skyMode = useAtmosphereLut ? 2.0f : (useEnvTex ? 1.0f : 0.0f);
    const float activeCloudBlend = volCloudsView.IsValid() ? cloudBlend : 0.0f;
    const float pc[4] = {exposure, skyMode, sunIntensity, activeCloudBlend};
    cmd.SetPipeline(pipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Draw(3, 1, 0, 0);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
