#include <algorithm>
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

int gPass = 0;
int gFail = 0;

void Check(bool cond, const char* expr, int line) {
    if (cond) {
        ++gPass;
    } else {
        ++gFail;
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

rhi::Handle<rhi::Texture> CreateTargetTex(rhi::Device& dev, uint32_t w, uint32_t h,
                                          const char* name) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {w, h, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = name;
    rhi::Handle<rhi::Texture> hTex{};
    CHECK(dev.CreateTexture(td, hTex).ok());
    return hTex;
}

bool ReadbackRgba8(rhi::Device& dev, rhi::Handle<rhi::Texture> tex, uint32_t w, uint32_t h,
                   std::vector<uint8_t>& outRgba) {
    const uint64_t bytes = static_cast<uint64_t>(w) * h * 4ull;
    outRgba.assign(static_cast<size_t>(bytes), 0u);

    rhi::Handle<rhi::Buffer> rb{};
    if (!dev.CreateBuffer({bytes, rhi::BufferUsage::CopyDst, rhi::MemoryType::Readback}, rb).ok()) {
        return false;
    }
    rhi::Handle<rhi::CommandList> clH{};
    if (!dev.CreateCommandList({}, clH).ok()) {
        (void)dev.Destroy(rb);
        return false;
    }
    rhi::CommandList* cl = dev.GetCommandList(clH);
    rhi::ReadbackTicket tk{};
    bool ok = cl && cl->Begin().ok() &&
              dev.GetReadbackManager()
                  ->Enqueue(*cl, {rb, tex, 0, 0, rhi::TextureAspect::All, {w, h, 1}, 0, 0}, &tk)
                  .ok() &&
              cl->End().ok();
    if (ok) {
        rhi::SubmissionToken tok{};
        std::array<rhi::CommandList*, 1> lists{cl};
        ok = dev.GetQueue(rhi::QueueType::Graphics)->Submit({lists}, &tok).ok() &&
             dev.GetReadbackManager()->Register(tok, tk).ok();
        if (ok) {
            std::vector<std::byte> raw(static_cast<size_t>(bytes));
            ok = dev.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
            (void)dev.WaitForToken(tok, 5000000000ull);
            if (ok) {
                std::memcpy(outRgba.data(), raw.data(), std::min(outRgba.size(), raw.size()));
            }
        }
    }
    (void)dev.Destroy(clH);
    (void)dev.Destroy(rb);
    return ok;
}

void CheckNoValidationErrors(rhi::Device& dev, const char* phase) {
    auto diags = dev.GetDebugLayer()->GetRecentDiagnostics();
    uint32_t errs = 0;
    for (const auto& d : diags) {
        if (d.severity == rhi::Severity::Error) {
            std::cerr << "[ValidationError][" << phase << "] " << d.message << "\n";
            ++errs;
        }
    }
    CHECK(errs == 0u);
}

double MeanLuma(const std::vector<uint8_t>& rgba) {
    const size_t n = rgba.size() / 4;
    if (n == 0) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        sum += 0.2126 * rgba[i * 4 + 0] + 0.7152 * rgba[i * 4 + 1] + 0.0722 * rgba[i * 4 + 2];
    }
    return sum / static_cast<double>(n);
}

double MeanAbsDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    const size_t n = std::min(a.size(), b.size()) / 4;
    if (n == 0) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        sum += std::abs(static_cast<double>(a[i * 4 + 0]) - static_cast<double>(b[i * 4 + 0]));
        sum += std::abs(static_cast<double>(a[i * 4 + 1]) - static_cast<double>(b[i * 4 + 1]));
        sum += std::abs(static_cast<double>(a[i * 4 + 2]) - static_cast<double>(b[i * 4 + 2]));
    }
    return sum / (static_cast<double>(n) * 3.0);
}

double MeanChroma(const std::vector<uint8_t>& rgba) {
    const size_t n = rgba.size() / 4;
    if (n == 0) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double r = rgba[i * 4 + 0];
        const double g = rgba[i * 4 + 1];
        const double b = rgba[i * 4 + 2];
        sum += std::max({r, g, b}) - std::min({r, g, b});
    }
    return sum / static_cast<double>(n);
}

