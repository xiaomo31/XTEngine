#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/event_bus.h"
#include "core/fixed_clock.h"
#include "core/job_system.h"
#include "core/math.h"
#include "core/vfs.h"
#include "ecs/command_buffer.h"
#include "ecs/components.h"
#include "ecs/world.h"

namespace {

int gFailures = 0;

#define EXPECT_TRUE(cond, msg)                                                                  \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg) << ")\n";    \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

#define EXPECT_NEAR(a, b, eps, msg)                                                             \
    do {                                                                                        \
        if (std::fabs((a) - (b)) > (eps)) {                                                     \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg)              \
                      << "): got " << (a) << ", expected " << (b) << "\n";                      \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

using namespace engine;
using namespace engine::ecs;

void TestJobSystem() {
    JobSystem jobs;
    jobs.Initialize(4u);
    EXPECT_TRUE(jobs.IsInitialized(), "JobSystem initialized");
    EXPECT_TRUE(jobs.GetWorkerCount() == 4u, "JobSystem has 4 workers");

    constexpr uint32_t kCount = 100000u;
    std::vector<uint64_t> values(kCount, 0u);
    JobSystem::Counter c1{};
    jobs.Dispatch(
        kCount, 1024u,
        [&](uint32_t begin, uint32_t end) {
            for (uint32_t i = begin; i < end; ++i) {
                values[i] = static_cast<uint64_t>(i) + 1ull;
            }
        },
        &c1);
    jobs.Wait(c1);

    uint64_t sum = 0;
    for (uint64_t v : values) sum += v;
    const uint64_t expectedSum =
        static_cast<uint64_t>(kCount) * (static_cast<uint64_t>(kCount) + 1ull) / 2ull;
    EXPECT_TRUE(sum == expectedSum, "Parallel Dispatch sum exact");

    // Nested Submit + Wait from inside workers (proves work-helping is deadlock-free)
    std::atomic<uint32_t> nestedDone{0u};
    JobSystem::Counter outer{};
    for (uint32_t t = 0; t < 16u; ++t) {
        jobs.Submit(
            [&]() {
                JobSystem::Counter inner{};
                for (uint32_t k = 0; k < 4u; ++k) {
                    jobs.Submit([&]() { nestedDone.fetch_add(1u, std::memory_order_relaxed); },
                                &inner);
                }
                jobs.Wait(inner);
            },
            &outer);
    }
    jobs.Wait(outer);
    EXPECT_TRUE(nestedDone.load() == 64u, "Nested work-helping Wait completed without deadlock");

    jobs.Shutdown();
    EXPECT_TRUE(!jobs.IsInitialized(), "JobSystem shutdown clean");
}

void TestEventBus() {
    struct PingEvent {
        int value = 0;
    };
    struct PongEvent {
        std::string label;
    };

    EventBus bus;
    int pingSum = 0;
    int pongCount = 0;
    const auto sub1 = bus.Subscribe<PingEvent>([&](const PingEvent& e) { pingSum += e.value; });
    const auto sub2 = bus.Subscribe<PingEvent>([&](const PingEvent& e) { pingSum += e.value * 2; });
    (void)bus.Subscribe<PongEvent>([&](const PongEvent& e) {
        if (e.label == "hello") ++pongCount;
    });

    bus.Publish(PingEvent{5});
    EXPECT_TRUE(pingSum == 15, "Sync Publish invokes both subscribers");

    bus.Unsubscribe<PingEvent>(sub2);
    bus.Enqueue(PingEvent{10});
    bus.Enqueue(PongEvent{"hello"});
    EXPECT_TRUE(pingSum == 15 && pongCount == 0, "Queued events wait until Flush");

    bus.Flush();
    EXPECT_TRUE(pingSum == 25 && pongCount == 1, "Flush delivers queued events and respects Unsubscribe");

    bus.Unsubscribe<PingEvent>(sub1);
    bus.Publish(PingEvent{100});
    EXPECT_TRUE(pingSum == 25, "Unsubscribed handler no longer receives events");
}

void TestVfs() {
    Vfs vfs;
    vfs.Mount("user://", "build/test_e1_vfs");

    const std::string resolved = vfs.ResolvePath("user://nested/hello.txt");
    EXPECT_TRUE(resolved == "build/test_e1_vfs/nested/hello.txt", "Vfs resolves virtual scheme");

    const std::string payload = "XTEngine-VFS-Payload-12345\n";
    EXPECT_TRUE(vfs.WriteText("user://nested/hello.txt", payload), "Vfs WriteText succeeds");
    EXPECT_TRUE(vfs.Exists("user://nested/hello.txt"), "Vfs Exists returns true");

    std::string readBack;
    EXPECT_TRUE(vfs.ReadText("user://nested/hello.txt", readBack), "Vfs ReadText succeeds");
    EXPECT_TRUE(readBack == payload, "Vfs ReadText matches exact content");

    std::vector<uint8_t> bin;
    EXPECT_TRUE(vfs.ReadBinary("user://nested/hello.txt", bin), "Vfs ReadBinary succeeds");
    EXPECT_TRUE(bin.size() == payload.size(), "Vfs ReadBinary size matches");

    vfs.Unmount("user://");
    EXPECT_TRUE(vfs.ResolvePath("user://nested/hello.txt") == "user://nested/hello.txt",
                "Vfs Unmount restores passthrough");
}

void TestFixedClock() {
    FixedClock clock(1.0 / 60.0, 0.1, 8u);
    uint32_t totalSteps = 0;
    for (int f = 0; f < 60; ++f) {
        totalSteps += clock.Advance(1.0 / 60.0);
    }
    EXPECT_TRUE(totalSteps >= 59u && totalSteps <= 60u, "FixedClock runs ~60 steps in 1.0s");
    EXPECT_TRUE(clock.GetInterpAlpha() >= 0.0f && clock.GetInterpAlpha() <= 1.0f,
                "FixedClock interp alpha in [0, 1]");

    // Spiral-of-death stall protection: 5.0s hitch must clamp to maxFrameDt (0.1s -> 6 steps)
    const uint32_t stallSteps = clock.Advance(5.0);
    EXPECT_TRUE(stallSteps <= 6u, "FixedClock clamps huge frame dt against spiral of death");
}

void TestGenerationalEntityLifecycle() {
    World world;
    std::vector<EntityId> created;
    for (int i = 0; i < 64; ++i) {
        EntityId e = world.CreateEntity("E_" + std::to_string(i));
        world.Emplace<TransformComponent>(e).SetPosition({static_cast<float>(i), 0.0f, 0.0f});
        created.push_back(e);
    }
    EXPECT_TRUE(world.GetAliveEntityCount() == 64u, "Created 64 entities");

    // Destroy even entities
    for (int i = 0; i < 64; i += 2) {
        world.DestroyEntity(created[i]);
    }
    EXPECT_TRUE(world.GetAliveEntityCount() == 32u, "32 alive after destroying half");

    // Stale handles must be rejected immediately (ENG-C-02)
    for (int i = 0; i < 64; i += 2) {
        EXPECT_TRUE(!world.IsAlive(created[i]), "Destroyed entity IsAlive==false");
        EXPECT_TRUE(world.TryGet<TransformComponent>(created[i]) == nullptr,
                    "Destroyed entity TryGet==nullptr");
    }

    // Re-create 32 entities -> must reuse indices with bumped generation
    uint32_t reusedWithNewGen = 0;
    for (int i = 0; i < 32; ++i) {
        EntityId e = world.CreateEntity("Reused_" + std::to_string(i));
        EXPECT_TRUE(world.IsAlive(e), "Newly created entity alive");
        if (e.generation > 1u) ++reusedWithNewGen;
    }
    EXPECT_TRUE(reusedWithNewGen == 32u, "All 32 recycled slots incremented generation");
    EXPECT_TRUE(world.GetAliveEntityCount() == 64u, "64 alive after recycling");

    // Old stale handles remain invalid even after slots were reallocated!
    for (int i = 0; i < 64; i += 2) {
        EXPECT_TRUE(!world.IsAlive(created[i]), "Stale handle remains invalid after slot reuse");
    }
}

void TestHierarchyAndPerformance() {
    World world;
    const EntityId root = world.CreateEntity("Root");
    auto& rTr = world.Emplace<TransformComponent>(root);
    rTr.SetPosition({10.0f, 2.0f, 0.0f});
    // Rotate +90 deg around Y: local +X (2,0,0) becomes world -Z (0,0,-2)
    rTr.SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, 1.57079632679f));

