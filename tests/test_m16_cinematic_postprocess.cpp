#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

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
    td.debugName = "M16TestColorTarget";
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
    rbDesc.debugName = "M16TestReadbackBuf";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(targetTex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M16TestCopyCL";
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
                 ->Submit({cls, waits, "M16TestCopySubmit"}, &copyTok)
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

struct ImageMetrics {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    double luma = 0.0;
    double chroma = 0.0;
};

ImageMetrics ComputeMetrics(const std::vector<uint8_t>& rgba) {
    ImageMetrics m{};
    const size_t n = rgba.size() / 4u;
    if (n == 0) return m;
    for (size_t i = 0; i < n; ++i) {
        const double r = rgba[i * 4 + 0];
        const double g = rgba[i * 4 + 1];
        const double b = rgba[i * 4 + 2];
        m.r += r;
        m.g += g;
        m.b += b;
        m.luma += 0.2126 * r + 0.7152 * g + 0.0722 * b;
        m.chroma += std::max({r, g, b}) - std::min({r, g, b});
    }
    const double inv = 1.0 / static_cast<double>(n);
    m.r *= inv;
    m.g *= inv;
    m.b *= inv;
    m.luma *= inv;
    m.chroma *= inv;
    return m;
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

renderer::SceneRendererConfig MakeBaseM16Config() {
    auto cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.gltfModelPath = "assets/models/gi_clearcoat_glass_showcase.glb";
    cfg.hdrEnvironmentPath = "assets/env/studio_sunset.hdr";
    cfg.enableHudOverlay = false;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enableSrgbTextures = true;
    cfg.enableMipmaps = true;
    cfg.enableBloom = true;
    cfg.enableTaa = true;
    cfg.enableMotionVectors = true;
    cfg.enableGi = true;
    cfg.enableSsr = true;
    cfg.enableVolumetricFog = true;
    cfg.enableGtao = true;
    cfg.enableCsmShadows = true;
    cfg.enableClusteredLighting = true;
    cfg.enableHiZOcclusionCulling = true;
    cfg.enableGpuStatsReadback = true;
    cfg.enableGpuProfiler = true;
    return cfg;
}

void RunVulkanM16Tests() {
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.enableDebugLayer = true;
    dd.enableStats = true;
    dd.framesInFlight = 2;
    dd.appName = "TestM16CinematicPost";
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
              << ", meshShader=" << caps.meshShader << ", maxTex3D=" << caps.maxTexture3DDimension
              << ")\n";

    constexpr uint32_t W = 320;
    constexpr uint32_t H = 180;

    // ------------------------------------------------------------------------
    // [M16-1] ToneMap (ACES vs AgX vs AgX-Punchy) & 3D Color Grading LUTs
    // ------------------------------------------------------------------------
    std::cout << "[M16-1] Testing AgX Tone Mapping, 3D LUT Color Grading, CA & Film Grain...\n";
    {
        auto cfg = MakeBaseM16Config();
        cfg.enableTaa = false;
        cfg.enableAutoExposure = false;
        cfg.animationPaused = true;

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize().ok(), "M16-1 Initialize");
        sr.GetCamera().SetPosition(0.0f, 2.4f, 8.2f);
        sr.GetCamera().SetAngles(0.0f, -0.18f);

        std::vector<uint8_t> imgAces, imgAgx, imgAgxPunchy, imgWarm, imgTealOrg, imgNoir,
            imgAcesRoundTrip;
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, W, H, imgAces), "ACES frame");

        sr.SetToneMapOperator(renderer::passes::ToneMapOperator::AgX);
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, W, H, imgAgx), "AgX frame");

        sr.SetToneMapOperator(renderer::passes::ToneMapOperator::AgXPunchy);
        EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.016f, W, H, imgAgxPunchy), "AgX-Punchy");

        sr.SetToneMapOperator(renderer::passes::ToneMapOperator::AgX);
        sr.SetColorGradingPreset(renderer::passes::ColorGradingPreset::FilmicWarm);
        EXPECT(RenderAndReadbackRgba(*device, sr, 3, 0.016f, W, H, imgWarm), "LUT Warm");

        sr.SetColorGradingPreset(renderer::passes::ColorGradingPreset::CyberTealOrange);
        EXPECT(RenderAndReadbackRgba(*device, sr, 4, 0.016f, W, H, imgTealOrg), "LUT TealOrg");

        sr.SetColorGradingPreset(renderer::passes::ColorGradingPreset::NoirMonochrome);
        EXPECT(RenderAndReadbackRgba(*device, sr, 5, 0.016f, W, H, imgNoir), "LUT Noir");

        sr.SetToneMapOperator(renderer::passes::ToneMapOperator::Aces);
        sr.SetColorGradingPreset(renderer::passes::ColorGradingPreset::Neutral);
        EXPECT(RenderAndReadbackRgba(*device, sr, 6, 0.016f, W, H, imgAcesRoundTrip),
               "ACES round-trip");

        const double diffAcesAgx = MeanAbsRgbDiff(imgAces, imgAgx);
        const double diffAgxPunchy = MeanAbsRgbDiff(imgAgx, imgAgxPunchy);
        const double diffWarm = MeanAbsRgbDiff(imgAgx, imgWarm);
        const double diffTealOrg = MeanAbsRgbDiff(imgAgx, imgTealOrg);
        const double diffRoundTrip = MeanAbsRgbDiff(imgAces, imgAcesRoundTrip);
        const auto mAgx = ComputeMetrics(imgAgx);
        const auto mWarm = ComputeMetrics(imgWarm);
        const auto mNoir = ComputeMetrics(imgNoir);

        std::cout << "  diff(ACES,AgX)=" << diffAcesAgx << ", diff(AgX,Punchy)=" << diffAgxPunchy
                  << ", diff(Warm)=" << diffWarm << ", diff(TealOrg)=" << diffTealOrg
                  << ", Chroma(AgX=" << mAgx.chroma << ", Noir=" << mNoir.chroma << ")"
                  << ", Warm(R-B)=" << (mWarm.r - mWarm.b)
                  << " vs AgX(R-B)=" << (mAgx.r - mAgx.b)
                  << ", roundTripDiff=" << diffRoundTrip << "\n";

        EXPECT(diffAcesAgx > 1.5, "AgX must visibly differ from ACES");
        EXPECT(diffAgxPunchy > 1.0, "AgX-Punchy must differ from default AgX");
        EXPECT(diffWarm > 2.0, "FilmicWarm 3D LUT must visibly grade image");
        EXPECT((mWarm.r - mWarm.b) > (mAgx.r - mAgx.b) + 2.0,
               "FilmicWarm LUT must shift balance warmer (R-B)");
        EXPECT(diffTealOrg > 2.0, "CyberTealOrange 3D LUT must visibly grade image");
        EXPECT(mNoir.chroma < mAgx.chroma * 0.45,
               "NoirMonochrome 3D LUT must substantially reduce chroma");
        EXPECT(diffRoundTrip < 1.0, "Zero-rebuild ToneMap/LUT round-trip must return to baseline");

        sr.ShutdownResources();
        CheckNoValidationErrors(*device, "M16-1");
    }

    // ------------------------------------------------------------------------
    // [M16-2] Tile-Based Per-Pixel Dynamic Motion Blur
    // ------------------------------------------------------------------------
    std::cout << "[M16-2] Testing Tile-Based Per-Pixel Dynamic Motion Blur...\n";
    {
        auto cfg = MakeBaseM16Config();
        cfg.enableTaa = false;
        cfg.enableMotionBlur = true;
        cfg.motionBlurShutter = 1.0f;
        cfg.motionBlurMaxPixels = 24.0f;
        cfg.enableAutoExposure = false;

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize().ok(), "M16-2 Initialize");
        EXPECT(sr.IsMotionBlurActive(), "MotionBlur must be active on Vulkan compute device");

        // Fast camera pan between frame 0 and frame 1 generates strong screen-space motion
        sr.GetCamera().SetPosition(-1.2f, 2.4f, 8.2f);
        sr.GetCamera().SetAngles(-0.14f, -0.18f);
        std::vector<uint8_t> f0, f1MbOn, f1MbOff, fStaticOn, fStaticOff;
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, W, H, f0), "MB warmup f0");

        sr.GetCamera().SetPosition(0.6f, 2.4f, 8.2f);
        sr.GetCamera().SetAngles(0.08f, -0.18f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, W, H, f1MbOn), "MB ON moving f1");
        EXPECT(sr.GetLastFrameStats().motionBlurActive, "Stats must report motionBlurActive=true");

        // Re-render exact same pan with MotionBlur toggled OFF in-place (zero rebuild)
        EXPECT(sr.SetMotionBlurEnabled(false), "SetMotionBlurEnabled(false) must succeed in-place");
        sr.GetCamera().SetPosition(-1.2f, 2.4f, 8.2f);
        sr.GetCamera().SetAngles(-0.14f, -0.18f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.016f, W, H, f0), "MB OFF warmup f2");
        sr.GetCamera().SetPosition(0.6f, 2.4f, 8.2f);
        sr.GetCamera().SetAngles(0.08f, -0.18f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 3, 0.016f, W, H, f1MbOff), "MB OFF moving f3");

        // Static camera + paused animation must hit static-tile fast path cleanly
        sr.SetAnimationPaused(true);
        EXPECT(RenderAndReadbackRgba(*device, sr, 4, 0.016f, W, H, fStaticOff), "Static MB OFF");
        EXPECT(sr.SetMotionBlurEnabled(true), "SetMotionBlurEnabled(true) must succeed in-place");
        EXPECT(RenderAndReadbackRgba(*device, sr, 5, 0.016f, W, H, fStaticOn), "Static MB ON");

        const double movingDiff = MeanAbsRgbDiff(f1MbOn, f1MbOff);
        const double staticDiff = MeanAbsRgbDiff(fStaticOn, fStaticOff);
        std::cout << "  movingDiff(MB_ON vs MB_OFF)=" << movingDiff
                  << ", staticDiff=" << staticDiff << "\n";

        EXPECT(movingDiff > 1.0, "Fast camera pan with MotionBlur must visibly streak");
        EXPECT(staticDiff < 0.75, "Static scene must preserve sharpness via static-tile fast path");

        sr.ShutdownResources();
        CheckNoValidationErrors(*device, "M16-2");
    }

    // ------------------------------------------------------------------------
    // [M16-3] Physical Thin-Lens Bokeh DOF & DebugViewMode::DepthOfField
    // ------------------------------------------------------------------------
    std::cout << "[M16-3] Testing Physical Bokeh DOF & CoC Heatmap Debug View...\n";
    {
        auto cfg = MakeBaseM16Config();
        cfg.enableTaa = false;
        cfg.enableDof = true;
        cfg.dofFocusDistance = 5.5f;
        cfg.dofFocusRange = 1.6f;
        cfg.dofMaxBokehRadius = 12.0f;
        cfg.enableAutoExposure = false;
        cfg.animationPaused = true;

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize().ok(), "M16-3 Initialize");
        EXPECT(sr.IsDofActive(), "DOF must be active on Vulkan compute device");
        sr.GetCamera().SetPosition(0.0f, 2.4f, 8.2f);
        sr.GetCamera().SetAngles(0.0f, -0.18f);

        std::vector<uint8_t> imgDofNear, imgDofOff, imgCocDebug;
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, W, H, imgDofNear), "DOF ON f0");
        EXPECT(sr.GetLastFrameStats().dofActive, "Stats must report dofActive=true");

        sr.SetDebugViewMode(renderer::DebugViewMode::DepthOfField);
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, W, H, imgCocDebug), "DOF CoC view");
        sr.SetDebugViewMode(renderer::DebugViewMode::Final);

        EXPECT(sr.SetDofEnabled(false), "SetDofEnabled(false) must succeed in-place");
        EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.016f, W, H, imgDofOff), "DOF OFF f2");

        const double dofDiff = MeanAbsRgbDiff(imgDofNear, imgDofOff);
        const auto cocMetrics = ComputeMetrics(imgCocDebug);
        std::cout << "  diff(DOF_ON vs DOF_OFF)=" << dofDiff
                  << ", CoCDebug(luma=" << cocMetrics.luma << ", chroma=" << cocMetrics.chroma
                  << ")\n";

        EXPECT(dofDiff > 0.8, "Bokeh DOF must visibly blur out-of-focus regions");
        EXPECT(cocMetrics.chroma > 20.0, "DOF-COC debug view must produce colorful CoC heatmap");

        sr.ShutdownResources();
        CheckNoValidationErrors(*device, "M16-3");
    }

    // ------------------------------------------------------------------------
    // [M16-4] TAAU Temporal Upscaling (0.67x) + Full Cinematic Stack & Resize
    // ------------------------------------------------------------------------
    std::cout << "[M16-4] Testing TAAU 67% Upscaling + Full M16 Cinematic Stack & Resize...\n";
    {
        auto cfg = MakeBaseM16Config();
        cfg.enableTaa = true;
        cfg.enableAutoExposure = true;
        cfg.enableMotionBlur = true;
        cfg.enableDof = true;
        cfg.dofFocusDistance = 8.2f;
        cfg.dofFocusRange = 3.0f;
        cfg.renderScale = 0.67f;
        cfg.toneMapOperator = renderer::passes::ToneMapOperator::AgX;
        cfg.colorGradingPreset = renderer::passes::ColorGradingPreset::CyberTealOrange;
        cfg.chromaticAberration = 0.25f;
        cfg.filmGrainStrength = 0.015f;

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize().ok(), "M16-4 Initialize");
        sr.GetCamera().SetPosition(0.0f, 2.4f, 8.2f);
        sr.GetCamera().SetAngles(0.0f, -0.18f);

        std::vector<uint8_t> taauImg;
        for (uint64_t f = 0; f < 5; ++f) {
            EXPECT(RenderAndReadbackRgba(*device, sr, f, 0.033f, W, H, taauImg),
                   "TAAU Cinematic frame");
        }
        const auto st = sr.GetLastFrameStats();
        const auto mTaau = ComputeMetrics(taauImg);
        std::cout << "  Full M16 Cinematic: LivePasses=" << st.graph.livePasses
                  << ", internal=" << st.internalRenderWidth << "x" << st.internalRenderHeight
                  << " -> " << W << "x" << H
                  << ", taau=" << st.taauUpscalingActive << ", mb=" << st.motionBlurActive
                  << ", dof=" << st.dofActive
                  << ", tm=" << renderer::passes::ToneMapOperatorName(st.toneMapOperator)
                  << ", lut=" << renderer::passes::ColorGradingPresetName(st.colorGradingPreset)
                  << ", luma=" << mTaau.luma << "\n";

        EXPECT(st.taauUpscalingActive, "TAAU upscaling must be active at renderScale=0.67");
        EXPECT(st.internalRenderWidth < W && st.internalRenderHeight < H,
               "Internal render dimensions must be smaller than display dimensions under TAAU");
        EXPECT(st.motionBlurActive && st.dofActive, "MotionBlur and DOF must both be active");
        EXPECT(st.graph.livePasses >= 34u, "Full M16 stack must execute >= 34 RenderGraph passes");
        EXPECT(mTaau.luma > 25.0 && mTaau.luma < 245.0,
               "Full M16 TAAU Cinematic output must have valid visible exposure");

        // Runtime render scale switch + dynamic Resize stability
        sr.SetRenderScale(0.50f);
        std::vector<uint8_t> taauHalf;
        EXPECT(RenderAndReadbackRgba(*device, sr, 5, 0.033f, W, H, taauHalf),
               "TAAU 50% runtime switch");
        EXPECT(sr.GetLastFrameStats().internalRenderWidth == W / 2,
               "Runtime SetRenderScale(0.50) must halve internal render width");

        sr.OnResize(256, 160);
        std::vector<uint8_t> resized;
        EXPECT(RenderAndReadbackRgba(*device, sr, 6, 0.033f, 256, 160, resized),
               "M16 Cinematic after OnResize");

        sr.ShutdownResources();
        CheckNoValidationErrors(*device, "M16-4");
    }

    (void)device->WaitIdle();
    (void)device->Shutdown();
}

}  // namespace

int main() {
    RunVulkanM16Tests();
    if (gFailures > 0) {
        std::cerr << "M16 CINEMATIC POST-PROCESS TESTS FAILED: " << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "ALL M16 CINEMATIC POST-PROCESS, TAAU & COLOR GRADING TESTS PASSED!\n";
    return 0;
}
