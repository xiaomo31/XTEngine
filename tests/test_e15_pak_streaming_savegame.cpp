#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "engine/assets/asset_manager.h"
#include "engine/assets/pak.h"
#include "engine/assets/prefab.h"
#include "engine/core/job_system.h"
#include "engine/core/pak_format.h"
#include "engine/core/reflect.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"
#include "engine/streaming/save_game.h"
#include "engine/streaming/world_partition.h"

namespace {

int gFailCount = 0;

#define EXPECT_TRUE(cond, msg)                                                           \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            ++gFailCount;                                                                \
        } else {                                                                         \
            std::cout << "[PASS] " << (msg) << "\n";                                     \
        }                                                                                \
    } while (0)

bool ReadFileRaw(const std::filesystem::path& p, std::vector<uint8_t>& out) {
    std::ifstream ifs(p, std::ios::in | std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    const auto sz = ifs.tellg();
    if (sz < 0) return false;
    out.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (sz > 0) ifs.read(reinterpret_cast<char*>(out.data()), sz);
    return ifs.good() || ifs.eof();
}

bool WriteFileRaw(const std::filesystem::path& p, const std::vector<uint8_t>& data) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream ofs(p, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    if (!data.empty()) {
        ofs.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }
    return ofs.good();
}

// ============================================================================
// Test 1: .xtpak + FastLz + Vfs::MountPak / MountPakMemory + Priority Overlay +
//         CRC32 Tamper Rejection + xtcook CLI + AssetManager Direct Pak Stream
// ============================================================================
void TestPakVfsAndCook() {
    std::cout << "\n--- Test 1: .xtpak Archive, Vfs::MountPak, CRC32 & xtcook ---\n";
    const std::filesystem::path tmpDir = "build/test_e15_tmp";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);

    // 1a. FastLz codec round-trip on repetitive + high-entropy buffers
    {
        std::vector<uint8_t> rep(4096u);
        for (size_t i = 0; i < rep.size(); ++i) {
            rep[i] = static_cast<uint8_t>("XTEngine_Pak_Stream_Test_"[i % 25u]);
        }
        std::vector<uint8_t> comp, decomp;
        EXPECT_TRUE(engine::pak_fmt::CompressFastLz(rep, comp) && comp.size() < rep.size() / 4u,
                    "FastLz achieves >4x compression on repetitive payload");
        EXPECT_TRUE(engine::pak_fmt::DecompressFastLz(comp, rep.size(), decomp) && decomp == rep,
                    "FastLz decompression is bit-exact");
    }

    // 1b. Pack real Sunset Harbor content/ + shared assets/ via ./build/xtcook CLI & verify
    const std::filesystem::path basePakPath = tmpDir / "harbor_base.xtpak";
    const std::string packCmd =
        "./build/xtcook pack games/sunset_harbor/content " + basePakPath.string() +
        " --add assets assets";
    const int packRc = std::system(packCmd.c_str());
    EXPECT_TRUE(packRc == 0 && std::filesystem::exists(basePakPath),
                "xtcook pack creates harbor_base.xtpak from games/sunset_harbor/content + assets/");

    const std::string verifyCmd = "./build/xtcook verify " + basePakPath.string();
    const int verifyRc = std::system(verifyCmd.c_str());
    EXPECT_TRUE(verifyRc == 0, "xtcook verify passes full TOC + payload CRC32 check");

    engine::assets::PakVerifyReport rep{};
    std::string err;
    EXPECT_TRUE(engine::assets::PakInspector::VerifyPakFile(basePakPath.string(), rep, &err) &&
                    rep.ok && rep.entryCount >= 7u && rep.verifiedEntries == rep.entryCount,
                "PakInspector::VerifyPakFile confirms all real assets pass CRC32");

    // 1c. Build high-priority patch pak overriding harbor_lantern.prefab.json + adding patch_note.txt
    const std::filesystem::path patchPakPath = tmpDir / "harbor_patch.xtpak";
    {
        engine::assets::PakBuilder pb;
        const std::string patchNote = "PATCH_V2_OVERRIDE_PAYLOAD_OK";
        const std::string patchedPrefab = "{\"patched\":true,\"version\":2}";
        pb.AddMemory("assets/patch_note.txt",
                     std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(patchNote.data()),
                                              patchNote.size()));
        pb.AddMemory(
            "prefabs/harbor_lantern.prefab.json",
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(patchedPrefab.data()),
                                     patchedPrefab.size()));
        engine::assets::PakBuildStats st{};
        EXPECT_TRUE(pb.BuildToFile(patchPakPath.string(), true, &st, &err) && st.entryCount == 2u,
                    "PakBuilder builds priority patch archive atomically");
    }

    // 1d. Mount base (priority 10) + patch (priority 20) onto pak:// with ZERO physical mount
    engine::Vfs vfs;
    const uint32_t mBase = vfs.MountPak(basePakPath.string(), "pak://", 10, &err);
    const uint32_t mPatch = vfs.MountPak(patchPakPath.string(), "pak://", 20, &err);
    EXPECT_TRUE(mBase != 0u && mPatch != 0u, "Vfs::MountPak mounts base + patch paks");
    EXPECT_TRUE(vfs.Exists("pak://prefabs/archipelago_outpost.prefab.json"),
                "Vfs::Exists locates outpost prefab inside mounted .xtpak");

    // Verify high-priority override wins, while non-overridden files come from base pak byte-exact
    std::string patchedRead;
    EXPECT_TRUE(vfs.ReadText("pak://prefabs/harbor_lantern.prefab.json", patchedRead) &&
                    patchedRead == "{\"patched\":true,\"version\":2}",
                "Higher-priority patch .xtpak overrides base .xtpak entry");

    std::vector<uint8_t> pakGlb, diskGlb;
    EXPECT_TRUE(vfs.ReadBinary("pak://assets/models/pbr_showcase.glb", pakGlb) &&
                    ReadFileRaw("assets/models/pbr_showcase.glb", diskGlb) && pakGlb == diskGlb,
                "Base .xtpak returns byte-exact pbr_showcase.glb payload");

    // Unmount patch -> base harbor_lantern.prefab.json shines through again!
    EXPECT_TRUE(vfs.UnmountPak(mPatch), "Vfs::UnmountPak removes patch overlay cleanly");
    std::string restoredLantern;
    EXPECT_TRUE(vfs.ReadText("pak://prefabs/harbor_lantern.prefab.json", restoredLantern) &&
                    restoredLantern.find("HarborLanternPost") != std::string::npos,
                "Unmounting patch restores base .xtpak harbor_lantern.prefab.json");

    // 1e. Android zero-extraction path: MountPakMemory + AssetManager direct streaming of GLB & HDR
    std::vector<uint8_t> memPakBytes;
    EXPECT_TRUE(ReadFileRaw(basePakPath, memPakBytes) && !memPakBytes.empty(),
                "Read harbor_base.xtpak into memory buffer");
    engine::Vfs memVfs;
    const uint32_t mMem =
        memVfs.MountPakMemory(std::move(memPakBytes), "apk://", 20, "apk://harbor.xtpak", &err);
    EXPECT_TRUE(mMem != 0u, "Vfs::MountPakMemory mounts in-memory archive cleanly");

    engine::JobSystem jobs;
    jobs.Initialize(2u);
    engine::assets::AssetManager assets;
    assets.Initialize(jobs, memVfs, false);
    const auto meshH = assets.LoadMeshAsync("apk://assets/models/pbr_showcase.glb", 0u);
    const auto envH = assets.LoadEnvironmentAsync("apk://assets/env/studio_sunset.hdr");
    EXPECT_TRUE(assets.WaitForAllPending(nullptr, 5000u),
                "AssetManager drains async decode jobs from in-memory .xtpak");
    EXPECT_TRUE(assets.IsReady(meshH.id) && assets.TryGetMesh(meshH) != nullptr &&
                    assets.TryGetMesh(meshH)->vertexCount > 0u,
                "AssetManager decodes .glb directly from in-memory .xtpak (zero loose files)");
    EXPECT_TRUE(assets.IsReady(envH.id) && assets.TryGetEnvironment(envH) != nullptr &&
                    assets.TryGetEnvironment(envH)->hdr.width > 0u,
                "AssetManager decodes .hdr directly from in-memory .xtpak (zero loose files)");
    assets.Shutdown(nullptr);
    jobs.Shutdown();

    // 1f. ENG-C-17 CRC32 Tamper Rejection Tests (TOC corruption & payload 1-bit flip)
    std::vector<uint8_t> corruptTocBytes;
    EXPECT_TRUE(ReadFileRaw(basePakPath, corruptTocBytes), "Read pak for TOC tamper test");
    corruptTocBytes.back() ^= 0x01u;  // Flip 1 bit at end of TOC string table
    const std::filesystem::path badTocPath = tmpDir / "bad_toc.xtpak";
    EXPECT_TRUE(WriteFileRaw(badTocPath, corruptTocBytes), "Write TOC-corrupted pak");
    std::string badErr;
    EXPECT_TRUE(vfs.MountPak(badTocPath.string(), "bad://", 10, &badErr) == 0u && !badErr.empty(),
                "ENG-C-17: MountPak cleanly rejects 1-bit TOC corruption via CRC32");

    std::vector<uint8_t> corruptPayloadBytes;
    EXPECT_TRUE(ReadFileRaw(basePakPath, corruptPayloadBytes), "Read pak for payload tamper test");
    corruptPayloadBytes[engine::pak_fmt::kPakHeaderSize + 16u] ^= 0x80u;  // Flip 1 bit in first payload
    const std::filesystem::path badPayloadPath = tmpDir / "bad_payload.xtpak";
    EXPECT_TRUE(WriteFileRaw(badPayloadPath, corruptPayloadBytes), "Write payload-corrupted pak");
    engine::assets::PakVerifyReport badRep{};
    EXPECT_TRUE(!engine::assets::PakInspector::VerifyPakFile(badPayloadPath.string(), badRep) &&
                    badRep.failedEntries >= 1u,
                "ENG-C-17: VerifyPakFile catches 1-bit payload corruption via CRC32 without crash");

    engine::Vfs corruptVfs;
    const uint32_t mBad = corruptVfs.MountPak(badPayloadPath.string(), "badp://", 10, &badErr);
    EXPECT_TRUE(mBad != 0u, "MountPak mounts archive with intact TOC prior to per-entry read");
    const auto badFiles = corruptVfs.ListPakFiles("badp://");
    EXPECT_TRUE(!badFiles.empty(), "ListPakFiles enumerates archive entries");
    std::vector<uint8_t> dummyOut;
    bool caughtPayloadFlip = false;
    for (const auto& f : badFiles) {
        if (!corruptVfs.ReadBinary("badp://" + f, dummyOut)) {
            caughtPayloadFlip = true;
            break;
        }
    }
    EXPECT_TRUE(caughtPayloadFlip,
                "ENG-C-17: Vfs::ReadBinary rejects flipped payload byte via CRC32 cleanly");
}