    const EntityId child = world.CreateEntity("Child");
    auto& cTr = world.Emplace<TransformComponent>(child);
    cTr.SetPosition({2.0f, 0.0f, 0.0f});
    EXPECT_TRUE(world.SetParent(child, root), "SetParent child -> root succeeds");

    const EntityId grand = world.CreateEntity("GrandChild");
    auto& gTr = world.Emplace<TransformComponent>(grand);
    gTr.SetPosition({0.0f, 3.0f, 0.0f});
    EXPECT_TRUE(world.SetParent(grand, child), "SetParent grand -> child succeeds");

    // Cycle rejection (ENG-C-03)
    EXPECT_TRUE(!world.SetParent(root, root), "Self-parenting rejected");
    EXPECT_TRUE(!world.SetParent(root, grand), "Ancestor->descendant cycle rejected");

    const uint32_t updated = world.UpdateTransformHierarchy();
    EXPECT_TRUE(updated == 3u, "All 3 dirty transforms updated");

    const Vec3 gPos = world.TryGet<TransformComponent>(grand)->worldMatrix.ExtractTranslation();
    EXPECT_NEAR(gPos.x, 10.0f, 1e-3f, "GrandChild world X");
    EXPECT_NEAR(gPos.y, 5.0f, 1e-3f, "GrandChild world Y");
    EXPECT_NEAR(gPos.z, -2.0f, 1e-3f, "GrandChild world Z");

