#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/audio/audio_engine.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"
#include "engine/rhi/platform/android_window_host.h"
#include "engine/runtime/mobile_polish.h"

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

renderer::SceneRendererConfig MakeE13RendererConfig(bool enableDrs) {
    renderer::SceneRendererConfig cfg{};
    cfg.instanceCount = 24u;
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableTaa = true;
    cfg.enableBloom = true;
    cfg.enableCsmShadows = true;
    cfg.enableGpuProfiler = true;
    cfg.showProfilerHud = false;
    cfg.enableHudOverlay = true;
    cfg.enableDynamicResolution = enableDrs;
    cfg.drsMinScale = 0.70f;
    cfg.drsTargetFrameMs = 12.6f;
    return cfg;
}

bool RenderFramesOffscreen(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t w, uint32_t h,
                           uint64_t& frameIndex, uint32_t count) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {w, h, 1u};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "E13OffscreenTarget";
    rhi::Handle<rhi::Texture> tex{};
    if (!device.CreateTexture(td, tex).ok()) return false;

    bool ok = true;
    for (uint32_t i = 0; i < count; ++i) {
        rhi::SubmissionToken tok{};
        const rhi::Result r =
            sr.RenderToTexture(frameIndex++, 0.0167f, tex, rhi::ResourceState::CopySrc, &tok);
        if (!r.ok() || !device.WaitForToken(tok, 5000000000ull).ok()) {
            ok = false;
            break;
        }
    }
    sr.DrainInFlightFrames();
    (void)device.Destroy(tex);
    return ok;
}

