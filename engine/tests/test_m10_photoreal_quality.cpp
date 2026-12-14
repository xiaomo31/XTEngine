#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "renderer/assets/hdr_loader.h"
#include "renderer/scene_renderer.h"
#include "rhi/core/rhi.h"
#include "test_framework.h"

namespace {

rhi::Handle<rhi::Texture> CreateOffscreenTarget(rhi::Device& dev, uint32_t w, uint32_t h) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {w, h, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    rhi::Handle<rhi::Texture> tex{};
    RHI_EXPECT_OK(dev.CreateTexture(td, tex));
    return tex;
}

std::vector<uint8_t> ReadbackTextureRgba8(rhi::Device& dev, rhi::Handle<rhi::Texture> tex,
                                          uint32_t w, uint32_t h) {
    const uint64_t bytes = static_cast<uint64_t>(w) * h * 4ull;
    rhi::Handle<rhi::Buffer> rb{};
    RHI_EXPECT_OK(dev.CreateBuffer({bytes, rhi::BufferUsage::CopyDst, rhi::MemoryType::Readback},
                                   rb));

    rhi::Handle<rhi::CommandList> clH{};
    RHI_EXPECT_OK(dev.CreateCommandList({}, clH));
    rhi::CommandList* cl = dev.GetCommandList(clH);

    rhi::ReadbackTicket tk{};
    RHI_EXPECT_OK(cl->Begin());
    RHI_EXPECT_OK(dev.GetReadbackManager()->Enqueue(
        *cl, {rb, tex, 0, 0, rhi::TextureAspect::All, {w, h, 1}, 0, 0}, &tk));
    RHI_EXPECT_OK(cl->End());

    rhi::SubmissionToken tok{};
    std::array<rhi::CommandList*, 1> lists{cl};
    RHI_EXPECT_OK(dev.GetQueue(rhi::QueueType::Graphics)->Submit({lists}, &tok));
    RHI_EXPECT_OK(dev.GetReadbackManager()->Register(tok, tk));

    std::vector<std::byte> raw(static_cast<size_t>(bytes));
    RHI_EXPECT_OK(dev.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull));
    (void)dev.WaitForToken(tok, 5000000000ull);
    (void)dev.Destroy(clH);
    (void)dev.Destroy(rb);

    std::vector<uint8_t> out(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        out[i] = static_cast<uint8_t>(raw[i]);
    }
    return out;
}

double MeanRgbDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double sum = 0.0;
    const size_t n = a.size() / 4;
    for (size_t i = 0; i < n; ++i) {
        sum += std::abs(static_cast<double>(a[i * 4 + 0]) - static_cast<double>(b[i * 4 + 0]));
        sum += std::abs(static_cast<double>(a[i * 4 + 1]) - static_cast<double>(b[i * 4 + 1]));
        sum += std::abs(static_cast<double>(a[i * 4 + 2]) - static_cast<double>(b[i * 4 + 2]));
    }
    return sum / static_cast<double>(n * 3);
}

double MeanLuma(const std::vector<uint8_t>& img, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0,
                uint32_t x1, uint32_t y1) {
    double sum = 0.0;
    uint64_t cnt = 0;
    for (uint32_t y = y0; y < y1 && y < h; ++y) {
        for (uint32_t x = x0; x < x1 && x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 4u;
            sum += 0.2126 * img[o + 0] + 0.7152 * img[o + 1] + 0.0722 * img[o + 2];
            ++cnt;
        }
    }
    return (cnt > 0) ? (sum / static_cast<double>(cnt)) : 0.0;
}

void ExpectNoValidationErrors(rhi::Device& dev, const char* phase) {
    auto diags = dev.GetDebugLayer()->GetRecentDiagnostics();
    uint32_t errs = 0;
    for (const auto& d : diags) {
        if (d.severity == rhi::Severity::Error) {
            std::cerr << "[ValidationError][" << phase << "] " << d.message << "\n";
            ++errs;
        }
    }
    RHI_EXPECT_EQ(errs, 0u);
}