    // Recursive destroy cleans whole subtree
    world.DestroyEntity(root);
    EXPECT_TRUE(world.GetAliveEntityCount() == 0u, "DestroyEntity recursively destroys subtree");

    // 10,000-entity 3-level hierarchy benchmark (ENG-Q-01)
    World perfWorld;
    for (int r = 0; r < 1000; ++r) {
        const EntityId rId = perfWorld.CreateEntity("R");
        perfWorld.Emplace<TransformComponent>(rId).SetPosition({static_cast<float>(r), 0.0f, 0.0f});
        for (int c = 0; c < 3; ++c) {
            const EntityId cId = perfWorld.CreateEntity("C");
            perfWorld.Emplace<TransformComponent>(cId).SetPosition({1.0f, static_cast<float>(c), 0.0f});
            perfWorld.SetParent(cId, rId);
            for (int g = 0; g < 2; ++g) {
                const EntityId gId = perfWorld.CreateEntity("G");
                perfWorld.Emplace<TransformComponent>(gId).SetPosition({0.0f, 0.0f, static_cast<float>(g + 1)});
                perfWorld.SetParent(gId, cId);
            }
        }
    }
    // 1000 * (1 + 3 + 6) = 10,000 entities
    EXPECT_TRUE(perfWorld.GetAliveEntityCount() == 10000u, "Spawned 10,000 hierarchical entities");

    const auto t0 = std::chrono::steady_clock::now();
    const uint32_t dirtyUpdated = perfWorld.UpdateTransformHierarchy();
    const auto t1 = std::chrono::steady_clock::now();
    const double coldMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    EXPECT_TRUE(dirtyUpdated == 10000u, "Updated all 10,000 hierarchical transforms");
    const uint32_t cleanUpdated = perfWorld.UpdateTransformHierarchy();
    EXPECT_TRUE(cleanUpdated == 0u, "Second pass with no dirty transforms updates 0 entities");

    // Steady-state frame: mark all 1,000 roots dirty -> propagates through all 10,000 nodes
    perfWorld.ForEach<TransformComponent, HierarchyComponent>(
        [](EntityId, TransformComponent& tr, const HierarchyComponent& h) {
            if (h.depth == 0u) tr.MarkDirty();
        });
    const auto t2 = std::chrono::steady_clock::now();
    const uint32_t warmUpdated = perfWorld.UpdateTransformHierarchy();
    const auto t3 = std::chrono::steady_clock::now();
    const double warmMs = std::chrono::duration<double, std::milli>(t3 - t2).count();

    EXPECT_TRUE(warmUpdated == 10000u, "Steady-state root dirtiness propagated to all 10,000 nodes");
    EXPECT_TRUE(warmMs < 5.0, "Steady-state 10k hierarchy update completes within budget");

    std::cout << "[E1 Benchmark] 10,000-entity 3-level Hierarchy UpdateTransformHierarchy: cold="
              << coldMs << " ms, steady-state=" << warmMs
              << " ms (clean pass: " << cleanUpdated << " updates)\n";
}

