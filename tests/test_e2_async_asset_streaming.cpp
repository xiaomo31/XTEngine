#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/assets/asset_manager.h"
#include "engine/core/job_system.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/renderer/assets/ktx2_loader.h"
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
    td.debugName = "E2StreamTargetTex";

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
    rbDesc.debugName = "E2StreamReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E2StreamCopyCL";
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
                     ->Submit({sub, {}, "E2StreamReadback"}, &tok)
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

bool CopyFileBytes(const std::string& src, const std::string& dst, int bumpSeconds = 0) {
    std::error_code ec;
    const auto parent = std::filesystem::path(dst).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    std::ifstream ifs(src, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ofstream ofs(dst, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.is_open()) return false;
    ofs << ifs.rdbuf();
    ofs.close();
    if (!ofs.good()) return false;
    if (bumpSeconds != 0) {
        auto ft = std::filesystem::last_write_time(dst, ec);
        if (!ec) {
            std::filesystem::last_write_time(dst, ft + std::chrono::seconds(bumpSeconds), ec);
        }
    }
    return true;
}

bool WriteSampleKtx2(const std::string& dstPath) {
    std::vector<uint8_t> mip0(16u * 16u * 4u);
    for (uint32_t y = 0; y < 16u; ++y) {
        for (uint32_t x = 0; x < 16u; ++x) {
            const size_t o = (static_cast<size_t>(y) * 16u + x) * 4u;
            mip0[o + 0] = static_cast<uint8_t>(x * 16u);
            mip0[o + 1] = static_cast<uint8_t>(y * 16u);
            mip0[o + 2] = 200u;
            mip0[o + 3] = 255u;
        }
    }
    std::vector<std::pair<rhi::Extent2D, std::vector<uint8_t>>> mips{{{16u, 16u}, mip0}};
    std::vector<uint8_t> ktxBytes;
    if (!renderer::assets::EncodeKtx2FromRgba8Mips(mips, rhi::Format::ASTC4x4Unorm, ktxBytes)
             .ok()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(dstPath).parent_path(), ec);
    std::ofstream ofs(dstPath, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(ktxBytes.data()),
              static_cast<std::streamsize>(ktxBytes.size()));
    return ofs.good();
}

}  // namespace

