#include "engine/renderer/passes/visbuffer_pass.h"
#include "engine/renderer/generated/compiled_shaders.h"

#include <array>

namespace renderer::passes {

VisibilityBufferPass::~VisibilityBufferPass() { Shutdown(); }

rhi::Result VisibilityBufferPass::Initialize(rhi::Device& device,
                                             rhi::Handle<rhi::BindingLayout> frameSet0Layout,
                                             rhi::Handle<rhi::BindingLayout> bindlessFragLayout,
                                             rhi::Format depthFormat) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    const auto visSup = device.QueryFormatSupport(rhi::Format::RG32Uint);
    const auto hdrSup = device.QueryFormatSupport(rhi::Format::RGBA16Float);
    const auto depthSup = device.QueryFormatSupport(depthFormat);

    const bool ok =
        caps.computeShader && caps.bindless && frameSet0Layout.IsValid() &&
        bindlessFragLayout.IsValid() &&
        (caps.maxBindingSets == rhi::kUnlimited || caps.maxBindingSets >= 2u) &&
        rhi::Has(visSup, rhi::FormatSupport::ColorAttachment | rhi::FormatSupport::Sampled) &&
        rhi::Has(hdrSup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled) &&
        rhi::Has(depthSup, rhi::FormatSupport::DepthStencil | rhi::FormatSupport::Sampled);
    if (!ok) {
        return rhi::Result::Success();
    }

