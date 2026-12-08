#include "engine/ai/ai_system.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace engine::ai {

AiSystem::AiSystem() {
    // Default Sunset Harbor Warden patrol loop:
    // Harbor West Deck -> West Beach Ramp -> West Meadow Lookout -> North Harbor Deck
    patrolWaypoints_ = {
        {-2.1f, 0.85f, 1.9f},
        {-8.5f, 1.50f, 0.4f},
        {-15.2f, 2.85f, 1.6f},
        {-8.5f, 1.50f, 0.4f},
        {1.8f, 0.85f, -1.9f},
    };
    BuildHarborWardenBt();
}

void AiSystem::Reset() {
    agentRuntimes_.clear();
    debugPaths_.clear();
    stats_.activeNavAgents = 0u;
    stats_.lastUpdateMs = 0.0f;
}

void AiSystem::SetPatrolWaypoints(std::vector<Vec3> waypoints) {
    if (!waypoints.empty()) {
        patrolWaypoints_ = std::move(waypoints);
    }
}

void AiSystem::BuildHarborWardenBt() {
    wardenBt_.Clear();

    // Branch 1: Greet player when nearby (< 4.0m) — stop patrolling, face player & wave!
    const uint32_t condPlayerNear = wardenBt_.AddCondition("IsPlayerNear", [](BtContext& ctx) {
        return ctx.blackboard && ctx.blackboard->GetBool("playerNear", false);
    });
    const uint32_t actGreet = wardenBt_.AddAction("GreetPlayer", [](BtContext& ctx) {
        auto* nav = ctx.world->TryGet<ecs::NavAgentComponent>(ctx.self);
        auto* anim = ctx.world->TryGet<ecs::AnimatorComponent>(ctx.self);
        auto* tr = ctx.world->TryGet<ecs::TransformComponent>(ctx.self);
        auto* kcc = ctx.world->TryGet<ecs::CharacterControllerComponent>(ctx.self);
        if (nav) {
            nav->hasTarget = false;
            nav->btStateName = "GreetPlayer";
        }
        if (kcc) kcc->desiredMoveDir = {};
        if (anim) anim->upperBodyWaveWeight = 1.0f;
        if (tr && ctx.blackboard) {
            const Vec3 playerPos = ctx.blackboard->GetVec3("playerPos", tr->position);
            const Vec3 d = playerPos - tr->position;
            const float hLen = std::sqrt(d.x * d.x + d.z * d.z);
            if (hLen > 0.1f) {
                const float yaw = std::atan2(d.x, d.z);
                const Quat targetRot = Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, yaw);
                tr->SetRotation(Quat::Slerp(tr->rotation, targetRot,
                                            std::min(1.0f, ctx.dtSeconds * 8.0f)));
            }
        }
        return BtStatus::Running;
    });
    const uint32_t seqGreet =
        wardenBt_.AddComposite(BtNodeType::Sequence, "GreetSequence", {condPlayerNear, actGreet});

    // Branch 2: Brief lookout pause upon reaching a patrol waypoint
    const uint32_t condWaiting = wardenBt_.AddCondition("IsLookoutPause", [](BtContext& ctx) {
        return ctx.blackboard && ctx.blackboard->GetFloat("waitTimer", 0.0f) > 0.0f;
    });
    const uint32_t actLookout = wardenBt_.AddAction("LookoutPause", [](BtContext& ctx) {
        float w = ctx.blackboard->GetFloat("waitTimer", 0.0f) - ctx.dtSeconds;
        ctx.blackboard->SetFloat("waitTimer", std::max(0.0f, w));
        if (auto* nav = ctx.world->TryGet<ecs::NavAgentComponent>(ctx.self)) {
            nav->hasTarget = false;
            nav->btStateName = "Lookout";
        }
        if (auto* anim = ctx.world->TryGet<ecs::AnimatorComponent>(ctx.self)) {
            anim->upperBodyWaveWeight = 0.0f;
        }
        if (auto* kcc = ctx.world->TryGet<ecs::CharacterControllerComponent>(ctx.self)) {
            kcc->desiredMoveDir = {};
        }
        return (w > 0.0f) ? BtStatus::Running : BtStatus::Success;
    });
    const uint32_t seqLookout =
        wardenBt_.AddComposite(BtNodeType::Sequence, "LookoutSeq", {condWaiting, actLookout});

    // Branch 3: Patrol next walkable waypoint along HarborDeck & West Meadow Island
    const uint32_t actPatrol = wardenBt_.AddAction("PatrolWaypoints", [this](BtContext& ctx) {
        auto* nav = ctx.world->TryGet<ecs::NavAgentComponent>(ctx.self);
        auto* tr = ctx.world->TryGet<ecs::TransformComponent>(ctx.self);
        if (!nav || !tr || patrolWaypoints_.empty()) return BtStatus::Failure;
        if (auto* anim = ctx.world->TryGet<ecs::AnimatorComponent>(ctx.self)) {
            anim->upperBodyWaveWeight = 0.0f;
        }
        const uint32_t idx = nav->patrolIndex % static_cast<uint32_t>(patrolWaypoints_.size());
        const Vec3 wp = patrolWaypoints_[idx];
        const float dx = wp.x - tr->position.x;
        const float dz = wp.z - tr->position.z;
        const float distXZ = std::sqrt(dx * dx + dz * dz);
        if (distXZ <= std::max(nav->stoppingDistance, 0.85f)) {
            nav->patrolIndex = (idx + 1u) % static_cast<uint32_t>(patrolWaypoints_.size());
            ctx.blackboard->SetFloat("waitTimer", 1.35f);
            nav->hasTarget = false;
            nav->btStateName = "Lookout";
            return BtStatus::Success;
        }
        nav->targetPosition = wp;
        nav->hasTarget = true;
        nav->btStateName = "Patrol";
        return BtStatus::Running;
    });

    const uint32_t root = wardenBt_.AddComposite(BtNodeType::Selector, "WardenRoot",
                                                 {seqGreet, seqLookout, actPatrol});
    wardenBt_.SetRoot(root);
}

