#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/scene_preset.h"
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

struct RgbStats {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    double luma = 0.0;
};

bool RenderAndReadback(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t width,
                       uint32_t height, uint64_t& frameIndex, uint32_t warmupFrames,
                       ReadbackImage& outImg) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "M22TargetTex";

    rhi::Handle<rhi::Texture> tex{};
    if (!device.CreateTexture(td, tex).ok()) return false;

    rhi::SubmissionToken lastTok{};
    for (uint32_t i = 0; i < warmupFrames; ++i) {
        if (!sr.RenderToTexture(frameIndex++, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc,
                                &lastTok)
                 .ok()) {
            (void)device.Destroy(tex);
            return false;
        }
        if (i + 1 < warmupFrames) {
            if (!device.WaitForToken(lastTok, 5000000000ull).ok()) {
                (void)device.Destroy(tex);
                return false;
            }
        }
    }
    if (!device.WaitForToken(lastTok, 5000000000ull).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    const size_t byteSize = static_cast<size_t>(width) * height * 4u;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = byteSize;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "M22ReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M22CopyCL";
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
                     ->Submit({sub, {}, "M22Readback"}, &tok)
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

RgbStats ComputeRegionRgb(const ReadbackImage& img, uint32_t yStart, uint32_t yEnd) {
    RgbStats s{};
    if (img.width == 0 || img.height == 0) return s;
    const uint32_t y0 = std::min(yStart, img.height);
    const uint32_t y1 = std::min(yEnd, img.height);
    size_t count = 0;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = 0; x < img.width; ++x) {
            const size_t idx = (static_cast<size_t>(y) * img.width + x) * 4u;
            const double r = img.rgba[idx + 0];
            const double g = img.rgba[idx + 1];
            const double b = img.rgba[idx + 2];
            s.r += r;
            s.g += g;
            s.b += b;
            s.luma += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            ++count;
        }
    }
    if (count > 0) {
        s.r /= static_cast<double>(count);
        s.g /= static_cast<double>(count);
        s.b /= static_cast<double>(count);
        s.luma /= static_cast<double>(count);
    }
    return s;
}

double MeanRgbDiffRegion(const ReadbackImage& a, const ReadbackImage& b, uint32_t yStart,
                         uint32_t yEnd) {
    if (a.width != b.width || a.height != b.height || a.rgba.size() != b.rgba.size()) return 999.0;
    const uint32_t y0 = std::min(yStart, a.height);
    const uint32_t y1 = std::min(yEnd, a.height);
    size_t count = 0;
    double sum = 0.0;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = 0; x < a.width; ++x) {
            const size_t idx = (static_cast<size_t>(y) * a.width + x) * 4u;
            sum += (std::abs(double(a.rgba[idx + 0]) - double(b.rgba[idx + 0])) +
                    std::abs(double(a.rgba[idx + 1]) - double(b.rgba[idx + 1])) +
                    std::abs(double(a.rgba[idx + 2]) - double(b.rgba[idx + 2]))) /
                   3.0;
            ++count;
        }
    }
    return count > 0 ? (sum / static_cast<double>(count)) : 0.0;
}

