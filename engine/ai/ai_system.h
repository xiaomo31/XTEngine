#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "engine/ai/behavior_tree.h"
#include "engine/ai/boids_system.h"
#include "engine/ai/nav_world.h"
#include "engine/core/job_system.h"
#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/physics/physics_world.h"

namespace engine::ai {

struct ActiveAgentPathDebug {
    ecs::EntityId entity = ecs::kInvalidEntity;
    std::vector<Vec3> waypoints;
    uint32_t currentIndex = 0u;
};

struct AiSystemStats {
    NavMeshStats nav{};
    BoidsStats boids{};
    uint32_t activeNavAgents = 0u;
    uint32_t pathsComputedTotal = 0u;
    float lastUpdateMs = 0.0f;
};

// E11: Unified AI Subsystem orchestrating NavMesh baking, deterministic A* + Funnel pathfinding,
// RVO local collision avoidance, Harbor Warden patrol Behavior Tree, and 3D Boids flocks.
class AiSystem {
public:
    AiSystem();

    void Reset();

    void BakeNavMesh(ecs::World& world, const physics::PhysicsWorld& physics,
                     const NavBuildConfig* overrideCfg = nullptr);

    void Update(ecs::World& world, const physics::PhysicsWorld& physics, float fixedDt,
                JobSystem* jobs = nullptr);

    void SetPatrolWaypoints(std::vector<Vec3> waypoints);
    const std::vector<Vec3>& GetPatrolWaypoints() const noexcept { return patrolWaypoints_; }

    const NavWorld& GetNavWorld() const noexcept { return nav_; }
    NavWorld& GetNavWorld() noexcept { return nav_; }
    const BehaviorTree& GetWardenBehaviorTree() const noexcept { return wardenBt_; }
    const std::vector<ActiveAgentPathDebug>& GetDebugPaths() const noexcept { return debugPaths_; }
    AiSystemStats GetStats() const noexcept { return stats_; }

private:
    struct AgentRuntime {
        std::vector<Vec3> path;
        uint32_t waypointIdx = 0u;
        Vec3 lastTarget{};
        bool hasLastTarget = false;
        float repathCooldown = 0.0f;
        float waitTimer = 0.0f;
        Blackboard blackboard{};
    };

    void BuildHarborWardenBt();

    NavWorld nav_{};
    BoidsSystem boids_{};
    BehaviorTree wardenBt_{};
    std::vector<Vec3> patrolWaypoints_;
    std::unordered_map<uint64_t, AgentRuntime> agentRuntimes_;
    std::vector<ActiveAgentPathDebug> debugPaths_;
    AiSystemStats stats_{};
};

}  // namespace engine::ai