// 1. ENG-C-15: Vulkan PipelineCache Persistence, Warm-Hit Speedup & Corruption Self-Healing
void TestPipelineCachePersistenceAndSelfHealing() {
    using namespace engine;
    using namespace engine::runtime;
    std::cout << "[E13] 1/4 Verifying Vulkan PipelineCache Persistence & Corruption Self-Healing (ENG-C-15)...\n";

    const std::string tmpDir = "build/e13_pcache_test_tmp";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);

    Vfs vfs;
    vfs.Mount("user://", tmpDir);
    const std::string cachePath = "user://vk_pipeline_cache.bin";

    // 1a. Cold Start: no file on disk -> ColdMiss -> build real SceneRenderer pipelines -> SaveToVfs
    double coldMs = 0.0;
    size_t savedBytes = 0u;
    std::string adapterName;
    {
        rhi::DeviceDesc dd{};
        dd.backend = rhi::BackendType::Vulkan;
        std::unique_ptr<rhi::Device> dev;
        EXPECT_OK(rhi::CreateDevice(dd, dev), "CreateDevice(Vulkan) Cold");
        if (!dev) return;
        adapterName = dev->GetAdapterInfo().name;

        PipelineCacheReport rep{};
        EXPECT_TRUE(PipelineCacheStore::LoadFromVfs(*dev, vfs, cachePath, rep),
                    "Cold LoadFromVfs succeeded cleanly");
        EXPECT_TRUE(rep.state == PipelineCacheState::ColdMiss, "Cold start reports ColdMiss");

        const auto t0 = std::chrono::steady_clock::now();
        renderer::SceneRenderer sr(*dev, {}, MakeE13RendererConfig(false));
        EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Cold SceneRenderer::Initialize");
        coldMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        EXPECT_TRUE(PipelineCacheStore::SaveToVfs(*dev, vfs, cachePath, rep),
                    "SaveToVfs persisted VkPipelineCache blob");
        savedBytes = rep.savedBytes;
        EXPECT_TRUE(savedBytes > 32u, "Persisted VkPipelineCache blob has non-trivial payload");

        sr.ShutdownResources();
        (void)dev->WaitIdle();
    }

    // 1b. Warm Start: loads persisted user://vk_pipeline_cache.bin -> WarmHit!
    double warmMs = 0.0;
    {
        rhi::DeviceDesc dd{};
        dd.backend = rhi::BackendType::Vulkan;
        std::unique_ptr<rhi::Device> dev;
        EXPECT_OK(rhi::CreateDevice(dd, dev), "CreateDevice(Vulkan) Warm");
        if (!dev) return;

        PipelineCacheReport rep{};
        EXPECT_TRUE(PipelineCacheStore::LoadFromVfs(*dev, vfs, cachePath, rep),
                    "Warm LoadFromVfs succeeded");
        EXPECT_TRUE(rep.state == PipelineCacheState::WarmHit, "Warm start reports WarmHit");
        EXPECT_TRUE(rep.loadedBytes == savedBytes, "Warm loaded byte size matches persisted blob");

        const auto t0 = std::chrono::steady_clock::now();
        renderer::SceneRenderer sr(*dev, {}, MakeE13RendererConfig(false));
        EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Warm SceneRenderer::Initialize");
        warmMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        uint64_t fIdx = 1u;
        EXPECT_TRUE(RenderFramesOffscreen(*dev, sr, 480u, 270u, fIdx, 2u),
                    "Warm-cached SceneRenderer rendered cleanly");
        sr.ShutdownResources();
        (void)dev->WaitIdle();
    }

    std::cout << "  Device: " << adapterName << " | ColdInit=" << coldMs
              << " ms | WarmInit=" << warmMs << " ms | CacheSize=" << (savedBytes / 1024.0)
              << " KB\n";

    // 1c. ENG-C-15 Corruption Test #1: Bit-flipped payload (checksum mismatch) -> Silent Self-Heal
    {
        std::vector<uint8_t> corrupt;
        EXPECT_TRUE(vfs.ReadBinary(cachePath, corrupt) && corrupt.size() > 40u,
                    "Read valid cache blob for corruption injection");
        corrupt[corrupt.size() - 5u] ^= 0x5Au;
        EXPECT_TRUE(vfs.WriteBinary(cachePath, corrupt), "Wrote bit-flipped cache blob");

        rhi::DeviceDesc dd{};
        dd.backend = rhi::BackendType::Vulkan;
        std::unique_ptr<rhi::Device> dev;
        EXPECT_OK(rhi::CreateDevice(dd, dev), "CreateDevice(Vulkan) CorruptPayload");
        if (!dev) return;

        PipelineCacheReport rep{};
        EXPECT_TRUE(PipelineCacheStore::LoadFromVfs(*dev, vfs, cachePath, rep),
                    "Bit-flipped cache silently self-healed");
        EXPECT_TRUE(rep.state == PipelineCacheState::CorruptedSelfHealed,
                    "Detected checksum corruption and reported CorruptedSelfHealed");

        renderer::SceneRenderer sr(*dev, {}, MakeE13RendererConfig(false));
        EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm),
                  "SceneRenderer initialized cleanly after payload corruption");
        EXPECT_TRUE(PipelineCacheStore::SaveToVfs(*dev, vfs, cachePath, rep),
                    "Re-persisted fresh valid cache after self-heal");
        sr.ShutdownResources();
        (void)dev->WaitIdle();
    }

    // 1d. ENG-C-15 Corruption Test #2: Foreign GPU UUID / Vendor mismatch + Truncated blob
    {
        std::vector<uint8_t> foreign;
        EXPECT_TRUE(vfs.ReadBinary(cachePath, foreign) && foreign.size() > 36u,
                    "Read healed cache blob for UUID mismatch test");
        foreign[12] ^= 0xFFu;  // Flip vendorId byte inside VkCacheEnvelope
        EXPECT_TRUE(vfs.WriteBinary(cachePath, foreign), "Wrote foreign-GPU cache blob");

        rhi::DeviceDesc dd{};
        dd.backend = rhi::BackendType::Vulkan;
        std::unique_ptr<rhi::Device> dev;
        EXPECT_OK(rhi::CreateDevice(dd, dev), "CreateDevice(Vulkan) ForeignGpu");
        if (!dev) return;

        PipelineCacheReport rep{};
        EXPECT_TRUE(PipelineCacheStore::LoadFromVfs(*dev, vfs, cachePath, rep),
                    "Foreign-GPU cache silently self-healed");
        EXPECT_TRUE(rep.state == PipelineCacheState::CorruptedSelfHealed,
                    "Detected foreign vendorId/UUID mismatch cleanly");

        // Truncated 7-byte file test on a fresh device
        const std::array<uint8_t, 7> trunc = {0x43, 0x50, 0x4B, 0x56, 0x01, 0x00, 0xFF};
        EXPECT_TRUE(vfs.WriteBinary(cachePath, trunc), "Wrote truncated 7-byte cache blob");
        PipelineCacheReport truncRep{};
        EXPECT_TRUE(PipelineCacheStore::LoadFromVfs(*dev, vfs, cachePath, truncRep),
                    "Truncated cache silently self-healed");
        EXPECT_TRUE(truncRep.state == PipelineCacheState::CorruptedSelfHealed,
                    "Detected truncated cache cleanly");
        (void)dev->WaitIdle();
    }

    std::filesystem::remove_all(tmpDir, ec);
}

