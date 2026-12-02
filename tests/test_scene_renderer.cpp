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
        lowEnd.multiDrawIndirectCount = false;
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

    // 4.3 高阶配置 (HighEnd: Bindless + RayTracing + Meshlet) 在无高阶 Caps 设备上自动降级而不报错
    {
        Caps noHighEnd = null_backend::MakeDefaultNullCaps();
        noHighEnd.bindless = false;
        noHighEnd.bindlessUpdateAfterBind = false;
        noHighEnd.bindlessPartiallyBound = false;
        noHighEnd.maxBindlessSampledTextures = 0;
        noHighEnd.maxBindlessStorageTextures = 0;
        noHighEnd.maxBindlessSamplers = 0;
        noHighEnd.maxBindlessBuffers = 0;
        noHighEnd.maxBindlessDescriptors = 0;
        noHighEnd.rayTracing = false;
        noHighEnd.rayQuery = false;
        noHighEnd.rayTracingUpdate = false;
        noHighEnd.rayTracingCompaction = false;
        noHighEnd.rayTracingIndirect = false;
        noHighEnd.meshShader = false;
        noHighEnd.taskShader = false;
        noHighEnd.meshShaderIndirect = false;
        null_backend::SetNullCapsOverride(noHighEnd);

        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));
        null_backend::SetNullCapsOverride(std::nullopt);

        SwapChainDesc scDesc{};
        scDesc.width = 320;
        scDesc.height = 200;
        scDesc.imageCount = 2;
        scDesc.format = Format::RGBA8Unorm;
        Handle<SwapChain> scH{};
        RHI_EXPECT_OK(dev->CreateSwapChain(scDesc, scH));

        renderer::SceneRenderer sr(*dev, scH, renderer::SceneRendererConfig::HighEnd());
        RHI_EXPECT_OK(sr.Initialize());
        RHI_EXPECT(!sr.IsBindlessActive());
        RHI_EXPECT(!sr.IsRayTracedShadowsActive());
        RHI_EXPECT(!sr.IsMeshletActive());

        for (uint64_t f = 0; f < 3; ++f) {
            RHI_EXPECT_OK(sr.RenderFrame(f, 1.0f / 60.0f));
        }
        const auto st = sr.GetLastFrameStats();
        RHI_EXPECT(!st.bindlessActive && !st.rayTracedShadowsActive && !st.meshletActive);

        sr.ShutdownResources();
        RHI_EXPECT_OK(dev->Destroy(scH));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }
}

static void ExpectNoValidationErrors(Device& dev, const char* phase) {
    if (!dev.GetDebugLayer()) return;
    auto diags = dev.GetDebugLayer()->GetRecentDiagnostics();
    uint32_t errCount = 0;
    for (const auto& d : diags) {
        if (d.severity == Severity::Error) {
            std::cerr << "[ValidationError][" << phase << "][" << d.category << "] " << d.message
                      << "\n";
            ++errCount;
        }
    }
    RHI_EXPECT_EQ(errCount, 0u);
}

