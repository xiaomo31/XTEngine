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

bool RenderAndReadback(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t width,
                       uint32_t height, uint64_t& frameIndex, uint32_t warmupFrames,
                       float dtSeconds, ReadbackImage& outImg) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "M23TargetTex";

    rhi::Handle<rhi::Texture> tex{};
    if (!device.CreateTexture(td, tex).ok()) return false;

    rhi::SubmissionToken lastTok{};
    for (uint32_t i = 0; i < warmupFrames; ++i) {
        if (!sr.RenderToTexture(frameIndex++, dtSeconds, tex, rhi::ResourceState::CopySrc, &lastTok)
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
    rbDesc.debugName = "M23ReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M23CopyCL";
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
                     ->Submit({sub, {}, "M23Readback"}, &tok)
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

double MeanLumaRegion(const ReadbackImage& img, uint32_t yStart, uint32_t yEnd) {
    const uint32_t y0 = std::min(yStart, img.height);
    const uint32_t y1 = std::min(yEnd, img.height);
    double sum = 0.0;
    size_t cnt = 0;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = 0; x < img.width; ++x) {
            const size_t i = (static_cast<size_t>(y) * img.width + x) * 4u;
            sum += 0.2126 * img.rgba[i + 0] + 0.7152 * img.rgba[i + 1] + 0.0722 * img.rgba[i + 2];
            ++cnt;
        }
    }
    return cnt > 0 ? (sum / static_cast<double>(cnt)) : 0.0;
}

double MeanRgbDiffRegion(const ReadbackImage& a, const ReadbackImage& b, uint32_t yStart,
                         uint32_t yEnd) {
    if (a.width != b.width || a.height != b.height || a.rgba.size() != b.rgba.size()) return 999.0;
    const uint32_t y0 = std::min(yStart, a.height);
    const uint32_t y1 = std::min(yEnd, a.height);
    double sum = 0.0;
    size_t cnt = 0;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = 0; x < a.width; ++x) {
            const size_t i = (static_cast<size_t>(y) * a.width + x) * 4u;
            sum += (std::abs(double(a.rgba[i + 0]) - double(b.rgba[i + 0])) +
                    std::abs(double(a.rgba[i + 1]) - double(b.rgba[i + 1])) +
                    std::abs(double(a.rgba[i + 2]) - double(b.rgba[i + 2]))) /
                   3.0;
            ++cnt;
        }
    }
    return cnt > 0 ? (sum / static_cast<double>(cnt)) : 0.0;
}

void TestM23OceanFftToggleAndWaveMotion(rhi::Device& device) {
    std::cout << "[M23-1] Testing GPU Compute 2D FFT Ocean toggle & wave propagation...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;
    rhi::Handle<rhi::SwapChain> sc{};

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.instanceCount = 24;
    cfg.enableHudOverlay = false;
    cfg.enableSkybox = true;
    cfg.enableAtmosphere = true;
    cfg.enableOcean = false;
    cfg.oceanWaterLevel = 0.0f;
    cfg.oceanWindSpeed = 14.0f;
    cfg.oceanChoppiness = 1.35f;
    cfg.oceanWaveAmplitude = 1.15f;
    cfg.enableTaa = false;
    cfg.enableAutoExposure = false;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 22.0f;

    renderer::SceneRenderer sr(device, sc, cfg);
    EXPECT_OK(sr.Initialize(), "SceneRenderer::Initialize M23-1");
    sr.GetCamera().SetPosition(0.0f, 3.8f, 12.0f);
    sr.GetCamera().SetAngles(0.0f, -0.24f);

    ReadbackImage dryImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, 1.0f / 60.0f, dryImg),
                "Render ocean OFF");
    EXPECT_TRUE(!sr.GetLastFrameStats().oceanActive, "Ocean must be OFF initially");

    EXPECT_TRUE(sr.SetOceanEnabled(true), "Live zero-rebuild toggle Ocean ON");
    ReadbackImage oceanT0{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, 1.0f / 60.0f, oceanT0),
                "Render ocean ON (t0)");
    EXPECT_TRUE(sr.GetLastFrameStats().oceanActive, "Ocean must be active after ON");

    // 推进 FFT 海洋色散时间 0.8s，验证海浪确实随时间演进
    ReadbackImage oceanT1{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 10, 0.08f, oceanT1),
                "Render ocean ON (t1 after wave evolution)");

    const double offVsOnDiff = MeanRgbDiffRegion(dryImg, oceanT0, kH / 2, kH);
    const double waveAnimDiff = MeanRgbDiffRegion(oceanT0, oceanT1, kH / 2, kH);
    const double oceanLuma = MeanLumaRegion(oceanT1, kH / 2, kH);

    std::cout << "  [M23-1] Diff(Off-On)=" << offVsOnDiff << ", WaveMotionDiff=" << waveAnimDiff
              << ", OceanLuma=" << oceanLuma << "\n";

    EXPECT_TRUE(offVsOnDiff > 15.0, "Physical ocean must visibly cover lower viewport");
    EXPECT_TRUE(waveAnimDiff > 2.0, "FFT dispersion must visibly animate ocean waves over time");
    EXPECT_TRUE(oceanLuma > 10.0 && oceanLuma < 245.0, "Ocean luminance must be well-exposed");

    sr.ShutdownResources();
    (void)device.WaitIdle();
}