void TestM22AtmosphereTimeOfDayPhysics(rhi::Device& device) {
    std::cout << "[M22-1] Testing Hillaire 2020 multi-scattering atmosphere (Noon -> Sunset -> Night)...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;

    rhi::Handle<rhi::SwapChain> sc{};

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.instanceCount = 16;
    cfg.enableHudOverlay = false;
    cfg.enableSkybox = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = false;
    cfg.enableIbl = true;
    cfg.enableTaa = false;
    cfg.enableAutoExposure = false;
    cfg.sunAzimuthDeg = 180.0f;  // 太阳在 -Z 方向（正前方）
    cfg.sunElevationDeg = 55.0f;

    renderer::SceneRenderer sr(device, sc, cfg);
    EXPECT_OK(sr.Initialize(), "SceneRenderer::Initialize M22-1");

    // 相机微仰看地平线与天空（上半屏涵盖 6..38 度仰角，完整捕捉晴空蓝天与黄金日落地平线）
    sr.GetCamera().SetPosition(0.0f, 3.0f, 14.0f);
    sr.GetCamera().SetAngles(0.0f, 0.14f);

    // 1. 正午晴空（瑞利蓝天）
    ReadbackImage noonImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, noonImg), "Render Noon sky");
    const auto noonSt = sr.GetLastFrameStats();
    EXPECT_TRUE(noonSt.atmosphereActive, "Atmosphere must be active at Noon");
    const RgbStats noonSky = ComputeRegionRgb(noonImg, 0, kH / 2);

    // 2. 黄金日落（地平线低仰角：红橙色瑞利/米氏散射 + 太阳盘光晕）
    sr.SetSunAngles(180.0f, 2.0f);
    ReadbackImage sunsetImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, sunsetImg), "Render Sunset sky");
    const RgbStats sunsetSky = ComputeRegionRgb(sunsetImg, kH / 4, kH * 6 / 10);

    // 3. 星空深夜（太阳位于地平线下 -11 度）
    sr.SetSunAngles(180.0f, -11.0f);
    ReadbackImage nightImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, nightImg), "Render Night sky");
    const RgbStats nightSky = ComputeRegionRgb(nightImg, 0, kH / 2);

    // 4. 零重建热切换关闭大气 -> 恢复解析天空，再切回开启
    sr.SetSunAngles(180.0f, 3.0f);
    EXPECT_TRUE(sr.SetAtmosphereEnabled(false), "Live toggle Atmosphere OFF");
    ReadbackImage fallbackImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 1, fallbackImg),
                "Render analytical sky fallback");
    EXPECT_TRUE(!sr.GetLastFrameStats().atmosphereActive, "Atmosphere must be inactive after OFF");
    EXPECT_TRUE(sr.SetAtmosphereEnabled(true), "Live toggle Atmosphere ON");

    const double noonSunsetDiff = MeanRgbDiffRegion(noonImg, sunsetImg, 0, kH / 2);
    const double noonNightDiff = MeanRgbDiffRegion(noonImg, nightImg, 0, kH / 2);
    const double atmoVsFallbackDiff = MeanRgbDiffRegion(sunsetImg, fallbackImg, 0, kH / 2);

    std::cout << "  [M22-1] NoonSky RGB=(" << noonSky.r << "," << noonSky.g << "," << noonSky.b
              << ", L=" << noonSky.luma << ") | SunsetSky RGB=(" << sunsetSky.r << ","
              << sunsetSky.g << "," << sunsetSky.b << ", L=" << sunsetSky.luma
              << ") | NightSky L=" << nightSky.luma << " | Diff(N-S)=" << noonSunsetDiff
              << ", Diff(N-Nt)=" << noonNightDiff << ", Diff(Atmo-Fallback)=" << atmoVsFallbackDiff
              << "\n";

    EXPECT_TRUE(noonSky.b > noonSky.r + 8.0, "Noon sky must exhibit Rayleigh blue dominance (B > R)");
    EXPECT_TRUE(noonSky.luma > 30.0, "Noon sky must be well-lit");
    EXPECT_TRUE(sunsetSky.r > sunsetSky.b + 4.0,
                "Golden sunset facing sun must exhibit warm reddish-orange scattering (R > B)");
    EXPECT_TRUE(noonSunsetDiff > 15.0, "Noon vs Sunset sky must differ substantially");
    EXPECT_TRUE(nightSky.luma < noonSky.luma * 0.40, "Night sky must be significantly darker than Noon");
    EXPECT_TRUE(noonNightDiff > 25.0, "Noon vs Night sky must differ substantially");
    EXPECT_TRUE(atmoVsFallbackDiff > 2.0, "Hillaire atmosphere LUT must differ from analytical fallback");

    sr.ShutdownResources();
    (void)device.WaitIdle();
}