void AiSystem::BakeNavMesh(ecs::World& world, const physics::PhysicsWorld& physics,
                           const NavBuildConfig* overrideCfg) {
    NavBuildConfig cfg = overrideCfg ? *overrideCfg : NavBuildConfig{};
    if (!overrideCfg) {
        world.ForEach<ecs::OceanComponent>([&](ecs::EntityId, const ecs::OceanComponent& oc) {
            if (oc.enabled) cfg.waterLevel = oc.waterLevel;
        });
    }
    nav_.BakeFromPhysics(physics, cfg);
    stats_.nav = nav_.GetStats();
}

void AiSystem::Update(ecs::World& world, const physics::PhysicsWorld& physics, float fixedDt,
                      JobSystem* jobs) {
    const auto t0 = std::chrono::steady_clock::now();
    const float dt = std::clamp(fixedDt, 0.0f, 0.1f);
    debugPaths_.clear();

    // 1. Locate player entity (if present) for Warden greeting & RVO avoidance
    ecs::EntityId playerEntity = ecs::kInvalidEntity;
    Vec3 playerPos{};
    Vec3 playerVel{};
    float playerRadius = 0.36f;
    world.ForEach<ecs::TagComponent>([&](ecs::EntityId e, const ecs::TagComponent& tag) {
        if (playerEntity == ecs::kInvalidEntity && tag.name == "PlayerCharacter") {
            if (const auto* tr = world.TryGet<ecs::TransformComponent>(e)) {
                playerEntity = e;
                playerPos = tr->position;
                if (const auto* kcc = world.TryGet<ecs::CharacterControllerComponent>(e)) {
                    playerVel = kcc->velocity;
                    playerRadius = kcc->radius;
                }
            }
        }
    });

    // 2. Collect all active NavAgent entities deterministically
    std::vector<ecs::EntityId> agentEnts;
    if (auto* pool = world.TryGetPool<ecs::NavAgentComponent>()) {
        agentEnts.reserve(pool->Size());
        for (ecs::EntityId e : pool->Entities()) {
            if (!world.IsAlive(e)) continue;
            const auto* na = world.TryGet<ecs::NavAgentComponent>(e);
            if (na && na->enabled && world.TryGet<ecs::TransformComponent>(e)) {
                agentEnts.push_back(e);
            }
        }
    }
    std::sort(agentEnts.begin(), agentEnts.end(),
              [](ecs::EntityId a, ecs::EntityId b) { return a.index < b.index; });

    // Build RVO neighborhood (all active NavAgents + player KCC obstacle)
    std::vector<RvoAgentState> rvoStates;
    rvoStates.reserve(agentEnts.size() + 1u);

    // 3. Tick Behavior Tree & compute A* + Funnel preferred velocity per agent
    for (ecs::EntityId e : agentEnts) {
        auto* na = world.TryGet<ecs::NavAgentComponent>(e);
        auto* tr = world.TryGet<ecs::TransformComponent>(e);
        auto* kcc = world.TryGet<ecs::CharacterControllerComponent>(e);
        if (!na || !tr) continue;

        AgentRuntime& rt = agentRuntimes_[e.Pack()];
        rt.repathCooldown = std::max(0.0f, rt.repathCooldown - dt);

        if (na->patrolEnabled) {
            bool playerNear = false;
            if (playerEntity != ecs::kInvalidEntity && playerEntity != e) {
                const float d2 = LengthSq(playerPos - tr->position);
                playerNear = (d2 < 3.8f * 3.8f);
                rt.blackboard.SetVec3("playerPos", playerPos);
            }
            rt.blackboard.SetBool("playerNear", playerNear);
            BtContext ctx{&world, &nav_, e, &rt.blackboard, dt};
            (void)wardenBt_.Tick(ctx);
        }

        Vec3 preferredVel{};
        if (na->hasTarget && nav_.IsBaked()) {
            const float targetDeltaSq =
                rt.hasLastTarget ? LengthSq(na->targetPosition - rt.lastTarget) : 999.0f;
            if (!rt.hasLastTarget || targetDeltaSq > 0.25f ||
                (rt.path.empty() && rt.repathCooldown <= 0.0f)) {
                rt.lastTarget = na->targetPosition;
                rt.hasLastTarget = true;
                rt.repathCooldown = 0.55f;
                rt.waypointIdx = 0u;
                if (nav_.FindPath(tr->position, na->targetPosition, rt.path)) {
                    na->hasValidPath = true;
                    na->pathWaypointCount = static_cast<uint32_t>(rt.path.size());
                    ++stats_.pathsComputedTotal;
                } else {
                    rt.path.clear();
                    na->hasValidPath = false;
                    na->pathWaypointCount = 0u;
                }
            }

            // Advance along Funnel waypoints
            while (rt.waypointIdx < rt.path.size()) {
                const Vec3& wp = rt.path[rt.waypointIdx];
                const float dx = wp.x - tr->position.x;
                const float dz = wp.z - tr->position.z;
                const float d = std::sqrt(dx * dx + dz * dz);
                const float reachR = (rt.waypointIdx + 1u == rt.path.size())
                                         ? std::max(na->stoppingDistance, 0.35f)
                                         : std::max(na->radius * 1.35f, 0.50f);
                if (d <= reachR) {
                    ++rt.waypointIdx;
                } else {
                    preferredVel = {dx / d * na->maxSpeed, 0.0f, dz / d * na->maxSpeed};
                    break;
                }
            }

            if (!rt.path.empty()) {
                debugPaths_.push_back({e, rt.path, rt.waypointIdx});
            }
        } else {
            na->hasValidPath = false;
            na->pathWaypointCount = 0u;
        }

        RvoAgentState st{};
        st.position = tr->position;
        st.velocity = kcc ? kcc->velocity : preferredVel;
        st.preferredVelocity = preferredVel;
        st.radius = std::max(na->avoidanceRadius, na->radius);
        st.maxSpeed = std::max(0.2f, na->maxSpeed);
        rvoStates.push_back(st);
    }

    if (playerEntity != ecs::kInvalidEntity) {
        rvoStates.push_back({playerPos, playerVel, playerVel, playerRadius + 0.15f, 5.0f});
    }

    // 4. Apply RVO collision-free steering to KCC (or directly to Transform if no KCC)
    for (uint32_t i = 0u; i < agentEnts.size(); ++i) {
        const ecs::EntityId e = agentEnts[i];
        auto* na = world.TryGet<ecs::NavAgentComponent>(e);
        auto* tr = world.TryGet<ecs::TransformComponent>(e);
        auto* kcc = world.TryGet<ecs::CharacterControllerComponent>(e);
        if (!na || !tr) continue;

        const Vec3 safeVel =
            (LengthSq(rvoStates[i].preferredVelocity) > 1e-4f)
                ? NavWorld::ComputeRvoVelocity(i, rvoStates, 1.5f)
                : Vec3{};
        const float spd = std::sqrt(safeVel.x * safeVel.x + safeVel.z * safeVel.z);

        if (kcc) {
            kcc->moveSpeed = na->maxSpeed;
            kcc->sprint = false;
            if (spd > 0.05f) {
                kcc->desiredMoveDir = {safeVel.x / na->maxSpeed, 0.0f, safeVel.z / na->maxSpeed};
            } else {
                kcc->desiredMoveDir = {};
            }
        } else if (spd > 0.02f) {
            Vec3 nextPos = tr->position + safeVel * dt;
            Vec3 snapped{};
            if (nav_.SampleWalkablePoint(nextPos, 1.2f, snapped)) {
                nextPos.y = snapped.y;
            }
            tr->SetPosition(nextPos);
            const float yaw = std::atan2(safeVel.x, safeVel.z);
            tr->SetRotation(Quat::Slerp(tr->rotation, Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, yaw),
                                        std::min(1.0f, dt * 10.0f)));
        }
    }

    // 5. Update 3D Boids seagulls flock (parallelized via JobSystem when >= 32 boids)
    boids_.Update(world, physics, dt, jobs);

    stats_.nav = nav_.GetStats();
    stats_.boids = boids_.GetStats();
    stats_.activeNavAgents = static_cast<uint32_t>(agentEnts.size());
    const auto t1 = std::chrono::steady_clock::now();
    stats_.lastUpdateMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
}

}  // namespace engine::ai
