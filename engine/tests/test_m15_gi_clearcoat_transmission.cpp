#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "renderer/assets/gltf_loader.h"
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
    td.debugName = "M15TestColorTarget";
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
    rbDesc.debugName = "M15TestReadbackBuf";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(targetTex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M15TestCopyCL";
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
                 ->Submit({cls, waits, "M15TestCopySubmit"}, &copyTok)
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
    EXPECT(errs == 0u, "Zero Vulkan validation errors expected");
}

double MeanAbsRgbDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    const size_t pxCount = a.size() / 4u;
    double sum = 0.0;
    for (size_t i = 0; i < pxCount; ++i) {
        sum += std::abs(static_cast<int>(a[i * 4 + 0]) - static_cast<int>(b[i * 4 + 0]));
        sum += std::abs(static_cast<int>(a[i * 4 + 1]) - static_cast<int>(b[i * 4 + 1]));
        sum += std::abs(static_cast<int>(a[i * 4 + 2]) - static_cast<int>(b[i * 4 + 2]));
    }
    return sum / static_cast<double>(pxCount * 3u);
}

struct RgbAvg {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    double luma = 0.0;
    double chroma = 0.0;
};

RgbAvg RegionAvg(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0,
                 uint32_t x1, uint32_t y1) {
    RgbAvg out{};
    uint64_t cnt = 0;
    for (uint32_t y = y0; y < std::min(y1, h); ++y) {
        for (uint32_t x = x0; x < std::min(x1, w); ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            const double r = rgba[idx + 0];
            const double g = rgba[idx + 1];
            const double b = rgba[idx + 2];
            out.r += r;
            out.g += g;
            out.b += b;
            out.luma += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            out.chroma += std::max({r, g, b}) - std::min({r, g, b});
            ++cnt;
        }
    }
    if (cnt > 0) {
        const double inv = 1.0 / static_cast<double>(cnt);
        out.r *= inv;
        out.g *= inv;
        out.b *= inv;
        out.luma *= inv;
        out.chroma *= inv;
    }
    return out;
}

bool WritePpm(const std::string& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs << "P6\n" << w << " " << h << "\n255\n";
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
        const char rgb[3] = {static_cast<char>(rgba[i * 4 + 0]),
                             static_cast<char>(rgba[i * 4 + 1]),
                             static_cast<char>(rgba[i * 4 + 2])};
        ofs.write(rgb, 3);
    }
    return ofs.good();
}

void TestGltfM15Extensions() {
    std::cout << "[M15-1] Testing glTF 2.0 KHR_materials_clearcoat & KHR_materials_transmission parsing...\n";
    renderer::assets::LoadedSceneAsset asset;
    rhi::Result r = renderer::assets::LoadGltfFromFile(
        "engine/assets/models/gi_clearcoat_glass_showcase.glb", asset);
    EXPECT(r.ok(), "LoadGltfFromFile(gi_clearcoat_glass_showcase.glb) should succeed");
    EXPECT(asset.materials.size() == 5u, "Expected 5 materials in M15 showcase");
    if (asset.materials.size() >= 5u) {
        EXPECT(std::abs(asset.materials[1].emissiveStrength - 6.5f) < 1e-3f,
               "Cyan totem emissiveStrength == 6.5");
        EXPECT(std::abs(asset.materials[3].clearcoatFactor - 1.0f) < 1e-3f,
               "Crimson torus clearcoatFactor == 1.0");
        EXPECT(std::abs(asset.materials[3].clearcoatRoughness - 0.05f) < 1e-3f,
               "Crimson torus clearcoatRoughness == 0.05");
        EXPECT(std::abs(asset.materials[4].transmissionFactor - 0.96f) < 1e-3f,
               "Crystal orb transmissionFactor == 0.96");
        EXPECT(std::abs(asset.materials[4].ior - 1.52f) < 1e-3f,
               "Crystal orb ior == 1.52");
    }
    std::cout << "[M15-1] PASS\n";
}

