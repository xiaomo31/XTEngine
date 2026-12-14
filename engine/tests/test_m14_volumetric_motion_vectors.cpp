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
    td.debugName = "M14TestColorTarget";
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
    rbDesc.debugName = "M14TestReadbackBuf";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(targetTex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M14TestCopyCL";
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
                 ->Submit({cls, waits, "M14TestCopySubmit"}, &copyTok)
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

struct ImageMetrics {
    double meanLuma = 0.0;
    double meanChroma = 0.0;
    double maxChroma = 0.0;
    double lumaStdDev = 0.0;
    uint32_t colorfulPx = 0;
};

ImageMetrics ComputeMetrics(const std::vector<uint8_t>& rgba) {
    ImageMetrics m{};
    const size_t n = rgba.size() / 4u;
    if (n == 0) return m;
    double sumL = 0.0, sumL2 = 0.0, sumC = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double r = rgba[i * 4 + 0];
        const double g = rgba[i * 4 + 1];
        const double b = rgba[i * 4 + 2];
        const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        const double c = std::max({r, g, b}) - std::min({r, g, b});
        sumL += l;
        sumL2 += l * l;
        sumC += c;
        if (c > m.maxChroma) m.maxChroma = c;
        if (c > 25.0) ++m.colorfulPx;
    }
    m.meanLuma = sumL / static_cast<double>(n);
    m.meanChroma = sumC / static_cast<double>(n);
    const double var = std::max(0.0, sumL2 / static_cast<double>(n) - m.meanLuma * m.meanLuma);
    m.lumaStdDev = std::sqrt(var);
    return m;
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

void RunM14Tests(const std::string& dumpDir) {
    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Vulkan;
    devDesc.enableDebugLayer = true;
    devDesc.framesInFlight = 2;
    devDesc.appName = "M14_Volumetric_MotionVectors_Test";
    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(devDesc, device);
    if (!r.ok()) {
        std::cout << "[M14] SKIP: Vulkan device unavailable (" << r.message << ")\n";
        return;
    }

    const auto& caps = device->GetCaps();
    std::cout << "Adapter: " << device->GetAdapterInfo().name
              << " (bindless=" << caps.bindless << ", rayQuery=" << caps.rayQuery
              << ", meshShader=" << caps.meshShader << ", maxTex3D=" << caps.maxTexture3DDimension
              << ")\n";

    constexpr uint32_t kW = 320;
    constexpr uint32_t kH = 240;

    // ------------------------------------------------------------------------
    // [M14-1] 逐像素动态运动矢量（静止相机下捕获 GPU 骨骼蒙皮 + 陀螺环运动速度）
    // ------------------------------------------------------------------------
    std::cout << "[M14-1] Testing Per-Pixel Dynamic Motion Vectors (VelocityPass)...\n";
    {
        renderer::SceneRendererConfig cfg{};
        cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
        cfg.enableBindlessMaterials = true;
        cfg.enableTaa = true;
        cfg.enableMotionVectors = true;
        cfg.enableAnimation = true;
        cfg.enableHudOverlay = false;
        cfg.enableCulledDiagnosticPass = false;
        cfg.debugView = renderer::DebugViewMode::Velocity;

        renderer::SceneRenderer sr(*device, {}, cfg);
        r = sr.Initialize(rhi::Format::RGBA8Unorm);
        EXPECT(r.ok(), "VelocityPass SceneRenderer init");
        EXPECT(sr.IsMotionVectorsActive(), "Motion vectors must be active with TAA");

        sr.GetCamera().SetPosition(0.0f, 2.3f, 6.2f);
        sr.GetCamera().SetAngles(0.0f, -0.22f);

        std::vector<uint8_t> velF0, velF1;
        sr.SetAnimationTime(0.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, velF0), "Velocity frame 0");
        // 相机完全静止，仅推进骨骼与刚体动画 0.12s
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.12f, kW, kH, velF1), "Velocity frame 1");

        const auto m0 = ComputeMetrics(velF0);
        const auto m1 = ComputeMetrics(velF1);
        const std::string dot = sr.ExportRenderGraphDot();
        const auto st = sr.GetLastFrameStats();

        std::cout << "  F0(noPrev): colorfulPx=" << m0.colorfulPx << " maxChroma=" << m0.maxChroma
                  << " | F1(skinnedMotion): colorfulPx=" << m1.colorfulPx
                  << " maxChroma=" << m1.maxChroma << " meanChroma=" << m1.meanChroma << "\n";

        EXPECT(m0.colorfulPx < 50u, "Frame 0 stationary camera should have near-zero velocity");
        EXPECT(m1.colorfulPx > 300u,
               "Frame 1 must detect vivid per-pixel skeletal & rigid motion vectors");
        EXPECT(m1.maxChroma > 40.0, "Moving limbs must produce strong velocity color signal");
        EXPECT(st.motionVectorsActive, "Stats must report motionVectorsActive=true");
        EXPECT(dot.find("PrevVertexCopyPass") != std::string::npos,
               "RenderGraph DOT must contain PrevVertexCopyPass");
        EXPECT(dot.find("VelocityPass") != std::string::npos,
               "RenderGraph DOT must contain VelocityPass");

        sr.ShutdownResources();
    }

    // ------------------------------------------------------------------------
    // [M14-2] 动态运动矢量补偿 TAA（对比无 TAA 基准，验证高速动画下低残影收敛）
    // ------------------------------------------------------------------------
    std::cout << "[M14-2] Testing Motion-Vector-Compensated TAA on Animated Scene...\n";
    {
        auto renderAnimSeq = [&](bool useTaa, bool useMotionVecs, std::vector<uint8_t>& outFrame) {
            renderer::SceneRendererConfig cfg{};
            cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
            cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
            cfg.enableBindlessMaterials = true;
            cfg.enableIbl = true;
            cfg.enableSkybox = true;
            cfg.enableTaa = useTaa;
            cfg.enableMotionVectors = useMotionVecs;
            cfg.enableAnimation = true;
            cfg.enableHudOverlay = false;
            cfg.enableCulledDiagnosticPass = false;

            renderer::SceneRenderer sr(*device, {}, cfg);
            EXPECT(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "TAA comparison init");
            sr.GetCamera().SetPosition(0.0f, 2.3f, 6.2f);
            sr.GetCamera().SetAngles(0.0f, -0.22f);

            std::vector<uint8_t> tmp;
            for (uint64_t f = 0; f < 4; ++f) {
                EXPECT(RenderAndReadbackRgba(*device, sr, f, 0.14f, kW, kH, tmp),
                       "TAA sequence frame");
            }
            outFrame = std::move(tmp);
            sr.ShutdownResources();
        };

        std::vector<uint8_t> refNoTaa, camOnlyTaa, mvTaa;
        renderAnimSeq(false, false, refNoTaa);
        renderAnimSeq(true, false, camOnlyTaa);
        renderAnimSeq(true, true, mvTaa);

        const double errCamOnly = MeanAbsRgbDiff(refNoTaa, camOnlyTaa);
        const double errMvTaa = MeanAbsRgbDiff(refNoTaa, mvTaa);
        const double diffBetweenTaa = MeanAbsRgbDiff(camOnlyTaa, mvTaa);

        std::cout << "  err(CamOnlyTAA vs Ref)=" << errCamOnly
                  << ", err(MotionVecTAA vs Ref)=" << errMvTaa
                  << ", diff(CamOnly vs MV)=" << diffBetweenTaa << "\n";

        EXPECT(errMvTaa <= errCamOnly + 0.5,
               "Motion-vector TAA must reduce or match ghosting error on moving skinned meshes");
        EXPECT(diffBetweenTaa > 0.05,
               "Motion-vector TAA must actively differ from camera-only reprojection on animated limbs");
    }

    // ------------------------------------------------------------------------
    // [M14-3] Froxel 3D 体积雾与实时光束（3 级 CSM 通用路径 + RayQuery TLAS 硬件光追路径）
    // ------------------------------------------------------------------------
    std::cout << "[M14-3] Testing Froxel 3D Volumetric Fog & God Rays (CSM + RayQuery)...\n";
    {
        // 3A: 对比有无 Froxel 体积雾的 Final 画面（CSM + Clustered 聚光灯）
        std::vector<uint8_t> noFogImg, csmFogImg, csmVolT0, csmVolT1;
        {
            renderer::SceneRendererConfig cfg{};
            cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
            cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
            cfg.enableBindlessMaterials = true;
            cfg.enableIbl = true;
            cfg.enableSkybox = true;
            cfg.enableCsmShadows = true;
            cfg.preferCsmOverRayQuery = true;
            cfg.enableClusteredLighting = true;
            cfg.enableVolumetricFog = false;
            cfg.enableAnimation = true;
            cfg.enableHudOverlay = false;
            cfg.enableCulledDiagnosticPass = false;

            renderer::SceneRenderer sr(*device, {}, cfg);
            EXPECT(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "NoFog baseline init");
            sr.GetCamera().SetPosition(0.0f, 2.5f, 6.6f);
            sr.GetCamera().SetAngles(0.0f, -0.24f);
            sr.SetAnimationTime(0.0f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, noFogImg), "NoFog frame");
            sr.ShutdownResources();
        }
        {
            renderer::SceneRendererConfig cfg{};
            cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
            cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
            cfg.enableBindlessMaterials = true;
            cfg.enableIbl = true;
            cfg.enableSkybox = true;
            cfg.enableCsmShadows = true;
            cfg.preferCsmOverRayQuery = true;
            cfg.enableClusteredLighting = true;
            cfg.enableVolumetricFog = true;
            cfg.volumetricFogDensity = 0.032f;
            cfg.enableAnimation = true;
            cfg.enableHudOverlay = false;
            cfg.enableCulledDiagnosticPass = false;

            renderer::SceneRenderer sr(*device, {}, cfg);
            EXPECT(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "CSM VolumetricFog init");
            EXPECT(sr.IsVolumetricFogActive(), "Volumetric fog must be active");
            sr.GetCamera().SetPosition(0.0f, 2.5f, 6.6f);
            sr.GetCamera().SetAngles(0.0f, -0.24f);
            sr.SetAnimationTime(0.0f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, csmFogImg), "CSMFog Final");

            sr.SetDebugViewMode(renderer::DebugViewMode::Volumetric);
            sr.SetAnimationTime(0.0f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, kW, kH, csmVolT0), "CSMFog Vol t0");
            sr.SetAnimationTime(1.1f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.016f, kW, kH, csmVolT1), "CSMFog Vol t1");

            const double fogDiff = MeanAbsRgbDiff(noFogImg, csmFogImg);
            const auto vm = ComputeMetrics(csmVolT0);
            const double shaftShift = MeanAbsRgbDiff(csmVolT0, csmVolT1);
            const std::string dot = sr.ExportRenderGraphDot();

            std::cout << "  [3A CSM Froxel Fog] diffVsNoFog=" << fogDiff
                      << ", volDebugLuma=" << vm.meanLuma << " stdDev=" << vm.lumaStdDev
                      << ", animShaftShift=" << shaftShift << "\n";

            EXPECT(fogDiff > 2.5, "Volumetric fog must visibly scatter light across the scene");
            EXPECT(vm.meanLuma > 8.0, "Volumetric debug view must show non-trivial in-scattering");
            EXPECT(vm.lumaStdDev > 3.0, "Volumetric debug view must show shadow/cone contrast");
            EXPECT(shaftShift > 0.3, "Volumetric shadow shafts must respond to animated limbs");
            EXPECT(dot.find("VolumetricInjectPass") != std::string::npos, "DOT VolumetricInjectPass");
            EXPECT(dot.find("VolumetricIntegratePass") != std::string::npos,
                   "DOT VolumetricIntegratePass");
            EXPECT(dot.find("VolumetricApplyPass") != std::string::npos, "DOT VolumetricApplyPass");

            sr.ShutdownResources();
        }

        // 3B: RayQuery TLAS 实时体积光束（硬件/Lavapipe 支持 rayQuery 时）
        if (caps.rayQuery) {
            renderer::SceneRendererConfig cfg{};
            cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
            cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
            cfg.enableBindlessMaterials = true;
            cfg.enableRayTracedShadows = true;
            cfg.enableClusteredLighting = true;
            cfg.enableVolumetricFog = true;
            cfg.volumetricFogDensity = 0.032f;
            cfg.enableAnimation = true;
            cfg.enableHudOverlay = false;
            cfg.enableCulledDiagnosticPass = false;
            cfg.debugView = renderer::DebugViewMode::Volumetric;

            renderer::SceneRenderer sr(*device, {}, cfg);
            EXPECT(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "RayQuery VolumetricFog init");
            EXPECT(sr.IsVolumetricRayQueryActive(), "RayQuery volumetric injection must be active");

            sr.GetCamera().SetPosition(0.0f, 2.5f, 6.6f);
            sr.GetCamera().SetAngles(0.0f, -0.24f);

            std::vector<uint8_t> rtVol0, rtVol1;
            sr.SetAnimationTime(0.0f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, rtVol0), "RTVol t0");
            sr.SetAnimationTime(1.1f);
            EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, kW, kH, rtVol1), "RTVol t1");

            const auto vm = ComputeMetrics(rtVol0);
            const double rtShift = MeanAbsRgbDiff(rtVol0, rtVol1);
            const auto st = sr.GetLastFrameStats();
            std::cout << "  [3B RayQuery TLAS Froxel God Rays] volLuma=" << vm.meanLuma
                      << " stdDev=" << vm.lumaStdDev << ", animShaftShift=" << rtShift
                      << ", rtVolActive=" << st.volumetricRayQueryActive << "\n";

            EXPECT(st.volumetricRayQueryActive, "Stats must report volumetricRayQueryActive=true");
            EXPECT(vm.meanLuma > 8.0 && vm.lumaStdDev > 3.0,
                   "RayQuery volumetric shafts must have strong light/shadow contrast");
            EXPECT(rtShift > 0.3, "RayQuery volumetric shafts must move with animated BLASes");
            sr.ShutdownResources();
        }
    }

    // ------------------------------------------------------------------------
    // [M14-4] 全满血 --ultra（M10~M14 全开）+ 动态 Resize + 可选 1280x720 截帧
    // ------------------------------------------------------------------------
    std::cout << "[M14-4] Testing Full M14+M13+M12+M11+M10 --ultra Stack & Resize...\n";
    {
        renderer::SceneRendererConfig cfg = renderer::SceneRendererConfig::HighEnd();
        cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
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
        cfg.volumetricFogDensity = 0.014f;
        cfg.enableGpuProfiler = true;
        cfg.enableAnimation = true;
        cfg.enableHudOverlay = !dumpDir.empty();
        cfg.enableCulledDiagnosticPass = true;

        renderer::SceneRenderer sr(*device, {}, cfg);
        EXPECT(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "Full M14 --ultra init");

        sr.GetCamera().SetPosition(0.0f, 2.5f, 6.6f);
        sr.GetCamera().SetAngles(0.0f, -0.24f);

        const uint32_t capW = dumpDir.empty() ? kW : 1280u;
        const uint32_t capH = dumpDir.empty() ? kH : 720u;

        std::vector<uint8_t> fFinal, fVol, fVel;
        // 跑 3 帧让 Froxel 时域过滤、运动矢量 TAA 与自动曝光进入稳态
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.08f, capW, capH, fFinal), "Ultra f0");
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.08f, capW, capH, fFinal), "Ultra f1");
        EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.08f, capW, capH, fFinal), "Ultra f2");
        const auto st = sr.GetLastFrameStats();

        std::cout << "  Full --ultra: livePasses=" << st.graph.livePasses
                  << " meshlet=" << st.meshletActive << " rt=" << st.rayTracedShadowsActive
                  << " ssr=" << st.ssrActive << " volFog=" << st.volumetricFogActive
                  << " volRt=" << st.volumetricRayQueryActive
                  << " mv=" << st.motionVectorsActive << " anim=" << st.gpuSkinningActive << "\n";

        EXPECT(st.volumetricFogActive && st.motionVectorsActive && st.gpuSkinningActive,
               "Full --ultra must activate M14 volumetric fog, motion vectors, and M13 skinning");

        if (!dumpDir.empty()) {
            (void)WritePpm(dumpDir + "/m14_ultra_final.ppm", capW, capH, fFinal);

            sr.SetDebugViewMode(renderer::DebugViewMode::Volumetric);
            EXPECT(RenderAndReadbackRgba(*device, sr, 3, 0.016f, capW, capH, fVol), "Dump Vol");
            (void)WritePpm(dumpDir + "/m14_debug_volumetric.ppm", capW, capH, fVol);

            sr.SetDebugViewMode(renderer::DebugViewMode::Velocity);
            EXPECT(RenderAndReadbackRgba(*device, sr, 4, 0.14f, capW, capH, fVel), "Dump Vel");
            (void)WritePpm(dumpDir + "/m14_debug_velocity.ppm", capW, capH, fVel);

            sr.SetDebugViewMode(renderer::DebugViewMode::Final);
            std::cout << "  Dumped 1280x720 M14 frames to " << dumpDir << "/m14_*.ppm\n";
        }

        // 动态 Resize 稳定性验证
        sr.OnResize(256, 192);
        std::vector<uint8_t> resized;
        EXPECT(RenderAndReadbackRgba(*device, sr, 5, 0.05f, 256, 192, resized),
               "Full M14 --ultra after OnResize");

        sr.ShutdownResources();
    }

    CheckNoValidationErrors(*device, "M14_All");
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

    RunM14Tests(dumpDir);

    if (gFailures > 0) {
        std::cerr << "M14 VOLUMETRIC FOG & MOTION VECTOR TESTS FAILED: " << gFailures
                  << " failure(s).\n";
        return 1;
    }
    std::cout << "ALL M14 VOLUMETRIC FOG & MOTION VECTOR TESTS PASSED!\n";
    return 0;
}
