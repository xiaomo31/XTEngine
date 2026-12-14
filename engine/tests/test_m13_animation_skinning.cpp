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
#include "renderer/scene/gltf_animator.h"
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
    td.debugName = "M13TestColorTarget";
    rhi::Handle<rhi::Texture> targetTex{};
    if (!device.CreateTexture(td, targetTex).ok()) return false;

    rhi::SubmissionToken tok{};
    rhi::Result r = renderer.RenderToTexture(frameIndex, dtSeconds, targetTex,
                                             rhi::ResourceState::CopySrc, &tok);
    if (!r.ok()) {
        (void)device.Destroy(targetTex);
        return false;
    }

    const size_t byteSize = static_cast<size_t>(width) * height * 4u;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = byteSize;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "M13TestReadbackBuf";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rbDesc, rbBuf).ok()) {
        (void)device.Destroy(targetTex);
        return false;
    }

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "M13TestCopyCL";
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
                 ->Submit({cls, waits, "M13TestCopySubmit"}, &copyTok)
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

float Mat4MaxDiff(const renderer::scene::Mat4& a, const renderer::scene::Mat4& b) {
    float md = 0.0f;
    for (int i = 0; i < 16; ++i) {
        md = std::max(md, std::abs(a.m[i] - b.m[i]));
    }
    return md;
}

