#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "engine/ai/ai_system.h"
#include "engine/ai/behavior_tree.h"
#include "engine/ai/boids_system.h"
#include "engine/ai/nav_world.h"
#include "engine/audio/wav_codec.h"
#include "engine/core/job_system.h"
#include "engine/core/reflect.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/physics/physics_world.h"
#include "engine/terrain/terrain_system.h"

namespace {

int gFailures = 0;

#define EXPECT_TRUE(cond, msg)                                                                  \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg) << ")\n";    \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

// 1. Reflection (20 built-in components), .scene.json round-trip & Seagull 3D clip
void TestReflectionJsonAndAudioClip() {
    using namespace engine;
    using namespace engine::ecs;

    std::cout << "[E11] 1/5 Verifying Reflection (20 components), JSON Round-Trip & Gull Audio...\n";

    const auto& reg = reflect::ReflectionRegistry::Instance();
    EXPECT_TRUE(reg.GetComponents().size() >= 20u,
                "ReflectionRegistry registers >= 20 built-in ECS components");
    const auto* nci = reg.FindComponent("NavAgentComponent");
    const auto* bci = reg.FindComponent("BoidAgentComponent");
    EXPECT_TRUE(nci != nullptr && nci->fields.size() >= 10u, "NavAgentComponent reflected");
    EXPECT_TRUE(bci != nullptr && bci->fields.size() >= 12u, "BoidAgentComponent reflected");

    World world;
    const EntityId npc = world.CreateEntity("WardenTest");
    auto& na = world.Emplace<NavAgentComponent>(npc);
    na.enabled = true;
    na.radius = 0.42f;
    na.height = 1.80f;
    na.maxSpeed = 3.15f;
    na.stoppingDistance = 0.72f;
    na.avoidanceRadius = 0.78f;
    na.targetPosition = {-12.5f, 2.2f, 1.4f};
    na.hasTarget = true;
    na.patrolEnabled = true;
    na.patrolIndex = 2u;

    const EntityId gull = world.CreateEntity("GullTest");
    auto& bo = world.Emplace<BoidAgentComponent>(gull);
    bo.enabled = true;
    bo.flockId = 3u;
    bo.minSpeed = 4.5f;
    bo.maxSpeed = 8.9f;
    bo.neighborRadius = 7.2f;
    bo.separationRadius = 2.4f;
    bo.separationWeight = 2.7f;
    bo.alignmentWeight = 1.3f;
    bo.cohesionWeight = 0.85f;
    bo.homeCenter = {-6.0f, 10.0f, -4.0f};
    bo.homeRadius = 26.0f;
    bo.minAltitude = 5.0f;
    bo.maxAltitude = 18.0f;
    bo.velocity = {3.2f, 0.4f, -4.1f};
    bo.wingPhase = 1.25f;

    const std::string json = world.SerializeSceneJson();
    World restored;
    std::string err;
    EXPECT_TRUE(restored.DeserializeSceneJson(json, &err),
                "Scene JSON round-trip with NavAgent & BoidAgent succeeded");

    bool okNpc = false;
    restored.ForEach<NavAgentComponent>([&](EntityId, const NavAgentComponent& r) {
        okNpc = true;
        EXPECT_TRUE(r.enabled && r.hasTarget && r.patrolEnabled && r.patrolIndex == 2u,
                    "NavAgent flags/patrolIndex restored");
        EXPECT_TRUE(std::fabs(r.maxSpeed - 3.15f) < 1e-3f &&
                        std::fabs(r.targetPosition.x - (-12.5f)) < 1e-3f,
                    "NavAgent speed & target restored");
    });
    bool okGull = false;
    restored.ForEach<BoidAgentComponent>([&](EntityId, const BoidAgentComponent& r) {
        okGull = true;
        EXPECT_TRUE(r.enabled && r.flockId == 3u, "BoidAgent flockId restored");
        EXPECT_TRUE(std::fabs(r.maxSpeed - 8.9f) < 1e-3f &&
                        std::fabs(r.homeCenter.y - 10.0f) < 1e-3f &&
                        std::fabs(r.velocity.z - (-4.1f)) < 1e-3f,
                    "BoidAgent flight params & velocity restored");
    });
    EXPECT_TRUE(okNpc && okGull, "Both NavAgent and BoidAgent restored from JSON");

    // Verify procedural SeagullCall audio clip
    const auto clip = audio::synth::MakeSeagullCallLoop(2.0f, 48000u);
    EXPECT_TRUE(clip.IsValid() && clip.name == "SeagullCall", "SeagullCall clip valid");
    double energy = 0.0;
    for (float s : clip.samples) {
        EXPECT_TRUE(std::isfinite(s), "SeagullCall sample finite");
        energy += static_cast<double>(s) * s;
    }
    EXPECT_TRUE(energy > 50.0, "SeagullCall clip has non-zero acoustic energy");
}

// 2. ENG-C-13: Deterministic NavMesh A* + Funnel + Water/Slope Filtering + Unreachable Handling
void TestNavMeshDeterminismAndWaterFiltering() {
    using namespace engine;
    using namespace engine::ecs;
    using namespace engine::physics;
    using namespace engine::terrain;
    using namespace engine::ai;

    std::cout << "[E11] 2/5 Verifying NavMesh Bake, ENG-C-13 Determinism & Water/Slope Filters...\n";

    World world;
    const EntityId ocean = world.CreateEntity("Ocean");
    auto& oc = world.Emplace<OceanComponent>(ocean);
    oc.enabled = true;
    oc.waterLevel = -0.35f;

    // HarborDeck slab (top y ~ 0.766m, spans [-3.64..+3.64] in X & Z)
    const EntityId deck = world.CreateEntity("HarborDeck");
    auto& dTr = world.Emplace<TransformComponent>(deck);
    dTr.SetPosition({0.0f, 0.35f, 0.0f});
    dTr.SetUniformScale(5.2f);
    auto& dCol = world.Emplace<ColliderComponent>(deck);
    dCol.shape = ColliderShape::Box;
    dCol.halfExtents = {0.70f, 0.08f, 0.70f};

    // E10 Island Archipelago HeightField
    const EntityId terr = world.CreateEntity("HarborArchipelago");
    world.Emplace<TransformComponent>(terr);
    auto& tc = world.Emplace<TerrainComponent>(terr);
    tc.enabled = true;
    tc.seed = 2026u;
    tc.gridResolution = 257u;
    tc.worldSizeXZ = 160.0f;
    tc.heightScale = 14.0f;
    tc.generateCollider = true;
    tc.dirty = true;

    (void)world.UpdateTransformHierarchy();
    PhysicsWorld phys;
    TerrainSystem terrSys;
    terrSys.SyncWorld(world, &phys, nullptr);
    phys.SyncBroadphase(world);

    NavWorld nav;
    NavBuildConfig cfg{};
    cfg.minX = -32.0f;
    cfg.maxX = 24.0f;
    cfg.minZ = -24.0f;
    cfg.maxZ = 24.0f;
    cfg.cellSize = 0.55f;
    cfg.waterLevel = oc.waterLevel;
    cfg.minWaterClearance = 0.25f;
    cfg.maxSlopeAngleDeg = 42.0f;
    nav.BakeFromPhysics(phys, cfg);

    const auto st = nav.GetStats();
    std::cout << "  NavMesh baked: " << st.gridW << "x" << st.gridH
              << " walkable=" << st.walkableCells << " edges=" << st.connectedEdges
              << " bakeTime=" << st.lastBakeMs << " ms\n";
    EXPECT_TRUE(st.walkableCells > 400u, "NavMesh covers HarborDeck + West Island walkable area");

    // Verify EVERY walkable cell strictly satisfies water clearance & slope limit (ENG-C-13)
    const float minSafeY = cfg.waterLevel + cfg.minWaterClearance - 1e-4f;
    const float minNormY = std::cos(cfg.maxSlopeAngleDeg * 0.0174532925f) - 1e-4f;
    for (const auto& c : nav.GetCells()) {
        if (!c.walkable) continue;
        EXPECT_TRUE(c.heightY >= minSafeY, "Walkable NavCell strictly above waterLevel + clearance");
        EXPECT_TRUE(c.normal.y >= minNormY, "Walkable NavCell within maxSlopeAngleDeg");
    }

    // Deterministic A* + Funnel path from HarborDeck across West Beach Ramp up onto West Meadow Hill
    const Vec3 startPos{-1.5f, 0.85f, 0.4f};
    const Vec3 goalPos{-16.0f, 2.90f, 1.5f};
    std::vector<Vec3> pathA, pathB;
    EXPECT_TRUE(nav.FindPath(startPos, goalPos, pathA),
                "FindPath finds walkable route from HarborDeck to West Island Meadow");
    EXPECT_TRUE(nav.FindPath(startPos, goalPos, pathB), "Second FindPath call succeeds");
    EXPECT_TRUE(pathA.size() == pathB.size() && pathA.size() >= 2u,
                "ENG-C-13: Repeated path queries return identical waypoint count");
    for (size_t i = 0u; i < pathA.size(); ++i) {
        EXPECT_TRUE(LengthSq(pathA[i] - pathB[i]) < 1e-10f,
                    "ENG-C-13: Path waypoints are 100% deterministic");
        EXPECT_TRUE(pathA[i].y >= minSafeY, "Every path waypoint is safely above waterLevel");
    }
    if (!pathA.empty()) {
        std::cout << "  HarborDeck -> WestMeadow A*+Funnel path: " << pathA.size()
                  << " smoothed waypoints (startY=" << pathA.front().y
                  << "m -> goalY=" << pathA.back().y << "m)\n";
        EXPECT_TRUE(pathA.back().y > pathA.front().y + 1.2f,
                    "Path ascends smoothly from HarborDeck onto West Meadow Island");
    }

    // Unreachable targets must fail gracefully without crashing
    std::vector<Vec3> badPath;
    EXPECT_TRUE(!nav.FindPath(startPos, {14.0f, -2.5f, 12.0f}, badPath) && badPath.empty(),
                "ENG-C-13: Deep ocean goal returns false gracefully");
    EXPECT_TRUE(!nav.FindPath(startPos, {42.0f, 6.0f, 14.0f}, badPath) && badPath.empty(),
                "ENG-C-13: Out-of-bounds/disconnected island returns false gracefully");
}

// 3. RVO Multi-Agent Head-On Avoidance
void TestRvoMultiAgentAvoidance() {
    using namespace engine;
    using namespace engine::ai;

    std::cout << "[E11] 3/5 Verifying RVO Pairwise Reciprocal Local Avoidance...\n";

    std::vector<RvoAgentState> agents(2);
    agents[0] = {{-4.0f, 0.0f, 0.0f}, {2.8f, 0.0f, 0.0f}, {2.8f, 0.0f, 0.0f}, 0.45f, 3.0f};
    agents[1] = {{4.0f, 0.0f, 0.0f}, {-2.8f, 0.0f, 0.0f}, {-2.8f, 0.0f, 0.0f}, 0.45f, 3.0f};
    const Vec3 goals[2] = {{4.0f, 0.0f, 0.0f}, {-4.0f, 0.0f, 0.0f}};

    float minDist = 100.0f;
    float maxLateral = 0.0f;
    const float dt = 1.0f / 60.0f;
    for (int step = 0; step < 240; ++step) {
        for (int i = 0; i < 2; ++i) {
            const Vec3 toG = goals[i] - agents[i].position;
            const float d = Length(toG);
            agents[i].preferredVelocity = (d > 0.2f) ? (toG * (agents[i].maxSpeed / d)) : Vec3{};
        }
        const Vec3 v0 = NavWorld::ComputeRvoVelocity(0u, agents, 1.6f);
        const Vec3 v1 = NavWorld::ComputeRvoVelocity(1u, agents, 1.6f);
        agents[0].velocity = v0;
        agents[1].velocity = v1;
        agents[0].position += v0 * dt;
        agents[1].position += v1 * dt;

        const float dist = Length(agents[0].position - agents[1].position);
        minDist = std::min(minDist, dist);
        maxLateral = std::max(maxLateral, std::fabs(agents[0].position.z));
    }
    std::cout << "  RVO Head-On Pass: minSep=" << minDist << "m (sumR=0.90m) maxSidestepZ="
              << maxLateral << "m endDist0=" << Length(agents[0].position - goals[0]) << "m\n";
    EXPECT_TRUE(minDist >= 0.72f, "RVO prevents head-on agent collision");
    EXPECT_TRUE(maxLateral > 0.35f, "RVO executes smooth lateral reciprocal sidestep");
    EXPECT_TRUE(Length(agents[0].position - goals[0]) < 0.45f &&
                    Length(agents[1].position - goals[1]) < 0.45f,
                "Both RVO agents reach their opposite goals cleanly");
}

// 4. Behavior Tree (Sequence/Selector/Inverter/Blackboard) & Harbor Warden State Switching
void TestBehaviorTreeAndHarborWarden() {
    using namespace engine;
    using namespace engine::ecs;
    using namespace engine::physics;
    using namespace engine::terrain;
    using namespace engine::ai;

    std::cout << "[E11] 4/5 Verifying Behavior Tree & Harbor Warden Patrol/Greet Switching...\n";

    // Unit test Sequence / Selector / Inverter / Blackboard
    BehaviorTree bt;
    Blackboard bb;
    bb.SetBool("flag", false);
    const uint32_t cFlag = bt.AddCondition("Flag", [](BtContext& c) {
        return c.blackboard->GetBool("flag");
    });
    const uint32_t invFlag = bt.AddInverter("NotFlag", cFlag);
    const uint32_t actA = bt.AddAction("SetA", [](BtContext& c) {
        c.blackboard->SetString("branch", "A");
        return BtStatus::Success;
    });
    const uint32_t actB = bt.AddAction("SetB", [](BtContext& c) {
        c.blackboard->SetString("branch", "B");
        return BtStatus::Success;
    });
    const uint32_t seq1 = bt.AddComposite(BtNodeType::Sequence, "Seq1", {cFlag, actA});
    const uint32_t seq2 = bt.AddComposite(BtNodeType::Sequence, "Seq2", {invFlag, actB});
    bt.SetRoot(bt.AddComposite(BtNodeType::Selector, "Root", {seq1, seq2}));

    World dummyWorld;
    BtContext bctx{&dummyWorld, nullptr, kInvalidEntity, &bb, 0.016f};
    EXPECT_TRUE(bt.Tick(bctx) == BtStatus::Success && bb.GetString("branch") == "B",
                "BT Inverter + Selector selects branch B when flag=false");
    bb.SetBool("flag", true);
    EXPECT_TRUE(bt.Tick(bctx) == BtStatus::Success && bb.GetString("branch") == "A",
                "BT Sequence + Selector selects branch A when flag=true");

    // End-to-end Harbor Warden NPC with KCC + Animator + NavAgent
    World world;
    const EntityId deck = world.CreateEntity("HarborDeck");
    auto& dTr = world.Emplace<TransformComponent>(deck);
    dTr.SetPosition({0.0f, 0.35f, 0.0f});
    dTr.SetUniformScale(5.2f);
    auto& dCol = world.Emplace<ColliderComponent>(deck);
    dCol.shape = ColliderShape::Box;
    dCol.halfExtents = {0.70f, 0.08f, 0.70f};

    const EntityId terr = world.CreateEntity("HarborArchipelago");
    world.Emplace<TransformComponent>(terr);
    auto& tc = world.Emplace<TerrainComponent>(terr);
    tc.enabled = true;
    tc.seed = 2026u;
    tc.dirty = true;

    const EntityId player = world.CreateEntity("PlayerCharacter");
    auto& pTr = world.Emplace<TransformComponent>(player);
    pTr.SetPosition({20.0f, 1.5f, 20.0f});  // Far away initially

    const EntityId warden = world.CreateEntity("HarborWarden");
    auto& wTr = world.Emplace<TransformComponent>(warden);
    wTr.SetPosition({-2.0f, 1.56f, 1.8f});
    auto& wKcc = world.Emplace<CharacterControllerComponent>(warden);
    wKcc.radius = 0.34f;
    wKcc.halfHeight = 0.44f;
    auto& wAnim = world.Emplace<AnimatorComponent>(warden);
    wAnim.upperBodyWaveWeight = 0.0f;
    auto& wNav = world.Emplace<NavAgentComponent>(warden);
    wNav.patrolEnabled = true;
    wNav.patrolIndex = 1u;

    (void)world.UpdateTransformHierarchy();
    PhysicsWorld phys;
    TerrainSystem terrSys;
    terrSys.SyncWorld(world, &phys, nullptr);
    phys.SyncBroadphase(world);

    AiSystem aiSys;
    aiSys.BakeNavMesh(world, phys);

    // Step 45 ticks while player is far -> Warden patrols West along NavMesh
    const Vec3 startW = wTr.position;
    for (int i = 0; i < 45; ++i) {
        aiSys.Update(world, phys, 1.0f / 60.0f, nullptr);
        phys.Step(world, 1.0f / 60.0f);
    }
    const float movedPatrol = Length(world.TryGet<TransformComponent>(warden)->position - startW);
    EXPECT_TRUE(wNav.btStateName == "Patrol" && wNav.hasValidPath && movedPatrol > 0.8f,
                "Harbor Warden actively patrols via NavMesh A* + KCC");
    EXPECT_TRUE(wAnim.upperBodyWaveWeight < 0.1f, "Warden does not wave while player is far");

    // Move player right beside Warden -> Warden switches to GreetPlayer & waves!
    const Vec3 curW = world.TryGet<TransformComponent>(warden)->position;
    world.TryGet<TransformComponent>(player)->SetPosition(curW + Vec3{1.8f, 0.0f, 0.8f});
    for (int i = 0; i < 10; ++i) {
        aiSys.Update(world, phys, 1.0f / 60.0f, nullptr);
        phys.Step(world, 1.0f / 60.0f);
    }
    EXPECT_TRUE(wNav.btStateName == "GreetPlayer" && wAnim.upperBodyWaveWeight > 0.9f,
                "Harbor Warden stops and waves when player approaches (<3.8m)");

    // Move player far away again -> Warden resumes patrol!
    world.TryGet<TransformComponent>(player)->SetPosition({25.0f, 1.5f, 25.0f});
    aiSys.Update(world, phys, 1.0f / 60.0f, nullptr);
    EXPECT_TRUE(wNav.btStateName == "Patrol" && wAnim.upperBodyWaveWeight < 0.1f,
                "Harbor Warden resumes patrol once player leaves");
}

// 5. 64-Boid 3D Seagull Flock Performance (<0.3ms ARM64 target) & Ocean/Terrain/Pillar Safety
void Test64BoidsFlockAndPerformance() {
    using namespace engine;
    using namespace engine::ecs;
    using namespace engine::physics;
    using namespace engine::terrain;
    using namespace engine::ai;

    std::cout << "[E11] 5/5 Verifying 64-Boid 3D Seagull Flock Safety & CPU Budget...\n";

    World world;
    const EntityId ocean = world.CreateEntity("Ocean");
    auto& oc = world.Emplace<OceanComponent>(ocean);
    oc.enabled = true;
    oc.waterLevel = -0.35f;

    const EntityId terr = world.CreateEntity("HarborArchipelago");
    world.Emplace<TransformComponent>(terr);
    auto& tc = world.Emplace<TerrainComponent>(terr);
    tc.enabled = true;
    tc.seed = 2026u;
    tc.dirty = true;

    constexpr int kBoidCount = 64;
    std::vector<EntityId> boids;
    boids.reserve(kBoidCount);
    for (int i = 0; i < kBoidCount; ++i) {
        const float ang = static_cast<float>(i) * (6.2831853f / static_cast<float>(kBoidCount));
        const float rad = 10.0f + static_cast<float>(i % 5) * 3.5f;
        const EntityId e = world.CreateEntity("Boid_" + std::to_string(i));
        auto& tr = world.Emplace<TransformComponent>(e);
        tr.SetPosition({-6.0f + std::cos(ang) * rad, 6.5f + static_cast<float>(i % 4) * 1.5f,
                        -5.0f + std::sin(ang) * rad});
        auto& bo = world.Emplace<BoidAgentComponent>(e);
        bo.flockId = 0u;
        bo.minAltitude = 4.2f;
        bo.maxAltitude = 16.5f;
        bo.homeCenter = {-6.0f, 9.5f, -5.0f};
        bo.homeRadius = 24.0f;
        bo.velocity = {-std::sin(ang) * 6.0f, 0.0f, std::cos(ang) * 6.0f};
        boids.push_back(e);
    }

    (void)world.UpdateTransformHierarchy();
    PhysicsWorld phys;
    TerrainSystem terrSys;
    terrSys.SyncWorld(world, &phys, nullptr);
    phys.SyncBroadphase(world);

    JobSystem jobs;
    jobs.Initialize(4u);

    AiSystem aiSys;
    aiSys.BakeNavMesh(world, phys);

    double sumMs = 0.0;
    float minClearAboveSea = 999.0f;
    float minClearAboveTerrain = 999.0f;
    constexpr int kSteps = 120;
    for (int step = 0; step < kSteps; ++step) {
        const auto t0 = std::chrono::steady_clock::now();
        aiSys.Update(world, phys, 1.0f / 60.0f, &jobs);
        const auto t1 = std::chrono::steady_clock::now();
        sumMs += std::chrono::duration<double, std::milli>(t1 - t0).count();

        for (EntityId e : boids) {
            const Vec3 p = world.TryGet<TransformComponent>(e)->position;
            minClearAboveSea = std::min(minClearAboveSea, p.y - oc.waterLevel);
            float ty = -10.0f;
            Vec3 tn{};
            if (phys.SampleTerrainHeight(p.x, p.z, ty, tn)) {
                minClearAboveTerrain = std::min(minClearAboveTerrain, p.y - ty);
            }
        }
    }
    jobs.Shutdown();

    const double avgMs = sumMs / static_cast<double>(kSteps);
    std::cout << "  64-Boid Flock (120 ticks): avgCpu=" << avgMs
              << " ms/tick | minSeaClear=" << minClearAboveSea
              << "m | minTerrainClear=" << minClearAboveTerrain << "m\n";
    EXPECT_TRUE(minClearAboveSea >= 4.0f, "All 64 Boids stay safely above ocean surface");
    EXPECT_TRUE(minClearAboveTerrain >= 2.0f, "All 64 Boids stay safely above island terrain");
    EXPECT_TRUE(avgMs < 2.0, "64-Boid Flock + AI update well within real-time CPU budget");
}

}  // namespace

int main() {
    TestReflectionJsonAndAudioClip();
    TestNavMeshDeterminismAndWaterFiltering();
    TestRvoMultiAgentAvoidance();
    TestBehaviorTreeAndHarborWarden();
    Test64BoidsFlockAndPerformance();

    if (gFailures == 0) {
        std::cout << "[PASS] E11 NavMesh (A* + Funnel + RVO), Behavior Tree & 3D Boids Flock "
                     "verified!\n";
        return 0;
    }
    std::cerr << "[FAIL] E11 test failed with " << gFailures << " failure(s).\n";
    return 1;
}
