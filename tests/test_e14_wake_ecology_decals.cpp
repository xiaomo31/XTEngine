#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/ai/ai_system.h"
#include "engine/core/reflect.h"
#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/physics/physics_world.h"
#include "engine/renderer/scene_preset.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"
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

#define EXPECT_OK(res, msg)                                                                     \
    do {                                                                                        \
        const rhi::Result _r = (res);                                                           \
        if (!_r.ok()) {                                                                         \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg)              \
                      << "): " << _r.message << "\n";                                           \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

struct ReadbackImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

double MeanRgbDiff(const ReadbackImage& a, const ReadbackImage& b) {
    if (a.rgba.size() != b.rgba.size() || a.rgba.empty()) return 0.0;
    double sum = 0.0;
    const size_t pxCount = a.rgba.size() / 4u;
    for (size_t i = 0; i < pxCount; ++i) {
        sum += std::abs(static_cast<int>(a.rgba[i * 4 + 0]) - static_cast<int>(b.rgba[i * 4 + 0]));
        sum += std::abs(static_cast<int>(a.rgba[i * 4 + 1]) - static_cast<int>(b.rgba[i * 4 + 1]));
        sum += std::abs(static_cast<int>(a.rgba[i * 4 + 2]) - static_cast<int>(b.rgba[i * 4 + 2]));
    }
    return sum / static_cast<double>(pxCount * 3u);
}

double MeanLuma(const ReadbackImage& img) {
    if (img.rgba.empty()) return 0.0;
    double sum = 0.0;
    const size_t pxCount = img.rgba.size() / 4u;
    for (size_t i = 0; i < pxCount; ++i) {
        sum += 0.2126 * img.rgba[i * 4 + 0] + 0.7152 * img.rgba[i * 4 + 1] +
               0.0722 * img.rgba[i * 4 + 2];
    }
    return sum / static_cast<double>(pxCount);
}

bool RenderAndReadback(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t width,
                       uint32_t height, uint64_t& frameIndex, uint32_t warmupFrames,
                       float dtSeconds, ReadbackImage& outImg) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "E14TargetTex";

    rhi::Handle<rhi::Texture> tex{};
    if (!device.CreateTexture(td, tex).ok()) return false;

    rhi::SubmissionToken lastTok{};
    for (uint32_t i = 0; i < warmupFrames; ++i) {
        const rhi::Result rr =
            sr.RenderToTexture(frameIndex++, dtSeconds, tex, rhi::ResourceState::CopySrc, &lastTok);
        if (!rr.ok()) {
            std::cerr << "  [RenderToTexture err] " << rr.message << "\n";
            (void)device.Destroy(tex);
            return false;
        }
        if (!device.WaitForToken(lastTok, 5000000000ull).ok()) {
            (void)device.Destroy(tex);
            return false;
        }
    }

    const size_t byteSize = static_cast<size_t>(width) * height * 4u;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = byteSize;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "E14ReadbackBuf";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E14ReadbackCL";
    rhi::Handle<rhi::CommandList> clH{};
    bool ok = device.CreateCommandList(cld, clH).ok();
    if (ok) {
        rhi::CommandList* cl = device.GetCommandList(clH);
        rhi::ReadbackTicket tk{};
        ok = cl && cl->Begin().ok() &&
             device.GetReadbackManager()
                 ->Enqueue(*cl,
                           {rbBuf, tex, 0, 0, rhi::TextureAspect::All, {width, height, 1}, 0, 0},
                           &tk)
                 .ok() &&
             cl->End().ok();
        if (ok) {
            rhi::SubmissionToken tok{};
            std::array<rhi::CommandList*, 1> sub{cl};
            ok = device.GetQueue(rhi::QueueType::Graphics)
                     ->Submit({sub, {}, "E14Readback"}, &tok)
                     .ok() &&
                 device.GetReadbackManager()->Register(tok, tk).ok();
            if (ok) {
                std::vector<std::byte> raw(byteSize);
                ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
                (void)device.WaitForToken(tok, 5000000000ull);
                if (ok) {
                    outImg.width = width;
                    outImg.height = height;
                    outImg.rgba.resize(byteSize);
                    std::memcpy(outImg.rgba.data(), raw.data(), byteSize);
                }
            }
        }
    }

    if (clH.IsValid()) (void)device.Destroy(clH);
    (void)device.Destroy(rbBuf);
    (void)device.Destroy(tex);
    device.CollectGarbage();
    return ok;
}