// ============================================================================
// 1. CPU 单元测试：glTF 2.0 节点层级、蒙皮与关键帧求值器（LINEAR / CUBICSPLINE / STEP）
// ============================================================================
void TestCpuGltfAnimator() {
    std::cout << "[M13-1] Testing glTF 2.0 hierarchy, skin, and animation parsing + GltfAnimator...\n";

    renderer::assets::LoadedSceneAsset animAsset;
    rhi::Result r = renderer::assets::LoadGltfFromFile(
        "engine/assets/models/animated_robot_showcase.glb", animAsset);
    EXPECT(r.ok(), "LoadGltfFromFile(animated_robot_showcase.glb) should succeed");
    EXPECT(animAsset.HasAnimationsOrSkins(), "animated_robot_showcase.glb must report HasAnimationsOrSkins");
    EXPECT(animAsset.nodes.size() == 9u, "Expected 9 nodes in animated_robot_showcase.glb");
    EXPECT(animAsset.skins.size() == 1u, "Expected 1 skin");
    EXPECT(animAsset.skins[0].jointNodeIndices.size() == 4u, "Expected 4 skin joints");
    EXPECT(animAsset.skins[0].inverseBindMatrices.size() == 4u, "Expected 4 inverseBindMatrices");
    EXPECT(animAsset.animations.size() == 1u, "Expected 1 animation clip");
    EXPECT(animAsset.animations[0].channels.size() == 8u, "Expected 8 animation channels");
    EXPECT(std::abs(animAsset.animations[0].duration - 4.0f) < 1e-3f, "Expected 4.0s clip duration");
    EXPECT(animAsset.bindPoseVertices.size() == animAsset.vertices.size(),
           "bindPoseVertices count must match vertices");
    EXPECT(animAsset.skinInputs.size() == animAsset.vertices.size(),
           "skinInputs count must match vertices");
    EXPECT(animAsset.totalBonePaletteCount == 13u, "Expected 9 rigid nodes + 4 skin joints = 13 palette slots");

    // 确认至少有一个蒙皮图元和一个静态图元（大理石底座）
    uint32_t skinnedPrims = 0, animatedPrims = 0, staticPrims = 0;
    for (const auto& p : animAsset.primitives) {
        if (p.isSkinned) ++skinnedPrims;
        if (p.isAnimated) ++animatedPrims;
        else ++staticPrims;
    }
    EXPECT(skinnedPrims == 1u, "Expected 1 skinned primitive (SkinnedRobotArm)");
    EXPECT(animatedPrims == 4u, "Expected 4 animated primitives (1 skinned arm + 3 gyro/orb)");
    EXPECT(staticPrims == 1u, "Expected 1 static primitive (MarblePedestal)");

    renderer::scene::GltfAnimator animator;
    animator.InitializeFromAsset(animAsset);
    EXPECT(animator.IsActive(), "Animator should report IsActive()");
    EXPECT(animator.GetBoneCount() == 13u, "Animator palette count should be 13");

    // t = 0.0: 骨骼蒙皮矩阵（palette[9..12]）在初始姿态下应接近单位矩阵（Joint_Root/Mid/Tip 为 0 旋转，仅 Upper 有微小 X 倾斜）
    animator.SetTime(0.0f);
    const std::vector<renderer::scene::Mat4> pal0(animator.GetBonePalette().begin(),
                                                  animator.GetBonePalette().end());
    renderer::scene::Mat4 ident = renderer::scene::Mat4::Identity();
    EXPECT(Mat4MaxDiff(pal0[9], ident) < 1e-4f, "Root joint skin matrix at t=0 should be identity");
    EXPECT(Mat4MaxDiff(pal0[10], ident) < 1e-4f, "Mid joint skin matrix at t=0 should be identity");

    // t = 1.0: 关节弯曲且外环旋转 90 度、能量球 STEP 缩放变为 1.32
    animator.SetTime(1.0f);
    const std::vector<renderer::scene::Mat4> pal1(animator.GetBonePalette().begin(),
                                                  animator.GetBonePalette().end());
    EXPECT(Mat4MaxDiff(pal0[10], pal1[10]) > 0.25f, "CUBICSPLINE Mid joint must rotate at t=1.0s");
    EXPECT(Mat4MaxDiff(pal0[12], pal1[12]) > 0.50f, "Tip joint hierarchy chain must move at t=1.0s");
    EXPECT(Mat4MaxDiff(pal0[6], pal1[6]) > 0.50f, "Gyro_Outer rigid node must rotate at t=1.0s");
    EXPECT(Mat4MaxDiff(pal0[8], pal1[8]) > 0.50f, "Child Energy_Orb must inherit parent->child rotation + STEP scale");

    // t = 4.0: 无缝循环回到 t = 0.0
    animator.SetTime(4.0f);
    const std::vector<renderer::scene::Mat4> pal4(animator.GetBonePalette().begin(),
                                                  animator.GetBonePalette().end());
    EXPECT(Mat4MaxDiff(pal0[10], pal4[10]) < 1e-3f, "Seamless loop: Mid joint at t=4.0 matches t=0.0");
    EXPECT(Mat4MaxDiff(pal0[12], pal4[12]) < 1e-3f, "Seamless loop: Tip joint at t=4.0 matches t=0.0");
    EXPECT(Mat4MaxDiff(pal0[6], pal4[6]) < 1e-3f, "Seamless loop: Gyro_Outer at t=4.0 matches t=0.0");

    // 暂停与 2x 倍速推进验证
    animator.SetTime(0.5f);
    animator.SetPaused(true);
    animator.Advance(1.0f);
    EXPECT(std::abs(animator.GetCurrentTime() - 0.5f) < 1e-5f, "Paused animator must not advance time");
    animator.SetPaused(false);
    animator.SetPlaybackSpeed(2.0f);
    animator.Advance(0.5f);
    EXPECT(std::abs(animator.GetCurrentTime() - 1.5f) < 1e-4f, "2x speed Advance(0.5s) should reach 1.5s");

    // 静态旧 glTF 向后兼容验证
    renderer::assets::LoadedSceneAsset staticAsset;
    r = renderer::assets::LoadGltfFromFile("engine/assets/models/pbr_showcase.glb", staticAsset);
    EXPECT(r.ok(), "Static pbr_showcase.glb should still load cleanly");
    EXPECT(!staticAsset.HasAnimationsOrSkins(), "Static pbr_showcase.glb must not trigger skinning");
    EXPECT(staticAsset.bindPoseVertices.empty(), "Static glTF should keep zero skinning memory overhead");

    std::cout << "[M13-1] PASS (nodes=" << animAsset.nodes.size()
              << ", joints=" << animAsset.skins[0].jointNodeIndices.size()
              << ", channels=" << animAsset.animations[0].channels.size()
              << ", palette=" << animAsset.totalBonePaletteCount << ")\n";
}

