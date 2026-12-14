#include "engine/renderer/passes/terrain_foliage_pass.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

rhi::Result TerrainFoliagePass::Initialize(rhi::Device& device, rhi::Format hdrFormat,
                                           rhi::Format depthFormat) {
    Shutdown();
    device_ = &device;

    const auto& caps = device.GetCaps();
    const auto r32Sup = device.QueryFormatSupport(rhi::Format::R32Float);
    if (!caps.computeShader || !caps.indirectDraw ||
        !rhi::Has(r32Sup, rhi::FormatSupport::Sampled)) {
        supported_ = false;
        return rhi::Result::Success();
    }

    auto makeBuf = [&](uint64_t bytes, rhi::BufferUsage usage, const char* name,
                       rhi::Handle<rhi::Buffer>& out) -> rhi::Result {
        rhi::BufferDesc bd{};
        bd.size = bytes;
        bd.usage = usage;
        bd.memory = rhi::MemoryType::GpuOnly;
        bd.debugName = name;
        return device.CreateBuffer(bd, out);
    };

    rhi::Result r = makeBuf(uint64_t{kMaxTerrainPatches} * 32u,
                            rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst,
                            "TerrainVisiblePatchesSSBO", visiblePatchesBuf_);
    if (!r.ok()) return r;
    r = makeBuf(16u,
                rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopyDst,
                "TerrainDrawIndirectBuf", terrainIndirectBuf_);
    if (!r.ok()) return r;
    r = makeBuf(uint64_t{kMaxFoliageInstances} * 32u,
                rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst,
                "FoliageVisibleInstSSBO", visibleFoliageBuf_);
    if (!r.ok()) return r;
    r = makeBuf(16u,
                rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopyDst,
                "FoliageDrawIndirectBuf", foliageIndirectBuf_);
    if (!r.ok()) return r;

    const rhi::ShaderLanguage lang = caps.shaderLanguage;
    auto createComputePso = [&](rhi::Handle<rhi::Shader> cs, rhi::Handle<rhi::PipelineLayout> pl,
                                const char* name, rhi::Handle<rhi::Pipeline>& outPso) {
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Compute;
        pd.computeShader = cs;
        pd.layout = pl;
        pd.debugName = name;
        return device.CreatePipeline(pd, outPso);
    };

    // 1. CDLOD Terrain Frustum Cull Compute PSO
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kTerrainCullCompSpv), "main",
         "TerrainCullCS"},
        terrainCullCs_);
    if (!r.ok()) return r;
    {
        std::array<rhi::BindingLayoutItem, 5> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "TerrainCullBL"}, terrainCullBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{terrainCullBL_};
        r = device.CreatePipelineLayout({lays, 0, "TerrainCullPL"}, terrainCullPL_);
        if (!r.ok()) return r;
        r = createComputePso(terrainCullCs_, terrainCullPL_, "TerrainCullPSO", terrainCullPso_);
        if (!r.ok()) return r;
    }

    // 2. Foliage Scatter & Frustum Cull Compute PSO
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kFoliageCullCompSpv), "main",
         "FoliageCullCS"},
        foliageCullCs_);
    if (!r.ok()) return r;
    {
        std::array<rhi::BindingLayoutItem, 5> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "FoliageCullBL"}, foliageCullBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{foliageCullBL_};
        r = device.CreatePipelineLayout({lays, 0, "FoliageCullPL"}, foliageCullPL_);
        if (!r.ok()) return r;
        r = createComputePso(foliageCullCs_, foliageCullPL_, "FoliageCullPSO", foliageCullPso_);
        if (!r.ok()) return r;
    }

    // 3. CDLOD Terrain Graphics PSO (4-layer biome splatting + depth write + M27 shadow fusion)
    {
        rhi::SamplerDesc sd{};
        sd.minFilter = rhi::Filter::Linear;
        sd.magFilter = rhi::Filter::Linear;
        sd.mipFilter = rhi::Filter::Nearest;
        sd.addressU = rhi::AddressMode::ClampToEdge;
        sd.addressV = rhi::AddressMode::ClampToEdge;
        sd.addressW = rhi::AddressMode::ClampToEdge;
        sd.debugName = "TerrainClampLinearSampler";
        r = device.CreateSampler(sd, clampLinearSampler_);
        if (!r.ok()) return r;
    }
    r = device.CreateShader(
        {rhi::ShaderStage::Vertex, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kTerrainCdlodVertSpv), "main",
         "TerrainCdlodVS"},
        terrainVs_);
    if (!r.ok()) return r;
    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kTerrainCdlodFragSpv), "main",
         "TerrainCdlodFS"},
        terrainFs_);
    if (!r.ok()) return r;
    {
        const rhi::ShaderStageFlags vsFs =
            rhi::ShaderStageFlags::Vertex | rhi::ShaderStageFlags::Fragment;
        std::array<rhi::BindingLayoutItem, 6> items{{
            {0, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {2, rhi::BindingType::SampledTexture, 1, vsFs, false, {}},
            {3, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
            {5, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        }};
        r = device.CreateBindingLayout({items, "TerrainDrawBL"}, terrainDrawBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{terrainDrawBL_};
        r = device.CreatePipelineLayout({lays, 0, "TerrainDrawPL"}, terrainDrawPL_);
        if (!r.ok()) return r;

        std::array<rhi::Format, 1> colorFmts{hdrFormat};
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Graphics;
        pd.vertexShader = terrainVs_;
        pd.fragmentShader = terrainFs_;
        pd.layout = terrainDrawPL_;
        pd.topology = rhi::PrimitiveTopology::TriangleList;
        pd.rasterizer.cullMode = rhi::CullMode::None;
        pd.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
        pd.depthStencil.depthTest = true;
        pd.depthStencil.depthWrite = true;
        pd.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
        pd.renderTargetFormats = colorFmts;
        pd.depthFormat = depthFormat;
        pd.debugName = "TerrainCdlodPSO";
        r = device.CreatePipeline(pd, terrainDrawPso_);
        if (!r.ok()) return r;
    }

    // 4. Wind-Swaying Foliage Graphics PSO (5-blade tufts + depth write)
    r = device.CreateShader(
        {rhi::ShaderStage::Vertex, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kFoliageWindVertSpv), "main",
         "FoliageWindVS"},
        foliageVs_);
    if (!r.ok()) return r;
    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kFoliageWindFragSpv), "main",
         "FoliageWindFS"},
        foliageFs_);
    if (!r.ok()) return r;
    {
        const rhi::ShaderStageFlags vsFs =
            rhi::ShaderStageFlags::Vertex | rhi::ShaderStageFlags::Fragment;
        std::array<rhi::BindingLayoutItem, 3> items{{
            {0, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
        }};
        r = device.CreateBindingLayout({items, "FoliageDrawBL"}, foliageDrawBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{foliageDrawBL_};
        r = device.CreatePipelineLayout({lays, 0, "FoliageDrawPL"}, foliageDrawPL_);
        if (!r.ok()) return r;

        std::array<rhi::Format, 1> colorFmts{hdrFormat};
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Graphics;
        pd.vertexShader = foliageVs_;
        pd.fragmentShader = foliageFs_;
        pd.layout = foliageDrawPL_;
        pd.topology = rhi::PrimitiveTopology::TriangleList;
        pd.rasterizer.cullMode = rhi::CullMode::None;
        pd.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
        pd.depthStencil.depthTest = true;
        pd.depthStencil.depthWrite = true;
        pd.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
        pd.renderTargetFormats = colorFmts;
        pd.depthFormat = depthFormat;
        pd.debugName = "FoliageWindPSO";
        r = device.CreatePipeline(pd, foliageDrawPso_);
        if (!r.ok()) return r;
    }

    supported_ = true;
    buffersInitialized_ = false;
    buffersInDrawRead_ = false;
    return rhi::Result::Success();
}

void TerrainFoliagePass::Shutdown() {
    if (!device_) return;
    auto destroyH = [&](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyH(foliageDrawPso_);
    destroyH(foliageDrawPL_);
    destroyH(foliageDrawBL_);
    destroyH(foliageVs_);
    destroyH(foliageFs_);
    destroyH(terrainDrawPso_);
    destroyH(terrainDrawPL_);
    destroyH(terrainDrawBL_);
    destroyH(terrainVs_);
    destroyH(terrainFs_);
    destroyH(foliageCullPso_);
    destroyH(foliageCullPL_);
    destroyH(foliageCullBL_);
    destroyH(foliageCullCs_);
    destroyH(terrainCullPso_);
    destroyH(terrainCullPL_);
    destroyH(terrainCullBL_);
    destroyH(terrainCullCs_);
    destroyH(foliageIndirectBuf_);
    destroyH(visibleFoliageBuf_);
    destroyH(terrainIndirectBuf_);
    destroyH(visiblePatchesBuf_);
    destroyH(heightMapView_);
    destroyH(heightMapTex_);
    destroyH(clampLinearSampler_);
    pendingHeights_.clear();
    heightRes_ = 0u;
    heightTexRes_ = 0u;
    uploadPending_ = false;
    heightTexInitialized_ = false;
    buffersInitialized_ = false;
    buffersInDrawRead_ = false;
    supported_ = false;
    device_ = nullptr;
}

void TerrainFoliagePass::SetHeightField(const TerrainHeightFieldUpload& desc) {
    if (desc.resolution < 2u ||
        desc.heights.size() < static_cast<size_t>(desc.resolution) * desc.resolution) {
        return;
    }
    heightRes_ = desc.resolution;
    originX_ = desc.originX;
    originZ_ = desc.originZ;
    worldSizeXZ_ = std::max(16.0f, desc.worldSizeXZ);
    minY_ = desc.minY;
    maxY_ = desc.maxY;
    pendingHeights_.assign(desc.heights.begin(),
                           desc.heights.begin() +
                               static_cast<ptrdiff_t>(desc.resolution) * desc.resolution);
    uploadPending_ = true;
}

void TerrainFoliagePass::CopyPendingHeightDataToStaging(void* dstMapped) const noexcept {
    if (!dstMapped || pendingHeights_.empty()) return;
    std::memcpy(dstMapped, pendingHeights_.data(), pendingHeights_.size() * sizeof(float));
}

rhi::Result TerrainFoliagePass::EnsureHeightMapTexture(uint32_t res) {
    if (!device_ || res < 2u) return rhi::Result::Success();
    if (heightMapTex_.IsValid() && heightMapView_.IsValid() && heightTexRes_ == res) {
        return rhi::Result::Success();
    }
    if (heightMapTex_.IsValid()) {
        if (heightMapView_.IsValid()) {
            (void)device_->Destroy(heightMapView_);
            heightMapView_ = {};
        }
        (void)device_->Destroy(heightMapTex_);
        heightMapTex_ = {};
        heightTexRes_ = 0u;
        heightTexInitialized_ = false;
    }
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::R32Float;
    td.extent = {res, res, 1u};
    td.mipLevels = 1u;
    td.arrayLayers = 1u;
    td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "TerrainHeightMapR32F";
    rhi::Result r = device_->CreateTexture(td, heightMapTex_);
    if (!r.ok()) return r;

    rhi::TextureViewDesc vd{};
    vd.texture = heightMapTex_;
    vd.viewType = rhi::TextureViewType::Texture2D;
    vd.format = rhi::Format::R32Float;
    vd.baseMip = 0u;
    vd.mipCount = 1u;
    vd.baseArrayLayer = 0u;
    vd.arrayLayerCount = 1u;
    vd.debugName = "TerrainHeightMapView";
    r = device_->CreateTextureView(vd, heightMapView_);
    if (r.ok()) {
        heightTexRes_ = res;
    }
    return r;
}

rhi::Result TerrainFoliagePass::RecordUploadAndCull(rhi::CommandList& cl,
                                                    rhi::DescriptorCache& descCache,
                                                    rhi::Handle<rhi::Buffer> cameraUbo,
                                                    rhi::Handle<rhi::Buffer> terrainUbo,
                                                    rhi::Handle<rhi::Buffer> heightStagingBuf,
                                                    bool drawFoliage) {
    if (!supported_ || !device_ || heightRes_ < 2u) return rhi::Result::Success();

    // 1. Zero-WaitIdle R32Float heightmap GPU upload when dirty
    if (uploadPending_ && heightStagingBuf.IsValid()) {
        if (!heightMapTex_.IsValid() || heightTexRes_ != heightRes_) {
            rhi::Result r = EnsureHeightMapTexture(heightRes_);
            if (!r.ok()) return r;
        }
        rhi::BarrierDesc preCopy{};
        preCopy.texture = heightMapTex_;
        preCopy.range = {0, 1, 0, 1};
        preCopy.before =
            heightTexInitialized_ ? rhi::ResourceState::ShaderRead : rhi::ResourceState::Undefined;
        preCopy.after = rhi::ResourceState::CopyDst;
        cl.ResourceBarriers({&preCopy, 1});

        rhi::CopyBufferTextureDesc cpy{};
        cpy.buffer = heightStagingBuf;
        cpy.bufferOffset = 0u;
        cpy.rowPitch = heightRes_ * sizeof(float);
        cpy.slicePitch = heightRes_ * heightRes_ * sizeof(float);
        cpy.texture = heightMapTex_;
        cpy.range = {0, 1, 0, 1};
        cpy.extent = {heightRes_, heightRes_, 1u};
        cl.CopyBufferToTexture(cpy);

        rhi::BarrierDesc postCopy{};
        postCopy.texture = heightMapTex_;
        postCopy.range = {0, 1, 0, 1};
        postCopy.before = rhi::ResourceState::CopyDst;
        postCopy.after = rhi::ResourceState::ShaderRead;
        cl.ResourceBarriers({&postCopy, 1});

        heightTexInitialized_ = true;
        uploadPending_ = false;
    }

    if (!heightTexInitialized_ || !heightMapView_.IsValid()) return rhi::Result::Success();

    auto makeBufB = [](rhi::Handle<rhi::Buffer> b, rhi::ResourceState before,
                       rhi::ResourceState after) {
        rhi::BarrierDesc bd{};
        bd.buffer = b;
        bd.before = before;
        bd.after = after;
        return bd;
    };

    const rhi::ResourceState prevInstState =
        !buffersInitialized_ ? rhi::ResourceState::Undefined
                             : (buffersInDrawRead_ ? rhi::ResourceState::StorageRead
                                                   : rhi::ResourceState::StorageReadWrite);
    const rhi::ResourceState prevIndState =
        !buffersInitialized_ ? rhi::ResourceState::Undefined
                             : (buffersInDrawRead_ ? rhi::ResourceState::IndirectArgument
                                                   : rhi::ResourceState::StorageReadWrite);

    // 2. Clear indirect draw argument counters to 0
    {
        std::array<rhi::BarrierDesc, 2> preClear{{
            makeBufB(terrainIndirectBuf_, prevIndState, rhi::ResourceState::CopyDst),
            makeBufB(foliageIndirectBuf_, prevIndState, rhi::ResourceState::CopyDst),
        }};
        cl.ResourceBarriers(preClear);
    }
    cl.ClearBuffer(terrainIndirectBuf_, 0u, 16u, 0u);
    cl.ClearBuffer(foliageIndirectBuf_, 0u, 16u, 0u);
    buffersInitialized_ = true;

    // 3. Transition visible instance & indirect buffers to StorageReadWrite
    {
        std::array<rhi::BarrierDesc, 4> toUav{{
            makeBufB(visiblePatchesBuf_, prevInstState, rhi::ResourceState::StorageReadWrite),
            makeBufB(terrainIndirectBuf_, rhi::ResourceState::CopyDst,
                     rhi::ResourceState::StorageReadWrite),
            makeBufB(visibleFoliageBuf_, prevInstState, rhi::ResourceState::StorageReadWrite),
            makeBufB(foliageIndirectBuf_, rhi::ResourceState::CopyDst,
                     rhi::ResourceState::StorageReadWrite),
        }};
        cl.ResourceBarriers(toUav);
    }

    // 4. Dispatch CDLOD Terrain Frustum Cull (16x16 = 256 patches -> 2x2 workgroups of 8x8)
    {
        std::array<rhi::BindingItem, 5> items{};
        items[0].binding = 0;
        items[0].buffer = cameraUbo;
        items[1].binding = 1;
        items[1].buffer = terrainUbo;
        items[1].size = sizeof(TerrainUniformBlock);
        items[2].binding = 2;
        items[2].textureView = heightMapView_;
        items[3].binding = 3;
        items[3].buffer = visiblePatchesBuf_;
        items[3].size = uint64_t{kMaxTerrainPatches} * 32u;
        items[4].binding = 4;
        items[4].buffer = terrainIndirectBuf_;
        items[4].size = 16u;

        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r =
            descCache.AcquireOrUpdateSet({terrainCullBL_, items, "TerrainCullBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(terrainCullPso_);
        cl.SetBindingSet(0, bs);
        cl.Dispatch((kPatchesPerSide + 7u) / 8u, (kPatchesPerSide + 7u) / 8u, 1u);
    }

    // 5. Dispatch GPU Compute Wind Foliage Scatter & Frustum Cull (192x192 -> 24x24 workgroups)
    if (drawFoliage) {
        std::array<rhi::BindingItem, 5> items{};
        items[0].binding = 0;
        items[0].buffer = cameraUbo;
        items[1].binding = 1;
        items[1].buffer = terrainUbo;
        items[1].size = sizeof(TerrainUniformBlock);
        items[2].binding = 2;
        items[2].textureView = heightMapView_;
        items[3].binding = 3;
        items[3].buffer = visibleFoliageBuf_;
        items[3].size = uint64_t{kMaxFoliageInstances} * 32u;
        items[4].binding = 4;
        items[4].buffer = foliageIndirectBuf_;
        items[4].size = 16u;

        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r =
            descCache.AcquireOrUpdateSet({foliageCullBL_, items, "FoliageCullBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(foliageCullPso_);
        cl.SetBindingSet(0, bs);
        cl.Dispatch((kFoliageGridSide + 7u) / 8u, (kFoliageGridSide + 7u) / 8u, 1u);
    }

    // 6. Transition buffers to StorageRead / IndirectArgument for pure GPU DrawIndirect
    {
        std::array<rhi::BarrierDesc, 4> toDraw{{
            makeBufB(visiblePatchesBuf_, rhi::ResourceState::StorageReadWrite,
                     rhi::ResourceState::StorageRead),
            makeBufB(terrainIndirectBuf_, rhi::ResourceState::StorageReadWrite,
                     rhi::ResourceState::IndirectArgument),
            makeBufB(visibleFoliageBuf_, rhi::ResourceState::StorageReadWrite,
                     rhi::ResourceState::StorageRead),
            makeBufB(foliageIndirectBuf_, rhi::ResourceState::StorageReadWrite,
                     rhi::ResourceState::IndirectArgument),
        }};
        cl.ResourceBarriers(toDraw);
        buffersInDrawRead_ = true;
    }

    return rhi::Result::Success();
}

rhi::Result TerrainFoliagePass::RecordDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                           rhi::Handle<rhi::Buffer> cameraUbo,
                                           rhi::Handle<rhi::Buffer> terrainUbo,
                                           uint32_t viewportWidth, uint32_t viewportHeight,
                                           bool drawFoliage,
                                           rhi::Handle<rhi::TextureView> shadowAoView) {
    if (!supported_ || !device_ || !heightTexInitialized_ || !heightMapView_.IsValid()) {
        return rhi::Result::Success();
    }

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

    // 1. Draw CDLOD Island Terrain via DrawIndirect
    {
        const rhi::Handle<rhi::TextureView> safeShadowView =
            shadowAoView.IsValid() ? shadowAoView : heightMapView_;
        std::array<rhi::BindingItem, 6> items{};
        items[0].binding = 0;
        items[0].buffer = cameraUbo;
        items[1].binding = 1;
        items[1].buffer = terrainUbo;
        items[1].size = sizeof(TerrainUniformBlock);
        items[2].binding = 2;
        items[2].textureView = heightMapView_;
        items[3].binding = 3;
        items[3].buffer = visiblePatchesBuf_;
        items[3].size = uint64_t{kMaxTerrainPatches} * 32u;
        items[4].binding = 4;
        items[4].textureView = safeShadowView;
        items[5].binding = 5;
        items[5].sampler = clampLinearSampler_;

        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r =
            descCache.AcquireOrUpdateSet({terrainDrawBL_, items, "TerrainDrawBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(terrainDrawPso_);
        cl.SetBindingSet(0, bs);
        cl.DrawIndirect(terrainIndirectBuf_, 0u, 1u, 16u);
    }

    // 2. Draw GPU-Scattered Wind-Swaying Foliage Tufts via DrawIndirect
    if (drawFoliage) {
        std::array<rhi::BindingItem, 3> items{};
        items[0].binding = 0;
        items[0].buffer = cameraUbo;
        items[1].binding = 1;
        items[1].buffer = terrainUbo;
        items[1].size = sizeof(TerrainUniformBlock);
        items[2].binding = 2;
        items[2].buffer = visibleFoliageBuf_;
        items[2].size = uint64_t{kMaxFoliageInstances} * 32u;

        rhi::Handle<rhi::BindingSet> bs{};
        rhi::Result r =
            descCache.AcquireOrUpdateSet({foliageDrawBL_, items, "FoliageDrawBS"}, 0, bs);
        if (!r.ok()) return r;
        cl.SetPipeline(foliageDrawPso_);
        cl.SetBindingSet(0, bs);
        cl.DrawIndirect(foliageIndirectBuf_, 0u, 1u, 16u);
    }

    return rhi::Result::Success();
}

}  // namespace renderer::passes
