#pragma once

#include <cstdint>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/renderer/passes/particle_pass.h"

namespace engine::vfx {

struct ParticleSystemStats {
    uint32_t activeEmitters = 0u;
    uint32_t pendingBursts = 0u;
    uint32_t totalSpawnsLastFrame = 0u;
    uint32_t cappedSpawnsLastFrame = 0u;
};

// E9 / M24: Pure C++20 ECS -> GPU Compute particle submission manager (ENG-C-01 / ENG-C-11).
// Accumulates fractional spawn rates, queues one-shot gameplay bursts, and constructs tightly
// budgeted ParticleEmitterInput lists for SceneRenderer with zero WaitIdle and zero CPU readback.
class ParticleSystem {
public:
    static constexpr uint32_t kMaxFrameSpawns = renderer::passes::ParticlePass::kMaxParticles;

    void Reset();

    // Queue an immediate one-shot world-space burst (e.g., Sea-Beacon starburst, crate splash)
    void SpawnBurst(const Vec3& worldPos, uint32_t count, const float colorStartRgb[3],
                    float speed = 4.2f, float size = 0.14f, bool additive = true,
                    float gravityScale = 0.45f, float lifeSec = 1.15f,
                    bool oceanBounce = false);

    // Evaluates all active ECS ParticleEmitterComponents + queued bursts for this frame
    void BuildFrameEmitters(ecs::World& world, float dtSeconds,
                            std::vector<renderer::passes::ParticleEmitterInput>& outEmitters);

    const ParticleSystemStats& GetStats() const noexcept { return stats_; }

    // Ready-to-use Harbor Showcase presets
    static ecs::ParticleEmitterComponent MakeOceanSprayPreset();
    static ecs::ParticleEmitterComponent MakeStormRainPreset();
    static ecs::ParticleEmitterComponent MakeOrrerySparksPreset();

private:
    std::vector<renderer::passes::ParticleEmitterInput> queuedBursts_;
    uint32_t seedCounter_ = 101u;
    ParticleSystemStats stats_{};
};

}  // namespace engine::vfx
