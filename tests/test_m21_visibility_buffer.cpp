#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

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
                       ReadbackImage& outImg) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "M21TargetTex";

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
    rbDesc.debugName = "M21ReadbackBuf";

    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(tex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M21CopyCL";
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
                     ->Submit({sub, {}, "M21Readback"}, &tok)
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

double MeanRgbDiff(const ReadbackImage& a, const ReadbackImage& b) {
    if (a.width != b.width || a.height != b.height || a.rgba.size() != b.rgba.size()) return 999.0;
    const size_t n = static_cast<size_t>(a.width) * a.height;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        sum += (std::abs(double(a.rgba[i * 4 + 0]) - double(b.rgba[i * 4 + 0])) +
                std::abs(double(a.rgba[i * 4 + 1]) - double(b.rgba[i * 4 + 1])) +
                std::abs(double(a.rgba[i * 4 + 2]) - double(b.rgba[i * 4 + 2]))) /
               3.0;
    }
    return n > 0 ? (sum / static_cast<double>(n)) : 0.0;
}

double MeanLuma(const ReadbackImage& img) {
    const size_t n = static_cast<size_t>(img.width) * img.height;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        sum += 0.2126 * img.rgba[i * 4 + 0] + 0.7152 * img.rgba[i * 4 + 1] +
               0.0722 * img.rgba[i * 4 + 2];
    }
    return n > 0 ? (sum / static_cast<double>(n)) : 0.0;
}

void TestM21ForwardVsVisBufferParity(rhi::Device& device) {
    std::cout << "[M21-1] Testing Forward+ vs Visibility Buffer pixel parity & live toggle...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;

    renderer::SceneRendererConfig cfg{};
    cfg.instanceCount = 48;
    cfg.enableBindlessMaterials = true;
    cfg.enableCompressedTextures = true;
    cfg.enableSrgbTextures = true;
    cfg.enableMipmaps = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enableCsmShadows = true;
    cfg.enableGtao = true;
    cfg.enableClusteredLighting = true;
    cfg.enableVisBuffer = false;
    cfg.enableHudOverlay = false;

    renderer::SceneRenderer sr(device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Init M21 parity SceneRenderer");
    EXPECT_TRUE(sr.IsVisBufferSupported(), "VisibilityBufferPass must be supported on Vulkan");

    ReadbackImage fwdImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, fwdImg), "Render Forward+");
    const auto fwdSt = sr.GetLastFrameStats();
    EXPECT_TRUE(!fwdSt.visBufferActive, "Forward+ pass should have visBufferActive=false");

    // Zero-rebuild live switch to Visibility Buffer
    EXPECT_TRUE(sr.SetVisBufferEnabled(true), "Live SetVisBufferEnabled(true) must succeed");
    ReadbackImage vbImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, vbImg), "Render VisBuffer");
    const auto vbSt = sr.GetLastFrameStats();
    EXPECT_TRUE(vbSt.visBufferActive, "Visibility Buffer pass must report visBufferActive=true");

    const double mae = MeanRgbDiff(fwdImg, vbImg);
    std::cout << "  - Forward+ luma=" << MeanLuma(fwdImg)
              << " vs VisBuffer luma=" << MeanLuma(vbImg) << " | Pixel MAE=" << mae << "/255\n";
    EXPECT_TRUE(mae < 3.5, "Visibility Buffer must closely match Forward+ pixel output (MAE < 3.5)");

    // Switch back live to Forward+ to confirm bidirectional zero-rebuild switching
    EXPECT_TRUE(sr.SetVisBufferEnabled(false), "Live SetVisBufferEnabled(false) must succeed");
    ReadbackImage fwd2Img{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 1, fwd2Img),
                "Render Forward+ after toggle back");
    EXPECT_TRUE(MeanRgbDiff(fwdImg, fwd2Img) < 1.5,
                "Toggling back to Forward+ must reproduce original render");

    sr.ShutdownResources();
}