void RunVulkanM15Tests(const std::string& dumpDir) {
    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Vulkan;
    devDesc.enableDebugLayer = true;
    devDesc.framesInFlight = 2;
    devDesc.appName = "M15_GI_Clearcoat_Transmission_Test";
    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(devDesc, device);
    if (!r.ok()) {
        std::cout << "[M15] SKIP: Vulkan device unavailable (" << r.message << ")\n";
        return;
    }

    const auto& caps = device->GetCaps();
    std::cout << "Adapter: " << device->GetAdapterInfo().name
              << " (bindless=" << caps.bindless << ", rayQuery=" << caps.rayQuery
              << ", meshShader=" << caps.meshShader << ")\n";

    constexpr uint32_t kW = 320;
    constexpr uint32_t kH = 240;

    // ------------------------------------------------------------------------
    // [M15-2] 实时动态 GI（独立于 SSR 运行 + 左右青/橙反向溢色 + 动态移动响应）
    // ------------------------------------------------------------------------
    std::cout << "[M15-2] Testing Real-Time Dynamic GI Color Bleeding (SSGI + RayQuery)...\n";
    {
        std::vector<uint8_t> noGiImg, withGiImg, giDebugT0, giDebugT1;
        {
            renderer::SceneRendererConfig cfg{};
            cfg.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
            cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
            cfg.enableBindlessMaterials = true;
            cfg.enableIbl = true;
            cfg.enableSkybox = true;
            cfg.enableRayTracedShadows = true;
            cfg.enableGi = false;
            cfg.enableSsr = false;
            cfg.enableAnimation = true;
            cfg.enableHudOverlay = false;
            cfg.enableCulledDiagnosticPass = false;

            renderer::SceneRenderer sr(*device, {}, cfg);
            EXPECT(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "NoGI baseline init");
            sr.GetCamera().SetPosition(0.0f, 2.3f, 6.2f);
            sr.GetCamera().SetAngles(0.0f, -0.22f);
            sr.SetAnimationTime(0.0f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, noGiImg), "NoGI frame");
            sr.ShutdownResources();
        }
        {
            renderer::SceneRendererConfig cfg{};
            cfg.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
            cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
            cfg.enableBindlessMaterials = true;
            cfg.enableIbl = true;
            cfg.enableSkybox = true;
            cfg.enableRayTracedShadows = true;
            cfg.enableGi = true;
            cfg.giIntensity = 1.25f;
            cfg.enableSsr = false;  // 显式关闭 SSR 验证 GI 独立驱动 Surface MRT
            cfg.enableAnimation = true;
            cfg.enableHudOverlay = false;
            cfg.enableCulledDiagnosticPass = false;

            renderer::SceneRenderer sr(*device, {}, cfg);
            EXPECT(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "GI enabled init");
            EXPECT(sr.IsGiActive(), "GI must be active independently of SSR");
            if (caps.rayQuery) {
                EXPECT(sr.IsGiRayQueryActive(), "RayQuery hybrid GI must activate on RT GPU");
            }

            sr.GetCamera().SetPosition(0.0f, 2.3f, 6.2f);
            sr.GetCamera().SetAngles(0.0f, -0.22f);
            sr.SetAnimationTime(0.0f);
            // 跑 2 帧让时空 GI 滤波收敛
            EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, withGiImg), "GI f0");
            sr.SetAnimationTime(0.0f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, kW, kH, withGiImg), "GI f1");

            const auto stFinal = sr.GetLastFrameStats();
            const std::string dotFinal = sr.ExportRenderGraphDot();

            // 切至 GI 调试视图，验证左侧青色溢色 vs 右侧暖橙溢色 + 动画移动响应
            sr.SetDebugViewMode(renderer::DebugViewMode::GlobalIllumination);
            sr.SetAnimationTime(0.0f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.016f, kW, kH, giDebugT0), "GI Debug t0");
            sr.SetAnimationTime(1.0f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 3, 0.016f, kW, kH, giDebugT1), "GI Debug t1");

            const double giDiff = MeanAbsRgbDiff(noGiImg, withGiImg);
            const double giAnimShift = MeanAbsRgbDiff(giDebugT0, giDebugT1);
            // 左侧画廊区域 [45..135, 110..215] 受青色自发光柱间接照明 -> B > R
            const auto leftGi = RegionAvg(giDebugT0, kW, kH, 45, 110, 135, 215);
            // 右侧画廊区域 [185..275, 110..215] 受暖橙自发光柱间接照明 -> R > B
            const auto rightGi = RegionAvg(giDebugT0, kW, kH, 185, 110, 275, 215);
            // 中央晶球区域检查折射与清漆统计
            const auto centerOrb = RegionAvg(withGiImg, kW, kH, 135, 105, 185, 165);

            std::cout << "  GI diffVsNoGi=" << giDiff << ", animShift=" << giAnimShift
                      << ", LeftGI RGB=(" << leftGi.r << "," << leftGi.g << "," << leftGi.b << ")"
                      << ", RightGI RGB=(" << rightGi.r << "," << rightGi.g << "," << rightGi.b
                      << "), CenterGlass(luma=" << centerOrb.luma
                      << ", chroma=" << centerOrb.chroma << ")\n";

            EXPECT(giDiff > 2.5, "Real-time GI must visibly illuminate matte surfaces");
            EXPECT(leftGi.b > leftGi.r + 3.0,
                   "Left gallery must receive cool cyan indirect GI bounce (B > R)");
            EXPECT(rightGi.r > rightGi.b + 3.0,
                   "Right gallery must receive warm orange-amber indirect GI bounce (R > B)");
            EXPECT(giAnimShift > 1.2, "Dynamic GI color bleeding must move with animated totems");
            EXPECT(stFinal.clearcoatMaterialCount >= 2u, "Expected >=2 clearcoat materials");
            EXPECT(stFinal.transmissiveInstanceCount == 1u, "Expected 1 refractive glass orb");
            EXPECT(centerOrb.luma > 35.0 && centerOrb.chroma > 10.0,
                   "Refractive crystal orb must refract colorful crimson/totem background");
            EXPECT(dotFinal.find("GiTracePass") != std::string::npos, "DOT GiTracePass");
            EXPECT(dotFinal.find("GiDenoisePass") != std::string::npos, "DOT GiDenoisePass");
            EXPECT(dotFinal.find("GiCompositePass") != std::string::npos, "DOT GiCompositePass");
            EXPECT(dotFinal.find("CopyOpaqueBgPass") != std::string::npos, "DOT CopyOpaqueBgPass");

            sr.ShutdownResources();
        }
    }

    // ------------------------------------------------------------------------
    // [M15-3] M10~M15 全满血 --ultra（GI + 清漆/折射 + 体积雾 + 运动矢量 TAA + SSR + RayQuery + 动画）+ Resize
    // ------------------------------------------------------------------------
    std::cout << "[M15-3] Testing Full M15+M14+M13+M12+M11+M10 --ultra Stack & Resize...\n";
    {
        renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.gltfModelPath = "engine/assets/models/gi_clearcoat_glass_showcase.glb";
        cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
        cfg.enableHiZOcclusionCulling = true;
        cfg.enableTwoPhaseHiZ = true;
        cfg.enableIbl = true;
        cfg.enableSkybox = true;
        cfg.enableNormalMapping = true;
        cfg.enableSoftShadows = true;
        cfg.enableBloom = true;
        cfg.enableTaa = true;
        cfg.enableMotionVectors = true;
        cfg.enableSrgbTextures = true;
        cfg.enableMipmaps = true;
        cfg.enableGtao = true;
        cfg.enableAutoExposure = true;
        cfg.enableCsmShadows = true;
        cfg.enableClusteredLighting = true;
        cfg.enableSsr = true;
        cfg.enableVolumetricFog = true;
        cfg.enableGi = true;
        cfg.giIntensity = 1.20f;
        cfg.enableGpuProfiler = true;
        cfg.enableAnimation = true;
        cfg.enableHudOverlay = !dumpDir.empty();
        cfg.enableCulledDiagnosticPass = true;

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "Full M15 --ultra init");

        sr.GetCamera().SetPosition(0.0f, 2.35f, 6.1f);
        sr.GetCamera().SetAngles(0.0f, -0.22f);

        const uint32_t capW = dumpDir.empty() ? kW : 1280u;
        const uint32_t capH = dumpDir.empty() ? kH : 720u;

        std::vector<uint8_t> fFinal, fGi;
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.04f, capW, capH, fFinal), "Ultra f0");
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.04f, capW, capH, fFinal), "Ultra f1");
        EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.04f, capW, capH, fFinal), "Ultra f2");
        const auto st = sr.GetLastFrameStats();

        std::cout << "  Full --ultra: livePasses=" << st.graph.livePasses
                  << " meshlet=" << st.meshletActive << " rt=" << st.rayTracedShadowsActive
                  << " gi=" << st.giActive << " giRt=" << st.giRayQueryActive
                  << " ssr=" << st.ssrActive << " fog=" << st.volumetricFogActive
                  << " mv=" << st.motionVectorsActive << " anim=" << st.gpuSkinningActive
                  << " cc=" << st.clearcoatMaterialCount << " trans=" << st.transmissiveInstanceCount
                  << "\n";

        EXPECT(st.giActive && st.ssrActive && st.volumetricFogActive && st.motionVectorsActive &&
                   st.gpuSkinningActive,
               "Full M15 --ultra must activate GI, SSR, Volumetric Fog, Motion Vectors & Skinning");

        if (!dumpDir.empty()) {
            (void)WritePpm(dumpDir + "/m15_ultra_final.ppm", capW, capH, fFinal);
            sr.SetDebugViewMode(renderer::DebugViewMode::GlobalIllumination);
            EXPECT(RenderAndReadbackRgba(*device, sr, 3, 0.016f, capW, capH, fGi), "Dump GI");
            (void)WritePpm(dumpDir + "/m15_debug_gi.ppm", capW, capH, fGi);
            sr.SetDebugViewMode(renderer::DebugViewMode::Final);
            std::cout << "  Dumped 1280x720 M15 frames to " << dumpDir << "/m15_*.ppm\n";
        }

        // 运行期零重建即时开关 GI 验证（关闭后无残余闪烁、GI 调试视图干净输出黑屏、重开立即恢复）
        EXPECT(sr.SetGiEnabled(false), "SetGiEnabled(false) must succeed in-place without rebuild");
        EXPECT(!sr.IsGiActive(), "GI must be inactive after SetGiEnabled(false)");
        std::vector<uint8_t> fOffA, fOffB, fOffGiView;
        sr.SetAnimationPaused(true);
        EXPECT(RenderAndReadbackRgba(*device, sr, 4, 0.016f, capW, capH, fOffA), "GI OFF f4");
        EXPECT(RenderAndReadbackRgba(*device, sr, 5, 0.016f, capW, capH, fOffB), "GI OFF f5");
        const double offFrameDiff = MeanAbsRgbDiff(fOffA, fOffB);
        EXPECT(offFrameDiff < 1.5, "Static consecutive frames after GI OFF must not flicker");
        sr.SetDebugViewMode(renderer::DebugViewMode::GlobalIllumination);
        EXPECT(RenderAndReadbackRgba(*device, sr, 6, 0.016f, capW, capH, fOffGiView),
               "GI OFF debug view");
        const double offGiViewLuma = RegionAvg(fOffGiView, capW, capH, 0, 0, capW, capH).luma;
        EXPECT(offGiViewLuma < 8.0,
               "GlobalIllumination debug view with GI disabled must be cleanly dark");
        sr.SetDebugViewMode(renderer::DebugViewMode::Final);
        EXPECT(sr.SetGiEnabled(true), "SetGiEnabled(true) must re-enable in-place");
        EXPECT(sr.IsGiActive(), "GI must be active after SetGiEnabled(true)");
        sr.SetAnimationPaused(false);

        // 动态 Resize 稳定性验证
        sr.OnResize(256, 192);
        std::vector<uint8_t> resized;
        EXPECT(RenderAndReadbackRgba(*device, sr, 7, 0.04f, 256, 192, resized),
               "Full M15 --ultra after OnResize");

        sr.ShutdownResources();
    }

    CheckNoValidationErrors(*device, "M15_All");
    (void)device->WaitIdle();
    (void)device->Shutdown();
}

}  // namespace

int main(int argc, char** argv) {
    std::string dumpDir;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--dump-frames" && i + 1 < argc) {
            dumpDir = argv[++i];
        }
    }

    TestGltfM15Extensions();
    RunVulkanM15Tests(dumpDir);

    if (gFailures > 0) {
        std::cerr << "M15 GI, CLEARCOAT & TRANSMISSION TESTS FAILED: " << gFailures
                  << " failure(s).\n";
        return 1;
    }
    std::cout << "ALL M15 GI, CLEARCOAT & TRANSMISSION TESTS PASSED!\n";
    return 0;
}