void TestM23WindSpectrumResponseAndWaterDebugView(rhi::Device& device) {
    std::cout << "[M23-2] Testing dynamic Phillips wind spectrum re-bake, turbidity & WATER debug view...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;
    rhi::Handle<rhi::SwapChain> sc{};

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.instanceCount = 24;
    cfg.enableHudOverlay = false;
    cfg.enableSkybox = true;
    cfg.enableAtmosphere = true;
    cfg.enableOcean = true;
    cfg.oceanWaterLevel = 0.0f;
    cfg.enableTaa = false;
    cfg.enableAutoExposure = false;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 28.0f;

    renderer::SceneRenderer sr(device, sc, cfg);
    EXPECT_OK(sr.Initialize(), "SceneRenderer::Initialize M23-2");
    sr.GetCamera().SetPosition(0.0f, 3.8f, 12.0f);
    sr.GetCamera().SetAngles(0.0f, -0.24f);

    // 1. 平静泻湖（低风速 + 低浑浊度）
    sr.SetOceanParams(0.0f, 4.0f, 0.35f, 0.30f, 0.40f);
    ReadbackImage calmImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, 0.016f, calmImg),
                "Render calm lagoon");

    // 2. 狂风怒海（高风速自动重建 Phillips H0 频谱 + 强卷曲 Jacobian 白沫 + 高浑浊度）
    sr.SetOceanParams(0.0f, 24.0f, 1.90f, 1.85f, 2.20f);
    ReadbackImage stormImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, 0.016f, stormImg),
                "Render stormy ocean");

    // 3. 第 20 种诊断视图：DebugViewMode::Water ("WATER")
    EXPECT_TRUE(std::string(renderer::DebugViewModeName(renderer::DebugViewMode::Water)) == "WATER",
                "DebugViewMode::Water name must be WATER");
    sr.SetDebugViewMode(renderer::DebugViewMode::Water);
    ReadbackImage waterDbgImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, 0.016f, waterDbgImg),
                "Render WATER debug view");

    const double calmVsStormDiff = MeanRgbDiffRegion(calmImg, stormImg, kH / 2, kH);
    const double finalVsDbgDiff = MeanRgbDiffRegion(stormImg, waterDbgImg, kH / 2, kH);
    const double dbgLuma = MeanLumaRegion(waterDbgImg, kH / 2, kH);

    std::cout << "  [M23-2] Diff(Calm-Storm)=" << calmVsStormDiff
              << ", Diff(Final-WaterDbg)=" << finalVsDbgDiff << ", WaterDbgLuma=" << dbgLuma << "\n";

    EXPECT_TRUE(calmVsStormDiff > 4.0, "Wind speed / wave amplitude / turbidity must transform ocean");
    EXPECT_TRUE(dbgLuma > 15.0, "WATER debug view must render visible height/foam/shoreline colors");
    EXPECT_TRUE(finalVsDbgDiff > 10.0, "WATER debug view must differ from Final shading");

    sr.ShutdownResources();
    (void)device.WaitIdle();
}

