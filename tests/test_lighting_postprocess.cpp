#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <span>
#include <vector>

#include "renderer/scene_renderer.h"
#include "rhi/core/rhi.h"

namespace {

int gFailures = 0;

void Check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
        ++gFailures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

bool ReadbackRgbaTexture(rhi::Device& dev, rhi::Handle<rhi::Texture> tex, uint32_t w, uint32_t h,
                         std::vector<uint8_t>& outPixels) {
    const uint64_t byteCount = static_cast<uint64_t>(w) * h * 4ull;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = byteCount;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "LightingTestReadback";
    rhi::Handle<rhi::Buffer> staging{};
    if (!dev.CreateBuffer(rbDesc, staging).ok()) return false;

    rhi::Handle<rhi::CommandList> clH{};
    if (!dev.CreateCommandList({rhi::QueueType::Graphics}, clH).ok()) {
        (void)dev.Destroy(staging);
        return false;
    }
    rhi::CommandList* cl = dev.GetCommandList(clH);
    if (!cl->Begin().ok()) {
        (void)dev.Destroy(clH);
        (void)dev.Destroy(staging);
        return false;
    }

    rhi::ReadbackDesc rbd{};
    rbd.stagingBuffer = staging;
    rbd.texture = tex;
    rbd.extent = {w, h, 1};
    rhi::ReadbackTicket ticket{};
    rhi::Result r = dev.GetReadbackManager()->Enqueue(*cl, rbd, &ticket);
    if (r.ok()) r = cl->End();

    rhi::SubmissionToken tok{};
    if (r.ok()) {
        std::array<rhi::CommandList*, 1> cls{cl};
        r = dev.GetQueue(rhi::QueueType::Graphics)->Submit({cls, {}, "LightingReadback"}, &tok);
    }
    if (r.ok()) r = dev.GetReadbackManager()->Register(tok, ticket);

    outPixels.resize(byteCount);
    if (r.ok()) {
        r = dev.GetReadbackManager()->WaitFor(
            ticket, std::as_writable_bytes(std::span(outPixels)), 5000000000ull);
    }

    (void)dev.Destroy(clH);
    (void)dev.Destroy(staging);
    dev.CollectGarbage();
    return r.ok();
}

double MeanRgbDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 255.0;
    double sum = 0.0;
    size_t n = a.size() / 4;
    for (size_t i = 0; i < n; ++i) {
        sum += std::abs(static_cast<double>(a[i * 4 + 0]) - static_cast<double>(b[i * 4 + 0]));
        sum += std::abs(static_cast<double>(a[i * 4 + 1]) - static_cast<double>(b[i * 4 + 1]));
        sum += std::abs(static_cast<double>(a[i * 4 + 2]) - static_cast<double>(b[i * 4 + 2]));
    }
    return sum / static_cast<double>(n * 3);
}

std::array<double, 3> MeanRgb(const std::vector<uint8_t>& pix) {
    std::array<double, 3> m{0.0, 0.0, 0.0};
    const size_t n = pix.size() / 4;
    if (n == 0) return m;
    for (size_t i = 0; i < n; ++i) {
        m[0] += pix[i * 4 + 0];
        m[1] += pix[i * 4 + 1];
        m[2] += pix[i * 4 + 2];
    }
    m[0] /= static_cast<double>(n);
    m[1] /= static_cast<double>(n);
    m[2] /= static_cast<double>(n);
    return m;
}

