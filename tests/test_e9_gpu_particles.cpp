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
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/renderer/scene_preset.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"
#include "engine/vfx/particle_system.h"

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

uint32_t CountBrightPixels(const ReadbackImage& img, uint8_t thresh) {
    uint32_t cnt = 0u;
    const size_t pxCount = img.rgba.size() / 4u;
    for (size_t i = 0; i < pxCount; ++i) {
        const uint8_t r = img.rgba[i * 4 + 0];
        const uint8_t g = img.rgba[i * 4 + 1];
        const uint8_t b = img.rgba[i * 4 + 2];
        if (r >= thresh || g >= thresh || b >= thresh) ++cnt;
    }
    return cnt;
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
    td.debugName = "E9TargetTex";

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
    rbDesc.debugName = "E9ReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E9ReadbackCL";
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
                     ->Submit({sub, {}, "E9Readback"}, &tok)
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
// 1. E9 CPU Contracts: ParticleSystem Budget Cap (ENG-C-11), Reflection & JSON Round-Trip
// ============================================================================
void TestParticleSystemContractsAndJsonRoundTrip() {
    auto& reg = engine::reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();
    const auto* peInfo = reg.FindComponent("ParticleEmitterComponent");
    EXPECT_TRUE(peInfo != nullptr, "ParticleEmitterComponent must be registered in ReflectionRegistry");
    EXPECT_TRUE(peInfo && peInfo->fields.size() >= 15u, "Expected >=15 reflected VFX fields");

    engine::ecs::World world;
    const auto eSpray = world.CreateEntity("BoatSpray");
    world.Emplace<engine::ecs::TransformComponent>(eSpray).SetPosition({1.5f, 0.25f, 3.0f});
    auto& pe = world.Emplace<engine::ecs::ParticleEmitterComponent>(
        eSpray, engine::vfx::ParticleSystem::MakeOceanSprayPreset());
    pe.spawnRatePerSec = 120.0f;  // 2 particles per 1/60s step

    const auto eRain = world.CreateEntity("StormRain");
    world.Emplace<engine::ecs::TransformComponent>(eRain).SetPosition({0.0f, 8.0f, 0.0f});
    auto& rain = world.Emplace<engine::ecs::ParticleEmitterComponent>(
        eRain, engine::vfx::ParticleSystem::MakeStormRainPreset());
    rain.active = true;
    rain.spawnRatePerSec = 1800.0f;  // 30 particles per 1/60s step
    world.UpdateTransformHierarchy();

    // JSON lossless round-trip (ENG-C-10)
    const std::string sceneJson = world.SerializeSceneJson();
    engine::ecs::World restored;
    std::string err;
    EXPECT_TRUE(restored.DeserializeSceneJson(sceneJson, &err),
                "ParticleEmitterComponent .scene.json deserialize failed");
    uint32_t restoredEmitters = 0u;
    restored.ForEach<engine::ecs::ParticleEmitterComponent>(
        [&](engine::ecs::EntityId, const engine::ecs::ParticleEmitterComponent& rpe) {
            ++restoredEmitters;
            if (rpe.cameraAnchored) {
                EXPECT_TRUE(rpe.velocityStretch && std::fabs(rpe.stretchScale - 11.5f) < 1e-3f,
                            "StormRain fields preserved across JSON");
            } else {
                EXPECT_TRUE(rpe.oceanBounce && std::fabs(rpe.softDepthFade - 0.45f) < 1e-3f,
                            "BoatSpray fields preserved across JSON");
            }
        });
    EXPECT_TRUE(restoredEmitters == 2u, "Expected 2 particle emitters restored from JSON");

    // Fractional rate accumulation + one-shot burst + ENG-C-11 pool cap
    engine::vfx::ParticleSystem ps;
    std::vector<renderer::passes::ParticleEmitterInput> frameEms;
    ps.BuildFrameEmitters(restored, 1.0f / 60.0f, frameEms);
    EXPECT_TRUE(frameEms.size() == 2u, "Expected 2 active emitters in frame submission");
    EXPECT_TRUE(ps.GetStats().totalSpawnsLastFrame == 32u,
                "Expected exact 2 + 30 = 32 spawns at 60Hz");

    // Overflow stress: request 50,000 burst particles -> strictly capped at kMaxParticles (32,768)
    const float gold[3] = {1.0f, 0.85f, 0.3f};
    ps.SpawnBurst({0.0f, 2.0f, 0.0f}, 50000u, gold, 4.0f, 0.12f, true);
    ps.BuildFrameEmitters(restored, 1.0f / 60.0f, frameEms);
    EXPECT_TRUE(ps.GetStats().totalSpawnsLastFrame <= renderer::passes::ParticlePass::kMaxParticles,
                "ENG-C-11: total spawns must strictly cap at kMaxParticles");
    EXPECT_TRUE(ps.GetStats().cappedSpawnsLastFrame > 0u,
                "ENG-C-11: excess spawns must be safely capped and accounted for");

    // ScenePreset JSON round-trip for enableParticles
    renderer::SceneRendererConfig cfg{};
    cfg.enableParticles = true;
    const std::string pJson = renderer::SerializeRenderPresetJson(cfg);
    renderer::SceneRendererConfig parsed{};
    EXPECT_TRUE(renderer::DeserializeRenderPresetJson(pJson, parsed) && parsed.enableParticles,
                "ScenePreset enableParticles JSON round-trip failed");

    std::cout << "[PASS] TestParticleSystemContractsAndJsonRoundTrip "
              << "(reflected=" << peInfo->fields.size()
              << " fields, JSON lossless, ENG-C-11 cap="
              << renderer::passes::ParticlePass::kMaxParticles << ")\n";
}

// ============================================================================
// 2. Real Vulkan End-to-End GPU Compute Particles, Soft Fade, DebugView & 32K Stress
// ============================================================================
void TestVulkanGpuParticlesEndToEnd() {
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.enableDebugLayer = true;
    dd.enableStats = true;
    dd.framesInFlight = 2;
    const std::array<rhi::QueueType, 2> qs{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    dd.requestedQueues = qs;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(dd, device);
    if (!r.ok()) {
        dd.requestedQueues = {};
        r = rhi::CreateDevice(dd, device);
    }
    if (!r.ok() || !device) {
        std::cout << "[SKIP] Vulkan adapter unavailable for E9 GPU particle test\n";
        return;
    }

    renderer::SceneRendererConfig cfg{};
    cfg.enableDynamicEntityPool = true;
    cfg.dynamicEntityCapacity = 64u;
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableAtmosphere = true;
    cfg.enableOcean = true;
    cfg.enableParticles = true;
    cfg.enableBloom = true;
    cfg.enableGpuProfiler = true;
    cfg.enableHudOverlay = false;

    renderer::SceneRenderer sr(*device, {}, cfg);
    EXPECT_OK(sr.Initialize(), "SceneRenderer::Initialize with M24 particles");
    EXPECT_TRUE(sr.IsParticlesActive(), "Particles must be active on Vulkan Compute+Indirect GPU");

    sr.GetCamera().SetPosition(0.0f, 2.2f, 8.2f);
    sr.GetCamera().SetAngles(0.0f, -0.14f);

    engine::ecs::World world;
    // Place an opaque harbor slab in front of the camera to exercise Soft Particles depth testing
    const auto slab = world.CreateEntity("SoftDepthSlab");
    auto& sTr = world.Emplace<engine::ecs::TransformComponent>(slab);
    sTr.SetPosition({0.0f, 0.8f, 1.5f});
    sTr.SetUniformScale(2.4f);
    auto& sMr = world.Emplace<engine::ecs::MeshRendererComponent>(slab);
    sMr.meshId = static_cast<uint32_t>(engine::ecs::PrimitiveMesh::Cube);
    sMr.color[0] = 0.25f;
    sMr.color[1] = 0.28f;
    sMr.color[2] = 0.34f;

    // 1. Alpha soft-particle spray fountain right in front of the slab
    const auto sprayEnt = world.CreateEntity("TestSprayEmitter");
    world.Emplace<engine::ecs::TransformComponent>(sprayEnt).SetPosition({-1.1f, 1.6f, 3.6f});
    auto& sp = world.Emplace<engine::ecs::ParticleEmitterComponent>(
        sprayEnt, engine::vfx::ParticleSystem::MakeOceanSprayPreset());
    sp.spawnRatePerSec = 900.0f;
    sp.sizeStart = 0.24f;
    sp.sizeEnd = 0.42f;

    // 2. HDR Additive glowing starburst emitter on the right
    const auto sparkEnt = world.CreateEntity("TestGlowEmitter");
    world.Emplace<engine::ecs::TransformComponent>(sparkEnt).SetPosition({1.2f, 1.8f, 3.8f});
    auto& gl = world.Emplace<engine::ecs::ParticleEmitterComponent>(
        sparkEnt, engine::vfx::ParticleSystem::MakeOrrerySparksPreset());
    gl.spawnRatePerSec = 700.0f;
    gl.sizeStart = 0.22f;
    gl.sizeEnd = 0.10f;

    // 3. Camera-anchored velocity-stretched rain emitter
    const auto rainEnt = world.CreateEntity("TestRainEmitter");
    world.Emplace<engine::ecs::TransformComponent>(rainEnt).SetPosition({0.0f, 4.5f, -3.5f});
    auto& rn = world.Emplace<engine::ecs::ParticleEmitterComponent>(
        rainEnt, engine::vfx::ParticleSystem::MakeStormRainPreset());
    rn.active = true;
    rn.spawnRatePerSec = 1800.0f;

    world.UpdateTransformHierarchy();

    engine::ecs::RenderSceneBridge bridge;
    engine::vfx::ParticleSystem ps;
    uint64_t frameIndex = 0u;

    // A. Reference image with GPU Particles dynamically toggled OFF (zero WaitIdle!)
    EXPECT_TRUE(sr.SetParticlesEnabled(false), "SetParticlesEnabled(false)");
    bridge.Sync(world, 1.0f, sr, false, nullptr, &ps, 1.0f / 60.0f);
    ReadbackImage imgNoParticles{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, 640, 360, frameIndex, 3, 1.0f / 60.0f, imgNoParticles),
                "Render reference frame without particles");

    // B. Enable GPU Particles & run 12 simulation frames -> verify live particles visibly render!
    EXPECT_TRUE(sr.SetParticlesEnabled(true), "SetParticlesEnabled(true)");
    sr.ResetParticles();
    const float burstRgb[3] = {0.32f, 1.0f, 0.88f};
    ps.SpawnBurst({0.0f, 1.8f, 4.2f}, 360u, burstRgb, 3.2f, 0.24f, true);
    for (int f = 0; f < 10; ++f) {
        bridge.Sync(world, 1.0f, sr, false, nullptr, &ps, 1.0f / 60.0f);
        ReadbackImage tmp{};
        EXPECT_TRUE(RenderAndReadback(*device, sr, 640, 360, frameIndex, 1, 1.0f / 60.0f, tmp),
                    "Particle simulation step render");
    }
    bridge.Sync(world, 1.0f, sr, false, nullptr, &ps, 1.0f / 60.0f);
    ReadbackImage imgWithParticles{};
    EXPECT_TRUE(
        RenderAndReadback(*device, sr, 640, 360, frameIndex, 1, 1.0f / 60.0f, imgWithParticles),
        "Render frame with active GPU particles");

    const double diffVsRef = MeanRgbDiff(imgNoParticles, imgWithParticles);
    EXPECT_TRUE(diffVsRef > 1.2, "Active GPU particles must visibly render into HDR scene");

    double normalParticleMs = 0.0;
    for (const auto& p : sr.GetLastGpuProfile().passes) {
        if (p.name == "GpuParticlesPass" && p.valid) {
            normalParticleMs = p.durationMs;
            break;
        }
    }

    // C. Verify DebugViewMode::Particles (#21) diagnostic overdraw view
    sr.SetDebugViewMode(renderer::DebugViewMode::Particles);
    bridge.Sync(world, 1.0f, sr, false, nullptr, &ps, 1.0f / 60.0f);
    ReadbackImage imgDebugView{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, 640, 360, frameIndex, 1, 1.0f / 60.0f, imgDebugView),
                "Render PARTICLES debug view (#21)");
    const uint32_t dbgLitPx = CountBrightPixels(imgDebugView, 60u);
    EXPECT_TRUE(dbgLitPx > 400u, "PARTICLES debug view must visualize active particle billboards");
    sr.SetDebugViewMode(renderer::DebugViewMode::Final);

    // D. 32K GPU particle saturation stress + dynamic Resize (640x360 -> 800x450)
    sr.OnResize(800u, 450u);
    const float stressRgb[3] = {1.0f, 0.72f, 0.28f};
    ps.SpawnBurst({0.0f, 1.8f, 3.8f}, 24000u, stressRgb, 4.5f, 0.08f, true, 0.6f, 2.0f, true);
    bridge.Sync(world, 1.0f, sr, false, nullptr, &ps, 1.0f / 60.0f);
    ReadbackImage imgStress{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, 800, 450, frameIndex, 3, 1.0f / 60.0f, imgStress),
                "32K GPU particle saturation + dynamic Resize failed");

    const auto st = sr.GetLastFrameStats();
    EXPECT_TRUE(st.particlesActive, "Stats must report particlesActive=true");

    double particlePassMs = 0.0;
    for (const auto& p : sr.GetLastGpuProfile().passes) {
        if (p.name == "GpuParticlesPass" && p.valid) {
            particlePassMs = p.durationMs;
            break;
        }
    }

    // E. Depth occlusion verification: burst placed strictly BEHIND the solid opaque slab must be occluded!
    sr.SetDebugViewMode(renderer::DebugViewMode::Particles);
    sr.ResetParticles();
    sp.active = false;
    gl.active = false;
    rn.active = false;
    const float hiddenRgb[3] = {1.0f, 0.25f, 0.25f};
    ps.SpawnBurst({0.0f, 0.8f, -1.5f}, 400u, hiddenRgb, 0.25f, 0.14f, true, 0.0f, 2.0f, false);
    bridge.Sync(world, 1.0f, sr, false, nullptr, &ps, 1.0f / 60.0f);
    ReadbackImage imgOccluded{};
    EXPECT_TRUE(RenderAndReadback(*device, sr, 640, 360, frameIndex, 1, 1.0f / 60.0f, imgOccluded),
                "Render occluded particle burst behind slab");
    const uint32_t occludedPx = CountBrightPixels(imgOccluded, 60u);
    EXPECT_TRUE(occludedPx < 40u,
                "Particles behind opaque slab must be depth-occluded by tSceneDepth");
    sr.SetDebugViewMode(renderer::DebugViewMode::Final);

    std::cout << "[PASS] TestVulkanGpuParticlesEndToEnd "
              << "(Device=" << device->GetAdapterInfo().name
              << ", diffVsRef=" << diffVsRef
              << ", dbgViewPx=" << dbgLitPx
              << ", occludedPx=" << occludedPx
              << ", HarborVfxPass=" << normalParticleMs << "ms"
              << ", 24KOverdrawStress=" << particlePassMs << "ms"
              << ", resize800x450+24KBurst=OK, gpuTotalMs=" << st.gpuTotalMs << "ms)\n";

    sr.ShutdownResources();
    (void)device->Shutdown();
}

}  // namespace

int main() {
    TestParticleSystemContractsAndJsonRoundTrip();
    TestVulkanGpuParticlesEndToEnd();

    if (gFailures > 0) {
        std::cerr << "\n[FAIL] E9 GPU Particle tests failed: " << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "\nALL E9 / M24 GPU COMPUTE PARTICLE TESTS PASSED!\n";
    return 0;
}