std::unique_ptr<rhi::Device> CreateVulkanTestDevice() {
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableDebugLayer = true;
    dd.enableStats = true;
    dd.appName = "test_m12_ssr_csm_clustered";
    const rhi::QueueType qs[2] = {rhi::QueueType::Graphics, rhi::QueueType::Compute};
    dd.requestedQueues = qs;

    std::unique_ptr<rhi::Device> dev;
    rhi::Result r = rhi::CreateDevice(dd, dev);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        dd.requestedQueues = {};
        r = rhi::CreateDevice(dd, dev);
    }
    if (!r.ok()) {
        std::cout << "[INFO] Vulkan unavailable, skipping Vulkan M12 tests: " << r.message << "\n";
        return nullptr;
    }
    return dev;
}

void TestVulkanCsmShadows(rhi::Device& dev) {
    std::cout << "--- [M12-1] 3-Cascade CSM Shadow Maps (Non-RT Universal Soft Shadows) ---\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 160;
    rhi::Handle<rhi::Texture> tex = CreateTargetTex(dev, kW, kH, "M12CsmTarget");

    auto renderOnce = [&](bool enableCsm, bool enableRt, bool preferCsm,
                          renderer::DebugViewMode mode, std::vector<uint8_t>& outPx,
                          renderer::SceneRendererStats& outStats) {
        renderer::SceneRendererConfig cfg{};
        cfg.enableBindlessMaterials = true;
        cfg.enableRayTracedShadows = enableRt;
        cfg.enableCsmShadows = enableCsm;
        cfg.preferCsmOverRayQuery = preferCsm;
        cfg.csmMapSize = 512;
        cfg.enableIbl = true;
        cfg.enableSkybox = true;
        cfg.enableSrgbTextures = true;
        cfg.enableHudOverlay = false;
        cfg.debugView = mode;
        cfg.gltfModelPath = "engine/assets/models/gltf_materials_showcase.glb";

        renderer::SceneRenderer sr(dev, {}, cfg);
        CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok());
        sr.GetCamera().SetPosition(2.4f, 3.4f, 8.6f);
        sr.GetCamera().SetAngles(-0.26f, -0.28f);

        rhi::SubmissionToken tok{};
        for (uint64_t f = 0; f < 2; ++f) {
            CHECK(sr.RenderToTexture(f, 0.016f, tex, rhi::ResourceState::CopySrc, &tok).ok());
            if (tok.IsValid()) CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
        }
        outStats = sr.GetLastFrameStats();
        CHECK(ReadbackRgba8(dev, tex, kW, kH, outPx));
        sr.ShutdownResources();
    };

    std::vector<uint8_t> pxNoShadow, pxCsm, pxCsmShadowView, pxPreferCsm;
    renderer::SceneRendererStats stNo{}, stCsm{}, stShadow{}, stPrefer{};
    renderOnce(false, false, false, renderer::DebugViewMode::Final, pxNoShadow, stNo);
    renderOnce(true, false, false, renderer::DebugViewMode::Final, pxCsm, stCsm);
    renderOnce(true, false, false, renderer::DebugViewMode::Shadow, pxCsmShadowView, stShadow);
    renderOnce(true, true, true, renderer::DebugViewMode::Final, pxPreferCsm, stPrefer);

    CHECK(!stNo.csmShadowsActive);
    CHECK(stCsm.csmShadowsActive);
    CHECK(!stCsm.rayTracedShadowsActive);
    CHECK(stPrefer.csmShadowsActive);

    const double noLuma = MeanLuma(pxNoShadow);
    const double csmLuma = MeanLuma(pxCsm);
    const double csmDiff = MeanAbsDiff(pxNoShadow, pxCsm);
    uint32_t darkenedPx = 0;
    for (size_t i = 0; i < pxCsm.size() / 4; ++i) {
        const double l0 = 0.2126 * pxNoShadow[i * 4] + 0.7152 * pxNoShadow[i * 4 + 1] +
                          0.0722 * pxNoShadow[i * 4 + 2];
        const double l1 =
            0.2126 * pxCsm[i * 4] + 0.7152 * pxCsm[i * 4 + 1] + 0.0722 * pxCsm[i * 4 + 2];
        if (l0 - l1 > 12.0) ++darkenedPx;
    }

    uint32_t darkShadowMaskPx = 0;
    uint32_t litShadowMaskPx = 0;
    for (size_t i = 0; i < pxCsmShadowView.size() / 4; ++i) {
        const uint8_t r = pxCsmShadowView[i * 4];
        const uint8_t b = pxCsmShadowView[i * 4 + 2];
        // Exclude dark slate sky backdrop (approx 25,30,41)
        const bool isSky = (b > r + 6 && r < 45);
        if (isSky) continue;
        if (r < 140) ++darkShadowMaskPx;
        if (r > 210) ++litShadowMaskPx;
    }

    std::cout << "  CSM NoShadowLuma=" << noLuma << " CsmLuma=" << csmLuma
              << " diff=" << csmDiff << " darkenedPx=" << darkenedPx
              << " shadowView(dark=" << darkShadowMaskPx << ", lit=" << litShadowMaskPx << ")\n";
    CHECK(csmLuma < noLuma);
    CHECK(csmDiff > 0.6);
    CHECK(darkenedPx >= 200u);
    CHECK(darkShadowMaskPx >= 150u);
    CHECK(litShadowMaskPx >= 500u);
    CHECK(MeanAbsDiff(pxCsm, pxPreferCsm) < 1.0);

    CheckNoValidationErrors(dev, "M12-1 CSM");
    CHECK(dev.Destroy(tex).ok());
    CHECK(dev.WaitIdle().ok());
}

