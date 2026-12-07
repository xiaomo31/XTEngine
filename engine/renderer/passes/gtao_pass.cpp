#include "engine/renderer/passes/gtao_pass.h"

#include <array>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

GtaoPass::~GtaoPass() { Shutdown(); }

rhi::Result GtaoPass::Initialize(rhi::Device& device) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    const auto rgba8Sup = device.QueryFormatSupport(rhi::Format::RGBA8Unorm);
    if (!caps.computeShader ||
        !rhi::Has(rgba8Sup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled)) {
        supported_ = false;
        return rhi::Result::Success();
    }

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.debugName = "GtaoClampSampler";
    rhi::Result r = device.CreateSampler(sd, clampSampler_);
    if (!r.ok()) { Shutdown(); return r; }

    const rhi::ShaderLanguage lang = caps.shaderLanguage;
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kGtaoCompSpv), "main", "GtaoCS"},
        gtaoCs_);
    if (!r.ok()) { Shutdown(); return r; }

    std::array<rhi::BindingLayoutItem, 4> gtaoItems{{
        {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({gtaoItems, "GtaoBL"}, gtaoBL_);
    if (!r.ok()) { Shutdown(); return r; }
    std::array<rhi::Handle<rhi::BindingLayout>, 1> gtaoLs{gtaoBL_};
    r = device.CreatePipelineLayout({gtaoLs, 16, "GtaoPL"}, gtaoPL_);
    if (!r.ok()) { Shutdown(); return r; }
    rhi::PipelineDesc gtaoPso{};
    gtaoPso.type = rhi::PipelineType::Compute;
    gtaoPso.computeShader = gtaoCs_;
    gtaoPso.layout = gtaoPL_;
    gtaoPso.debugName = "GtaoPSO";
    r = device.CreatePipeline(gtaoPso, gtaoPipeline_);
    if (!r.ok()) { Shutdown(); return r; }

    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kGtaoBlurCompSpv), "main", "GtaoBlurCS"},
        blurCs_);
    if (!r.ok()) { Shutdown(); return r; }

    std::array<rhi::BindingLayoutItem, 5> blurItems{{
        {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {4, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({blurItems, "GtaoBlurBL"}, blurBL_);
    if (!r.ok()) { Shutdown(); return r; }
    std::array<rhi::Handle<rhi::BindingLayout>, 1> blurLs{blurBL_};
    r = device.CreatePipelineLayout({blurLs, 16, "GtaoBlurPL"}, blurPL_);
    if (!r.ok()) { Shutdown(); return r; }
    rhi::PipelineDesc blurPso{};
    blurPso.type = rhi::PipelineType::Compute;
    blurPso.computeShader = blurCs_;
    blurPso.layout = blurPL_;
    blurPso.debugName = "GtaoBlurPSO";
    r = device.CreatePipeline(blurPso, blurPipeline_);
    if (!r.ok()) { Shutdown(); return r; }

    supported_ = true;
    return rhi::Result::Success();
}

void GtaoPass::Shutdown() {
    if (!device_) return;
    auto destroyH = [this](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(blurPipeline_);
    destroyH(blurPL_);
    destroyH(blurBL_);
    destroyH(blurCs_);

    destroyH(gtaoPipeline_);
    destroyH(gtaoPL_);
    destroyH(gtaoBL_);
    destroyH(gtaoCs_);

    destroyH(clampSampler_);
    supported_ = false;
    device_ = nullptr;
}

rhi::Result GtaoPass::RecordGtao(rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
                                 rhi::Handle<rhi::Buffer> cameraUbo,
                                 rhi::Handle<rhi::TextureView> depthView,
                                 rhi::Handle<rhi::TextureView> outRawGtaoView, uint32_t width,
                                 uint32_t height, float radiusWorld, float intensity,
                                 float bias) const {
    if (!supported_ || !cameraUbo.IsValid() || !depthView.IsValid() || !outRawGtaoView.IsValid()) {
        return rhi::Result::Success();
    }
    std::array<rhi::BindingItem, 4> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].textureView = depthView;
    items[2].binding = 2;
    items[2].sampler = clampSampler_;
    items[3].binding = 3;
    items[3].textureView = outRawGtaoView;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {gtaoBL_, items, "GtaoSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    const float pc[4] = {radiusWorld, intensity, bias, 0.0f};
    cmd.SetPipeline(gtaoPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

rhi::Result GtaoPass::RecordBlurAndComposite(
    rhi::CommandList& cmd, rhi::DescriptorCache& descriptorCache,
    rhi::Handle<rhi::TextureView> rawGtaoView, rhi::Handle<rhi::TextureView> baseShadowAoView,
    rhi::Handle<rhi::TextureView> depthView, rhi::Handle<rhi::TextureView> outCombinedView,
    uint32_t width, uint32_t height, float gtaoStrength, bool baseShadowValid) const {
    if (!supported_ || !rawGtaoView.IsValid() || !baseShadowAoView.IsValid() ||
        !depthView.IsValid() || !outCombinedView.IsValid()) {
        return rhi::Result::Success();
    }
    std::array<rhi::BindingItem, 5> items{};
    items[0].binding = 0;
    items[0].textureView = rawGtaoView;
    items[1].binding = 1;
    items[1].textureView = baseShadowAoView;
    items[2].binding = 2;
    items[2].textureView = depthView;
    items[3].binding = 3;
    items[3].sampler = clampSampler_;
    items[4].binding = 4;
    items[4].textureView = outCombinedView;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {blurBL_, items, "GtaoBlurSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    const float pc[4] = {gtaoStrength, baseShadowValid ? 1.0f : 0.0f, 0.0f, 0.0f};
    cmd.SetPipeline(blurPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.SetPushConstants(0, std::as_bytes(std::span(pc)));
    cmd.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
