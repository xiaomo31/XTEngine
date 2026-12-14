#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "renderer/scene_renderer.h"
#include "rhi/core/rhi.h"

namespace {

int gFailures = 0;

#define EXPECT(cond, msg)                                                                        \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " << (msg) << "\n";       \
            ++gFailures;                                                                         \
        }                                                                                        \
    } while (0)

bool RenderAndReadbackRgba(rhi::Device& device, renderer::SceneRenderer& renderer,
                           uint64_t frameIndex, float dtSeconds, uint32_t width, uint32_t height,
                           std::vector<uint8_t>& outRgba) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "M17TestColorTarget";
    rhi::Handle<rhi::Texture> targetTex{};
    if (!device.CreateTexture(td, targetTex).ok()) return false;

    rhi::SubmissionToken tok{};
    rhi::Result r = renderer.RenderToTexture(frameIndex, dtSeconds, targetTex,
                                             rhi::ResourceState::CopySrc, &tok);
    if (!r.ok()) {
        std::cerr << "  [RenderToTexture Error] " << r.message << "\n";
        (void)device.Destroy(targetTex);
        return false;
    }

    const size_t byteSize = static_cast<size_t>(width) * height * 4u;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = byteSize;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "M17TestReadbackBuf";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(targetTex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M17TestCopyCL";
    rhi::Handle<rhi::CommandList> clH{};
    if (!device.CreateCommandList(cld, clH).ok()) {
        (void)device.Destroy(rbBuf);
        (void)device.Destroy(targetTex);
        return false;
    }
    rhi::CommandList* cl = device.GetCommandList(clH);
    rhi::ReadbackTicket tk{};
    bool ok = cl->Begin().ok() &&
              device.GetReadbackManager()
                  ->Enqueue(*cl,
                            {rbBuf, targetTex, 0, 0, rhi::TextureAspect::All, {width, height, 1},
                             0, 0},
                            &tk)
                  .ok() &&
              cl->End().ok();
    if (ok) {
        std::array<rhi::CommandList*, 1> cls{cl};
        std::array<rhi::SubmissionToken, 1> waits{tok};
        rhi::SubmissionToken copyTok{};
        ok = device.GetQueue(rhi::QueueType::Graphics)
                 ->Submit({cls, waits, "M17TestCopySubmit"}, &copyTok)
                 .ok() &&
             device.GetReadbackManager()->Register(copyTok, tk).ok();
        if (ok) {
            std::vector<std::byte> raw(byteSize);
            ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
            (void)device.WaitForToken(copyTok, 5000000000ull);
            if (ok) {
                outRgba.resize(byteSize);
                std::memcpy(outRgba.data(), raw.data(), byteSize);
            }
        }
    }

    (void)device.Destroy(clH);
    (void)device.Destroy(rbBuf);
    (void)device.Destroy(targetTex);
    device.CollectGarbage();
    return ok;
}

void CheckNoValidationErrors(rhi::Device& dev, const char* phase) {
    if (!dev.GetDebugLayer()) return;
    auto diags = dev.GetDebugLayer()->GetRecentDiagnostics();
    uint32_t errs = 0;
    for (const auto& d : diags) {
        if (d.severity == rhi::Severity::Error) {
            std::cerr << "[ValidationError][" << phase << "] " << d.message << "\n";
            ++errs;
        }
    }
    EXPECT(errs == 0u, std::string("Validation errors during ") + phase);
}

double MeanAbsRgbDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return -1.0;
    double sum = 0.0;
    const size_t n = a.size() / 4u;
    for (size_t i = 0; i < n; ++i) {
        sum += std::abs(static_cast<int>(a[i * 4 + 0]) - static_cast<int>(b[i * 4 + 0]));
        sum += std::abs(static_cast<int>(a[i * 4 + 1]) - static_cast<int>(b[i * 4 + 1]));
        sum += std::abs(static_cast<int>(a[i * 4 + 2]) - static_cast<int>(b[i * 4 + 2]));
    }
    return sum / static_cast<double>(n * 3u);
}

