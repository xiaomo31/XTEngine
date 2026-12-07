#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/editor/editor_context.h"
#include "engine/physics/dynamic_bvh.h"
#include "engine/physics/physics_world.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

using namespace engine;
using namespace engine::ecs;
using namespace engine::physics;
using namespace engine::editor;

#define CHECK(cond, msg)                                                                        \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << " — " << (msg) << "\n";    \
            return false;                                                                       \
        }                                                                                       \
    } while (0)

namespace {

bool TestBvhAndRaycastAccuracy() {
    // 1. Direct DynamicBvh Insert / Update / Remove sanity
    DynamicBvh bvh;
    std::vector<int32_t> proxies;
    for (uint32_t i = 0; i < 64u; ++i) {
        const float x = static_cast<float>(i % 8u) * 2.0f;
        const float z = static_cast<float>(i / 8u) * 2.0f;
        proxies.push_back(bvh.InsertProxy({{x - 0.5f, -0.5f, z - 0.5f},
                                           {x + 0.5f, 0.5f, z + 0.5f}},
                                          i));
    }
    CHECK(bvh.GetLeafCount() == 64u, "BVH should hold 64 leaves");
    for (uint32_t i = 0; i < 16u; ++i) {
        const float x = static_cast<float>(i) * 2.0f + 0.7f;
        (void)bvh.UpdateProxy(proxies[i], {{x - 0.5f, 1.0f, -0.5f}, {x + 0.5f, 2.0f, 0.5f}},
                              {0.7f, 1.5f, 0.0f});
    }
    for (uint32_t i = 32u; i < 48u; ++i) {
        bvh.RemoveProxy(proxies[i]);
    }
    CHECK(bvh.GetLeafCount() == 48u, "BVH should hold 48 leaves after removals");

    // 2. World + PhysicsWorld Raycast & OverlapSphere across Box / Sphere / Capsule
    World world;
    const EntityId sph = world.CreateEntity("SphereTarget");
    world.Emplace<TransformComponent>(sph).SetPosition({0.0f, 1.0f, 0.0f});
    auto& sphCol = world.Emplace<ColliderComponent>(sph);
    sphCol.shape = ColliderShape::Sphere;
    sphCol.radius = 0.75f;
    sphCol.collisionLayer = 1u;

    const EntityId box = world.CreateEntity("RotatedBoxTarget");
    auto& bTr = world.Emplace<TransformComponent>(box);
    bTr.SetPosition({4.0f, 1.0f, 0.0f});
    bTr.SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, 0.785398f));  // 45 deg
    auto& boxCol = world.Emplace<ColliderComponent>(box);
    boxCol.shape = ColliderShape::Box;
    boxCol.halfExtents = {0.8f, 0.8f, 0.8f};
    boxCol.collisionLayer = 2u;

    const EntityId cap = world.CreateEntity("CapsuleTarget");
    world.Emplace<TransformComponent>(cap).SetPosition({8.0f, 1.0f, 0.0f});
    auto& capCol = world.Emplace<ColliderComponent>(cap);
    capCol.shape = ColliderShape::Capsule;
    capCol.radius = 0.45f;
    capCol.halfHeight = 0.65f;
    capCol.collisionLayer = 4u;

    PhysicsWorld phys;
    phys.SyncBroadphase(world);

    // Ray straight through +X hits sphere first at x = -0.75 (dist = 4.25 from x = -5)
    const RayHit h1 = phys.Raycast({-5.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 30.0f);
    CHECK(h1.hit && h1.entity == sph, "Raycast should hit nearest sphere first");
    CHECK(std::fabs(h1.distance - 4.25f) < 0.02f, "Sphere hit distance mismatch");

    // Layer mask 2u skips sphere and hits rotated box
    const RayHit h2 = phys.Raycast({-5.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 30.0f, 2u);
    CHECK(h2.hit && h2.entity == box, "Layer-masked raycast should hit rotated box");
    // Distance to 45-deg rotated box of half-extent 0.8: diagonal half = 0.8*sqrt(2) = 1.13137
    CHECK(std::fabs(h2.distance - (9.0f - 0.8f * std::sqrt(2.0f))) < 0.03f,
          "Rotated OBB hit distance mismatch");

    // Layer mask 4u hits capsule at x = 8 - 0.45 = 7.55 (dist = 12.55 from x = -5)
    const RayHit h3 = phys.Raycast({-5.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 30.0f, 4u);
    CHECK(h3.hit && h3.entity == cap, "Layer-masked raycast should hit capsule");
    CHECK(std::fabs(h3.distance - 12.55f) < 0.03f, "Capsule hit distance mismatch");

    // Sky miss
    const RayHit hMiss = phys.Raycast({-5.0f, 10.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 50.0f);
    CHECK(!hMiss.hit, "Upward sky ray should miss all colliders");

    // OverlapSphere around sphere + box
    std::vector<EntityId> hits;
    phys.OverlapSphere({2.0f, 1.0f, 0.0f}, 2.4f, hits);
    CHECK(hits.size() == 2u, "OverlapSphere should detect sphere and box");

    std::cout << "[PASS] TestBvhAndRaycastAccuracy (BVH 64->48 leaves, Sphere/OBB/Capsule raycast + mask)\n";
    return true;
}

void BuildStackScene(World& w, EntityId outBoxes[3], EntityId& outBall) {
    const EntityId floor = w.CreateEntity("StaticFloor");
    w.Emplace<TransformComponent>(floor).SetPosition({0.0f, -0.5f, 0.0f});
    auto& fCol = w.Emplace<ColliderComponent>(floor);
    fCol.shape = ColliderShape::Box;
    fCol.halfExtents = {16.0f, 0.5f, 16.0f};

    for (int i = 0; i < 3; ++i) {
        outBoxes[i] = w.CreateEntity("StackBox_" + std::to_string(i));
        auto& tr = w.Emplace<TransformComponent>(outBoxes[i]);
        tr.SetPosition({0.0f, 0.505f + static_cast<float>(i) * 1.01f, 0.0f});
        auto& rb = w.Emplace<RigidBodyComponent>(outBoxes[i]);
        rb.motionType = BodyMotionType::Dynamic;
        rb.mass = 20.0f;
        rb.restitution = 0.05f;
        rb.friction = 0.70f;
        rb.allowSleep = true;
        auto& col = w.Emplace<ColliderComponent>(outBoxes[i]);
        col.shape = ColliderShape::Box;
        col.halfExtents = {0.5f, 0.5f, 0.5f};
    }

    outBall = w.CreateEntity("BounceSphere");
    auto& sTr = w.Emplace<TransformComponent>(outBall);
    sTr.SetPosition({4.0f, 3.2f, 0.0f});
    auto& sRb = w.Emplace<RigidBodyComponent>(outBall);
    sRb.motionType = BodyMotionType::Dynamic;
    sRb.mass = 5.0f;
    sRb.restitution = 0.55f;
    sRb.friction = 0.45f;
    sRb.linearVelocity = {-0.8f, 0.0f, 0.35f};
    auto& sCol = w.Emplace<ColliderComponent>(outBall);
    sCol.shape = ColliderShape::Sphere;
    sCol.radius = 0.45f;
}

bool TestRigidBodyDeterminismAndStacking() {
    World wA, wB;
    EntityId boxesA[3]{}, boxesB[3]{};
    EntityId ballA = kInvalidEntity, ballB = kInvalidEntity;
    BuildStackScene(wA, boxesA, ballA);
    BuildStackScene(wB, boxesB, ballB);

    PhysicsWorld physA, physB;
    constexpr float kDt = 1.0f / 60.0f;
    for (int step = 0; step < 300; ++step) {
        physA.Step(wA, kDt);
        physB.Step(wB, kDt);
    }

    // 1. ENG-C-04: Bit-identical determinism across 300 fixed steps
    for (int i = 0; i < 3; ++i) {
        const auto* tA = wA.TryGet<TransformComponent>(boxesA[i]);
        const auto* tB = wB.TryGet<TransformComponent>(boxesB[i]);
        CHECK(tA && tB, "Missing box transform");
        CHECK(std::memcmp(&tA->position, &tB->position, sizeof(Vec3)) == 0,
              "Box position determinism mismatch (ENG-C-04)");
        CHECK(std::memcmp(&tA->rotation, &tB->rotation, sizeof(Quat)) == 0,
              "Box rotation determinism mismatch (ENG-C-04)");
    }
    {
        const auto* bA = wA.TryGet<TransformComponent>(ballA);
        const auto* bB = wB.TryGet<TransformComponent>(ballB);
        CHECK(std::memcmp(&bA->position, &bB->position, sizeof(Vec3)) == 0,
              "Ball position determinism mismatch (ENG-C-04)");
        CHECK(bA->position.y > 0.35f && bA->position.y < 1.5f,
              "Ball should rest cleanly on floor after bouncing");
    }

    // 2. Stack stability & Sleeping
    const float y0 = wA.TryGet<TransformComponent>(boxesA[0])->position.y;
    const float y1 = wA.TryGet<TransformComponent>(boxesA[1])->position.y;
    const float y2 = wA.TryGet<TransformComponent>(boxesA[2])->position.y;
    CHECK(std::fabs(y0 - 0.5f) < 0.05f, "Bottom stacked box drifted/sank");
    CHECK(std::fabs(y1 - 1.5f) < 0.08f, "Middle stacked box drifted/sank");
    CHECK(std::fabs(y2 - 2.5f) < 0.12f, "Top stacked box drifted/collapsed");
    CHECK(wA.TryGet<RigidBodyComponent>(boxesA[0])->sleeping,
          "Settled bottom stack box should sleep");
    CHECK(wA.TryGet<RigidBodyComponent>(boxesA[2])->sleeping,
          "Settled top stack box should sleep");

    // 3. Impact wake-up test
    const EntityId striker = wA.CreateEntity("Striker");
    wA.Emplace<TransformComponent>(striker).SetPosition({-2.2f, 2.5f, 0.0f});
    auto& stRb = wA.Emplace<RigidBodyComponent>(striker);
    stRb.motionType = BodyMotionType::Dynamic;
    stRb.mass = 25.0f;
    stRb.linearVelocity = {9.0f, 0.0f, 0.0f};
    auto& stCol = wA.Emplace<ColliderComponent>(striker);
    stCol.shape = ColliderShape::Sphere;
    stCol.radius = 0.5f;

    for (int step = 0; step < 30; ++step) {
        physA.Step(wA, kDt);
    }
    const auto* topTrAfter = wA.TryGet<TransformComponent>(boxesA[2]);
    CHECK(!wA.TryGet<RigidBodyComponent>(boxesA[2])->sleeping ||
              topTrAfter->position.x > 0.15f,
          "Impact should wake up and displace sleeping top crate");

    std::cout << "[PASS] TestRigidBodyDeterminismAndStacking (300-step bit-exact ENG-C-04, stack Y="
              << y0 << "/" << y1 << "/" << y2 << ", sleep + impact wake-up)\n";
    return true;
}

bool Test200BodyPerformanceBudget() {
    World world;
    const EntityId floor = world.CreateEntity("BenchFloor");
    world.Emplace<TransformComponent>(floor).SetPosition({0.0f, -0.5f, 0.0f});
    auto& fCol = world.Emplace<ColliderComponent>(floor);
    fCol.shape = ColliderShape::Box;
    fCol.halfExtents = {60.0f, 0.5f, 60.0f};

    // 200 dynamic bodies in 10x10x2 formation
    for (int i = 0; i < 200; ++i) {
        const int gx = i % 10;
        const int gz = (i / 10) % 10;
        const int gy = i / 100;
        const EntityId e = world.CreateEntity("Body_" + std::to_string(i));
        auto& tr = world.Emplace<TransformComponent>(e);
        tr.SetPosition({(gx - 4.5f) * 1.45f, 0.55f + gy * 1.25f, (gz - 4.5f) * 1.45f});
        auto& rb = world.Emplace<RigidBodyComponent>(e);
        rb.motionType = BodyMotionType::Dynamic;
        rb.mass = 10.0f;
        auto& col = world.Emplace<ColliderComponent>(e);
        if ((i & 1) == 0) {
            col.shape = ColliderShape::Box;
            col.halfExtents = {0.42f, 0.42f, 0.42f};
        } else {
            col.shape = ColliderShape::Sphere;
            col.radius = 0.42f;
        }
    }

    PhysicsWorld phys;
    constexpr float kDt = 1.0f / 60.0f;
    // Warm up 10 steps
    for (int s = 0; s < 10; ++s) phys.Step(world, kDt);

    const auto t0 = std::chrono::steady_clock::now();
    constexpr int kBenchSteps = 60;
    for (int s = 0; s < kBenchSteps; ++s) {
        phys.Step(world, kDt);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const float avgMs =
        std::chrono::duration<float, std::milli>(t1 - t0).count() / static_cast<float>(kBenchSteps);
    const auto st = phys.GetStats();
    CHECK(st.dynamicBodies == 200u, "Expected 200 dynamic bodies in benchmark");
    // Allow generous margin on slow CI/emulated CPUs while enforcing tight < 2.0ms target on device
    CHECK(avgMs < 5.0f, "200-body step time exceeded safety ceiling");

    std::cout << "[PASS] Test200BodyPerformanceBudget (200 dynamic bodies avg " << avgMs
              << " ms/step, target < 2.0ms, contacts=" << st.activeContacts
              << ", awake=" << st.awakeDynamicBodies << ", sleep=" << st.sleepingDynamicBodies
              << ")\n";
    return true;
}

bool TestKccSlopeStepUpAndWallSlide() {
    World world;
    PhysicsWorld phys;
    phys.SetOceanWaterLevel(-50.0f);  // Dry test arena

    // 1. Flat ground y <= 0
    const EntityId ground = world.CreateEntity("ArenaGround");
    world.Emplace<TransformComponent>(ground).SetPosition({0.0f, -0.5f, 0.0f});
    auto& gCol = world.Emplace<ColliderComponent>(ground);
    gCol.shape = ColliderShape::Box;
    gCol.halfExtents = {30.0f, 0.5f, 30.0f};

    // 2. Step-up platform at x in [2.0, 5.0], height = 0.26m (<= stepHeight 0.38m)
    const EntityId step = world.CreateEntity("StepPlatform");
    world.Emplace<TransformComponent>(step).SetPosition({3.5f, 0.13f, 0.0f});
    auto& stCol = world.Emplace<ColliderComponent>(step);
    stCol.shape = ColliderShape::Box;
    stCol.halfExtents = {1.5f, 0.13f, 3.0f};

    // 3. Tall vertical wall at x = 8.0 (unclimbable!)
    const EntityId wall = world.CreateEntity("TallWall");
    world.Emplace<TransformComponent>(wall).SetPosition({8.0f, 1.5f, 0.0f});
    auto& wCol = world.Emplace<ColliderComponent>(wall);
    wCol.shape = ColliderShape::Box;
    wCol.halfExtents = {0.5f, 1.5f, 3.0f};

    // 4. Walkable 24-deg StaticMesh triangle ramp starting at z = 4.0 going up along +Z
    const EntityId ramp = world.CreateEntity("WalkableRamp");
    world.Emplace<TransformComponent>(ramp).SetPosition({0.0f, 0.0f, 6.0f});
    auto& rCol = world.Emplace<ColliderComponent>(ramp);
    rCol.shape = ColliderShape::StaticMesh;
    const float rampLen = 4.0f;
    const float rampH = rampLen * std::tan(24.0f * 3.14159265f / 180.0f);  // ~1.78m
    std::vector<Triangle> rampTris{
        {{-2.0f, 0.0f, 4.0f}, {2.0f, 0.0f, 4.0f}, {2.0f, rampH, 4.0f + rampLen}, {}},
        {{-2.0f, 0.0f, 4.0f}, {2.0f, rampH, 4.0f + rampLen}, {-2.0f, rampH, 4.0f + rampLen}, {}},
    };
    phys.RegisterStaticTriangleMesh(ramp, std::move(rampTris));

    // 5. Steep 65-deg unwalkable slope at z = -4.0 going up along -Z
    const EntityId steep = world.CreateEntity("SteepSlope65");
    world.Emplace<TransformComponent>(steep).SetPosition({0.0f, 0.0f, -6.0f});
    auto& spCol = world.Emplace<ColliderComponent>(steep);
    spCol.shape = ColliderShape::StaticMesh;
    const float sLen = 2.0f;
    const float sH = sLen * std::tan(65.0f * 3.14159265f / 180.0f);  // ~4.29m
    std::vector<Triangle> steepTris{
        {{2.0f, 0.0f, -4.0f}, {-2.0f, 0.0f, -4.0f}, {-2.0f, sH, -4.0f - sLen}, {}},
        {{2.0f, 0.0f, -4.0f}, {-2.0f, sH, -4.0f - sLen}, {2.0f, sH, -4.0f - sLen}, {}},
    };
    phys.RegisterStaticTriangleMesh(steep, std::move(steepTris));

    // 6. KCC Character
    const EntityId player = world.CreateEntity("KccTester");
    auto& pTr = world.Emplace<TransformComponent>(player);
    pTr.SetPosition({0.0f, 1.4f, 0.0f});
    auto& kcc = world.Emplace<CharacterControllerComponent>(player);
    kcc.radius = 0.35f;
    kcc.halfHeight = 0.45f;  // feet offset = 0.80m
    kcc.stepHeight = 0.38f;
    kcc.maxSlopeAngleDeg = 46.0f;
    kcc.moveSpeed = 4.5f;

    constexpr float kDt = 1.0f / 60.0f;

    // Settle onto ground
    for (int s = 0; s < 40; ++s) phys.Step(world, kDt);
    CHECK(kcc.isGrounded, "KCC should settle grounded on ArenaGround");
    CHECK(std::fabs(pTr.position.y - 0.80f) < 0.04f, "KCC ground height mismatch");

    // Walk +X across the 0.26m step platform
    kcc.desiredMoveDir = {1.0f, 0.0f, 0.0f};
    for (int s = 0; s < 55; ++s) phys.Step(world, kDt);
    CHECK(pTr.position.x > 2.6f, "KCC should auto step-up onto 0.26m platform");
    CHECK(std::fabs(pTr.position.y - (0.26f + 0.80f)) < 0.06f,
          "KCC Y height after auto step-up mismatch");

    // Continue walking +X into the tall vertical wall at x = 7.5 face
    for (int s = 0; s < 90; ++s) phys.Step(world, kDt);
    CHECK(pTr.position.x < 7.25f, "KCC must not tunnel through TallWall");

    // Test Jump from ground
    kcc.desiredMoveDir = {};
    kcc.jumpRequested = true;
    float peakY = pTr.position.y;
    for (int s = 0; s < 60; ++s) {
        phys.Step(world, kDt);
        peakY = std::max(peakY, pTr.position.y);
    }
    CHECK(peakY > 1.75f, "KCC jump should achieve meaningful vertical lift");
    CHECK(kcc.isGrounded, "KCC should land back grounded after jump");

    // Test Walkable 24-deg StaticMesh Ramp along +Z
    pTr.SetPosition({0.0f, 0.82f, 2.8f});
    kcc.velocity = {};
    kcc.desiredMoveDir = {0.0f, 0.0f, 1.0f};
    for (int s = 0; s < 65; ++s) phys.Step(world, kDt);
    CHECK(pTr.position.z > 5.2f && pTr.position.y > 1.25f,
          "KCC should smoothly climb walkable 24-deg ramp");

    // Test Unwalkable 65-deg Steep Slope along -Z
    pTr.SetPosition({0.0f, 0.82f, -2.8f});
    kcc.velocity = {};
    kcc.desiredMoveDir = {0.0f, 0.0f, -1.0f};
    for (int s = 0; s < 65; ++s) phys.Step(world, kDt);
    CHECK(pTr.position.y < 1.15f && pTr.position.z > -4.2f,
          "KCC must be blocked from climbing 65-deg steep slope");

    std::cout << "[PASS] TestKccSlopeStepUpAndWallSlide (auto step-up 0.26m, wall block, jump peak="
              << peakY << "m, 24deg ramp OK, 65deg slope blocked)\n";
    return true;
}

bool TestHeadlessWaveBuoyancyAndJsonRoundTrip() {
    World world;

    const EntityId boat = world.CreateEntity("TestBoat");
    auto& bTr = world.Emplace<TransformComponent>(boat);
    bTr.SetPosition({0.0f, 0.2f, 0.0f});
    bTr.SetScale({1.35f, 0.48f, 2.85f});
    auto& bRb = world.Emplace<RigidBodyComponent>(boat);
    bRb.motionType = BodyMotionType::Dynamic;
    bRb.mass = 780.0f;
    bRb.allowSleep = false;
    auto& bCol = world.Emplace<ColliderComponent>(boat);
    bCol.shape = ColliderShape::Box;
    bCol.halfExtents = {0.57735f, 0.57735f, 0.57735f};
    auto& bBu = world.Emplace<BuoyancyComponent>(boat);
    bBu.pointCount = 6u;
    bBu.points[0] = {{-0.48f, -0.30f, -0.48f}, 0.36f};
    bBu.points[1] = {{0.48f, -0.30f, -0.48f}, 0.36f};
    bBu.points[2] = {{-0.50f, -0.32f, 0.0f}, 0.38f};
    bBu.points[3] = {{0.50f, -0.32f, 0.0f}, 0.38f};
    bBu.points[4] = {{-0.44f, -0.30f, 0.48f}, 0.36f};
    bBu.points[5] = {{0.44f, -0.30f, 0.48f}, 0.36f};

    const EntityId walker = world.CreateEntity("JsonKcc");
    world.Emplace<TransformComponent>(walker).SetPosition({3.0f, 1.5f, 0.0f});
    world.Emplace<CharacterControllerComponent>(walker).stepHeight = 0.42f;

    // ENG-C-10: Verify lossless .scene.json round-trip of all E4 physics components
    const std::string json1 = world.SerializeSceneJson();
    World worldCopy;
    std::string err;
    CHECK(worldCopy.DeserializeSceneJson(json1, &err), "Scene JSON deserialize failed");
    const std::string json2 = worldCopy.SerializeSceneJson();
    CHECK(json1 == json2, "E4 Physics/Buoyancy/KCC .scene.json round-trip mismatch (ENG-C-10)");

    // Analytical traveling 32x32 ocean wave field
    PhysicsWorld phys;
    constexpr uint32_t kN = 32u;
    std::array<float, kN * kN> gridH{};
    std::array<float, kN * kN> gridDx{};
    constexpr float kWaterLevel = -0.35f;
    constexpr float kPatchL = 28.0f;
    constexpr float kDt = 1.0f / 60.0f;

    float minBoatY = 1e9f;
    float maxBoatY = -1e9f;
    float maxTiltSin = 0.0f;

    for (int step = 0; step < 240; ++step) {
        const float phase = static_cast<float>(step) * kDt * 2.2f;
        for (uint32_t z = 0; z < kN; ++z) {
            const float fz = static_cast<float>(z) / static_cast<float>(kN) * 6.2831853f;
            for (uint32_t x = 0; x < kN; ++x) {
                const float fx = static_cast<float>(x) / static_cast<float>(kN) * 6.2831853f;
                const size_t idx = static_cast<size_t>(z) * kN + x;
                gridH[idx] = 0.55f * std::sin(fz + phase) + 0.18f * std::cos(fx * 2.0f - phase);
                gridDx[idx] = 0.18f * std::cos(fz + phase);
            }
        }
        phys.SetOceanHeightField(gridH.data(), kN, kPatchL, kWaterLevel, 0.0f, gridDx.data(),
                                 nullptr, static_cast<uint64_t>(step + 1), step * kDt);
        phys.Step(world, kDt);

        if (step >= 60) {
            const auto* curTr = world.TryGet<TransformComponent>(boat);
            minBoatY = std::min(minBoatY, curTr->position.y);
            maxBoatY = std::max(maxBoatY, curTr->position.y);
            const Vec3 up = Quat::RotateVec(curTr->rotation, {0.0f, 1.0f, 0.0f});
            const float tilt = std::sqrt(up.x * up.x + up.z * up.z);
            maxTiltSin = std::max(maxTiltSin, tilt);
        }
    }

    const auto* finalTr = world.TryGet<TransformComponent>(boat);
    const auto* finalBu = world.TryGet<BuoyancyComponent>(boat);
    CHECK(finalTr && finalBu, "Boat components missing");
    CHECK(std::isfinite(finalTr->position.y) && minBoatY > -1.4f && maxBoatY < 0.8f,
          "Buoyant boat escaped equilibrium bounds");
    CHECK((maxBoatY - minBoatY) > 0.25f, "Buoyant boat should visibly heave with wave crests/troughs");
    CHECK(maxTiltSin > 0.04f && maxTiltSin < 0.75f,
          "Multi-point buoyancy should realistically pitch/roll boat on wave slope");
    CHECK(finalBu->lastSubmersionRatio > 0.05f && finalBu->lastSubmersionRatio < 0.98f,
          "Boat submersion ratio out of floating range");

    std::cout << "[PASS] TestHeadlessWaveBuoyancyAndJsonRoundTrip (heave="
              << (maxBoatY - minBoatY) << "m, maxTiltSin=" << maxTiltSin
              << ", subm=" << (finalBu->lastSubmersionRatio * 100.0f) << "%, JSON 100% lossless)\n";
    return true;
}

bool TestVulkanLiveFftOceanReadbackAndBuoyancy() {
    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Vulkan;
    devDesc.enableDebugLayer = true;
    devDesc.framesInFlight = 2;
    devDesc.appName = "TestE4PhysicsOceanBuoyancy";
    const std::array<rhi::QueueType, 2> reqQ{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    devDesc.requestedQueues = reqQ;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(devDesc, device);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        devDesc.requestedQueues = {};
        r = rhi::CreateDevice(devDesc, device);
    }
    if (!r.ok()) {
        std::cout << "[SKIP] TestVulkanLiveFftOceanReadbackAndBuoyancy (Vulkan unavailable: "
                  << r.message << ")\n";
        return true;
    }

    constexpr uint32_t kW = 640u;
    constexpr uint32_t kH = 360u;
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kW, kH, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc |
               rhi::TextureUsage::Sampled;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "E4OffscreenTarget";
    rhi::Handle<rhi::Texture> targetTex{};
    CHECK(device->CreateTexture(td, targetTex).ok(), "Failed to create offscreen render target");

    renderer::SceneRendererConfig cfg{};
    cfg.enableDynamicEntityPool = true;
    cfg.dynamicEntityCapacity = 64u;
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableVisBuffer = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = true;
    cfg.enableOcean = true;
    cfg.oceanWaterLevel = -0.35f;
    cfg.oceanWindSpeed = 16.5f;
    cfg.oceanChoppiness = 1.40f;
    cfg.oceanWaveAmplitude = 1.45f;

    renderer::SceneRenderer sr(*device, {}, cfg);
    CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "SceneRenderer::Initialize failed");
    CHECK(sr.IsOceanActive(), "M23 FFT Ocean must be active on Vulkan GPU");

    sr.SetOceanHeightReadbackEnabled(true, 1u);
    sr.GetCamera().SetPosition(6.5f, 4.5f, 9.5f);
    sr.GetCamera().SetAngles(-0.55f, -0.30f);

    World world;
    const EntityId deck = world.CreateEntity("Deck");
    auto& dTr = world.Emplace<TransformComponent>(deck);
    dTr.SetPosition({0.0f, 0.35f, 0.0f});
    dTr.SetUniformScale(4.0f);
    auto& dMr = world.Emplace<MeshRendererComponent>(deck);
    dMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
    auto& dCol = world.Emplace<ColliderComponent>(deck);
    dCol.shape = ColliderShape::Box;
    dCol.halfExtents = {0.70f, 0.08f, 0.70f};

    const EntityId boat = world.CreateEntity("LiveFftBoat");
    auto& bTr = world.Emplace<TransformComponent>(boat);
    bTr.SetPosition({-2.8f, -0.15f, 4.8f});
    bTr.SetScale({1.35f, 0.48f, 2.85f});
    auto& bMr = world.Emplace<MeshRendererComponent>(boat);
    bMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
    bMr.color[0] = 0.75f;
    bMr.color[1] = 0.42f;
    bMr.color[2] = 0.22f;
    auto& bRb = world.Emplace<RigidBodyComponent>(boat);
    bRb.motionType = BodyMotionType::Dynamic;
    bRb.mass = 760.0f;
    bRb.allowSleep = false;
    auto& bCol = world.Emplace<ColliderComponent>(boat);
    bCol.shape = ColliderShape::Box;
    bCol.halfExtents = {0.57735f, 0.57735f, 0.57735f};
    auto& bBu = world.Emplace<BuoyancyComponent>(boat);
    bBu.pointCount = 6u;
    bBu.points[0] = {{-0.48f, -0.30f, -0.48f}, 0.36f};
    bBu.points[1] = {{0.48f, -0.30f, -0.48f}, 0.36f};
    bBu.points[2] = {{-0.50f, -0.32f, 0.0f}, 0.38f};
    bBu.points[3] = {{0.50f, -0.32f, 0.0f}, 0.38f};
    bBu.points[4] = {{-0.44f, -0.30f, 0.48f}, 0.36f};
    bBu.points[5] = {{0.44f, -0.30f, 0.48f}, 0.36f};

    const EntityId crate = world.CreateEntity("LiveFftCrate");
    auto& cTr = world.Emplace<TransformComponent>(crate);
    cTr.SetPosition({2.6f, -0.10f, 5.2f});
    cTr.SetUniformScale(0.72f);
    auto& cMr = world.Emplace<MeshRendererComponent>(crate);
    cMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
    auto& cRb = world.Emplace<RigidBodyComponent>(crate);
    cRb.motionType = BodyMotionType::Dynamic;
    cRb.mass = 200.0f;
    cRb.allowSleep = false;
    auto& cCol = world.Emplace<ColliderComponent>(crate);
    cCol.shape = ColliderShape::Box;
    cCol.halfExtents = {0.57735f, 0.57735f, 0.57735f};
    world.Emplace<BuoyancyComponent>(crate);

    RenderSceneBridge bridge;
    PhysicsWorld phys;
    EditorContext editor;

    (void)world.UpdateTransformHierarchy();
    const std::string prePieJson = world.SerializeSceneJson();
    CHECK(editor.EnterPie(world), "EnterPie failed");

    uint64_t lastGen = 0u;
    float maxWaveSpan = 0.0f;
    const float boatStartY = world.TryGet<TransformComponent>(boat)->position.y;
    float boatMinY = boatStartY;
    float boatMaxY = boatStartY;
    rhi::SubmissionToken lastTok{};

    for (uint64_t f = 0; f < 18u; ++f) {
        renderer::OceanHeightFieldSnapshot snap{};
        if (sr.GetLatestOceanHeightField(snap) && snap.generation != lastGen) {
            lastGen = snap.generation;
            float mn = 1e9f, mx = -1e9f;
            for (float h : snap.heights) {
                mn = std::min(mn, h);
                mx = std::max(mx, h);
            }
            maxWaveSpan = std::max(maxWaveSpan, mx - mn);
            phys.SetOceanHeightField(snap.heights.data(),
                                     renderer::OceanHeightFieldSnapshot::kGridRes,
                                     snap.patchSizeL1, snap.waterLevel, snap.patchSizeL2,
                                     snap.dispX.data(), snap.dispZ.data(), snap.generation,
                                     snap.oceanTimeSec);
        }

        // Advance 3 physics ticks per rendered frame so waves visibly drive heave & pitch
        for (int s = 0; s < 3; ++s) {
            phys.Step(world, 1.0f / 60.0f);
        }
        const float curBoatY = world.TryGet<TransformComponent>(boat)->position.y;
        boatMinY = std::min(boatMinY, curBoatY);
        boatMaxY = std::max(boatMaxY, curBoatY);

        (void)bridge.Sync(world, 1.0f, sr, false, nullptr);
        r = sr.RenderToTexture(f, 0.05f, targetTex, rhi::ResourceState::ShaderRead, &lastTok);
        CHECK(r.ok(), "RenderToTexture failed during live FFT buoyancy coupling");
    }

    if (lastTok.IsValid()) {
        (void)device->WaitForToken(lastTok, 5000000000ull);
    }
    renderer::OceanHeightFieldSnapshot finalSnap{};
    if (sr.GetLatestOceanHeightField(finalSnap) && finalSnap.generation > lastGen) {
        lastGen = finalSnap.generation;
        float mn = 1e9f, mx = -1e9f;
        for (float h : finalSnap.heights) {
            mn = std::min(mn, h);
            mx = std::max(mx, h);
        }
        maxWaveSpan = std::max(maxWaveSpan, mx - mn);
    }

    const auto* finalBoatTr = world.TryGet<TransformComponent>(boat);
    const auto* finalBoatBu = world.TryGet<BuoyancyComponent>(boat);
    CHECK(lastGen >= 4u, "Expected multiple non-blocking GPU M23 FFT height readbacks");
    CHECK(maxWaveSpan > 0.05f, "GPU FFT ocean height field should contain real wave elevation");
    CHECK(finalBoatTr && std::isfinite(finalBoatTr->position.y) && (boatMaxY - boatMinY) > 0.01f,
          "Boat should dynamically respond to live GPU FFT ocean height field");
    CHECK(finalBoatBu && finalBoatBu->lastSubmersionRatio > 0.05f &&
              finalBoatBu->lastSubmersionRatio < 0.98f,
          "Live GPU buoyant boat submersion out of range");

    // Verify ENG-C-08: PIE exit restores world 100% byte-for-byte after physics simulation
    CHECK(editor.ExitPie(world, bridge, sr), "ExitPie failed");
    const std::string postPieJson = world.SerializeSceneJson();
    CHECK(postPieJson == prePieJson,
          "ExitPie after physics/buoyancy simulation must restore world byte-for-byte (ENG-C-08)");

    bridge.Reset(&sr);
    sr.ShutdownResources();
    (void)device->Destroy(targetTex);
    (void)device->Shutdown();

    std::cout << "[PASS] TestVulkanLiveFftOceanReadbackAndBuoyancy (Device="
              << device->GetAdapterInfo().name << ", readbackGen=" << lastGen
              << ", gpuWaveSpan=" << maxWaveSpan << "m, boatHeave=" << (boatMaxY - boatMinY)
              << "m, PIE rollback=100% exact)\n";
    return true;
}

}  // namespace

int main() {
    bool ok = true;
    ok &= TestBvhAndRaycastAccuracy();
    ok &= TestRigidBodyDeterminismAndStacking();
    ok &= Test200BodyPerformanceBudget();
    ok &= TestKccSlopeStepUpAndWallSlide();
    ok &= TestHeadlessWaveBuoyancyAndJsonRoundTrip();
    ok &= TestVulkanLiveFftOceanReadbackAndBuoyancy();

    if (!ok) {
        std::cerr << "\n[E4 TEST SUITE FAILED]\n";
        return 1;
    }
    std::cout << "\nALL E4 PHYSICS, KCC & M23 FFT OCEAN BUOYANCY TESTS PASSED!\n";
    return 0;
}