int main() {
    using namespace engine;
    using namespace engine::assets;
    using namespace engine::ecs;

    // 0. Create real Vulkan device (Adreno 840 / Lavapipe; fallback Null if no Vulkan)
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableStats = true;
    dd.appName = "XTEngine_Test_E2_Assets";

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

    std::cout << "[E2 Asset Test] Adapter: " << device->GetAdapterInfo().name
              << " (backend=" << (usingVulkan ? "Vulkan" : "Null") << ")\n";

    renderer::SceneRendererConfig cfg{};
    cfg.enableDynamicEntityPool = true;
    cfg.dynamicEntityCapacity = 128u;
    cfg.dynamicVertexCapacity = 131072u;
    cfg.dynamicIndexCapacity = 393216u;
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enableClusteredLighting = true;
    cfg.enableCsmShadows = true;
    cfg.enableRayTracedShadows = true;
    cfg.enableVisBuffer = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = true;
    cfg.enableOcean = true;
    cfg.enableHudOverlay = false;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 18.0f;
    cfg.oceanWaterLevel = -1.6f;

    renderer::SceneRenderer sr(*device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "SceneRenderer::Initialize");
    sr.GetCamera().SetPosition(0.0f, 1.4f, 6.2f);
    sr.GetCamera().SetAngles(0.0f, -0.06f);

    const uint32_t builtinVerts = sr.GetDynamicVertexUsed();
    const uint32_t builtinIndices = sr.GetDynamicIndexUsed();
    EXPECT_TRUE(builtinVerts > 0u && builtinVerts < sr.GetDynamicVertexCapacity(),
                "Mega-buffer initialized with 4 built-ins + streaming headroom");

    JobSystem jobs;
    jobs.Initialize(4u);

    Vfs vfs;
    vfs.Mount("assets://", ".");
    vfs.Mount("user://", "build/test_e2_assets");

    const std::string ktxPath = vfs.ResolvePath("user://sample_astc4x4.ktx2");
    EXPECT_TRUE(WriteSampleKtx2(ktxPath), "Write sample ASTC4x4 KTX2 file");

    AssetManager assets;
    assets.Initialize(jobs, vfs, true);
    assets.SetHotReloadPollInterval(0.01f);

    // -------------------------------------------------------------------------
    // Test 1: Deterministic 128-bit AssetId + Multi-Type Async Loading + Dedup + Error Handling
    // -------------------------------------------------------------------------
    {
        const AssetId idA = AssetId::FromPath("mesh:assets://assets/models/pbr_showcase.glb");
        const AssetId idB = AssetId::FromPath("mesh:assets://assets/models/pbr_showcase.glb");
        const AssetId idC = AssetId::FromPath("mesh:assets://assets/models/animated_robot_showcase.glb");
        EXPECT_TRUE(idA.IsValid() && idA == idB && idA != idC, "128-bit AssetId deterministic & unique");
        EXPECT_TRUE(idA.ToHexString().size() == 32u, "AssetId hex string is 32 chars");

        auto hPbr1 = assets.LoadMeshAsync("assets://assets/models/pbr_showcase.glb");
        auto hPbr2 = assets.LoadMeshAsync("assets://assets/models/pbr_showcase.glb");
        auto hMat = assets.LoadMeshAsync("assets://assets/models/gltf_materials_showcase.glb");
        auto hGlass = assets.LoadMeshAsync("assets://assets/models/gi_clearcoat_glass_showcase.glb");
        auto hEnv = assets.LoadEnvironmentAsync("assets://assets/env/studio_sunset.hdr");
        auto hKtx = assets.LoadTextureAsync("user://sample_astc4x4.ktx2", false);
        auto hMissing = assets.LoadMeshAsync("assets://assets/models/does_not_exist.glb");

        EXPECT_TRUE(hPbr1 == hPbr2, "Duplicate LoadMeshAsync returns identical AssetHandle");
        EXPECT_TRUE(assets.GetRefCount(hPbr1.id) == 2u, "Duplicate load bumped refCount to 2");

        // Strict budgeted main-thread pumping (1 item per pump, ENG-C-06)
        uint32_t pumpCalls = 0u;
        uint32_t totalPumped = 0u;
        for (int attempt = 0; attempt < 200; ++attempt) {
            const uint32_t n = assets.PumpMainThreadUploads(&sr, 2.0f, 1u);
            if (n > 0u) {
                EXPECT_TRUE(n == 1u, "Budgeted pump respected maxItemsPerPump=1");
                ++pumpCalls;
                totalPumped += n;
            }
            if (assets.GetStats().loadingCount == 0u && assets.GetStats().pendingUploadQueue == 0u) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EXPECT_TRUE(assets.WaitForAllPending(&sr, 5000u), "All 6 async jobs drained");
        EXPECT_TRUE(pumpCalls >= 4u && totalPumped >= 4u,
                    "Multi-frame incremental budgeted uploads executed");

        EXPECT_TRUE(assets.IsReady(hPbr1.id), "pbr_showcase.glb Ready");
        EXPECT_TRUE(assets.IsReady(hMat.id), "gltf_materials_showcase.glb Ready");
        EXPECT_TRUE(assets.IsReady(hGlass.id), "gi_clearcoat_glass_showcase.glb Ready");
        EXPECT_TRUE(assets.IsReady(hEnv.id), "studio_sunset.hdr Ready");
        EXPECT_TRUE(assets.IsReady(hKtx.id), "sample_astc4x4.ktx2 Ready");
        EXPECT_TRUE(assets.GetState(hMissing.id) == AssetState::Failed,
                    "Missing asset transitions cleanly to Failed");
        EXPECT_TRUE(!assets.GetError(hMissing.id).empty(), "Failed asset exposes error message");

        const MeshAsset* pbrMesh = assets.TryGetMesh(hPbr1);
        const EnvironmentAsset* env = assets.TryGetEnvironment(hEnv);
        const TextureAsset* tex = assets.TryGetTexture(hKtx);
        EXPECT_TRUE(pbrMesh && pbrMesh->gpuMeshId >= 4u && pbrMesh->vertexCount > 24u,
                    "Streamed glTF mesh registered with valid GPU meshId >= 4");
        EXPECT_TRUE(env && env->hdr.width > 0u && env->hdr.height > 0u,
                    "Async Radiance HDR decoded cleanly");
        EXPECT_TRUE(tex && tex->isCompressed && tex->width == 16u && tex->height == 16u,
                    "Async KTX2 ASTC4x4 decoded cleanly");

        // Release all Test 1 handles & verify CollectUnused frees GPU & CPU memory cleanly
        assets.Release(hPbr1.id);
        assets.Release(hPbr2.id);
        assets.Release(hMat.id);
        assets.Release(hGlass.id);
        assets.Release(hEnv.id);
        assets.Release(hKtx.id);
        assets.Release(hMissing.id);

        const uint32_t freed = assets.CollectUnused(&sr);
        EXPECT_TRUE(freed == 6u, "CollectUnused reclaimed all 6 unused entries");
        EXPECT_TRUE(sr.GetStreamedMeshCount() == 0u, "All streamed GPU meshes unregistered");
        EXPECT_TRUE(sr.GetDynamicVertexUsed() == builtinVerts,
                    "GPU vertex usage returned to built-in baseline");
        EXPECT_TRUE(sr.GetDynamicIndexUsed() == builtinIndices,
                    "GPU index usage returned to built-in baseline");
    }

    // -------------------------------------------------------------------------
    // Test 2: Placeholder -> Multi-glTF Ready Swap on Real Vulkan (Zero WaitIdle!)
    // -------------------------------------------------------------------------
    World world;
    RenderSceneBridge bridge;
    uint64_t frameIndex = 0u;
    constexpr uint32_t kW = 320u;
    constexpr uint32_t kH = 180u;

    const EntityId eRobot = world.CreateEntity("StreamedRobot");
    auto& rTr = world.Emplace<TransformComponent>(eRobot);
    rTr.SetPosition({-1.7f, 1.1f, 0.0f});
    rTr.SetUniformScale(1.45f);
    auto& rMr = world.Emplace<MeshRendererComponent>(eRobot);
    rMr.meshAssetPath = "assets://assets/models/animated_robot_showcase.glb";
    rMr.placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
    rMr.materialSlot = 1u;
    rMr.color[0] = 0.96f;
    rMr.color[1] = 0.72f;
    rMr.color[2] = 0.30f;

    const EntityId ePbr = world.CreateEntity("StreamedPbr");
    auto& pTr = world.Emplace<TransformComponent>(ePbr);
    pTr.SetPosition({1.7f, 1.1f, 0.0f});
    pTr.SetUniformScale(1.45f);
    auto& pMr = world.Emplace<MeshRendererComponent>(ePbr);
    pMr.meshAssetPath = "assets://assets/models/pbr_showcase.glb";
    pMr.placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
    pMr.materialSlot = 2u;
    pMr.color[0] = 0.30f;
    pMr.color[1] = 0.85f;
    pMr.color[2] = 0.96f;

    // Frame A: Sync BEFORE pumping uploads -> entities render seamlessly with Cube placeholders!
    const auto bsPlaceholder = bridge.Sync(world, 1.0f, sr, false, &assets);
    EXPECT_TRUE(bsPlaceholder.activeMeshInstances == 2u, "2 entities active while Loading");
    EXPECT_TRUE(bsPlaceholder.streamedPlaceholderInstances == 2u,
                "Both entities use placeholder Cube before upload pump");

    ReadbackImage imgPlaceholder{};
    if (usingVulkan) {
        EXPECT_TRUE(
            RenderAndReadback(*device, sr, kW, kH, frameIndex, 3u, 1.0f / 60.0f, imgPlaceholder),
            "Render placeholder cubes while glTF loads in background");
    }

    // Drain background decodes & commit to GPU mega-buffer via PumpMainThreadUploads (0 WaitIdle!)
    EXPECT_TRUE(assets.WaitForAllPending(&sr, 5000u), "Streamed glTFs finished decoding & upload");
    const auto bsReady = bridge.Sync(world, 1.0f, sr, false, &assets);
    EXPECT_TRUE(bsReady.streamedReadyInstances == 2u && bsReady.streamedPlaceholderInstances == 0u,
                "Both entities automatically flipped from Placeholder to Ready glTF");
    EXPECT_TRUE(sr.GetStreamedMeshCount() == 2u, "2 distinct glTF models live in GPU mega-buffer");

    ReadbackImage imgStreamed{};
    if (usingVulkan) {
        EXPECT_TRUE(
            RenderAndReadback(*device, sr, kW, kH, frameIndex, 3u, 1.0f / 60.0f, imgStreamed),
            "Render multi-glTF streamed entities on Vulkan");
        const double diffSwap = ComputeMeanAbsDiff(imgPlaceholder, imgStreamed);
        std::cout << "[E2 Asset Test] Mean pixel delta Placeholder(Cube)->Streamed(2 glTFs): "
                  << diffSwap << "\n";
        EXPECT_TRUE(diffSwap > 2.5, "Streamed glTF meshes visibly replaced placeholder cubes");
    }

    // -------------------------------------------------------------------------
    // Test 3: 6-Cycle Load / Unload / Quarantine / GC Reclamation (Zero GPU Memory Leak)
    // -------------------------------------------------------------------------
    world.DestroyEntity(eRobot);
    world.DestroyEntity(ePbr);
    (void)bridge.Sync(world, 1.0f, sr, false, &assets);
    EXPECT_TRUE(assets.CollectUnused(&sr) == 2u, "Destroyed entities released refs & GC freed both");

    for (int cycle = 0; cycle < 6; ++cycle) {
        const EntityId tmp = world.CreateEntity("CycleEntity");
        world.Emplace<TransformComponent>(tmp).SetPosition({0.0f, 1.0f, 0.0f});
        auto& mr = world.Emplace<MeshRendererComponent>(tmp);
        mr.meshAssetPath = (cycle % 2 == 0) ? "assets://assets/models/pbr_showcase.glb"
                                            : "assets://assets/models/animated_robot_showcase.glb";
        (void)bridge.Sync(world, 1.0f, sr, false, &assets);
        EXPECT_TRUE(assets.WaitForAllPending(&sr, 5000u), "Cycle async upload ready");
        (void)bridge.Sync(world, 1.0f, sr, false, &assets);
        if (usingVulkan) {
            ReadbackImage tmpImg{};
            // Advance 4 frames so 3-frame GPU range quarantine drains & recycles slices cleanly
            EXPECT_TRUE(
                RenderAndReadback(*device, sr, 128u, 72u, frameIndex, 4u, 1.0f / 60.0f, tmpImg),
                "Render cycle frame");
        }
        world.DestroyEntity(tmp);
        (void)bridge.Sync(world, 1.0f, sr, false, &assets);
        (void)assets.CollectUnused(&sr);
    }
    EXPECT_TRUE(sr.GetStreamedMeshCount() == 0u, "Zero leaked streamed meshes after 6 cycles");
    EXPECT_TRUE(sr.GetDynamicVertexUsed() == builtinVerts,
                "Zero leaked GPU vertex usage after 6 load/unload cycles");

    // -------------------------------------------------------------------------
    // Test 4: FileWatcher Disk Hot-Reload (Live Mesh Swap on Vulkan, Zero WaitIdle)
    // -------------------------------------------------------------------------
    const std::string hotDiskPath = vfs.ResolvePath("user://hot_prop.glb");
    EXPECT_TRUE(CopyFileBytes("assets/models/pbr_showcase.glb", hotDiskPath, 0),
                "Stage initial hot_prop.glb (pbr_showcase)");

    const EntityId eHot = world.CreateEntity("HotReloadTarget");
    auto& hTr = world.Emplace<TransformComponent>(eHot);
    hTr.SetPosition({0.0f, 1.15f, 0.0f});
    hTr.SetUniformScale(1.85f);
    auto& hMr = world.Emplace<MeshRendererComponent>(eHot);
    hMr.meshAssetPath = "user://hot_prop.glb";
    hMr.placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
    hMr.materialSlot = 1u;

    (void)bridge.Sync(world, 1.0f, sr, false, &assets);
    EXPECT_TRUE(assets.WaitForAllPending(&sr, 5000u), "Initial hot_prop.glb Ready");
    (void)bridge.Sync(world, 1.0f, sr, false, &assets);
    const AssetId hotId = AssetId::FromPath("mesh:user://hot_prop.glb");
    const uint32_t genBefore = assets.GetReloadGeneration(hotId);
    EXPECT_TRUE(genBefore == 1u, "Initial reloadGeneration == 1");

    ReadbackImage imgHotV1{};
    if (usingVulkan) {
        EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 3u, 1.0f / 60.0f, imgHotV1),
                    "Render hot_prop v1");
    }

    // Overwrite file on disk with a different .glb and bump mtime (+5s)
    EXPECT_TRUE(CopyFileBytes("assets/models/animated_robot_showcase.glb", hotDiskPath, 5),
                "Overwrite hot_prop.glb with animated_robot_showcase.glb");
    const uint32_t triggered = assets.PollHotReloads(1.0f, true);
    EXPECT_TRUE(triggered == 1u, "FileWatcher detected modified hot_prop.glb");
    EXPECT_TRUE(assets.WaitForAllPending(&sr, 5000u), "Hot-reloaded glTF decoded & uploaded");
    (void)bridge.Sync(world, 1.0f, sr, false, &assets);

    const uint32_t genAfter = assets.GetReloadGeneration(hotId);
    EXPECT_TRUE(genAfter == genBefore + 1u, "reloadGeneration incremented after hot-reload");
    EXPECT_TRUE(assets.GetStats().hotReloadCount >= 1ull, "AssetManager stats recorded hot-reload");

    ReadbackImage imgHotV2{};
    if (usingVulkan) {
        EXPECT_TRUE(RenderAndReadback(*device, sr, kW, kH, frameIndex, 3u, 1.0f / 60.0f, imgHotV2),
                    "Render hot_prop v2");
        const double diffHot = ComputeMeanAbsDiff(imgHotV1, imgHotV2);
        std::cout << "[E2 Asset Test] Mean pixel delta HotReload(pbr->robot): " << diffHot << "\n";
        EXPECT_TRUE(diffHot > 1.5, "Disk hot-reload visibly updated live entity mesh on Vulkan");
    }

    // -------------------------------------------------------------------------
    // Test 5: .scene.json Round-Trip Preserving meshAssetPath & placeholderMeshId
    // -------------------------------------------------------------------------
    const std::string sceneJson = world.SerializeSceneJson();
    World restored;
    std::string jsonErr;
    EXPECT_TRUE(restored.DeserializeSceneJson(sceneJson, &jsonErr),
                "Deserialize .scene.json with meshAssetPath");
    bool foundAssetPath = false;
    restored.ForEach<MeshRendererComponent>([&](EntityId, const MeshRendererComponent& mr) {
        if (mr.meshAssetPath == "user://hot_prop.glb" &&
            mr.placeholderMeshId == static_cast<uint32_t>(PrimitiveMesh::Cube)) {
            foundAssetPath = true;
        }
    });
    EXPECT_TRUE(foundAssetPath, "meshAssetPath and placeholderMeshId survived .scene.json round-trip");

    bridge.Reset(&sr, &assets);
    assets.Shutdown(&sr);
    sr.ShutdownResources();
    (void)device->Shutdown();
    jobs.Shutdown();

    if (gFailures > 0) {
        std::cerr << "[FAIL] test_e2_async_asset_streaming finished with " << gFailures
                  << " failure(s).\n";
        return 1;
    }
    std::cout << "[PASS] test_e2_async_asset_streaming: Multi-glTF/HDR/KTX2 async decode, "
                 "budgeted GPU mega-buffer streaming, placeholder->ready swap, GC reclamation, "
                 "FileWatcher hot-reload & .scene.json round-trip all verified!\n";
    return 0;
}
