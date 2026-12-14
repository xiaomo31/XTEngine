#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/core/job_system.h"
#include "engine/core/math.h"
#include "engine/core/reflect.h"
#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/physics/cloth_solver.h"
#include "engine/physics/physics_world.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

namespace {

int gFailCount = 0;

#define EXPECT_TRUE(cond, msg)                                                               \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            ++gFailCount;                                                                    \
        } else {                                                                             \
            std::cout << "[PASS] " << (msg) << "\n";                                         \
        }                                                                                    \
    } while (0)

bool ReadbackFrame(rhi::Device& device, renderer::SceneRenderer& sr,
                   rhi::Handle<rhi::Texture> tex, uint32_t w, uint32_t h, uint64_t& frameIdx,
                   std::vector<uint8_t>& outRgba) {
    rhi::SubmissionToken tok{};
    if (!sr.RenderToTexture(frameIdx++, 0.016f, tex, rhi::ResourceState::CopySrc, &tok).ok()) {
        return false;
    }
    if (!device.WaitForToken(tok, 5000000000ull).ok()) return false;

    const size_t byteSz = static_cast<size_t>(w) * h * 4u;
    rhi::BufferDesc rb{};
    rb.size = byteSz;
    rb.usage = rhi::BufferUsage::CopyDst;
    rb.memory = rhi::MemoryType::Readback;
    rb.debugName = "E17ClothReadback";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rb, rbBuf).ok()) return false;

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    rhi::Handle<rhi::CommandList> clH{};
    bool ok = device.CreateCommandList(cld, clH).ok();
    if (ok) {
        rhi::CommandList* cl = device.GetCommandList(clH);
        rhi::ReadbackTicket tk{};
        ok = cl && cl->Begin().ok() &&
             device.GetReadbackManager()
                 ->Enqueue(*cl, {rbBuf, tex, 0, 0, rhi::TextureAspect::All, {w, h, 1}, 0, 0}, &tk)
                 .ok() &&
             cl->End().ok();
        if (ok) {
            rhi::SubmissionToken cpTok{};
            std::array<rhi::CommandList*, 1> sub{cl};
            ok = device.GetQueue(rhi::QueueType::Graphics)
                     ->Submit({sub, {}, "E17Readback"}, &cpTok)
                     .ok() &&
                 device.GetReadbackManager()->Register(cpTok, tk).ok();
            if (ok) {
                std::vector<std::byte> raw(byteSz);
                ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
                (void)device.WaitForToken(cpTok, 5000000000ull);
                if (ok) {
                    outRgba.resize(byteSz);
                    std::memcpy(outRgba.data(), raw.data(), byteSz);
                }
            }
        }
        (void)device.Destroy(clH);
    }
    (void)device.Destroy(rbBuf);
    device.CollectGarbage();
    return ok;
}

double MeanRgbDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    const size_t px = a.size() / 4u;
    double sum = 0.0;
    for (size_t i = 0u; i < px; ++i) {
        sum += std::fabs(double(a[i * 4 + 0]) - double(b[i * 4 + 0])) +
               std::fabs(double(a[i * 4 + 1]) - double(b[i * 4 + 1])) +
               std::fabs(double(a[i * 4 + 2]) - double(b[i * 4 + 2]));
    }
    return sum / (static_cast<double>(px) * 3.0);
}

