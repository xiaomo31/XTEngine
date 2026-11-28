#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

#include "renderer/graph/render_graph.h"
#include "renderer/scene/fps_camera.h"
#include "renderer/scene_renderer.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/core/rhi.h"
#include "test_framework.h"

using namespace rhi;

namespace {

// ============================================================================
// 1. R-01: RenderGraph 队列感知拓扑编组、Async Compute 零等待并行重叠与跨队列屏障转换
// ============================================================================
void TestRenderGraphAsyncComputeOverlap_R01() {
    for (BackendType backend : {BackendType::Null, BackendType::Vulkan}) {
        std::unique_ptr<Device> dev;
        const std::array<QueueType, 2> reqQueues{QueueType::Graphics, QueueType::Compute};
        DeviceDesc dd{};
        dd.backend = backend;
        dd.framesInFlight = 2;
        dd.requestedQueues = reqQueues;
        RHI_EXPECT_OK(CreateDevice(dd, dev));

        std::unique_ptr<CommandContext> ctx0, ctx1;
        RHI_EXPECT_OK(CreateCommandContext(*dev, {}, ctx0));
        RHI_EXPECT_OK(CreateCommandContext(*dev, {}, ctx1));
        RHI_EXPECT_OK(ctx0->BeginFrame(0));
        RHI_EXPECT_OK(ctx1->BeginFrame(0));

        Handle<Texture> extOut{};
        RHI_EXPECT_OK(dev->CreateTexture(
            {TextureType::Texture2D, Format::RGBA8Unorm, {32, 32, 1}, 1, 1, 1,
             MemoryType::GpuOnly, TextureUsage::ColorAttachment | TextureUsage::CopySrc},
            extOut));

        renderer::graph::RenderGraph rg;
        const uint32_t vDepth = rg.CreateTransientTexture(
            {TextureType::Texture2D, Format::D32Float, {32, 32, 1}, 1, 1, 1,
             MemoryType::GpuOnly, TextureUsage::DepthStencil});
        const uint32_t vShadow = rg.CreateTransientTexture(
            {TextureType::Texture2D, Format::D32Float, {32, 32, 1}, 1, 1, 1,
             MemoryType::GpuOnly, TextureUsage::DepthStencil});
        const uint32_t vCullArgs = rg.CreateTransientBuffer(
            {256, BufferUsage::Storage | BufferUsage::Indirect | BufferUsage::CopyDst,
             MemoryType::GpuOnly});
        const uint32_t vEnvLut = rg.CreateTransientBuffer(
            {256, BufferUsage::Storage | BufferUsage::CopyDst, MemoryType::GpuOnly});
        const uint32_t vOut =
            rg.ImportExternalTexture(extOut, ResourceState::Undefined, ResourceState::CopySrc);

        // 故意交错注册 Gfx / Compute 独立前置通道：Gfx0 -> Comp0 -> Gfx1 -> Comp1 -> GfxJoin
        std::array<renderer::graph::PassResourceUsage, 1> uGfx0{{
            {vDepth, renderer::graph::ResourceAccess::WriteDepthStencil, {0, 1, 0, 1}},
        }};
        rg.AddPass("Gfx0_DepthPrepass", QueueType::Graphics, uGfx0,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearDepthStencil(res.GetTextureView(vDepth), 1.0f, 0);
                   });

        std::array<renderer::graph::PassResourceUsage, 1> uComp0{{
            {vCullArgs, renderer::graph::ResourceAccess::CopyDst, {}},
        }};
        rg.AddPass("Comp0_AsyncCull", QueueType::Compute, uComp0,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearBuffer(res.GetBuffer(vCullArgs), 0, 16, 1u);
                   });

