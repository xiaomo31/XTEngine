#pragma once

#include <cstdint>
#include <span>

#include "engine/rhi/core/descriptor_cache.h"
#include "engine/rhi/core/device.h"

namespace renderer::passes {

constexpr uint32_t kParticleFlagAdditive = 1u << 0u;
constexpr uint32_t kParticleFlagVelocityStretch = 1u << 1u;
constexpr uint32_t kParticleFlagOceanBounce = 1u << 2u;
constexpr uint32_t kParticleFlagCameraAnchored = 1u << 3u;

// High-level emitter submission descriptor uploaded per frame to GPU Compute (ENG-E9 / RA-M24)
struct ParticleEmitterInput {
    float position[3] = {0.0f, 1.0f, 0.0f};
    uint32_t spawnCount = 0u;  // Exact integer particles to spawn this frame
    float initialVelocity[3] = {0.0f, 2.5f, 0.0f};
    float velocitySpread = 1.2f;
    float spawnHalfExtents[3] = {0.25f, 0.10f, 0.25f};
    float gravityScale = 1.0f;
    float minLife = 0.6f;
    float maxLife = 1.6f;
    float sizeStart = 0.08f;
    float sizeEnd = 0.22f;
    float colorStart[4] = {0.92f, 0.96f, 1.0f, 0.85f};
    float colorEnd[4] = {0.72f, 0.88f, 1.0f, 0.0f};
    float drag = 0.35f;
    float softDepthFade = 0.35f;
    float stretchScale = 1.0f;
    uint32_t flags = 0u;
    uint32_t seed = 1u;
};

struct alignas(16) GpuParticleEmitterData {
    float posSpawn[4]{};      // xyz = world pos, w = uintBitsToFloat(spawnStart)
    float velSpread[4]{};     // xyz = initial velocity, w = velocitySpread
    float spawnBox[4]{};      // xyz = spawn half-extents, w = gravityScale
    float lifeSize[4]{};      // x = minLife, y = maxLife, z = sizeStart, w = sizeEnd
    float colorStart[4]{};    // rgba
    float colorEnd[4]{};      // rgba
    float physicsFlags[4]{};  // x = drag, y = softDepthFade, z = stretchScale, w = uintBitsToFloat(flags)
    uint32_t countsSeed[4]{}; // x = spawnCount, y = seed, z = 0, w = 0
};
static_assert(sizeof(GpuParticleEmitterData) == 128u, "GpuParticleEmitterData must be 128 bytes");

struct alignas(16) ParticleFrameUniformBlock {
    float simParams[4] = {1.0f / 60.0f, -0.35f, 0.0f, 0.0f};  // dt, waterLevel, windX, windZ
    float cameraPosTime[4] = {0.0f, 0.0f, 0.0f, 0.0f};        // camPos.xyz, timeSec
    float cameraRight[4] = {1.0f, 0.0f, 0.0f, 0.0f};          // camRight.xyz, debugHeatmap
    float cameraUp[4] = {0.0f, 1.0f, 0.0f, 32768.0f};         // camUp.xyz, maxParticles
    uint32_t counts[4] = {0u, 0u, 1u, 0u};  // emitterCount, totalSpawns, frameSeed, resetFlag
};
static_assert(sizeof(ParticleFrameUniformBlock) == 80u,
              "ParticleFrameUniformBlock must be 80 bytes");

// M24 / E9: Zero-CPU-readback GPU Compute Particle Simulation, Emission & Soft-Particle DrawIndirect Pass
class ParticlePass {
public:
    static constexpr uint32_t kMaxParticles = 32768u;
    static constexpr uint32_t kMaxEmitters = 64u;
    static constexpr uint32_t kParticleStrideBytes = 80u;  // 5 * vec4

    rhi::Result Initialize(rhi::Device& device, rhi::Format hdrFormat);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    void RequestReset() noexcept { resetPending_ = true; }

    // Builds packed GPU emitter array & returns total spawns requested this frame
    static uint32_t PackEmitters(std::span<const ParticleEmitterInput> inputs,
                                 GpuParticleEmitterData* outGpuEmitters, uint32_t maxOut,
                                 uint32_t& outEmitterCount) noexcept;

    // Compute pass: resets counters -> simulates alive particles -> emits new particles -> prepares DrawIndirect
    rhi::Result RecordSimAndEmit(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                 rhi::Handle<rhi::Buffer> frameUbo,
                                 rhi::Handle<rhi::Buffer> emitterSsbo,
                                 uint32_t totalRequestedSpawns);

    // Graphics pass: draws Alpha + Additive particles via pure GPU DrawIndirect with depth soft fade
    rhi::Result RecordDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                           rhi::Handle<rhi::Buffer> cameraUbo,
                           rhi::Handle<rhi::Buffer> frameUbo,
                           rhi::Handle<rhi::TextureView> sceneDepthView,
                           uint32_t viewportWidth, uint32_t viewportHeight);

    rhi::Handle<rhi::Buffer> GetCountersBuffer() const noexcept { return countersBuf_; }

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool poolInitialized_ = false;
    bool resetPending_ = false;
    bool buffersInDrawRead_ = false;

    rhi::Handle<rhi::Buffer> particlePoolBuf_{};
    rhi::Handle<rhi::Buffer> deadListBuf_{};
    rhi::Handle<rhi::Buffer> aliveAlphaBuf_{};
    rhi::Handle<rhi::Buffer> aliveAddBuf_{};
    rhi::Handle<rhi::Buffer> countersBuf_{};
    rhi::Handle<rhi::Sampler> clampNearestSampler_{};

    // Compute PSOs
    rhi::Handle<rhi::Shader> simCs_{};
    rhi::Handle<rhi::BindingLayout> simBL_{};
    rhi::Handle<rhi::PipelineLayout> simPL_{};
    rhi::Handle<rhi::Pipeline> simPso_{};

    rhi::Handle<rhi::Shader> emitCs_{};
    rhi::Handle<rhi::BindingLayout> emitBL_{};
    rhi::Handle<rhi::PipelineLayout> emitPL_{};
    rhi::Handle<rhi::Pipeline> emitPso_{};

    // Graphics PSOs (Alpha-blended & Additive-blended soft billboards)
    rhi::Handle<rhi::Shader> drawVs_{};
    rhi::Handle<rhi::Shader> drawFs_{};
    rhi::Handle<rhi::BindingLayout> drawBL_{};
    rhi::Handle<rhi::PipelineLayout> drawPL_{};
    rhi::Handle<rhi::Pipeline> alphaDrawPso_{};
    rhi::Handle<rhi::Pipeline> addDrawPso_{};
};

}  // namespace renderer::passes