// ============================================================================
// Test 1: Reflection (25 Built-In Components) & .scene.json Round-Trip
// ============================================================================
void TestReflectionAndSceneJson() {
    std::cout << "\n--- Test 1: JointComponent & ClothComponent Reflection + .scene.json ---\n";
    auto& reg = engine::reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();
    EXPECT_TRUE(reg.GetComponents().size() >= 25u &&
                    reg.FindComponent("JointComponent") != nullptr &&
                    reg.FindComponent("ClothComponent") != nullptr,
                "ReflectionRegistry registers JointComponent & ClothComponent (25 builtin types)");

    engine::ecs::World w;
    const auto anchor = w.CreateEntity("PierAnchor");
    w.Emplace<engine::ecs::TransformComponent>(anchor).SetPosition({0.0f, 5.0f, 0.0f});
    const auto bob = w.CreateEntity("SwingingBob");
    w.Emplace<engine::ecs::TransformComponent>(bob).SetPosition({0.0f, 3.0f, 0.0f});
    auto& jc = w.Emplace<engine::ecs::JointComponent>(bob);
    jc.type = engine::ecs::JointType::Hinge;
    jc.connectedEntity = anchor;
    jc.localAnchorA = {0.0f, 1.0f, 0.0f};
    jc.localAnchorB = {0.0f, -1.0f, 0.0f};
    jc.localAxisA = {0.0f, 1.0f, 0.0f};
    jc.restLength = 2.25f;
    jc.breakForce = 120.0f;

    const auto sail = w.CreateEntity("SailCloth");
    w.Emplace<engine::ecs::TransformComponent>(sail).SetPosition({1.0f, 2.0f, 3.0f});
    auto& cc = w.Emplace<engine::ecs::ClothComponent>(sail);
    cc.gridWidth = 10u;
    cc.gridHeight = 13u;
    cc.sizeWidth = 2.4f;
    cc.sizeHeight = 3.1f;
    cc.windLiftDrag = 1.45f;
    cc.pinMask = 0x11u;
    cc.enableCapsuleCollider = true;
    cc.capsuleRadius = 0.22f;

    float reflVal = 0.0f;
    EXPECT_TRUE(reg.SetEntityFloat(w, sail, "ClothComponent", "windLiftDrag", 1.75f) &&
                    reg.GetEntityFloat(w, sail, "ClothComponent", "windLiftDrag", reflVal) &&
                    std::fabs(reflVal - 1.75f) < 1e-4f,
                "ReflectionRegistry reads & writes ClothComponent::windLiftDrag cleanly");

    const std::string json = w.SerializeSceneJson();
    engine::ecs::World w2;
    std::string err;
    EXPECT_TRUE(w2.DeserializeSceneJson(json, &err), ".scene.json round-trips Joint + Cloth");

    bool jointOk = false;
    bool clothOk = false;
    w2.ForEach<engine::ecs::TagComponent>([&](engine::ecs::EntityId e,
                                              const engine::ecs::TagComponent& t) {
        if (t.name == "SwingingBob") {
            const auto* j = w2.TryGet<engine::ecs::JointComponent>(e);
            jointOk = (j && j->type == engine::ecs::JointType::Hinge &&
                       j->connectedEntityName == "PierAnchor" && j->connectedEntity.IsValid() &&
                       w2.IsAlive(j->connectedEntity) && std::fabs(j->restLength - 2.25f) < 1e-3f &&
                       std::fabs(j->breakForce - 120.0f) < 1e-3f);
        } else if (t.name == "SailCloth") {
            const auto* c = w2.TryGet<engine::ecs::ClothComponent>(e);
            clothOk = (c && c->gridWidth == 10u && c->gridHeight == 13u && c->pinMask == 0x11u &&
                       c->enableCapsuleCollider && std::fabs(c->windLiftDrag - 1.75f) < 1e-3f &&
                       std::fabs(c->capsuleRadius - 0.22f) < 1e-3f);
        }
    });
    EXPECT_TRUE(jointOk && clothOk,
                "Deserialized JointComponent (including partner EntityId) & ClothComponent exact");
}