// ============================================================================
// 5. RenderGraph AccelerationStructure 导入、WAW、跨队列同步与 C-09 收尾闭合验证
// ============================================================================
void TestRenderGraphAccelerationStructureBarriers() {
    for (BackendType backend : {BackendType::Null, BackendType::Vulkan}) {
        std::unique_ptr<Device> dev;
        const std::array<QueueType, 2> reqQueues{QueueType::Graphics, QueueType::Compute};
        DeviceDesc dd{};
        dd.backend = backend;
        dd.framesInFlight = 2;
        dd.enableDebugLayer = true;
        dd.requestedQueues = reqQueues;
        RHI_EXPECT_OK(CreateDevice(dd, dev));

        const auto& caps = dev->GetCaps();
        if (!caps.rayTracing || !caps.bindless) {
            RHI_EXPECT_OK(dev->Shutdown());
            continue;
        }

        // 准备最小静态立方体三角形 BLAS 与动态 TLAS
        const std::array<float, 9> triPos{0.0f, 0.5f, 0.0f, -0.5f, -0.5f, 0.0f,
                                          0.5f, -0.5f, 0.0f};
        Handle<Buffer> vb{};
        RHI_EXPECT_OK(dev->CreateBuffer(
            {sizeof(triPos), BufferUsage::AccelerationStructureInput | BufferUsage::CopyDst,
             MemoryType::GpuOnly},
            vb));
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer({vb, 0, sizeof(triPos)},
                                                            std::as_bytes(std::span(triPos))));

        GeometryDesc geom{};
        geom.kind = GeometryDesc::Kind::Triangles;
        geom.triangles.vertexBuffer = vb;
        geom.triangles.vertexCount = 3;
        geom.triangles.vertexStride = 12;
        geom.triangles.opaque = true;
        std::array<GeometryDesc, 1> geoms{geom};

        Handle<AccelerationStructure> blas{};
        RHI_EXPECT_OK(dev->CreateAccelerationStructure(
            {AccelerationStructureType::BottomLevel, geoms, 0, 0, {}, false, false, "TestRgBlas"},
            blas));

        Handle<AccelerationStructure> tlas{};
        RHI_EXPECT_OK(dev->CreateAccelerationStructure(
            {AccelerationStructureType::TopLevel, {}, 1, 0, {}, caps.rayTracingUpdate, false,
             "TestRgTlas"},
            tlas));

        Handle<Buffer> instBuf{};
        RHI_EXPECT_OK(dev->CreateBuffer(
            {sizeof(AccelerationStructureInstance), BufferUsage::AccelerationStructureInput,
             MemoryType::Upload},
            instBuf));
        {
            AccelerationStructureInstance inst{};
            inst.transform[0][0] = 1.0f;
            inst.transform[1][1] = 1.0f;
            inst.transform[2][2] = 1.0f;
            inst.instanceCustomIndexAndMask = (0xFFu << 24u);
            inst.accelerationStructureAddress =
                dev->GetAccelerationStructure(blas)->GetDeviceAddress();
            void* mapped = nullptr;
            RHI_EXPECT_OK(dev->MapBuffer(instBuf, &mapped));
            std::memcpy(mapped, &inst, sizeof(inst));
            dev->UnmapBuffer(instBuf);
        }

        std::unique_ptr<CommandContext> ctx;
        RHI_EXPECT_OK(CreateCommandContext(
            *dev,
            {QueueType::Graphics, CommandListLevel::Primary, AutomaticBarrierMode::Disabled, 2},
            ctx));
        RHI_EXPECT_OK(ctx->BeginFrame(0));

        // 先构建 BLAS 并转换至 AccelerationStructureRead
        {
            Handle<CommandList> clH{};
            RHI_EXPECT_OK(ctx->AcquireCommandList(
                {QueueType::Graphics, AutomaticBarrierMode::Disabled}, clH));
            CommandList* cl = dev->GetCommandList(clH);
            RHI_EXPECT_OK(cl->Begin());
            RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));
            BarrierDesc bvb{};
            bvb.buffer = vb;
            bvb.before = ResourceState::CopyDst;
            bvb.after = ResourceState::Common;
            cl->ResourceBarrier(bvb);
            cl->BuildAccelerationStructure(
                {blas, AccelerationStructureBuildMode::Build,
                 AccelerationStructureBuildFlags::PreferFastTrace, geoms});
            BarrierDesc bas{};
            bas.accelerationStructure = blas;
            bas.before = ResourceState::AccelerationStructureWrite;
            bas.after = ResourceState::AccelerationStructureRead;
            cl->ResourceBarrier(bas);
            RHI_EXPECT_OK(cl->End());
            std::array<CommandList*, 1> sub{cl};
            SubmissionToken tok{};
            RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({sub}, &tok));
            RHI_EXPECT_OK(ctx->FinalizeAndTrack(clH, tok));
            RHI_EXPECT_OK(dev->WaitForToken(tok, 5000000000ull));
        }

        // 5.1 契约负向校验：非法句柄、在 Compute 队列上声明 WriteAccelerationStructure、访问类型错配
        {
            renderer::graph::RenderGraph badRg;
            (void)badRg.ImportExternalAccelerationStructure({}, ResourceState::Undefined,
                                                            ResourceState::AccelerationStructureRead);
            RHI_EXPECT_ERR(badRg.Compile(*dev), ErrorCode::InvalidArgument);
        }
        {
            renderer::graph::RenderGraph badRg;
            uint32_t vAs = badRg.ImportExternalAccelerationStructure(
                tlas, ResourceState::Undefined, ResourceState::AccelerationStructureRead);
            std::array<renderer::graph::PassResourceUsage, 1> badU{{
                {vAs, renderer::graph::ResourceAccess::WriteAccelerationStructure, {}},
            }};
            badRg.AddPass("IllegalComputeAsBuild", QueueType::Compute, badU,
                          [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});
            RHI_EXPECT_ERR(badRg.Compile(*dev), ErrorCode::ValidationFailed);
        }
        {
            renderer::graph::RenderGraph badRg;
            uint32_t vAs = badRg.ImportExternalAccelerationStructure(
                tlas, ResourceState::Undefined, ResourceState::AccelerationStructureRead);
            std::array<renderer::graph::PassResourceUsage, 1> badU{{
                {vAs, renderer::graph::ResourceAccess::ReadStorage, {}},
            }};
            badRg.AddPass("MismatchedAccess", QueueType::Graphics, badU,
                          [](CommandList&, const renderer::graph::RenderGraphPassResources&) {},
                          true);
            RHI_EXPECT_ERR(badRg.Compile(*dev), ErrorCode::ValidationFailed);
        }

        // 5.2 正向全链路：BindlessHeap 注入 + Graphics TLAS Build -> WAW Update -> 跨队列 Compute ReadAS + 死通道剔除
        Handle<BindlessHeap> bHeap{};
        RHI_EXPECT_OK(dev->CreateBindlessHeap({8, 4, 4, 4, "RgTestBindlessHeap"}, bHeap));
        Handle<Buffer> extOutBuf{};
        RHI_EXPECT_OK(dev->CreateBuffer(
            {64, BufferUsage::Storage | BufferUsage::CopyDst | BufferUsage::CopySrc,
             MemoryType::GpuOnly},
            extOutBuf));

        RHI_EXPECT_OK(ctx->BeginFrame(1));
        renderer::graph::RenderGraph rg;
        rg.SetBindlessHeap(bHeap);
        const uint32_t vTlas = rg.ImportExternalAccelerationStructure(
            tlas, ResourceState::Undefined, ResourceState::AccelerationStructureRead);
        const uint32_t vOut =
            rg.ImportExternalBuffer(extOutBuf, ResourceState::Undefined, ResourceState::CopySrc);
        const uint32_t vDead =
            rg.CreateTransientBuffer({64, BufferUsage::Storage | BufferUsage::CopyDst});

        bool observedHeapInPass = false;
        std::array<renderer::graph::PassResourceUsage, 1> uBuild{{
            {vTlas, renderer::graph::ResourceAccess::WriteAccelerationStructure, {}},
        }};
        rg.AddPass("Pass1_TlasBuild", QueueType::Graphics, uBuild,
                   [&](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       observedHeapInPass = (res.GetBindlessHeap() == bHeap);
                       cl.BuildAccelerationStructure({res.GetAccelerationStructure(vTlas),
                                                      AccelerationStructureBuildMode::Build,
                                                      AccelerationStructureBuildFlags::None,
                                                      {},
                                                      instBuf,
                                                      0,
                                                      1});
                   });

        if (caps.rayTracingUpdate) {
            rg.AddPass("Pass2_TlasWawUpdate", QueueType::Graphics, uBuild,
                       [&](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                           cl.BuildAccelerationStructure({res.GetAccelerationStructure(vTlas),
                                                          AccelerationStructureBuildMode::Update,
                                                          AccelerationStructureBuildFlags::None,
                                                          {},
                                                          instBuf,
                                                          0,
                                                          1});
                       });
        }

        std::array<renderer::graph::PassResourceUsage, 2> uDeadConsumer{{
            {vTlas, renderer::graph::ResourceAccess::ReadAccelerationStructure, {}},
            {vDead, renderer::graph::ResourceAccess::CopyDst, {}},
        }};
        rg.AddPass("DeadAsConsumer", QueueType::Graphics, uDeadConsumer,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});

        std::array<renderer::graph::PassResourceUsage, 2> uCompConsumer{{
            {vTlas, renderer::graph::ResourceAccess::ReadAccelerationStructure, {}},
            {vOut, renderer::graph::ResourceAccess::CopyDst, {}},
        }};
        rg.AddPass("Pass3_AsyncComputeReadTlas", QueueType::Compute, uCompConsumer,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       RHI_EXPECT(res.GetAccelerationStructure(vTlas) == tlas);
                       cl.ClearBuffer(res.GetBuffer(vOut), 0, 16, 0xCAFEBABEu);
                   });

        RHI_EXPECT_OK(rg.Compile(*dev));
        const auto st = rg.GetStats();
        RHI_EXPECT_EQ(st.culledPasses, 1u);
        if (caps.computeQueue) {
            RHI_EXPECT_EQ(st.crossQueueSyncCount, 1u);
        }

        SubmissionToken tok{};
        RHI_EXPECT_OK(rg.Execute(*dev, *ctx, &tok));
        RHI_EXPECT_OK(dev->WaitForToken(tok, 5000000000ull));
        RHI_EXPECT(observedHeapInPass);

        ExpectNoValidationErrors(*dev, "RenderGraphAccelerationStructureBarriers");

        ctx->Shutdown();
        rg.Shutdown(*dev);
        RHI_EXPECT_OK(dev->Destroy(extOutBuf));
        RHI_EXPECT_OK(dev->Destroy(bHeap));
        RHI_EXPECT_OK(dev->Destroy(tlas));
        RHI_EXPECT_OK(dev->Destroy(blas));
        RHI_EXPECT_OK(dev->Destroy(instBuf));
        RHI_EXPECT_OK(dev->Destroy(vb));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }
}

