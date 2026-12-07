#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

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

bool RenderAndReadback(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t width,
                       uint32_t height, uint64_t& frameIndex, uint32_t warmupFrames,
                       float dtSeconds, ReadbackImage& outImg) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "E1BridgeTargetTex";

    rhi::Handle<rhi::Texture> tex{};
    if (!device.CreateTexture(td, tex).ok()) return false;

    rhi::SubmissionToken lastTok{};
    for (uint32_t i = 0; i < warmupFrames; ++i) {
        if (!sr.RenderToTexture(frameIndex++, dtSeconds, tex, rhi::ResourceState::CopySrc, &lastTok)
                 .ok()) {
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
    rbDesc.debugName = "E1BridgeReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E1BridgeCopyCL";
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
                     ->Submit({sub, {}, "E1BridgeReadback"}, &tok)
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

double ComputeMeanAbsDiff(const ReadbackImage& a, const ReadbackImage& b) {
    if (a.rgba.size() != b.rgba.size() || a.rgba.empty()) return 0.0;
    double total = 0.0;
    const size_t pxCount = a.rgba.size() / 4u;
    for (size_t i = 0; i < pxCount; ++i) {
        const size_t o = i * 4u;
        total += std::fabs(static_cast<double>(a.rgba[o + 0]) - static_cast<double>(b.rgba[o + 0]));
        total += std::fabs(static_cast<double>(a.rgba[o + 1]) - static_cast<double>(b.rgba[o + 1]));
        total += std::fabs(static_cast<double>(a.rgba[o + 2]) - static_cast<double>(b.rgba[o + 2]));
    }
    return total / static_cast<double>(pxCount * 3u);
}

double ComputeMeanLuma(const ReadbackImage& img) {
    if (img.rgba.empty()) return 0.0;
    double sum = 0.0;
    const size_t pxCount = img.rgba.size() / 4u;
    for (size_t i = 0; i < pxCount; ++i) {
        const size_t o = i * 4u;
        sum += 0.2126 * img.rgba[o + 0] + 0.7152 * img.rgba[o + 1] + 0.0722 * img.rgba[o + 2];
    }
    return sum / static_cast<double>(pxCount);
}

}  // namespace

int main() {
    using namespace engine;
    using namespace engine::ecs;

    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableStats = true;
    dd.appName = "XTEngine_Test_E1_Bridge";

    std::unique_ptr<rhi::Device> device;
    bool usingVulkan = true;
    rhi::Result r = rhi::CreateDevice(dd, device);
    if (!r.ok()) {
        dd.backend = rhi::BackendType::Null;
        r = rhi::CreateDevice(dd, device);
        usingVulkan = false;
    }
    EXPECT_OK(r, "CreateDevice");
    if (!device) return 1;

    std::cout << "[E1 Bridge Test] Adapter: " << device->GetAdapterInfo().name
              << " (backend=" << (usingVulkan ? "Vulkan" : "Null") << ")\n";

    renderer::SceneRendererConfig cfg{};
    cfg.enableDynamicEntityPool = true;
    cfg.dynamicEntityCapacity = 128u;
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enableClusteredLighting = true;
    cfg.enablePointLights = true;
    cfg.enableCsmShadows = true;
    cfg.enableRayTracedShadows = true;
    cfg.enableVisBuffer = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = true;
    cfg.enableOcean = true;
    cfg.enableBloom = true;
    cfg.enableTaa = true;
    cfg.enableHudOverlay = false;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 12.0f;
    cfg.oceanWaterLevel = -1.2f;

    renderer::SceneRenderer sr(*device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "SceneRenderer::Initialize (Dynamic Pool)");
    EXPECT_TRUE(sr.IsDynamicEntityPoolActive(), "Dynamic entity pool active");
    EXPECT_TRUE(sr.GetDynamicEntityCapacity() == 128u, "Dynamic entity pool capacity == 128");
    EXPECT_TRUE(sr.GetDynamicMeshCount() == 4u, "Built-in dynamic primitive catalog has 4 meshes");

    sr.GetCamera().SetPosition(0.0f, 2.2f, 8.5f);
    sr.GetCamera().SetAngles(0.0f, -0.14f);

    World world;
    RenderSceneBridge bridge;
    uint64_t frameIndex = 0u;
    constexpr uint32_t kW = 320u;
    constexpr uint32_t kH = 180u;

    // 1. Empty ECS World baseline frame (only Atmosphere + Clouds + Ocean)
    auto s0 = bridge.Sync(world, 1.0f, sr);
    EXPECT_TRUE(s0.activeMeshInstances == 0u, "Empty world has 0 active mesh instances");
    EXPECT_TRUE(sr.GetActiveDynamicEntityCount() == 0u, "Renderer reports 0 active entities");

    ReadbackImage imgEmpty{};
    if (usingVulkan) {
        EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 3u, 1.0f / 60.0f, imgEmpty),
                    "Render empty dynamic pool baseline");
        EXPECT_TRUE(ComputeMeanLuma(imgEmpty) > 10.0, "Empty sky+ocean frame is non-black");
    }

    // 2. Spawn 4 multi-primitive hierarchical entities + 2 dynamic lights (ZERO rebuild / ZERO WaitIdle!)
    const EntityId root = world.CreateEntity("PlatformRoot");
    auto& rootTr = world.Emplace<TransformComponent>(root);
    rootTr.SetPosition({0.0f, 1.0f, 0.0f});

    const EntityId ePlane = world.CreateEntity("DeckSlab");
    auto& pTr = world.Emplace<TransformComponent>(ePlane);
    pTr.SetPosition({0.0f, -0.6f, 0.0f});
    pTr.SetUniformScale(3.6f);
    auto& pMr = world.Emplace<MeshRendererComponent>(ePlane);
    pMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
    pMr.materialSlot = 0u;
    pMr.color[0] = 0.92f;
    pMr.color[1] = 0.88f;
    pMr.color[2] = 0.80f;
    world.SetParent(ePlane, root);

    const EntityId eSphere = world.CreateEntity("HeroSphere");
    auto& sTr = world.Emplace<TransformComponent>(eSphere);
    sTr.SetPosition({0.0f, 1.0f, 0.0f});
    sTr.SetUniformScale(1.45f);
    auto& sMr = world.Emplace<MeshRendererComponent>(eSphere);
    sMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
    sMr.materialSlot = 1u;
    sMr.color[0] = 1.0f;
    sMr.color[1] = 0.45f;
    sMr.color[2] = 0.15f;
    world.SetParent(eSphere, root);

    const EntityId eCube = world.CreateEntity("LeftCube");
    auto& cTr = world.Emplace<TransformComponent>(eCube);
    cTr.SetPosition({-2.4f, 0.8f, 0.4f});
    cTr.SetUniformScale(1.1f);
    auto& cMr = world.Emplace<MeshRendererComponent>(eCube);
    cMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
    cMr.materialSlot = 2u;
    cMr.color[0] = 0.18f;
    cMr.color[1] = 0.82f;
    cMr.color[2] = 0.96f;
    world.SetParent(eCube, root);

    const EntityId eCyl = world.CreateEntity("RightCylinder");
    auto& cyTr = world.Emplace<TransformComponent>(eCyl);
    cyTr.SetPosition({2.4f, 0.8f, 0.4f});
    cyTr.SetUniformScale(1.15f);
    auto& cyMr = world.Emplace<MeshRendererComponent>(eCyl);
    cyMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cylinder);
    cyMr.materialSlot = 3u;
    cyMr.color[0] = 0.95f;
    cyMr.color[1] = 0.85f;
    cyMr.color[2] = 0.28f;
    world.SetParent(eCyl, root);

    const EntityId eLight1 = world.CreateEntity("WarmLight");
    world.Emplace<TransformComponent>(eLight1).SetPosition({-1.5f, 3.0f, 2.5f});
    auto& lt1 = world.Emplace<LightComponent>(eLight1);
    lt1.color[0] = 1.0f;
    lt1.color[1] = 0.65f;
    lt1.color[2] = 0.25f;
    lt1.intensity = 18.0f;
    lt1.range = 16.0f;

    const EntityId eLight2 = world.CreateEntity("CoolSpot");
    world.Emplace<TransformComponent>(eLight2).SetPosition({2.0f, 3.5f, 2.0f});
    auto& lt2 = world.Emplace<LightComponent>(eLight2);
    lt2.kind = LightComponent::Kind::Spot;
    lt2.color[0] = 0.25f;
    lt2.color[1] = 0.85f;
    lt2.color[2] = 1.0f;
    lt2.intensity = 20.0f;
    lt2.range = 18.0f;

    const auto s1 = bridge.Sync(world, 1.0f, sr);
    EXPECT_TRUE(s1.activeMeshInstances == 4u, "4 dynamic mesh entities synced");
    EXPECT_TRUE(s1.upsertsThisFrame == 4u, "4 upserts on initial spawn");
    EXPECT_TRUE(s1.activeLights == 2u, "2 dynamic light entities synced");
    EXPECT_TRUE(sr.GetActiveDynamicEntityCount() == 4u, "Renderer reports 4 active dynamic entities");

    // Static re-sync skips redundant uploads
    const auto s1Static = bridge.Sync(world, 1.0f, sr);
    EXPECT_TRUE(s1Static.upsertsThisFrame == 0u, "Static scene incurs 0 redundant GPU upserts");

    ReadbackImage imgSpawned{};
    if (usingVulkan) {
        EXPECT_TRUE(
            RenderAndReadback(*device, sr, kW, kH, frameIndex, 3u, 1.0f / 60.0f, imgSpawned),
            "Render spawned ECS entities");
        const double diffSpawn = ComputeMeanAbsDiff(imgEmpty, imgSpawned);
        std::cout << "[E1 Bridge Test] Mean pixel delta Empty->Spawned(4 primitives): " << diffSpawn
                  << "\n";
        EXPECT_TRUE(diffSpawn > 5.0, "Spawned ECS primitives visibly rendered on GPU");
    }

    // 3. Parent-child hierarchical motion + FixedClock interpolation (alpha = 0.5)
    world.SnapshotPreviousTransforms();
    world.TryGet<TransformComponent>(root)->SetPosition({2.4f, 1.3f, 0.0f});
    const auto s2 = bridge.Sync(world, 0.5f, sr);
    EXPECT_TRUE(s2.upsertsThisFrame == 4u, "Moving parent propagated to all 4 children");

    ReadbackImage imgMoved{};
    if (usingVulkan) {
        EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 3u, 1.0f / 60.0f, imgMoved),
                    "Render moved hierarchy frame");
        const double diffMove = ComputeMeanAbsDiff(imgSpawned, imgMoved);
        std::cout << "[E1 Bridge Test] Mean pixel delta Spawned->MovedHierarchy: " << diffMove
                  << "\n";
        EXPECT_TRUE(diffMove > 2.5, "Hierarchical parent translation visibly moved child meshes");
    }

    // 4. Despawn 2 entities & verify immediate GPU slot recycling
    const uint32_t freedSlotA = bridge.FindSlot(eCube);
    const uint32_t freedSlotB = bridge.FindSlot(eCyl);
    EXPECT_TRUE(freedSlotA < 4u && freedSlotB < 4u, "Cube and Cylinder had valid initial slots");

    world.DestroyEntity(eCube);
    world.DestroyEntity(eCyl);
    const auto s3 = bridge.Sync(world, 1.0f, sr);
    EXPECT_TRUE(s3.removalsThisFrame == 2u, "2 destroyed entities reclaimed");
    EXPECT_TRUE(s3.activeMeshInstances == 2u, "2 active mesh instances remain");
    EXPECT_TRUE(sr.GetActiveDynamicEntityCount() == 2u, "Renderer reports 2 active entities");

    // Spawn new entity -> must reuse one of the freed slots (< 4)
    const EntityId eNew = world.CreateEntity("RecycledSphere");
    auto& nTr = world.Emplace<TransformComponent>(eNew);
    nTr.SetPosition({-1.5f, 1.6f, 0.2f});
    nTr.SetUniformScale(0.95f);
    auto& nMr = world.Emplace<MeshRendererComponent>(eNew);
    nMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
    nMr.materialSlot = 0u;
    const auto s4 = bridge.Sync(world, 1.0f, sr);
    const uint32_t reusedSlot = bridge.FindSlot(eNew);
    EXPECT_TRUE(reusedSlot == freedSlotA || reusedSlot == freedSlotB,
                "Newly spawned entity recycled a freed GPU slot");
    EXPECT_TRUE(s4.activeMeshInstances == 3u, "3 active entities after recycle");

    // 5. Full .scene.json reload + OnResize stability
    const std::string savedJson = world.SerializeSceneJson();
    world.Clear();
    bridge.Reset(&sr);
    EXPECT_TRUE(sr.GetActiveDynamicEntityCount() == 0u, "Bridge::Reset cleared all renderer slots");

    std::string parseErr;
    EXPECT_TRUE(world.DeserializeSceneJson(savedJson, &parseErr), "Reloaded World from JSON");
    const auto s5 = bridge.Sync(world, 1.0f, sr);
    EXPECT_TRUE(s5.activeMeshInstances == 3u && s5.activeLights == 2u,
                "Reloaded World restored 3 mesh entities and 2 lights");

    sr.OnResize(256u, 144u);
    ReadbackImage imgResized{};
    if (usingVulkan) {
        EXPECT_TRUE(
            RenderAndReadback(*device, sr, 256u, 144u, frameIndex, 3u, 1.0f / 60.0f, imgResized),
            "Render resized reloaded scene cleanly");
        EXPECT_TRUE(ComputeMeanLuma(imgResized) > 10.0, "Resized reloaded scene is non-black");
    }

    const auto lastStats = sr.GetLastFrameStats();
    EXPECT_TRUE(lastStats.dynamicEntityPoolActive, "Stats confirm dynamicEntityPoolActive");
    EXPECT_TRUE(lastStats.activeDynamicEntities == 3u, "Stats confirm activeDynamicEntities==3");

    sr.ShutdownResources();
    (void)device->Shutdown();

    if (gFailures > 0) {
        std::cerr << "[FAIL] test_e1_render_scene_bridge finished with " << gFailures
                  << " failure(s).\n";
        return 1;
    }
    std::cout << "[PASS] test_e1_render_scene_bridge: Zero-rebuild dynamic entity pool, "
                 "multi-primitive spawn/move/despawn/slot-recycle, JSON reload & resize verified!\n";
    return 0;
}