// 2. DRS Closed-Loop Adaptive Resolution Convergence & 60/90/120Hz Frame Pacer
void TestDrsConvergenceAndFramePacer() {
    using namespace engine::runtime;
    std::cout << "[E13] 2/4 Verifying M16/E13 DRS Closed-Loop Convergence & 60/90/120Hz FramePacer...\n";

    // 2a. FramePacer 60 -> 90 -> 120 -> 60 Hz cycle & DRS budget recommendation
    FramePacer pacer(60u);
    EXPECT_TRUE(pacer.GetTargetRefreshHz() == 60u &&
                    std::fabs(pacer.GetTargetFrameMs() - 16.667f) < 0.05f,
                "FramePacer 60Hz target = 16.67ms");
    const float bud60 = pacer.GetRecommendedDrsBudgetMs();
    EXPECT_TRUE(pacer.CycleRefreshHz() == 90u, "Cycle 60 -> 90Hz");
    const float bud90 = pacer.GetRecommendedDrsBudgetMs();
    EXPECT_TRUE(pacer.CycleRefreshHz() == 120u, "Cycle 90 -> 120Hz");
    const float bud120 = pacer.GetRecommendedDrsBudgetMs();
    EXPECT_TRUE(bud60 > bud90 && bud90 > bud120 && bud120 >= 4.5f,
                "Recommended DRS GPU budgets monotonically tighten for 60->90->120Hz");
    EXPECT_TRUE(pacer.CycleRefreshHz() == 60u, "Cycle 120 -> 60Hz wrap");

    for (int i = 0; i < 99; ++i) pacer.RecordFrameDurationMs(8.2f);
    pacer.RecordFrameDurationMs(14.8f);
    const auto fpStats = pacer.GetStats();
    EXPECT_TRUE(fpStats.totalFrames == 100u && fpStats.p99FrameMs >= 14.0f &&
                    fpStats.avgFps > 110.0f,
                "FramePacer P99 & average FPS telemetry accurate");

    // 2b. Real Vulkan DRS Closed-Loop Scale-Down & Scale-Up
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    std::unique_ptr<rhi::Device> dev;
    EXPECT_OK(rhi::CreateDevice(dd, dev), "CreateDevice(Vulkan) DRS");
    if (!dev) return;

    renderer::SceneRenderer sr(*dev, {}, MakeE13RendererConfig(true));
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "DRS SceneRenderer::Initialize");
    uint64_t fIdx = 1u;

    // Phase A: Tight GPU budget (0.10ms) -> DRS must scale DOWN cleanly from 1.0 toward 0.70!
    sr.SetDrsBudget(0.10f, 0.70f);
    EXPECT_TRUE(RenderFramesOffscreen(*dev, sr, 640u, 360u, fIdx, 12u),
                "Rendered 12 frames under tight DRS budget");
    const auto drsLow = sr.GetDrsTelemetry();
    std::cout << "  DRS Tight Budget (0.10ms): scale=" << drsLow.currentScale
              << " internal=" << drsLow.internalWidth << "x" << drsLow.internalHeight
              << " smoothedGpu=" << drsLow.lastSmoothedGpuMs
              << "ms adjusts=" << drsLow.scaleAdjustCount << "\n";
    if (sr.IsGpuProfilerActive() && drsLow.lastSmoothedGpuMs > 0.12f) {
        EXPECT_TRUE(drsLow.currentScale < 0.98f && drsLow.currentScale >= 0.70f &&
                        drsLow.internalWidth < 640u && drsLow.scaleAdjustCount > 0u,
                    "DRS smoothly scaled down internal resolution under tight budget");
    }

    // Phase B: Generous GPU budget (200.0ms) -> DRS must recover UP cleanly back toward 1.0!
    const float scaleBeforeRecovery = drsLow.currentScale;
    sr.SetDrsBudget(200.0f, 0.70f);
    EXPECT_TRUE(RenderFramesOffscreen(*dev, sr, 640u, 360u, fIdx, 18u),
                "Rendered 18 frames under generous DRS budget");
    const auto drsHigh = sr.GetDrsTelemetry();
    std::cout << "  DRS Generous Budget (200ms): scale=" << drsHigh.currentScale
              << " internal=" << drsHigh.internalWidth << "x" << drsHigh.internalHeight
              << " adjusts=" << drsHigh.scaleAdjustCount << "\n";
    if (sr.IsGpuProfilerActive() && scaleBeforeRecovery < 0.98f) {
        EXPECT_TRUE(drsHigh.currentScale > scaleBeforeRecovery && drsHigh.currentScale <= 1.0f,
                    "DRS smoothly recovered render scale back upward under generous budget");
    }

    sr.ShutdownResources();
    (void)dev->WaitIdle();
}