uint32_t CountDarkenedPixels(const std::vector<uint8_t>& unshadowed,
                             const std::vector<uint8_t>& shadowed, int threshold = 6) {
    uint32_t count = 0;
    const size_t n = std::min(unshadowed.size(), shadowed.size()) / 4u;
    for (size_t i = 0; i < n; ++i) {
        const int l0 = (unshadowed[i * 4 + 0] + unshadowed[i * 4 + 1] + unshadowed[i * 4 + 2]) / 3;
        const int l1 = (shadowed[i * 4 + 0] + shadowed[i * 4 + 1] + shadowed[i * 4 + 2]) / 3;
        if (l0 - l1 >= threshold) ++count;
    }
    return count;
}

void RunVulkanM17Tests() {
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.enableDebugLayer = true;
    dd.enableStats = true;
    dd.framesInFlight = 2;
    dd.appName = "TestM17HybridRtReflLocalShadows";
    std::array<rhi::QueueType, 2> reqQueues{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    dd.requestedQueues = reqQueues;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(dd, device);
    if (!r.ok()) {
        dd.requestedQueues = {};
        r = rhi::CreateDevice(dd, device);
    }
    if (!r.ok()) {
        std::cout << "[SKIP] Vulkan device unavailable: " << r.message << "\n";
        return;
    }

    const auto& caps = device->GetCaps();
    std::cout << "Adapter: " << device->GetAdapterInfo().name
              << " (bindless=" << caps.bindless << ", rayQuery=" << caps.rayQuery
              << ", meshShader=" << caps.meshShader << ")\n";

    constexpr uint32_t W = 320;
    constexpr uint32_t H = 180;

    // ------------------------------------------------------------------------
    // [M17-1] Hybrid Hardware RayQuery Reflections (Off-screen RT fallback + RT-REFL source view)
    // ------------------------------------------------------------------------
    std::cout << "[M17-1] Testing Hybrid SSR + Hardware RayQuery Reflections...\n";
    {
        auto cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
        cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
        cfg.enableHudOverlay = false;
        cfg.enableIbl = true;
        cfg.enableSkybox = true;
        cfg.enableSsr = true;
        cfg.ssrMaxRoughness = 0.85f;  // include gallery floor & torus for broad reflection coverage
        cfg.ssrIntensity = 1.0f;
        cfg.enableRtReflections = true;
        cfg.enableHiZOcclusionCulling = true;
        cfg.animationPaused = true;

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize().ok(), "M17-1 Initialize");
        // Steep downward angle: reflection rays on the stage floor bounce behind/above the frustum!
        sr.GetCamera().SetPosition(0.0f, 3.6f, 5.2f);
        sr.GetCamera().SetAngles(0.0f, -0.58f);

        std::vector<uint8_t> imgHybridSsrView, imgSsrOnlyView, imgSourceMap;
        sr.SetDebugViewMode(renderer::DebugViewMode::Ssr);
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, W, H, imgHybridSsrView),
               "Hybrid RT+SSR view");
        const auto stHybrid = sr.GetLastFrameStats();
        EXPECT(stHybrid.rtReflectionsActive == caps.rayQuery,
               "rtReflectionsActive must match Caps.rayQuery");

        sr.SetDebugViewMode(renderer::DebugViewMode::RtReflections);
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, W, H, imgSourceMap),
               "RT-REFL source diagnostic view");

        EXPECT(sr.SetRtReflectionsEnabled(false),
               "SetRtReflectionsEnabled(false) must succeed in-place");
        sr.SetDebugViewMode(renderer::DebugViewMode::Ssr);
        EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.016f, W, H, imgSsrOnlyView),
               "SSR-only view");
        EXPECT(!sr.IsRtReflectionsActive(), "RT reflections must be OFF after in-place disable");

        const double reflDiff = MeanAbsRgbDiff(imgHybridSsrView, imgSsrOnlyView);
        uint32_t rtGoldPixels = 0;
        uint32_t ssrCyanPixels = 0;
        const size_t nPx = imgSourceMap.size() / 4u;
        for (size_t i = 0; i < nPx; ++i) {
            const int r8 = imgSourceMap[i * 4 + 0];
            const int g8 = imgSourceMap[i * 4 + 1];
            const int b8 = imgSourceMap[i * 4 + 2];
            if (r8 > 110 && g8 > 65 && b8 < 70) ++rtGoldPixels;
            if (b8 > 110 && g8 > 100 && r8 < 60) ++ssrCyanPixels;
        }
        std::cout << "  Hybrid vs SSR-only diff=" << reflDiff
                  << ", SourceMap(SSR_Cyan=" << ssrCyanPixels << ", RT_Gold=" << rtGoldPixels
                  << ")\n";

        if (caps.rayQuery) {
            EXPECT(reflDiff > 0.5, "Hardware RayQuery fallback must fill missed SSR reflections");
            EXPECT(rtGoldPixels > 150u,
                   "RT-REFL source view must report significant hardware RayQuery hits");
        }

        sr.ShutdownResources();
        CheckNoValidationErrors(*device, "M17-1");
    }

    // ------------------------------------------------------------------------
    // [M17-2] Local Spot/Point Light Real-Time Shadows (RayQuery & 2x2 Perspective Atlas)
    // ------------------------------------------------------------------------
    std::cout << "[M17-2] Testing Local Spot/Point Light Shadows (RayQuery & Shadow Atlas)...\n";
    {
        auto makeLocalShadowCfg = [&](bool preferAtlas) {
            auto cfg = renderer::SceneRendererConfig::HighEnd();
            cfg.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
            cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
            cfg.enableHudOverlay = false;
            cfg.enableIbl = false;
            cfg.enableClusteredLighting = true;
            cfg.enableLocalLightShadows = true;
            cfg.preferLocalShadowAtlas = preferAtlas;
            cfg.enableCsmShadows = preferAtlas;
            cfg.preferCsmOverRayQuery = preferAtlas;
            cfg.animationPaused = true;
            // Bright grazing spotlights aiming right across the central torus sculpture onto the stage floor
            cfg.initialClusterLights = {
                renderer::passes::ClusterLightGpu::MakeSpot(
                    -4.5f, 2.2f, 2.2f, 18.0f, 0.85f, -0.35f, -0.38f, 22.0f, 38.0f, 1.0f, 0.25f,
                    0.10f, 45.0f),
                renderer::passes::ClusterLightGpu::MakeSpot(
                    4.5f, 2.2f, 2.2f, 18.0f, -0.85f, -0.35f, -0.38f, 22.0f, 38.0f, 0.10f, 0.75f,
                    1.0f, 45.0f),
                renderer::passes::ClusterLightGpu::MakePoint(0.0f, 1.8f, 2.8f, 14.0f, 0.9f, 0.9f,
                                                             0.2f, 18.0f),
            };
            return cfg;
        };

        // 2A. Hardware RayQuery local shadows (Spot + Point)
        {
            auto cfg = makeLocalShadowCfg(false);
            renderer::SceneRenderer sr(*device, {}, cfg);
            EXPECT(sr.Initialize().ok(), "M17-2A Initialize");
            sr.GetCamera().SetPosition(0.0f, 3.8f, 7.6f);
            sr.GetCamera().SetAngles(0.0f, -0.36f);

            std::vector<uint8_t> imgShOn, imgShOff;
            EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, W, H, imgShOn),
                   "LocalShadow RT ON");
            const auto stOn = sr.GetLastFrameStats();
            EXPECT(stOn.localLightShadowsActive, "Local light shadows must be active (RT)");
            EXPECT(stOn.activeLocalShadowLightCount == 3u,
                   "RT local shadows must cover both Spotlights and Point light (3 lights)");
            if (caps.rayQuery) {
                EXPECT(stOn.localLightShadowRayQueryActive,
                       "RayQuery local shadow path must be active on RT adapter");
            }

            EXPECT(sr.SetLocalLightShadowsEnabled(false),
                   "SetLocalLightShadowsEnabled(false) must succeed in-place");
            EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, W, H, imgShOff),
                   "LocalShadow RT OFF");

            const double diffRt = MeanAbsRgbDiff(imgShOn, imgShOff);
            const uint32_t darkRt = CountDarkenedPixels(imgShOff, imgShOn, 5);
            std::cout << "  [2A RayQuery LocalShadows] diff=" << diffRt
                      << ", darkenedPx=" << darkRt << ", activeLights="
                      << stOn.activeLocalShadowLightCount << "\n";
            EXPECT(diffRt > 0.4, "RayQuery local light shadows must cast visible shadows");
            EXPECT(darkRt > 80u, "RayQuery local shadows must darken occluded floor/backdrop");

            sr.ShutdownResources();
            CheckNoValidationErrors(*device, "M17-2A");
        }

        // 2B. Universal 2x2 Perspective Shadow Atlas path (no RayQuery required)
        {
            auto cfg = makeLocalShadowCfg(true);
            renderer::SceneRenderer sr(*device, {}, cfg);
            EXPECT(sr.Initialize().ok(), "M17-2B Initialize");
            sr.GetCamera().SetPosition(0.0f, 3.8f, 7.6f);
            sr.GetCamera().SetAngles(0.0f, -0.36f);

            std::vector<uint8_t> imgAtlasOn, imgAtlasOff;
            EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, W, H, imgAtlasOn),
                   "LocalShadow Atlas ON");
            const auto stAtlas = sr.GetLastFrameStats();
            EXPECT(stAtlas.localLightShadowsActive, "Local light shadows must be active (Atlas)");
            EXPECT(!stAtlas.localLightShadowRayQueryActive,
                   "preferLocalShadowAtlas must select 2x2 Perspective Atlas path");
            EXPECT(stAtlas.activeLocalShadowLightCount == 2u,
                   "Atlas path must select the 2 Spotlights");

            EXPECT(sr.SetLocalLightShadowsEnabled(false),
                   "SetLocalLightShadowsEnabled(false) must succeed in Atlas mode");
            EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, W, H, imgAtlasOff),
                   "LocalShadow Atlas OFF");

            const double diffAtlas = MeanAbsRgbDiff(imgAtlasOn, imgAtlasOff);
            const uint32_t darkAtlas = CountDarkenedPixels(imgAtlasOff, imgAtlasOn, 5);
            std::cout << "  [2B Shadow Atlas LocalShadows] diff=" << diffAtlas
                      << ", darkenedPx=" << darkAtlas << ", activeSpots="
                      << stAtlas.activeLocalShadowLightCount << "\n";
            EXPECT(diffAtlas > 0.35, "Shadow Atlas local shadows must cast visible shadows");
            EXPECT(darkAtlas > 60u, "Shadow Atlas must darken occluded spotlight pixels");

            sr.ShutdownResources();
            CheckNoValidationErrors(*device, "M17-2B");
        }
    }

    // ------------------------------------------------------------------------
    // [M17-3] Local Light Shadows Inside Froxel 3D Volumetric Fog Cones
    // ------------------------------------------------------------------------
    std::cout << "[M17-3] Testing Volumetric Spotlight Shadow Shafts in Froxel 3D Fog...\n";
    {
        auto cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
        cfg.enableHudOverlay = false;
        cfg.enableClusteredLighting = true;
        cfg.enableVolumetricFog = true;
        cfg.volumetricFogDensity = 0.045f;
        cfg.volumetricFogStrength = 1.6f;
        cfg.enableLocalLightShadows = true;
        cfg.animationPaused = true;
        cfg.initialClusterLights = {
            renderer::passes::ClusterLightGpu::MakeSpot(
                -4.2f, 2.0f, 1.5f, 18.0f, 0.92f, -0.20f, -0.32f, 22.0f, 40.0f, 1.0f, 0.35f, 0.08f,
                55.0f),
        };

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize().ok(), "M17-3 Initialize");
        sr.GetCamera().SetPosition(0.0f, 2.4f, 8.2f);
        sr.GetCamera().SetAngles(0.0f, -0.18f);
        sr.SetDebugViewMode(renderer::DebugViewMode::Volumetric);

        std::vector<uint8_t> volShOn, volShOff;
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, W, H, volShOn), "VolFog LocalSh ON");
        EXPECT(sr.SetLocalLightShadowsEnabled(false), "Disable local shadow for VolFog comparison");
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, W, H, volShOff), "VolFog LocalSh OFF");

        const double volDiff = MeanAbsRgbDiff(volShOn, volShOff);
        std::cout << "  Volumetric Fog LocalShadow diff=" << volDiff << "\n";
        EXPECT(volDiff > 0.25, "Local light shadows must carve shadow shafts in volumetric cones");

        sr.ShutdownResources();
        CheckNoValidationErrors(*device, "M17-3");
    }

    // ------------------------------------------------------------------------
    // [M17-4] Full M17 + M16 --cinematic Stack (TAAU 75% + RT-Refl + LocalShadows) & Resize
    // ------------------------------------------------------------------------
    std::cout << "[M17-4] Testing Full M17+M16 Cinematic Stack & Dynamic Resize...\n";
    {
        auto cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
        cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
        cfg.enableHudOverlay = true;
        cfg.enableHiZOcclusionCulling = true;
        cfg.enableGpuStatsReadback = true;
        cfg.enableIbl = true;
        cfg.enableSkybox = true;
        cfg.enableNormalMapping = true;
        cfg.enableSoftShadows = true;
        cfg.enableBloom = true;
        cfg.enableTaa = true;
        cfg.enableSrgbTextures = true;
        cfg.enableMipmaps = true;
        cfg.enableGtao = true;
        cfg.enableAutoExposure = true;
        cfg.enableCsmShadows = true;
        cfg.enableClusteredLighting = true;
        cfg.enableSsr = true;
        cfg.enableRtReflections = true;
        cfg.enableLocalLightShadows = true;
        cfg.enableVolumetricFog = true;
        cfg.enableGi = true;
        cfg.enableMotionBlur = true;
        cfg.enableDof = true;
        cfg.renderScale = 0.75f;
        cfg.toneMapOperator = renderer::passes::ToneMapOperator::AgX;

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize().ok(), "M17-4 Initialize");
        sr.GetCamera().SetPosition(0.0f, 2.6f, 8.5f);
        sr.GetCamera().SetAngles(0.0f, -0.22f);

        std::vector<uint8_t> fullImg, resizedImg;
        for (uint64_t f = 0; f < 4; ++f) {
            EXPECT(RenderAndReadbackRgba(*device, sr, f, 0.033f, W, H, fullImg),
                   "Full M17 stack frame");
        }
        const auto st = sr.GetLastFrameStats();
        std::cout << "  Full M17 Cinematic: LivePasses=" << st.graph.livePasses
                  << ", rtRefl=" << st.rtReflectionsActive
                  << ", localShd=" << st.localLightShadowsActive
                  << "(rt=" << st.localLightShadowRayQueryActive
                  << ", n=" << st.activeLocalShadowLightCount << ")"
                  << ", taau=" << st.taauUpscalingActive << "\n";
        EXPECT(st.graph.livePasses >= 38u, "Full M17 stack must execute >= 38 RenderGraph passes");
        EXPECT(st.localLightShadowsActive && st.activeLocalShadowLightCount >= 1u,
               "Full M17 stack must activate local light shadows");

        sr.OnResize(256, 160);
        EXPECT(RenderAndReadbackRgba(*device, sr, 4, 0.033f, 256, 160, resizedImg),
               "Full M17 stack after OnResize");

        sr.ShutdownResources();
        CheckNoValidationErrors(*device, "M17-4");
    }

    (void)device->WaitIdle();
    (void)device->Shutdown();
}

}  // namespace

int main() {
    RunVulkanM17Tests();
    if (gFailures > 0) {
        std::cerr << "M17 HYBRID RT REFLECTIONS & LOCAL SHADOWS TESTS FAILED: " << gFailures
                  << " failure(s)\n";
        return 1;
    }
    std::cout << "ALL M17 HYBRID RT REFLECTIONS & LOCAL LIGHT SHADOW TESTS PASSED!\n";
    return 0;
}