        std::array<renderer::graph::PassResourceUsage, 1> uGfx1{{
            {vShadow, renderer::graph::ResourceAccess::WriteDepthStencil, {0, 1, 0, 1}},
        }};
        rg.AddPass("Gfx1_ShadowDepth", QueueType::Graphics, uGfx1,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearDepthStencil(res.GetTextureView(vShadow), 1.0f, 0);
                   });

        std::array<renderer::graph::PassResourceUsage, 1> uComp1{{
            {vEnvLut, renderer::graph::ResourceAccess::CopyDst, {}},
        }};
        rg.AddPass("Comp1_AsyncEnvLut", QueueType::Compute, uComp1,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearBuffer(res.GetBuffer(vEnvLut), 0, 16, 2u);
                   });

        // 汇合通道：同时消费两个 Graphics 深度与两个 Async Compute 缓冲
        std::array<renderer::graph::PassResourceUsage, 5> uJoin{{
            {vDepth, renderer::graph::ResourceAccess::ReadDepthStencil, {0, 1, 0, 1}},
            {vShadow, renderer::graph::ResourceAccess::ReadDepthStencil, {0, 1, 0, 1}},
            {vCullArgs, renderer::graph::ResourceAccess::ReadIndirectArgs, {}},
            {vEnvLut, renderer::graph::ResourceAccess::ReadStorage, {}},
            {vOut, renderer::graph::ResourceAccess::WriteRenderTarget, {0, 1, 0, 1}},
        }};
        rg.AddPass("Gfx2_OpaqueJoin", QueueType::Graphics, uJoin,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearRenderTarget(res.GetTextureView(vOut),
                                            {ClearValue::Kind::Color, {0.2f, 0.5f, 0.8f, 1.0f}});
                   });

        RHI_EXPECT_OK(rg.Compile(*dev));
        const auto st = rg.GetStats();
        RHI_EXPECT_EQ(st.livePasses, 5u);
        if (dev->GetCaps().computeQueue && dev->GetQueue(QueueType::Compute) != nullptr) {
            // 交错注册的 4 个前置通道被同队列聚合为 2 个无互相等待的批次 + 1 个汇合批次 = 共 3 批
            RHI_EXPECT_EQ(st.submissionBatches, 3u);
            RHI_EXPECT_EQ(st.crossQueueSyncCount, 1u);
            RHI_EXPECT_EQ(st.asyncOverlapPasses, 2u);
        }

        std::array<CommandContext*, 2> ctxs{ctx0.get(), ctx1.get()};
        SubmissionToken lastTok{};
        RHI_EXPECT_OK(rg.ExecuteParallel(*dev, ctxs, &lastTok));
        RHI_EXPECT(lastTok.IsValid());
        for (const auto& t : rg.GetLastSubmittedTokens()) {
            RHI_EXPECT_OK(dev->WaitForToken(t, 5000000000ull));
        }

        // 验证跨队列 Graphics 专有状态 (RenderTarget) -> Compute (ShaderRead) 自动挂载 postBarriers (Q-104)
        rg.Reset();
        RHI_EXPECT_OK(ctx0->BeginFrame(1));
        const uint32_t vGfxRt = rg.CreateTransientTexture(
            {TextureType::Texture2D, Format::RGBA8Unorm, {32, 32, 1}, 1, 1, 1,
             MemoryType::GpuOnly, TextureUsage::ColorAttachment | TextureUsage::Sampled});
        const uint32_t vCompOut = rg.CreateTransientBuffer(
            {64, BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst,
             MemoryType::GpuOnly});
        const uint32_t vFinal =
            rg.ImportExternalTexture(extOut, ResourceState::CopySrc, ResourceState::CopySrc);

        std::array<renderer::graph::PassResourceUsage, 1> pA{{
            {vGfxRt, renderer::graph::ResourceAccess::WriteRenderTarget, {0, 1, 0, 1}},
        }};
        rg.AddPass("WriteRtOnGfx", QueueType::Graphics, pA,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearRenderTarget(res.GetTextureView(vGfxRt),
                                            {ClearValue::Kind::Color, {1.0f, 0.0f, 0.0f, 1.0f}});
                   });

        std::array<renderer::graph::PassResourceUsage, 2> pB{{
            {vGfxRt, renderer::graph::ResourceAccess::ReadSampled, {0, 1, 0, 1}},
            {vCompOut, renderer::graph::ResourceAccess::CopyDst, {}},
        }};
        rg.AddPass("SampleRtOnCompute", QueueType::Compute, pB,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearBuffer(res.GetBuffer(vCompOut), 0, 16, 7u);
                   });

        std::array<renderer::graph::PassResourceUsage, 2> pC{{
            {vCompOut, renderer::graph::ResourceAccess::ReadStorage, {}},
            {vFinal, renderer::graph::ResourceAccess::WriteRenderTarget, {0, 1, 0, 1}},
        }};
        rg.AddPass("ConsumeOnGfx", QueueType::Graphics, pC,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearRenderTarget(res.GetTextureView(vFinal),
                                            {ClearValue::Kind::Color, {0.0f, 1.0f, 0.0f, 1.0f}});
                   });

        RHI_EXPECT_OK(rg.Compile(*dev));
        RHI_EXPECT_OK(rg.Execute(*dev, *ctx0, &lastTok));
        for (const auto& t : rg.GetLastSubmittedTokens()) {
            RHI_EXPECT_OK(dev->WaitForToken(t, 5000000000ull));
        }

        rg.Shutdown(*dev);
        ctx0->Shutdown();
        ctx1->Shutdown();
        RHI_EXPECT_OK(dev->Destroy(extOut));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }
}