// ============================================================================
// 6. Vulkan 端到端高阶全特性验证：Bindless PBR + 动态 TLAS RayQuery 阴影/AO + R-03 Task/Meshlet
// ============================================================================
void TestSceneRendererVulkanHighEndBindlessRtMeshlet() {
    std::unique_ptr<Device> dev;
    const std::array<QueueType, 2> reqQueues{QueueType::Graphics, QueueType::Compute};
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableDebugLayer = true;
    dd.enableStats = true;
    dd.requestedQueues = reqQueues;
    dd.appName = "RHI_SceneRenderer_HighEnd_Test";
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    const auto& caps = dev->GetCaps();
    std::cout << "[HighEndScene] Vulkan Caps: bindless=" << caps.bindless
              << ", rayTracing=" << caps.rayTracing << ", rayQuery=" << caps.rayQuery
              << ", meshShader=" << caps.meshShader << ", taskShader=" << caps.taskShader
              << ", meshIndirect=" << caps.meshShaderIndirect << "\n";

    constexpr uint32_t kW = 320;
    constexpr uint32_t kH = 200;

    auto renderConfigFrames = [&](const renderer::SceneRendererConfig& cfg, uint32_t numFrames,
                                  std::vector<std::byte>& outPixels,
                                  renderer::SceneRendererStats* outStats) {
        Handle<Texture> targetTex{};
        TextureDesc td{};
        td.type = TextureType::Texture2D;
        td.format = Format::RGBA8Unorm;
        td.extent = {kW, kH, 1};
        td.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
        RHI_EXPECT_OK(dev->CreateTexture(td, targetTex));

        Handle<Buffer> rbBuf{};
        BufferDesc rbd{};
        rbd.size = static_cast<uint64_t>(kW) * kH * 4;
        rbd.usage = BufferUsage::CopyDst;
        rbd.memory = MemoryType::Readback;
        RHI_EXPECT_OK(dev->CreateBuffer(rbd, rbBuf));

        renderer::SceneRenderer sr(*dev, {}, cfg);
        RHI_EXPECT_OK(sr.Initialize(Format::RGBA8Unorm));

        SubmissionToken renderTok{};
        for (uint32_t f = 0; f < numFrames; ++f) {
            RHI_EXPECT_OK(sr.RenderToTexture(f, 1.0f / 60.0f, targetTex, ResourceState::CopySrc,
                                             &renderTok));
        }
        if (outStats) *outStats = sr.GetLastFrameStats();

        Handle<CommandList> rbClH{};
        RHI_EXPECT_OK(
            dev->CreateCommandList({QueueType::Graphics, AutomaticBarrierMode::Disabled}, rbClH));
        CommandList* cl = dev->GetCommandList(rbClH);
        RHI_EXPECT_OK(cl->Begin());

        ReadbackTicket ticket{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *cl, {rbBuf, targetTex, 0, 0, TextureAspect::All, {kW, kH, 1}, 0, 0}, &ticket));
        RHI_EXPECT_OK(cl->End());

        std::array<CommandList*, 1> lists{cl};
        std::array<SubmissionToken, 1> waits{renderTok};
        SubmissionToken rbTok{};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({lists, waits, "HighEndReadback"},
                                                                 &rbTok));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(rbTok, ticket));

        outPixels.resize(static_cast<size_t>(kW) * kH * 4);
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(ticket, outPixels, 5000000000ull));

        sr.ShutdownResources();
        RHI_EXPECT_OK(dev->Destroy(rbClH));
        RHI_EXPECT_OK(dev->Destroy(rbBuf));
        RHI_EXPECT_OK(dev->Destroy(targetTex));
    };

    // 6.1 全高阶配置渲染 2 帧（验证第 0 帧 TLAS Build + 第 1 帧 TLAS Update + AsyncOverlap + 6 Live Passes）
    renderer::SceneRendererConfig fullHighEnd = renderer::SceneRendererConfig::HighEnd();
    fullHighEnd.instanceCount = 48;
    fullHighEnd.workerContextCount = 2;
    fullHighEnd.useSecondaryInOpaquePass = true;
    fullHighEnd.enableHudOverlay = false;
    fullHighEnd.enableCulledDiagnosticPass = true;

    std::vector<std::byte> fullPixels;
    renderer::SceneRendererStats fullStats{};
    renderConfigFrames(fullHighEnd, 2u, fullPixels, &fullStats);

    if (caps.bindless) RHI_EXPECT(fullStats.bindlessActive);
    if (caps.rayTracing && caps.rayQuery) {
        RHI_EXPECT(fullStats.rayTracedShadowsActive);
        RHI_EXPECT_EQ(fullStats.tlasBuildCount, 1u);
        if (caps.rayTracingUpdate) {
            RHI_EXPECT_EQ(fullStats.tlasUpdateCount, 1u);
        }
        RHI_EXPECT_EQ(fullStats.graph.livePasses, 6u);
    }
    if (caps.meshShader && caps.taskShader) {
        RHI_EXPECT(fullStats.meshletActive);
        if (caps.meshShaderIndirect) RHI_EXPECT(fullStats.meshletIndirectActive);
    }
    RHI_EXPECT_EQ(fullStats.graph.culledPasses, 1u);
    if (caps.computeQueue) {
        RHI_EXPECT_EQ(fullStats.graph.asyncOverlapPasses, 1u);
    }

    // 6.2 光线追踪阴影真实性验证：对比同场景开启 RT-Shadow 与关闭 RT-Shadow 的受遮挡像素亮度
    if (fullStats.rayTracedShadowsActive) {
        renderer::SceneRendererConfig noRtCfg = fullHighEnd;
        noRtCfg.enableRayTracedShadows = false;
        std::vector<std::byte> noRtPixels;
        renderConfigFrames(noRtCfg, 1u, noRtPixels, nullptr);

        auto lumaAt = [](const std::vector<std::byte>& buf, uint32_t x, uint32_t y) -> float {
            const auto* p = reinterpret_cast<const uint8_t*>(buf.data()) + (y * kW + x) * 4u;
            return 0.2126f * static_cast<float>(p[0]) + 0.7152f * static_cast<float>(p[1]) +
                   0.0722f * static_cast<float>(p[2]);
        };

        // 统计画面中央雕像与基座区域内被右上卫星遮挡产生显著阴影衰减（亮度下降 > 35）的像素数
        uint32_t shadowedPixelCount = 0;
        uint32_t unshadowedLitPixelCount = 0;
        for (uint32_t y = 55; y < 175; ++y) {
            for (uint32_t x = 90; x < 235; ++x) {
                const float lRt = lumaAt(fullPixels, x, y);
                const float lNoRt = lumaAt(noRtPixels, x, y);
                if (lNoRt > 95.0f && (lNoRt - lRt) > 35.0f) {
                    ++shadowedPixelCount;
                } else if (lNoRt > 95.0f && std::abs(lNoRt - lRt) < 12.0f) {
                    ++unshadowedLitPixelCount;
                }
            }
        }
        std::cout << "[HighEndScene] RayQuery shadow verification: shadowedPixels="
                  << shadowedPixelCount << ", unshadowedLitPixels=" << unshadowedLitPixelCount
                  << "\n";
        RHI_EXPECT(shadowedPixelCount > 250u);
        RHI_EXPECT(unshadowedLitPixelCount > 250u);
    }

    // 6.3 R-03 Task+Meshlet 管线与传统 Vertex DrawIndexedIndirect 管线像素级一致性验证
    if (fullStats.meshletActive) {
        renderer::SceneRendererConfig vertexPbrCfg = fullHighEnd;
        vertexPbrCfg.enableMeshletPipeline = false;
        std::vector<std::byte> vertexPbrPixels;
        renderer::SceneRendererStats vertexStats{};
        renderConfigFrames(vertexPbrCfg, 1u, vertexPbrPixels, &vertexStats);
        RHI_EXPECT(!vertexStats.meshletActive);

        double totalAbsDiff = 0.0;
        const size_t numChannels = static_cast<size_t>(kW) * kH * 3u;
        const auto* pm = reinterpret_cast<const uint8_t*>(fullPixels.data());
        const auto* pv = reinterpret_cast<const uint8_t*>(vertexPbrPixels.data());
        for (size_t i = 0; i < static_cast<size_t>(kW) * kH; ++i) {
            totalAbsDiff += std::abs(int(pm[i * 4 + 0]) - int(pv[i * 4 + 0]));
            totalAbsDiff += std::abs(int(pm[i * 4 + 1]) - int(pv[i * 4 + 1]));
            totalAbsDiff += std::abs(int(pm[i * 4 + 2]) - int(pv[i * 4 + 2]));
        }
        const double meanChannelDiff = totalAbsDiff / static_cast<double>(numChannels);
        std::cout << "[HighEndScene] R-03 Meshlet vs Vertex PBR mean RGB diff = "
                  << meanChannelDiff << " / 255\n";
        RHI_EXPECT(meanChannelDiff < 1.5);
    }

    // 6.4 验证 Bindless 多材质同屏区分度（广场钴蓝砖 B > R，中心暖象牙石材 R >= B）
    if (fullStats.bindlessActive) {
        uint32_t cobaltBluePixels = 0;
        uint32_t emeraldGreenPixels = 0;
        const auto* px = reinterpret_cast<const uint8_t*>(fullPixels.data());
        for (uint32_t y = 145; y < 192; ++y) {
            for (uint32_t x = 40; x < 280; ++x) {
                const uint8_t r = px[(y * kW + x) * 4 + 0];
                const uint8_t g = px[(y * kW + x) * 4 + 1];
                const uint8_t b = px[(y * kW + x) * 4 + 2];
                if (b > r + 35u && b > 85u) ++cobaltBluePixels;
                (void)g;
            }
        }
        for (uint32_t y = 65; y < 155; ++y) {
            for (uint32_t x = 20; x < 130; ++x) {
                const uint8_t r = px[(y * kW + x) * 4 + 0];
                const uint8_t g = px[(y * kW + x) * 4 + 1];
                const uint8_t b = px[(y * kW + x) * 4 + 2];
                if (g > r + 30u && g > b + 10u && g > 75u) ++emeraldGreenPixels;
            }
        }
        std::cout << "[HighEndScene] Bindless material pixels: cobaltPlaza=" << cobaltBluePixels
                  << ", emeraldPillar=" << emeraldGreenPixels << "\n";
        RHI_EXPECT(cobaltBluePixels > 300u);
        RHI_EXPECT(emeraldGreenPixels > 80u);
    }

    // 6.5 Vulkan 高阶全开 + HUD 连续 30 帧：验证异步多帧槽容量严格受控、稳态 0 新增未命中及 Validation 0 错误
    {
        Handle<Texture> targetTex{};
        RHI_EXPECT_OK(dev->CreateTexture(
            {TextureType::Texture2D, Format::RGBA8Unorm, {kW, kH, 1}, 1, 1, 1,
             MemoryType::GpuOnly, TextureUsage::ColorAttachment | TextureUsage::CopySrc},
            targetTex));

        renderer::SceneRendererConfig steadyCfg = renderer::SceneRendererConfig::HighEnd();
        steadyCfg.instanceCount = 48;
        steadyCfg.workerContextCount = 2;
        steadyCfg.useSecondaryInOpaquePass = true;
        steadyCfg.enableHudOverlay = true;
        steadyCfg.enableCulledDiagnosticPass = true;

        renderer::SceneRenderer sr(*dev, {}, steadyCfg);
        RHI_EXPECT_OK(sr.Initialize(Format::RGBA8Unorm));

        for (uint64_t f = 0; f < 6; ++f) {
            RHI_EXPECT_OK(
                sr.RenderToTexture(f, 1.0f / 60.0f, targetTex, ResourceState::CopySrc, nullptr));
        }
        const auto warmAsync = sr.GetLastFrameStats();

        // 阶段 A (f=6..19): 异步多帧并发推进，CommandContext 0 新增未命中，ResourcePool 严格不超过 3 帧槽上限
        for (uint64_t f = 6; f < 20; ++f) {
            renderer::scene::CameraInputState in{};
            in.moveRight = 0.25f;
            sr.UpdateCamera(in, 1.0f / 60.0f);
            RHI_EXPECT_OK(
                sr.RenderToTexture(f, 1.0f / 60.0f, targetTex, ResourceState::CopySrc, nullptr));
        }
        const auto afterAsync = sr.GetLastFrameStats();
        RHI_EXPECT(afterAsync.graph.compiledCacheHit);
        RHI_EXPECT_EQ(afterAsync.cmdContextMisses, warmAsync.cmdContextMisses);
        RHI_EXPECT(afterAsync.resourcePoolBufferMisses <= 5u * 3u);
        RHI_EXPECT(afterAsync.resourcePoolTextureMisses <= 3u * 3u);

        // 阶段 B (f=20..29): 池与描述符组合收敛后连续 10 帧 0 新增未命中（100% 命中）
        SubmissionToken prevTok{};
        RHI_EXPECT_OK(
            sr.RenderToTexture(20, 1.0f / 60.0f, targetTex, ResourceState::CopySrc, &prevTok));
        RHI_EXPECT_OK(dev->WaitForToken(prevTok, 5000000000ull));
        const auto convergedBase = sr.GetLastFrameStats();

        for (uint64_t f = 21; f < 30; ++f) {
            SubmissionToken tok{};
            RHI_EXPECT_OK(
                sr.RenderToTexture(f, 1.0f / 60.0f, targetTex, ResourceState::CopySrc, &tok));
            RHI_EXPECT_OK(dev->WaitForToken(tok, 5000000000ull));
        }
        const auto steady = sr.GetLastFrameStats();
        RHI_EXPECT(steady.graph.compiledCacheHit);
        RHI_EXPECT_EQ(steady.cmdContextMisses, convergedBase.cmdContextMisses);
        RHI_EXPECT_EQ(steady.descriptorCacheMisses, convergedBase.descriptorCacheMisses);
        RHI_EXPECT_EQ(steady.resourcePoolBufferMisses, convergedBase.resourcePoolBufferMisses);
        RHI_EXPECT_EQ(steady.resourcePoolTextureMisses, convergedBase.resourcePoolTextureMisses);
        if (caps.rayTracing && caps.rayQuery) {
            RHI_EXPECT(steady.rayTracedShadowsActive);
            RHI_EXPECT_EQ(steady.tlasBuildCount, 1u);
            if (caps.rayTracingUpdate) {
                RHI_EXPECT_EQ(steady.tlasUpdateCount, 29u);
            }
        } else {
            RHI_EXPECT(!steady.rayTracedShadowsActive);
            RHI_EXPECT_EQ(steady.tlasBuildCount, 0u);
            RHI_EXPECT_EQ(steady.tlasUpdateCount, 0u);
        }

        sr.ShutdownResources();
        RHI_EXPECT_OK(dev->Destroy(targetTex));
    }

    ExpectNoValidationErrors(*dev, "VulkanHighEndBindlessRtMeshlet");
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

}  // namespace

int main() {
    TestRenderGraphAsyncComputeOverlap_R01();
    TestFpsCameraAndFrustumExtraction();
    TestSceneRendererVulkanPixelParityAndHud();
    TestSceneRendererSteadyStatePoolHitAndCapsFallback();
    TestRenderGraphAccelerationStructureBarriers();
    TestSceneRendererVulkanHighEndBindlessRtMeshlet();
    return rhi_test::Summary("Scene_Renderer_EndToEnd");
}