void TestVulkanClusteredLighting(rhi::Device& dev) {
    std::cout << "--- [M12-2] Clustered Forward+ (64 Dynamic Point+Spot Lights + Heatmap) ---\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 160;
    rhi::Handle<rhi::Texture> tex = CreateTargetTex(dev, kW, kH, "M12ClusterTarget");

    renderer::SceneRendererConfig cfg{};
    cfg.enableBindlessMaterials = true;
    cfg.enableClusteredLighting = true;
    cfg.enableIbl = false;
    cfg.enableSkybox = true;
    cfg.enableSrgbTextures = true;
    cfg.enableHudOverlay = false;
    cfg.gltfModelPath = "engine/assets/models/gltf_materials_showcase.glb";

    // 先构造 0 光源基线（传空 vector 会生成默认 24 盏，所以传 1 盏零强度光源作为黑暗基线）
    cfg.initialClusterLights = {
        renderer::passes::ClusterLightGpu::MakePoint(0.0f, 50.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f),
    };

    renderer::SceneRenderer sr(dev, {}, cfg);
    CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok());
    CHECK(sr.IsClusteredLightingActive());
    sr.GetCamera().SetPosition(0.0f, 3.6f, 8.8f);
    sr.GetCamera().SetAngles(0.0f, -0.32f);

    uint64_t f = 0;
    auto renderCapture = [&](std::vector<uint8_t>& outPx) {
        rhi::SubmissionToken tok{};
        for (int k = 0; k < 2; ++k) {
            CHECK(sr.RenderToTexture(f++, 0.016f, tex, rhi::ResourceState::CopySrc, &tok).ok());
            if (tok.IsValid()) CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
        }
        CHECK(ReadbackRgba8(dev, tex, kW, kH, outPx));
    };

    std::vector<uint8_t> pxDark, pxMany64, pxSpotHit, pxSpotMiss, pxHeatmap;
    renderCapture(pxDark);

    // 动态注入 64 盏点光源 + 聚光灯（远超传统 16 盏上限）
    std::vector<renderer::passes::ClusterLightGpu> lights64;
    lights64.reserve(64);
    for (uint32_t i = 0; i < 64u; ++i) {
        const float ang = static_cast<float>(i) * (2.0f * 3.14159265f / 64.0f);
        const float rad = 2.0f + 3.5f * (static_cast<float>(i % 4u) / 3.0f);
        const float px = std::cos(ang) * rad;
        const float pz = std::sin(ang) * rad;
        const float py = 1.6f + 1.2f * (static_cast<float>((i / 4u) % 3u) * 0.5f);
        const float cr = 0.5f + 0.5f * std::sin(ang * 2.0f);
        const float cg = 0.5f + 0.5f * std::sin(ang * 2.0f + 2.1f);
        const float cb = 0.5f + 0.5f * std::sin(ang * 2.0f + 4.2f);
        if (i % 4u == 0u) {
            lights64.push_back(renderer::passes::ClusterLightGpu::MakeSpot(
                px, py + 2.5f, pz, 12.0f, -px * 0.3f, -1.0f, -pz * 0.3f, 20.0f, 38.0f, cr, cg, cb,
                16.0f));
        } else {
            lights64.push_back(
                renderer::passes::ClusterLightGpu::MakePoint(px, py, pz, 5.5f, cr, cg, cb, 4.5f));
        }
    }
    sr.SetClusterLights(lights64);
    renderCapture(pxMany64);
    CHECK(sr.GetLastFrameStats().activeClusterLightCount == 64u);

    // 捕获 LightClusterHeatmap 调试视图
    sr.SetDebugViewMode(renderer::DebugViewMode::LightClusterHeatmap);
    renderCapture(pxHeatmap);
    sr.SetDebugViewMode(renderer::DebugViewMode::Final);

    // 单独测试 SpotLight 方向锥衰减：正对地板中心 vs 背向天空
    std::vector<renderer::passes::ClusterLightGpu> spotDown = {
        renderer::passes::ClusterLightGpu::MakeSpot(0.0f, 3.2f, 1.5f, 16.0f, 0.0f, -1.0f, 0.0f,
                                                    24.0f, 42.0f, 1.0f, 0.06f, 0.04f, 65.0f),
    };
    sr.SetClusterLights(spotDown);
    renderCapture(pxSpotHit);

    std::vector<renderer::passes::ClusterLightGpu> spotUp = {
        renderer::passes::ClusterLightGpu::MakeSpot(0.0f, 3.2f, 1.5f, 16.0f, 0.0f, 1.0f, 0.0f,
                                                    24.0f, 42.0f, 1.0f, 0.06f, 0.04f, 65.0f),
    };
    sr.SetClusterLights(spotUp);
    renderCapture(pxSpotMiss);

    double spotFootprintRedHit = 0.0;
    double spotFootprintRedMiss = 0.0;
    double maxSpotRedBoost = 0.0;
    uint32_t spotFootprintPx = 0;
    for (uint32_t y = kH / 2; y < kH; ++y) {
        for (uint32_t x = kW / 4; x < (kW * 3) / 4; ++x) {
            const size_t o = (static_cast<size_t>(y) * kW + x) * 4u;
            const double rh = pxSpotHit[o + 0];
            const double rm = pxSpotMiss[o + 0];
            spotFootprintRedHit += rh;
            spotFootprintRedMiss += rm;
            maxSpotRedBoost = std::max(maxSpotRedBoost, rh - rm);
            ++spotFootprintPx;
        }
    }
    const double spotHitR = spotFootprintRedHit / std::max(1u, spotFootprintPx);
    const double spotMissR = spotFootprintRedMiss / std::max(1u, spotFootprintPx);

    const double darkLuma = MeanLuma(pxDark);
    const double manyLuma = MeanLuma(pxMany64);
    const double manyDiff = MeanAbsDiff(pxDark, pxMany64);
    const double heatChroma = MeanChroma(pxHeatmap);

    std::cout << "  Clustered64: DarkLuma=" << darkLuma << " Many64Luma=" << manyLuma
              << " diff=" << manyDiff << " | SpotFloorR(down=" << spotHitR
              << ", up=" << spotMissR << ", maxBoost=" << maxSpotRedBoost
              << ") | HeatmapChroma=" << heatChroma << "\n";

    CHECK(manyLuma > darkLuma + 5.0);
    CHECK(manyDiff > 6.0);
    CHECK(spotHitR > spotMissR + 5.0);
    CHECK(maxSpotRedBoost > 20.0);
    CHECK(heatChroma > 15.0);

    CheckNoValidationErrors(dev, "M12-2 ClusteredLighting");
    sr.ShutdownResources();
    CHECK(dev.Destroy(tex).ok());
    CHECK(dev.WaitIdle().ok());
}