    const rhi::ShaderLanguage lang = caps.shaderLanguage;
    rhi::Result r = device.CreateShader(
        {rhi::ShaderStage::Vertex, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kVisBufferWriteVertSpv), "main",
         "VisBufferWriteVS"},
        writeVs_);
    if (!r.ok()) return r;

    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kVisBufferWriteFragSpv), "main",
         "VisBufferWriteFS"},
        writeFs_);
    if (!r.ok()) return r;

    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kVisBufferWriteAlphaMaskFragSpv), "main",
         "VisBufferWriteAlphaMaskFS"},
        writeAlphaMaskFs_);
    if (!r.ok()) return r;

    // 1. Visibility Buffer Write Pipelines (RG32Uint Color + D32Float Depth)
    std::array<rhi::Handle<rhi::BindingLayout>, 1> opaqueLayouts{frameSet0Layout};
    r = device.CreatePipelineLayout({opaqueLayouts, 0, "VisBufferWriteOpaquePL"}, writeOpaquePL_);
    if (!r.ok()) return r;

    std::array<rhi::Handle<rhi::BindingLayout>, 2> alphaLayouts{frameSet0Layout,
                                                                bindlessFragLayout};
    r = device.CreatePipelineLayout({alphaLayouts, 0, "VisBufferWriteAlphaMaskPL"},
                                    writeAlphaMaskPL_);
    if (!r.ok()) return r;

    std::array<rhi::VertexBinding, 1> vbs{{{0, 48, false, 1}}};
    std::array<rhi::VertexAttribute, 4> vas{{
        {0, 0, rhi::Format::RGB32Float, 0},
        {1, 0, rhi::Format::RGB32Float, 12},
        {2, 0, rhi::Format::RG32Float, 24},
        {3, 0, rhi::Format::RGBA32Float, 32},
    }};
    std::array<rhi::Format, 1> visColorFmts{rhi::Format::RG32Uint};

    rhi::PipelineDesc wp{};
    wp.type = rhi::PipelineType::Graphics;
    wp.vertexShader = writeVs_;
    wp.fragmentShader = writeFs_;
    wp.layout = writeOpaquePL_;
    wp.vertexInput = {vbs, vas};
    wp.rasterizer.cullMode = rhi::CullMode::Back;
    wp.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
    wp.depthStencil.depthTest = true;
    wp.depthStencil.depthWrite = true;
    wp.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
    wp.renderTargetFormats = visColorFmts;
    wp.depthFormat = depthFormat;
    wp.debugName = "VisBufferWriteOpaquePSO";
    r = device.CreatePipeline(wp, writeOpaquePso_);
    if (!r.ok()) return r;

    rhi::PipelineDesc wpDs = wp;
    wpDs.rasterizer.cullMode = rhi::CullMode::None;
    wpDs.debugName = "VisBufferWriteOpaqueDoubleSidedPSO";
    r = device.CreatePipeline(wpDs, writeOpaqueDsPso_);
    if (!r.ok()) return r;

    rhi::PipelineDesc wpAlpha = wp;
    wpAlpha.fragmentShader = writeAlphaMaskFs_;
    wpAlpha.layout = writeAlphaMaskPL_;
    wpAlpha.debugName = "VisBufferWriteAlphaMaskPSO";
    r = device.CreatePipeline(wpAlpha, writeAlphaMaskPso_);
    if (!r.ok()) return r;

    rhi::PipelineDesc wpAlphaDs = wpAlpha;
    wpAlphaDs.rasterizer.cullMode = rhi::CullMode::None;
    wpAlphaDs.debugName = "VisBufferWriteAlphaMaskDoubleSidedPSO";
    r = device.CreatePipeline(wpAlphaDs, writeAlphaMaskDsPso_);
    if (!r.ok()) return r;

    // 2. Visibility Buffer Deferred Compute Material Shading Pipeline
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kVisBufferShadeCompSpv), "main",
         "VisBufferShadeCS"},
        shadeCs_);
    if (!r.ok()) return r;

    std::array<rhi::BindingLayoutItem, 11> shadeItems{{
        {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {3, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {4, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {5, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {6, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {7, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {8, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {9, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        {10, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({shadeItems, "VisBufferShadeSet0BL"}, shadeSet0BL_);
    if (!r.ok()) return r;

    std::array<rhi::BindingLayoutItem, 1> compBindlessItem{{
        {0, rhi::BindingType::BindlessTable, 0, rhi::ShaderStageFlags::Compute, false, {}},
    }};
    r = device.CreateBindingLayout({compBindlessItem, "VisBufferShadeBindlessBL"}, bindlessCompBL_);
    if (!r.ok()) return r;

    std::array<rhi::Handle<rhi::BindingLayout>, 2> shadeLayouts{shadeSet0BL_, bindlessCompBL_};
    r = device.CreatePipelineLayout({shadeLayouts, 0, "VisBufferShadePL"}, shadePL_);
    if (!r.ok()) return r;

    rhi::PipelineDesc sp{};
    sp.type = rhi::PipelineType::Compute;
    sp.computeShader = shadeCs_;
    sp.layout = shadePL_;
    sp.debugName = "VisBufferShadePSO";
    r = device.CreatePipeline(sp, shadePso_);
    if (!r.ok()) return r;

    // 3. 1x1 Dummy Surface Storage Texture (used when Surface MRT is disabled)
    rhi::TextureDesc dtd{};
    dtd.type = rhi::TextureType::Texture2D;
    dtd.format = rhi::Format::RGBA16Float;
    dtd.extent = {1, 1, 1};
    dtd.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    dtd.memory = rhi::MemoryType::GpuOnly;
    dtd.debugName = "VisBufferDummySurface";
    r = device.CreateTexture(dtd, dummySurfaceTex_);
    if (!r.ok()) return r;

    rhi::TextureViewDesc dtvd{};
    dtvd.texture = dummySurfaceTex_;
    dtvd.viewType = rhi::TextureViewType::Texture2D;
    dtvd.format = rhi::Format::RGBA16Float;
    r = device.CreateTextureView(dtvd, dummySurfaceView_);
    if (!r.ok()) return r;

    supported_ = true;
    return rhi::Result::Success();
}

void VisibilityBufferPass::Shutdown() {
    if (!device_) return;
    auto destroy = [&](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroy(dummySurfaceView_);
    destroy(dummySurfaceTex_);
    destroy(shadePso_);
    destroy(shadePL_);
    destroy(bindlessCompBL_);
    destroy(shadeSet0BL_);
    destroy(shadeCs_);
    destroy(writeAlphaMaskDsPso_);
    destroy(writeAlphaMaskPso_);
    destroy(writeOpaqueDsPso_);
    destroy(writeOpaquePso_);
    destroy(writeAlphaMaskPL_);
    destroy(writeOpaquePL_);
    destroy(writeAlphaMaskFs_);
    destroy(writeFs_);
    destroy(writeVs_);
    supported_ = false;
    device_ = nullptr;
}

rhi::Result VisibilityBufferPass::RecordShadePass(rhi::CommandList& cmd,
                                                  rhi::DescriptorCache& descriptorCache,
                                                  const VisBufferShadeDesc& desc) const {
    if (!supported_ || !device_ || desc.width == 0u || desc.height == 0u) {
        return rhi::Result::Success();
    }
    if (!desc.cameraUbo.IsValid() || !desc.instanceBuffer.IsValid() ||
        !desc.vertexBuffer.IsValid() || !desc.indexBuffer.IsValid() || !desc.shadeUbo.IsValid() ||
        !desc.visBufferView.IsValid() || !desc.sceneDepthView.IsValid() ||
        !desc.shadowAoView.IsValid() || !desc.linearSampler.IsValid() ||
        !desc.hdrOutView.IsValid() || !desc.bindlessHeap.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "VisBufferShadeDesc missing required handles");
    }

    const rhi::Handle<rhi::TextureView> surfView =
        desc.surfaceOutView.IsValid() ? desc.surfaceOutView : dummySurfaceView_;

    std::array<rhi::BindingItem, 11> items{};
    items[0].binding = 0;
    items[0].buffer = desc.cameraUbo;
    items[1].binding = 1;
    items[1].buffer = desc.instanceBuffer;
    items[2].binding = 2;
    items[2].buffer = desc.vertexBuffer;
    items[3].binding = 3;
    items[3].buffer = desc.indexBuffer;
    items[4].binding = 4;
    items[4].buffer = desc.shadeUbo;
    items[5].binding = 5;
    items[5].textureView = desc.visBufferView;
    items[6].binding = 6;
    items[6].textureView = desc.sceneDepthView;
    items[7].binding = 7;
    items[7].textureView = desc.shadowAoView;
    items[8].binding = 8;
    items[8].sampler = desc.linearSampler;
    items[9].binding = 9;
    items[9].textureView = desc.hdrOutView;
    items[10].binding = 10;
    items[10].textureView = surfView;

    rhi::Handle<rhi::BindingSet> set0{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {shadeSet0BL_, items, "VisBufferShadeSet0"}, {rhi::ShaderStageFlags::Compute, 0, true},
        set0);
    if (!r.ok()) return r;

    cmd.SetPipeline(shadePso_);
    cmd.SetBindingSet(0, set0);
    cmd.SetBindlessHeap(1, 0, desc.bindlessHeap);
    cmd.Dispatch((desc.width + 7u) / 8u, (desc.height + 7u) / 8u, 1u);
    return rhi::Result::Success();
}

}  // namespace renderer::passes