void TestM21GltfSurfaceMrtAndVisBufDebugView(rhi::Device& device) {
    std::cout << "[M21-2] Testing glTF 2.0 Advanced PBR + Surface MRT (SSR/GI/SVGF) + VIS-BUF view...\n";
    constexpr uint32_t kW = 256;
    constexpr uint32_t kH = 144;
    uint64_t frameIdx = 0;

    renderer::SceneRendererConfig cfg{};
    cfg.gltfModelPath = "assets/models/advanced_pbr_materials_showcase.glb";
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableCsmShadows = true;
    cfg.enableSsr = true;
    cfg.enableGi = true;
    cfg.enableSvgf = true;
    cfg.enableVisBuffer = false;
    cfg.enableHudOverlay = false;

    renderer::SceneRenderer sr(device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Init M21 glTF SceneRenderer");

    ReadbackImage fwdImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 3, fwdImg), "Render glTF Forward+");

    EXPECT_TRUE(sr.SetVisBufferEnabled(true), "Switch glTF scene to Visibility Buffer");
    ReadbackImage vbImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 3, vbImg), "Render glTF VisBuffer");
    const auto vbSt = sr.GetLastFrameStats();

    const double mae = MeanRgbDiff(fwdImg, vbImg);
    std::cout << "  - glTF AdvPBR + SSR/GI/SVGF: Forward+ vs VisBuffer MAE=" << mae
              << "/255 (advMats=" << vbSt.advancedPbrMaterialCount << ")\n";
    EXPECT_TRUE(vbSt.visBufferActive && vbSt.gltfLoaded, "VisBuffer + glTF must both be active");
    EXPECT_TRUE(mae < 6.0, "glTF AdvPBR + SSR/GI VisBuffer parity MAE must be small");

    // Verify 18th Debug View: DebugViewMode::VisBuffer (per-triangle hash mosaic)
    sr.SetDebugViewMode(renderer::DebugViewMode::VisBuffer);
    ReadbackImage visViewImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, kW, kH, frameIdx, 2, visViewImg),
                "Render DebugViewMode::VisBuffer");

    std::unordered_set<uint32_t> uniqueTriColors;
    const size_t totalPx = static_cast<size_t>(kW) * kH;
    for (size_t i = 0; i < totalPx; ++i) {
        const uint8_t r = visViewImg.rgba[i * 4 + 0];
        const uint8_t g = visViewImg.rgba[i * 4 + 1];
        const uint8_t b = visViewImg.rgba[i * 4 + 2];
        if (r > 30u || g > 30u || b > 30u) {
            const uint32_t q = ((uint32_t(r) >> 3) << 10) | ((uint32_t(g) >> 3) << 5) |
                               (uint32_t(b) >> 3);
            uniqueTriColors.insert(q);
        }
    }
    std::cout << "  - VIS-BUF triangle mosaic distinct quantized colors=" << uniqueTriColors.size()
              << "\n";
    EXPECT_TRUE(uniqueTriColors.size() >= 30u,
                "VIS-BUF debug view must display distinct per-triangle colors");

    sr.ShutdownResources();
}