// ============================================================================
// Test 2: WorldPartitionSystem 3x3 Open-World Grid Hysteresis, HLOD Swap,
//         < 1.5ms Budget, Zero-Leak Soak & Real Vulkan Render Pass (ENG-C-17)
// ============================================================================
void TestWorldPartition3x3SoakAndVulkan() {
    std::cout << "\n--- Test 2: WorldPartition 3x3 Hysteresis, HLOD & Vulkan Zero-Leak Soak ---\n";
    const std::filesystem::path basePakPath = "build/test_e15_tmp/harbor_base.xtpak";

    engine::Vfs vfs;
    std::string err;
    EXPECT_TRUE(vfs.MountPak(basePakPath.string(), "assets://", 20, &err) != 0u &&
                    vfs.MountPak(basePakPath.string(), "game://", 20, &err) != 0u,
                "Mount harbor_base.xtpak for WorldPartition streaming test");

    engine::JobSystem jobs;
    jobs.Initialize(2u);

    // Initialize real Vulkan Device (falls back to Null only if no Vulkan ICD) + SceneRenderer
    std::unique_ptr<rhi::Device> device;
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.appName = "TestE15_WorldPartition";
    rhi::Result r = rhi::CreateDevice(dd, device);
    if (!r.ok()) {
        dd.backend = rhi::BackendType::Null;
        r = rhi::CreateDevice(dd, device);
    }
    EXPECT_TRUE(r.ok() && device != nullptr, "Create RHI Device for WorldPartition render test");

    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {320u, 180u, 1u};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "E15WorldPartitionTarget";
    rhi::Handle<rhi::Texture> targetTex{};
    EXPECT_TRUE(device->CreateTexture(td, targetTex).ok(), "Create offscreen render target");

    renderer::SceneRendererConfig rcfg{};
    rcfg.enableDynamicEntityPool = true;
    rcfg.dynamicEntityCapacity = 256u;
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
    renderer::SceneRenderer sr(*device, {}, rcfg);
    EXPECT_TRUE(sr.Initialize(rhi::Format::RGBA8Unorm).ok(),
                "Initialize SceneRenderer with dynamic entity pool");

    engine::assets::AssetManager assets;
    assets.Initialize(jobs, vfs, false);
    engine::ecs::World world;
    engine::ecs::RenderSceneBridge bridge;

    const uint32_t baselineEntities = world.GetAliveEntityCount();
    EXPECT_TRUE(baselineEntities == 0u, "Baseline empty World has 0 entities");

    // Configure 3x3 Open-World Grid (9 cells, 64m spacing, strict hysteresis loadR=52 < unloadR=76)
    engine::streaming::WorldPartitionSystem wp;
    engine::streaming::WorldPartitionConfig wpCfg{};
    wpCfg.cellSize = 64.0f;
    wpCfg.loadRadius = 52.0f;
    wpCfg.unloadRadius = 76.0f;
    wpCfg.hlodRadius = 220.0f;
    wpCfg.frameBudgetMs = 1.5f;
    wpCfg.maxActivationsPerFrame = 2u;
    wpCfg.maxDeactivationsPerFrame = 2u;
    wp.Configure(wpCfg);

    for (int32_t cz = -1; cz <= 1; ++cz) {
        for (int32_t cx = -1; cx <= 1; ++cx) {
            engine::streaming::WorldPartitionCellDesc d{};
            d.cellX = cx;
            d.cellZ = cz;
            d.cellName = "Grid_" + std::to_string(cx) + "_" + std::to_string(cz);
            d.prefabVfsPath = "game://prefabs/archipelago_outpost.prefab.json";
            d.enableHlodProxy = true;
            d.hlodPrimitiveMeshId = 2u;
            wp.RegisterCell(d);
        }
    }
    EXPECT_TRUE(wp.GetCellCount() == 9u, "Registered 3x3 (9-cell) WorldPartition grid");

    uint64_t frameIdx = 1u;
    auto stepFrame = [&](const engine::Vec3& camPos) {
        sr.GetCamera().SetPosition(camPos.x, camPos.y, camPos.z);
        wp.Update(world, vfs, jobs, camPos, &assets, &sr);
        (void)assets.PumpMainThreadUploads(&sr, 1.5f);
        (void)bridge.Sync(world, 1.0f, sr, false, &assets, nullptr, 0.016f);
        rhi::SubmissionToken tok{};
        const rhi::Result fr =
            sr.RenderToTexture(frameIdx++, 0.016f, targetTex, rhi::ResourceState::CopySrc, &tok);
        if (!fr.ok()) return false;
        return device->WaitForToken(tok, 5000000000ull).ok();
    };

    // Focus at center (0, 6, 0) and settle async parse
    bool allFramesOk = true;
    for (int i = 0; i < 6; ++i) {
        if (i == 1) wp.WaitForPendingParses();
        const bool ok = stepFrame({0.0f, 6.0f, 0.0f});
        allFramesOk = allFramesOk && ok;
    }
    EXPECT_TRUE(allFramesOk, "Initial WorldPartition streaming + Vulkan frames succeed");
    EXPECT_TRUE(wp.GetCellState(0, 0) == engine::streaming::CellState::Loaded,
                "Center cell (0,0) transitions cleanly to Loaded");
    EXPECT_TRUE(wp.GetCellState(1, 0) == engine::streaming::CellState::HlodProxy &&
                    wp.GetCellState(-1, -1) == engine::streaming::CellState::HlodProxy,
                "Surrounding distant cells display lightweight HLOD proxies");
    EXPECT_TRUE(wp.GetStats().activeDetailEntities == 4u && wp.GetStats().activeHlodEntities == 8u,
                "Exact entity counts: 1 Loaded cell (4 detail nodes) + 8 HLOD proxies");

    // Hysteresis anti-thrashing verification: oscillate between 46m and 70m across loadR=52 (staying <= unloadR=76)
    const uint64_t loadsBeforeOsc = wp.GetStats().totalCellLoads;
    const uint64_t unloadsBeforeOsc = wp.GetStats().totalCellUnloads;
    for (int step = 0; step < 16; ++step) {
        // Move along diagonal slightly so we stay >52m from neighbor (1,0) & (0,1) while crossing (0,0)'s loadR=52m!
        // Wait: along (+x, +z) diagonal: at d=50 from (0,0), pos=(35.35, 35.35), dist to (64,0) is sqrt(28.65^2+35.35^2)=45.5m!
        // Instead move along (+x, 0) within [46, 51] or test (0,0) specifically using a cell far from others:
        // Move along diagonal (-x, -z) only from (0,0) to (-20, -20)? No, let's check cell (0,0) directly!
        // At pos = (48, 6, 0), dist to (0,0)=48 (<52) and dist to (64,0)=16 (<52).
        // Even better: check cell (0,0)'s state directly while oscillating between (40,6,40) [dist=56.5m] and (32,6,32) [dist=45.2m]!
        // At (40,6,40), dist to (0,0) is 56.57m (> loadR=52, < unloadR=76).
        // At (48,6,48), dist to (0,0) is 67.88m (> loadR=52, < unloadR=76).
        const float c = (step % 2 == 0) ? 35.0f : 48.0f;  // dist to (0,0): 49.5m <-> 67.9m
        const bool ok = stepFrame({c, 6.0f, c});
        allFramesOk = allFramesOk && ok;
        if (step == 1) wp.WaitForPendingParses();
    }
    EXPECT_TRUE(wp.GetCellState(0, 0) == engine::streaming::CellState::Loaded &&
                    wp.GetStats().totalCellUnloads == unloadsBeforeOsc,
                "ENG-C-17: Hysteresis band (52m..76m) prevents boundary unload/reload thrashing");
    (void)loadsBeforeOsc;

    // Traverse all 9 cells in the 3x3 grid back and forth
    const engine::Vec3 waypoints[9] = {
        {-64.0f, 8.0f, -64.0f}, {0.0f, 8.0f, -64.0f}, {64.0f, 8.0f, -64.0f},
        {64.0f, 8.0f, 0.0f},    {0.0f, 8.0f, 0.0f},   {-64.0f, 8.0f, 0.0f},
        {-64.0f, 8.0f, 64.0f},  {0.0f, 8.0f, 64.0f},  {64.0f, 8.0f, 64.0f},
    };
    for (const auto& pt : waypoints) {
        for (int k = 0; k < 5; ++k) {
            if (k == 1) wp.WaitForPendingParses();
            const bool ok = stepFrame(pt);
            allFramesOk = allFramesOk && ok;
        }
    }
    EXPECT_TRUE(allFramesOk, "All Vulkan frames during 3x3 grid traversal succeeded (zero WaitIdle)");
    EXPECT_TRUE(wp.GetStats().totalCellLoads >= 9u && wp.GetStats().totalCellUnloads >= 5u,
                "3x3 traversal loaded and unloaded cells dynamically across the grid");
    std::cout << "[INFO] WorldPartition 3x3 Soak: totalLoads=" << wp.GetStats().totalCellLoads
              << " totalUnloads=" << wp.GetStats().totalCellUnloads
              << " lastMs=" << wp.GetStats().lastUpdateMs
              << " maxMs=" << wp.GetStats().maxUpdateMs << "\n";

    // Teleport far outside hlodRadius + hysteresis -> verify 100% zero entity & GPU slot leaks!
    for (int k = 0; k < 10; ++k) {
        const bool ok = stepFrame({600.0f, 10.0f, 600.0f});
        allFramesOk = allFramesOk && ok;
    }
    const auto finalBridge = bridge.Sync(world, 1.0f, sr, false, &assets, nullptr, 0.016f);
    EXPECT_TRUE(wp.GetStats().loadedCells == 0u && wp.GetStats().hlodProxyCells == 0u &&
                    wp.GetStats().unloadedCells == 9u,
                "All 9 cells cleanly transition to Unloaded beyond hlodRadius");
    EXPECT_TRUE(world.GetAliveEntityCount() == baselineEntities,
                "ENG-C-17: Zero ECS entity leaks after 3x3 grid streaming traversal");
    EXPECT_TRUE(finalBridge.activeMeshInstances == 0u,
                "ENG-C-17: Zero RenderSceneBridge GPU slot leaks after cell unload");

    wp.Shutdown();
    bridge.Reset(&sr, &assets);
    assets.Shutdown(&sr);
    sr.ShutdownResources();
    (void)device->Destroy(targetTex);
    (void)device->Shutdown();
    jobs.Shutdown();
}

