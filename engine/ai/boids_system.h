#pragma once

#include <cstdint>
#include <vector>

#include "engine/core/job_system.h"
#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/physics/physics_world.h"

namespace engine::ai {

struct BoidsStats {
    uint32_t activeBoids = 0u;
    float lastUpdateMs = 0.0f;
};

// E11: 3D Reynolds Boids flock engine (Separation / Alignment / Cohesion + Ocean/Terrain/Pillar
// avoidance + banking roll & procedural wing flapping, parallelized via JobSystem when large).
class BoidsSystem {
public:
    void Update(ecs::World& world, const physics::PhysicsWorld& physics, float dtSeconds,
                JobSystem* jobs = nullptr);

    BoidsStats GetStats() const noexcept { return stats_; }

private:
    struct Snapshot {
        ecs::EntityId entity = ecs::kInvalidEntity;
        uint32_t flockId = 0u;
        Vec3 pos{};
        Vec3 vel{};
        float minSpeed = 4.2f;
        float maxSpeed = 8.4f;
        float neighborR = 6.5f;
        float sepR = 2.1f;
        float sepW = 2.4f;
        float aliW = 1.15f;
        float cohW = 0.95f;
        Vec3 homeCenter{};
        float homeRadius = 24.0f;
        float minAlt = 4.2f;
        float maxAlt = 16.5f;
    };

    struct Output {
        Vec3 newPos{};
        Vec3 newVel{};
        Quat newRot = Quat::Identity();
    };

    std::vector<Snapshot> snaps_;
    std::vector<Output> outputs_;
    BoidsStats stats_{};
};

}  // namespace engine::ai