void PointCameraAt(renderer::scene::FpsCamera& cam, float ex, float ey, float ez, float tx,
                   float ty, float tz) {
    cam.SetPosition(ex, ey, ez);
    const float dx = tx - ex;
    const float dy = ty - ey;
    const float dz = tz - ez;
    const float horiz = std::max(std::sqrt(dx * dx + dz * dz), 1e-5f);
    const float yaw = std::atan2(dx, -dz);
    const float pitch = std::atan2(dy, horiz);
    cam.SetAngles(yaw, pitch);
}

renderer::passes::DecalInstanceGpu MakeWorldDecal(float px, float py, float pz, float ex, float ey,
                                                  float ez, float r, float g, float b, float a,
                                                  uint32_t type, float rough = 0.2f) {
    renderer::passes::DecalInstanceGpu d{};
    const float sx = ex * 2.0f;
    const float sy = ey * 2.0f;
    const float sz = ez * 2.0f;
    d.model[0] = sx;
    d.model[5] = sy;
    d.model[10] = sz;
    d.model[12] = px;
    d.model[13] = py;
    d.model[14] = pz;
    d.model[15] = 1.0f;

    d.invModel[0] = 1.0f / sx;
    d.invModel[5] = 1.0f / sy;
    d.invModel[10] = 1.0f / sz;
    d.invModel[12] = -px / sx;
    d.invModel[13] = -py / sy;
    d.invModel[14] = -pz / sz;
    d.invModel[15] = 1.0f;

    d.tintAndAlpha[0] = r;
    d.tintAndAlpha[1] = g;
    d.tintAndAlpha[2] = b;
    d.tintAndAlpha[3] = a;
    d.typeFadeRough[0] = static_cast<float>(type);
    d.typeFadeRough[1] = rough;
    return d;
}