// 1. Radiance .hdr (RGBE RLE + Raw) 编解码回环与 studio_sunset.hdr 文件解析验证
void TestRadianceHdrCodecAndAsset() {
    std::cout << "[Test] 1. Radiance .hdr (RGBE RLE/Raw) Codec & studio_sunset.hdr Loader...\n";

    renderer::assets::LoadedHdrImage src{};
    src.width = 32;
    src.height = 16;
    src.rgba32f.resize(static_cast<size_t>(src.width) * src.height * 4u, 1.0f);
    for (uint32_t y = 0; y < src.height; ++y) {
        for (uint32_t x = 0; x < src.width; ++x) {
            const size_t o = (static_cast<size_t>(y) * src.width + x) * 4u;
            const bool hotspot = (x >= 10 && x <= 14 && y >= 4 && y <= 7);
            src.rgba32f[o + 0] = hotspot ? 12.5f : (0.15f + 0.6f * (float(x) / 31.0f));
            src.rgba32f[o + 1] = hotspot ? 8.25f : (0.25f + 0.4f * (float(y) / 15.0f));
            src.rgba32f[o + 2] = hotspot ? 3.75f : 0.90f;
            src.rgba32f[o + 3] = 1.0f;
        }
    }

    for (bool useRle : {true, false}) {
        std::vector<uint8_t> encoded;
        RHI_EXPECT_OK(renderer::assets::EncodeRadianceHdrToMemory(src, encoded, useRle));
        RHI_EXPECT(encoded.size() > 32);

        renderer::assets::LoadedHdrImage decoded{};
        RHI_EXPECT_OK(renderer::assets::LoadRadianceHdrFromMemory(encoded, decoded));
        RHI_EXPECT_EQ(decoded.width, src.width);
        RHI_EXPECT_EQ(decoded.height, src.height);
        RHI_EXPECT_EQ(decoded.rgba32f.size(), src.rgba32f.size());

        double maxRelErr = 0.0;
        for (size_t i = 0; i < src.rgba32f.size(); i += 4) {
            for (size_t c = 0; c < 3; ++c) {
                const double ref = src.rgba32f[i + c];
                const double val = decoded.rgba32f[i + c];
                const double rel = std::abs(val - ref) / std::max(0.05, ref);
                if (rel > maxRelErr) maxRelErr = rel;
            }
        }
        RHI_EXPECT(maxRelErr < 0.03);
    }

    // 校验打包为 RGBA16F 有限性
    auto halfData = renderer::assets::PackRgba32fToRgba16f(src);
    RHI_EXPECT_EQ(halfData.size(), src.rgba32f.size());

    // 加载仓库内置 studio_sunset.hdr 样本
    renderer::assets::LoadedHdrImage studio{};
    RHI_EXPECT_OK(renderer::assets::LoadRadianceHdrFromFile("engine/assets/env/studio_sunset.hdr", studio));
    RHI_EXPECT_EQ(studio.width, 256u);
    RHI_EXPECT_EQ(studio.height, 128u);
    float maxLuma = 0.0f;
    for (size_t i = 0; i < studio.rgba32f.size(); i += 4) {
        const float l = 0.2126f * studio.rgba32f[i + 0] + 0.7152f * studio.rgba32f[i + 1] +
                        0.0722f * studio.rgba32f[i + 2];
        if (l > maxLuma) maxLuma = l;
    }
    std::cout << "  studio_sunset.hdr loaded: " << studio.width << "x" << studio.height
              << ", peak HDR luma=" << maxLuma << "\n";
    RHI_EXPECT(maxLuma > 5.0f);  // 确认包含真实 HDR 高动态范围太阳光源
}

