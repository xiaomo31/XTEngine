#include "engine/vfx/particle_system.h"

#include <algorithm>
#include <cmath>

namespace engine::vfx {

void ParticleSystem::Reset() {
    queuedBursts_.clear();
    stats_ = {};
}

void ParticleSystem::SpawnBurst(const Vec3& worldPos, uint32_t count, const float colorStartRgb[3],
                                float speed, float size, bool additive, float gravityScale,
                                float lifeSec, bool oceanBounce) {
    if (count == 0u || !colorStartRgb) return;
    if (queuedBursts_.size() >= renderer::passes::ParticlePass::kMaxEmitters) return;

    renderer::passes::ParticleEmitterInput in{};
    in.position[0] = worldPos.x;
    in.position[1] = worldPos.y;
    in.position[2] = worldPos.z;
    in.spawnCount = std::min(count, kMaxFrameSpawns);
    in.initialVelocity[0] = 0.0f;
    in.initialVelocity[1] = speed * 0.48f;
    in.initialVelocity[2] = 0.0f;
    in.velocitySpread = std::max(0.2f, speed);
    in.spawnHalfExtents[0] = 0.16f;
    in.spawnHalfExtents[1] = 0.16f;
    in.spawnHalfExtents[2] = 0.16f;
    in.gravityScale = gravityScale;
    in.minLife = std::max(0.15f, lifeSec * 0.65f);
    in.maxLife = std::max(in.minLife, lifeSec * 1.35f);
    in.sizeStart = std::max(0.02f, size);
    in.sizeEnd = std::max(0.01f, size * (additive ? 0.25f : 1.75f));
    const float hdrBoost = additive ? 2.6f : 1.0f;
    in.colorStart[0] = colorStartRgb[0] * hdrBoost;
    in.colorStart[1] = colorStartRgb[1] * hdrBoost;
    in.colorStart[2] = colorStartRgb[2] * hdrBoost;
    in.colorStart[3] = additive ? 0.96f : 0.85f;
    in.colorEnd[0] = colorStartRgb[0] * (additive ? 1.1f : 0.85f);
    in.colorEnd[1] = colorStartRgb[1] * (additive ? 1.1f : 0.90f);
    in.colorEnd[2] = colorStartRgb[2] * (additive ? 1.1f : 0.95f);
    in.colorEnd[3] = 0.0f;
    in.drag = additive ? 1.15f : 0.65f;
    in.softDepthFade = 0.30f;
    in.stretchScale = additive ? 2.4f : 1.0f;
    in.flags = (additive ? renderer::passes::kParticleFlagAdditive : 0u) |
               (additive ? renderer::passes::kParticleFlagVelocityStretch : 0u) |
               (oceanBounce ? renderer::passes::kParticleFlagOceanBounce : 0u);
    in.seed = ++seedCounter_;
    queuedBursts_.push_back(in);
}

void ParticleSystem::BuildFrameEmitters(
    ecs::World& world, float dtSeconds,
    std::vector<renderer::passes::ParticleEmitterInput>& outEmitters) {
    outEmitters.clear();
    const float dt = std::clamp(dtSeconds, 0.0f, 0.1f);
    uint32_t totalSpawns = 0u;
    uint32_t cappedSpawns = 0u;
    uint32_t activeCount = 0u;

    auto pushCapped = [&](renderer::passes::ParticleEmitterInput& item) {
        if (item.spawnCount == 0u) return;
        if (outEmitters.size() >= renderer::passes::ParticlePass::kMaxEmitters) {
            cappedSpawns += item.spawnCount;
            return;
        }
        const uint32_t budgetLeft =
            (totalSpawns < kMaxFrameSpawns) ? (kMaxFrameSpawns - totalSpawns) : 0u;
        if (budgetLeft == 0u) {
            cappedSpawns += item.spawnCount;
            return;
        }
        if (item.spawnCount > budgetLeft) {
            cappedSpawns += (item.spawnCount - budgetLeft);
            item.spawnCount = budgetLeft;
        }
        totalSpawns += item.spawnCount;
        outEmitters.push_back(item);
    };

    // 1. Collect all active ECS ParticleEmitterComponents
    world.ForEach<ecs::ParticleEmitterComponent>(
        [&](ecs::EntityId eid, ecs::ParticleEmitterComponent& pe) {
            if (!pe.active && pe.pendingBurstCount == 0u) return;
            ++activeCount;

            uint32_t spawns = pe.pendingBurstCount;
            pe.pendingBurstCount = 0u;
            if (pe.active && pe.spawnRatePerSec > 0.0f && dt > 0.0f) {
                pe.spawnAccumulator += pe.spawnRatePerSec * dt;
                const uint32_t rateSpawns = static_cast<uint32_t>(std::floor(pe.spawnAccumulator));
                pe.spawnAccumulator -= static_cast<float>(rateSpawns);
                spawns += rateSpawns;
            }
            if (spawns == 0u) return;

            Vec3 pos{0.0f, 0.0f, 0.0f};
            if (const auto* tr = world.TryGet<ecs::TransformComponent>(eid)) {
                pos = pe.cameraAnchored ? tr->position : tr->worldMatrix.ExtractTranslation();
            }

            renderer::passes::ParticleEmitterInput in{};
            in.position[0] = pos.x;
            in.position[1] = pos.y;
            in.position[2] = pos.z;
            in.spawnCount = spawns;
            in.initialVelocity[0] = pe.initialVelocity.x;
            in.initialVelocity[1] = pe.initialVelocity.y;
            in.initialVelocity[2] = pe.initialVelocity.z;
            in.velocitySpread = pe.velocitySpread;
            in.spawnHalfExtents[0] = pe.spawnHalfExtents.x;
            in.spawnHalfExtents[1] = pe.spawnHalfExtents.y;
            in.spawnHalfExtents[2] = pe.spawnHalfExtents.z;
            in.gravityScale = pe.gravityScale;
            in.minLife = pe.minLife;
            in.maxLife = pe.maxLife;
            in.sizeStart = pe.sizeStart;
            in.sizeEnd = pe.sizeEnd;
            for (int c = 0; c < 4; ++c) {
                in.colorStart[c] = pe.colorStart[c];
                in.colorEnd[c] = pe.colorEnd[c];
            }
            in.drag = pe.drag;
            in.softDepthFade = pe.softDepthFade;
            in.stretchScale = pe.stretchScale;
            in.flags =
                (pe.additiveBlend ? renderer::passes::kParticleFlagAdditive : 0u) |
                (pe.velocityStretch ? renderer::passes::kParticleFlagVelocityStretch : 0u) |
                (pe.oceanBounce ? renderer::passes::kParticleFlagOceanBounce : 0u) |
                (pe.cameraAnchored ? renderer::passes::kParticleFlagCameraAnchored : 0u);
            in.seed = ++seedCounter_ ^ (eid.index * 7919u + 31u);
            pushCapped(in);
        });

    // 2. Drain queued one-shot bursts
    const uint32_t burstCount = static_cast<uint32_t>(queuedBursts_.size());
    for (auto& b : queuedBursts_) {
        pushCapped(b);
    }
    queuedBursts_.clear();

    stats_.activeEmitters = activeCount;
    stats_.pendingBursts = burstCount;
    stats_.totalSpawnsLastFrame = totalSpawns;
    stats_.cappedSpawnsLastFrame = cappedSpawns;
}

ecs::ParticleEmitterComponent ParticleSystem::MakeOceanSprayPreset() {
    ecs::ParticleEmitterComponent pe{};
    pe.active = true;
    pe.spawnRatePerSec = 110.0f;
    pe.minLife = 0.55f;
    pe.maxLife = 1.25f;
    pe.initialVelocity = {0.0f, 1.85f, 0.0f};
    pe.velocitySpread = 1.45f;
    pe.spawnHalfExtents = {0.75f, 0.14f, 1.10f};
    pe.gravityScale = 0.95f;
    pe.drag = 0.80f;
    pe.sizeStart = 0.09f;
    pe.sizeEnd = 0.34f;
    pe.colorStart[0] = 0.90f;
    pe.colorStart[1] = 0.96f;
    pe.colorStart[2] = 1.00f;
    pe.colorStart[3] = 0.72f;
    pe.colorEnd[0] = 0.78f;
    pe.colorEnd[1] = 0.90f;
    pe.colorEnd[2] = 0.98f;
    pe.colorEnd[3] = 0.0f;
    pe.softDepthFade = 0.45f;
    pe.stretchScale = 1.0f;
    pe.additiveBlend = false;
    pe.velocityStretch = false;
    pe.oceanBounce = true;
    pe.cameraAnchored = false;
    return pe;
}

ecs::ParticleEmitterComponent ParticleSystem::MakeStormRainPreset() {
    ecs::ParticleEmitterComponent pe{};
    pe.active = false;  // Enabled automatically on STORMY NIGHT weather preset
    pe.spawnRatePerSec = 2400.0f;
    pe.minLife = 0.70f;
    pe.maxLife = 1.15f;
    pe.initialVelocity = {2.4f, -15.5f, 1.6f};
    pe.velocitySpread = 1.1f;
    pe.spawnHalfExtents = {14.5f, 2.0f, 14.5f};
    pe.gravityScale = 0.55f;
    pe.drag = 0.05f;
    pe.sizeStart = 0.018f;
    pe.sizeEnd = 0.016f;
    pe.colorStart[0] = 0.72f;
    pe.colorStart[1] = 0.84f;
    pe.colorStart[2] = 0.98f;
    pe.colorStart[3] = 0.62f;
    pe.colorEnd[0] = 0.68f;
    pe.colorEnd[1] = 0.80f;
    pe.colorEnd[2] = 0.96f;
    pe.colorEnd[3] = 0.0f;
    pe.softDepthFade = 0.25f;
    pe.stretchScale = 11.5f;
    pe.additiveBlend = false;
    pe.velocityStretch = true;
    pe.oceanBounce = false;
    pe.cameraAnchored = true;
    return pe;
}

ecs::ParticleEmitterComponent ParticleSystem::MakeOrrerySparksPreset() {
    ecs::ParticleEmitterComponent pe{};
    pe.active = true;
    pe.spawnRatePerSec = 55.0f;
    pe.minLife = 1.0f;
    pe.maxLife = 2.2f;
    pe.initialVelocity = {0.0f, 1.1f, 0.0f};
    pe.velocitySpread = 1.1f;
    pe.spawnHalfExtents = {0.85f, 0.45f, 0.85f};
    pe.gravityScale = -0.18f;  // Gently floats upward!
    pe.drag = 0.65f;
    pe.sizeStart = 0.07f;
    pe.sizeEnd = 0.015f;
    pe.colorStart[0] = 2.6f;
    pe.colorStart[1] = 1.85f;
    pe.colorStart[2] = 0.65f;
    pe.colorStart[3] = 0.92f;
    pe.colorEnd[0] = 0.55f;
    pe.colorEnd[1] = 1.80f;
    pe.colorEnd[2] = 2.20f;
    pe.colorEnd[3] = 0.0f;
    pe.softDepthFade = 0.30f;
    pe.stretchScale = 1.0f;
    pe.additiveBlend = true;
    pe.velocityStretch = false;
    pe.oceanBounce = false;
    pe.cameraAnchored = false;
    return pe;
}

}  // namespace engine::vfx
