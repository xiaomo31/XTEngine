#include "engine/renderer/passes/ocean_pass.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

namespace {

struct FftPushConstants {
    uint32_t passAxis = 0u;
    float choppiness = 1.25f;
    float amplitude = 1.0f;
    float pad = 0.0f;
};

}  // namespace

rhi::Result OceanPass::Initialize(rhi::Device& device, rhi::Format hdrFormat,
                                  rhi::Format depthFormat) {
    Shutdown();
    device_ = &device;

    const rhi::Caps& caps = device.GetCaps();
    const auto hdrSup = device.QueryFormatSupport(rhi::Format::RGBA16Float);
    if (!caps.computeShader ||
        !rhi::Has(hdrSup, rhi::FormatSupport::Storage | rhi::FormatSupport::Sampled)) {
        supported_ = false;
        return rhi::Result::Success();
    }

    const rhi::ShaderLanguage lang = caps.shaderLanguage;

    auto createFftTex = [&](const char* texName, const char* viewName,
                            rhi::Handle<rhi::Texture>& outTex,
                            rhi::Handle<rhi::TextureView>& outView,
                            rhi::TextureUsage extraUsage = rhi::TextureUsage::None) -> rhi::Result {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::RGBA16Float;
        td.extent = {kFftSize, kFftSize, 1};
        td.mipLevels = 1;
        td.arrayLayers = 1;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::Storage | extraUsage;
        td.memory = rhi::MemoryType::GpuOnly;
        td.debugName = texName;
        rhi::Result r = device.CreateTexture(td, outTex);
        if (!r.ok()) return r;

        rhi::TextureViewDesc vd{};
        vd.texture = outTex;
        vd.format = rhi::Format::RGBA16Float;
        vd.viewType = rhi::TextureViewType::Texture2D;
        vd.debugName = viewName;
        return device.CreateTextureView(vd, outView);
    };

    rhi::Result r = createFftTex("OceanSpectrumH0", "OceanSpectrumH0View", spectrumH0Tex_,
                                 spectrumH0View_);
    if (!r.ok()) return r;
    r = createFftTex("OceanSpecHDx", "OceanSpecHDxView", specHDxTex_, specHDxView_);
    if (!r.ok()) return r;
    r = createFftTex("OceanSpecDz", "OceanSpecDzView", specDzTex_, specDzView_);
    if (!r.ok()) return r;
    r = createFftTex("OceanFftTmpHDx", "OceanFftTmpHDxView", fftTmpHDxTex_, fftTmpHDxView_);
    if (!r.ok()) return r;
    r = createFftTex("OceanFftTmpDz", "OceanFftTmpDzView", fftTmpDzTex_, fftTmpDzView_);
    if (!r.ok()) return r;
    r = createFftTex("OceanDisplacement", "OceanDisplacementView", displacementTex_,
                     displacementView_, rhi::TextureUsage::CopySrc);
    if (!r.ok()) return r;
    r = createFftTex("OceanNormalFoam", "OceanNormalFoamView", normalFoamTex_, normalFoamView_);
    if (!r.ok()) return r;

    // Samplers
    {
        rhi::SamplerDesc sd{};
        sd.minFilter = rhi::Filter::Linear;
        sd.magFilter = rhi::Filter::Linear;
        sd.mipFilter = rhi::Filter::Linear;
        sd.addressU = rhi::AddressMode::Repeat;
        sd.addressV = rhi::AddressMode::Repeat;
        sd.addressW = rhi::AddressMode::Repeat;
        sd.debugName = "OceanWrapLinearSampler";
        r = device.CreateSampler(sd, wrapLinearSampler_);
        if (!r.ok()) return r;

        sd.addressU = rhi::AddressMode::ClampToEdge;
        sd.addressV = rhi::AddressMode::ClampToEdge;
        sd.addressW = rhi::AddressMode::ClampToEdge;
        sd.debugName = "OceanClampLinearSampler";
        r = device.CreateSampler(sd, clampLinearSampler_);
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

    // 1. Spectrum Init Compute PSO
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kOceanSpectrumInitCompSpv), "main",
         "OceanSpecInitCS"},
        specInitCs_);
    if (!r.ok()) return r;
    {
        std::array<rhi::BindingLayoutItem, 2> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "OceanSpecInitBL"}, specInitBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{specInitBL_};
        r = device.CreatePipelineLayout({lays, 0, "OceanSpecInitPL"}, specInitPL_);
        if (!r.ok()) return r;
        r = createComputePso(specInitCs_, specInitPL_, "OceanSpecInitPSO", specInitPso_);
        if (!r.ok()) return r;
    }

    // 2. Spectrum Evolve Compute PSO
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kOceanSpectrumEvolveCompSpv), "main",
         "OceanSpecEvolveCS"},
        specEvolveCs_);
    if (!r.ok()) return r;
    {
        std::array<rhi::BindingLayoutItem, 4> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "OceanSpecEvolveBL"}, specEvolveBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{specEvolveBL_};
        r = device.CreatePipelineLayout({lays, 0, "OceanSpecEvolvePL"}, specEvolvePL_);
        if (!r.ok()) return r;
        r = createComputePso(specEvolveCs_, specEvolvePL_, "OceanSpecEvolvePSO", specEvolvePso_);
        if (!r.ok()) return r;
    }

    // 3. Shared-Memory Radix-2 1D IFFT Compute PSO
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kOceanFftIfftCompSpv), "main",
         "OceanFftIfftCS"},
        fftIfftCs_);
    if (!r.ok()) return r;
    {
        std::array<rhi::BindingLayoutItem, 4> items{{
            {0, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "OceanFftIfftBL"}, fftIfftBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{fftIfftBL_};
        r = device.CreatePipelineLayout({lays, sizeof(FftPushConstants), "OceanFftIfftPL"},
                                        fftIfftPL_);
        if (!r.ok()) return r;
        r = createComputePso(fftIfftCs_, fftIfftPL_, "OceanFftIfftPSO", fftIfftPso_);
        if (!r.ok()) return r;
    }

    // 4. Normal & Jacobian Foam Compute PSO
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kOceanNormalFoamCompSpv), "main",
         "OceanNormalFoamCS"},
        normalFoamCs_);
    if (!r.ok()) return r;
    {
        std::array<rhi::BindingLayoutItem, 3> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "OceanNormalFoamBL"}, normalFoamBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{normalFoamBL_};
        r = device.CreatePipelineLayout({lays, 0, "OceanNormalFoamPL"}, normalFoamPL_);
        if (!r.ok()) return r;
        r = createComputePso(normalFoamCs_, normalFoamPL_, "OceanNormalFoamPSO", normalFoamPso_);
        if (!r.ok()) return r;
    }

    // 5. Ocean Surface Graphics Pipeline (procedural 160x160 radial mesh)
    r = device.CreateShader(
        {rhi::ShaderStage::Vertex, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kOceanWaterVertSpv), "main", "OceanWaterVS"},
        waterVs_);
    if (!r.ok()) return r;
    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kOceanWaterFragSpv), "main", "OceanWaterFS"},
        waterFs_);
    if (!r.ok()) return r;
    {
        const rhi::ShaderStageFlags vsFs =
            rhi::ShaderStageFlags::Vertex | rhi::ShaderStageFlags::Fragment;
        std::array<rhi::BindingLayoutItem, 11> items{{
            {0, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, vsFs, false, {}},
            {3, rhi::BindingType::Sampler, 1, vsFs, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
            {5, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
            {6, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
            {7, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
            {8, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
            {9, rhi::BindingType::Sampler, 1, vsFs, false, {}},
            {10, rhi::BindingType::SampledTexture, 1, vsFs, false, {}},
        }};
        r = device.CreateBindingLayout({items, "OceanWaterBL"}, waterBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{waterBL_};
        r = device.CreatePipelineLayout({lays, 0, "OceanWaterPL"}, waterPL_);
        if (!r.ok()) return r;

        std::array<rhi::Format, 1> colorFmts{hdrFormat};
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Graphics;
        pd.vertexShader = waterVs_;
        pd.fragmentShader = waterFs_;
        pd.layout = waterPL_;
        pd.topology = rhi::PrimitiveTopology::TriangleList;
        pd.rasterizer.cullMode = rhi::CullMode::None;
        pd.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
        pd.depthStencil.depthTest = true;
        pd.depthStencil.depthWrite = true;
        pd.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
        pd.renderTargetFormats = colorFmts;
        pd.depthFormat = depthFormat;
        pd.debugName = "OceanWaterPSO";
        r = device.CreatePipeline(pd, waterPso_);
        if (!r.ok()) return r;
    }

    supported_ = true;
    spectrumBaked_ = false;
    spectrumDirty_ = true;
    fftTexturesInitialized_ = false;
    return rhi::Result::Success();
}

rhi::Result OceanPass::RecordFftUpdatePass(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                           rhi::Handle<rhi::Buffer> oceanUbo, float choppiness,
                                           float amplitude) {
    if (!supported_) return rhi::Result::Success();

    const rhi::ResourceState prevState =
        fftTexturesInitialized_ ? rhi::ResourceState::ShaderRead : rhi::ResourceState::Undefined;

    // 1. Bake initial Phillips/JONSWAP spectrum H0(k) on boot or when wind parameters change
    if (spectrumDirty_ || !spectrumBaked_) {
        rhi::BarrierDesc bPre{};
        bPre.texture = spectrumH0Tex_;
        bPre.range = {0, 1, 0, 1};
        bPre.before =
            spectrumBaked_ ? rhi::ResourceState::ShaderRead : rhi::ResourceState::Undefined;
        bPre.after = rhi::ResourceState::StorageWrite;
        cl.ResourceBarriers({&bPre, 1});

        std::array<rhi::BindingItem, 2> items{};
        items[0].binding = 0;
        items[0].buffer = oceanUbo;
        items[0].size = sizeof(OceanUniformBlock);
        items[1].binding = 1;
        items[1].textureView = spectrumH0View_;
        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r =
            descCache.AcquireOrUpdateSet({specInitBL_, items, "OceanSpecInitBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(specInitPso_);
        cl.SetBindingSet(0, bs);
        cl.Dispatch((kFftSize + 7u) / 8u, (kFftSize + 7u) / 8u, 1u);

        rhi::BarrierDesc bPost{};
        bPost.texture = spectrumH0Tex_;
        bPost.range = {0, 1, 0, 1};
        bPost.before = rhi::ResourceState::StorageWrite;
        bPost.after = rhi::ResourceState::ShaderRead;
        cl.ResourceBarriers({&bPost, 1});
        spectrumBaked_ = true;
        spectrumDirty_ = false;
    }

    // 2. Evolve dispersion H(k, t), Dx(k, t), Dz(k, t)
    {
        std::array<rhi::BarrierDesc, 2> pre{};
        pre[0].texture = specHDxTex_;
        pre[0].range = {0, 1, 0, 1};
        pre[0].before = prevState;
        pre[0].after = rhi::ResourceState::StorageWrite;
        pre[1].texture = specDzTex_;
        pre[1].range = {0, 1, 0, 1};
        pre[1].before = prevState;
        pre[1].after = rhi::ResourceState::StorageWrite;
        cl.ResourceBarriers(pre);

        std::array<rhi::BindingItem, 4> items{};
        items[0].binding = 0;
        items[0].buffer = oceanUbo;
        items[0].size = sizeof(OceanUniformBlock);
        items[1].binding = 1;
        items[1].textureView = spectrumH0View_;
        items[2].binding = 2;
        items[2].textureView = specHDxView_;
        items[3].binding = 3;
        items[3].textureView = specDzView_;
        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r =
            descCache.AcquireOrUpdateSet({specEvolveBL_, items, "OceanSpecEvolveBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(specEvolvePso_);
        cl.SetBindingSet(0, bs);
        cl.Dispatch((kFftSize + 7u) / 8u, (kFftSize + 7u) / 8u, 1u);
    }

    // 3. Horizontal 1D 128-point Radix-2 IFFT (spec -> fftTmp)
    {
        std::array<rhi::BarrierDesc, 4> bars{};
        bars[0].texture = specHDxTex_;
        bars[0].range = {0, 1, 0, 1};
        bars[0].before = rhi::ResourceState::StorageWrite;
        bars[0].after = rhi::ResourceState::ShaderRead;
        bars[1].texture = specDzTex_;
        bars[1].range = {0, 1, 0, 1};
        bars[1].before = rhi::ResourceState::StorageWrite;
        bars[1].after = rhi::ResourceState::ShaderRead;
        bars[2].texture = fftTmpHDxTex_;
        bars[2].range = {0, 1, 0, 1};
        bars[2].before = prevState;
        bars[2].after = rhi::ResourceState::StorageWrite;
        bars[3].texture = fftTmpDzTex_;
        bars[3].range = {0, 1, 0, 1};
        bars[3].before = prevState;
        bars[3].after = rhi::ResourceState::StorageWrite;
        cl.ResourceBarriers(bars);

        std::array<rhi::BindingItem, 4> items{};
        items[0].binding = 0;
        items[0].textureView = specHDxView_;
        items[1].binding = 1;
        items[1].textureView = specDzView_;
        items[2].binding = 2;
        items[2].textureView = fftTmpHDxView_;
        items[3].binding = 3;
        items[3].textureView = fftTmpDzView_;
        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r = descCache.AcquireOrUpdateSet({fftIfftBL_, items, "OceanFftHorizBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(fftIfftPso_);
        cl.SetBindingSet(0, bs);
        const std::array<FftPushConstants, 1> pc{{{0u, choppiness, amplitude, 0.0f}}};
        cl.SetPushConstants(0, std::as_bytes(std::span(pc)));
        cl.Dispatch(1u, kFftSize, 1u);
    }

    // 4. Vertical 1D 128-point Radix-2 IFFT (fftTmp -> displacementTex_)
    // Note: normalFoamTex_ is managed by RenderGraph (already transitioned into StorageWrite).
    {
        std::array<rhi::BarrierDesc, 3> bars{};
        bars[0].texture = fftTmpHDxTex_;
        bars[0].range = {0, 1, 0, 1};
        bars[0].before = rhi::ResourceState::StorageWrite;
        bars[0].after = rhi::ResourceState::ShaderRead;
        bars[1].texture = fftTmpDzTex_;
        bars[1].range = {0, 1, 0, 1};
        bars[1].before = rhi::ResourceState::StorageWrite;
        bars[1].after = rhi::ResourceState::ShaderRead;
        bars[2].texture = displacementTex_;
        bars[2].range = {0, 1, 0, 1};
        bars[2].before = prevState;
        bars[2].after = rhi::ResourceState::StorageWrite;
        cl.ResourceBarriers(bars);

        std::array<rhi::BindingItem, 4> items{};
        items[0].binding = 0;
        items[0].textureView = fftTmpHDxView_;
        items[1].binding = 1;
        items[1].textureView = fftTmpDzView_;
        items[2].binding = 2;
        items[2].textureView = displacementView_;
        items[3].binding = 3;
        items[3].textureView = normalFoamView_;
        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r = descCache.AcquireOrUpdateSet({fftIfftBL_, items, "OceanFftVertBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(fftIfftPso_);
        cl.SetBindingSet(0, bs);
        const std::array<FftPushConstants, 1> pc{{{1u, choppiness, amplitude, 0.0f}}};
        cl.SetPushConstants(0, std::as_bytes(std::span(pc)));
        cl.Dispatch(kFftSize, 1u, 1u);
    }

    // 5. Analytical Normal & Jacobian Folding Foam Pass (leaves normalFoamTex_ in StorageWrite for RenderGraph)
    {
        rhi::BarrierDesc bar{};
        bar.texture = displacementTex_;
        bar.range = {0, 1, 0, 1};
        bar.before = rhi::ResourceState::StorageWrite;
        bar.after = rhi::ResourceState::ShaderRead;
        cl.ResourceBarriers({&bar, 1});

        std::array<rhi::BindingItem, 3> items{};
        items[0].binding = 0;
        items[0].buffer = oceanUbo;
        items[0].size = sizeof(OceanUniformBlock);
        items[1].binding = 1;
        items[1].textureView = displacementView_;
        items[2].binding = 2;
        items[2].textureView = normalFoamView_;
        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r =
            descCache.AcquireOrUpdateSet({normalFoamBL_, items, "OceanNormalFoamBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(normalFoamPso_);
        cl.SetBindingSet(0, bs);
        cl.Dispatch((kFftSize + 7u) / 8u, (kFftSize + 7u) / 8u, 1u);
    }

    fftTexturesInitialized_ = true;
    return rhi::Result::Success();
}

rhi::Result OceanPass::RecordOceanDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                       rhi::Handle<rhi::Buffer> cameraUbo,
                                       rhi::Handle<rhi::Buffer> oceanUbo,
                                       rhi::Handle<rhi::TextureView> opaqueColorView,
                                       rhi::Handle<rhi::TextureView> sceneDepthCopyView,
                                       rhi::Handle<rhi::TextureView> skyEnvView,
                                       rhi::Handle<rhi::TextureView> volCloudsView,
                                       uint32_t viewportWidth, uint32_t viewportHeight,
                                       rhi::Handle<rhi::TextureView> waterWakeView) {
    if (!supported_ || !waterPso_.IsValid()) return rhi::Result::Success();

    const rhi::Handle<rhi::TextureView> safeSkyView =
        skyEnvView.IsValid() ? skyEnvView : displacementView_;
    const rhi::Handle<rhi::TextureView> safeCloudView =
        volCloudsView.IsValid() ? volCloudsView : displacementView_;
    const rhi::Handle<rhi::TextureView> safeWakeView =
        waterWakeView.IsValid() ? waterWakeView : displacementView_;

    std::array<rhi::BindingItem, 11> items{};
    items[0].binding = 0;
    items[0].buffer = cameraUbo;
    items[1].binding = 1;
    items[1].buffer = oceanUbo;
    items[1].size = sizeof(OceanUniformBlock);
    items[2].binding = 2;
    items[2].textureView = displacementView_;
    items[3].binding = 3;
    items[3].sampler = wrapLinearSampler_;
    items[4].binding = 4;
    items[4].textureView = normalFoamView_;
    items[5].binding = 5;
    items[5].textureView = opaqueColorView;
    items[6].binding = 6;
    items[6].textureView = sceneDepthCopyView;
    items[7].binding = 7;
    items[7].textureView = safeSkyView;
    items[8].binding = 8;
    items[8].textureView = safeCloudView;
    items[9].binding = 9;
    items[9].sampler = clampLinearSampler_;
    items[10].binding = 10;
    items[10].textureView = safeWakeView;

    rhi::Handle<rhi::BindingSet> bs{};
    rhi::Result r = descCache.AcquireOrUpdateSet({waterBL_, items, "OceanWaterBS"}, 0, bs);
    if (!r.ok()) return r;

    rhi::Viewport vp{};
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(std::max(1u, viewportWidth));
    vp.height = static_cast<float>(std::max(1u, viewportHeight));
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    cl.SetViewport(vp);

    rhi::Rect sc{};
    sc.x = 0;
    sc.y = 0;
    sc.width = std::max(1u, viewportWidth);
    sc.height = std::max(1u, viewportHeight);
    cl.SetScissor(sc);

    cl.SetPipeline(waterPso_);
    cl.SetBindingSet(0, bs);
    cl.Draw(kOceanVertexCount, 1u, 0u, 0u);
    return rhi::Result::Success();
}

void OceanPass::Shutdown() {
    if (!device_) return;
    auto destroyTex = [&](rhi::Handle<rhi::Texture>& t, rhi::Handle<rhi::TextureView>& v) {
        if (v.IsValid()) {
            (void)device_->Destroy(v);
            v = {};
        }
        if (t.IsValid()) {
            (void)device_->Destroy(t);
            t = {};
        }
    };
    destroyTex(spectrumH0Tex_, spectrumH0View_);
    destroyTex(specHDxTex_, specHDxView_);
    destroyTex(specDzTex_, specDzView_);
    destroyTex(fftTmpHDxTex_, fftTmpHDxView_);
    destroyTex(fftTmpDzTex_, fftTmpDzView_);
    destroyTex(displacementTex_, displacementView_);
    destroyTex(normalFoamTex_, normalFoamView_);

    if (wrapLinearSampler_.IsValid()) {
        (void)device_->Destroy(wrapLinearSampler_);
        wrapLinearSampler_ = {};
    }
    if (clampLinearSampler_.IsValid()) {
        (void)device_->Destroy(clampLinearSampler_);
        clampLinearSampler_ = {};
    }

    auto destroyCompute = [&](rhi::Handle<rhi::Pipeline>& p, rhi::Handle<rhi::PipelineLayout>& pl,
                              rhi::Handle<rhi::BindingLayout>& bl, rhi::Handle<rhi::Shader>& cs) {
        if (p.IsValid()) { (void)device_->Destroy(p); p = {}; }
        if (pl.IsValid()) { (void)device_->Destroy(pl); pl = {}; }
        if (bl.IsValid()) { (void)device_->Destroy(bl); bl = {}; }
        if (cs.IsValid()) { (void)device_->Destroy(cs); cs = {}; }
    };
    destroyCompute(specInitPso_, specInitPL_, specInitBL_, specInitCs_);
    destroyCompute(specEvolvePso_, specEvolvePL_, specEvolveBL_, specEvolveCs_);
    destroyCompute(fftIfftPso_, fftIfftPL_, fftIfftBL_, fftIfftCs_);
    destroyCompute(normalFoamPso_, normalFoamPL_, normalFoamBL_, normalFoamCs_);

    if (waterPso_.IsValid()) { (void)device_->Destroy(waterPso_); waterPso_ = {}; }
    if (waterPL_.IsValid()) { (void)device_->Destroy(waterPL_); waterPL_ = {}; }
    if (waterBL_.IsValid()) { (void)device_->Destroy(waterBL_); waterBL_ = {}; }
    if (waterVs_.IsValid()) { (void)device_->Destroy(waterVs_); waterVs_ = {}; }
    if (waterFs_.IsValid()) { (void)device_->Destroy(waterFs_); waterFs_ = {}; }

    device_ = nullptr;
    supported_ = false;
    spectrumBaked_ = false;
    spectrumDirty_ = true;
    fftTexturesInitialized_ = false;
}

}  // namespace renderer::passes