void TestVulkanHiZSsrAndFullStack(rhi::Device& dev) {
    std::cout << "--- [M12-3] Hi-Z Screen-Space Reflections (SSR) + Full M12 Stack & Resize ---\n";
    constexpr uint32_t kW1 = 256;
    constexpr uint32_t kH1 = 160;
    constexpr uint32_t kW2 = 320;
    constexpr uint32_t kH2 = 200;
    rhi::Handle<rhi::Texture> tex1 = CreateTargetTex(dev, kW1, kH1, "M12SsrTarget1");
    rhi::Handle<rhi::Texture> tex2 = CreateTargetTex(dev, kW2, kH2, "M12SsrTarget2");

    auto renderSsrToggle = [&](bool enableSsr, renderer::DebugViewMode mode,
                               std::vector<uint8_t>& outPx) {
        renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.gltfModelPath = "engine/assets/models/gltf_materials_showcase.glb";
        cfg.enableHiZOcclusionCulling = true;
        cfg.enableIbl = true;
        cfg.enableSkybox = true;
        cfg.enableNormalMapping = true;
        cfg.enableSrgbTextures = true;
        cfg.enableMipmaps = true;
        cfg.enableGtao = true;
        cfg.enableCsmShadows = true;
        cfg.enableClusteredLighting = true;
        cfg.enableSsr = enableSsr;
        cfg.enableAutoExposure = false;
        cfg.enableTaa = false;
        cfg.enableHudOverlay = false;
        cfg.debugView = mode;

        renderer::SceneRenderer sr(dev, {}, cfg);
        CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok());
        CHECK(sr.IsSsrActive() == enableSsr);
        sr.GetCamera().SetPosition(2.8f, 2.2f, 8.2f);
        sr.GetCamera().SetAngles(-0.32f, -0.18f);

        rhi::SubmissionToken tok{};
        for (uint64_t f = 0; f < 3; ++f) {
            CHECK(sr.RenderToTexture(f, 0.016f, tex1, rhi::ResourceState::CopySrc, &tok).ok());
            if (tok.IsValid()) CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
        }
        CHECK(ReadbackRgba8(dev, tex1, kW1, kH1, outPx));
        sr.ShutdownResources();
    };

    std::vector<uint8_t> pxNoSsr, pxSsr, pxSsrDebug;
    renderSsrToggle(false, renderer::DebugViewMode::Final, pxNoSsr);
    renderSsrToggle(true, renderer::DebugViewMode::Final, pxSsr);
    renderSsrToggle(true, renderer::DebugViewMode::Ssr, pxSsrDebug);

    const double ssrDiff = MeanAbsDiff(pxNoSsr, pxSsr);
    uint32_t changedReflPx = 0;
    for (size_t i = 0; i < pxSsr.size() / 4; ++i) {
        const double d =
            std::abs(static_cast<double>(pxSsr[i * 4 + 0]) - static_cast<double>(pxNoSsr[i * 4 + 0])) +
            std::abs(static_cast<double>(pxSsr[i * 4 + 1]) - static_cast<double>(pxNoSsr[i * 4 + 1])) +
            std::abs(static_cast<double>(pxSsr[i * 4 + 2]) - static_cast<double>(pxNoSsr[i * 4 + 2]));
        if (d > 15.0) ++changedReflPx;
    }

    uint32_t brightSsrPx = 0;
    double maxSsrLuma = 0.0;
    for (size_t i = 0; i < pxSsrDebug.size() / 4; ++i) {
        const double l = 0.2126 * pxSsrDebug[i * 4] + 0.7152 * pxSsrDebug[i * 4 + 1] +
                         0.0722 * pxSsrDebug[i * 4 + 2];
        maxSsrLuma = std::max(maxSsrLuma, l);
        if (l > 70.0) ++brightSsrPx;
    }

    std::cout << "  Hi-Z SSR: diffVsNoSsr=" << ssrDiff << " changedReflPx=" << changedReflPx
              << " | SsrDebugView(maxLuma=" << maxSsrLuma << ", brightPx=" << brightSsrPx << ")\n";
    CHECK(ssrDiff > 0.3);
    CHECK(changedReflPx >= 250u);
    CHECK(maxSsrLuma > 80.0);
    CHECK(brightSsrPx >= 200u);

    // 全量 M12+M11+M10 极限全栈 + OnResize + GpuProfiler 稳定性验证
    {
        renderer::SceneRendererConfig full = renderer::SceneRendererConfig::HighEnd();
        full.gltfModelPath = "engine/assets/models/gltf_materials_showcase.glb";
        full.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
        full.enableHiZOcclusionCulling = true;
        full.enableTwoPhaseHiZ = true;
        full.enableGpuStatsReadback = true;
        full.enableIbl = true;
        full.enableSkybox = true;
        full.enableNormalMapping = true;
        full.enableSoftShadows = true;
        full.enableBloom = true;
        full.enableTaa = true;
        full.enableSrgbTextures = true;
        full.enableMipmaps = true;
        full.enableGtao = true;
        full.enableAutoExposure = true;
        full.enableCsmShadows = true;
        full.preferCsmOverRayQuery = true;
        full.enableClusteredLighting = true;
        full.enableSsr = true;
        full.enableGpuProfiler = true;
        full.showProfilerHud = true;
        full.enableHudOverlay = true;

        renderer::SceneRenderer sr(dev, {}, full);
        CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok());
        rhi::SubmissionToken tok{};
        for (uint64_t f = 0; f < 4; ++f) {
            CHECK(sr.RenderToTexture(f, 0.016f, tex1, rhi::ResourceState::CopySrc, &tok).ok());
            if (tok.IsValid()) CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
        }
        sr.OnResize(kW2, kH2);
        for (uint64_t f = 4; f < 9; ++f) {
            CHECK(sr.RenderToTexture(f, 0.016f, tex2, rhi::ResourceState::CopySrc, &tok).ok());
            if (tok.IsValid()) CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
        }
        const auto st = sr.GetLastFrameStats();
        CHECK(st.csmShadowsActive);
        CHECK(st.clusteredLightingActive);
        CHECK(st.ssrActive);
        CHECK(st.externalHdrEnvActive);
        CHECK(st.graph.livePasses >= 18u);
        if (dev.GetCaps().timestampQuery) {
            CHECK(sr.GetLastGpuProfile().valid);
            std::cout << "  Full M12 Ultra Stack: LivePasses=" << st.graph.livePasses
                      << " GpuMs=" << st.gpuTotalMs << "ms ClusterLights="
                      << st.activeClusterLightCount << "\n";
        }
        sr.ShutdownResources();
    }

    CheckNoValidationErrors(dev, "M12-3 SSR & FullStack");
    CHECK(dev.Destroy(tex1).ok());
    CHECK(dev.Destroy(tex2).ok());
    CHECK(dev.WaitIdle().ok());
}

}  // namespace

int main() {
    if (auto vkDev = CreateVulkanTestDevice()) {
        std::cout << "Adapter: " << vkDev->GetAdapterInfo().name << "\n";
        TestVulkanCsmShadows(*vkDev);
        TestVulkanClusteredLighting(*vkDev);
        TestVulkanHiZSsrAndFullStack(*vkDev);
        CHECK(vkDev->Shutdown().ok());
    }

    std::cout << "=== M12 SSR, CSM & Clustered Lighting Summary: " << gPass << " passed, " << gFail
              << " failed ===\n";
    return (gFail == 0) ? 0 : 1;
}