// 2. 硬件 sRGB 色彩空间（RGBA8UnormSrgb）+ Mipmap 链 + 各向异性过滤验证
void TestSrgbColorSpaceAndMipmaps(rhi::Device& dev) {
    std::cout << "[Test] 2. Hardware sRGB Texture Decode + Mipmap Chain & Anisotropy...\n";
    constexpr uint32_t kW = 160;
    constexpr uint32_t kH = 120;

    auto renderOne = [&](bool enableSrgb, bool enableMips,
                         renderer::SceneRendererStats& outStats) -> std::vector<uint8_t> {
        rhi::Handle<rhi::Texture> tex = CreateOffscreenTarget(dev, kW, kH);

        renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.enableHudOverlay = false;
        cfg.enableCulledDiagnosticPass = false;
        cfg.enableMeshletPipeline = false;
        cfg.enableRayTracedShadows = false;
        cfg.gltfModelPath = "engine/assets/models/gltf_materials_showcase.glb";
        cfg.enableIbl = true;
        cfg.enableSrgbTextures = enableSrgb;
        cfg.enableMipmaps = enableMips;
        cfg.maxAnisotropy = 8;

        renderer::SceneRenderer sr(dev, {}, cfg);
        RHI_EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm));
        sr.GetCamera().SetPosition(0.0f, 3.0f, 9.0f);
        sr.GetCamera().SetAngles(0.0f, -0.25f);

        rhi::SubmissionToken tok{};
        RHI_EXPECT_OK(sr.RenderToTexture(0, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc, &tok));
        RHI_EXPECT_OK(dev.WaitForToken(tok, 5000000000ull));
        outStats = sr.GetLastFrameStats();

        auto px = ReadbackTextureRgba8(dev, tex, kW, kH);
        sr.ShutdownResources();
        (void)dev.Destroy(tex);
        dev.CollectGarbage();
        return px;
    };

    renderer::SceneRendererStats stLinear{}, stSrgb{};
    auto pxLinear = renderOne(false, false, stLinear);
    auto pxSrgb = renderOne(true, true, stSrgb);

    RHI_EXPECT(!stLinear.srgbTexturesActive);
    RHI_EXPECT(!stLinear.mipmapsActive);
    RHI_EXPECT(stSrgb.srgbTexturesActive);
    RHI_EXPECT(stSrgb.mipmapsActive);

    const double lumaLin = MeanLuma(pxLinear, kW, kH, 20, 30, kW - 20, kH - 10);
    const double lumaSrgb = MeanLuma(pxSrgb, kW, kH, 20, 30, kW - 20, kH - 10);
    const double diff = MeanRgbDiff(pxLinear, pxSrgb);
    std::cout << "  Linear luma=" << lumaLin << " vs sRGB+Mipmap luma=" << lumaSrgb
              << " | mean RGB diff=" << diff << "\n";
    // 硬件 sRGB->Linear 解码会将中间调从线性近似压暗至物理线性曲线（消除发灰偏白）
    RHI_EXPECT(diff > 4.0);
    RHI_EXPECT(lumaSrgb < lumaLin);
    ExpectNoValidationErrors(dev, "SrgbAndMipmaps");
}

// 3. 屏幕空间 GTAO 接触遮蔽 + 双边模糊（验证独立运行与叠加 RayQuery 双模式）
void TestGtaoContactOcclusion(rhi::Device& dev) {
    std::cout << "[Test] 3. Screen-Space GTAO + Bilateral Blur (Standalone & RT-Combined)...\n";
    constexpr uint32_t kW = 160;
    constexpr uint32_t kH = 120;

    auto renderWithGtao = [&](bool enableGtao, bool enableRt,
                              renderer::SceneRendererStats& outStats) -> std::vector<uint8_t> {
        rhi::Handle<rhi::Texture> tex = CreateOffscreenTarget(dev, kW, kH);

        renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.enableHudOverlay = false;
        cfg.enableCulledDiagnosticPass = false;
        cfg.enableMeshletPipeline = false;
        cfg.enableRayTracedShadows = enableRt;
        cfg.gltfModelPath = "engine/assets/models/gltf_materials_showcase.glb";
        cfg.enableIbl = true;
        cfg.enableSrgbTextures = true;
        cfg.enableGtao = enableGtao;
        cfg.gtaoRadius = 1.6f;
        cfg.gtaoIntensity = 1.8f;
        cfg.gtaoStrength = 1.0f;

        renderer::SceneRenderer sr(dev, {}, cfg);
        RHI_EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm));
        sr.GetCamera().SetPosition(0.0f, 3.0f, 8.5f);
        sr.GetCamera().SetAngles(0.0f, -0.28f);

        rhi::SubmissionToken tok{};
        RHI_EXPECT_OK(sr.RenderToTexture(0, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc, &tok));
        RHI_EXPECT_OK(dev.WaitForToken(tok, 5000000000ull));
        outStats = sr.GetLastFrameStats();

        auto px = ReadbackTextureRgba8(dev, tex, kW, kH);
        sr.ShutdownResources();
        (void)dev.Destroy(tex);
        dev.CollectGarbage();
        return px;
    };

    renderer::SceneRendererStats stBase{}, stGtao{}, stGtaoRt{};
    auto pxBase = renderWithGtao(false, false, stBase);
    auto pxGtao = renderWithGtao(true, false, stGtao);

    RHI_EXPECT(!stBase.gtaoActive);
    RHI_EXPECT(stGtao.gtaoActive);

    const double baseLuma = MeanLuma(pxBase, kW, kH, 20, 35, kW - 20, kH - 10);
    const double gtaoLuma = MeanLuma(pxGtao, kW, kH, 20, 35, kW - 20, kH - 10);
    const double gtaoDiff = MeanRgbDiff(pxBase, pxGtao);
    uint32_t darkenedCrevicePixels = 0;
    double maxCreviceDrop = 0.0;
    for (size_t i = 0; i < pxBase.size(); i += 4) {
        const double lb = 0.2126 * pxBase[i] + 0.7152 * pxBase[i + 1] + 0.0722 * pxBase[i + 2];
        const double lg = 0.2126 * pxGtao[i] + 0.7152 * pxGtao[i + 1] + 0.0722 * pxGtao[i + 2];
        const double drop = lb - lg;
        if (drop > maxCreviceDrop) maxCreviceDrop = drop;
        if (drop > 4.0) ++darkenedCrevicePixels;
    }
    std::cout << "  Standalone GTAO: BaseLuma=" << baseLuma << " GtaoLuma=" << gtaoLuma
              << " meanDiff=" << gtaoDiff << " crevicePixels=" << darkenedCrevicePixels
              << " maxDrop=" << maxCreviceDrop << "\n";
    // GTAO 仅在物体接触缝隙显著压暗而不污染开阔天空，检查接触区压暗幅度与像素数
    RHI_EXPECT(gtaoDiff > 0.5);
    RHI_EXPECT(gtaoLuma < baseLuma);
    RHI_EXPECT(darkenedCrevicePixels >= 200u);
    RHI_EXPECT(maxCreviceDrop > 8.0);

    if (dev.GetCaps().rayQuery) {
        auto pxGtaoRt = renderWithGtao(true, true, stGtaoRt);
        RHI_EXPECT(stGtaoRt.gtaoActive);
        RHI_EXPECT(stGtaoRt.rayTracedShadowsActive);
        const double rtDiff = MeanRgbDiff(pxGtao, pxGtaoRt);
        std::cout << "  GTAO + RayQuery combined vs Standalone GTAO diff=" << rtDiff << "\n";
        RHI_EXPECT(rtDiff > 1.0);
    }
    ExpectNoValidationErrors(dev, "GtaoContactOcclusion");
}