// 1. Reflection (23 components), .scene.json round-trip, Preset WAKE view & Decal lifetime expiry
void TestReflectionSerializationAndBridge() {
    std::cout << "[E14] 1/3 Verifying Reflection (23 components), JSON Round-Trip & Decal Lifetime...\n";
    using namespace engine;
    using namespace engine::ecs;

    const auto& reg = reflect::ReflectionRegistry::Instance();
    EXPECT_TRUE(reg.GetComponents().size() >= 23u, "ReflectionRegistry has >= 23 components");
    const auto* wkCi = reg.FindComponent("WaterWakeSourceComponent");
    const auto* dcCi = reg.FindComponent("DecalComponent");
    EXPECT_TRUE(wkCi != nullptr && wkCi->fields.size() >= 5u,
                "WaterWakeSourceComponent reflected with 5 fields");
    EXPECT_TRUE(dcCi != nullptr && dcCi->fields.size() >= 8u,
                "DecalComponent reflected with 8 fields");

    // ScenePreset WAKE view JSON round-trip
    renderer::SceneRendererConfig presetCfg{};
    presetCfg.debugView = renderer::DebugViewMode::WakeDecal;
    const std::string presetJson = renderer::SerializeRenderPresetJson(presetCfg);
    renderer::SceneRendererConfig loadedPreset{};
    std::string presetErr;
    EXPECT_TRUE(renderer::DeserializeRenderPresetJson(presetJson, loadedPreset, &presetErr),
                "Preset JSON deserialize succeeded");
    EXPECT_TRUE(loadedPreset.debugView == renderer::DebugViewMode::WakeDecal,
                "Preset DebugViewMode::WakeDecal ('wake') restored");

    // ECS World .scene.json round-trip
    World world;
    const EntityId boat = world.CreateEntity("TestBoat");
    world.Emplace<TransformComponent>(boat).SetPosition({3.5f, -0.25f, 6.0f});
    auto& wk = world.Emplace<WaterWakeSourceComponent>(boat);
    wk.radius = 1.85f;
    wk.strength = 1.4f;
    wk.foamIntensity = 1.25f;
    wk.minSpeedThreshold = 0.30f;

    const EntityId decEnt = world.CreateEntity("TestRune");
    world.Emplace<TransformComponent>(decEnt).SetPosition({0.0f, 0.74f, 0.0f});
    auto& dc = world.Emplace<DecalComponent>(decEnt);
    dc.type = DecalType::GlowingRune;
    dc.extents = {1.25f, 0.40f, 1.25f};
    dc.tintColor[0] = 0.25f;
    dc.tintColor[1] = 0.85f;
    dc.tintColor[2] = 0.95f;
    dc.tintColor[3] = 0.90f;
    dc.lifetimeSec = 12.0f;
    dc.fadeOutSec = 2.5f;
    dc.roughnessOverride = 0.14f;
    dc.ageSec = 3.25f;

    const std::string json = world.SerializeSceneJson();
    World restored;
    std::string err;
    EXPECT_TRUE(restored.DeserializeSceneJson(json, &err), ".scene.json round-trip succeeded");

    bool foundWake = false;
    bool foundDecal = false;
    restored.ForEach<WaterWakeSourceComponent>([&](EntityId, const WaterWakeSourceComponent& w) {
        foundWake = true;
        EXPECT_TRUE(std::fabs(w.radius - 1.85f) < 1e-3f, "Wake radius preserved");
        EXPECT_TRUE(std::fabs(w.strength - 1.4f) < 1e-3f, "Wake strength preserved");
        EXPECT_TRUE(std::fabs(w.foamIntensity - 1.25f) < 1e-3f, "Wake foamIntensity preserved");
    });
    restored.ForEach<DecalComponent>([&](EntityId, const DecalComponent& d) {
        foundDecal = true;
        EXPECT_TRUE(d.type == DecalType::GlowingRune, "DecalType preserved");
        EXPECT_TRUE(std::fabs(d.extents.x - 1.25f) < 1e-3f, "Decal extents preserved");
        EXPECT_TRUE(std::fabs(d.tintColor[2] - 0.95f) < 1e-3f, "Decal tint preserved");
        EXPECT_TRUE(std::fabs(d.lifetimeSec - 12.0f) < 1e-3f, "Decal lifetime preserved");
        EXPECT_TRUE(std::fabs(d.ageSec - 3.25f) < 1e-3f, "Decal ageSec preserved");
    });
    EXPECT_TRUE(foundWake && foundDecal, "Both E14 components round-tripped cleanly");

    // Verify RenderSceneBridge ticks & expires temporary decals cleanly on Null backend
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Null;
    std::unique_ptr<rhi::Device> dev;
    EXPECT_OK(rhi::CreateDevice(dd, dev), "Create Null device");
    renderer::SceneRendererConfig cfg{};
    cfg.enableDynamicEntityPool = true;
    cfg.enableWaterWake = true;
    cfg.enableDecals = true;
    cfg.enableOcean = true;
    cfg.enableHudOverlay = false;
    renderer::SceneRenderer sr(*dev, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Init Null SceneRenderer");

    const EntityId permDec = restored.CreateEntity("PermPuddle");
    restored.Emplace<TransformComponent>(permDec).SetPosition({1.0f, 0.74f, 1.0f});
    auto& pd = restored.Emplace<DecalComponent>(permDec);
    pd.type = DecalType::DockPuddle;
    pd.lifetimeSec = 0.0f;  // permanent

    RenderSceneBridge bridge;
    (void)restored.UpdateTransformHierarchy();
    const auto st1 = bridge.Sync(restored, 1.0f, sr, false, nullptr, nullptr, 1.0f);
    EXPECT_TRUE(st1.activeWakeSources == 1u, "Bridge collected 1 active wake source");
    EXPECT_TRUE(st1.activeDecals == 2u, "Bridge collected 2 active decals before expiry");

    // Advance 10 seconds -> temporary decal (age 3.25 + 1.0 + 10.0 > 12.0) expires cleanly!
    const auto st2 = bridge.Sync(restored, 1.0f, sr, false, nullptr, nullptr, 10.0f);
    EXPECT_TRUE(st2.activeDecals == 1u, "Temporary decal auto-expired, permanent decal retained");

    sr.ShutdownResources();
    (void)dev->Shutdown();
}

// 2. Island Ecology Generation + 100% Shared Physics & NavMesh Obstacle Agreement (ENG-C-16)
void TestSharedEcologyPhysicsAndNavMesh() {
    std::cout << "[E14] 2/3 Verifying Shared Island Ecology Physics & NavMesh Obstacles (ENG-C-16)...\n";
    using namespace engine;
    using namespace engine::ecs;

    World world;
    // HarborDeck static deck so HarborDeck -> WestMeadow path test works cleanly
    const EntityId deck = world.CreateEntity("HarborDeck");
    world.Emplace<TransformComponent>(deck).SetPosition({0.0f, 0.44f, 0.0f});
    auto& dCol = world.Emplace<ColliderComponent>(deck);
    dCol.shape = ColliderShape::Box;
    dCol.halfExtents = {3.8f, 0.30f, 3.8f};

    const EntityId terrEnt = world.CreateEntity("HarborArchipelago");
    world.Emplace<TransformComponent>(terrEnt);
    auto& tc = world.Emplace<TerrainComponent>(terrEnt);
    tc.seed = 2026u;
    tc.gridResolution = 129u;
    tc.worldSizeXZ = 160.0f;
    tc.heightScale = 14.0f;
    tc.generateCollider = true;

    physics::PhysicsWorld physics;
    terrain::TerrainSystem terrainSys;
    terrainSys.SyncWorld(world, &physics, nullptr);
    physics.SyncBroadphase(world);

    const auto tStats = terrainSys.GetStats();
    const auto& ecoProps = terrainSys.GetEcoProps();
    std::cout << "  Generated Island Ecology: total=" << tStats.ecoPropCount
              << " (palms=" << tStats.palmCount << ", pines=" << tStats.pineCount
              << ", rocks=" << tStats.rockCount
              << ") | PhysicsStaticObstacles=" << physics.GetStaticObstacleCount() << "\n";

    EXPECT_TRUE(tStats.ecoPropCount >= 40u, "Generated >= 40 island ecological props");
    EXPECT_TRUE(tStats.palmCount > 0u && tStats.pineCount > 0u && tStats.rockCount > 0u,
                "All 3 prop kinds (Palm, Pine, BasaltRock) populated across islands");
    EXPECT_TRUE(physics.GetStaticObstacleCount() == tStats.ecoPropCount,
                "ENG-C-16: PhysicsWorld obstacle count matches EcoProps 1:1");

    // Verify PhysicsWorld::Raycast directly hits every tree/rock obstacle from above
    uint32_t obstacleRayHits = 0u;
    for (size_t i = 0; i < std::min<size_t>(ecoProps.size(), 40u); ++i) {
        const auto& ep = ecoProps[i];
        const auto hit =
            physics.Raycast({ep.position.x, ep.position.y + 8.0f, ep.position.z},
                            {0.0f, -1.0f, 0.0f}, 16.0f);
        if (hit.hit && hit.isStaticObstacle) {
            ++obstacleRayHits;
        }
    }
    EXPECT_TRUE(obstacleRayHits == std::min<size_t>(ecoProps.size(), 40u),
                "ENG-C-16: 100% of sampled EcoProps hit as solid static obstacles by PhysicsWorld");

    // Bake NavMesh from PhysicsWorld and verify EVERY EcoProp inside nav bounds blocks its cell
    ai::NavBuildConfig ncfg{};
    ncfg.minX = -46.0f;
    ncfg.maxX = 20.0f;
    ncfg.minZ = -34.0f;
    ncfg.maxZ = 20.0f;
    ncfg.cellSize = 0.75f;
    ncfg.waterLevel = -0.35f;

    ai::NavWorld nav;
    nav.BakeFromPhysics(physics, ncfg);
    uint32_t testedInNavBounds = 0u;
    uint32_t blockedInNav = 0u;
    const auto& navCells = nav.GetCells();
    const uint32_t navW = nav.GetGridWidth();
    for (const auto& ep : ecoProps) {
        int32_t ix = 0, iz = 0;
        if (nav.WorldToCell(ep.position.x, ep.position.z, ix, iz)) {
            ++testedInNavBounds;
            if (navCells[static_cast<size_t>(iz) * navW + static_cast<size_t>(ix)].walkable == 0u) {
                ++blockedInNav;
            }
        }
    }
    std::cout << "  NavMesh EcoProp obstacle agreement: " << blockedInNav << "/" << testedInNavBounds
              << " blocked (100% required)\n";
    EXPECT_TRUE(testedInNavBounds >= 10u, "At least 10 EcoProps lie inside NavMesh test bounds");
    EXPECT_TRUE(blockedInNav == testedInNavBounds,
                "ENG-C-16: 100% of EcoProps inside NavMesh bounds are marked unwalkable");

    // Verify HarborDeck -> WestMeadow A* path still navigates cleanly without clipping obstacles
    std::vector<Vec3> path;
    const bool pathOk = nav.FindPath({0.0f, 0.74f, 0.0f}, {-14.5f, 2.5f, 0.4f}, path);
    EXPECT_TRUE(pathOk && path.size() >= 2u,
                "HarborDeck -> WestMeadow A* path remains cleanly navigable around island trees");
}

// 3. Real Vulkan GPU M27 Verification: 256x256 Shallow-Water Wake (300-frame CFL soak),
//    EcoProps Wind Instancing, Terrain Shadow Fusion, Projected Decals & WAKE #23 Debug View
void TestVulkanGpuWakeEcologyAndDecals() {
    std::cout << "[E14] 3/3 Running Real Vulkan GPU M27 Wake / Ecology / Decals / WAKE View Suite...\n";

    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    std::unique_ptr<rhi::Device> dev;
    const rhi::Result dr = rhi::CreateDevice(dd, dev);
    if (!dr.ok() || !dev) {
        std::cerr << "[FAIL] Failed to create Vulkan device: " << dr.message << "\n";
        ++gFailures;
        return;
    }
    std::cout << "  Vulkan Device: " << dev->GetAdapterInfo().name << "\n";

    constexpr uint32_t kW = 320u;
    constexpr uint32_t kH = 180u;
    const auto hf = engine::terrain::TerrainSystem::GenerateHarborArchipelago(
        2026u, 129u, 160.0f, 14.0f, 0.0f, 0.0f, -0.35f);
    const auto ecoPlacements =
        engine::terrain::TerrainSystem::GenerateIslandEcology(hf, 2026u, -0.35f);

    std::vector<renderer::passes::EcoPropInstanceGpu> gpuProps;
    gpuProps.reserve(ecoPlacements.size());
    for (const auto& ep : ecoPlacements) {
        renderer::passes::EcoPropInstanceGpu gp{};
        gp.posAndScale[0] = ep.position.x;
        gp.posAndScale[1] = ep.position.y;
        gp.posAndScale[2] = ep.position.z;
        gp.posAndScale[3] = ep.scale;
        gp.yawKindPhaseRadius[0] = ep.yawRad;
        gp.yawKindPhaseRadius[1] = static_cast<float>(static_cast<uint8_t>(ep.kind));
        gp.yawKindPhaseRadius[2] = ep.windPhase;
        gp.yawKindPhaseRadius[3] = ep.boundRadius;
        gpuProps.push_back(gp);
    }

    renderer::SceneRendererConfig cfg{};
    cfg.enableVisBuffer = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = false;
    cfg.enableOcean = true;
    cfg.enableTerrain = true;
    cfg.enableWaterWake = true;
    cfg.enableEcoProps = true;
    cfg.enableDecals = true;
    cfg.enableCsmShadows = true;
    cfg.enableTaa = false;
    cfg.enableBloom = false;
    cfg.enableAutoExposure = false;
    cfg.enableHudOverlay = false;
    cfg.enableGpuProfiler = true;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 14.0f;
    cfg.oceanWaterLevel = -0.35f;
    cfg.oceanWindSpeed = 14.0f;
    cfg.terrainFoliageDensity = 0.55f;
    renderer::SceneRenderer sr(*dev, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Init Vulkan M27 SceneRenderer");

    renderer::passes::TerrainHeightFieldUpload up{};
    up.resolution = hf.resolution;
    up.originX = hf.originX;
    up.originZ = hf.originZ;
    up.worldSizeXZ = hf.worldSizeXZ;
    up.minY = hf.minY;
    up.maxY = hf.maxY;
    up.heights = hf.heights;
    sr.SetTerrainHeightField(up);
    sr.SetEcoProps(gpuProps);

    uint64_t frameIdx = 1u;

    // 3a. Shallow-Water Wake visual response (Calm Ocean vs Active Boat Kelvin Wake)
    PointCameraAt(sr.GetCamera(), 0.0f, 6.5f, 14.0f, 0.0f, -0.35f, 0.0f);
    (void)sr.SetEcoPropsEnabled(false);
    (void)sr.SetDecalsEnabled(false);
    (void)sr.SetWaterWakeEnabled(false);

    ReadbackImage imgNoWake{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 3u, 1.0f / 60.0f, imgNoWake),
                "Render baseline ocean without wake");

    (void)sr.SetWaterWakeEnabled(true);
    sr.ResetWaterWake();
    std::array<renderer::passes::WaterWakeSourceGpu, 2> wakeSrcs{};
    wakeSrcs[0] = {0.0f, 2.0f, 2.4f, 2.2f, 0.0f, -6.5f, 1.6f, 0.25f};
    wakeSrcs[1] = {2.5f, 4.0f, 1.8f, 1.9f, -4.5f, -3.5f, 1.4f, 0.25f};
    for (int step = 0; step < 18; ++step) {
        wakeSrcs[0].worldZ -= 0.14f;
        wakeSrcs[1].worldX -= 0.08f;
        wakeSrcs[1].worldZ -= 0.08f;
        sr.SetWaterWakeSources(wakeSrcs, 0.0f, 2.0f);
        ReadbackImage tmp{};
        if (step == 17) {
            EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 1u, 1.0f / 60.0f, tmp),
                        "Render ocean with active Kelvin wake");
            const double wakeDiff = MeanRgbDiff(imgNoWake, tmp);
            std::cout << "  Shallow-Water Kelvin Wake diff: " << wakeDiff << " (threshold > 0.8)\n";
            EXPECT_TRUE(wakeDiff > 0.8, "Active Kelvin wake visibly alters ocean ripples & foam");
        } else {
            rhi::TextureDesc td{};
            td.type = rhi::TextureType::Texture2D;
            td.format = rhi::Format::RGBA8Unorm;
            td.extent = {kW, kH, 1};
            td.usage = rhi::TextureUsage::ColorAttachment;
            td.memory = rhi::MemoryType::GpuOnly;
            rhi::Handle<rhi::Texture> dummy{};
            EXPECT_OK(dev->CreateTexture(td, dummy), "Create wake warmup tex");
            rhi::SubmissionToken tok{};
            EXPECT_OK(sr.RenderToTexture(frameIdx++, 1.0f / 60.0f, dummy,
                                         rhi::ResourceState::RenderTarget, &tok),
                      "Step wake sim");
            EXPECT_OK(dev->WaitForToken(tok, 5000000000ull), "Wait wake step");
            (void)dev->Destroy(dummy);
        }
    }

    // 3b. ENG-C-16: 300-frame high-speed wake CFL stability soak (zero NaN / zero blowup!)
    // Use tiny 64x64 target on Lavapipe so software soak stays fast while still running full 256x256 wake CS!
    const std::string adapterName = dev->GetAdapterInfo().name ? dev->GetAdapterInfo().name : "";
    const bool isSoftwareAdapter =
        adapterName.find("llvmpipe") != std::string::npos ||
        adapterName.find("Lavapipe") != std::string::npos;
    const uint32_t soakW = isSoftwareAdapter ? 64u : 160u;
    const uint32_t soakH = isSoftwareAdapter ? 64u : 90u;
    {
        rhi::TextureDesc td{};
        td.type = rhi::TextureType::Texture2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = {soakW, soakH, 1};
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
        td.memory = rhi::MemoryType::GpuOnly;
        rhi::Handle<rhi::Texture> soakTex{};
        EXPECT_OK(dev->CreateTexture(td, soakTex), "Create 300-frame soak target");

        for (uint32_t f = 0u; f < 300u; ++f) {
            const float ang = static_cast<float>(f) * 0.08f;
            const float bx = std::cos(ang) * 6.0f;
            const float bz = std::sin(ang) * 6.0f;
            const float vx = -std::sin(ang) * 12.0f;
            const float vz = std::cos(ang) * 12.0f;
            wakeSrcs[0] = {bx, bz, 2.2f, 3.5f, vx, vz, 2.0f, 0.2f};
            wakeSrcs[1] = {-bx * 0.6f, -bz * 0.6f, 1.5f, 3.0f, -vx * 0.8f, -vz * 0.8f, 1.8f, 0.2f};
            sr.SetWaterWakeSources(wakeSrcs, bx * 0.4f, bz * 0.4f);
            rhi::SubmissionToken tok{};
            // Alternate large dt (0.05s) and normal dt (0.016s) to stress CFL clamping!
            const float stepDt = ((f % 7u) == 0u) ? 0.05f : (1.0f / 60.0f);
            EXPECT_OK(sr.RenderToTexture(frameIdx++, stepDt, soakTex,
                                         rhi::ResourceState::CopySrc, &tok),
                      "300-frame wake CFL soak step");
            EXPECT_OK(dev->WaitForToken(tok, 5000000000ull), "Wait soak step");
        }
        (void)dev->Destroy(soakTex);
        dev->CollectGarbage();

        ReadbackImage postSoakImg{};
        EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 1u, 1.0f / 60.0f, postSoakImg),
                    "Readback after 300-frame CFL soak");
        const double postSoakLuma = MeanLuma(postSoakImg);
        std::cout << "  300-Frame Wake CFL Soak post-luma: " << postSoakLuma
                  << " (expected finite physical [10, 240])\n";
        EXPECT_TRUE(std::isfinite(postSoakLuma) && postSoakLuma > 10.0 && postSoakLuma < 240.0,
                    "ENG-C-16: 300-frame high-speed wake soak stays finite & artifact-free");
    }

    // 3c. Island Ecology Props GPU-Driven Instancing + Wind Sway Animation
    PointCameraAt(sr.GetCamera(), -8.0f, 7.5f, -6.0f, -26.0f, 4.2f, -26.0f);
    (void)sr.SetEcoPropsEnabled(false);
    ReadbackImage imgNoEco{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 2u, 1.0f / 60.0f, imgNoEco),
                "Render island without EcoProps");

    (void)sr.SetEcoPropsEnabled(true);
    ReadbackImage imgEcoT0{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 2u, 1.0f / 60.0f, imgEcoT0),
                "Render island with EcoProps at t0");
    const double ecoDiff = MeanRgbDiff(imgNoEco, imgEcoT0);

    ReadbackImage imgEcoT1{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 4u, 0.25f, imgEcoT1),
                "Render island with EcoProps wind sway at t1");
    const double windDiff = MeanRgbDiff(imgEcoT0, imgEcoT1);
    std::cout << "  Island EcoProps GPU Instancing diff: " << ecoDiff
              << " | Wind Sway animation diff: " << windDiff << "\n";
    EXPECT_TRUE(ecoDiff > 1.2, "EcoPropPass visibly renders palm/pine trees & basalt rocks");
    EXPECT_TRUE(windDiff > 0.25, "EcoProp wind sway animates trees over time");

    // 3d. Screen-Space Depth-Projected OBB Decals (WetFootprint + GlowingRune + DockPuddle)
    PointCameraAt(sr.GetCamera(), -4.0f, 4.8f, 3.2f, -8.5f, 1.3f, 0.4f);
    (void)sr.SetDecalsEnabled(false);
    ReadbackImage imgNoDecal{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 2u, 1.0f / 60.0f, imgNoDecal),
                "Render beach ramp without Decals");

    float rampY1 = 1.2f, rampY2 = 1.5f;
    engine::Vec3 nTmp{};
    (void)hf.SampleHeightAndNormal(-7.5f, 0.4f, rampY1, nTmp);
    (void)hf.SampleHeightAndNormal(-9.5f, 0.4f, rampY2, nTmp);
    std::array<renderer::passes::DecalInstanceGpu, 3> decals{
        MakeWorldDecal(-7.5f, rampY1, 0.4f, 1.45f, 0.8f, 1.45f, 0.25f, 0.92f, 1.0f, 0.95f, 3u,
                       0.12f),  // GlowingRune
        MakeWorldDecal(-9.5f, rampY2, 0.4f, 0.95f, 0.8f, 1.25f, 0.12f, 0.09f, 0.06f, 0.90f, 0u,
                       0.16f),  // WetFootprint
        MakeWorldDecal(-6.2f, rampY1 - 0.15f, -0.8f, 1.15f, 0.8f, 1.15f, 0.08f, 0.14f, 0.22f,
                       0.88f, 1u, 0.08f),  // DockPuddle
    };
    sr.SetDecals(decals);
    (void)sr.SetDecalsEnabled(true);
    ReadbackImage imgWithDecal{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 2u, 1.0f / 60.0f, imgWithDecal),
                "Render beach ramp with Projected Decals");
    const double decalDiff = MeanRgbDiff(imgNoDecal, imgWithDecal);
    std::cout << "  Screen-Space Projected Decals diff: " << decalDiff << " (threshold > 1.0)\n";
    EXPECT_TRUE(decalDiff > 1.0, "DecalPass visibly projects runes, footprints & puddles onto depth");

    // 3e. 23rd Debug View: DebugViewMode::WakeDecal (WAKE)
    PointCameraAt(sr.GetCamera(), 0.0f, 7.0f, 11.0f, -5.0f, 0.5f, -1.0f);
    sr.SetDebugViewMode(renderer::DebugViewMode::Final);
    ReadbackImage imgFinal{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 3u, 1.0f / 60.0f, imgFinal),
                "Render Final view with full E14 stack");

    sr.SetDebugViewMode(renderer::DebugViewMode::WakeDecal);
    ReadbackImage imgWakeDbg{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, kW, kH, frameIdx, 2u, 1.0f / 60.0f, imgWakeDbg),
                "Render DebugViewMode::WakeDecal (#23 WAKE)");
    const double wakeViewDiff = MeanRgbDiff(imgFinal, imgWakeDbg);
    std::cout << "  DebugViewMode::WakeDecal (#23 WAKE) diff: " << wakeViewDiff << "\n";
    EXPECT_TRUE(wakeViewDiff > 6.0, "DebugViewMode::WakeDecal produces distinct diagnostic output");

    // Print GPU pass telemetry (Adreno 840 M27 budget verification)
    sr.SetDebugViewMode(renderer::DebugViewMode::Final);
    ReadbackImage imgProf{};
    EXPECT_TRUE(RenderAndReadback(*dev, sr, 640u, 360u, frameIdx, 8u, 1.0f / 60.0f, imgProf),
                "Render 640x360 telemetry frame");
    const auto stats = sr.GetLastFrameStats();
    const auto snap = sr.GetLastGpuProfile();
    double wakeMs = 0.0, ecoMs = 0.0, decalMs = 0.0;
    for (const auto& p : snap.passes) {
        if (p.name == "WaterWakeSimPass") wakeMs = p.smoothedMs;
        else if (p.name == "EcoPropPass") ecoMs = p.smoothedMs;
        else if (p.name == "DecalPass") decalMs = p.smoothedMs;
    }
    std::cout << "  GPU Telemetry (640x360): WakeSim=" << wakeMs << "ms EcoProp=" << ecoMs
              << "ms Decal=" << decalMs << "ms | M27Sum=" << (wakeMs + ecoMs + decalMs)
              << "ms | TotalGPU=" << snap.smoothedTotalGpuMs << "ms | Active(Wake="
              << stats.waterWakeActive << " Eco=" << stats.ecoPropsActive << " Dec="
              << stats.decalsActive << ")\n";
    EXPECT_TRUE(stats.waterWakeActive && stats.ecoPropsActive && stats.decalsActive,
                "All 3 M27 passes active in SceneRendererStats");
    uint32_t validationErrors = 0u;
    if (auto* dbg = dev->GetDebugLayer()) {
        for (const auto& d : dbg->GetRecentDiagnostics()) {
            if (d.severity == rhi::Severity::Error) {
                ++validationErrors;
                std::cerr << "  [VkValidationErr] " << d.message << "\n";
            }
        }
    }
    EXPECT_TRUE(validationErrors == 0u, "Zero Vulkan validation errors");

    sr.ShutdownResources();
    (void)dev->Shutdown();
}

}  // namespace

int main() {
    TestReflectionSerializationAndBridge();
    TestSharedEcologyPhysicsAndNavMesh();
    TestVulkanGpuWakeEcologyAndDecals();

    if (gFailures > 0) {
        std::cerr << "\n[FAIL] E14 / M27 suite finished with " << gFailures << " failure(s)!\n";
        return 1;
    }
    std::cout << "\n=== E14 / M27 (T-17 / ENG-C-16) Wake, Island Ecology & Projected Decals PASSED ===\n";
    return 0;
}