void TestSceneJsonRoundTrip() {
    World src;
    const EntityId env = src.CreateEntity("EnvSingleton");
    auto& atmo = src.Emplace<AtmosphereComponent>(env);
    atmo.sunAzimuthDeg = 175.5f;
    atmo.sunElevationDeg = 8.25f;
    atmo.cloudCoverage = 0.62f;
    auto& oc = src.Emplace<OceanComponent>(env);
    oc.waterLevel = -0.45f;
    oc.windSpeed = 16.5f;

    const EntityId cam = src.CreateEntity("MainCam");
    src.Emplace<TransformComponent>(cam).SetPosition({1.0f, 4.0f, 12.0f});
    auto& cc = src.Emplace<CameraComponent>(cam);
    cc.fovYDeg = 55.0f;
    cc.yawRad = 0.35f;
    cc.pitchRad = -0.20f;

    const EntityId parent = src.CreateEntity("TowerBase");
    auto& pTr = src.Emplace<TransformComponent>(parent);
    pTr.SetPosition({3.0f, 1.5f, -2.0f});
    pTr.SetUniformScale(2.0f);
    auto& pMr = src.Emplace<MeshRendererComponent>(parent);
    pMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cylinder);
    pMr.materialSlot = 2u;
    pMr.color[0] = 0.9f;
    pMr.color[1] = 0.5f;
    pMr.color[2] = 0.2f;

    const EntityId child = src.CreateEntity("BeaconLight");
    auto& cTr = src.Emplace<TransformComponent>(child);
    cTr.SetPosition({0.0f, 2.5f, 0.0f});
    auto& cMr = src.Emplace<MeshRendererComponent>(child);
    cMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
    cMr.materialSlot = 1u;
    auto& cLt = src.Emplace<LightComponent>(child);
    cLt.kind = LightComponent::Kind::Spot;
    cLt.intensity = 24.0f;
    cLt.range = 18.0f;
    cLt.innerConeDeg = 18.0f;
    cLt.outerConeDeg = 36.0f;
    src.SetParent(child, parent);

    (void)src.UpdateTransformHierarchy();
    const Vec3 expectedBeaconWorld =
        src.TryGet<TransformComponent>(child)->worldMatrix.ExtractTranslation();

    const std::string json = src.SerializeSceneJson();
    EXPECT_TRUE(!json.empty(), "Serialized .scene.json non-empty");

    World dst;
    std::string err;
    EXPECT_TRUE(dst.DeserializeSceneJson(json, &err), "DeserializeSceneJson succeeded");
    if (!err.empty()) {
        std::cerr << "Deserialize error: " << err << "\n";
    }
    EXPECT_TRUE(dst.GetAliveEntityCount() == src.GetAliveEntityCount(),
                "Deserialized entity count exact");

    (void)dst.UpdateTransformHierarchy();

    bool foundBeacon = false;
    bool foundEnv = false;
    bool foundCam = false;
    dst.ForEach<TagComponent>([&](EntityId eid, const TagComponent& tag) {
        if (tag.name == "BeaconLight") {
            foundBeacon = true;
            EXPECT_TRUE(dst.GetParent(eid).IsValid(), "BeaconLight kept parent link");
            const auto* tr = dst.TryGet<TransformComponent>(eid);
            const auto* mr = dst.TryGet<MeshRendererComponent>(eid);
            const auto* lt = dst.TryGet<LightComponent>(eid);
            EXPECT_TRUE(tr && mr && lt, "BeaconLight kept all components");
            if (tr) {
                const Vec3 w = tr->worldMatrix.ExtractTranslation();
                EXPECT_NEAR(w.x, expectedBeaconWorld.x, 1e-3f, "Round-trip world X");
                EXPECT_NEAR(w.y, expectedBeaconWorld.y, 1e-3f, "Round-trip world Y");
                EXPECT_NEAR(w.z, expectedBeaconWorld.z, 1e-3f, "Round-trip world Z");
            }
            if (mr) {
                EXPECT_TRUE(mr->meshId == static_cast<uint32_t>(PrimitiveMesh::Sphere),
                            "Round-trip meshId");
                EXPECT_TRUE(mr->materialSlot == 1u, "Round-trip materialSlot");
            }
            if (lt) {
                EXPECT_TRUE(lt->kind == LightComponent::Kind::Spot, "Round-trip light kind");
                EXPECT_NEAR(lt->intensity, 24.0f, 1e-3f, "Round-trip light intensity");
            }
        } else if (tag.name == "EnvSingleton") {
            foundEnv = true;
            const auto* a = dst.TryGet<AtmosphereComponent>(eid);
            const auto* o = dst.TryGet<OceanComponent>(eid);
            EXPECT_TRUE(a && o, "EnvSingleton kept Atmosphere + Ocean");
            if (a) EXPECT_NEAR(a->sunElevationDeg, 8.25f, 1e-3f, "Round-trip sunElevationDeg");
            if (o) EXPECT_NEAR(o->windSpeed, 16.5f, 1e-3f, "Round-trip ocean windSpeed");
        } else if (tag.name == "MainCam") {
            foundCam = true;
            const auto* c = dst.TryGet<CameraComponent>(eid);
            EXPECT_TRUE(c != nullptr, "MainCam kept CameraComponent");
            if (c) EXPECT_NEAR(c->fovYDeg, 55.0f, 1e-3f, "Round-trip camera fovY");
        }
    });
    EXPECT_TRUE(foundBeacon && foundEnv && foundCam, "All named entities survived JSON round-trip");
}