void TestM22VolumetricCloudsAndDebugView(rhi::Device& device) {
    std::cout << "[M22-2] Testing 3D ray-marched volumetric clouds, coverage/density, temporal stability & CLOUDS view...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;

    rhi::Handle<rhi::SwapChain> sc{};

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.instanceCount = 12;
    cfg.enableHudOverlay = false;
    cfg.enableSkybox = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = false;
    cfg.cloudCoverage = 0.62f;
    cfg.cloudDensity = 1.35f;
    cfg.cloudWindSpeed = 0.6f;
    cfg.enableTaa = false;
    cfg.enableAutoExposure = false;
    cfg.sunAzimuthDeg = 160.0f;
    cfg.sunElevationDeg = 35.0f;

    renderer::SceneRenderer sr(device, sc, cfg);
    EXPECT_OK(sr.Initialize(), "SceneRenderer::Initialize M22-2");
    sr.GetCamera().SetPosition(0.0f, 3.0f, 14.0f);
    sr.GetCamera().SetAngles(0.0f, 0.34f);

    // 1. 纯净晴空（云层关闭）
    ReadbackImage clearSky{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, clearSky), "Render clear sky");
    EXPECT_TRUE(!sr.GetLastFrameStats().volumetricCloudsActive, "Clouds should be OFF initially");

    // 2. 零重建热切换开启体积云（默认 0.62 覆盖率）
    EXPECT_TRUE(sr.SetVolumetricCloudsEnabled(true), "Live toggle Volumetric Clouds ON");
    ReadbackImage cloudsMid{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 4, cloudsMid),
                "Render volumetric clouds (mid coverage)");
    EXPECT_TRUE(sr.GetLastFrameStats().volumetricCloudsActive, "Clouds must be active after ON");

    // 3. 覆盖率动态响应测试（稀疏云 0.22 vs 浓密云 0.80）
    sr.SetCloudParams(0.22f, 0.85f, 0.0f);
    ReadbackImage cloudsSparse{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 3, cloudsSparse),
                "Render sparse volumetric clouds");

    sr.SetCloudParams(0.80f, 1.65f, 0.0f);
    ReadbackImage cloudsDenseA{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 4, cloudsDenseA),
                "Render dense volumetric clouds (converged frame A)");
    ReadbackImage cloudsDenseB{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 1, cloudsDenseB),
                "Render dense volumetric clouds (converged frame B)");

    // 4. 第 19 种诊断视图：DebugViewMode::Clouds ("CLOUDS")
    EXPECT_TRUE(std::string(renderer::DebugViewModeName(renderer::DebugViewMode::Clouds)) == "CLOUDS",
                "DebugViewMode::Clouds name must be CLOUDS");
    sr.SetDebugViewMode(renderer::DebugViewMode::Clouds);
    ReadbackImage cloudsDebugImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, cloudsDebugImg),
                "Render CLOUDS debug view");
    const RgbStats debugSky = ComputeRegionRgb(cloudsDebugImg, 0, kH / 2);

    const double clearVsCloudDiff = MeanRgbDiffRegion(clearSky, cloudsMid, 0, kH / 2);
    const double sparseVsDenseDiff = MeanRgbDiffRegion(cloudsSparse, cloudsDenseA, 0, kH / 2);
    const double temporalJitter = MeanRgbDiffRegion(cloudsDenseA, cloudsDenseB, 0, kH / 2);
    const double finalVsDebugDiff = MeanRgbDiffRegion(cloudsDenseB, cloudsDebugImg, 0, kH);

    std::cout << "  [M22-2] Diff(Clear-Clouds)=" << clearVsCloudDiff
              << ", Diff(Sparse-Dense)=" << sparseVsDenseDiff
              << ", TemporalStability=" << temporalJitter
              << ", DebugCloudsLuma=" << debugSky.luma
              << ", Diff(Final-Debug)=" << finalVsDebugDiff << "\n";

    EXPECT_TRUE(clearVsCloudDiff > 3.0, "Volumetric clouds must visibly alter the sky dome");
    EXPECT_TRUE(sparseVsDenseDiff > 2.5, "Cloud coverage/density parameters must visibly affect clouds");
    EXPECT_TRUE(temporalJitter < 10.0, "Static volumetric clouds must converge stably over frames");
    EXPECT_TRUE(debugSky.luma > 5.0, "CLOUDS debug view must visualize non-black cloud radiance");
    EXPECT_TRUE(finalVsDebugDiff > 3.0, "CLOUDS debug view must differ from Final composite");

    sr.ShutdownResources();
    (void)device.WaitIdle();
}