// ============================================================================
// 2. Vulkan GPU Compute 骨骼蒙皮形变 + 循环/暂停一致性 + 动态阴影追踪（RT BLAS & CSM）
// ============================================================================
void TestVulkanGpuSkinningAndDynamicShadows(const std::string& dumpDir) {
    std::cout << "[M13-2] Testing Vulkan GPU Compute Skinning & Dynamic Shadows...\n";

    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Vulkan;
    devDesc.enableDebugLayer = true;
    devDesc.framesInFlight = 2;
    devDesc.appName = "M13_Animation_Skinning_Test";
    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(devDesc, device);
    if (!r.ok()) {
        std::cout << "[M13-2] SKIP: Vulkan device unavailable (" << r.message << ")\n";
        return;
    }

    const auto& caps = device->GetCaps();
    std::cout << "  GPU: " << device->GetAdapterInfo().name
              << " (bindless=" << caps.bindless << ", rayQuery=" << caps.rayQuery
              << ", meshShader=" << caps.meshShader << ", timestamps=" << caps.timestampQuery
              << ")\n";

    constexpr uint32_t kW = 320;
    constexpr uint32_t kH = 240;

    // 2A: GPU Skinning 渲染形变 + 循环回归 + 暂停不变性
    {
        renderer::SceneRendererConfig cfg{};
        cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
        cfg.hdrEnvironmentPath = "engine/assets/env/studio_sunset.hdr";
        cfg.enableBindlessMaterials = true;
        cfg.enableIbl = true;
        cfg.enableSkybox = true;
        cfg.enableNormalMapping = true;
        cfg.enableSrgbTextures = true;
        cfg.enableMipmaps = true;
        cfg.enableAnimation = true;
        cfg.enableHudOverlay = false;
        cfg.enableCulledDiagnosticPass = false;
        cfg.enableGpuProfiler = true;

        renderer::SceneRenderer sr(*device, {}, cfg);
        r = sr.Initialize(rhi::Format::RGBA8Unorm);
        EXPECT(r.ok(), "SceneRenderer Initialize with animated_robot_showcase.glb should succeed");
        EXPECT(sr.IsAnimationActive(), "SceneRenderer must activate animation");
        EXPECT(sr.IsGpuSkinningActive(), "SceneRenderer must activate GPU Compute skinning");
        EXPECT(sr.GetAnimationBoneCount() == 13u, "Expected 13 bones in GPU palette");

        sr.GetCamera().SetPosition(0.0f, 2.3f, 6.2f);
        sr.GetCamera().SetAngles(0.0f, -0.22f);

        std::vector<uint8_t> imgT0, imgT1a, imgT1b, imgT2, imgT4;
        sr.SetAnimationTime(0.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, imgT0), "Render t=0.0s");

        sr.SetAnimationTime(1.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, kW, kH, imgT1a), "Render t=1.0s (A)");

        // 暂停后再次渲染不应发生位移
        sr.SetAnimationPaused(true);
        EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.500f, kW, kH, imgT1b), "Render t=1.0s (Paused)");
        sr.SetAnimationPaused(false);

        sr.SetAnimationTime(2.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 3, 0.016f, kW, kH, imgT2), "Render t=2.0s");

        sr.SetAnimationTime(4.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 4, 0.016f, kW, kH, imgT4), "Render t=4.0s (Loop)");

        const double diff01 = MeanAbsRgbDiff(imgT0, imgT1a);
        const double diff12 = MeanAbsRgbDiff(imgT1a, imgT2);
        const double diffPaused = MeanAbsRgbDiff(imgT1a, imgT1b);
        const double diffLoop = MeanAbsRgbDiff(imgT0, imgT4);
        const auto st = sr.GetLastFrameStats();
        const std::string dot = sr.ExportRenderGraphDot();

        std::cout << "  [2A GPU Skinning] diff(t0,t1)=" << diff01
                  << ", diff(t1,t2)=" << diff12
                  << ", diff(paused)=" << diffPaused
                  << ", diff(t0,t4_loop)=" << diffLoop << "\n";

        EXPECT(diff01 > 3.5, "GPU skinned mesh must visibly deform between t=0s and t=1s");
        EXPECT(diff12 > 3.5, "GPU skinned mesh must visibly deform between t=1s and t=2s");
        EXPECT(diffPaused < 0.25, "Paused animation frames must be pixel-identical");
        EXPECT(diffLoop < 1.0, "Seamless 4.0s loop must return to t=0.0s pose");
        EXPECT(st.animationActive && st.gpuSkinningActive, "Stats must report animation + GPU skinning");
        EXPECT(dot.find("GpuSkinningPass") != std::string::npos,
               "RenderGraph DOT must contain GpuSkinningPass");

        sr.ShutdownResources();
    }

    // 2B: 动态阴影实时跟随形变肢体 —— 3-Cascade CSM（全硬件通用）
    {
        renderer::SceneRendererConfig cfg{};
        cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
        cfg.enableBindlessMaterials = true;
        cfg.enableCsmShadows = true;
        cfg.preferCsmOverRayQuery = true;
        cfg.csmMapSize = 512;
        cfg.enableAnimation = true;
        cfg.enableHudOverlay = false;
        cfg.enableCulledDiagnosticPass = false;
        cfg.debugView = renderer::DebugViewMode::Shadow;

        renderer::SceneRenderer sr(*device, {}, cfg);
        r = sr.Initialize(rhi::Format::RGBA8Unorm);
        EXPECT(r.ok(), "CSM dynamic shadow renderer init");
        EXPECT(sr.IsCsmShadowsActive(), "CSM must be active");

        // 俯视大理石底座以清晰观察机械臂与陀螺环投射的实时移动阴影
        sr.GetCamera().SetPosition(0.0f, 5.2f, 5.4f);
        sr.GetCamera().SetAngles(0.0f, -0.72f);

        std::vector<uint8_t> shT0, shT1;
        sr.SetAnimationTime(0.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, shT0), "CSM Shadow t=0.0s");
        sr.SetAnimationTime(1.1f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, kW, kH, shT1), "CSM Shadow t=1.1s");

        const double csmDiff = MeanAbsRgbDiff(shT0, shT1);
        std::cout << "  [2B Dynamic CSM Shadow] shadowDiff(t0,t1.1)=" << csmDiff << "\n";
        EXPECT(csmDiff > 2.0, "3-Cascade CSM shadows must dynamically track skinned limbs");
        sr.ShutdownResources();
    }

    // 2C: 动态阴影实时跟随形变肢体 —— 硬件 RayQuery + DynamicBlasUpdatePass（若 GPU 支持 rayQuery）
    if (caps.rayQuery) {
        renderer::SceneRendererConfig cfg{};
        cfg.gltfModelPath = "engine/assets/models/animated_robot_showcase.glb";
        cfg.enableBindlessMaterials = true;
        cfg.enableRayTracedShadows = true;
        cfg.enableSoftShadows = false;
        cfg.enableAnimation = true;
        cfg.enableHudOverlay = false;
        cfg.enableCulledDiagnosticPass = false;
        cfg.debugView = renderer::DebugViewMode::Shadow;

        renderer::SceneRenderer sr(*device, {}, cfg);
        r = sr.Initialize(rhi::Format::RGBA8Unorm);
        if (!r.ok()) std::cerr << "  [2C Init Error] " << r.message << "\n";
        EXPECT(r.ok(), "RayQuery + Dynamic BLAS renderer init");
        EXPECT(sr.IsRayTracedShadowsActive(), "RayQuery shadows must be active");

        sr.GetCamera().SetPosition(0.0f, 5.2f, 5.4f);
        sr.GetCamera().SetAngles(0.0f, -0.72f);

        std::vector<uint8_t> rtT0, rtT1;
        sr.SetAnimationTime(0.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, kW, kH, rtT0), "RT Shadow t=0.0s");
        sr.SetAnimationTime(1.1f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, kW, kH, rtT1), "RT Shadow t=1.1s");

        const double rtDiff = MeanAbsRgbDiff(rtT0, rtT1);
        const auto st = sr.GetLastFrameStats();
        const std::string dot = sr.ExportRenderGraphDot();
        std::cout << "  [2C Dynamic BLAS + RayQuery Shadow] shadowDiff(t0,t1.1)=" << rtDiff
                  << ", dynamicBlasRebuilds=" << st.dynamicBlasRebuildCount << "\n";

        EXPECT(st.dynamicBlasRebuildCount >= 8u,
               "DynamicBlasUpdatePass must rebuild animated BLASes each frame (4 prims x 2 frames)");
        EXPECT(rtDiff > 2.0, "RayQuery shadows with Dynamic BLAS rebuild must move with animated limbs");
        EXPECT(dot.find("DynamicBlasUpdatePass") != std::string::npos,
               "RenderGraph DOT must contain DynamicBlasUpdatePass");
        sr.ShutdownResources();
    }

    // 2D: M13 + M12 + M11 + M10 全满血 --ultra 组合 + 动态 Resize + 可选高分辨率截帧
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
        cfg.enableTaa = false;  // 方便确定性帧对比与清晰截帧
        cfg.enableSrgbTextures = true;
        cfg.enableMipmaps = true;
        cfg.enableGtao = true;
        cfg.enableAutoExposure = true;
        cfg.enableCsmShadows = true;
        cfg.enableClusteredLighting = true;
        cfg.enableSsr = true;
        cfg.enableGpuProfiler = true;
        cfg.enableAnimation = true;
        cfg.enableHudOverlay = !dumpDir.empty();
        cfg.enableCulledDiagnosticPass = true;

        renderer::SceneRenderer sr(*device, {}, cfg);
        r = sr.Initialize(rhi::Format::RGBA8Unorm);
        if (!r.ok()) std::cerr << "  [2D Init Error] " << r.message << "\n";
        EXPECT(r.ok(), "Full --ultra M13+M12+M11+M10 SceneRenderer init");

        sr.GetCamera().SetPosition(0.0f, 2.5f, 6.6f);
        sr.GetCamera().SetAngles(0.0f, -0.24f);

        const uint32_t capW = dumpDir.empty() ? kW : 1280u;
        const uint32_t capH = dumpDir.empty() ? kH : 720u;

        std::vector<uint8_t> ultra0, ultra1, ultra2;
        // 先跑 2 帧暖身让 Auto-Exposure 稳定
        sr.SetAnimationTime(0.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 0, 0.016f, capW, capH, ultra0), "Ultra warmup 0");
        sr.SetAnimationTime(0.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 1, 0.016f, capW, capH, ultra0), "Ultra t=0.0s");

        sr.SetAnimationTime(1.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 2, 0.016f, capW, capH, ultra1), "Ultra t=1.0s");

        sr.SetAnimationTime(2.0f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 3, 0.016f, capW, capH, ultra2), "Ultra t=2.0s");

        const double ultraDiff01 = MeanAbsRgbDiff(ultra0, ultra1);
        const double ultraDiff12 = MeanAbsRgbDiff(ultra1, ultra2);
        const auto st = sr.GetLastFrameStats();

        std::cout << "  [2D Full --ultra Stack] diff(t0,t1)=" << ultraDiff01
                  << ", diff(t1,t2)=" << ultraDiff12
                  << ", livePasses=" << st.graph.livePasses
                  << ", meshlet=" << st.meshletActive
                  << ", rt=" << st.rayTracedShadowsActive
                  << ", csm=" << st.csmShadowsActive
                  << ", ssr=" << st.ssrActive
                  << ", dynBlas=" << st.dynamicBlasRebuildCount << "\n";

        EXPECT(ultraDiff01 > 3.0, "Full --ultra animated scene must deform cleanly between t=0 and t=1");
        EXPECT(ultraDiff12 > 3.0, "Full --ultra animated scene must deform cleanly between t=1 and t=2");

        if (!dumpDir.empty()) {
            (void)WritePpm(dumpDir + "/m13_t0.ppm", capW, capH, ultra0);
            (void)WritePpm(dumpDir + "/m13_t1.ppm", capW, capH, ultra1);
            (void)WritePpm(dumpDir + "/m13_t2.ppm", capW, capH, ultra2);
            std::cout << "  Dumped 1280x720 animated frames to " << dumpDir << "/m13_t{0,1,2}.ppm\n";
        }

        // 动态 Resize 稳定性验证
        sr.OnResize(256, 192);
        std::vector<uint8_t> resized;
        sr.SetAnimationTime(2.5f);
        EXPECT(RenderAndReadbackRgba(*device, sr, 4, 0.016f, 256, 192, resized),
               "Animated --ultra frame after OnResize");

        sr.ShutdownResources();
    }

    CheckNoValidationErrors(*device, "M13_All");
    (void)device->WaitIdle();
    (void)device->Shutdown();
    std::cout << "[M13-2] PASS\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string dumpDir;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--dump-frames" && i + 1 < argc) {
            dumpDir = argv[++i];
        }
    }

    TestCpuGltfAnimator();
    TestVulkanGpuSkinningAndDynamicShadows(dumpDir);

    if (gFailures > 0) {
        std::cerr << "M13 ANIMATION & SKINNING TESTS FAILED: " << gFailures << " failure(s).\n";
        return 1;
    }
    std::cout << "ALL M13 ANIMATION & GPU SKINNING TESTS PASSED!\n";
    return 0;
}