bool RenderSingleConfig(rhi::Device& dev, const renderer::SceneRendererConfig& cfg, uint32_t w,
                        uint32_t h, uint32_t frames, std::vector<uint8_t>& outPix,
                        renderer::SceneRendererStats* outStats = nullptr) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {w, h, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    rhi::Handle<rhi::Texture> tex{};
    if (!dev.CreateTexture(td, tex).ok()) return false;

    renderer::SceneRenderer r(dev, {}, cfg);
    if (!r.Initialize(rhi::Format::RGBA8Unorm).ok()) {
        (void)dev.Destroy(tex);
        return false;
    }
    r.GetCamera().SetPosition(0.0f, 1.5f, 5.2f);
    r.GetCamera().SetAngles(0.0f, -0.15f);

    rhi::SubmissionToken tok{};
    for (uint32_t f = 0; f < frames; ++f) {
        if (!r.RenderToTexture(f, 0.016f, tex, rhi::ResourceState::CopySrc, &tok).ok()) {
            r.ShutdownResources();
            (void)dev.Destroy(tex);
            return false;
        }
    }
    if (!dev.WaitForToken(tok, 5000000000ull).ok()) {
        r.ShutdownResources();
        (void)dev.Destroy(tex);
        return false;
    }
    if (outStats) *outStats = r.GetLastFrameStats();
    const bool ok = ReadbackRgbaTexture(dev, tex, w, h, outPix);
    r.ShutdownResources();
    (void)dev.Destroy(tex);
    dev.CollectGarbage();
    return ok;
}

// 1. Compute IBL + TBN 法线贴图（含 Vertex 与 Meshlet 一致性校验）
void TestComputeIblAndNormalMapping(rhi::Device& dev) {
    std::cout << "[Test] 1. Compute IBL (Sky/Irr/Prefilter/BRDF LUT) & TBN Normal Mapping...\n";
    constexpr uint32_t kW = 160;
    constexpr uint32_t kH = 120;

    renderer::SceneRendererConfig baseCfg{};
    baseCfg.instanceCount = 24;
    baseCfg.enableHudOverlay = false;
    baseCfg.enableCulledDiagnosticPass = false;
    baseCfg.enableBindlessMaterials = true;

    std::vector<uint8_t> pixBase, pixIbl, pixNorm, pixIblNormVertex, pixIblNormMeshlet;
    renderer::SceneRendererStats stIbl{}, stNorm{}, stMesh{};
    CHECK(RenderSingleConfig(dev, baseCfg, kW, kH, 1, pixBase));

    auto iblCfg = baseCfg;
    iblCfg.enableIbl = true;
    iblCfg.iblIntensity = 1.25f;
    CHECK(RenderSingleConfig(dev, iblCfg, kW, kH, 1, pixIbl, &stIbl));
    CHECK(stIbl.iblActive);
    const double diffIbl = MeanRgbDiff(pixBase, pixIbl);
    std::cout << "  Compute IBL vs Base mean RGB diff = " << diffIbl << "\n";
    CHECK(diffIbl > 1.5);

    auto normCfg = baseCfg;
    normCfg.enableNormalMapping = true;
    CHECK(RenderSingleConfig(dev, normCfg, kW, kH, 1, pixNorm, &stNorm));
    CHECK(stNorm.normalMappingActive);
    const double diffNorm = MeanRgbDiff(pixBase, pixNorm);
    std::cout << "  TBN Normal Mapping vs Base mean RGB diff = " << diffNorm << "\n";
    CHECK(diffNorm > 1.0);

    // 验证 Vertex 与 Meshlet 路径在 IBL + TBN 法线贴图下的像素一致性
    if (dev.GetCaps().meshShader && dev.GetCaps().taskShader) {
        auto bothVertCfg = baseCfg;
        bothVertCfg.enableIbl = true;
        bothVertCfg.enableNormalMapping = true;
        CHECK(RenderSingleConfig(dev, bothVertCfg, kW, kH, 1, pixIblNormVertex));

        auto bothMeshCfg = bothVertCfg;
        bothMeshCfg.enableMeshletPipeline = true;
        CHECK(RenderSingleConfig(dev, bothMeshCfg, kW, kH, 1, pixIblNormMeshlet, &stMesh));
        CHECK(stMesh.meshletActive && stMesh.iblActive && stMesh.normalMappingActive);
        const double diffVm = MeanRgbDiff(pixIblNormVertex, pixIblNormMeshlet);
        std::cout << "  IBL+NormalMap Vertex vs Meshlet mean RGB diff = " << diffVm << "\n";
        CHECK(diffVm < 0.25);
    }
}