// ============================================================================
// 2. FPS 漫游相机、[0,1] 深度透视投影与世界空间 Gribb-Hartmann 视锥球体裁剪验证
// ============================================================================
void TestFpsCameraAndFrustumExtraction() {
    renderer::scene::FpsCamera cam;
    cam.SetPosition(0.0f, 0.0f, 10.0f);
    cam.SetAngles(0.0f, 0.0f);  // 朝向 -Z
    cam.SetProjection(60.0f, 0.5f, 100.0f);

    const auto frustum = cam.ExtractFrustumPlanes(16.0f / 9.0f);

    // 位于相机正前方 z = 0 的球体必在视锥内
    renderer::gpu_driven::GpuInstanceInput frontSphere{{0.0f, 0.0f, 0.0f, 1.0f}};
    RHI_EXPECT(renderer::gpu_driven::IndirectDrawDispatcher::TestSphereFrustumCpu(frontSphere,
                                                                                  frustum));

    // 位于相机背后 z = 25 的球体必被近平面裁剪
    renderer::gpu_driven::GpuInstanceInput behindSphere{{0.0f, 0.0f, 25.0f, 1.0f}};
    RHI_EXPECT(!renderer::gpu_driven::IndirectDrawDispatcher::TestSphereFrustumCpu(behindSphere,
                                                                                   frustum));

    // 位于超过远平面 z = -120 的球体必被远平面裁剪
    renderer::gpu_driven::GpuInstanceInput tooFarSphere{{0.0f, 0.0f, -120.0f, 1.0f}};
    RHI_EXPECT(!renderer::gpu_driven::IndirectDrawDispatcher::TestSphereFrustumCpu(tooFarSphere,
                                                                                   frustum));

    // 位于极右侧 x = +40, z = 0 的小球必被右平面裁剪
    renderer::gpu_driven::GpuInstanceInput sideOutSphere{{40.0f, 0.0f, 0.0f, 0.5f}};
    RHI_EXPECT(!renderer::gpu_driven::IndirectDrawDispatcher::TestSphereFrustumCpu(sideOutSphere,
                                                                                   frustum));

    // 测试原始鼠标旋转与俯仰钳制 ([-89, +89] 度) 以及 WASD + Sprint 位移
    renderer::scene::CameraInputState in{};
    in.moveForward = 1.0f;
    in.sprint = true;
    in.rawMouseDy = -100000.0f;  // 极端上仰输入必须安全钳制在 <= 89 度
    cam.Update(in, 0.5f);
    RHI_EXPECT(cam.GetPitchDeg() <= 89.01f && cam.GetPitchDeg() >= 88.9f);
    RHI_EXPECT(cam.GetPosition().y > 0.5f);
}