void TestM23FullSeaAndSkyStackResizeAndPreset(rhi::Device& device) {
    std::cout << "[M23-3] Testing Full Sea-and-Sky Stack (VisBuffer + Atmosphere + Clouds + FFT Ocean + Resize + Preset)...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;
    rhi::Handle<rhi::SwapChain> sc{};

    renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
    cfg.instanceCount = 48;
    cfg.enableVisBuffer = true;
    cfg.enableSkybox = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = true;
    cfg.enableOcean = true;
    cfg.oceanWaterLevel = -0.25f;
    cfg.oceanWindSpeed = 15.0f;
    cfg.oceanChoppiness = 1.40f;
    cfg.oceanWaveAmplitude = 1.20f;
    cfg.oceanTurbidity = 1.15f;
    cfg.enableCsmShadows = true;
    cfg.enableGtao = true;
    cfg.enableBloom = true;
    cfg.enableTaa = true;
    cfg.enableGpuProfiler = true;
    cfg.enableHudOverlay = true;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 48.0f;

    // ScenePreset JSON 往返验证 M23 字段
    cfg.debugView = renderer::DebugViewMode::Water;
    const std::string json = renderer::SerializeRenderPresetJson(cfg);
    renderer::SceneRendererConfig parsed = renderer::SceneRendererConfig::HighEnd();
    std::string err;
    EXPECT_TRUE(renderer::DeserializeRenderPresetJson(json, parsed, &err),
                "Deserialize M23 preset JSON");
    EXPECT_TRUE(parsed.enableOcean && std::abs(parsed.oceanWaterLevel - (-0.25f)) < 1e-3f &&
                    std::abs(parsed.oceanWindSpeed - 15.0f) < 1e-3f &&
                    std::abs(parsed.oceanChoppiness - 1.40f) < 1e-3f &&
                    std::abs(parsed.oceanWaveAmplitude - 1.20f) < 1e-3f &&
                    std::abs(parsed.oceanTurbidity - 1.15f) < 1e-3f &&
                    parsed.debugView == renderer::DebugViewMode::Water,
                "All M23 ocean fields & WATER debug view preserved in JSON preset");

    cfg.debugView = renderer::DebugViewMode::Final;
    renderer::SceneRenderer sr(device, sc, cfg);
    EXPECT_OK(sr.Initialize(), "SceneRenderer::Initialize M23-3");
    sr.GetCamera().SetPosition(0.0f, 3.8f, 12.0f);
    sr.GetCamera().SetAngles(0.0f, -0.15f);

    ReadbackImage noonSea{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 3, 1.0f / 60.0f, noonSea),
                "Full Sea+Sky Noon");
    const auto stNoon = sr.GetLastFrameStats();
    EXPECT_TRUE(stNoon.visBufferActive && stNoon.atmosphereActive &&
                    stNoon.volumetricCloudsActive && stNoon.oceanActive,
                "All M21+M22+M23 systems active simultaneously");

    // 切到黄金日落验证海天反射与碎金高光联动
    sr.SetSunAngles(180.0f, 4.0f);
    ReadbackImage sunsetSea{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 3, 1.0f / 60.0f, sunsetSea),
                "Full Sea+Sky Golden Sunset");
    const double noonVsSunsetDiff = MeanRgbDiffRegion(noonSea, sunsetSea, kH / 2, kH);
    EXPECT_TRUE(noonVsSunsetDiff > 10.0,
                "Ocean reflection & sun glitter must respond to Noon -> Golden Sunset transition");

    // 动态缩放验证 pooledOpaqueBgTex / pooledOceanDepthCopyTex 重建
    sr.OnResize(192, 108);
    ReadbackImage resized{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 192, 108, frameIdx, 2, 1.0f / 60.0f, resized),
                "Full Sea+Sky after OnResize(192x108)");
    const double resLuma = MeanLumaRegion(resized, 0, 108);
    EXPECT_TRUE(resLuma > 5.0, "Resized full sea-and-sky output must be non-black");

    std::cout << "  [M23-3] FullStack OK: VisBuf=1, Atmo=1, Clouds=1, Ocean=1, "
                 "Diff(NoonSea-SunsetSea)="
              << noonVsSunsetDiff << ", ResizedLuma=" << resLuma
              << ", LivePasses=" << stNoon.graph.livePasses << ", GpuMs=" << stNoon.gpuTotalMs
              << "\n";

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
    desc.appName = "TestM23FftOcean";
    const std::array<rhi::QueueType, 2> queues{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    desc.requestedQueues = queues;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(desc, device);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        desc.requestedQueues = {};
        r = rhi::CreateDevice(desc, device);
    }
    if (!r.ok() || !device) {
        std::cout << "[M23] Vulkan unavailable (" << r.message << "), skipping GPU tests.\n";
        return 0;
    }

    std::cout << "[M23] Adapter: " << device->GetAdapterInfo().name
              << " | API=" << device->GetCaps().apiVersion << "\n";

    TestM23OceanFftToggleAndWaveMotion(*device);
    TestM23WindSpectrumResponseAndWaterDebugView(*device);
    TestM23FullSeaAndSkyStackResizeAndPreset(*device);

    (void)device->WaitIdle();
    EXPECT_OK(device->Shutdown(), "Device::Shutdown");
    device.reset();

    if (gFailures > 0) {
        std::cerr << "[M23] FAILED with " << gFailures << " failure(s).\n";
        return 1;
    }
    std::cout << "=== ALL M23 GPU COMPUTE FFT PHYSICAL OCEAN TESTS PASSED ===\n";
    return 0;
}
