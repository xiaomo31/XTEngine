#include "engine/renderer/passes/particle_pass.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "engine/renderer/generated/compiled_shaders.h"

namespace renderer::passes {

namespace {

float UintBitsToFloat(uint32_t u) noexcept {
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof(float));
    return f;
}

}  // namespace

uint32_t ParticlePass::PackEmitters(std::span<const ParticleEmitterInput> inputs,
                                    GpuParticleEmitterData* outGpuEmitters, uint32_t maxOut,
                                    uint32_t& outEmitterCount) noexcept {
    outEmitterCount = 0u;
    if (!outGpuEmitters || maxOut == 0u) return 0u;
    const uint32_t limit = std::min<uint32_t>(maxOut, kMaxEmitters);
    uint32_t totalSpawns = 0u;

    for (const auto& in : inputs) {
        if (outEmitterCount >= limit) break;
        if (in.spawnCount == 0u) continue;
        // Cap per-frame total spawns cleanly to pool capacity (ENG-C-11)
        const uint32_t remaining = (totalSpawns < kMaxParticles) ? (kMaxParticles - totalSpawns) : 0u;
        if (remaining == 0u) break;
        const uint32_t clampedSpawns = std::min(in.spawnCount, remaining);

        GpuParticleEmitterData& dst = outGpuEmitters[outEmitterCount++];
        dst.posSpawn[0] = in.position[0];
        dst.posSpawn[1] = in.position[1];
        dst.posSpawn[2] = in.position[2];
        dst.posSpawn[3] = UintBitsToFloat(totalSpawns);

        dst.velSpread[0] = in.initialVelocity[0];
        dst.velSpread[1] = in.initialVelocity[1];
        dst.velSpread[2] = in.initialVelocity[2];
        dst.velSpread[3] = std::max(0.0f, in.velocitySpread);

        dst.spawnBox[0] = std::max(0.0f, in.spawnHalfExtents[0]);
        dst.spawnBox[1] = std::max(0.0f, in.spawnHalfExtents[1]);
        dst.spawnBox[2] = std::max(0.0f, in.spawnHalfExtents[2]);
        dst.spawnBox[3] = std::clamp(in.gravityScale, -4.0f, 4.0f);

        dst.lifeSize[0] = std::max(0.05f, in.minLife);
        dst.lifeSize[1] = std::max(dst.lifeSize[0], in.maxLife);
        dst.lifeSize[2] = std::max(0.005f, in.sizeStart);
        dst.lifeSize[3] = std::max(0.002f, in.sizeEnd);

        for (int c = 0; c < 4; ++c) {
            dst.colorStart[c] = in.colorStart[c];
            dst.colorEnd[c] = in.colorEnd[c];
        }

        dst.physicsFlags[0] = std::clamp(in.drag, 0.0f, 4.0f);
        dst.physicsFlags[1] = std::max(0.0f, in.softDepthFade);
        dst.physicsFlags[2] = std::clamp(in.stretchScale, 1.0f, 16.0f);
        dst.physicsFlags[3] = UintBitsToFloat(in.flags);

        dst.countsSeed[0] = clampedSpawns;
        dst.countsSeed[1] = in.seed;
        dst.countsSeed[2] = 0u;
        dst.countsSeed[3] = 0u;

        totalSpawns += clampedSpawns;
    }
    return totalSpawns;
}