// ============================================================================
// 3. 真实 Vulkan 1.3 (llvmpipe) SceneRenderer 端到端渲染：
//    验证 GPU-Driven + Async Compute + 多线程 Secondary 与 CPU 回退逐字节像素一致 + 自绘 HUD/IME 叠加
// ============================================================================
void TestSceneRendererVulkanPixelParityAndHud() {
    std::unique_ptr<Device> dev;
    const std::array<QueueType, 2> reqQueues{QueueType::Graphics, QueueType::Compute};
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableStats = true;
    dd.requestedQueues = reqQueues;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    constexpr uint32_t kW = 128;
    constexpr uint32_t kH = 128;

    auto renderOffscreen = [&](bool forceCpuFallback, bool multiThreadAndSecondary, bool enableHud,
                               std::vector<std::byte>& outPixels,
                               renderer::SceneRendererStats* outStats) {
        Handle<Texture> targetTex{};
        Handle<Buffer> rbBuf{};
        RHI_EXPECT_OK(dev->CreateTexture(
            {TextureType::Texture2D, Format::RGBA8Unorm, {kW, kH, 1}, 1, 1, 1,
             MemoryType::GpuOnly, TextureUsage::ColorAttachment | TextureUsage::CopySrc},
            targetTex));
        RHI_EXPECT_OK(dev->CreateBuffer({kW * kH * 4, BufferUsage::CopyDst, MemoryType::Readback},
                                        rbBuf));

        renderer::SceneRendererConfig cfg{};
        cfg.instanceCount = 48;
        cfg.workerContextCount = multiThreadAndSecondary ? 2u : 1u;
        cfg.useSecondaryInOpaquePass = multiThreadAndSecondary;
        cfg.forceCpuCullingFallback = forceCpuFallback;
        cfg.enableHudOverlay = enableHud;
        cfg.enableCulledDiagnosticPass = true;

        renderer::SceneRenderer sr(*dev, {}, cfg);
        RHI_EXPECT_OK(sr.Initialize(Format::RGBA8Unorm));
        RHI_EXPECT_EQ(sr.IsGpuDrivenActive(), !forceCpuFallback);

        if (enableHud) {
            renderer::SceneFrameTextState txt{};
            txt.imeActive = true;
            txt.imePreedit = "nihao";
            txt.imeCursorOffset = 3;
            txt.committedText = "RHI";
            sr.SetTextOverlayState(txt);
        }

        SubmissionToken renderTok{};
        RHI_EXPECT_OK(
            sr.RenderToTexture(0, 1.0f / 60.0f, targetTex, ResourceState::CopySrc, &renderTok));
        RHI_EXPECT(renderTok.IsValid());
        if (outStats) *outStats = sr.GetLastFrameStats();

        Handle<CommandList> rbClH{};
        RHI_EXPECT_OK(
            dev->CreateCommandList({QueueType::Graphics, AutomaticBarrierMode::Disabled}, rbClH));
        CommandList* rbCl = dev->GetCommandList(rbClH);
        RHI_EXPECT_OK(rbCl->Begin());
        ReadbackTicket ticket{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *rbCl, {rbBuf, targetTex, 0, 0, TextureAspect::All, {kW, kH, 1}, 0, 0}, &ticket));
        RHI_EXPECT_OK(rbCl->End());

        SubmissionToken rbTok{};
        std::array<CommandList*, 1> sub{rbCl};
        std::array<SubmissionToken, 1> waits{renderTok};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({sub, waits}, &rbTok));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(rbTok, ticket));

        outPixels.resize(kW * kH * 4);
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(ticket, outPixels, 5000000000ull));

        sr.ShutdownResources();
        RHI_EXPECT_OK(dev->Destroy(rbClH));
        RHI_EXPECT_OK(dev->Destroy(rbBuf));
        RHI_EXPECT_OK(dev->Destroy(targetTex));
    };

    std::vector<std::byte> gpuMtPixels;
    std::vector<std::byte> cpuStPixels;
    std::vector<std::byte> hudPixels;
    renderer::SceneRendererStats gpuStats{};

    renderOffscreen(false, true, false, gpuMtPixels, &gpuStats);
    renderOffscreen(true, false, false, cpuStPixels, nullptr);
    renderOffscreen(false, true, true, hudPixels, nullptr);

    // 验证 RenderGraph 死通道剔除与 Async Compute 重叠统计
    RHI_EXPECT_EQ(gpuStats.graph.culledPasses, 1u);
    RHI_EXPECT_EQ(gpuStats.graph.livePasses, 4u);  // 无 HUD 时 4 个活跃通道
    if (dev->GetCaps().computeQueue) {
        RHI_EXPECT_EQ(gpuStats.graph.asyncOverlapPasses, 1u);
    }
    RHI_EXPECT(gpuStats.visibleInstances > 0u && gpuStats.visibleInstances < gpuStats.totalInstances);

    // 7.1 & T-03 & T-07: GPU-Driven + Async Compute + 多线程 Secondary 与单线程 CPU 回退逐字节完全一致
    RHI_EXPECT_EQ(std::memcmp(gpuMtPixels.data(), cpuStPixels.data(), gpuMtPixels.size()), 0);

    // 验证画面中心主雕像立方体（暖橙色）与右上角深蓝背景像素符合物理光照与 ACES 色调映射预期
    const auto* centerPx =
        reinterpret_cast<const uint8_t*>(gpuMtPixels.data()) + ((kH / 2) * kW + (kW / 2)) * 4;
    RHI_EXPECT(centerPx[0] > 120u);
    RHI_EXPECT(centerPx[0] > centerPx[1] && centerPx[1] > centerPx[2]);
    RHI_EXPECT_EQ(centerPx[3], 255u);

    const auto* skyCornerPx =
        reinterpret_cast<const uint8_t*>(gpuMtPixels.data()) + (4 * kW + (kW - 5)) * 4;
    RHI_EXPECT(skyCornerPx[0] < 60u && skyCornerPx[2] > skyCornerPx[0]);

    // 验证开启 DebugHudOverlay + IME 预编辑串后左上角 HUD 区域确实叠加了自绘面板与字符像素
    uint32_t hudDiffPixels = 0;
    for (uint32_t y = 6; y < 88; ++y) {
        for (uint32_t x = 6; x < 120; ++x) {
            const size_t off = (static_cast<size_t>(y) * kW + x) * 4;
            if (std::memcmp(gpuMtPixels.data() + off, hudPixels.data() + off, 4) != 0) {
                ++hudDiffPixels;
            }
        }
    }
    RHI_EXPECT(hudDiffPixels > 200u);

    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