// ============================================================================
// Test 2: Distance / BallSocket / Hinge / Spring Joints & breakForce Fracture
// ============================================================================
void TestRigidBodyJointsAndBreakForce() {
    std::cout << "\n--- Test 2: Rigid-Body Joints (Distance/BallSocket/Hinge/Spring & Break) ---\n";
    constexpr float kDt = 1.0f / 60.0f;

    // 2a. Distance Pendulum Stability (180 steps = 3.0s)
    {
        engine::ecs::World world;
        engine::physics::PhysicsWorld phys;
        const auto bob = world.CreateEntity("DistBob");
        auto& tr = world.Emplace<engine::ecs::TransformComponent>(bob);
        tr.SetPosition({2.0f, 5.0f, 0.0f});  // Horizontal release from world pivot (0, 5, 0)
        auto& rb = world.Emplace<engine::ecs::RigidBodyComponent>(bob);
        rb.motionType = engine::ecs::BodyMotionType::Dynamic;
        rb.mass = 2.0f;
        rb.allowSleep = false;
        world.Emplace<engine::ecs::ColliderComponent>(bob).shape = engine::ecs::ColliderShape::Sphere;
        auto& jc = world.Emplace<engine::ecs::JointComponent>(bob);
        jc.type = engine::ecs::JointType::Distance;
        jc.localAnchorA = {0.0f, 0.0f, 0.0f};
        jc.localAnchorB = {0.0f, 5.0f, 0.0f};  // World-space pivot
        jc.restLength = 2.0f;
        jc.compliance = 0.0001f;
        (void)world.UpdateTransformHierarchy();

        float maxErr = 0.0f;
        bool allFinite = true;
        for (int s = 0; s < 180; ++s) {
            phys.Step(world, kDt);
            const engine::Vec3 p = world.TryGet<engine::ecs::TransformComponent>(bob)->position;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) allFinite = false;
            const float dist = engine::Length(p - engine::Vec3{0.0f, 5.0f, 0.0f});
            maxErr = std::max(maxErr, std::fabs(dist - 2.0f));
        }
        std::cout << "  Distance pendulum max radial drift over 180 steps: " << maxErr << " m\n";
        EXPECT_TRUE(allFinite && maxErr < 0.12f,
                    "Distance joint holds pendulum length tightly with zero NaN over 180 steps");
    }

    // 2b. BallSocket Two-Body Hanging Chain
    {
        engine::ecs::World world;
        engine::physics::PhysicsWorld phys;
        const auto link1 = world.CreateEntity("ChainLink1");
        world.Emplace<engine::ecs::TransformComponent>(link1).SetPosition({0.0f, 4.0f, 0.0f});
        auto& rb1 = world.Emplace<engine::ecs::RigidBodyComponent>(link1);
        rb1.motionType = engine::ecs::BodyMotionType::Dynamic;
        rb1.mass = 2.0f;
        rb1.linearVelocity = {2.0f, 0.0f, 0.0f};
        rb1.allowSleep = false;
        world.Emplace<engine::ecs::ColliderComponent>(link1).shape = engine::ecs::ColliderShape::Sphere;
        auto& j1 = world.Emplace<engine::ecs::JointComponent>(link1);
        j1.type = engine::ecs::JointType::BallSocket;
        j1.localAnchorA = {0.0f, 1.0f, 0.0f};
        j1.localAnchorB = {0.0f, 5.0f, 0.0f};

        const auto link2 = world.CreateEntity("ChainLink2");
        world.Emplace<engine::ecs::TransformComponent>(link2).SetPosition({0.0f, 2.0f, 0.0f});
        auto& rb2 = world.Emplace<engine::ecs::RigidBodyComponent>(link2);
        rb2.motionType = engine::ecs::BodyMotionType::Dynamic;
        rb2.mass = 2.0f;
        rb2.allowSleep = false;
        world.Emplace<engine::ecs::ColliderComponent>(link2).shape = engine::ecs::ColliderShape::Sphere;
        auto& j2 = world.Emplace<engine::ecs::JointComponent>(link2);
        j2.type = engine::ecs::JointType::BallSocket;
        j2.connectedEntity = link1;
        j2.localAnchorA = {0.0f, 1.0f, 0.0f};
        j2.localAnchorB = {0.0f, -1.0f, 0.0f};
        (void)world.UpdateTransformHierarchy();

        float maxAnchorErr = 0.0f;
        for (int s = 0; s < 180; ++s) {
            phys.Step(world, kDt);
            const auto* t1 = world.TryGet<engine::ecs::TransformComponent>(link1);
            const auto* t2 = world.TryGet<engine::ecs::TransformComponent>(link2);
            const engine::Vec3 p1B = t1->position + engine::Quat::RotateVec(t1->rotation, {0, -1, 0});
            const engine::Vec3 p2A = t2->position + engine::Quat::RotateVec(t2->rotation, {0, 1, 0});
            maxAnchorErr = std::max(maxAnchorErr, engine::Length(p1B - p2A));
        }
        std::cout << "  BallSocket 2-link chain max anchor separation: " << maxAnchorErr << " m\n";
        EXPECT_TRUE(std::isfinite(maxAnchorErr) && maxAnchorErr < 0.12f,
                    "BallSocket 2-link hanging chain stays tightly coupled over 180 steps");
    }

    // 2c. Hinge Revolute Axis Alignment
    {
        engine::ecs::World world;
        engine::physics::PhysicsWorld phys;
        phys.SetGravity({0.0f, 0.0f, 0.0f});
        const auto door = world.CreateEntity("HingeDoor");
        world.Emplace<engine::ecs::TransformComponent>(door).SetPosition({1.0f, 2.0f, 0.0f});
        auto& rb = world.Emplace<engine::ecs::RigidBodyComponent>(door);
        rb.motionType = engine::ecs::BodyMotionType::Dynamic;
        rb.mass = 4.0f;
        rb.angularVelocity = {2.2f, 3.5f, -1.8f};  // Off-axis perturbation + valid Y spin
        rb.allowSleep = false;
        world.Emplace<engine::ecs::ColliderComponent>(door).shape = engine::ecs::ColliderShape::Box;
        auto& jh = world.Emplace<engine::ecs::JointComponent>(door);
        jh.type = engine::ecs::JointType::Hinge;
        jh.localAnchorA = {-1.0f, 0.0f, 0.0f};
        jh.localAnchorB = {0.0f, 2.0f, 0.0f};
        jh.localAxisA = {0.0f, 1.0f, 0.0f};
        jh.localAxisB = {0.0f, 1.0f, 0.0f};
        jh.compliance = 0.0001f;
        (void)world.UpdateTransformHierarchy();

        for (int s = 0; s < 120; ++s) {
            phys.Step(world, kDt);
        }
        const auto* tr = world.TryGet<engine::ecs::TransformComponent>(door);
        const engine::Vec3 axisWorld = engine::Quat::RotateVec(tr->rotation, {0.0f, 1.0f, 0.0f});
        const float alignDot = engine::Dot(engine::Normalize(axisWorld), {0.0f, 1.0f, 0.0f});
        const float spinY = std::fabs(world.TryGet<engine::ecs::RigidBodyComponent>(door)->angularVelocity.y);
        std::cout << "  Hinge alignment dot=" << alignDot << " | Y spin=" << spinY << " rad/s\n";
        EXPECT_TRUE(alignDot > 0.96f && spinY > 0.5f,
                    "Hinge joint locks off-axis tilt while preserving free revolute spin");
    }

    // 2d. Spring Damped Oscillator + breakForce Fracture Safe Recovery (ENG-C-19)
    {
        engine::ecs::World world;
        engine::physics::PhysicsWorld phys;

        // Damped spring body
        const auto spr = world.CreateEntity("SpringWeight");
        world.Emplace<engine::ecs::TransformComponent>(spr).SetPosition({0.0f, 3.0f, 0.0f});
        auto& srb = world.Emplace<engine::ecs::RigidBodyComponent>(spr);
        srb.motionType = engine::ecs::BodyMotionType::Dynamic;
        srb.mass = 2.0f;
        srb.allowSleep = false;
        world.Emplace<engine::ecs::ColliderComponent>(spr).shape = engine::ecs::ColliderShape::Sphere;
        auto& sj = world.Emplace<engine::ecs::JointComponent>(spr);
        sj.type = engine::ecs::JointType::Spring;
        sj.localAnchorB = {0.0f, 5.0f, 0.0f};
        sj.restLength = 1.5f;
        sj.stiffness = 60.0f;
        sj.damping = 6.0f;

        // Fragile rope (breakForce = 25 N) holding heavy 12 kg weight (~117.7 N gravity!) -> MUST snap!
        const auto heavy = world.CreateEntity("HeavyBreakWeight");
        world.Emplace<engine::ecs::TransformComponent>(heavy).SetPosition({4.0f, 4.0f, 0.0f});
        auto& hrb = world.Emplace<engine::ecs::RigidBodyComponent>(heavy);
        hrb.motionType = engine::ecs::BodyMotionType::Dynamic;
        hrb.mass = 12.0f;
        hrb.allowSleep = false;
        world.Emplace<engine::ecs::ColliderComponent>(heavy).shape = engine::ecs::ColliderShape::Sphere;
        auto& hj = world.Emplace<engine::ecs::JointComponent>(heavy);
        hj.type = engine::ecs::JointType::Distance;
        hj.localAnchorB = {4.0f, 5.0f, 0.0f};
        hj.restLength = 1.0f;
        hj.breakForce = 25.0f;
        (void)world.UpdateTransformHierarchy();

        for (int s = 0; s < 120; ++s) {
            phys.Step(world, kDt);
        }
        const float sprY = world.TryGet<engine::ecs::TransformComponent>(spr)->position.y;
        const float heavyY = world.TryGet<engine::ecs::TransformComponent>(heavy)->position.y;
        const auto* hjAfter = world.TryGet<engine::ecs::JointComponent>(heavy);
        EXPECT_TRUE(std::isfinite(sprY) && sprY > 2.8f && sprY < 3.6f,
                    "Spring joint oscillates & damps smoothly near static equilibrium (y~3.17m)");
        EXPECT_TRUE(hjAfter->broken && phys.GetStats().brokenJoints == 1u && heavyY < 0.0f &&
                        std::isfinite(heavyY),
                    "ENG-C-19: breakForce cleanly fractures overloaded rope & releases body safely");
    }
}