// 2. 动态多点光源 SSBO 与帧内零阻塞光源切换
void TestDynamicMultiPointLights(rhi::Device& dev) {
    std::cout << "[Test] 2. Dynamic Multi-Point-Light SSBO & Live Light Switching...\n";
    constexpr uint32_t kW = 160;
    constexpr uint32_t kH = 120;

    renderer::SceneRendererConfig baseCfg{};
    baseCfg.instanceCount = 24;
    baseCfg.enableHudOverlay = false;
    baseCfg.enableCulledDiagnosticPass = false;
    baseCfg.enableBindlessMaterials = true;

    std::vector<uint8_t> pixNoLights;
    CHECK(RenderSingleConfig(dev, baseCfg, kW, kH, 1, pixNoLights));

    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kW, kH, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    rhi::Handle<rhi::Texture> tex{};
    CHECK(dev.CreateTexture(td, tex).ok());

    auto plCfg = baseCfg;
    plCfg.enablePointLights = true;
    plCfg.initialPointLights = {
        {{0.0f, 1.2f, 2.8f, 14.0f}, {1.0f, 0.12f, 0.08f, 26.0f}},
    };

    renderer::SceneRenderer r(dev, {}, plCfg);
    CHECK(r.Initialize(rhi::Format::RGBA8Unorm).ok());
    CHECK(r.IsPointLightsActive());
    r.GetCamera().SetPosition(0.0f, 1.5f, 5.2f);
    r.GetCamera().SetAngles(0.0f, -0.15f);

    rhi::SubmissionToken tok{};
    CHECK(r.RenderToTexture(0, 0.016f, tex, rhi::ResourceState::CopySrc, &tok).ok());
    CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
    std::vector<uint8_t> pixRedLight;
    CHECK(ReadbackRgbaTexture(dev, tex, kW, kH, pixRedLight));

    // 动态切换为强青蓝色点光源（零 WaitIdle 异步更新 SSBO）
    std::array<renderer::PointLightGpu, 1> blueLight{{
        {{0.0f, 1.2f, 2.8f, 14.0f}, {0.06f, 0.35f, 1.0f, 26.0f}},
    }};
    r.SetPointLights(blueLight);
    CHECK(r.RenderToTexture(1, 0.016f, tex, rhi::ResourceState::CopySrc, &tok).ok());
    CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
    std::vector<uint8_t> pixBlueLight;
    CHECK(ReadbackRgbaTexture(dev, tex, kW, kH, pixBlueLight));

    const auto meanBase = MeanRgb(pixNoLights);
    const auto meanRed = MeanRgb(pixRedLight);
    const auto meanBlue = MeanRgb(pixBlueLight);
    std::cout << "  Mean RGB: Base=(" << meanBase[0] << "," << meanBase[1] << "," << meanBase[2]
              << ") RedLight=(" << meanRed[0] << "," << meanRed[1] << "," << meanRed[2]
              << ") BlueLight=(" << meanBlue[0] << "," << meanBlue[1] << "," << meanBlue[2]
              << ")\n";
    CHECK(meanRed[0] > meanBase[0] + 6.0);
    CHECK(meanBlue[2] > meanBase[2] + 6.0);
    CHECK(meanRed[0] > meanBlue[0] + 4.0);
    CHECK(meanBlue[2] > meanRed[2] + 4.0);

    r.ShutdownResources();
    (void)dev.Destroy(tex);
    dev.CollectGarbage();
}