rhi::Result ParticlePass::Initialize(rhi::Device& device, rhi::Format hdrFormat) {
    Shutdown();
    device_ = &device;
    const auto& caps = device.GetCaps();
    if (!caps.computeShader || !caps.indirectDraw) {
        supported_ = false;
        return rhi::Result::Success();
    }

    // 1. Allocate persistent GPU particle state, dead/alive index lists, and DrawIndirect counters
    auto makeBuf = [&](uint64_t bytes, rhi::BufferUsage usage, const char* name,
                       rhi::Handle<rhi::Buffer>& out) -> rhi::Result {
        rhi::BufferDesc bd{};
        bd.size = bytes;
        bd.usage = usage;
        bd.memory = rhi::MemoryType::GpuOnly;
        bd.debugName = name;
        return device.CreateBuffer(bd, out);
    };

    rhi::Result r = makeBuf(uint64_t{kMaxParticles} * kParticleStrideBytes,
                            rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst,
                            "ParticlePoolSSBO", particlePoolBuf_);
    if (!r.ok()) return r;

    const uint64_t listBytes = uint64_t{kMaxParticles} * sizeof(uint32_t);
    r = makeBuf(listBytes, rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst,
                "ParticleDeadListSSBO", deadListBuf_);
    if (!r.ok()) return r;
    r = makeBuf(listBytes, rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst,
                "ParticleAliveAlphaSSBO", aliveAlphaBuf_);
    if (!r.ok()) return r;
    r = makeBuf(listBytes, rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst,
                "ParticleAliveAddSSBO", aliveAddBuf_);
    if (!r.ok()) return r;
    r = makeBuf(64u,
                rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopyDst,
                "ParticleCountersIndirect", countersBuf_);
    if (!r.ok()) return r;

    rhi::SamplerDesc sd{};
    sd.minFilter = rhi::Filter::Nearest;
    sd.magFilter = rhi::Filter::Nearest;
    sd.mipFilter = rhi::Filter::Nearest;
    sd.addressU = rhi::AddressMode::ClampToEdge;
    sd.addressV = rhi::AddressMode::ClampToEdge;
    sd.addressW = rhi::AddressMode::ClampToEdge;
    sd.debugName = "ParticleDepthSampler";
    r = device.CreateSampler(sd, clampNearestSampler_);
    if (!r.ok()) return r;

    const rhi::ShaderLanguage lang = caps.shaderLanguage;

    auto createComputePso = [&](rhi::Handle<rhi::Shader> cs, rhi::Handle<rhi::PipelineLayout> pl,
                                const char* name, rhi::Handle<rhi::Pipeline>& outPso) -> rhi::Result {
        rhi::PipelineDesc pd{};
        pd.type = rhi::PipelineType::Compute;
        pd.computeShader = cs;
        pd.layout = pl;
        pd.debugName = name;
        return device.CreatePipeline(pd, outPso);
    };

    // 2. Particle Simulation Compute PSO
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kParticleSimCompSpv), "main",
         "ParticleSimCS"},
        simCs_);
    if (!r.ok()) return r;
    {
        std::array<rhi::BindingLayoutItem, 6> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "ParticleSimBL"}, simBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{simBL_};
        r = device.CreatePipelineLayout({lays, 0, "ParticleSimPL"}, simPL_);
        if (!r.ok()) return r;
        r = createComputePso(simCs_, simPL_, "ParticleSimPSO", simPso_);
        if (!r.ok()) return r;
    }

    // 3. Particle Emission Compute PSO
    r = device.CreateShader(
        {rhi::ShaderStage::Compute, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kParticleEmitCompSpv), "main",
         "ParticleEmitCS"},
        emitCs_);
    if (!r.ok()) return r;
    {
        std::array<rhi::BindingLayoutItem, 7> items{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({items, "ParticleEmitBL"}, emitBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{emitBL_};
        r = device.CreatePipelineLayout({lays, 0, "ParticleEmitPL"}, emitPL_);
        if (!r.ok()) return r;
        r = createComputePso(emitCs_, emitPL_, "ParticleEmitPSO", emitPso_);
        if (!r.ok()) return r;
    }

    // 4. Soft-Particle Billboard Graphics PSOs (Alpha + Additive)
    r = device.CreateShader(
        {rhi::ShaderStage::Vertex, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kParticleBillboardVertSpv), "main",
         "ParticleBillboardVS"},
        drawVs_);
    if (!r.ok()) return r;
    r = device.CreateShader(
        {rhi::ShaderStage::Fragment, lang,
         compiled_shaders::SpvBytes(compiled_shaders::kParticleBillboardFragSpv), "main",
         "ParticleBillboardFS"},
        drawFs_);
    if (!r.ok()) return r;
    {
        const rhi::ShaderStageFlags vsFs =
            rhi::ShaderStageFlags::Vertex | rhi::ShaderStageFlags::Fragment;
        std::array<rhi::BindingLayoutItem, 6> items{{
            {0, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {1, rhi::BindingType::UniformBuffer, 1, vsFs, false, {}},
            {2, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
            {3, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
            {4, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Fragment, false, {}},
            {5, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Fragment, false, {}},
        }};
        r = device.CreateBindingLayout({items, "ParticleDrawBL"}, drawBL_);
        if (!r.ok()) return r;
        std::array<rhi::Handle<rhi::BindingLayout>, 1> lays{drawBL_};
        r = device.CreatePipelineLayout({lays, 0, "ParticleDrawPL"}, drawPL_);
        if (!r.ok()) return r;

        std::array<rhi::Format, 1> colorFmts{hdrFormat};
        auto createDrawPso = [&](bool additive, const char* name,
                                 rhi::Handle<rhi::Pipeline>& outPso) -> rhi::Result {
            rhi::BlendTargetState bt{};
            bt.blendEnable = true;
            bt.srcColor = rhi::BlendFactor::SrcAlpha;
            bt.dstColor = additive ? rhi::BlendFactor::One : rhi::BlendFactor::OneMinusSrcAlpha;
            bt.colorOp = rhi::BlendOp::Add;
            bt.srcAlpha = rhi::BlendFactor::One;
            bt.dstAlpha = rhi::BlendFactor::OneMinusSrcAlpha;
            bt.alphaOp = rhi::BlendOp::Add;
            bt.writeMask = 0x0Fu;
            std::array<rhi::BlendTargetState, 1> blendTargets{bt};

            rhi::PipelineDesc pd{};
            pd.type = rhi::PipelineType::Graphics;
            pd.vertexShader = drawVs_;
            pd.fragmentShader = drawFs_;
            pd.layout = drawPL_;
            pd.topology = rhi::PrimitiveTopology::TriangleList;
            pd.rasterizer.cullMode = rhi::CullMode::None;
            pd.rasterizer.frontFace = rhi::FrontFace::CounterClockwise;
            pd.depthStencil.depthTest = false;
            pd.depthStencil.depthWrite = false;
            pd.blend.targets = blendTargets;
            pd.renderTargetFormats = colorFmts;
            pd.depthFormat = rhi::Format::Undefined;
            pd.debugName = name;
            return device.CreatePipeline(pd, outPso);
        };

        r = createDrawPso(false, "ParticleAlphaPSO", alphaDrawPso_);
        if (!r.ok()) return r;
        r = createDrawPso(true, "ParticleAdditivePSO", addDrawPso_);
        if (!r.ok()) return r;
    }

    supported_ = true;
    poolInitialized_ = false;
    resetPending_ = false;
    buffersInDrawRead_ = false;
    return rhi::Result::Success();
}

void ParticlePass::Shutdown() {
    if (!device_) return;
    auto destroyP = [&](auto& h) {
        if (h.IsValid()) {
            (void)device_->Destroy(h);
            h = {};
        }
    };
    destroyP(alphaDrawPso_);
    destroyP(addDrawPso_);
    destroyP(drawPL_);
    destroyP(drawBL_);
    destroyP(drawVs_);
    destroyP(drawFs_);
    destroyP(emitPso_);
    destroyP(emitPL_);
    destroyP(emitBL_);
    destroyP(emitCs_);
    destroyP(simPso_);
    destroyP(simPL_);
    destroyP(simBL_);
    destroyP(simCs_);
    destroyP(clampNearestSampler_);
    destroyP(countersBuf_);
    destroyP(aliveAddBuf_);
    destroyP(aliveAlphaBuf_);
    destroyP(deadListBuf_);
    destroyP(particlePoolBuf_);
    supported_ = false;
    poolInitialized_ = false;
    resetPending_ = false;
    buffersInDrawRead_ = false;
    device_ = nullptr;
}

rhi::Result ParticlePass::RecordSimAndEmit(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                           rhi::Handle<rhi::Buffer> frameUbo,
                                           rhi::Handle<rhi::Buffer> emitterSsbo,
                                           uint32_t totalRequestedSpawns) {
    if (!supported_ || !device_) return rhi::Result::Success();

    const bool clearPool = (!poolInitialized_ || resetPending_);
    const rhi::ResourceState prevPoolState =
        !poolInitialized_ ? rhi::ResourceState::Undefined
                          : (buffersInDrawRead_ ? rhi::ResourceState::StorageRead
                                                : rhi::ResourceState::StorageReadWrite);
    const rhi::ResourceState prevDeadState =
        !poolInitialized_ ? rhi::ResourceState::Undefined : rhi::ResourceState::StorageReadWrite;
    const rhi::ResourceState prevCounterState =
        !poolInitialized_ ? rhi::ResourceState::Undefined
                          : (buffersInDrawRead_ ? rhi::ResourceState::IndirectArgument
                                                : rhi::ResourceState::StorageReadWrite);

    auto makeBufBarrier = [](rhi::Handle<rhi::Buffer> buf, rhi::ResourceState before,
                             rhi::ResourceState after) {
        rhi::BarrierDesc b{};
        b.buffer = buf;
        b.before = before;
        b.after = after;
        return b;
    };

    // 1. Clear atomic counters (& full particle pool on Frame 0 or explicit reset)
    {
        std::array<rhi::BarrierDesc, 2> preClear{};
        uint32_t bc = 0u;
        preClear[bc++] = makeBufBarrier(countersBuf_, prevCounterState, rhi::ResourceState::CopyDst);
        if (clearPool) {
            preClear[bc++] =
                makeBufBarrier(particlePoolBuf_, prevPoolState, rhi::ResourceState::CopyDst);
        }
        cl.ResourceBarriers({preClear.data(), bc});
    }

    cl.ClearBuffer(countersBuf_, 0u, 64u, 0u);
    if (clearPool) {
        cl.ClearBuffer(particlePoolBuf_, 0u, uint64_t{kMaxParticles} * kParticleStrideBytes, 0u);
        poolInitialized_ = true;
        resetPending_ = false;
    }

    // 2. Transition all GPU particle buffers to StorageReadWrite for Simulation Compute
    {
        std::array<rhi::BarrierDesc, 5> toUav{{
            makeBufBarrier(particlePoolBuf_,
                           clearPool ? rhi::ResourceState::CopyDst : prevPoolState,
                           rhi::ResourceState::StorageReadWrite),
            makeBufBarrier(deadListBuf_, prevDeadState, rhi::ResourceState::StorageReadWrite),
            makeBufBarrier(aliveAlphaBuf_, prevPoolState, rhi::ResourceState::StorageReadWrite),
            makeBufBarrier(aliveAddBuf_, prevPoolState, rhi::ResourceState::StorageReadWrite),
            makeBufBarrier(countersBuf_, rhi::ResourceState::CopyDst,
                           rhi::ResourceState::StorageReadWrite),
        }};
        cl.ResourceBarriers(toUav);
    }

    // 3. Dispatch Particle Simulation Compute (advances alive particles + rebuilds dead list)
    {
        std::array<rhi::BindingItem, 6> items{};
        items[0].binding = 0;
        items[0].buffer = frameUbo;
        items[0].size = sizeof(ParticleFrameUniformBlock);
        items[1].binding = 1;
        items[1].buffer = particlePoolBuf_;
        items[1].size = uint64_t{kMaxParticles} * kParticleStrideBytes;
        items[2].binding = 2;
        items[2].buffer = deadListBuf_;
        items[2].size = uint64_t{kMaxParticles} * sizeof(uint32_t);
        items[3].binding = 3;
        items[3].buffer = aliveAlphaBuf_;
        items[3].size = uint64_t{kMaxParticles} * sizeof(uint32_t);
        items[4].binding = 4;
        items[4].buffer = aliveAddBuf_;
        items[4].size = uint64_t{kMaxParticles} * sizeof(uint32_t);
        items[5].binding = 5;
        items[5].buffer = countersBuf_;
        items[5].size = 64u;

        rhi::Handle<rhi::BindingSet> simSet{};
        rhi::Result r = descCache.AcquireOrUpdateSet({simBL_, items, "ParticleSimBS"}, 0, simSet);
        if (!r.ok()) return r;

        cl.SetPipeline(simPso_);
        cl.SetBindingSet(0, simSet);
        cl.Dispatch((kMaxParticles + 63u) / 64u, 1u, 1u);
    }

    // 4. Optional Particle Emission Compute (pops guaranteed-valid dead slots + appends to alive lists)
    if (totalRequestedSpawns > 0u && emitterSsbo.IsValid()) {
        std::array<rhi::BarrierDesc, 5> uavToUav{{
            makeBufBarrier(particlePoolBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::StorageReadWrite),
            makeBufBarrier(deadListBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::StorageReadWrite),
            makeBufBarrier(aliveAlphaBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::StorageReadWrite),
            makeBufBarrier(aliveAddBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::StorageReadWrite),
            makeBufBarrier(countersBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::StorageReadWrite),
        }};
        cl.ResourceBarriers(uavToUav);

        std::array<rhi::BindingItem, 7> items{};
        items[0].binding = 0;
        items[0].buffer = frameUbo;
        items[0].size = sizeof(ParticleFrameUniformBlock);
        items[1].binding = 1;
        items[1].buffer = particlePoolBuf_;
        items[1].size = uint64_t{kMaxParticles} * kParticleStrideBytes;
        items[2].binding = 2;
        items[2].buffer = deadListBuf_;
        items[2].size = uint64_t{kMaxParticles} * sizeof(uint32_t);
        items[3].binding = 3;
        items[3].buffer = aliveAlphaBuf_;
        items[3].size = uint64_t{kMaxParticles} * sizeof(uint32_t);
        items[4].binding = 4;
        items[4].buffer = aliveAddBuf_;
        items[4].size = uint64_t{kMaxParticles} * sizeof(uint32_t);
        items[5].binding = 5;
        items[5].buffer = countersBuf_;
        items[5].size = 64u;
        items[6].binding = 6;
        items[6].buffer = emitterSsbo;
        items[6].size = uint64_t{kMaxEmitters} * sizeof(GpuParticleEmitterData);

        rhi::Handle<rhi::BindingSet> emitSet{};
        rhi::Result r = descCache.AcquireOrUpdateSet({emitBL_, items, "ParticleEmitBS"}, 0, emitSet);
        if (!r.ok()) return r;

        cl.SetPipeline(emitPso_);
        cl.SetBindingSet(0, emitSet);
        cl.Dispatch((totalRequestedSpawns + 63u) / 64u, 1u, 1u);
    }

    // 5. Transition GPU buffers for pure GPU DrawIndirect + Vertex Shader reads
    {
        std::array<rhi::BarrierDesc, 4> toDraw{{
            makeBufBarrier(particlePoolBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::StorageRead),
            makeBufBarrier(aliveAlphaBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::StorageRead),
            makeBufBarrier(aliveAddBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::StorageRead),
            makeBufBarrier(countersBuf_, rhi::ResourceState::StorageReadWrite,
                           rhi::ResourceState::IndirectArgument),
        }};
        cl.ResourceBarriers(toDraw);
        buffersInDrawRead_ = true;
    }

    return rhi::Result::Success();
}

rhi::Result ParticlePass::RecordDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                     rhi::Handle<rhi::Buffer> cameraUbo,
                                     rhi::Handle<rhi::Buffer> frameUbo,
                                     rhi::Handle<rhi::TextureView> sceneDepthView,
                                     uint32_t viewportWidth, uint32_t viewportHeight) {
    if (!supported_ || !device_) return rhi::Result::Success();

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

    auto drawBucket = [&](rhi::Handle<rhi::Pipeline> pso, rhi::Handle<rhi::Buffer> aliveBuf,
                          uint64_t indirectOffset, const char* bsName) -> rhi::Result {
        std::array<rhi::BindingItem, 6> items{};
        items[0].binding = 0;
        items[0].buffer = cameraUbo;
        items[1].binding = 1;
        items[1].buffer = frameUbo;
        items[1].size = sizeof(ParticleFrameUniformBlock);
        items[2].binding = 2;
        items[2].buffer = particlePoolBuf_;
        items[2].size = uint64_t{kMaxParticles} * kParticleStrideBytes;
        items[3].binding = 3;
        items[3].buffer = aliveBuf;
        items[3].size = uint64_t{kMaxParticles} * sizeof(uint32_t);
        items[4].binding = 4;
        items[4].textureView = sceneDepthView;
        items[5].binding = 5;
        items[5].sampler = clampNearestSampler_;

        rhi::Handle<rhi::BindingSet> drawSet{};
        rhi::Result r = descCache.AcquireOrUpdateSet({drawBL_, items, bsName}, 0, drawSet);
        if (!r.ok()) return r;

        cl.SetPipeline(pso);
        cl.SetBindingSet(0, drawSet);
        cl.DrawIndirect(countersBuf_, indirectOffset, 1u, 16u);
        return rhi::Result::Success();
    };

    // Draw Alpha-blended particles (spray/foam/rain) first, then HDR Additive sparks/glows
    rhi::Result r = drawBucket(alphaDrawPso_, aliveAlphaBuf_, 16u, "ParticleDrawAlphaBS");
    if (!r.ok()) return r;
    return drawBucket(addDrawPso_, aliveAddBuf_, 32u, "ParticleDrawAddBS");
}

}  // namespace renderer::passes
