#include "engine/ai/boids_system.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace engine::ai {
namespace {

Quat LookRotationWithBank(const Vec3& forward, float bankRad) noexcept {
    const Vec3 f = Normalize(forward, {0.0f, 0.0f, 1.0f});
    const float yaw = std::atan2(f.x, f.z);
    const float horiz = std::sqrt(f.x * f.x + f.z * f.z);
    const float pitch = -std::atan2(f.y, std::max(horiz, 1e-4f));
    const Quat qYaw = Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, yaw);
    const Quat qPitch = Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, std::clamp(pitch, -0.55f, 0.55f));
    const Quat qRoll = Quat::FromAxisAngle({0.0f, 0.0f, 1.0f}, std::clamp(bankRad, -0.55f, 0.55f));
    return Quat::Normalize(Quat::Multiply(Quat::Multiply(qYaw, qPitch), qRoll));
}

}  // namespace

void BoidsSystem::Update(ecs::World& world, const physics::PhysicsWorld& physics, float dtSeconds,
                         JobSystem* jobs) {
    const auto t0 = std::chrono::steady_clock::now();
    const float dt = std::clamp(dtSeconds, 0.0f, 0.1f);
    snaps_.clear();

    auto* pool = world.TryGetPool<ecs::BoidAgentComponent>();
    if (!pool || pool->Size() == 0u || dt <= 1e-6f) {
        stats_.activeBoids = 0u;
        stats_.lastUpdateMs = 0.0f;
        return;
    }

    // Query ocean water level for safe minimum sea clearance
    float waterLevel = -0.35f;
    world.ForEach<ecs::OceanComponent>([&](ecs::EntityId, const ecs::OceanComponent& oc) {
        if (oc.enabled) waterLevel = oc.waterLevel;
    });

    // Collect active boids in deterministic EntityId order
    std::vector<ecs::EntityId> sortedEnts;
    sortedEnts.reserve(pool->Size());
    for (ecs::EntityId e : pool->Entities()) {
        if (!world.IsAlive(e)) continue;
        const auto* b = world.TryGet<ecs::BoidAgentComponent>(e);
        if (b && b->enabled && world.TryGet<ecs::TransformComponent>(e)) {
            sortedEnts.push_back(e);
        }
    }
    std::sort(sortedEnts.begin(), sortedEnts.end(),
              [](ecs::EntityId a, ecs::EntityId b) { return a.index < b.index; });

    const uint32_t count = static_cast<uint32_t>(sortedEnts.size());
    if (count == 0u) {
        stats_.activeBoids = 0u;
        stats_.lastUpdateMs = 0.0f;
        return;
    }

    snaps_.resize(count);
    outputs_.resize(count);
    for (uint32_t i = 0u; i < count; ++i) {
        const ecs::EntityId e = sortedEnts[i];
        const auto* tr = world.TryGet<ecs::TransformComponent>(e);
        const auto* b = world.TryGet<ecs::BoidAgentComponent>(e);
        Snapshot& s = snaps_[i];
        s.entity = e;
        s.flockId = b->flockId;
        s.pos = tr->position;
        s.vel = b->velocity;
        if (LengthSq(s.vel) < 0.01f) s.vel = {b->minSpeed, 0.0f, 0.5f};
        s.minSpeed = std::max(0.5f, b->minSpeed);
        s.maxSpeed = std::max(s.minSpeed + 0.5f, b->maxSpeed);
        s.neighborR = std::max(1.0f, b->neighborRadius);
        s.sepR = std::clamp(b->separationRadius, 0.35f, s.neighborR);
        s.sepW = b->separationWeight;
        s.aliW = b->alignmentWeight;
        s.cohW = b->cohesionWeight;
        s.homeCenter = b->homeCenter;
        s.homeRadius = std::max(4.0f, b->homeRadius);
        s.minAlt = b->minAltitude;
        s.maxAlt = std::max(b->minAltitude + 2.0f, b->maxAltitude);
    }

    auto computeRange = [&](uint32_t begin, uint32_t end) {
        for (uint32_t i = begin; i < end; ++i) {
            const Snapshot& self = snaps_[i];
            const float neighR2 = self.neighborR * self.neighborR;
            const float sepR2 = self.sepR * self.sepR;

            Vec3 sepAcc{};
            Vec3 aliSum{};
            Vec3 cohSum{};
            uint32_t neighCount = 0u;

            for (uint32_t j = 0u; j < count; ++j) {
                if (i == j) continue;
                const Snapshot& other = snaps_[j];
                if (other.flockId != self.flockId) continue;
                const Vec3 diff = self.pos - other.pos;
                const float d2 = LengthSq(diff);
                if (d2 > neighR2 || d2 < 1e-6f) continue;

                ++neighCount;
                aliSum += other.vel;
                cohSum += other.pos;
                if (d2 < sepR2) {
                    const float d = std::sqrt(d2);
                    sepAcc += (diff / d) * ((self.sepR - d) / self.sepR);
                }
            }

            Vec3 accel{};
            if (neighCount > 0u) {
                const float invN = 1.0f / static_cast<float>(neighCount);
                const Vec3 avgVel = aliSum * invN;
                const Vec3 avgPos = cohSum * invN;
                accel += sepAcc * (self.sepW * 6.5f);
                accel += (avgVel - self.vel) * self.aliW;
                accel += (avgPos - self.pos) * (self.cohW * 0.55f);
            }

            // Gentle thermal soaring circle + soft tether around home island archipelago
            const Vec3 toHome = self.homeCenter - self.pos;
            const Vec3 horizOffset{self.pos.x - self.homeCenter.x, 0.0f,
                                   self.pos.z - self.homeCenter.z};
            const float hDist = std::sqrt(horizOffset.x * horizOffset.x +
                                          horizOffset.z * horizOffset.z);
            if (hDist > 0.25f) {
                // Counterclockwise coastal thermal glide tangent
                const Vec3 tangent{-horizOffset.z / hDist, 0.0f, horizOffset.x / hDist};
                accel += tangent * 2.1f;
            }
            if (hDist > self.homeRadius * 0.72f) {
                const float pull =
                    (hDist - self.homeRadius * 0.72f) / std::max(self.homeRadius * 0.28f, 1.0f);
                accel += Vec3{toHome.x, 0.0f, toHome.z} * (pull * 0.65f);
            }

            // Altitude floor: stay strictly above ocean water & island peaks!
            float floorY = waterLevel + self.minAlt;
            float terrY = 0.0f;
            Vec3 terrN{};
            if (physics.SampleTerrainHeight(self.pos.x, self.pos.z, terrY, terrN)) {
                floorY = std::max(floorY, terrY + 2.6f);
            }
            // Look ahead 1.0s along flight vector to climb early before mountain ridges
            const Vec3 aheadPos = self.pos + self.vel * 0.85f;
            if (physics.SampleTerrainHeight(aheadPos.x, aheadPos.z, terrY, terrN)) {
                floorY = std::max(floorY, terrY + 2.8f);
            }
            const float ceilY = std::max(floorY + 3.0f, waterLevel + self.maxAlt);

            if (self.pos.y < floorY + 1.5f) {
                const float k = std::clamp((floorY + 1.5f - self.pos.y) / 1.5f, 0.0f, 2.0f);
                accel.y += k * 14.0f;
            } else if (self.pos.y > ceilY) {
                accel.y -= (self.pos.y - ceilY) * 3.5f;
            } else {
                // Gentle vertical damping toward comfortable soaring altitude
                const float cruiseY = 0.5f * (floorY + ceilY);
                accel.y += (cruiseY - self.pos.y) * 0.35f - self.vel.y * 0.85f;
            }

            // Avoid Harbor central Orrery/pillar column (x=0, z=0, r=4.8m, y<6.4m)
            if (self.pos.y < 6.6f) {
                const float r2 = self.pos.x * self.pos.x + self.pos.z * self.pos.z;
                constexpr float kAvoidR = 5.2f;
                if (r2 < kAvoidR * kAvoidR) {
                    const float r = std::sqrt(std::max(r2, 1e-4f));
                    const float push = (kAvoidR - r) / kAvoidR;
                    accel.x += (self.pos.x / r) * (push * 18.0f);
                    accel.z += (self.pos.z / r) * (push * 18.0f);
                    accel.y += push * 8.0f;
                }
            }

            // Clamp steering acceleration & integrate velocity smoothly
            const float accLen = Length(accel);
            if (accLen > 22.0f) accel *= (22.0f / accLen);

            Vec3 newVel = self.vel + accel * dt;
            const float spd = Length(newVel);
            if (spd < self.minSpeed && spd > 1e-4f) {
                newVel *= (self.minSpeed / spd);
            } else if (spd > self.maxSpeed) {
                newVel *= (self.maxSpeed / spd);
            }
            // Limit steep dive/climb pitch
            newVel.y = std::clamp(newVel.y, -self.maxSpeed * 0.42f, self.maxSpeed * 0.48f);

            Vec3 newPos = self.pos + newVel * dt;
            // Hard safety clamp above ocean and terrain surface
            if (newPos.y < floorY) {
                newPos.y = floorY;
                if (newVel.y < 0.0f) newVel.y = std::fabs(newVel.y) * 0.35f + 0.5f;
            }

            // Compute realistic banking roll from lateral turn acceleration
            const Vec3 fwd = Normalize(newVel, {0.0f, 0.0f, 1.0f});
            const Vec3 right = Normalize(Cross({0.0f, 1.0f, 0.0f}, fwd), {1.0f, 0.0f, 0.0f});
            const float latAccel = Dot(accel, right);
            const float bankRad = std::clamp(-latAccel * 0.06f, -0.48f, 0.48f);

            outputs_[i] = {newPos, newVel, LookRotationWithBank(fwd, bankRad)};
        }
    };

    if (jobs && jobs->IsInitialized() && count >= 32u) {
        JobSystem::Counter counter{};
        jobs->Dispatch(count, 16u, computeRange, &counter);
        jobs->Wait(counter);
    } else {
        computeRange(0u, count);
    }

    // Write transforms, velocities & procedural wing flapping back to ECS
    for (uint32_t i = 0u; i < count; ++i) {
        const ecs::EntityId e = snaps_[i].entity;
        auto* tr = world.TryGet<ecs::TransformComponent>(e);
        auto* b = world.TryGet<ecs::BoidAgentComponent>(e);
        if (!tr || !b) continue;
        tr->SetPosition(outputs_[i].newPos);
        tr->SetRotation(outputs_[i].newRot);
        b->velocity = outputs_[i].newVel;
        // Flap faster when climbing, glide gently when descending
        const float flapRate = 6.2f + std::clamp(outputs_[i].newVel.y * 1.4f, -2.5f, 4.5f);
        b->wingPhase = std::fmod(b->wingPhase + dt * flapRate, 6.2831853f);

        // Animate child wings (_WingL / _WingR) if attached via HierarchyComponent
        if (const auto* hc = world.TryGet<ecs::HierarchyComponent>(e)) {
            const float flapAngle = std::sin(b->wingPhase) * 0.52f;
            ecs::EntityId child = hc->firstChild;
            while (child != ecs::kInvalidEntity && world.IsAlive(child)) {
                const auto* cHc = world.TryGet<ecs::HierarchyComponent>(child);
                const ecs::EntityId next = cHc ? cHc->nextSibling : ecs::kInvalidEntity;
                if (const auto* tag = world.TryGet<ecs::TagComponent>(child)) {
                    if (auto* cTr = world.TryGet<ecs::TransformComponent>(child)) {
                        if (tag->name.ends_with("_WingL")) {
                            cTr->SetRotation(Quat::FromAxisAngle({0.0f, 0.0f, 1.0f}, flapAngle));
                        } else if (tag->name.ends_with("_WingR")) {
                            cTr->SetRotation(Quat::FromAxisAngle({0.0f, 0.0f, 1.0f}, -flapAngle));
                        }
                    }
                }
                child = next;
            }
        }
    }

    stats_.activeBoids = count;
    const auto t1 = std::chrono::steady_clock::now();
    stats_.lastUpdateMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
}

}  // namespace engine::ai