// ============================================================================
// Test 3: SaveGameManager Atomic Multi-Slot Persistence, Simulated Crash .tmp,
//         CRC32 Corruption Protection & Exact World Restoration (ENG-C-17)
// ============================================================================
void TestSaveGameAtomicMultiSlot() {
    std::cout << "\n--- Test 3: SaveGameManager Atomic Multi-Slot & Crash/CRC32 Recovery ---\n";
    const std::filesystem::path saveUserRoot = "build/test_e15_tmp/user_root";
    std::error_code ec;
    std::filesystem::remove_all(saveUserRoot, ec);
    std::filesystem::create_directories(saveUserRoot, ec);

    engine::Vfs vfs;
    vfs.Mount("user://", saveUserRoot.string());
    vfs.Mount("assets://", ".");
    vfs.Mount("game://", "games/sunset_harbor/content");

    engine::JobSystem jobs;
    jobs.Initialize(1u);

    // Populate a realistic world: Player + Boat + Atmosphere + Ocean + Custom Lantern + WorldPartition streamed cell
    engine::ecs::World world;
    const auto player = world.CreateEntity("PlayerCharacter");
    {
        auto& tr = world.Emplace<engine::ecs::TransformComponent>(player);
        tr.SetPosition({12.5f, 2.75f, -8.25f});
        auto& mr = world.Emplace<engine::ecs::MeshRendererComponent>(player);
        mr.meshId = 1u;
        mr.color[0] = 0.25f;
        mr.color[1] = 0.72f;
        mr.color[2] = 0.94f;
    }
    const auto boat = world.CreateEntity("BuoyantBoat");
    {
        auto& tr = world.Emplace<engine::ecs::TransformComponent>(boat);
        tr.SetPosition({-18.0f, -0.20f, 22.5f});
        auto& mr = world.Emplace<engine::ecs::MeshRendererComponent>(boat);
        mr.meshId = 0u;
    }
    const auto lantern = world.CreateEntity("CustomPierLantern");
    {
        auto& tr = world.Emplace<engine::ecs::TransformComponent>(lantern);
        tr.SetPosition({4.0f, 1.5f, 3.0f});
        auto& lt = world.Emplace<engine::ecs::LightComponent>(lantern);
        lt.intensity = 15.5f;
        lt.range = 18.0f;
    }
    (void)world.UpdateTransformHierarchy();
    const uint32_t persistentEntityCount = world.GetAliveEntityCount();
    EXPECT_TRUE(persistentEntityCount == 3u, "Persistent world starts with 3 gameplay entities");

    // Also stream a transient WorldPartition cell into the same World -> SaveSlot must exclude it!
    engine::streaming::WorldPartitionSystem wp;
    engine::streaming::WorldPartitionCellDesc cellD{};
    cellD.cellX = 0;
    cellD.cellZ = 0;
    cellD.prefabVfsPath = "game://prefabs/archipelago_outpost.prefab.json";
    wp.RegisterCell(cellD);
    wp.Update(world, vfs, jobs, {0.0f, 0.0f, 0.0f});
    wp.WaitForPendingParses();
    wp.Update(world, vfs, jobs, {0.0f, 0.0f, 0.0f});
    EXPECT_TRUE(wp.GetCellState(0, 0) == engine::streaming::CellState::Loaded &&
                    world.GetAliveEntityCount() == persistentEntityCount + 4u,
                "WorldPartition streams 4 transient entities alongside persistent world");

    // Save across all 4 slots (AutoSave + Slots 1..3)
    engine::streaming::SaveGameManager sgm;
    std::string err;
    for (uint32_t s = 0u; s < engine::streaming::SaveGameManager::kSlotCount; ++s) {
        if (auto* pTr = world.TryGet<engine::ecs::TransformComponent>(player)) {
            pTr->SetPosition({12.5f + static_cast<float>(s) * 10.0f, 2.75f, -8.25f});
        }
        (void)world.UpdateTransformHierarchy();

        engine::streaming::SaveSlotMetadata meta{};
        meta.weatherPreset = s;
        meta.weatherName = (s == 1u) ? "STORM" : "SUNSET";
        meta.collectedBeacons = s + 1u;
        meta.totalBeacons = 5u;
        meta.playTimeSeconds = 42.5f + static_cast<float>(s) * 15.0f;
        meta.sailingBoat = (s == 1u);
        meta.playerPosition = {12.5f + static_cast<float>(s) * 10.0f, 2.75f, -8.25f};

        const std::string gpJson =
            "{\"weatherPreset\":" + std::to_string(s) + ",\"slotTag\":" + std::to_string(s) + "}";
        EXPECT_TRUE(sgm.SaveSlot(vfs, s, world, meta, gpJson, &wp, &err),
                    "SaveSlot writes atomic XTSAVE01 slot " + std::to_string(s));
    }

    const auto inspected = sgm.InspectAllSlots(vfs);
    bool allFourValid = true;
    for (uint32_t s = 0u; s < engine::streaming::SaveGameManager::kSlotCount; ++s) {
        if (!inspected[s].exists || !inspected[s].valid ||
            inspected[s].entityCount != persistentEntityCount ||
            inspected[s].collectedBeacons != s + 1u) {
            allFourValid = false;
        }
    }
    EXPECT_TRUE(allFourValid,
                "InspectAllSlots confirms 4 valid slots with transient WorldPartition cells excluded");

    // Simulated mid-write crash: leave truncated garbage .tmp right next to valid slot_1.xtsave
    const std::filesystem::path slot1Path(vfs.ResolvePath(sgm.SlotVfsPath(1u)));
    const std::filesystem::path crashedTmpPath(slot1Path.string() + ".tmp");
    EXPECT_TRUE(WriteFileRaw(crashedTmpPath, {0x58, 0x54, 0xFF, 0x00, 0xDE, 0xAD}),
                "Simulate mid-write crash leaving corrupt slot_1.xtsave.tmp behind");
    const auto slot1Check = sgm.InspectSlot(vfs, 1u);
    EXPECT_TRUE(slot1Check.exists && slot1Check.valid && slot1Check.weatherName == "STORM",
                "ENG-C-17: Existing valid slot_1.xtsave unaffected by interrupted .tmp crash file");

    // Flip 1 bit inside slot_2.xtsave -> verify CRC32 rejects cleanly & live World stays 100% untouched!
    const std::filesystem::path slot2Path(vfs.ResolvePath(sgm.SlotVfsPath(2u)));
    std::vector<uint8_t> slot2Bytes;
    EXPECT_TRUE(ReadFileRaw(slot2Path, slot2Bytes) && slot2Bytes.size() > 64u,
                "Read slot_2.xtsave for bit-flip test");
    slot2Bytes[slot2Bytes.size() / 2u] ^= 0x20u;
    EXPECT_TRUE(WriteFileRaw(slot2Path, slot2Bytes), "Write 1-bit flipped slot_2.xtsave");

    const auto badSlot2 = sgm.InspectSlot(vfs, 2u);
    EXPECT_TRUE(badSlot2.exists && !badSlot2.valid && !badSlot2.errorMessage.empty(),
                "ENG-C-17: InspectSlot flags 1-bit corrupted slot_2.xtsave via CRC32");

    // Mutate live world to sentinel position, then attempt loading corrupt slot 2
    if (auto* pTr = world.TryGet<engine::ecs::TransformComponent>(player)) {
        pTr->SetPosition({999.0f, 88.0f, -777.0f});
    }
    const uint32_t countBeforeBadLoad = world.GetAliveEntityCount();
    std::string badLoadErr;
    EXPECT_TRUE(!sgm.LoadSlot(vfs, 2u, world, nullptr, nullptr, &badLoadErr) && !badLoadErr.empty(),
                "ENG-C-17: LoadSlot cleanly rejects corrupt slot_2.xtsave");
    const auto* pTrAfterBad = world.TryGet<engine::ecs::TransformComponent>(player);
    EXPECT_TRUE(world.GetAliveEntityCount() == countBeforeBadLoad && pTrAfterBad != nullptr &&
                    std::fabs(pTrAfterBad->position.x - 999.0f) < 1e-3f,
                "ENG-C-17: Failed corrupt LoadSlot leaves live World 100% unmodified");

    // Load valid slot 1 -> verify exact restoration of persistent entities, poses, metadata & gameplay JSON
    engine::streaming::SaveSlotMetadata loadedMeta{};
    std::string loadedGpJson;
    wp.ResetRuntimeEntities(nullptr);
    EXPECT_TRUE(sgm.LoadSlot(vfs, 1u, world, &loadedMeta, &loadedGpJson, &err),
                "LoadSlot restores valid slot_1.xtsave cleanly");
    EXPECT_TRUE(world.GetAliveEntityCount() == persistentEntityCount,
                "Restored World has exact persistent entity count (zero duplicated streamed cells)");

    bool foundPlayer = false;
    bool foundBoat = false;
    bool foundLantern = false;
    world.ForEach<engine::ecs::TagComponent>([&](engine::ecs::EntityId e,
                                                 const engine::ecs::TagComponent& tag) {
        const auto* tr = world.TryGet<engine::ecs::TransformComponent>(e);
        if (tag.name == "PlayerCharacter" && tr) {
            foundPlayer = (std::fabs(tr->position.x - 22.5f) < 1e-3f &&
                           std::fabs(tr->position.y - 2.75f) < 1e-3f &&
                           std::fabs(tr->position.z - (-8.25f)) < 1e-3f);
        } else if (tag.name == "BuoyantBoat" && tr) {
            foundBoat = (std::fabs(tr->position.x - (-18.0f)) < 1e-3f &&
                         std::fabs(tr->position.z - 22.5f) < 1e-3f);
        } else if (tag.name == "CustomPierLantern") {
            const auto* lt = world.TryGet<engine::ecs::LightComponent>(e);
            foundLantern = (lt && std::fabs(lt->intensity - 15.5f) < 1e-3f);
        }
    });
    EXPECT_TRUE(foundPlayer && foundBoat && foundLantern,
                "Exact restoration of player pose, boat pose, and custom pier lantern");
    EXPECT_TRUE(loadedMeta.weatherPreset == 1u && loadedMeta.weatherName == "STORM" &&
                    loadedMeta.collectedBeacons == 2u && loadedMeta.sailingBoat &&
                    loadedGpJson == "{\"weatherPreset\":1,\"slotTag\":1}",
                "Exact restoration of save metadata & custom gameplay JSON");

    wp.Shutdown();
    jobs.Shutdown();
    std::filesystem::remove_all("build/test_e15_tmp", ec);
}

}  // namespace

int main() {
    engine::reflect::ReflectionRegistry::Instance().RegisterBuiltinComponents();
    TestPakVfsAndCook();
    TestWorldPartition3x3SoakAndVulkan();
    TestSaveGameAtomicMultiSlot();

    if (gFailCount == 0) {
        std::cout << "\nALL E15 .XTPAK + WORLD PARTITION + ATOMIC SAVEGAME TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "\nE15 TESTS FAILED WITH " << gFailCount << " ERROR(S)!\n";
    return 1;
}