// 3. 4-tap IGN 旋转泊松盘软阴影 + 3x3 深度感知双边降噪
void TestSoftShadowsAndBilateralDenoise(rhi::Device& dev) {
    std::cout << "[Test] 3. 4-Tap IGN Soft Shadows & 3x3 Depth-Aware Bilateral Denoise...\n";
    if (!dev.GetCaps().rayTracing || !dev.GetCaps().rayQuery) {
        std::cout << "  [SKIP] RayQuery unsupported\n";
        return;
    }

    constexpr uint32_t kW = 160;
    constexpr uint32_t kH = 120;

    renderer::SceneRendererConfig hardCfg{};
    hardCfg.instanceCount = 24;
    hardCfg.enableHudOverlay = false;
    hardCfg.enableCulledDiagnosticPass = false;
    hardCfg.enableBindlessMaterials = true;
    hardCfg.enableRayTracedShadows = true;
    hardCfg.enableSoftShadows = false;

    auto softCfg = hardCfg;
    softCfg.enableSoftShadows = true;
    softCfg.softShadowConeAngle = 0.085f;

    std::vector<uint8_t> pixHard, pixSoft;
    renderer::SceneRendererStats stSoft{};
    CHECK(RenderSingleConfig(dev, hardCfg, kW, kH, 1, pixHard));
    CHECK(RenderSingleConfig(dev, softCfg, kW, kH, 1, pixSoft, &stSoft));
    CHECK(stSoft.rayTracedShadowsActive);
    CHECK(stSoft.softShadowsActive);

    const double diffSoft = MeanRgbDiff(pixHard, pixSoft);
    std::cout << "  Soft+Denoised vs Hard RT Shadow mean RGB diff = " << diffSoft << "\n";
    CHECK(diffSoft > 0.25);
}