void TestM22FullStackVisBufferTodAndResize(rhi::Device& device) {
    std::cout << "[M22-3] Testing Full Stack (VisBuffer + Atmosphere + Volumetric Clouds + Time-of-Day + Resize + Preset)...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;

    rhi::Handle<rhi::SwapChain> sc{};

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.instanceCount = 64;
    cfg.enableVisBuffer = true;
    cfg.enableSkybox = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = true;
    cfg.enableTimeOfDayCycle = true;
    cfg.timeOfDaySpeed = 24.0f;
    cfg.enableCsmShadows = true;
    cfg.enableGtao = true;
    cfg.enableBloom = true;
    cfg.enableTaa = true;
    cfg.enableGpuProfiler = true;
    cfg.enableHudOverlay = true;
    cfg.sunElevationDeg = 20.0f;

    // 校验 ScenePreset JSON 序列化/反序列化对 M22 字段的完整往返
    cfg.debugView = renderer::DebugViewMode::Clouds;
    cfg.cloudCoverage = 0.63f;
    cfg.cloudDensity = 1.42f;
    cfg.cloudWindSpeed = 1.75f;
    const std::string json = renderer::SerializeRenderPresetJson(cfg);
    renderer::SceneRendererConfig parsedCfg = renderer::SceneRendererConfig::HighEnd();
    std::string parseErr;
    EXPECT_TRUE(renderer::DeserializeRenderPresetJson(json, parsedCfg, &parseErr),
                "Deserialize M22 preset JSON");
    EXPECT_TRUE(parsedCfg.enableAtmosphere && parsedCfg.enableVolumetricClouds &&
                    parsedCfg.enableTimeOfDayCycle,
                "M22 booleans preserved in preset JSON");
    EXPECT_TRUE(std::abs(parsedCfg.cloudCoverage - 0.63f) < 1e-3f &&
                    std::abs(parsedCfg.cloudDensity - 1.42f) < 1e-3f &&
                    std::abs(parsedCfg.cloudWindSpeed - 1.75f) < 1e-3f,
                "M22 cloud params preserved in preset JSON");
    EXPECT_TRUE(parsedCfg.debugView == renderer::DebugViewMode::Clouds,
                "DebugViewMode::Clouds preserved in preset JSON");

    cfg.debugView = renderer::DebugViewMode::Final;
    renderer::SceneRenderer sr(device, sc, cfg);
    EXPECT_OK(sr.Initialize(), "SceneRenderer::Initialize M22-3");

    ReadbackImage frameA{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 1, frameA), "FullStack frame 1");
    const auto st1 = sr.GetLastFrameStats();
    const float elev1 = st1.sunElevationDeg;

    ReadbackImage frameB{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 4, frameB), "FullStack frame 5");
    const auto st5 = sr.GetLastFrameStats();
    const float elev5 = st5.sunElevationDeg;

    EXPECT_TRUE(st5.visBufferActive, "VisBuffer active in full stack");
    EXPECT_TRUE(st5.atmosphereActive, "Atmosphere active in full stack");
    EXPECT_TRUE(st5.volumetricCloudsActive, "Volumetric clouds active in full stack");
    EXPECT_TRUE(std::abs(elev5 - elev1) > 0.2f,
                "Dynamic Time-of-Day cycle must advance sun elevation over frames");

    // 动态缩放验证半分辨率体积云 ping-pong 纹理安全重建
    sr.OnResize(192, 108);
    ReadbackImage resizedImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 192, 108, frameIdx, 2, resizedImg),
                "FullStack after OnResize(192x108)");
    const RgbStats resStats = ComputeRegionRgb(resizedImg, 0, 108);
    EXPECT_TRUE(resStats.luma > 5.0, "Resized frame must produce valid non-black output");

    std::cout << "  [M22-3] FullStack OK: VisBuf=" << st5.visBufferActive
              << ", Atmo=" << st5.atmosphereActive << ", Clouds=" << st5.volumetricCloudsActive
              << ", SunElev=" << elev1 << "->" << elev5 << " deg, ResizedLuma=" << resStats.luma
              << ", LivePasses=" << st5.graph.livePasses << ", GpuMs=" << st5.gpuTotalMs << "\n";

    sr.ShutdownResources();
    (void)device.WaitIdle();
}

}  // namespace

int main() {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Vulkan;
    desc.enableDebugLayer = true;
    desc.enableStats = true;
    desc.framesInFlight = 2;
    desc.appName = "TestM22AtmosphereClouds";
    const std::array<rhi::QueueType, 2> queues{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    desc.requestedQueues = queues;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(desc, device);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        desc.requestedQueues = {};
        r = rhi::CreateDevice(desc, device);
    }
    if (!r.ok() || !device) {
        std::cout << "[M22] Vulkan unavailable (" << r.message << "), skipping GPU tests.\n";
        return 0;
    }

    std::cout << "[M22] Adapter: " << device->GetAdapterInfo().name
              << " | API=" << device->GetCaps().apiVersion << "\n";

    TestM22AtmosphereTimeOfDayPhysics(*device);
    TestM22VolumetricCloudsAndDebugView(*device);
    TestM22FullStackVisBufferTodAndResize(*device);

    (void)device->WaitIdle();
    EXPECT_OK(device->Shutdown(), "Device::Shutdown");
    device.reset();

    if (gFailures > 0) {
        std::cerr << "[M22] FAILED with " << gFailures << " failure(s).\n";
        return 1;
    }
    std::cout << "=== ALL M22 HILLAIRE ATMOSPHERE & VOLUMETRIC CLOUDS TESTS PASSED ===\n";
    return 0;
}