void TestM21Stress10kLodTwoPhaseHiZAndResize(rhi::Device& device) {
    std::cout << "[M21-3] Testing 10,000-inst LOD + Two-Phase Hi-Z + VisBuffer benchmark & Resize...\n";
    uint64_t frameIdx = 0;

    renderer::SceneRendererConfig cfg{};
    cfg.enableStressScene = true;
    cfg.instanceCount = 10000;
    cfg.enableLod = true;
    cfg.enableCompressedTextures = true;
    cfg.enableSrgbTextures = true;
    cfg.enableMipmaps = true;
    cfg.enableBindlessMaterials = true;
    cfg.enableHiZOcclusionCulling = true;
    cfg.enableTwoPhaseHiZ = true;
    cfg.enableGpuStatsReadback = true;
    cfg.enableCsmShadows = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableGpuProfiler = true;
    cfg.enableVisBuffer = false;
    cfg.enableHudOverlay = false;

    renderer::SceneRenderer sr(device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "Init M21 10K stress SceneRenderer");

    // Warm up Forward+ & collect GPU profile
    ReadbackImage fwdImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 320, 180, frameIdx, 5, fwdImg),
                "Render 10K Forward+");
    const double fwdGpuMs = sr.GetLastFrameStats().gpuTotalMs;

    // Live switch to Visibility Buffer on the exact same 10K stress scene
    EXPECT_TRUE(sr.SetVisBufferEnabled(true), "Live switch 10K stress scene to VisBuffer");
    ReadbackImage vbImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 320, 180, frameIdx, 5, vbImg),
                "Render 10K VisBuffer");
    const auto vbSt = sr.GetLastFrameStats();
    const double vbGpuMs = vbSt.gpuTotalMs;

    const double mae = MeanRgbDiff(fwdImg, vbImg);
    std::cout << "  - 10K LOD Stress: Forward+ vs VisBuffer MAE=" << mae << "/255 | "
              << "GPU(Fwd=" << fwdGpuMs << "ms, VisBuf=" << vbGpuMs << "ms) | "
              << "LOD=" << vbSt.gpuLod0Count << "/" << vbSt.gpuLod1Count << "/" << vbSt.gpuLod2Count
              << ", HiZCulled=" << vbSt.gpuHiZCulled << "\n";

    EXPECT_TRUE(vbSt.visBufferActive && vbSt.lodActive && vbSt.hizOcclusionActive,
                "10K VisBuffer + LOD + Hi-Z must all be active");
    EXPECT_TRUE(vbSt.gpuLod0Count > 0u && vbSt.gpuLod1Count > 0u && vbSt.gpuLod2Count > 0u,
                "All 3 LOD tiers must be active in VisBuffer mode");
    EXPECT_TRUE(mae < 4.5, "10K LOD Stress VisBuffer must match Forward+ pixel output");

    // Verify LOD debug view works identically through VisBuffer (vis.g >> 30)
    sr.SetDebugViewMode(renderer::DebugViewMode::LodLevel);
    ReadbackImage lodImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 320, 180, frameIdx, 2, lodImg),
                "Render LOD debug view via VisBuffer");
    uint32_t greenPx = 0, yellowPx = 0, bluePx = 0;
    for (size_t i = 0; i < 320u * 180u; ++i) {
        const uint8_t r = lodImg.rgba[i * 4 + 0];
        const uint8_t g = lodImg.rgba[i * 4 + 1];
        const uint8_t b = lodImg.rgba[i * 4 + 2];
        if (g > 90u && g > r + 40u && g > b + 30u) ++greenPx;
        else if (r > 95u && g > 75u && b < 55u) ++yellowPx;
        else if (b > 95u && b > r + 40u && b > g + 20u) ++bluePx;
    }
    std::cout << "  - VisBuffer LOD view pixels: Green=" << greenPx << ", Yellow=" << yellowPx
              << ", Blue=" << bluePx << "\n";
    EXPECT_TRUE(greenPx > 200u && yellowPx > 200u && bluePx > 200u,
                "VisBuffer LOD view must show all 3 LOD bands (Green/Yellow/Blue)");

    // Dynamic Resize stability under Visibility Buffer
    sr.SetDebugViewMode(renderer::DebugViewMode::Final);
    sr.OnResize(400, 225);
    ReadbackImage resizeImg{};
    EXPECT_TRUE(RenderAndReadback(device, sr, 400, 225, frameIdx, 3, resizeImg),
                "Render 10K VisBuffer after OnResize");
    EXPECT_TRUE(MeanLuma(resizeImg) > 12.0, "Post-resize 10K VisBuffer render must be valid");

    sr.ShutdownResources();
}

}  // namespace

int main() {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Vulkan;
    desc.enableDebugLayer = true;
    desc.framesInFlight = 2;
    desc.appName = "test_m21_visibility_buffer";
    const std::array<rhi::QueueType, 2> queues{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    desc.requestedQueues = queues;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(desc, device);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        desc.requestedQueues = {};
        r = rhi::CreateDevice(desc, device);
    }
    if (!r.ok() || !device) {
        std::cout << "[SKIP] Vulkan device unavailable (" << r.message << ")\n";
        return 0;
    }

    std::cout << "[M21] Running Visibility Buffer suite on GPU: " << device->GetAdapterInfo().name
              << "\n";

    TestM21ForwardVsVisBufferParity(*device);
    TestM21GltfSurfaceMrtAndVisBufDebugView(*device);
    TestM21Stress10kLodTwoPhaseHiZAndResize(*device);

    (void)device->WaitIdle();
    EXPECT_OK(device->Shutdown(), "Device::Shutdown");
    device.reset();

    if (gFailures == 0) {
        std::cout << "=== ALL M21 VISIBILITY BUFFER PIPELINE TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== M21 TESTS FAILED WITH " << gFailures << " ERRORS ===\n";
    return 1;
}