// ============================================================================
// Test 3: XPBD Cloth 300-Step Bit-Exact Determinism, 45m/s Hurricane Stability,
//         Mast Capsule Anti-Penetration & 256-Node < 0.6ms Multi-Core Perf
// ============================================================================
void TestXpbdClothDeterminismStabilityAndPerf() {
    std::cout << "\n--- Test 3: XPBD Cloth 300-Step Determinism, Hurricane & 256-Node Perf ---\n";
    constexpr float kDt = 1.0f / 60.0f;

    auto makeSailWorld = [](engine::ecs::World& w, engine::ecs::EntityId& outSail) {
        outSail = w.CreateEntity("DetSail");
        w.Emplace<engine::ecs::TransformComponent>(outSail).SetPosition({0.0f, 2.0f, 0.0f});
        auto& cl = w.Emplace<engine::ecs::ClothComponent>(outSail);
        cl.gridWidth = 10u;
        cl.gridHeight = 13u;
        cl.sizeWidth = 2.0f;
        cl.sizeHeight = 2.4f;
        cl.pinMask = 0x11u;
        cl.substeps = 4u;
        cl.enableCapsuleCollider = true;
        cl.capsuleStart = {0.0f, -1.3f, -0.15f};
        cl.capsuleEnd = {0.0f, 1.3f, -0.15f};
        cl.capsuleRadius = 0.20f;
        (void)w.UpdateTransformHierarchy();
    };

    // 3a. 300-step bit-exact determinism (ENG-C-19)
    engine::ecs::World wA, wB;
    engine::ecs::EntityId sA{}, sB{};
    makeSailWorld(wA, sA);
    makeSailWorld(wB, sB);

    engine::physics::ClothSolver solverA, solverB;
    solverA.SetWindOverride(true, {11.0f, 0.6f, 7.5f});
    solverB.SetWindOverride(true, {11.0f, 0.6f, 7.5f});

    for (int step = 0; step < 300; ++step) {
        solverA.Step(wA, kDt, nullptr);
        solverB.Step(wB, kDt, nullptr);
    }
    std::vector<engine::Vec3> posA, posB;
    EXPECT_TRUE(solverA.GetClothNodeWorldPositions(sA, posA) &&
                    solverB.GetClothNodeWorldPositions(sB, posB) && posA.size() == 130u &&
                    posA.size() == posB.size(),
                "300-step XPBD cloth produced 130 valid nodes on both runs");
    const bool bitExact =
        (std::memcmp(posA.data(), posB.data(), posA.size() * sizeof(engine::Vec3)) == 0);
    EXPECT_TRUE(bitExact, "ENG-C-19: 300-step XPBD cloth simulation is 100% bit-exact deterministic");

    // 3b. Extreme 45 m/s Hurricane + Rapid Moving Sail + Mast Capsule Anti-Penetration (ENG-C-19)
    solverA.SetWindOverride(true, {18.0f, 2.0f, -42.0f});  // Blows straight INTO the mast capsule!
    bool zeroPenetration = true;
    for (int step = 0; step < 180; ++step) {
        const float t = static_cast<float>(step) * kDt;
        auto* tr = wA.TryGet<engine::ecs::TransformComponent>(sA);
        tr->SetPosition({std::sin(t * 2.5f) * 3.0f, 2.0f, t * 8.0f});  // Fast sailing maneuver!
        (void)wA.UpdateTransformHierarchy();
        solverA.Step(wA, kDt, nullptr);

        std::vector<engine::Vec3> curPos;
        (void)solverA.GetClothNodeWorldPositions(sA, curPos);
        const engine::Vec3 capA = tr->position + engine::Vec3{0.0f, -1.3f, -0.15f};
        const engine::Vec3 capB = tr->position + engine::Vec3{0.0f, 1.3f, -0.15f};
        for (size_t i = 0; i < curPos.size(); ++i) {
            // Check free nodes against capsule
            const uint32_t r = static_cast<uint32_t>(i / 10u);
            const uint32_t c = static_cast<uint32_t>(i % 10u);
            const bool pinned = (r == 0u) || (r == 12u && (c == 0u || c == 9u));
            if (pinned) continue;
            const engine::Vec3 ab = capB - capA;
            const float u = std::clamp(engine::Dot(curPos[i] - capA, ab) / engine::LengthSq(ab),
                                       0.0f, 1.0f);
            const engine::Vec3 q = capA + ab * u;
            if (engine::Length(curPos[i] - q) < 0.20f - 2e-3f) {
                zeroPenetration = false;
            }
        }
    }
    EXPECT_TRUE(solverA.GetStats().allFinite && solverA.GetStats().maxNodeSpeed < 40.0f,
                "ENG-C-19: Extreme 45 m/s hurricane + 8 m/s sailing stays finite & zero-NaN");
    EXPECT_TRUE(zeroPenetration,
                "ENG-C-19: Mast capsule collider prevents any free cloth node penetration");

    // 3c. 256-Node Multi-Core Performance Benchmark (1 Sail 130 + 3 Flags 3x42 = 256 nodes, < 0.6ms!)
    engine::JobSystem jobs;
    jobs.Initialize(0u);
    engine::ecs::World perfW;
    engine::ecs::EntityId pSail{};
    makeSailWorld(perfW, pSail);
    for (int f = 0; f < 3; ++f) {
        const auto fl = perfW.CreateEntity("PerfFlag_" + std::to_string(f));
        perfW.Emplace<engine::ecs::TransformComponent>(fl).SetPosition(
            {static_cast<float>(f) * 4.0f, 3.5f, 0.0f});
        auto& fc = perfW.Emplace<engine::ecs::ClothComponent>(fl);
        fc.gridWidth = 7u;
        fc.gridHeight = 6u;
        fc.sizeWidth = 1.4f;
        fc.sizeHeight = 0.8f;
        fc.pinMask = 0x2u;
        fc.substeps = 4u;
    }
    (void)perfW.UpdateTransformHierarchy();

    engine::physics::ClothSolver perfSolver;
    perfSolver.SetWindOverride(true, {12.0f, 0.4f, 6.0f});
    // Warmup
    for (int i = 0; i < 10; ++i) perfSolver.Step(perfW, kDt, &jobs);

    double bestMs = 1e9;
    for (int run = 0; run < 20; ++run) {
        const auto t0 = std::chrono::steady_clock::now();
        perfSolver.Step(perfW, kDt, &jobs);
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                .count();
        bestMs = std::min(bestMs, ms);
    }
    std::cout << "[INFO] XPBD 256-node (4 cloths, 4 substeps, JobSystem) step: " << bestMs
              << " ms (budget < 0.6 ms) | nodes=" << perfSolver.GetStats().totalNodes
              << " constraints=" << perfSolver.GetStats().totalConstraints << "\n";
    EXPECT_TRUE(perfSolver.GetStats().totalNodes == 256u && bestMs < 0.6,
                "256-node multi-cloth 4-substep XPBD runs within < 0.6 ms CPU budget");

    jobs.Shutdown();
}