// 3. Two-Finger Pinch-to-Zoom Gesture, Immersive HUD Collapse State Machine & Tactile Haptics
void TestPinchHudCollapseAndHaptics() {
    using namespace engine::runtime;
    std::cout << "[E13] 3/4 Verifying Pinch-to-Zoom, HUD Collapse State Machine & Haptics...\n";

    // 3a. Two-finger spread (zoom in) & pinch (zoom out) + zero-jump finger lift
    PinchGestureRecognizer pinch;
    float camDist = 6.0f;
    pinch.OnPointerDown(1, 300.0f, 360.0f);
    EXPECT_TRUE(!pinch.IsPinching(), "Single finger is not pinching");
    EXPECT_TRUE(std::fabs(pinch.OnPointerMove(1, 320.0f, 360.0f)) < 1e-6f,
                "Single finger move produces zero pinch delta");

    pinch.OnPointerDown(2, 420.0f, 360.0f);  // Initial span = 100 px
    EXPECT_TRUE(pinch.IsPinching() && std::fabs(pinch.GetCurrentSpan() - 100.0f) < 0.5f,
                "Second finger initiates pinch with exact 100px span");

    // Spread fingers outward to 240 px -> positive delta -> zooms camera closer (< 6.0m)
    const float spreadDelta = pinch.OnPointerMove(2, 560.0f, 360.0f);
    EXPECT_TRUE(spreadDelta > 1.0f, "Two-finger spread yields positive zoom delta");
    camDist = PinchGestureRecognizer::ApplyZoomDelta(camDist, spreadDelta, 2.6f, 12.0f);
    EXPECT_TRUE(camDist < 5.5f && camDist >= 2.6f, "Spread zoomed camera closer within clamp");

    // Extreme spread clamps cleanly at minDist = 2.6m
    camDist = PinchGestureRecognizer::ApplyZoomDelta(camDist, 100.0f, 2.6f, 12.0f);
    EXPECT_TRUE(std::fabs(camDist - 2.6f) < 1e-4f, "Extreme spread clamped at minDist=2.6m");

    // Pinch inward clamps cleanly at maxDist = 12.0m
    camDist = PinchGestureRecognizer::ApplyZoomDelta(camDist, -100.0f, 2.6f, 12.0f);
    EXPECT_TRUE(std::fabs(camDist - 12.0f) < 1e-4f, "Extreme pinch clamped at maxDist=12.0m");

    // Lift finger 1 -> finger 2 promoted smoothly with zero residual pinch delta
    pinch.OnPointerUp(1);
    EXPECT_TRUE(!pinch.IsPinching(), "Lifting one finger exits pinch cleanly");
    EXPECT_TRUE(std::fabs(pinch.OnPointerMove(2, 590.0f, 360.0f)) < 1e-6f,
                "Zero phantom zoom jump after lifting one pinch finger");
    pinch.OnPointerUp(2);

    // 3b. Immersive HUD Collapse State Machine
    HudCollapseStateMachine hud;
    EXPECT_TRUE(!hud.IsImmersive() && hud.GetHudOpacity() > 0.99f, "HUD starts in Full mode");
    EXPECT_TRUE(hud.Toggle() == HudVisibilityMode::ImmersiveClean && hud.IsImmersive(),
                "One-tap toggle enters ImmersiveClean mode");
    for (int i = 0; i < 30; ++i) hud.Update(1.0f / 60.0f);
    EXPECT_TRUE(hud.GetHudOpacity() < 0.05f, "HUD opacity smoothly converges to 0 in Immersive mode");
    EXPECT_TRUE(hud.Toggle() == HudVisibilityMode::Full && !hud.IsImmersive(),
                "Second tap restores Full HUD mode");
    for (int i = 0; i < 30; ++i) hud.Update(1.0f / 60.0f);
    EXPECT_TRUE(hud.GetHudOpacity() > 0.95f && hud.GetToggleCount() == 2u,
                "HUD opacity smoothly converges back to 1.0");

    // 3c. Tactile Haptic Feedback Dispatch
    const uint64_t hBefore = GetTotalHapticCount();
    EXPECT_TRUE(TriggerHaptic(HapticPattern::LightTap), "LightTap haptic dispatched");
    EXPECT_TRUE(GetLastHapticDurationMs() == 12u, "LightTap duration == 12ms");
    EXPECT_TRUE(TriggerHaptic(HapticPattern::BeaconCollect), "BeaconCollect haptic dispatched");
    EXPECT_TRUE(GetLastHapticDurationMs() == 34u, "BeaconCollect duration == 34ms");
    EXPECT_TRUE(TriggerHaptic(HapticPattern::BoatBoard), "BoatBoard haptic dispatched");
    EXPECT_TRUE(GetLastHapticDurationMs() == 22u, "BoatBoard duration == 22ms");
    EXPECT_TRUE(GetTotalHapticCount() == hBefore + 3u, "All 3 haptic events recorded cleanly");
}