void TestForEachStructuralModificationDetection() {
    // 1. Structural version tracking
    {
        World world;
        const uint64_t v0 = world.GetStructuralVersion();
        const EntityId e0 = world.CreateEntity("A");
        const uint64_t v1 = world.GetStructuralVersion();
        EXPECT_TRUE(v1 > v0, "CreateEntity bumps structural version");

        // Replacing an existing component or mutating fields is NOT a structural change
        world.Emplace<TransformComponent>(e0).SetPosition({1.0f, 2.0f, 3.0f});
        EXPECT_TRUE(world.GetStructuralVersion() == v1,
                    "Overwriting existing component keeps structural version unchanged");

        // Removing an absent component is a no-op
        world.Remove<LightComponent>(e0);
        EXPECT_TRUE(world.GetStructuralVersion() == v1,
                    "Removing absent component keeps structural version unchanged");

        // Adding a new component/pool bumps structural version
        world.Emplace<LightComponent>(e0);
        const uint64_t v2 = world.GetStructuralVersion();
        EXPECT_TRUE(v2 > v1, "Emplace of new component bumps structural version");

        // Removing a present component bumps structural version
        world.Remove<LightComponent>(e0);
        const uint64_t v3 = world.GetStructuralVersion();
        EXPECT_TRUE(v3 > v2, "Remove of existing component bumps structural version");

        // Destroying an alive entity bumps structural version
        world.DestroyEntity(e0);
        const uint64_t v4 = world.GetStructuralVersion();
        EXPECT_TRUE(v4 > v3, "DestroyEntity bumps structural version");

        // Destroying an already-dead entity is a no-op
        world.DestroyEntity(e0);
        EXPECT_TRUE(world.GetStructuralVersion() == v4,
                    "DestroyEntity on dead entity keeps structural version unchanged");

        // Clear bumps structural version
        world.Clear();
        EXPECT_TRUE(world.GetStructuralVersion() > v4, "Clear bumps structural version");
    }

    // 2. Default policy (Throw): detect DestroyEntity, CreateEntity, Emplace, Remove, Clear,
    //    direct SparseSet pool mutation, and CommandBuffer::Flush during ForEach.
    {
        World world;
        std::vector<EntityId> ents;
        for (int i = 0; i < 4; ++i) {
            EntityId e = world.CreateEntity("Ent_" + std::to_string(i));
            world.Emplace<MeshRendererComponent>(e).meshId = static_cast<uint32_t>(i);
            ents.push_back(e);
        }

        // 2a. DestroyEntity inside ForEach<T>
        bool caughtDestroy = false;
        uint32_t visited = 0u;
        try {
            world.ForEach<TransformComponent>([&](EntityId e, TransformComponent&) {
                ++visited;
                world.DestroyEntity(e);
            });
        } catch (const std::logic_error&) {
            caughtDestroy = true;
        }
        EXPECT_TRUE(caughtDestroy, "DestroyEntity inside ForEach<T> throws std::logic_error");
        EXPECT_TRUE(visited == 1u, "ForEach aborts immediately after first illegal DestroyEntity");
        EXPECT_TRUE(!world.IsIterating(), "IsIterating restored after exception");

        // 2b. CreateEntity inside ForEach<T>
        bool caughtCreate = false;
        try {
            world.ForEach<TransformComponent>([&](EntityId, TransformComponent&) {
                (void)world.CreateEntity("IllegalSpawn");
            });
        } catch (const std::logic_error&) {
            caughtCreate = true;
        }
        EXPECT_TRUE(caughtCreate, "CreateEntity inside ForEach<T> throws std::logic_error");
        EXPECT_TRUE(!world.IsIterating(), "IsIterating restored after CreateEntity violation");

        // 2c. Emplace new component/pool inside ForEach<T>
        bool caughtEmplace = false;
        try {
            world.ForEach<TransformComponent>([&](EntityId e, TransformComponent&) {
                world.Emplace<LightComponent>(e);
            });
        } catch (const std::logic_error&) {
            caughtEmplace = true;
        }
        EXPECT_TRUE(caughtEmplace, "Emplace new component inside ForEach<T> throws std::logic_error");

        // 2d. Remove inside 2-component ForEach<T1, T2> (including on the last/only element)
        World singleWorld;
        EntityId solo = singleWorld.CreateEntity("Solo");
        singleWorld.Emplace<MeshRendererComponent>(solo);
        bool caughtRemove2 = false;
        try {
            singleWorld.ForEach<TransformComponent, MeshRendererComponent>(
                [&](EntityId e, TransformComponent&, MeshRendererComponent&) {
                    singleWorld.Remove<MeshRendererComponent>(e);
                });
        } catch (const std::logic_error&) {
            caughtRemove2 = true;
        }
        EXPECT_TRUE(caughtRemove2,
                    "Remove inside ForEach<T1, T2> on last/only element throws std::logic_error");
        EXPECT_TRUE(!singleWorld.IsIterating(), "IsIterating restored on 2-component ForEach");

        // 2e. Clear inside ForEach<T>
        bool caughtClear = false;
        try {
            world.ForEach<TagComponent>([&](EntityId, const TagComponent&) { world.Clear(); });
        } catch (const std::logic_error&) {
            caughtClear = true;
        }
        EXPECT_TRUE(caughtClear, "Clear inside ForEach<T> throws std::logic_error");

        // 2f. Direct SparseSet mutation bypassing World::Remove is caught via pool->Version()
        World poolWorld;
        EntityId p0 = poolWorld.CreateEntity("P0");
        EntityId p1 = poolWorld.CreateEntity("P1");
        poolWorld.Emplace<MeshRendererComponent>(p0);
        poolWorld.Emplace<MeshRendererComponent>(p1);
        bool caughtDirectPool = false;
        try {
            poolWorld.ForEach<MeshRendererComponent>([&](EntityId e, MeshRendererComponent&) {
                poolWorld.TryGetPool<MeshRendererComponent>()->RemoveIfPresent(e);
            });
        } catch (const std::logic_error&) {
            caughtDirectPool = true;
        }
        EXPECT_TRUE(caughtDirectPool,
                    "Direct SparseSet mutation during ForEach caught via pool version");

        // 2g. CommandBuffer::Flush inside ForEach throws without executing commands
        World flushWorld;
        EntityId f0 = flushWorld.CreateEntity("F0");
        CommandBuffer cmd;
        cmd.DestroyEntity(f0);
        bool caughtFlush = false;
        try {
            flushWorld.ForEach<TagComponent>(
                [&](EntityId, const TagComponent&) { (void)cmd.Flush(flushWorld); });
        } catch (const std::logic_error&) {
            caughtFlush = true;
        }
        EXPECT_TRUE(caughtFlush, "CommandBuffer::Flush inside ForEach throws std::logic_error");
        EXPECT_TRUE(flushWorld.IsAlive(f0), "Rejected Flush inside ForEach did not mutate World");
        EXPECT_TRUE(cmd.Size() == 1u, "Rejected Flush kept recorded commands intact");
    }

    // 3. RecordAndBreak policy + nested ForEach (valid read-only & invalid inner mutation) + const ForEach
    {
        World world;
        world.SetStructuralViolationPolicy(StructuralViolationPolicy::RecordAndBreak);
        std::string lastCallbackMsg;
        uint32_t callbackHits = 0u;
        world.SetStructuralViolationCallback([&](std::string_view msg) {
            ++callbackHits;
            lastCallbackMsg = std::string(msg);
        });

        EntityId a = world.CreateEntity("A");
        EntityId b = world.CreateEntity("B");
        EntityId c = world.CreateEntity("C");
        world.Emplace<MeshRendererComponent>(a);
        world.Emplace<MeshRendererComponent>(b);
        world.Emplace<MeshRendererComponent>(c);

        // Valid nested read-only ForEach + const World ForEach
        uint32_t pairVisits = 0u;
        const bool nestedOk = world.ForEach<MeshRendererComponent>(
            [&](EntityId, MeshRendererComponent&) {
                const World& cworld = world;
                const bool innerOk = cworld.ForEach<TagComponent>(
                    [&](EntityId, const TagComponent&) { ++pairVisits; });
                EXPECT_TRUE(innerOk, "Nested const ForEach completed cleanly");
            });
        EXPECT_TRUE(nestedOk, "Nested read-only ForEach succeeded");
        EXPECT_TRUE(pairVisits == 9u, "Nested read-only ForEach visited all 3x3 pairs");
        EXPECT_TRUE(world.GetStructuralViolationCount() == 0u, "Zero violations on valid nested ForEach");

        // Nested ForEach with illegal mutation inside inner loop
        uint32_t outerHits = 0u;
        uint32_t innerHits = 0u;
        const bool aborted = world.ForEach<MeshRendererComponent>(
            [&](EntityId, MeshRendererComponent&) {
                ++outerHits;
                const bool innerRes = world.ForEach<TagComponent>([&](EntityId e, const TagComponent&) {
                    ++innerHits;
                    world.DestroyEntity(e);
                });
                EXPECT_TRUE(!innerRes, "Inner ForEach returned false on RecordAndBreak violation");
            });
        EXPECT_TRUE(!aborted, "Outer ForEach also returned false after inner structural violation");
        EXPECT_TRUE(outerHits == 1u && innerHits == 1u,
                    "Both inner and outer ForEach stopped immediately after mutation");
        EXPECT_TRUE(world.GetStructuralViolationCount() == 1u,
                    "Nested violation counted once without double-reporting");
        EXPECT_TRUE(callbackHits == 1u && !lastCallbackMsg.empty(),
                    "Structural violation callback invoked once with diagnostic message");
        EXPECT_TRUE(!world.IsIterating(), "IsIterating==false after RecordAndBreak unwind");
    }
}