// ============================================================================
// 4. SwapChain 稳态多帧 100% 池/缓存命中率、Resize 恢复与 Caps 受限回退验证 (7.3 & C-12)
// ============================================================================
void TestSceneRendererSteadyStatePoolHitAndCapsFallback() {
    // 4.1 稳态多帧渲染下 CommandContext / DescriptorCache / ResourcePool 100% 命中与编译缓存命中
    {
        std::unique_ptr<Device> dev;
        const std::array<QueueType, 2> reqQueues{QueueType::Graphics, QueueType::Compute};
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        dd.framesInFlight = 2;
        dd.enableStats = true;
        dd.requestedQueues = reqQueues;
        RHI_EXPECT_OK(CreateDevice(dd, dev));

        SwapChainDesc scDesc{};
        scDesc.width = 640;
        scDesc.height = 360;
        scDesc.imageCount = 2;
        scDesc.format = Format::RGBA8Unorm;
        Handle<SwapChain> scH{};
        RHI_EXPECT_OK(dev->CreateSwapChain(scDesc, scH));

        renderer::SceneRendererConfig cfg{};
        cfg.instanceCount = 64;
        cfg.workerContextCount = 2;
        cfg.useSecondaryInOpaquePass = true;
        cfg.enableHudOverlay = true;
        cfg.enableCulledDiagnosticPass = true;

        renderer::SceneRenderer sr(*dev, scH, cfg);
        RHI_EXPECT_OK(sr.Initialize());

        // 预热前 4 帧（填满双缓冲帧槽的 CommandContext、ResourcePool 与 DescriptorCache）
        for (uint64_t f = 0; f < 4; ++f) {
            RHI_EXPECT_OK(sr.RenderFrame(f, 1.0f / 60.0f));
        }

        const auto warm = sr.GetLastFrameStats();

        // 连续运行 20 帧稳态漫游渲染
        for (uint64_t f = 4; f < 24; ++f) {
            renderer::scene::CameraInputState in{};
            in.moveForward = 0.5f;
            in.rawMouseDx = 4.0f;
            sr.UpdateCamera(in, 1.0f / 60.0f);
            RHI_EXPECT_OK(sr.RenderFrame(f, 1.0f / 60.0f));
        }

        const auto steady = sr.GetLastFrameStats();
        RHI_EXPECT(steady.graph.compiledCacheHit);
        RHI_EXPECT_EQ(steady.graph.livePasses, 5u);
        RHI_EXPECT_EQ(steady.graph.culledPasses, 1u);
        RHI_EXPECT_EQ(steady.graph.asyncOverlapPasses, 1u);

        // 7.3 性能目标断言：稳态期间 0 新增池未命中（复用率 == 100%）
        RHI_EXPECT_EQ(steady.cmdContextMisses, warm.cmdContextMisses);
        RHI_EXPECT(steady.cmdContextHits > warm.cmdContextHits);
        RHI_EXPECT_EQ(steady.descriptorCacheMisses, warm.descriptorCacheMisses);
        RHI_EXPECT(steady.descriptorCacheHits > warm.descriptorCacheHits);
        RHI_EXPECT_EQ(steady.resourcePoolBufferMisses, warm.resourcePoolBufferMisses);
        RHI_EXPECT_EQ(steady.resourcePoolTextureMisses, warm.resourcePoolTextureMisses);

        // 验证窗口 Resize 后无缝重建瞬态/池化 HDR 附件并继续正常渲染
        RHI_EXPECT_OK(dev->GetSwapChain(scH)->Resize(800, 450));
        sr.OnResize(800, 450);
        RHI_EXPECT_OK(sr.RenderFrame(24, 1.0f / 60.0f));

        sr.ShutdownResources();
        RHI_EXPECT_OK(dev->Destroy(scH));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }

    // 4.2 C-12: 硬件不支持 computeQueue / computeShader / indirectDraw 时 SceneRenderer 无缝退化运行
    {
        Caps lowEnd = null_backend::MakeDefaultNullCaps();
        lowEnd.computeQueue = false;
        lowEnd.computeShader = false;
        lowEnd.indirectDraw = false;
        lowEnd.indirectDispatch = false;
        lowEnd.maxDrawIndirectCount = 1;
        lowEnd.bindless = false;
        lowEnd.bindlessUpdateAfterBind = false;
        lowEnd.bindlessPartiallyBound = false;
        lowEnd.maxBindlessSampledTextures = 0;
        lowEnd.maxBindlessStorageTextures = 0;
        lowEnd.maxBindlessSamplers = 0;
        lowEnd.maxBindlessBuffers = 0;
        lowEnd.maxBindlessDescriptors = 0;
        null_backend::SetNullCapsOverride(lowEnd);

        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));
        null_backend::SetNullCapsOverride(std::nullopt);

        SwapChainDesc scDesc{};
        scDesc.width = 320;
        scDesc.height = 240;
        scDesc.imageCount = 2;
        scDesc.format = Format::RGBA8Unorm;
        Handle<SwapChain> scH{};
        RHI_EXPECT_OK(dev->CreateSwapChain(scDesc, scH));

        renderer::SceneRenderer sr(*dev, scH);
        RHI_EXPECT_OK(sr.Initialize());
        RHI_EXPECT(!sr.IsGpuDrivenActive());

        for (uint64_t f = 0; f < 3; ++f) {
            RHI_EXPECT_OK(sr.RenderFrame(f, 1.0f / 60.0f));
        }
        const auto st = sr.GetLastFrameStats();
        RHI_EXPECT_EQ(st.graph.submissionBatches, 1u);  // Compute 通道自动回退至 Graphics 队列合并单批
        RHI_EXPECT_EQ(st.graph.asyncOverlapPasses, 0u);

        sr.ShutdownResources();
        RHI_EXPECT_OK(dev->Destroy(scH));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }
}

}  // namespace

int main() {
    TestRenderGraphAsyncComputeOverlap_R01();
    TestFpsCameraAndFrustumExtraction();
    TestSceneRendererVulkanPixelParityAndHud();
    TestSceneRendererSteadyStatePoolHitAndCapsFallback();
    return rhi_test::Summary("Scene_Renderer_EndToEnd");
}