// 4. 5 级 Mip-Chain Bloom + TAA 抖动重投影 + 全特性整合与 Resize 重建验证
void TestBloomTaaAndFullStackResize(rhi::Device& dev) {
    std::cout << "[Test] 4. 5-Mip Bloom + TAA Resolve + Full-Stack Resize Stability...\n";
    constexpr uint32_t kW = 160;
    constexpr uint32_t kH = 120;

    renderer::SceneRendererConfig noBloomCfg{};
    noBloomCfg.instanceCount = 24;
    noBloomCfg.enableHudOverlay = false;
    noBloomCfg.enableCulledDiagnosticPass = false;
    noBloomCfg.enableBindlessMaterials = true;
    noBloomCfg.enableIbl = true;
    noBloomCfg.enablePointLights = true;
    noBloomCfg.initialPointLights = {
        {{0.0f, 1.4f, 2.5f, 14.0f}, {1.0f, 0.92f, 0.75f, 35.0f}},
    };

    auto bloomCfg = noBloomCfg;
    bloomCfg.enableBloom = true;
    bloomCfg.bloomThreshold = 0.45f;
    bloomCfg.bloomIntensity = 0.85f;

    std::vector<uint8_t> pixNoBloom, pixBloom;
    renderer::SceneRendererStats stBloom{};
    CHECK(RenderSingleConfig(dev, noBloomCfg, kW, kH, 1, pixNoBloom));
    CHECK(RenderSingleConfig(dev, bloomCfg, kW, kH, 1, pixBloom, &stBloom));
    CHECK(stBloom.bloomActive);

    const auto meanNoB = MeanRgb(pixNoBloom);
    const auto meanB = MeanRgb(pixBloom);
    const double diffBloom = MeanRgbDiff(pixNoBloom, pixBloom);
    std::cout << "  Bloom vs NoBloom mean RGB diff = " << diffBloom
              << " | luma boost = " << ((meanB[0] + meanB[1] + meanB[2]) -
                                        (meanNoB[0] + meanNoB[1] + meanNoB[2])) / 3.0
              << "\n";
    CHECK(diffBloom > 1.5);
    CHECK((meanB[0] + meanB[1] + meanB[2]) > (meanNoB[0] + meanNoB[1] + meanNoB[2]) + 3.0);

    // 全特性整合（IBL + NormalMap + PointLights + SoftShadows + Bloom + TAA + Two-Phase Hi-Z + Meshlet）
    renderer::SceneRendererConfig fullCfg = bloomCfg;
    fullCfg.enableNormalMapping = true;
    fullCfg.enableRayTracedShadows = true;
    fullCfg.enableSoftShadows = true;
    fullCfg.enableTaa = true;
    fullCfg.enableHiZOcclusionCulling = true;
    fullCfg.enableTwoPhaseHiZ = true;
    fullCfg.enableGpuStatsReadback = true;
    fullCfg.enableMeshletPipeline = true;

    rhi::TextureDesc td1{};
    td1.type = rhi::TextureType::Texture2D;
    td1.format = rhi::Format::RGBA8Unorm;
    td1.extent = {kW, kH, 1};
    td1.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    rhi::Handle<rhi::Texture> tex1{};
    CHECK(dev.CreateTexture(td1, tex1).ok());

    renderer::SceneRenderer full(dev, {}, fullCfg);
    CHECK(full.Initialize(rhi::Format::RGBA8Unorm).ok());
    CHECK(full.IsIblActive());
    CHECK(full.IsNormalMappingActive());
    CHECK(full.IsPointLightsActive());
    CHECK(full.IsBloomActive());
    CHECK(full.IsTaaActive());
    CHECK(full.IsHiZOcclusionActive());
    full.GetCamera().SetPosition(0.0f, 1.5f, 5.2f);
    full.GetCamera().SetAngles(0.0f, -0.15f);

    std::vector<uint8_t> pixF0, pixF4, pixF5;
    rhi::SubmissionToken tok{};
    for (uint64_t f = 0; f < 6; ++f) {
        CHECK(full.RenderToTexture(f, 0.016f, tex1, rhi::ResourceState::CopySrc, &tok).ok());
        CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
        if (f == 0) CHECK(ReadbackRgbaTexture(dev, tex1, kW, kH, pixF0));
        if (f == 4) CHECK(ReadbackRgbaTexture(dev, tex1, kW, kH, pixF4));
        if (f == 5) CHECK(ReadbackRgbaTexture(dev, tex1, kW, kH, pixF5));
    }
    const double diff45 = MeanRgbDiff(pixF4, pixF5);
    const auto stFull = full.GetLastFrameStats();
    std::cout << "  Full-Stack TAA frame4 vs frame5 diff = " << diff45
              << " | LivePasses=" << stFull.graph.livePasses
              << " gpuStatsValid=" << stFull.gpuStatsValid << "\n";
    CHECK(diff45 < 6.0);
    CHECK(stFull.gpuStatsValid);

    // 模拟窗口 Resize：重建 TAA 历史、Bloom 金字塔与 Hi-Z 金字塔且零错误继续渲染
    constexpr uint32_t kW2 = 128;
    constexpr uint32_t kH2 = 96;
    full.OnResize(kW2, kH2);
    rhi::TextureDesc td2 = td1;
    td2.extent = {kW2, kH2, 1};
    rhi::Handle<rhi::Texture> tex2{};
    CHECK(dev.CreateTexture(td2, tex2).ok());
    for (uint64_t f = 6; f < 9; ++f) {
        CHECK(full.RenderToTexture(f, 0.016f, tex2, rhi::ResourceState::CopySrc, &tok).ok());
    }
    CHECK(dev.WaitForToken(tok, 5000000000ull).ok());
    std::vector<uint8_t> pixResized;
    CHECK(ReadbackRgbaTexture(dev, tex2, kW2, kH2, pixResized));
    const auto meanResized = MeanRgb(pixResized);
    CHECK((meanResized[0] + meanResized[1] + meanResized[2]) > 20.0);

    full.ShutdownResources();
    (void)dev.Destroy(tex2);
    (void)dev.Destroy(tex1);
    dev.CollectGarbage();
}

}  // namespace

int main() {
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.enableDebugLayer = true;
    std::unique_ptr<rhi::Device> dev;
    if (!rhi::CreateDevice(dd, dev).ok()) {
        std::cout << "[SKIP] Vulkan device unavailable\n";
        return 0;
    }

    TestComputeIblAndNormalMapping(*dev);
    TestDynamicMultiPointLights(*dev);
    TestSoftShadowsAndBilateralDenoise(*dev);
    TestBloomTaaAndFullStackResize(*dev);

    if (gFailures == 0) {
        std::cout << "ALL LIGHTING, IBL, SOFT SHADOW & POST-PROCESS TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "LIGHTING & POST-PROCESS TESTS FAILED: " << gFailures << " failure(s)\n";
    return 1;
}