void TestCommandBufferDeferredStructuralOps() {
    struct MoveOnlyTag {
        std::unique_ptr<int> token;
        MoveOnlyTag() = default;
        explicit MoveOnlyTag(int v) : token(std::make_unique<int>(v)) {}
        MoveOnlyTag(MoveOnlyTag&&) noexcept = default;
        MoveOnlyTag& operator=(MoveOnlyTag&&) noexcept = default;
        MoveOnlyTag(const MoveOnlyTag&) = delete;
        MoveOnlyTag& operator=(const MoveOnlyTag&) = delete;
    };

    World world;
    std::vector<EntityId> initial;
    for (int i = 0; i < 8; ++i) {
        EntityId e = world.CreateEntity("Node_" + std::to_string(i));
        world.Emplace<TransformComponent>(e).SetPosition({static_cast<float>(i), 0.0f, 0.0f});
        world.Emplace<MeshRendererComponent>(e).meshId = static_cast<uint32_t>(i);
        world.Emplace<LightComponent>(e).intensity = static_cast<float>(i + 1);
        initial.push_back(e);
    }

    CommandBuffer cmd;
    std::vector<DeferredEntity> spawnedParents;
    std::vector<DeferredEntity> spawnedChildren;
    const uint64_t versionBeforeLoop = world.GetStructuralVersion();
    uint32_t visitedCount = 0u;

    // Record mixed Destroy / Remove / Emplace / CreateEntity / SetParent during ForEach
    const bool ok = world.ForEach<TransformComponent, MeshRendererComponent>(
        [&](EntityId e, TransformComponent& tr, const MeshRendererComponent& mr) {
            ++visitedCount;
            if ((mr.meshId % 2u) == 0u) {
                cmd.DestroyEntity(e);
                // Recording an Emplace after Destroy on the same entity must safely no-op at Flush
                cmd.Emplace<CameraComponent>(e);
            } else {
                tr.SetPosition({tr.position.x, 5.0f, 0.0f});
                cmd.Remove<LightComponent>(e);
                CameraComponent cam{};
                cam.fovYDeg = 60.0f + static_cast<float>(mr.meshId);
                cmd.Emplace<CameraComponent>(e, cam);

                DeferredEntity child = cmd.CreateEntity("ChildOf_" + std::to_string(mr.meshId));
                TransformComponent cTr{};
                cTr.SetPosition({0.0f, 2.0f, 0.0f});
                cmd.Emplace<TransformComponent>(child, cTr);
                cmd.Emplace<MoveOnlyTag>(child, static_cast<int>(mr.meshId * 10u));
                cmd.SetParent(child, e);
                spawnedParents.push_back(child);

                DeferredEntity grand = cmd.CreateEntity("GrandOf_" + std::to_string(mr.meshId));
                TransformComponent gTr{};
                gTr.SetPosition({0.0f, 3.0f, 0.0f});
                cmd.Emplace<TransformComponent>(grand, gTr);
                cmd.SetParent(grand, child);
                spawnedChildren.push_back(grand);
            }
        });

    EXPECT_TRUE(ok, "ForEach with CommandBuffer recording completed cleanly");
    EXPECT_TRUE(visitedCount == 8u, "All 8 entities visited without swap-and-pop skips");
    EXPECT_TRUE(world.GetStructuralVersion() == versionBeforeLoop,
                "Structural version untouched until CommandBuffer::Flush");
    EXPECT_TRUE(world.GetAliveEntityCount() == 8u, "No entities created/destroyed before Flush");
    EXPECT_TRUE(!cmd.Empty(), "CommandBuffer holds deferred commands");

    const size_t flushed = cmd.Flush(world);
    EXPECT_TRUE(flushed > 0u && cmd.Empty(), "Flush executed recorded commands and cleared queue");
    EXPECT_TRUE(world.GetStructuralVersion() > versionBeforeLoop, "Flush advanced structural version");

    // 4 even destroyed, 4 odd survived + 4 spawned children + 4 spawned grandchildren = 12 alive
    EXPECT_TRUE(world.GetAliveEntityCount() == 12u, "Expected 12 alive entities after deferred Flush");

    // Verify existing -> deferred child -> deferred grandchild hierarchy from the loop Flush
    (void)world.UpdateTransformHierarchy();
    EXPECT_TRUE(spawnedParents.size() == 4u && spawnedChildren.size() == 4u,
                "Recorded 4 deferred child and 4 deferred grandchild spawns");
    for (size_t k = 0; k < spawnedParents.size(); ++k) {
        const EntityId chId = cmd.Resolve(spawnedParents[k]);
        const EntityId grId = cmd.Resolve(spawnedChildren[k]);
        EXPECT_TRUE(world.IsAlive(chId) && world.IsAlive(grId),
                    "Deferred child & grandchild resolved to live EntityIds");
        EXPECT_TRUE(world.GetParent(grId) == chId, "Deferred grandchild parented to deferred child");
        const auto* grTr = world.TryGet<TransformComponent>(grId);
        EXPECT_TRUE(grTr != nullptr, "Grandchild has TransformComponent");
        if (grTr) {
            const Vec3 gw = grTr->worldMatrix.ExtractTranslation();
            // Existing odd parent y=5 + child y=2 + grandchild y=3 => world y=10
            EXPECT_NEAR(gw.y, 10.0f, 1e-3f, "3-level deferred hierarchy world Y == 10");
        }
    }
    EXPECT_TRUE(cmd.Flush(world) == 0u, "Second Flush on empty CommandBuffer is a no-op");

    for (int i = 0; i < 8; ++i) {
        if (i % 2 == 0) {
            EXPECT_TRUE(!world.IsAlive(initial[i]), "Even entity destroyed on Flush");
            EXPECT_TRUE(world.TryGet<CameraComponent>(initial[i]) == nullptr,
                        "Deferred Emplace after Destroy safely skipped");
        } else {
            // Re-query by EntityId after Flush (never reuse pre-Flush component pointers)
            EXPECT_TRUE(world.IsAlive(initial[i]), "Odd entity survived Flush");
            EXPECT_TRUE(!world.Has<LightComponent>(initial[i]), "Deferred Remove stripped Light");
            const auto* cam = world.TryGet<CameraComponent>(initial[i]);
            EXPECT_TRUE(cam != nullptr, "Deferred Emplace attached Camera");
            if (cam) {
                EXPECT_NEAR(cam->fovYDeg, 60.0f + static_cast<float>(i), 1e-4f,
                            "Deferred Camera fovY preserved");
            }
            const auto* tr = world.TryGet<TransformComponent>(initial[i]);
            EXPECT_TRUE(tr != nullptr, "Surviving entity re-queried by EntityId after Flush");
            if (tr) {
                EXPECT_NEAR(tr->position.y, 5.0f, 1e-4f, "In-iteration transform edit preserved");
            }
        }
    }

    // Verify resolved DeferredEntity hierarchy & MoveOnlyTag payload
    // Note: re-run a fresh deferred spawn batch so Resolve() inspects the most recent Flush.
    CommandBuffer spawnCmd;
    DeferredEntity dParent = spawnCmd.CreateEntity("DeferredRoot");
    TransformComponent rootTr{};
    rootTr.SetPosition({10.0f, 0.0f, 0.0f});
    spawnCmd.Emplace<TransformComponent>(dParent, rootTr);
    DeferredEntity dChild = spawnCmd.CreateEntity("DeferredLeaf");
    TransformComponent leafTr{};
    leafTr.SetPosition({0.0f, 4.0f, 0.0f});
    spawnCmd.Emplace<TransformComponent>(dChild, leafTr);
    spawnCmd.Emplace<MoveOnlyTag>(dChild, 777);
    spawnCmd.SetParent(dChild, dParent);
    EXPECT_TRUE(spawnCmd.Flush(world) == 6u, "Spawn CommandBuffer flushed 6 FIFO commands");

    const EntityId realParent = spawnCmd.Resolve(dParent);
    const EntityId realChild = spawnCmd.Resolve(dChild);
    EXPECT_TRUE(world.IsAlive(realParent) && world.IsAlive(realChild),
                "Resolve() maps DeferredEntity handles to live EntityIds");
    EXPECT_TRUE(world.GetParent(realChild) == realParent,
                "Deferred SetParent linked deferred child -> deferred parent");
    const auto* moveTag = world.TryGet<MoveOnlyTag>(realChild);
    EXPECT_TRUE(moveTag && moveTag->token && *moveTag->token == 777,
                "Move-only component emplaced cleanly through CommandBuffer");

    (void)world.UpdateTransformHierarchy();
    const Vec3 leafWorld = world.TryGet<TransformComponent>(realChild)->worldMatrix.ExtractTranslation();
    EXPECT_NEAR(leafWorld.x, 10.0f, 1e-3f, "Deferred hierarchy world X");
    EXPECT_NEAR(leafWorld.y, 4.0f, 1e-3f, "Deferred hierarchy world Y");

    // Re-entrant Defer recording during Flush queues safely for subsequent Flush
    CommandBuffer reentrantCmd;
    reentrantCmd.Defer([&](World&) { (void)reentrantCmd.CreateEntity("NextFlushEntity"); });
    EXPECT_TRUE(reentrantCmd.Flush(world) == 1u, "Defer callback executed in first Flush");
    EXPECT_TRUE(reentrantCmd.Size() == 1u, "Command recorded during Flush queued for next Flush");
    EXPECT_TRUE(reentrantCmd.Flush(world) == 1u, "Second Flush executed re-entrantly queued command");

    // ClearWorld via CommandBuffer
    reentrantCmd.ClearWorld();
    EXPECT_TRUE(reentrantCmd.Flush(world) == 1u, "ClearWorld executed via CommandBuffer");
    EXPECT_TRUE(world.GetAliveEntityCount() == 0u, "World cleared via CommandBuffer");
}

}  // namespace

int main() {
    TestJobSystem();
    TestEventBus();
    TestVfs();
    TestFixedClock();
    TestGenerationalEntityLifecycle();
    TestHierarchyAndPerformance();
    TestSceneJsonRoundTrip();
    TestForEachStructuralModificationDetection();
    TestCommandBufferDeferredStructuralOps();

    if (gFailures > 0) {
        std::cerr << "[FAIL] test_e1_engine_core_ecs finished with " << gFailures
                  << " failure(s).\n";
        return 1;
    }
    std::cout << "[PASS] test_e1_engine_core_ecs: JobSystem, EventBus, VFS, FixedClock, "
                 "Generational ECS, 10k Hierarchy & .scene.json Round-Trip all verified!\n";
    return 0;
}
