#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "engine/animation/blend_tree.h"
#include "engine/animation/ik_solver.h"
#include "engine/animation/pose.h"
#include "engine/animation/procedural_humanoid.h"
#include "engine/core/event_bus.h"
#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/physics/physics_world.h"

namespace engine::animation {

struct AnimationEventNotification {
    ecs::EntityId entity = ecs::kInvalidEntity;
    TriggeredAnimEvent event{};
};

struct AnimationSystemStats {
    uint32_t activeAnimators = 0u;
    uint32_t ikSolvedFeet = 0u;
    uint64_t totalEventsDispatched = 0u;
    float lastUpdateMs = 0.0f;
};

struct EntityAnimatorRuntime {
    ecs::EntityId entity = ecs::kInvalidEntity;
    Skeleton skeleton{};
    AnimationStateMachine fsm{};
    HumanoidFsmHandles handles{};
    LocalPose localPose{};
    std::vector<Mat4> globalMatrices;
    FootPlacementResult lastFootIk{};
};

// E5: ECS Animation System driving FSM + 1D/2D Blend Trees + Layered Bone Masks +
// Physics Raycast 2-Bone Foot IK + Head LookAt IK + Child BoneAttachment synchronization.
class AnimationSystem {
public:
    AnimationSystem() = default;

    void Reset();

    // Evaluates all AnimatorComponent entities, applies Post-Process IK & syncs BoneAttachments
    void Update(ecs::World& world, float dtSeconds, const physics::PhysicsWorld* physWorld = nullptr,
                EventBus* eventBus = nullptr);

    // Inspect evaluated runtime skeleton/pose/matrices for an entity (e.g. GPU skinning or tests)
    const EntityAnimatorRuntime* FindRuntime(ecs::EntityId entity) const noexcept;
    EntityAnimatorRuntime* FindRuntime(ecs::EntityId entity) noexcept;

    AnimationSystemStats GetStats() const noexcept { return stats_; }

private:
    EntityAnimatorRuntime& GetOrCreateRuntime(ecs::EntityId entity);

    std::unordered_map<uint64_t, EntityAnimatorRuntime> runtimes_;
    AnimationSystemStats stats_{};
};

}  // namespace engine::animation