// ============================================================================
// Test 4: Real Vulkan Zero-WaitIdle Dynamic Cloth Vertex Stream Rendering
// ============================================================================
void TestVulkanDynamicClothRendering() {
    std::cout << "\n--- Test 4: Real Vulkan Zero-WaitIdle XPBD Cloth Vertex Stream ---\n";
    std::unique_ptr<rhi::Device> dev;
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.appName = "TestE17_XpbdCloth";
    bool isVulkan = true;
    if (!rhi::CreateDevice(dd, dev).ok()) {
        isVulkan = false;
        dd.backend = rhi::BackendType::Null;
        EXPECT_TRUE(rhi::CreateDevice(dd, dev).ok(), "Fallback Null Device");
    }

    constexpr uint32_t kW = 320u, kH = 180u;
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kW, kH, 1u};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    rhi::Handle<rhi::Texture> tex{};
    EXPECT_TRUE(dev->CreateTexture(td, tex).ok(), "Create offscreen render target");

    renderer::SceneRendererConfig rcfg{};
    rcfg.enableDynamicEntityPool = true;
    rcfg.dynamicEntityCapacity = 64u;
    rcfg.enableVisBuffer = false;
    rcfg.enableAtmosphere = false;
    rcfg.enableOcean = false;
    rcfg.enableParticles = false;
    rcfg.enableTerrain = false;
    rcfg.enableIbl = false;
    rcfg.enableSkybox = false;
    rcfg.enableGtao = false;
    rcfg.enableSsr = false;
    rcfg.enableTaa = false;
    rcfg.enableBloom = false;
    rcfg.enableCsmShadows = false;
    rcfg.enableRayTracedShadows = false;
    rcfg.enableClusteredLighting = false;
    rcfg.enableAutoExposure = false;
    rcfg.enableGpuProfiler = false;
    rcfg.enableHudOverlay = false;
    renderer::SceneRenderer sr(*dev, {}, rcfg);
    EXPECT_TRUE(sr.Initialize(rhi::Format::RGBA8Unorm).ok(),
                "Initialize SceneRenderer with dynamic entity pool");
    sr.GetCamera().SetPosition(0.0f, 1.5f, 4.8f);
    sr.GetCamera().SetAngles(0.0f, 0.0f);

    engine::ecs::World world;
    engine::ecs::RenderSceneBridge bridge;
    engine::physics::ClothSolver cloth;

    uint64_t fIdx = 1u;
    std::vector<uint8_t> imgEmpty, imgFlat, imgBillowed;
    (void)bridge.Sync(world, 1.0f, sr, false, nullptr, nullptr, 0.016f);
    EXPECT_TRUE(ReadbackFrame(*dev, sr, tex, kW, kH, fIdx, imgEmpty),
                "Render baseline empty scene");

    // Spawn a bright crimson wind flag pinned on its left edge directly in front of camera
    const auto flag = world.CreateEntity("TestWindFlag");
    world.Emplace<engine::ecs::TransformComponent>(flag).SetPosition({0.0f, 1.5f, 0.0f});
    auto& fc = world.Emplace<engine::ecs::ClothComponent>(flag);
    fc.gridWidth = 9u;
    fc.gridHeight = 7u;
    fc.sizeWidth = 2.6f;
    fc.sizeHeight = 1.8f;
    fc.pinMask = 0x2u;  // Left edge pinned
    fc.windLiftDrag = 1.6f;
    fc.color[0] = 0.96f;
    fc.color[1] = 0.22f;
    fc.color[2] = 0.14f;
    fc.color[3] = 1.0f;
    (void)world.UpdateTransformHierarchy();

    cloth.SetWindOverride(true, {1.0f, 0.0f, 0.0f});
    cloth.Step(world, 1.0f / 60.0f, nullptr);
    cloth.SyncToRenderer(world, &sr);
    (void)bridge.Sync(world, 1.0f, sr, false, nullptr, nullptr, 0.016f);
    const uint32_t meshId = cloth.GetClothDynamicMeshId(flag);
    EXPECT_TRUE(meshId >= 4u && sr.IsDynamicMeshValid(meshId),
                "ClothSolver registers live dynamic mesh into SceneRenderer Mega-Buffer");
    EXPECT_TRUE(ReadbackFrame(*dev, sr, tex, kW, kH, fIdx, imgFlat),
                "Render initial XPBD cloth mesh (t0)");

    // Apply strong side-gust wind pushing cloth boldly out of plane & stream vertex updates zero-WaitIdle
    cloth.SetWindOverride(true, {4.0f, 2.5f, 22.0f});
    for (int s = 0; s < 45; ++s) {
        cloth.Step(world, 1.0f / 60.0f, nullptr);
        cloth.SyncToRenderer(world, &sr);
        (void)bridge.Sync(world, 1.0f, sr, false, nullptr, nullptr, 0.016f);
        if (s % 15 == 0) {
            rhi::SubmissionToken tk{};
            EXPECT_TRUE(sr.RenderToTexture(fIdx++, 0.016f, tex, rhi::ResourceState::CopySrc, &tk).ok() &&
                            dev->WaitForToken(tk, 5000000000ull).ok(),
                        "Intermediate cloth dynamic vertex upload frame succeeds (zero WaitIdle)");
        }
    }
    EXPECT_TRUE(ReadbackFrame(*dev, sr, tex, kW, kH, fIdx, imgBillowed),
                "Render wind-billowed XPBD cloth mesh (t1)");

    const double visDiff = MeanRgbDiff(imgEmpty, imgFlat);
    const double deformDiff = MeanRgbDiff(imgFlat, imgBillowed);
    std::cout << "[INFO] Cloth Vulkan visibility diff=" << visDiff
              << " | Wind deformation diff=" << deformDiff << "\n";
    if (isVulkan) {
        EXPECT_TRUE(visDiff > 1.5, "XPBD dynamic cloth mesh visibly renders in Vulkan scene");
        EXPECT_TRUE(deformDiff > 0.8,
                    "Zero-WaitIdle UpdateDynamicMeshVertices visibly animates cloth wind billowing");
    }

    // Destroy cloth entity & verify dynamic mesh + GPU slot cleanly recycled
    world.DestroyEntity(flag);
    cloth.SyncToRenderer(world, &sr);
    const auto finalBridge = bridge.Sync(world, 1.0f, sr, false, nullptr, nullptr, 0.016f);
    EXPECT_TRUE(!sr.IsDynamicMeshValid(meshId) && finalBridge.activeMeshInstances == 0u,
                "Destroying cloth cleanly unregisters dynamic mesh & recycles GPU slot (0 leaks)");

    cloth.Reset(&sr);
    bridge.Reset(&sr, nullptr);
    sr.ShutdownResources();
    (void)dev->Destroy(tex);
    (void)dev->Shutdown();
}

}  // namespace

int main() {
    engine::reflect::ReflectionRegistry::Instance().RegisterBuiltinComponents();
    TestReflectionAndSceneJson();
    TestRigidBodyJointsAndBreakForce();
    TestXpbdClothDeterminismStabilityAndPerf();
    TestVulkanDynamicClothRendering();

    if (gFailCount == 0) {
        std::cout << "\nALL E17 RIGID-BODY JOINTS + XPBD CLOTH TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "\nE17 TESTS FAILED WITH " << gFailCount << " ERROR(S)!\n";
    return 1;
}