// 4. ENG-C-15: 5x Simulated Android Pause/Resume Surface Recreation + 3D Audio + Zero-Leak RSS Check
void TestAndroidPauseResumeZeroLeakStress() {
    using namespace engine;
    using namespace engine::audio;
    using namespace engine::runtime;
    std::cout << "[E13] 4/4 Verifying 5x Simulated Android Pause/Resume Surface & Audio Zero-Leak Stress...\n";

    const std::string tmpDir = "build/e13_resume_test_tmp";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);
    Vfs vfs;
    vfs.Mount("user://", tmpDir);

    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    std::unique_ptr<rhi::Device> dev;
    EXPECT_OK(rhi::CreateDevice(dd, dev), "CreateDevice(Vulkan) PauseResume");
    if (!dev) return;

    renderer::SceneRenderer sr(*dev, {}, MakeE13RendererConfig(true));
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "PauseResume SceneRenderer::Initialize");

    AudioEngine audio;
    AudioEngineConfig aCfg{};
    aCfg.sampleRate = 48000u;
    aCfg.backend = AudioBackendPreference::ForceNull;
    aCfg.registerBuiltinSoundBank = true;
    EXPECT_TRUE(audio.Initialize(aCfg), "AudioEngine initialized for pause/resume test");

    ecs::World world;
    const ecs::EntityId bell = world.CreateEntity("HarborBell");
    auto& src = world.Emplace<ecs::AudioSourceComponent>(bell);
    src.clipName = "OceanAmbience";
    src.looping = true;
    src.playOnStart = true;
    src.volume = 0.7f;
    world.UpdateTransformHierarchy();
    audio.SyncWorld(world, {0.0f, 1.5f, 3.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}, 0.0167f,
                    true);

    // Warm up 1 cycle before measuring RSS baseline so driver pools settle
    uint64_t fIdx = 1u;
    EXPECT_TRUE(RenderFramesOffscreen(*dev, sr, 640u, 360u, fIdx, 3u), "Initial warmup render");
    const uint64_t rssBaselineKb = ReadProcessRssKb();

    PipelineCacheReport cacheRep{};
    const std::array<std::pair<uint32_t, uint32_t>, 5> resumeSizes{{
        {640u, 360u},
        {800u, 450u},
        {540u, 304u},
        {720u, 405u},
        {640u, 360u},
    }};

    for (size_t cycle = 0; cycle < resumeSizes.size(); ++cycle) {
        // Simulate Android onPause -> DrainInFlightFrames + Save PipelineCache + Mute Audio
        sr.DrainInFlightFrames();
        EXPECT_TRUE(PipelineCacheStore::SaveToVfs(*dev, vfs, "user://vk_pipeline_cache.bin",
                                                  cacheRep),
                    "Saved PipelineCache on simulated Pause");
        audio.SetBusMuted(AudioBus::Master, true);
        EXPECT_TRUE(audio.GetStats().masterMuted, "Audio cleanly muted during background pause");

        // Simulate Android onResume + Surface Recreated at new extent -> Unmute Audio + Render!
        const auto [rw, rh] = resumeSizes[cycle];
        sr.OnResize(rw, rh);
        audio.SetBusMuted(AudioBus::Master, false);
        EXPECT_TRUE(!audio.GetStats().masterMuted, "Audio seamlessly unmuted on foreground resume");
        audio.SyncWorld(world, {0.0f, 1.5f, 3.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f},
                        0.0167f, true);
        EXPECT_TRUE(RenderFramesOffscreen(*dev, sr, rw, rh, fIdx, 3u),
                    "Rendered cleanly after simulated Android Surface recreation");
    }

    const uint64_t rssAfterKb = ReadProcessRssKb();
    const int64_t rssDeltaKb = static_cast<int64_t>(rssAfterKb) - static_cast<int64_t>(rssBaselineKb);
    std::cout << "  5x Pause/Resume Stress: cacheSaves=" << cacheRep.saveCount
              << " | RSS baseline=" << (rssBaselineKb / 1024.0) << " MB -> after="
              << (rssAfterKb / 1024.0) << " MB (delta=" << (rssDeltaKb / 1024.0) << " MB)\n";
    EXPECT_TRUE(cacheRep.saveCount == 5u, "PipelineCache persisted on every Pause cycle");
    // Allow modest driver pool resizing (< 48 MB across 5 resolution changes) while catching true leaks
    EXPECT_TRUE(rssDeltaKb < 48 * 1024, "Process RSS bounded across 5 Pause/Resume surface cycles");

    audio.Shutdown();
    sr.ShutdownResources();
    (void)dev->WaitIdle();
    std::filesystem::remove_all(tmpDir, ec);
}

}  // namespace

int main() {
    TestPipelineCachePersistenceAndSelfHealing();
    TestDrsConvergenceAndFramePacer();
    TestPinchHudCollapseAndHaptics();
    TestAndroidPauseResumeZeroLeakStress();

    if (gFailures > 0) {
        std::cerr << "\n=== E13 (T-16 / ENG-C-15) FAILED with " << gFailures << " error(s) ===\n";
        return 1;
    }
    std::cout << "\n=== E13 (T-16 / ENG-C-15) Android Mobile Polish, PipelineCache & DRS PASSED ===\n";
    return 0;
}