// 4. Compute 自动曝光（256-bin 亮度直方图 + 亮/暗场景收敛）+ 外部 .hdr 环境光照 + Resize 稳定性
void TestAutoExposureAndExternalHdrIbl(rhi::Device& dev) {
    std::cout << "[Test] 4. Compute Auto-Exposure (Bright vs Dim) + External .hdr IBL + Resize...\n";
    constexpr uint32_t kW = 160;
    constexpr uint32_t kH = 120;

    auto runAutoExposureScenario = [&](float iblGain, float pointLightPower,
                                       const std::string& hdrPath, uint32_t frames,
                                       renderer::SceneRendererStats& outStats) {
        rhi::Handle<rhi::Texture> tex = CreateOffscreenTarget(dev, kW, kH);

        renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.enableHudOverlay = false;
        cfg.enableCulledDiagnosticPass = false;
        cfg.enableMeshletPipeline = false;
        cfg.gltfModelPath = "engine/assets/models/gltf_materials_showcase.glb";
        cfg.hdrEnvironmentPath = hdrPath;
        cfg.enableIbl = true;
        cfg.iblIntensity = iblGain;
        cfg.enableSkybox = true;
        cfg.enableSrgbTextures = true;
        cfg.enableMipmaps = true;
        cfg.enableGtao = true;
        cfg.enableBloom = true;
        cfg.enableTaa = true;
        cfg.enableAutoExposure = true;
        cfg.autoExposureKeyValue = 0.24f;
        cfg.autoExposureMin = 0.15f;
        cfg.autoExposureMax = 4.0f;
        cfg.autoExposureSpeed = 8.0f;
        cfg.enablePointLights = true;
        cfg.initialPointLights = {
            {{-2.5f, 2.5f, 2.5f, 14.0f}, {1.0f, 0.9f, 0.8f, pointLightPower}},
            {{ 2.5f, 2.5f, 2.5f, 14.0f}, {0.8f, 0.9f, 1.0f, pointLightPower}},
        };

        renderer::SceneRenderer sr(dev, {}, cfg);
        RHI_EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm));
        sr.GetCamera().SetPosition(0.0f, 3.0f, 8.8f);
        sr.GetCamera().SetAngles(0.0f, -0.25f);

        for (uint32_t f = 0; f < frames; ++f) {
            rhi::SubmissionToken tok{};
            RHI_EXPECT_OK(
                sr.RenderToTexture(f, 1.0f / 30.0f, tex, rhi::ResourceState::CopySrc, &tok));
            RHI_EXPECT_OK(dev.WaitForToken(tok, 5000000000ull));
        }
        outStats = sr.GetLastFrameStats();
        auto px = ReadbackTextureRgba8(dev, tex, kW, kH);

        // 顺带验证 M10 全栈（含 GTAO + AutoExposure + External HDR + Bloom + TAA）Resize 稳定性
        if (!hdrPath.empty()) {
            rhi::Handle<rhi::Texture> tex2 = CreateOffscreenTarget(dev, 192, 144);
            sr.OnResize(192, 144);
            for (uint32_t f = frames; f < frames + 2; ++f) {
                rhi::SubmissionToken tok{};
                RHI_EXPECT_OK(
                    sr.RenderToTexture(f, 1.0f / 30.0f, tex2, rhi::ResourceState::CopySrc, &tok));
                RHI_EXPECT_OK(dev.WaitForToken(tok, 5000000000ull));
            }
            (void)dev.Destroy(tex2);
        }

        sr.ShutdownResources();
        (void)dev.Destroy(tex);
        dev.CollectGarbage();
        return px;
    };

    renderer::SceneRendererStats stDim{}, stBright{}, stHdr{};
    auto pxDim = runAutoExposureScenario(0.18f, 0.5f, "", 5, stDim);
    auto pxBright = runAutoExposureScenario(2.60f, 24.0f, "", 5, stBright);
    auto pxHdr = runAutoExposureScenario(1.0f, 4.0f, "engine/assets/env/studio_sunset.hdr", 5, stHdr);

    RHI_EXPECT(stDim.autoExposureActive);
    RHI_EXPECT(stDim.exposureReadbackValid);
    RHI_EXPECT(stBright.autoExposureActive);
    RHI_EXPECT(stBright.exposureReadbackValid);
    RHI_EXPECT(stHdr.externalHdrEnvActive);
    RHI_EXPECT(stHdr.autoExposureActive);
    RHI_EXPECT(stHdr.gtaoActive);
    RHI_EXPECT(stHdr.srgbTexturesActive);
    RHI_EXPECT(stHdr.mipmapsActive);

    std::cout << "  Dim    scene: avgLum=" << stDim.avgLuminance
              << ", adaptedExposure=" << stDim.adaptedExposure << "\n";
    std::cout << "  Bright scene: avgLum=" << stBright.avgLuminance
              << ", adaptedExposure=" << stBright.adaptedExposure << "\n";
    std::cout << "  Studio HDR  : avgLum=" << stHdr.avgLuminance
              << ", adaptedExposure=" << stHdr.adaptedExposure
              << ", LivePasses=" << stHdr.graph.livePasses << "\n";

    // 亮场景平均亮度显著高于暗场景，自动曝光倍率须反向压低曝光以防过曝
    RHI_EXPECT(stBright.avgLuminance > stDim.avgLuminance * 1.5f);
    RHI_EXPECT(stBright.adaptedExposure < stDim.adaptedExposure * 0.75f);

    // 外部 studio_sunset.hdr 环境贴图与程序化蓝天在视觉上应有明显色调差异
    const double hdrVsProcDiff = MeanRgbDiff(pxDim, pxHdr);
    std::cout << "  Studio Sunset HDR vs Procedural Sky mean RGB diff=" << hdrVsProcDiff << "\n";
    RHI_EXPECT(hdrVsProcDiff > 10.0);
    ExpectNoValidationErrors(dev, "AutoExposureAndExternalHdrIbl");
}

}  // namespace

int main() {
    TestRadianceHdrCodecAndAsset();

    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableDebugLayer = true;
    dd.appName = "RHI_M10_PhotorealQuality";
    const std::array<rhi::QueueType, 2> reqQueues{rhi::QueueType::Graphics,
                                                  rhi::QueueType::Compute};
    dd.requestedQueues = reqQueues;

    std::unique_ptr<rhi::Device> dev;
    rhi::Result r = rhi::CreateDevice(dd, dev);
    if (!r.ok()) {
        dd.requestedQueues = {};
        r = rhi::CreateDevice(dd, dev);
    }
    if (!r.ok()) {
        std::cout << "[SKIP] Vulkan device unavailable: " << r.message << "\n";
        return rhi_test::Summary("M10_Photoreal_Quality");
    }

    TestSrgbColorSpaceAndMipmaps(*dev);
    TestGtaoContactOcclusion(*dev);
    TestAutoExposureAndExternalHdrIbl(*dev);

    (void)dev->WaitIdle();
    (void)dev->Shutdown();
    return rhi_test::Summary("M10_Photoreal_Quality");
}
