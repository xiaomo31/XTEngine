#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/core/reflect.h"
#include "engine/ecs/components.h"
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

// Exact mirror of GPU terrain_cdlod.vert::SampleExactHeight for ENG-C-12 (< 1 mm) verification
float EvalGpuShaderExactHeight(const engine::physics::TerrainHeightFieldData& hf, float wx,
                               float wz) noexcept {
    const float worldSize = std::max(hf.worldSizeXZ, 16.0f);
    const int res = std::max(static_cast<int>(hf.resolution), 2);
    const int resM1 = res - 1;
    const float normX = (wx - hf.originX) / worldSize + 0.5f;
    const float normZ = (wz - hf.originZ) / worldSize + 0.5f;
    const float gx = std::clamp(normX, 0.0f, 1.0f) * static_cast<float>(resM1);
    const float gz = std::clamp(normZ, 0.0f, 1.0f) * static_cast<float>(resM1);
    const int ix = std::min(static_cast<int>(std::floor(gx)), resM1 - 1);
    const int iz = std::min(static_cast<int>(std::floor(gz)), resM1 - 1);
    const float fx = std::clamp(gx - static_cast<float>(ix), 0.0f, 1.0f);
    const float fz = std::clamp(gz - static_cast<float>(iz), 0.0f, 1.0f);

    const float h00 = hf.heights[static_cast<size_t>(iz) * res + ix];
    const float h10 = hf.heights[static_cast<size_t>(iz) * res + (ix + 1)];
    const float h01 = hf.heights[static_cast<size_t>(iz + 1) * res + ix];
    const float h11 = hf.heights[static_cast<size_t>(iz + 1) * res + (ix + 1)];

    if (fx >= fz) {
        return h00 + fx * (h10 - h00) + fz * (h11 - h10);
    }
    return h00 + fz * (h01 - h00) + fx * (h11 - h01);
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
    td.debugName = "E10TargetTex";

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
    rbDesc.debugName = "E10ReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E10ReadbackCL";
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
                     ->Submit({sub, {}, "E10Readback"}, &tok)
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

// ============================================================================
// 1. E10 CPU Contracts: Reflection, .scene.json Round-Trip, ENG-C-12 (< 1 mm)
//    Exact HeightField Physics Collision, Raycast DDA & KCC Hill Climbing
// ============================================================================
void TestTerrainContractsAndExactPhysics() {
    using namespace engine;
    using namespace engine::ecs;
    using namespace engine::physics;
    using namespace engine::terrain;

    std::cout << "[E10] 1/2 Verifying Reflection, JSON Round-Trip, ENG-C-12 (<1mm) & KCC Hills...\n";

    // 1a. ReflectionRegistry check
    const auto& reg = reflect::ReflectionRegistry::Instance();
    const auto* tci = reg.FindComponent("TerrainComponent");
    EXPECT_TRUE(tci != nullptr, "TerrainComponent registered in ReflectionRegistry");
    if (tci) {
        EXPECT_TRUE(tci->fields.size() >= 7u, "TerrainComponent exposes >= 7 reflected fields");
        EXPECT_TRUE(tci->onPostEdit != nullptr, "TerrainComponent has onPostEdit dirty callback");
    }
    const auto* cci = reg.FindComponent("ColliderComponent");
    EXPECT_TRUE(cci != nullptr, "ColliderComponent registered");
    if (cci) {
        const auto* shapeField = reflect::ReflectionRegistry::FindField(*cci, "shape");
        EXPECT_TRUE(shapeField && shapeField->enumNames.size() == 5u &&
                        shapeField->enumNames[4] == "HeightField",
                    "ColliderShape::HeightField enum reflected");
    }

    // 1b. ECS .scene.json lossless round-trip (ENG-C-10)
    World world;
    const EntityId terrEnt = world.CreateEntity("HarborArchipelago");
    world.Emplace<TransformComponent>(terrEnt).SetPosition({0.0f, 0.0f, 0.0f});
    auto& tc = world.Emplace<TerrainComponent>(terrEnt);
    tc.enabled = true;
    tc.seed = 2026u;
    tc.gridResolution = 257u;
    tc.worldSizeXZ = 160.0f;
    tc.heightScale = 14.0f;
    tc.foliageDensity = 0.72f;
    tc.generateCollider = true;
    tc.dirty = true;

    auto& tCol = world.Emplace<ColliderComponent>(terrEnt);
    tCol.shape = ColliderShape::HeightField;

    const std::string sceneJson = world.SerializeSceneJson();
    World restored;
    std::string parseErr;
    EXPECT_TRUE(restored.DeserializeSceneJson(sceneJson, &parseErr),
                "Scene JSON deserialization with TerrainComponent succeeded");
    bool foundRestored = false;
    restored.ForEach<TerrainComponent>([&](EntityId eid, const TerrainComponent& rtc) {
        foundRestored = true;
        EXPECT_TRUE(rtc.enabled == true, "Restored TerrainComponent.enabled");
        EXPECT_TRUE(rtc.seed == 2026u, "Restored TerrainComponent.seed");
        EXPECT_TRUE(rtc.gridResolution == 257u, "Restored TerrainComponent.gridResolution");
        EXPECT_TRUE(std::fabs(rtc.worldSizeXZ - 160.0f) < 1e-3f, "Restored worldSizeXZ");
        EXPECT_TRUE(std::fabs(rtc.heightScale - 14.0f) < 1e-3f, "Restored heightScale");
        EXPECT_TRUE(std::fabs(rtc.foliageDensity - 0.72f) < 1e-3f, "Restored foliageDensity");
        EXPECT_TRUE(rtc.generateCollider == true, "Restored generateCollider");
        EXPECT_TRUE(rtc.dirty == true, "Restored TerrainComponent marked dirty for GPU upload");
        const auto* rcol = restored.TryGet<ColliderComponent>(eid);
        EXPECT_TRUE(rcol && rcol->shape == ColliderShape::HeightField,
                    "Restored ColliderShape::HeightField");
    });
    EXPECT_TRUE(foundRestored, "Restored world contains TerrainComponent");

    // 1c. ScenePreset JSON round-trip
    renderer::SceneRendererConfig presetCfg{};
    presetCfg.enableTerrain = true;
    presetCfg.terrainFoliageDensity = 0.81f;
    presetCfg.debugView = renderer::DebugViewMode::Terrain;
    const std::string presetJson = renderer::SerializeRenderPresetJson(presetCfg);
    renderer::SceneRendererConfig loadedPreset{};
    EXPECT_TRUE(renderer::DeserializeRenderPresetJson(presetJson, loadedPreset),
                "Preset JSON round-trip with enableTerrain/Terrain DebugView");
    EXPECT_TRUE(loadedPreset.enableTerrain, "Preset enableTerrain restored");
    EXPECT_TRUE(std::fabs(loadedPreset.terrainFoliageDensity - 0.81f) < 1e-3f,
                "Preset terrainFoliageDensity restored");
    EXPECT_TRUE(loadedPreset.debugView == renderer::DebugViewMode::Terrain,
                "Preset DebugViewMode::Terrain restored");

    // 1d. TerrainSystem generation + ENG-C-12 (< 1 mm) CPU/GPU/Raycast exact agreement
    PhysicsWorld phys;
    TerrainSystem terrSys;
    terrSys.SyncWorld(world, &phys, nullptr);
    phys.SyncBroadphase(world);

    EXPECT_TRUE(terrSys.HasActiveHeightField(), "TerrainSystem generated valid HeightField");
    const auto& hf = terrSys.GetHeightField();
    EXPECT_TRUE(hf.resolution == 257u, "HeightField resolution is 257x257");

    // Verify Harbor Lagoon clear, West beach ramp walkable, NW island peak rises high
    float harborY = 0.0f, rampY = 0.0f, peakY = 0.0f;
    Vec3 nTmp{};
    EXPECT_TRUE(hf.SampleHeightAndNormal(0.0f, 0.0f, harborY, nTmp), "Sample Harbor Lagoon");
    EXPECT_TRUE(hf.SampleHeightAndNormal(-8.5f, 0.4f, rampY, nTmp), "Sample West Beach Ramp");
    EXPECT_TRUE(hf.SampleHeightAndNormal(-27.0f, -30.0f, peakY, nTmp), "Sample NW Volcanic Peak");
    std::cout << "  Archipelago profile: HarborBedY=" << harborY << "m  WestRampY=" << rampY
              << "m  NWPeakY=" << peakY << "m  range=[" << hf.minY << ", " << hf.maxY << "]\n";
    EXPECT_TRUE(harborY < -2.0f, "Central Harbor Lagoon cleanly submerged (< -2.0m)");
    EXPECT_TRUE(rampY > 0.6f && rampY < 3.5f, "West sandy beach ramp smoothly walkable");
    EXPECT_TRUE(peakY > 5.0f, "NW Volcanic Main Island rises clearly above ocean");

    // ENG-C-12: Test 500 arbitrary sub-cell XZ coordinates for < 1 mm agreement across:
    //   (1) GPU shader exact barycentric height
    //   (2) CPU TerrainHeightFieldData::SampleHeightAndNormal
    //   (3) PhysicsWorld::Raycast (2D DDA + Moller-Trumbore exact cell triangles)
    float maxCpuGpuErr = 0.0f;
    float maxRayErr = 0.0f;
    uint32_t rayHits = 0u;
    uint32_t rng = 0x5EED1234u;
    auto nextFloat = [&]() {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<float>(rng & 0xFFFFu) / 65535.0f;
    };
    for (int i = 0; i < 500; ++i) {
        const float wx = -72.0f + nextFloat() * 144.0f;
        const float wz = -72.0f + nextFloat() * 144.0f;
        float cpuY = 0.0f;
        Vec3 cpuN{};
        EXPECT_TRUE(hf.SampleHeightAndNormal(wx, wz, cpuY, cpuN), "CPU SampleHeightAndNormal");
        const float gpuY = EvalGpuShaderExactHeight(hf, wx, wz);
        maxCpuGpuErr = std::max(maxCpuGpuErr, std::fabs(cpuY - gpuY));

        const RayHit rh = phys.Raycast({wx, 40.0f, wz}, {0.0f, -1.0f, 0.0f}, 80.0f);
        if (rh.hit) {
            ++rayHits;
            maxRayErr = std::max(maxRayErr, std::fabs(rh.point.y - cpuY));
        }
    }
    std::cout << "  ENG-C-12 Agreement (500 random sub-cell pts): maxCpuGpuErr="
              << (maxCpuGpuErr * 1000.0f) << " mm, maxRayErr=" << (maxRayErr * 1000.0f)
              << " mm, rayHits=" << rayHits << "/500\n";
    EXPECT_TRUE(maxCpuGpuErr < 0.001f, "ENG-C-12: CPU vs GPU exact height error < 1 mm");
    EXPECT_TRUE(rayHits == 500u && maxRayErr < 0.001f,
                "ENG-C-12: PhysicsWorld DDA Raycast height error < 1 mm");

    // 1e. Dynamic RigidBody Sphere dropped onto West Island meadow rests stably on HeightField
    const float dropX = -18.5f;
    const float dropZ = 2.0f;
    float groundAtDrop = 0.0f;
    Vec3 dropN{};
    hf.SampleHeightAndNormal(dropX, dropZ, groundAtDrop, dropN);
    const EntityId ball = world.CreateEntity("TerrainTestBall");
    auto& bTr = world.Emplace<TransformComponent>(ball);
    bTr.SetPosition({dropX, groundAtDrop + 2.5f, dropZ});
    auto& bRb = world.Emplace<RigidBodyComponent>(ball);
    bRb.motionType = BodyMotionType::Dynamic;
    bRb.mass = 4.0f;
    bRb.restitution = 0.05f;
    bRb.friction = 0.9f;
    bRb.linearDamping = 0.45f;
    auto& bCol = world.Emplace<ColliderComponent>(ball);
    bCol.shape = ColliderShape::Sphere;
    bCol.radius = 0.45f;

    // 1f. KCC Character walking straight West up the sandy ramp onto the grassy meadow hill
    const float kccStartX = -6.2f;
    const float kccStartZ = 0.4f;
    float kccStartGround = 0.0f;
    hf.SampleHeightAndNormal(kccStartX, kccStartZ, kccStartGround, dropN);
    const EntityId hiker = world.CreateEntity("IslandHikerKCC");
    auto& hTr = world.Emplace<TransformComponent>(hiker);
    hTr.SetPosition({kccStartX, kccStartGround + 0.95f, kccStartZ});
    auto& hKcc = world.Emplace<CharacterControllerComponent>(hiker);
    hKcc.radius = 0.34f;
    hKcc.halfHeight = 0.44f;
    hKcc.moveSpeed = 4.5f;
    hKcc.maxSlopeAngleDeg = 48.0f;

    (void)world.UpdateTransformHierarchy();
    uint32_t groundedTicks = 0u;
    uint32_t measuredTicks = 0u;
    float prevY = hTr.position.y;
    float prevDy = 0.0f;
    float maxVerticalJerk = 0.0f;
    for (int step = 0; step < 120; ++step) {
        hKcc.desiredMoveDir = {-1.0f, 0.0f, 0.0f};  // Hike West up the sandy beach ramp
        phys.Step(world, 1.0f / 60.0f);
        const float curY = world.TryGet<TransformComponent>(hiker)->position.y;
        const float dy = curY - prevY;
        if (step >= 18) {  // After initial 0.3s landing settle
            ++measuredTicks;
            if (hKcc.isGrounded) ++groundedTicks;
            if (step >= 19) {
                maxVerticalJerk = std::max(maxVerticalJerk, std::fabs(dy - prevDy));
            }
        }
        prevY = curY;
        prevDy = dy;
    }

    const Vec3 finalBallPos = world.TryGet<TransformComponent>(ball)->position;
    float groundUnderBall = 0.0f;
    hf.SampleHeightAndNormal(finalBallPos.x, finalBallPos.z, groundUnderBall, dropN);
    const float ballBottomErr = (finalBallPos.y - bCol.radius) - groundUnderBall;

    const Vec3 finalHikerPos = world.TryGet<TransformComponent>(hiker)->position;
    float groundUnderHiker = 0.0f;
    hf.SampleHeightAndNormal(finalHikerPos.x, finalHikerPos.z, groundUnderHiker, dropN);
    const float groundedRatio =
        (measuredTicks > 0u) ? (static_cast<float>(groundedTicks) / static_cast<float>(measuredTicks))
                             : 0.0f;
    std::cout << "  Dynamic Ball settled bottomErr=" << (ballBottomErr * 1000.0f)
              << " mm | KCC Hiker x=" << kccStartX << "->" << finalHikerPos.x
              << " y=" << kccStartGround << "->" << groundUnderHiker
              << " grounded=" << (hKcc.isGrounded ? 1 : 0)
              << " ratio=" << groundedRatio
              << " maxVertJerk=" << (maxVerticalJerk * 1000.0f) << " mm\n";
    EXPECT_TRUE(ballBottomErr > -0.05f && ballBottomErr < 0.15f,
                "Dynamic RigidBody rests cleanly on exact HeightField surface");
    EXPECT_TRUE(finalHikerPos.x < kccStartX - 4.0f, "KCC hiked > 4m West onto island");
    EXPECT_TRUE(groundUnderHiker > kccStartGround + 0.8f,
                "KCC climbed higher terrain elevation smoothly");
    EXPECT_TRUE(hKcc.isGrounded, "KCC remains grounded on HeightField slope");
    EXPECT_TRUE(groundedRatio >= 0.98f, "KCC stays continuously grounded uphill (no bouncing)");
    EXPECT_TRUE(maxVerticalJerk < 0.025f, "KCC uphill vertical motion is silky smooth (<25mm jerk)");

    // 1g. Stand still on sloped hillside for 2.0 seconds (120 ticks) -> ZERO downhill sliding!
    const Vec3 standStartPos = world.TryGet<TransformComponent>(hiker)->position;
    for (int step = 0; step < 120; ++step) {
        hKcc.desiredMoveDir = {0.0f, 0.0f, 0.0f};
        phys.Step(world, 1.0f / 60.0f);
    }
    const Vec3 standEndPos = world.TryGet<TransformComponent>(hiker)->position;
    const float standHorizDrift =
        std::sqrt((standEndPos.x - standStartPos.x) * (standEndPos.x - standStartPos.x) +
                  (standEndPos.z - standStartPos.z) * (standEndPos.z - standStartPos.z));
    std::cout << "  KCC Standing on Slope (2.0s): horizDrift=" << (standHorizDrift * 1000.0f)
              << " mm grounded=" << (hKcc.isGrounded ? 1 : 0) << "\n";
    EXPECT_TRUE(standHorizDrift < 0.001f, "Standing still on walkable slope has < 1 mm drift");
    EXPECT_TRUE(hKcc.isGrounded, "KCC stays grounded while standing still on slope");
}

// ============================================================================
// 2. Real Vulkan End-to-End Test (Adreno 840 & Lavapipe):
//    CDLOD Island Terrain + Wind-Swaying Foliage + DebugViewMode::Terrain + Resize
// ============================================================================
void TestTerrainFoliageGpuEndToEnd() {
    using namespace engine;
    using namespace engine::ecs;
    using namespace engine::terrain;

    std::cout << "[E10] 2/2 Running Real Vulkan CDLOD Island Terrain & Wind Foliage GPU Test...\n";

    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    std::unique_ptr<rhi::Device> device;
    EXPECT_OK(rhi::CreateDevice(dd, device), "CreateDevice(Vulkan)");
    if (!device) return;
    std::cout << "  Vulkan Device: " << device->GetAdapterInfo().name << "\n";

    renderer::SceneRendererConfig cfg{};
    cfg.enableDynamicEntityPool = true;
    cfg.dynamicEntityCapacity = 32u;
    cfg.enableHudOverlay = false;
    cfg.enableGpuProfiler = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = true;
    cfg.enableOcean = true;
    cfg.enableTerrain = true;
    cfg.terrainFoliageDensity = 0.80f;
    cfg.enableVisBuffer = true;
    cfg.enableBloom = false;
    cfg.enableTaa = false;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 12.0f;
    cfg.oceanWaterLevel = -0.35f;
    cfg.oceanWindSpeed = 16.0f;

    renderer::SceneRenderer sr(*device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "SceneRenderer::Initialize");
    EXPECT_TRUE(sr.IsTerrainSupported(), "TerrainFoliagePass supported on Vulkan device");

    World world;
    const EntityId terrEnt = world.CreateEntity("HarborArchipelago");
    world.Emplace<TransformComponent>(terrEnt);
    auto& tc = world.Emplace<TerrainComponent>(terrEnt);
    tc.enabled = true;
    tc.seed = 2026u;
    tc.gridResolution = 257u;
    tc.worldSizeXZ = 160.0f;
    tc.heightScale = 14.0f;
    tc.foliageDensity = 0.85f;
    tc.dirty = true;

    TerrainSystem terrSys;
    terrSys.SyncWorld(world, nullptr, &sr);

    // Camera framed on West Meadow Peninsula & North-West Volcanic Main Island over FFT Ocean
    sr.GetCamera().SetPosition(-6.0f, 5.2f, 8.5f);
    sr.GetCamera().SetAngles(-0.82f, -0.14f);

    uint64_t frameIndex = 1u;
    constexpr uint32_t kW = 640u;
    constexpr uint32_t kH = 360u;

    // 2a. Reference frame WITHOUT terrain
    EXPECT_TRUE(sr.SetTerrainEnabled(false), "SetTerrainEnabled(false)");
    ReadbackImage imgNoTerrain{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 2u, 0.0167f, imgNoTerrain),
                "Render reference frame without terrain");

    // 2b. Frame WITH CDLOD Island Terrain (foliage off first)
    EXPECT_TRUE(sr.SetTerrainEnabled(true), "SetTerrainEnabled(true)");
    sr.SetTerrainFoliageDensity(0.0f);
    ReadbackImage imgTerrainOnly{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 3u, 0.0167f, imgTerrainOnly),
                "Render CDLOD terrain frame (no foliage)");
    const auto statsTerrain = sr.GetLastFrameStats();
    EXPECT_TRUE(statsTerrain.terrainActive, "SceneRendererStats.terrainActive == true");
    EXPECT_TRUE(statsTerrain.terrainHeightRes == 257u, "SceneRendererStats.terrainHeightRes == 257");

    const double diffTerrainVsRef = MeanRgbDiff(imgNoTerrain, imgTerrainOnly);
    std::cout << "  Terrain vs OpenOcean diff: " << diffTerrainVsRef << " (threshold > 3.0)\n";
    EXPECT_TRUE(diffTerrainVsRef > 3.0, "CDLOD Island Terrain produces major visual delta");

    // 2c. Close-up on lush grassy West Peninsula hills: Foliage OFF vs ON + Wind Animation
    sr.GetCamera().SetPosition(-14.0f, 5.0f, 9.0f);
    sr.GetCamera().SetAngles(-0.52f, -0.24f);
    sr.SetTerrainFoliageDensity(0.0f);
    ReadbackImage imgHillNoGrass{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 2u, 0.0167f, imgHillNoGrass),
                "Render meadow hill without foliage");

    sr.SetTerrainFoliageDensity(0.92f);
    ReadbackImage imgHillGrassT0{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 2u, 0.0167f, imgHillGrassT0),
                "Render meadow hill with GPU wind-swaying foliage (t0)");
    ReadbackImage imgHillGrassT1{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 6u, 0.08f, imgHillGrassT1),
                "Render meadow hill with GPU wind-swaying foliage (t1)");

    const double diffFoliage = MeanRgbDiff(imgHillNoGrass, imgHillGrassT0);
    const double diffWindAnim = MeanRgbDiff(imgHillGrassT0, imgHillGrassT1);
    std::cout << "  GPU Grass Foliage diff: " << diffFoliage
              << " | Wind Sway animation diff: " << diffWindAnim << "\n";
    EXPECT_TRUE(diffFoliage > 0.30, "GPU scattered 3D grass tufts visibly render on meadow hills");
    EXPECT_TRUE(diffWindAnim > 0.04, "GPU wind-swaying foliage animates visibly over time");

    // 2d. DebugViewMode::Terrain (#22) elevation contour & biome diagnostic view
    sr.SetDebugViewMode(renderer::DebugViewMode::Terrain);
    ReadbackImage imgDebugTerrain{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 2u, 0.0167f, imgDebugTerrain),
                "Render DebugViewMode::Terrain");
    const double diffDebug = MeanRgbDiff(imgHillGrassT0, imgDebugTerrain);
    std::cout << "  DebugViewMode::Terrain diff: " << diffDebug << "\n";
    EXPECT_TRUE(diffDebug > 4.0, "DebugViewMode::Terrain outputs distinct contour/biome map");
    sr.SetDebugViewMode(renderer::DebugViewMode::Final);

    // 2e. Dynamic zero-WaitIdle seed regeneration + dynamic Resize (800x450)
    tc.seed = 2099u;
    tc.dirty = true;
    terrSys.SyncWorld(world, nullptr, &sr);
    sr.OnResize(800u, 450u);
    ReadbackImage imgResized{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, 800u, 450u, frameIndex, 3u, 0.0167f, imgResized),
                "Render after zero-WaitIdle heightmap re-upload & OnResize(800x450)");

    // Print GPU Profiler timing for TerrainFoliagePass if available
    const auto& prof = sr.GetLastGpuProfile();
    if (prof.valid) {
        for (const auto& p : prof.passes) {
            if (p.name == "TerrainFoliagePass") {
                std::cout << "  GPU Telemetry: TerrainFoliagePass = " << p.durationMs
                          << " ms (Total GPU = " << prof.totalGpuMs << " ms)\n";
            }
        }
    }

    sr.ShutdownResources();

    // 2f. Full Sunset Harbor Demo Stack (mirrors games/sunset_harbor/src/harbor_game_world.cpp 1:1):
    // VisBuffer + Atmosphere + Clouds + Ocean + Particles + Terrain + CSM + RayTracedShadows +
    // ClusteredLights + PointLights + GTAO + SSR + Bloom + TAA + AutoExposure + HUD
    {
        renderer::SceneRendererConfig hCfg{};
        hCfg.enableDynamicEntityPool = true;
        hCfg.dynamicEntityCapacity = 256u;
        hCfg.sunAzimuthDeg = 180.0f;
        hCfg.sunElevationDeg = 7.5f;
        hCfg.cloudCoverage = 0.56f;
        hCfg.cloudDensity = 1.25f;
        hCfg.cloudWindSpeed = 0.75f;
        hCfg.oceanWaterLevel = -0.35f;
        hCfg.oceanWindSpeed = 14.5f;
        hCfg.oceanChoppiness = 1.35f;
        hCfg.oceanWaveAmplitude = 1.15f;
        hCfg.oceanTurbidity = 1.0f;
        hCfg.enableVisBuffer = true;
        hCfg.enableAtmosphere = true;
        hCfg.enableVolumetricClouds = true;
        hCfg.enableOcean = true;
        hCfg.enableParticles = true;
        hCfg.enableTerrain = true;
        hCfg.enableCsmShadows = true;
        hCfg.enableRayTracedShadows = true;
        hCfg.enableClusteredLighting = true;
        hCfg.enablePointLights = true;
        hCfg.enableGtao = true;
        hCfg.enableSsr = true;
        hCfg.enableBloom = true;
        hCfg.enableTaa = true;
        hCfg.enableAutoExposure = true;
        hCfg.enableHudOverlay = true;
        hCfg.enableGpuProfiler = true;

        renderer::SceneRenderer harborSr(*device, {}, hCfg);
        EXPECT_OK(harborSr.Initialize(rhi::Format::RGBA8Unorm),
                  "Full Harbor Stack SceneRenderer::Initialize");
        tc.dirty = true;
        terrSys.Reset(nullptr);
        terrSys.SyncWorld(world, nullptr, &harborSr);
        harborSr.GetCamera().SetPosition(6.6f, 5.5f, 13.6f);
        harborSr.GetCamera().SetAngles(-0.36f, -0.31f);

        uint64_t hfIdx = 1u;
        ReadbackImage imgHarbor{};
        EXPECT_TRUE(RenderAndReadback(*device, harborSr, 640u, 360u, hfIdx, 4u, 0.0167f, imgHarbor),
                    "Full Harbor 16-feature stack (with E10 Terrain + E9 Particles) renders cleanly");
        const auto hStats = harborSr.GetLastFrameStats();
        EXPECT_TRUE(hStats.terrainActive && hStats.oceanActive && hStats.particlesActive,
                    "Harbor stack has Terrain + Ocean + Particles all active simultaneously");
        std::cout << "  Full Harbor 16-Feature Stack OK (VisBuf=" << hStats.visBufferActive
                  << " Ocean=" << hStats.oceanActive << " Particles=" << hStats.particlesActive
                  << " Terrain=" << hStats.terrainActive << " GPU=" << hStats.gpuTotalMs
                  << " ms)\n";
        harborSr.ShutdownResources();
    }
}

}  // namespace

int main() {
    TestTerrainContractsAndExactPhysics();
    TestTerrainFoliageGpuEndToEnd();

    if (gFailures == 0) {
        std::cout << "[PASS] E10 / M25 CDLOD Island Terrain, Wind Foliage & Exact HeightField "
                     "Physics verified!\n";
        return 0;
    }
    std::cerr << "[FAIL] E10 test failed with " << gFailures << " failure(s).\n";
    return 1;
}
