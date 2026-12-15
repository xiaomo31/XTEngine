#include <array>
#include <cstring>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#include "renderer/graph/render_graph.h"
#include "renderer/passes/gpu_driven_culler.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/core/rhi.h"
#include "test_framework.h"

using namespace rhi;

namespace {

static constexpr uint32_t kColorVertSpv[] = {
    0x07230203u, 0x00010000u, 0x00080001u, 0x0000001Bu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0009000Fu, 0x00000000u,
    0x00000003u, 0x6E69616Du, 0x00000000u, 0x00000009u, 0x0000000Bu, 0x0000000Cu,
    0x0000000Eu, 0x00050048u, 0x00000007u, 0x00000000u, 0x0000000Bu, 0x00000000u,
    0x00030047u, 0x00000007u, 0x00000002u, 0x00040047u, 0x0000000Bu, 0x0000001Eu,
    0x00000000u, 0x00040047u, 0x0000000Cu, 0x0000001Eu, 0x00000001u, 0x00040047u,
    0x0000000Eu, 0x0000001Eu, 0x00000000u, 0x00020013u, 0x00000001u, 0x00030021u,
    0x00000002u, 0x00000001u, 0x00030016u, 0x00000004u, 0x00000020u, 0x00040017u,
    0x00000005u, 0x00000004u, 0x00000003u, 0x00040017u, 0x00000006u, 0x00000004u,
    0x00000004u, 0x0003001Eu, 0x00000007u, 0x00000006u, 0x00040020u, 0x00000008u,
    0x00000003u, 0x00000007u, 0x0004003Bu, 0x00000008u, 0x00000009u, 0x00000003u,
    0x00040020u, 0x0000000Au, 0x00000001u, 0x00000005u, 0x0004003Bu, 0x0000000Au,
    0x0000000Bu, 0x00000001u, 0x0004003Bu, 0x0000000Au, 0x0000000Cu, 0x00000001u,
    0x00040020u, 0x0000000Du, 0x00000003u, 0x00000005u, 0x0004003Bu, 0x0000000Du,
    0x0000000Eu, 0x00000003u, 0x00040015u, 0x0000000Fu, 0x00000020u, 0x00000001u,
    0x0004002Bu, 0x0000000Fu, 0x00000010u, 0x00000000u, 0x0004002Bu, 0x00000004u,
    0x00000011u, 0x3F800000u, 0x00040020u, 0x00000012u, 0x00000003u, 0x00000006u,
    0x00050036u, 0x00000001u, 0x00000003u, 0x00000000u, 0x00000002u, 0x000200F8u,
    0x00000013u, 0x0004003Du, 0x00000005u, 0x00000014u, 0x0000000Bu, 0x00050051u,
    0x00000004u, 0x00000015u, 0x00000014u, 0x00000000u, 0x00050051u, 0x00000004u,
    0x00000016u, 0x00000014u, 0x00000001u, 0x00050051u, 0x00000004u, 0x00000017u,
    0x00000014u, 0x00000002u, 0x00070050u, 0x00000006u, 0x00000018u, 0x00000015u,
    0x00000016u, 0x00000017u, 0x00000011u, 0x00050041u, 0x00000012u, 0x00000019u,
    0x00000009u, 0x00000010u, 0x0003003Eu, 0x00000019u, 0x00000018u, 0x0004003Du,
    0x00000005u, 0x0000001Au, 0x0000000Cu, 0x0003003Eu, 0x0000000Eu, 0x0000001Au,
    0x000100FDu, 0x00010038u,
};

static constexpr uint32_t kColorFragSpv[] = {
    0x07230203u, 0x00010000u, 0x00080001u, 0x00000012u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0007000Fu, 0x00000004u,
    0x00000003u, 0x6E69616Du, 0x00000000u, 0x00000008u, 0x0000000Au, 0x00030010u,
    0x00000003u, 0x00000007u, 0x00040047u, 0x00000008u, 0x0000001Eu, 0x00000000u,
    0x00040047u, 0x0000000Au, 0x0000001Eu, 0x00000000u, 0x00020013u, 0x00000001u,
    0x00030021u, 0x00000002u, 0x00000001u, 0x00030016u, 0x00000004u, 0x00000020u,
    0x00040017u, 0x00000005u, 0x00000004u, 0x00000003u, 0x00040017u, 0x00000006u,
    0x00000004u, 0x00000004u, 0x00040020u, 0x00000007u, 0x00000001u, 0x00000005u,
    0x0004003Bu, 0x00000007u, 0x00000008u, 0x00000001u, 0x00040020u, 0x00000009u,
    0x00000003u, 0x00000006u, 0x0004003Bu, 0x00000009u, 0x0000000Au, 0x00000003u,
    0x0004002Bu, 0x00000004u, 0x0000000Bu, 0x3F800000u, 0x00050036u, 0x00000001u,
    0x00000003u, 0x00000000u, 0x00000002u, 0x000200F8u, 0x0000000Cu, 0x0004003Du,
    0x00000005u, 0x0000000Du, 0x00000008u, 0x00050051u, 0x00000004u, 0x0000000Eu,
    0x0000000Du, 0x00000000u, 0x00050051u, 0x00000004u, 0x0000000Fu, 0x0000000Du,
    0x00000001u, 0x00050051u, 0x00000004u, 0x00000010u, 0x0000000Du, 0x00000002u,
    0x00070050u, 0x00000006u, 0x00000011u, 0x0000000Eu, 0x0000000Fu, 0x00000010u,
    0x0000000Bu, 0x0003003Eu, 0x0000000Au, 0x00000011u, 0x000100FDu, 0x00010038u,
};

struct VtxPosColor {
    float x, y, z;
    float r, g, b;
};

struct VtxPos {
    float x, y, z;
};

// ============================================================================
// T-02 & C-03: Primary/Secondary 状态机与 InsideRenderPass 非法操作负例验证
// ============================================================================
void TestCommandListStateMachineAndSecondary_T02_C03() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.framesInFlight = 2;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    // Secondary 缺少 inheritance 或非 Graphics 队列必须拒绝
    Handle<CommandList> badSec{};
    CommandListDesc secMissingInh{};
    secMissingInh.level = CommandListLevel::Secondary;
    RHI_EXPECT_ERR(dev->CreateCommandList(secMissingInh, badSec), ErrorCode::InvalidArgument);

    std::array<Format, 1> colorFmts{Format::RGBA8Unorm};
    RenderPassInheritanceDesc inh{};
    inh.colorFormats = colorFmts;
    inh.sampleCount = 1;
    inh.renderArea = {0, 0, 64, 64};

    CommandListDesc secOnComp{};
    secOnComp.queueType = QueueType::Compute;
    secOnComp.level = CommandListLevel::Secondary;
    secOnComp.inheritance = &inh;
    RHI_EXPECT_ERR(dev->CreateCommandList(secOnComp, badSec), ErrorCode::Unsupported);

    // Primary InsideRenderPass 状态跃迁与未关闭 RenderPass 时的 End/Reset 拒绝
    Handle<Texture> rt{};
    Handle<TextureView> rtv{};
    RHI_EXPECT_OK(dev->CreateTexture(
        {TextureType::Texture2D, Format::RGBA8Unorm, {64, 64, 1}, 1, 1, 1, MemoryType::GpuOnly,
         TextureUsage::ColorAttachment | TextureUsage::CopySrc},
        rt));
    RHI_EXPECT_OK(dev->CreateTextureView({rt, TextureViewType::Texture2D, Format::RGBA8Unorm}, rtv));

    Handle<CommandList> priH{};
    RHI_EXPECT_OK(dev->CreateCommandList({}, priH));
    CommandList* pri = dev->GetCommandList(priH);
    RHI_EXPECT_EQ(pri->GetState(), CommandListState::ReadyForBegin);
    RHI_EXPECT_EQ(pri->GetLevel(), CommandListLevel::Primary);

    RHI_EXPECT_OK(pri->Begin());
    RHI_EXPECT_EQ(pri->GetState(), CommandListState::Recording);

    RenderPassAttachment att{rtv, LoadOp::Clear, StoreOp::Store, {}, false, {}};
    std::array<RenderPassAttachment, 1> atts{att};
    pri->BeginRenderPass({atts, {}, false, {0, 0, 64, 64}, "TestPass"});
    RHI_EXPECT_EQ(pri->GetState(), CommandListState::InsideRenderPass);

    // InsideRenderPass 下禁止直接 End 或 Reset
    RHI_EXPECT_ERR(pri->End(), ErrorCode::InvalidState);
    RHI_EXPECT_ERR(pri->Reset(), ErrorCode::InvalidState);

    pri->EndRenderPass();
    RHI_EXPECT_EQ(pri->GetState(), CommandListState::Recording);
    RHI_EXPECT_OK(pri->End());
    RHI_EXPECT_EQ(pri->GetState(), CommandListState::Executable);

    // Secondary 直接进入 InsideRenderPass；禁止直接提交至 Queue::Submit
    Handle<CommandList> secH{};
    CommandListDesc secDesc{};
    secDesc.queueType = QueueType::Graphics;
    secDesc.level = CommandListLevel::Secondary;
    secDesc.inheritance = &inh;
    RHI_EXPECT_OK(dev->CreateCommandList(secDesc, secH));
    CommandList* sec = dev->GetCommandList(secH);
    RHI_EXPECT_EQ(sec->GetLevel(), CommandListLevel::Secondary);
    RHI_EXPECT_OK(sec->Begin());
    RHI_EXPECT_EQ(sec->GetState(), CommandListState::InsideRenderPass);
    RHI_EXPECT_OK(sec->End());
    RHI_EXPECT_EQ(sec->GetState(), CommandListState::Executable);

    Queue* gfx = dev->GetQueue(QueueType::Graphics);
    std::array<CommandList*, 1> directSec{sec};
    RHI_EXPECT_ERR(gfx->Submit({directSec}), ErrorCode::ValidationFailed);

    // 附件格式不匹配的 Secondary 汇入 Primary 提交期必须返回 ValidationFailed
    std::array<Format, 1> wrongFmts{Format::BGRA8Unorm};
    RenderPassInheritanceDesc badInh{};
    badInh.colorFormats = wrongFmts;
    Handle<CommandList> mismatchSecH{};
    secDesc.inheritance = &badInh;
    RHI_EXPECT_OK(dev->CreateCommandList(secDesc, mismatchSecH));
    CommandList* mismatchSec = dev->GetCommandList(mismatchSecH);
    RHI_EXPECT_OK(mismatchSec->Begin());
    RHI_EXPECT_OK(mismatchSec->End());

    RHI_EXPECT_OK(pri->Reset());
    RHI_EXPECT_OK(pri->Begin());
    pri->BeginRenderPass({atts, {}, false, {0, 0, 64, 64}, "MismatchPass"});
    std::array<CommandList*, 1> badSecs{mismatchSec};
    pri->ExecuteSecondary(badSecs);
    pri->EndRenderPass();
    RHI_EXPECT_OK(pri->End());
    std::array<CommandList*, 1> priList{pri};
    RHI_EXPECT_ERR(gfx->Submit({priList}), ErrorCode::ValidationFailed);

    RHI_EXPECT_OK(dev->Destroy(mismatchSecH));
    RHI_EXPECT_OK(dev->Destroy(secH));
    RHI_EXPECT_OK(dev->Destroy(priH));
    RHI_EXPECT_OK(dev->Destroy(rtv));
    RHI_EXPECT_OK(dev->Destroy(rt));
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

// ============================================================================
// T-03, T-04, C-04, C-05 & 7.3: CommandContext 水位保护、1000 帧稳态 100% 池命中与 Vulkan 多线程 Secondary 录制
// ============================================================================
void TestCommandContextAndParallelSecondary_T03_T04() {
    // 1. Null 水位滞后保护 + 1000 帧稳态 100% 命中验证
    {
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));
        null_backend::SetAutoCompleteSubmissions(*dev, false);

        std::unique_ptr<CommandContext> ctx;
        CommandPoolDesc cpDesc{};
        cpDesc.queueType = QueueType::Graphics;
        cpDesc.initialCapacity = 1;
        RHI_EXPECT_OK(CreateCommandContext(*dev, cpDesc, ctx));

        RHI_EXPECT_OK(ctx->BeginFrame(0));
        Handle<CommandList> cl0{};
        RHI_EXPECT_OK(ctx->AcquireCommandList({}, cl0));
        RHI_EXPECT_EQ(ctx->GetStats().poolHits, 1u);
        RHI_EXPECT_EQ(ctx->GetStats().poolMisses, 0u);

        CommandList* p0 = dev->GetCommandList(cl0);
        RHI_EXPECT_OK(p0->Begin());
        RHI_EXPECT_OK(p0->End());
        SubmissionToken tok0{};
        std::array<CommandList*, 1> l0{p0};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({l0}, &tok0));
        RHI_EXPECT_OK(ctx->FinalizeAndTrack(cl0, tok0));
        RHI_EXPECT(!dev->IsTokenComplete(tok0));

        // C-05 / T-04: 水位尚未完成时 BeginFrame 禁止提前 Reset 复用，再次获取必须动态扩容
        RHI_EXPECT_OK(ctx->BeginFrame(1));
        RHI_EXPECT_EQ(ctx->GetStats().inFlightCount, 1u);
        Handle<CommandList> cl1{};
        RHI_EXPECT_OK(ctx->AcquireCommandList({}, cl1));
        RHI_EXPECT(cl1 != cl0);
        RHI_EXPECT_EQ(ctx->GetStats().poolMisses, 1u);

        CommandList* p1 = dev->GetCommandList(cl1);
        RHI_EXPECT_OK(p1->Begin());
        RHI_EXPECT_OK(p1->End());
        SubmissionToken tok1{};
        std::array<CommandList*, 1> l1{p1};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({l1}, &tok1));
        RHI_EXPECT_OK(ctx->FinalizeAndTrack(cl1, tok1));

        // 推进完成水位后，连续 1000 帧稳态渲染下池命中率 == 100%（重分配次数 == 0）
        null_backend::AdvanceQueueCompleted(*dev, QueueType::Graphics, tok1.value);
        null_backend::SetAutoCompleteSubmissions(*dev, true);

        const uint64_t missesAfterWarmup = ctx->GetStats().poolMisses;
        const uint64_t hitsBeforeSteady = ctx->GetStats().poolHits;
        for (uint64_t f = 2; f < 1002; ++f) {
            RHI_EXPECT_OK(ctx->BeginFrame(f));
            Handle<CommandList> h{};
            RHI_EXPECT_OK(ctx->AcquireCommandList({}, h));
            CommandList* cl = dev->GetCommandList(h);
            RHI_EXPECT_OK(cl->Begin());
            RHI_EXPECT_OK(cl->End());
            SubmissionToken tok{};
            std::array<CommandList*, 1> sub{cl};
            RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({sub}, &tok));
            RHI_EXPECT_OK(ctx->FinalizeAndTrack(h, tok));
        }
        RHI_EXPECT_EQ(ctx->GetStats().poolMisses, missesAfterWarmup);
        RHI_EXPECT_EQ(ctx->GetStats().poolHits - hitsBeforeSteady, 1000u);

        ctx->Shutdown();
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }

    // 2. 真实 Vulkan (llvmpipe) 4 线程并行录制 Secondary CommandList 汇入四象限像素确定性校验
    {
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Vulkan;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));

        Handle<Texture> rt{};
        Handle<TextureView> rtv{};
        RHI_EXPECT_OK(dev->CreateTexture(
            {TextureType::Texture2D, Format::RGBA8Unorm, {64, 64, 1}, 1, 1, 1, MemoryType::GpuOnly,
             TextureUsage::ColorAttachment | TextureUsage::CopySrc},
            rt));
        RHI_EXPECT_OK(dev->CreateTextureView(
            {rt, TextureViewType::Texture2D, Format::RGBA8Unorm}, rtv));

        Handle<Shader> vs{}, fs{};
        RHI_EXPECT_OK(dev->CreateShader(
            {ShaderStage::Vertex, ShaderLanguage::SPIRV,
             std::as_bytes(std::span(kColorVertSpv)), "main", "QuadVS"},
            vs));
        RHI_EXPECT_OK(dev->CreateShader(
            {ShaderStage::Fragment, ShaderLanguage::SPIRV,
             std::as_bytes(std::span(kColorFragSpv)), "main", "QuadFS"},
            fs));

        Handle<PipelineLayout> pl{};
        RHI_EXPECT_OK(dev->CreatePipelineLayout({}, pl));

        std::array<Format, 1> rtFmts{Format::RGBA8Unorm};
        std::array<VertexBinding, 1> vbs{{{0, sizeof(VtxPosColor), false, 1}}};
        std::array<VertexAttribute, 2> vas{{
            {0, 0, Format::RGB32Float, 0},
            {1, 0, Format::RGB32Float, 12},
        }};
        PipelineDesc pd{};
        pd.type = PipelineType::Graphics;
        pd.vertexShader = vs;
        pd.fragmentShader = fs;
        pd.layout = pl;
        pd.vertexInput = {vbs, vas};
        pd.rasterizer.cullMode = CullMode::None;
        pd.renderTargetFormats = rtFmts;
        Handle<Pipeline> pso{};
        RHI_EXPECT_OK(dev->CreatePipeline(pd, pso));

        // 4 个象限各 6 顶点组成满象限矩形：红(左上)、绿(右上)、蓝(左下)、黄(右下)
        // 注意 Vulkan 负高度视口下 NDC Y=+1 为上方，Y=-1 为下方
        struct QuadDef {
            float x0, y0, x1, y1;
            float r, g, b;
        };
        const std::array<QuadDef, 4> quads{{
            {-1.0f,  0.0f,  0.0f,  1.0f, 1.0f, 0.0f, 0.0f},  // 左上：红
            { 0.0f,  0.0f,  1.0f,  1.0f, 0.0f, 1.0f, 0.0f},  // 右上：绿
            {-1.0f, -1.0f,  0.0f,  0.0f, 0.0f, 0.0f, 1.0f},  // 左下：蓝
            { 0.0f, -1.0f,  1.0f,  0.0f, 1.0f, 1.0f, 0.0f},  // 右下：黄
        }};
        std::vector<VtxPosColor> allVerts;
        for (const auto& q : quads) {
            allVerts.push_back({q.x0, q.y0, 0.0f, q.r, q.g, q.b});
            allVerts.push_back({q.x1, q.y0, 0.0f, q.r, q.g, q.b});
            allVerts.push_back({q.x1, q.y1, 0.0f, q.r, q.g, q.b});
            allVerts.push_back({q.x0, q.y0, 0.0f, q.r, q.g, q.b});
            allVerts.push_back({q.x1, q.y1, 0.0f, q.r, q.g, q.b});
            allVerts.push_back({q.x0, q.y1, 0.0f, q.r, q.g, q.b});
        }

        Handle<Buffer> vb{}, rbBuf{};
        const uint64_t vbBytesSize = allVerts.size() * sizeof(VtxPosColor);
        RHI_EXPECT_OK(dev->CreateBuffer(
            {vbBytesSize, BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::GpuOnly}, vb));
        RHI_EXPECT_OK(dev->CreateBuffer(
            {64 * 64 * 4, BufferUsage::CopyDst, MemoryType::Readback}, rbBuf));
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {vb, 0, vbBytesSize},
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(allVerts.data()),
                                       vbBytesSize)));

        std::unique_ptr<CommandContext> mainCtx;
        RHI_EXPECT_OK(CreateCommandContext(*dev, {QueueType::Graphics, CommandListLevel::Primary,
                                                  AutomaticBarrierMode::Inherit, 2, "MainCtx"},
                                           mainCtx));
        std::array<std::unique_ptr<CommandContext>, 4> workerCtxs;
        for (size_t i = 0; i < 4; ++i) {
            RHI_EXPECT_OK(CreateCommandContext(
                *dev,
                {QueueType::Graphics, CommandListLevel::Secondary, AutomaticBarrierMode::Inherit,
                 1, "WorkerSecCtx"},
                workerCtxs[i]));
            RHI_EXPECT_OK(workerCtxs[i]->BeginFrame(0));
        }
        RHI_EXPECT_OK(mainCtx->BeginFrame(0));

        RenderPassInheritanceDesc inh{};
        inh.colorFormats = rtFmts;
        inh.sampleCount = 1;
        inh.renderArea = {0, 0, 64, 64};

        std::array<Handle<CommandList>, 4> secHandles{};
        std::array<CommandList*, 4> secPtrs{};
        std::vector<std::thread> workers;
        for (size_t w = 0; w < 4; ++w) {
            workers.emplace_back([&, w]() {
                RHI_EXPECT_OK(workerCtxs[w]->AcquireSecondaryCommandList(inh, secHandles[w]));
                CommandList* scl = dev->GetCommandList(secHandles[w]);
                secPtrs[w] = scl;
                RHI_EXPECT_OK(scl->Begin());
                scl->SetPipeline(pso);
                scl->SetVertexBuffer(0, vb, 0);
                scl->Draw(6, 1, static_cast<uint32_t>(w * 6), 0);
                RHI_EXPECT_OK(scl->End());
            });
        }
        for (auto& t : workers) t.join();

        Handle<CommandList> priH{};
        RHI_EXPECT_OK(mainCtx->AcquireCommandList({}, priH));
        CommandList* pri = dev->GetCommandList(priH);
        RHI_EXPECT_OK(pri->Begin());
        RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*pri));

        RenderPassAttachment att{rtv, LoadOp::Clear, StoreOp::Store,
                                 {ClearValue::Kind::Color, {0.0f, 0.0f, 0.0f, 1.0f}}, false, {}};
        std::array<RenderPassAttachment, 1> atts{att};
        pri->BeginRenderPass({atts, {}, false, {0, 0, 64, 64}, "ParallelQuadPass"});
        pri->ExecuteSecondary(secPtrs);
        pri->EndRenderPass();

        ReadbackTicket ticket{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *pri, {rbBuf, rt, 0, 0, TextureAspect::All, {64, 64, 1}, 0, 0}, &ticket));
        RHI_EXPECT_OK(pri->End());

        SubmissionToken tok{};
        std::array<CommandList*, 1> sub{pri};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({sub}, &tok));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok, ticket));

        RHI_EXPECT_OK(mainCtx->FinalizeAndTrack(priH, tok));
        for (size_t w = 0; w < 4; ++w) {
            RHI_EXPECT_OK(workerCtxs[w]->FinalizeAndTrack(secHandles[w], tok));
        }

        std::vector<std::byte> pixels(64 * 64 * 4);
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(ticket, pixels, 5000000000ull));

        auto sampleRgba = [&](uint32_t x, uint32_t y) {
            const uint8_t* p =
                reinterpret_cast<const uint8_t*>(pixels.data()) + (y * 64 + x) * 4;
            return std::array<uint8_t, 4>{p[0], p[1], p[2], p[3]};
        };
        // 左上(16,16)=红, 右上(48,16)=绿, 左下(16,48)=蓝, 右下(48,48)=黄
        auto tl = sampleRgba(16, 16);
        auto tr = sampleRgba(48, 16);
        auto bl = sampleRgba(16, 48);
        auto br = sampleRgba(48, 48);
        RHI_EXPECT(tl[0] > 240 && tl[1] < 15 && tl[2] < 15);
        RHI_EXPECT(tr[0] < 15 && tr[1] > 240 && tr[2] < 15);
        RHI_EXPECT(bl[0] < 15 && bl[1] < 15 && bl[2] > 240);
        RHI_EXPECT(br[0] > 240 && br[1] > 240 && br[2] < 15);

        for (auto& wc : workerCtxs) wc->Shutdown();
        mainCtx->Shutdown();
        RHI_EXPECT_OK(dev->Destroy(rbBuf));
        RHI_EXPECT_OK(dev->Destroy(vb));
        RHI_EXPECT_OK(dev->Destroy(pso));
        RHI_EXPECT_OK(dev->Destroy(pl));
        RHI_EXPECT_OK(dev->Destroy(fs));
        RHI_EXPECT_OK(dev->Destroy(vs));
        RHI_EXPECT_OK(dev->Destroy(rtv));
        RHI_EXPECT_OK(dev->Destroy(rt));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }
}

// ============================================================================
// T-04, T-05 & C-06: ResourcePool 多队列水位保护与 DescriptorCache 阶段拆分 + Vulkan 多池轮转
// ============================================================================
void TestResourcePoolAndDescriptorCache_T04_T05() {
    // 1. ResourcePool 多队列 SubmissionToken 水位保护 (Q-09)
    {
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        dd.framesInFlight = 2;
        std::array<QueueType, 2> reqQueues{QueueType::Graphics, QueueType::Compute};
        dd.requestedQueues = reqQueues;
        RHI_EXPECT_OK(CreateDevice(dd, dev));
        null_backend::SetAutoCompleteSubmissions(*dev, false);

        std::unique_ptr<ResourcePool> pool;
        RHI_EXPECT_OK(CreateResourcePool(*dev, pool));

        BufferDesc bd{1024, BufferUsage::Storage | BufferUsage::CopyDst, MemoryType::GpuOnly};
        Handle<Buffer> b0{};
        RHI_EXPECT_OK(pool->AcquireBuffer(bd, b0));
        RHI_EXPECT_EQ(pool->GetStats().bufferMisses, 1u);

        Handle<CommandList> gClH{}, cClH{};
        RHI_EXPECT_OK(dev->CreateCommandList({QueueType::Graphics}, gClH));
        RHI_EXPECT_OK(dev->CreateCommandList({QueueType::Compute}, cClH));
        CommandList* gCl = dev->GetCommandList(gClH);
        CommandList* cCl = dev->GetCommandList(cClH);
        RHI_EXPECT_OK(gCl->Begin());
        RHI_EXPECT_OK(gCl->End());
        RHI_EXPECT_OK(cCl->Begin());
        RHI_EXPECT_OK(cCl->End());

        SubmissionToken gfxTok{}, compTok{};
        std::array<CommandList*, 1> gl{gCl};
        std::array<CommandList*, 1> cl{cCl};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({gl}, &gfxTok));
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Compute)->Submit({cl}, &compTok));

        std::array<SubmissionToken, 2> uses{gfxTok, compTok};
        pool->ReleaseBuffer(b0, uses);

        // 仅推进 Graphics 队列，Compute 队列仍未完成：禁止提前复用 b0
        null_backend::AdvanceQueueCompleted(*dev, QueueType::Graphics, gfxTok.value);
        Handle<Buffer> b1{};
        RHI_EXPECT_OK(pool->AcquireBuffer(bd, b1));
        RHI_EXPECT(b1 != b0);
        RHI_EXPECT_EQ(pool->GetStats().bufferHits, 0u);

        // 推进 Compute 队列完成后，b0 可安全出池复用
        null_backend::AdvanceQueueCompleted(*dev, QueueType::Compute, compTok.value);
        Handle<Buffer> b2{};
        RHI_EXPECT_OK(pool->AcquireBuffer(bd, b2));
        RHI_EXPECT_EQ(b2, b0);
        RHI_EXPECT_EQ(pool->GetStats().bufferHits, 1u);

        pool->ReleaseBuffer(b1, {});
        pool->ReleaseBuffer(b2, {});
        pool->AdvanceFrame();
        pool->AdvanceFrame();
        pool->AdvanceFrame();
        pool->TrimUnused(2);
        RHI_EXPECT_EQ(pool->GetStats().idleBuffers, 0u);

        pool->Shutdown();
        RHI_EXPECT_OK(dev->Destroy(cClH));
        RHI_EXPECT_OK(dev->Destroy(gClH));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }

    // 2. DescriptorCache: Vertex/Fragment 阶段拆分 >=95% 命中率 + 代际变更防伪命中 + Vulkan >128 多池轮转
    {
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Vulkan;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));

        std::unique_ptr<DescriptorCache> cache;
        RHI_EXPECT_OK(CreateDescriptorCache(*dev, cache, {8, 128}));

        std::array<BindingLayoutItem, 1> vsItem{{
            {0, BindingType::UniformBuffer, 1, ShaderStageFlags::Vertex, false, {}},
        }};
        std::array<BindingLayoutItem, 1> fsItem{{
            {0, BindingType::UniformBuffer, 1, ShaderStageFlags::Fragment, false, {}},
        }};
        Handle<BindingLayout> vsLayout{}, fsLayout{};
        RHI_EXPECT_OK(dev->CreateBindingLayout({vsItem, "StageVS_BL"}, vsLayout));
        RHI_EXPECT_OK(dev->CreateBindingLayout({fsItem, "StageFS_BL"}, fsLayout));

        Handle<Buffer> vsBuf{};
        RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::Uniform, MemoryType::GpuOnly}, vsBuf));
        std::array<Handle<Buffer>, 4> matBufs{};
        for (auto& mb : matBufs) {
            RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::Uniform, MemoryType::GpuOnly}, mb));
        }

        // 模拟 200 次阶段拆分绑定请求（5 个唯一集合，预期命中 195/200 = 97.5% >= 95%）
        cache->BeginFrame(1);
        for (uint32_t draw = 0; draw < 100; ++draw) {
            std::array<BindingItem, 1> vi{{{0, 0, vsBuf, {}, {}, {}, {}, 0, 0}}};
            Handle<BindingSet> vSet{};
            RHI_EXPECT_OK(cache->AcquireOrUpdateSet({vsLayout, vi}, 0, vSet));

            std::array<BindingItem, 1> fi{{{0, 0, matBufs[draw % 4], {}, {}, {}, {}, 0, 0}}};
            Handle<BindingSet> fSet{};
            RHI_EXPECT_OK(cache->AcquireOrUpdateSet({fsLayout, fi}, 0, fSet));
        }
        DescriptorCacheStats st = cache->GetCacheStats();
        RHI_EXPECT_EQ(st.cacheMisses, 5u);
        RHI_EXPECT_EQ(st.cacheHits, 195u);
        double hitRate = static_cast<double>(st.cacheHits) /
                         static_cast<double>(st.cacheHits + st.cacheMisses);
        RHI_EXPECT(hitRate >= 0.95);

        // C-06: 底层 Buffer 销毁并重创（即便传入相同伪造哈希，Handle generation 不同也绝不伪命中）
        std::vector<Handle<Buffer>> extraBufs;
        extraBufs.reserve(180);
        for (int i = 0; i < 180; ++i) {
            Handle<Buffer> b{};
            RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::Uniform, MemoryType::GpuOnly}, b));
            extraBufs.push_back(b);
            std::array<BindingItem, 1> item{{{0, 0, b, {}, {}, {}, {}, 0, 0}}};
            Handle<BindingSet> bs{};
            // 超过单 VkDescriptorPoolChunk 128 容量上限，验证 Vulkan 后端自动多池轮转零报错
            RHI_EXPECT_OK(cache->AcquireOrUpdateSet({fsLayout, item}, 0, bs));
            RHI_EXPECT(bs.IsValid());
        }
        RHI_EXPECT(cache->GetCacheStats().activePools >= 2u);

        // 验证同碰撞哈希但不同缓冲/代际不会伪命中
        Handle<Buffer> destroyedSlot = extraBufs.back();
        extraBufs.pop_back();
        RHI_EXPECT_OK(dev->Destroy(destroyedSlot));
        dev->CollectGarbage();
        Handle<Buffer> recreatedBuf{};
        RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::Uniform, MemoryType::GpuOnly},
                                        recreatedBuf));
        std::array<BindingItem, 1> recItem{{{0, 0, recreatedBuf, {}, {}, {}, {}, 0, 0}}};
        const uint64_t missesBefore = cache->GetCacheStats().cacheMisses;
        Handle<BindingSet> recSet{};
        RHI_EXPECT_OK(cache->AcquireOrUpdateSet({fsLayout, recItem}, 0x12345678ULL, recSet));
        RHI_EXPECT_EQ(cache->GetCacheStats().cacheMisses, missesBefore + 1);

        // 过期帧清理回收
        cache->CollectExpiredSets(100);
        RHI_EXPECT_EQ(cache->GetCacheStats().allocatedSets, 0u);

        cache->Shutdown();
        RHI_EXPECT_OK(dev->Destroy(recreatedBuf));
        for (auto b : extraBufs) RHI_EXPECT_OK(dev->Destroy(b));
        for (auto b : matBufs) RHI_EXPECT_OK(dev->Destroy(b));
        RHI_EXPECT_OK(dev->Destroy(vsBuf));
        RHI_EXPECT_OK(dev->Destroy(fsLayout));
        RHI_EXPECT_OK(dev->Destroy(vsLayout));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }
}

// ============================================================================
// T-06, C-08, C-09, C-10 & 7.3: RenderGraph 死通道剔除、瞬态别名、WAW 强屏障、只读折叠与 Vulkan 执行
// ============================================================================
void TestRenderGraphCompileAndExecute_T06_C08_C09_C10() {
    // 1. Null 契约验证：死通道剔除、外部 finalState 闭合、瞬态别名区间、只读屏障折叠、WAW 保留与拓扑缓存
    {
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));

        std::unique_ptr<CommandContext> ctx;
        RHI_EXPECT_OK(CreateCommandContext(*dev, {}, ctx));
        RHI_EXPECT_OK(ctx->BeginFrame(0));

        SwapChainDesc scDesc{};
        scDesc.width = 128;
        scDesc.height = 128;
        scDesc.format = Format::RGBA8Unorm;
        scDesc.extraUsage = TextureUsage::CopyDst | TextureUsage::CopySrc;
        Handle<SwapChain> scH{};
        RHI_EXPECT_OK(dev->CreateSwapChain(scDesc, scH));
        Handle<Texture> extOut = dev->GetSwapChain(scH)->GetImage(0);
        RHI_EXPECT(extOut.IsValid());

        renderer::graph::RenderGraph rg;
        auto buildGraph = [&]() {
            rg.Reset();
            uint32_t tA = rg.CreateTransientTexture(
                {TextureType::Texture2D, Format::RGBA8Unorm, {128, 128, 1}, 1, 1, 1,
                 MemoryType::GpuOnly, TextureUsage::ColorAttachment | TextureUsage::Sampled});
            uint32_t tDead = rg.CreateTransientTexture(
                {TextureType::Texture2D, Format::RGBA8Unorm, {128, 128, 1}, 1, 1, 1,
                 MemoryType::GpuOnly, TextureUsage::ColorAttachment});
            uint32_t tUav = rg.CreateTransientBuffer(
                {4096, BufferUsage::Storage | BufferUsage::CopySrc, MemoryType::GpuOnly});
            uint32_t tB = rg.CreateTransientTexture(
                {TextureType::Texture2D, Format::RGBA8Unorm, {128, 128, 1}, 1, 1, 1,
                 MemoryType::GpuOnly,
                 TextureUsage::ColorAttachment | TextureUsage::CopySrc | TextureUsage::CopyDst});
            uint32_t outId = rg.ImportExternalTexture(extOut, ResourceState::Undefined,
                                                      ResourceState::Present);

            std::array<renderer::graph::PassResourceUsage, 2> u1{{
                {tA, renderer::graph::ResourceAccess::WriteRenderTarget, {0, 1, 0, 1}},
                {tUav, renderer::graph::ResourceAccess::WriteStorage, {}},
            }};
            rg.AddPass("Pass1_WriteA_Uav1", QueueType::Graphics, u1,
                       [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});

            // 死通道：只写未被外部输出依赖的 tDead，且只读 tA
            std::array<renderer::graph::PassResourceUsage, 2> uDead{{
                {tA, renderer::graph::ResourceAccess::ReadSampled, {0, 1, 0, 1}},
                {tDead, renderer::graph::ResourceAccess::WriteRenderTarget, {0, 1, 0, 1}},
            }};
            rg.AddPass("DeadPass_Unused", QueueType::Graphics, uDead,
                       [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});

            // 连续第二次 WriteStorage 到 tUav (验证 C-08 WAW 不被折叠)，同时读 tA
            std::array<renderer::graph::PassResourceUsage, 2> u2{{
                {tA, renderer::graph::ResourceAccess::ReadSampled, {0, 1, 0, 1}},
                {tUav, renderer::graph::ResourceAccess::WriteStorage, {}},
            }};
            rg.AddPass("Pass2_ReadA_Uav2", QueueType::Graphics, u2,
                       [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});

            // 连续再次只读 tA (验证 7.3 连续只读状态折叠冗余屏障)，并写 tB
            std::array<renderer::graph::PassResourceUsage, 3> u3{{
                {tA, renderer::graph::ResourceAccess::ReadSampled, {0, 1, 0, 1}},
                {tUav, renderer::graph::ResourceAccess::ReadStorage, {}},
                {tB, renderer::graph::ResourceAccess::WriteRenderTarget, {0, 1, 0, 1}},
            }};
            rg.AddPass("Pass3_ReadA_WriteB", QueueType::Graphics, u3,
                       [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});

            // 将 tB 拷贝至外部输出 outId（随后帧图自动闭合 outId -> Present）
            std::array<renderer::graph::PassResourceUsage, 2> u4{{
                {tB, renderer::graph::ResourceAccess::CopySrc, {0, 1, 0, 1}},
                {outId, renderer::graph::ResourceAccess::CopyDst, {0, 1, 0, 1}},
            }};
            rg.AddPass("Pass4_CopyToOut", QueueType::Graphics, u4,
                       [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                           CopyTextureDesc cd{};
                           cd.src = res.GetTexture(tB);
                           cd.dst = res.GetTexture(outId);
                           cd.extent = {128, 128, 1};
                           cl.CopyTexture(cd);
                       });
            return std::tuple{tA, tDead, tB};
        };

        auto [tA, tDead, tB] = buildGraph();
        RHI_EXPECT_OK(rg.Compile(*dev));
        auto stats = rg.GetStats();
        RHI_EXPECT_EQ(stats.totalPasses, 5u);
        RHI_EXPECT_EQ(stats.livePasses, 4u);
        RHI_EXPECT_EQ(stats.culledPasses, 1u);
        RHI_EXPECT(!stats.compiledCacheHit);
        RHI_EXPECT(stats.redundantBarriersEliminated >= 1u);

        // tDead 未被任何存活 Pass 引用
        RHI_EXPECT(!rg.GetResourceLifetime(tDead).isLive);
        // tA 寿命 [1, 3]，若新增另一个 [4, 4] 资源可别名；验证区间精确计算
        RHI_EXPECT_EQ(rg.GetResourceLifetime(tA).firstUse, 1u);
        RHI_EXPECT_EQ(rg.GetResourceLifetime(tA).lastUse, 3u);
        RHI_EXPECT_EQ(rg.GetResourceLifetime(tB).firstUse, 3u);
        RHI_EXPECT_EQ(rg.GetResourceLifetime(tB).lastUse, 4u);

        SubmissionToken tok{};
        RHI_EXPECT_OK(rg.Execute(*dev, *ctx, &tok));
        RHI_EXPECT(tok.IsValid());

        // 相同拓扑第二帧重编译命中缓存（7.3）
        (void)buildGraph();
        RHI_EXPECT_OK(rg.Compile(*dev));
        RHI_EXPECT(rg.GetStats().compiledCacheHit);

        // C-09: 即使全部 Pass 为死通道被剔除，导入外部纹理的 initialState -> finalState 闭合仍生效
        // 前一轮 Execute 已将 extOut 转换至 Present，本轮检验 Present -> CopyDst 闭合转换
        rg.Reset();
        uint32_t ext2 =
            rg.ImportExternalTexture(extOut, ResourceState::Present, ResourceState::CopyDst);
        uint32_t deadTex = rg.CreateTransientTexture(
            {TextureType::Texture2D, Format::RGBA8Unorm, {64, 64, 1}, 1, 1, 1, MemoryType::GpuOnly,
             TextureUsage::ColorAttachment});
        std::array<renderer::graph::PassResourceUsage, 2> onlyDead{{
            {ext2, renderer::graph::ResourceAccess::CopySrc, {0, 1, 0, 1}},
            {deadTex, renderer::graph::ResourceAccess::WriteRenderTarget, {0, 1, 0, 1}},
        }};
        rg.AddPass("CulledConsumer", QueueType::Graphics, onlyDead,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});
        RHI_EXPECT_OK(rg.Compile(*dev));
        RHI_EXPECT_EQ(rg.GetStats().livePasses, 0u);
        RHI_EXPECT_EQ(rg.GetStats().culledPasses, 1u);
        RHI_EXPECT_EQ(rg.GetStats().emittedBarriers, 1u);  // Present -> CopyDst epilogue
        RHI_EXPECT_OK(rg.Execute(*dev, *ctx, &tok));

        rg.Shutdown(*dev);
        ctx->Shutdown();
        RHI_EXPECT_OK(dev->Destroy(scH));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }

    // 2. 真实 Vulkan (llvmpipe) RenderGraph 多线程并行录制 + 不相交瞬态纹理别名复用 + 像素回读
    {
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Vulkan;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));

        Handle<Texture> finalTex{};
        Handle<Buffer> rbBuf{};
        RHI_EXPECT_OK(dev->CreateTexture(
            {TextureType::Texture2D, Format::RGBA8Unorm, {32, 32, 1}, 1, 1, 1, MemoryType::GpuOnly,
             TextureUsage::CopyDst | TextureUsage::CopySrc},
            finalTex));
        RHI_EXPECT_OK(dev->CreateBuffer({32 * 32 * 4, BufferUsage::CopyDst, MemoryType::Readback},
                                        rbBuf));

        std::unique_ptr<CommandContext> ctx0, ctx1;
        RHI_EXPECT_OK(CreateCommandContext(*dev, {}, ctx0));
        RHI_EXPECT_OK(CreateCommandContext(*dev, {}, ctx1));
        RHI_EXPECT_OK(ctx0->BeginFrame(0));
        RHI_EXPECT_OK(ctx1->BeginFrame(0));

        renderer::graph::RenderGraph rg;
        // t0 存活于 [1, 2]，t1 存活于 [3, 4]：同规格 32x32 RGBA8 瞬态纹理严格不相交别名共享物理块
        TextureDesc transDesc{TextureType::Texture2D,
                              Format::RGBA8Unorm,
                              {32, 32, 1},
                              1,
                              1,
                              1,
                              MemoryType::GpuOnly,
                              TextureUsage::ColorAttachment | TextureUsage::CopySrc |
                                  TextureUsage::CopyDst};
        uint32_t t0 = rg.CreateTransientTexture(transDesc);
        uint32_t midTex = rg.CreateTransientTexture(transDesc);
        uint32_t t1 = rg.CreateTransientTexture(transDesc);
        uint32_t outId = rg.ImportExternalTexture(finalTex, ResourceState::Undefined,
                                                  ResourceState::CopySrc);

        std::array<renderer::graph::PassResourceUsage, 1> p1u{{
            {t0, renderer::graph::ResourceAccess::WriteRenderTarget, {0, 1, 0, 1}},
        }};
        rg.AddPass("ClearT0", QueueType::Graphics, p1u,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       cl.ClearRenderTarget(res.GetTextureView(t0),
                                            {ClearValue::Kind::Color, {0.2f, 0.8f, 0.4f, 1.0f}});
                   });

        std::array<renderer::graph::PassResourceUsage, 2> p2u{{
            {t0, renderer::graph::ResourceAccess::CopySrc, {0, 1, 0, 1}},
            {midTex, renderer::graph::ResourceAccess::CopyDst, {0, 1, 0, 1}},
        }};
        rg.AddPass("CopyT0ToMid", QueueType::Graphics, p2u,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       CopyTextureDesc c{};
                       c.src = res.GetTexture(t0);
                       c.dst = res.GetTexture(midTex);
                       c.extent = {32, 32, 1};
                       cl.CopyTexture(c);
                   });

        std::array<renderer::graph::PassResourceUsage, 2> p3u{{
            {midTex, renderer::graph::ResourceAccess::CopySrc, {0, 1, 0, 1}},
            {t1, renderer::graph::ResourceAccess::CopyDst, {0, 1, 0, 1}},
        }};
        rg.AddPass("CopyMidToAliasedT1", QueueType::Graphics, p3u,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       CopyTextureDesc c{};
                       c.src = res.GetTexture(midTex);
                       c.dst = res.GetTexture(t1);
                       c.extent = {32, 32, 1};
                       cl.CopyTexture(c);
                   });

        std::array<renderer::graph::PassResourceUsage, 2> p4u{{
            {t1, renderer::graph::ResourceAccess::CopySrc, {0, 1, 0, 1}},
            {outId, renderer::graph::ResourceAccess::CopyDst, {0, 1, 0, 1}},
        }};
        rg.AddPass("CopyT1ToExternal", QueueType::Graphics, p4u,
                   [=](CommandList& cl, const renderer::graph::RenderGraphPassResources& res) {
                       CopyTextureDesc c{};
                       c.src = res.GetTexture(t1);
                       c.dst = res.GetTexture(outId);
                       c.extent = {32, 32, 1};
                       cl.CopyTexture(c);
                   });

        RHI_EXPECT_OK(rg.Compile(*dev));
        RHI_EXPECT_EQ(rg.GetResourceLifetime(t0).lastUse, 2u);
        RHI_EXPECT_EQ(rg.GetResourceLifetime(t1).firstUse, 3u);

        std::array<CommandContext*, 2> ctxs{ctx0.get(), ctx1.get()};
        SubmissionToken graphTok{};
        RHI_EXPECT_OK(rg.ExecuteParallel(*dev, ctxs, &graphTok));
        RHI_EXPECT(graphTok.IsValid());

        // 回读验证 finalTex 像素颜色 == (51, 204, 102, 255)
        Handle<CommandList> rbClH{};
        RHI_EXPECT_OK(dev->CreateCommandList({}, rbClH));
        CommandList* rbCl = dev->GetCommandList(rbClH);
        RHI_EXPECT_OK(rbCl->Begin());
        ReadbackTicket ticket{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *rbCl, {rbBuf, finalTex, 0, 0, TextureAspect::All, {32, 32, 1}, 0, 0}, &ticket));
        RHI_EXPECT_OK(rbCl->End());
        SubmissionToken rbTok{};
        std::array<CommandList*, 1> rbSub{rbCl};
        std::array<SubmissionToken, 1> waits{graphTok};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({rbSub, waits}, &rbTok));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(rbTok, ticket));

        std::vector<std::byte> px(32 * 32 * 4);
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(ticket, px, 5000000000ull));
        const uint8_t* center = reinterpret_cast<const uint8_t*>(px.data()) + (16 * 32 + 16) * 4;
        RHI_EXPECT(center[0] >= 48 && center[0] <= 55);
        RHI_EXPECT(center[1] >= 200 && center[1] <= 208);
        RHI_EXPECT(center[2] >= 98 && center[2] <= 106);
        RHI_EXPECT_EQ(center[3], 255u);

        rg.Shutdown(*dev);
        ctx0->Shutdown();
        ctx1->Shutdown();
        RHI_EXPECT_OK(dev->Destroy(rbClH));
        RHI_EXPECT_OK(dev->Destroy(rbBuf));
        RHI_EXPECT_OK(dev->Destroy(finalTex));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }
}

// ============================================================================
// T-07, T-08, C-11 & C-12: GPU-Driven Compute 剔除 + DrawIndexedIndirect 与 CPU 回退逐像素一致性
// ============================================================================
void TestGpuDrivenCullingAndFallback_T07_T08() {
    // 1. 真实 Vulkan (llvmpipe) 上对比 GPU-Driven (Compute + Indirect) 与 CPU 回退渲染像素完全一致
    {
        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Vulkan;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));

        // 单位正方形 [-1, 1]^2，通过实例 center + radius 缩放到指定象限
        const std::array<VtxPos, 4> quadVerts{{
            {-1.0f, -1.0f, 0.0f},
            { 1.0f, -1.0f, 0.0f},
            { 1.0f,  1.0f, 0.0f},
            {-1.0f,  1.0f, 0.0f},
        }};
        const std::array<uint32_t, 6> quadIndices{0, 1, 2, 0, 2, 3};

        // 8 个实例：前 4 个位于 [-1,1]^3 视锥内四个象限，后 4 个远在视锥外 (x = +/-10, y = +/-10)
        std::array<renderer::gpu_driven::GpuInstanceInput, 8> instances{};
        instances[0] = {{-0.5f,  0.5f, 0.0f, 0.35f}, {1.0f, 0.0f, 0.0f, 1.0f}, 6, 0, 0, 0};
        instances[1] = {{ 0.5f,  0.5f, 0.0f, 0.35f}, {0.0f, 1.0f, 0.0f, 1.0f}, 6, 0, 0, 1};
        instances[2] = {{-0.5f, -0.5f, 0.0f, 0.35f}, {0.0f, 0.0f, 1.0f, 1.0f}, 6, 0, 0, 2};
        instances[3] = {{ 0.5f, -0.5f, 0.0f, 0.35f}, {1.0f, 1.0f, 0.0f, 1.0f}, 6, 0, 0, 3};
        instances[4] = {{ 10.0f,  0.0f, 0.0f, 0.25f}, {1.0f, 0.0f, 1.0f, 1.0f}, 6, 0, 0, 4};
        instances[5] = {{-10.0f,  0.0f, 0.0f, 0.25f}, {0.0f, 1.0f, 1.0f, 1.0f}, 6, 0, 0, 5};
        instances[6] = {{  0.0f, 10.0f, 0.0f, 0.25f}, {1.0f, 1.0f, 1.0f, 1.0f}, 6, 0, 0, 6};
        instances[7] = {{  0.0f,-10.0f, 0.0f, 0.25f}, {0.5f, 0.5f, 0.5f, 1.0f}, 6, 0, 0, 7};

        Handle<Buffer> vb{}, ib{}, instBuf{}, argsBuf{}, countBuf{}, rbCountBuf{}, rbImgBuf{};
        RHI_EXPECT_OK(dev->CreateBuffer(
            {sizeof(quadVerts), BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::GpuOnly},
            vb));
        RHI_EXPECT_OK(dev->CreateBuffer(
            {sizeof(quadIndices), BufferUsage::Index | BufferUsage::CopyDst, MemoryType::GpuOnly},
            ib));
        RHI_EXPECT_OK(dev->CreateBuffer(
            {sizeof(instances), BufferUsage::Storage | BufferUsage::CopyDst, MemoryType::GpuOnly},
            instBuf));
        RHI_EXPECT_OK(dev->CreateBuffer(
            {8 * sizeof(renderer::gpu_driven::DrawIndexedIndirectCmd),
             BufferUsage::Storage | BufferUsage::Indirect, MemoryType::GpuOnly},
            argsBuf));
        RHI_EXPECT_OK(dev->CreateBuffer(
            {16,
             BufferUsage::Storage | BufferUsage::Indirect | BufferUsage::CopyDst |
                 BufferUsage::CopySrc,
             MemoryType::GpuOnly},
            countBuf));
        RHI_EXPECT_OK(dev->CreateBuffer({16, BufferUsage::CopyDst, MemoryType::Readback},
                                        rbCountBuf));
        RHI_EXPECT_OK(dev->CreateBuffer({64 * 64 * 4, BufferUsage::CopyDst, MemoryType::Readback},
                                        rbImgBuf));

        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {vb, 0, sizeof(quadVerts)}, std::as_bytes(std::span(quadVerts))));
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {ib, 0, sizeof(quadIndices)}, std::as_bytes(std::span(quadIndices))));
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {instBuf, 0, sizeof(instances)}, std::as_bytes(std::span(instances))));

        auto renderScene = [&](bool forceCpu, std::vector<std::byte>& outPixels,
                               uint32_t* outCount) {
            Handle<Texture> rt{};
            Handle<TextureView> rtv{};
            RHI_EXPECT_OK(dev->CreateTexture(
                {TextureType::Texture2D, Format::RGBA8Unorm, {64, 64, 1}, 1, 1, 1,
                 MemoryType::GpuOnly, TextureUsage::ColorAttachment | TextureUsage::CopySrc},
                rt));
            RHI_EXPECT_OK(dev->CreateTextureView(
                {rt, TextureViewType::Texture2D, Format::RGBA8Unorm}, rtv));

            renderer::gpu_driven::IndirectDrawDispatcher dispatcher;
            RHI_EXPECT_OK(dispatcher.Initialize(*dev, Format::RGBA8Unorm, forceCpu));
            RHI_EXPECT_EQ(dispatcher.IsGpuDrivenActive(), !forceCpu);

            renderer::gpu_driven::FrustumPlanes frustum{};
            renderer::gpu_driven::GpuCullDispatchDesc cullDesc{};
            cullDesc.instanceDataBuffer = instBuf;
            cullDesc.drawArgsOutputBuffer = argsBuf;
            cullDesc.drawCountBuffer = countBuf;
            cullDesc.maxDrawCount = static_cast<uint32_t>(instances.size());

            Handle<CommandList> clH{};
            RHI_EXPECT_OK(dev->CreateCommandList({QueueType::Graphics, AutomaticBarrierMode::Enabled},
                                                 clH));
            CommandList* cl = dev->GetCommandList(clH);
            RHI_EXPECT_OK(cl->Begin());
            RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));

            RHI_EXPECT_OK(dispatcher.RecordCullPass(*cl, cullDesc, frustum, false));

            RenderPassAttachment att{rtv, LoadOp::Clear, StoreOp::Store,
                                     {ClearValue::Kind::Color, {0.0f, 0.0f, 0.0f, 1.0f}}, false,
                                     {}};
            std::array<RenderPassAttachment, 1> atts{att};
            cl->BeginRenderPass({atts, {}, false, {0, 0, 64, 64}, "GpuDrivenScene"});
            uint32_t cpuVis = 0;
            RHI_EXPECT_OK(dispatcher.RecordDrawBatch(*cl, vb, ib, cullDesc, instances, frustum,
                                                     &cpuVis));
            cl->EndRenderPass();

            if (!forceCpu) {
                cl->CopyBuffer(rbCountBuf, 0, countBuf, 0, 4);
            }
            ReadbackTicket imgTicket{};
            RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
                *cl, {rbImgBuf, rt, 0, 0, TextureAspect::All, {64, 64, 1}, 0, 0}, &imgTicket));
            RHI_EXPECT_OK(cl->End());

            SubmissionToken tok{};
            std::array<CommandList*, 1> sub{cl};
            RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({sub}, &tok));
            RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok, imgTicket));

            outPixels.resize(64 * 64 * 4);
            RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(imgTicket, outPixels, 5000000000ull));

            if (!forceCpu) {
                ReadbackTicket cntTicket{};
                cntTicket.stagingBuffer = rbCountBuf;
                cntTicket.size = 4;
                cntTicket.stagingSize = 16;
                RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok, cntTicket));
                std::array<std::byte, 4> cntBytes{};
                RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(cntTicket, cntBytes, 5000000000ull));
                uint32_t gpuVis = 0;
                std::memcpy(&gpuVis, cntBytes.data(), 4);
                if (outCount) *outCount = gpuVis;
            } else {
                if (outCount) *outCount = cpuVis;
            }

            dispatcher.Shutdown();
            RHI_EXPECT_OK(dev->Destroy(clH));
            RHI_EXPECT_OK(dev->Destroy(rtv));
            RHI_EXPECT_OK(dev->Destroy(rt));
        };

        std::vector<std::byte> gpuDrivenPixels;
        std::vector<std::byte> cpuFallbackPixels;
        uint32_t gpuVisibleCount = 0;
        uint32_t cpuVisibleCount = 0;

        renderScene(false, gpuDrivenPixels, &gpuVisibleCount);
        renderScene(true, cpuFallbackPixels, &cpuVisibleCount);

        RHI_EXPECT_EQ(gpuVisibleCount, 4u);
        RHI_EXPECT_EQ(cpuVisibleCount, 4u);
        // 7.1 & T-07 & T-08: GPU-Driven 间接绘制与 CPU 回退路径整幅帧缓冲逐字节一致
        RHI_EXPECT_EQ(std::memcmp(gpuDrivenPixels.data(), cpuFallbackPixels.data(),
                                  gpuDrivenPixels.size()),
                      0);

        RHI_EXPECT_OK(dev->Destroy(rbImgBuf));
        RHI_EXPECT_OK(dev->Destroy(rbCountBuf));
        RHI_EXPECT_OK(dev->Destroy(countBuf));
        RHI_EXPECT_OK(dev->Destroy(argsBuf));
        RHI_EXPECT_OK(dev->Destroy(instBuf));
        RHI_EXPECT_OK(dev->Destroy(ib));
        RHI_EXPECT_OK(dev->Destroy(vb));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }

    // 2. T-08 / C-12: Caps 覆写关闭 indirectDraw / computeShader / bindless 自动切换回退
    {
        Caps restricted = null_backend::MakeDefaultNullCaps();
        restricted.indirectDraw = false;
        restricted.multiDrawIndirectCount = false;
        restricted.maxDrawIndirectCount = 1;
        restricted.computeShader = false;
        restricted.bindless = false;
        restricted.bindlessUpdateAfterBind = false;
        restricted.bindlessPartiallyBound = false;
        restricted.maxBindlessSampledTextures = 0;
        restricted.maxBindlessStorageTextures = 0;
        restricted.maxBindlessSamplers = 0;
        restricted.maxBindlessBuffers = 0;
        restricted.maxBindlessDescriptors = 0;
        null_backend::SetNullCapsOverride(restricted);

        std::unique_ptr<Device> dev;
        DeviceDesc dd{};
        dd.backend = BackendType::Null;
        dd.framesInFlight = 2;
        RHI_EXPECT_OK(CreateDevice(dd, dev));
        null_backend::SetNullCapsOverride(std::nullopt);

        renderer::gpu_driven::IndirectDrawDispatcher dispatcher;
        RHI_EXPECT_OK(dispatcher.Initialize(*dev, Format::RGBA8Unorm));
        RHI_EXPECT(!dispatcher.IsGpuDrivenActive());

        Handle<Buffer> vb{}, ib{}, instBuf{};
        RHI_EXPECT_OK(dev->CreateBuffer({64, BufferUsage::Vertex}, vb));
        RHI_EXPECT_OK(dev->CreateBuffer({64, BufferUsage::Index}, ib));
        RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::Storage}, instBuf));

        Handle<Texture> rt{};
        Handle<TextureView> rtv{};
        RHI_EXPECT_OK(dev->CreateTexture(
            {TextureType::Texture2D, Format::RGBA8Unorm, {32, 32, 1}, 1, 1, 1, MemoryType::GpuOnly,
             TextureUsage::ColorAttachment},
            rt));
        RHI_EXPECT_OK(dev->CreateTextureView(
            {rt, TextureViewType::Texture2D, Format::RGBA8Unorm}, rtv));

        std::array<renderer::gpu_driven::GpuInstanceInput, 3> insts{{
            {{0.0f, 0.0f, 0.0f, 0.2f}, {1, 0, 0, 1}, 6, 0, 0, 0},
            {{5.0f, 0.0f, 0.0f, 0.2f}, {0, 1, 0, 1}, 6, 0, 0, 1},
            {{0.2f, 0.2f, 0.0f, 0.2f}, {0, 0, 1, 1}, 6, 0, 0, 2},
        }};
        renderer::gpu_driven::FrustumPlanes frustum{};
        renderer::gpu_driven::GpuCullDispatchDesc cullDesc{};
        cullDesc.instanceDataBuffer = instBuf;
        cullDesc.maxDrawCount = 3;

        Handle<CommandList> clH{};
        RHI_EXPECT_OK(dev->CreateCommandList({}, clH));
        CommandList* cl = dev->GetCommandList(clH);
        RHI_EXPECT_OK(cl->Begin());
        RHI_EXPECT_OK(dispatcher.RecordCullPass(*cl, cullDesc, frustum));
        RenderPassAttachment att{rtv, LoadOp::Clear, StoreOp::Store, {}, false, {}};
        std::array<RenderPassAttachment, 1> atts{att};
        cl->BeginRenderPass({atts, {}, false, {0, 0, 32, 32}, "FallbackPass"});
        uint32_t vis = 0;
        RHI_EXPECT_OK(dispatcher.RecordDrawBatch(*cl, vb, ib, cullDesc, insts, frustum, &vis));
        RHI_EXPECT_EQ(vis, 2u);
        cl->EndRenderPass();
        RHI_EXPECT_OK(cl->End());

        std::array<CommandList*, 1> sub{cl};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({sub}));
        RHI_EXPECT_EQ(dev->GetStats().frame.drawCalls, 0u);  // stats disabled by default

        dispatcher.Shutdown();
        RHI_EXPECT_OK(dev->Destroy(clH));
        RHI_EXPECT_OK(dev->Destroy(rtv));
        RHI_EXPECT_OK(dev->Destroy(rt));
        RHI_EXPECT_OK(dev->Destroy(instBuf));
        RHI_EXPECT_OK(dev->Destroy(ib));
        RHI_EXPECT_OK(dev->Destroy(vb));
        RHI_EXPECT_OK(dev->WaitIdle());
        RHI_EXPECT_OK(dev->Shutdown());
    }
}

static void TestRenderGraphMultiQueueDagTransientAliasing() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    std::array<QueueType, 2> reqQueues{QueueType::Graphics, QueueType::Compute};
    dd.requestedQueues = reqQueues;
    RHI_EXPECT_OK(CreateDevice(dd, dev));
    RHI_EXPECT(dev->GetCaps().computeQueue && dev->GetQueue(QueueType::Compute) != nullptr);

    std::unique_ptr<CommandContext> ctx;
    RHI_EXPECT_OK(CreateCommandContext(*dev, {}, ctx));

    constexpr uint64_t kLargeBytes = 65536u;
    constexpr uint64_t kBridgeBytes = 256u;
    Handle<Buffer> extG{}, extC{}, extOut{};
    RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::Storage, MemoryType::GpuOnly}, extG));
    RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::Storage, MemoryType::GpuOnly}, extC));
    RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::Storage, MemoryType::GpuOnly}, extOut));

    // 1. 两条无数据依赖的并行分支（Graphics + AsyncCompute）：
    //    拓扑线性序为 [1,1] 与 [2,2]，但 DAG 同步图中两者无可达边 -> 禁止别名（峰值 == 2 * 64KB）
    {
        RHI_EXPECT_OK(ctx->BeginFrame(0));
        renderer::graph::RenderGraph rg;
        uint32_t bufG = rg.CreateTransientBuffer({kLargeBytes, BufferUsage::Storage, MemoryType::GpuOnly});
        uint32_t bufC = rg.CreateTransientBuffer({kLargeBytes, BufferUsage::Storage, MemoryType::GpuOnly});
        uint32_t outG = rg.ImportExternalBuffer(extG, ResourceState::Undefined, ResourceState::Common);
        uint32_t outC = rg.ImportExternalBuffer(extC, ResourceState::Undefined, ResourceState::Common);

        std::array<renderer::graph::PassResourceUsage, 2> uG{{
            {bufG, renderer::graph::ResourceAccess::WriteStorage, {}},
            {outG, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        std::array<renderer::graph::PassResourceUsage, 2> uC{{
            {bufC, renderer::graph::ResourceAccess::WriteStorage, {}},
            {outC, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        rg.AddPass("ParallelGraphics", QueueType::Graphics, uG,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});
        rg.AddPass("ParallelAsyncCompute", QueueType::Compute, uC,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});

        RHI_EXPECT_OK(rg.Compile(*dev));
        RHI_EXPECT(rg.GetStats().asyncOverlapPasses >= 1u);
        RHI_EXPECT_EQ(rg.GetPassSyncEdges().size(), 0u);
        RHI_EXPECT_OK(rg.Execute(*dev, *ctx));
        RHI_EXPECT_EQ(rg.GetStats().transientPeakBytes, kLargeBytes * 2u);
        rg.Shutdown(*dev);
    }

    // 2. Fork-Join 跨队列汇聚：
    //    ParallelGraphics(bufG=64KB) 与 ParallelCompute(bufC=64KB, bridge=256B) 并发执行（两者不别名），
    //    随后 JoinGraphics 同时依赖同队列顺序与 Compute 信号量，其 64KB 瞬态 bufJoin 可安全复用其中一块 64KB！
    {
        RHI_EXPECT_OK(ctx->BeginFrame(1));
        renderer::graph::RenderGraph rg;
        uint32_t bufG = rg.CreateTransientBuffer({kLargeBytes, BufferUsage::Storage, MemoryType::GpuOnly});
        uint32_t bufC = rg.CreateTransientBuffer({kLargeBytes, BufferUsage::Storage, MemoryType::GpuOnly});
        uint32_t bridge = rg.CreateTransientBuffer({kBridgeBytes, BufferUsage::Storage, MemoryType::GpuOnly});
        uint32_t bufJoin = rg.CreateTransientBuffer({kLargeBytes, BufferUsage::Storage, MemoryType::GpuOnly});
        uint32_t outG = rg.ImportExternalBuffer(extG, ResourceState::Undefined, ResourceState::Common);
        uint32_t outFinal =
            rg.ImportExternalBuffer(extOut, ResourceState::Undefined, ResourceState::Common);

        std::array<renderer::graph::PassResourceUsage, 2> uG{{
            {bufG, renderer::graph::ResourceAccess::WriteStorage, {}},
            {outG, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        std::array<renderer::graph::PassResourceUsage, 2> uC{{
            {bufC, renderer::graph::ResourceAccess::WriteStorage, {}},
            {bridge, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        std::array<renderer::graph::PassResourceUsage, 3> uJoin{{
            {bridge, renderer::graph::ResourceAccess::ReadStorage, {}},
            {bufJoin, renderer::graph::ResourceAccess::WriteStorage, {}},
            {outFinal, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        rg.AddPass("ForkGraphics", QueueType::Graphics, uG,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});
        rg.AddPass("ForkCompute", QueueType::Compute, uC,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});
        rg.AddPass("JoinGraphics", QueueType::Graphics, uJoin,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});

        RHI_EXPECT_OK(rg.Compile(*dev));
        RHI_EXPECT(rg.GetStats().crossQueueSyncCount >= 1u);
        RHI_EXPECT_OK(rg.Execute(*dev, *ctx));
        // 2 * 64KB (并发的 bufG + bufC) + 256B (bridge)；bufJoin 成功复用已释放的 64KB 块！
        RHI_EXPECT_EQ(rg.GetStats().transientPeakBytes, kLargeBytes * 2u + kBridgeBytes);
        rg.Shutdown(*dev);
    }

    // 3. 跨队列多读者部分同步反例：
    //    G1 写 bufA(64KB) -> G2(Graphics) 与 C1(Compute) 并行读取 bufA；
    //    G3(Graphics) 仅在 G2 之后运行、未等待 C1(Compute)，写入 bufB(64KB)。
    //    尽管线性区间不重叠，但 C1 与 G3 可并发 -> bufB 严禁别名 bufA（峰值 == 2 * 64KB）！
    {
        RHI_EXPECT_OK(ctx->BeginFrame(2));
        renderer::graph::RenderGraph rg;
        uint32_t bufA = rg.CreateTransientBuffer({kLargeBytes, BufferUsage::Storage, MemoryType::GpuOnly});
        uint32_t bufB = rg.CreateTransientBuffer({kLargeBytes, BufferUsage::Storage, MemoryType::GpuOnly});
        uint32_t outG = rg.ImportExternalBuffer(extG, ResourceState::Undefined, ResourceState::Common);
        uint32_t outC = rg.ImportExternalBuffer(extC, ResourceState::Undefined, ResourceState::Common);
        uint32_t outFinal =
            rg.ImportExternalBuffer(extOut, ResourceState::Undefined, ResourceState::Common);

        std::array<renderer::graph::PassResourceUsage, 1> uG1{{
            {bufA, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        std::array<renderer::graph::PassResourceUsage, 2> uG2{{
            {bufA, renderer::graph::ResourceAccess::ReadStorage, {}},
            {outG, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        std::array<renderer::graph::PassResourceUsage, 2> uC1{{
            {bufA, renderer::graph::ResourceAccess::ReadStorage, {}},
            {outC, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        std::array<renderer::graph::PassResourceUsage, 3> uG3{{
            {outG, renderer::graph::ResourceAccess::ReadStorage, {}},
            {bufB, renderer::graph::ResourceAccess::WriteStorage, {}},
            {outFinal, renderer::graph::ResourceAccess::WriteStorage, {}},
        }};
        rg.AddPass("G1_WriteA", QueueType::Graphics, uG1,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});
        rg.AddPass("G2_ReadA", QueueType::Graphics, uG2,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});
        rg.AddPass("C1_AsyncReadA", QueueType::Compute, uC1,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});
        rg.AddPass("G3_WriteB_NoWaitC1", QueueType::Graphics, uG3,
                   [](CommandList&, const renderer::graph::RenderGraphPassResources&) {});

        RHI_EXPECT_OK(rg.Compile(*dev));
        RHI_EXPECT_OK(rg.Execute(*dev, *ctx));
        RHI_EXPECT_EQ(rg.GetStats().transientPeakBytes, kLargeBytes * 2u);
        rg.Shutdown(*dev);
    }

    RHI_EXPECT_OK(dev->Destroy(extOut));
    RHI_EXPECT_OK(dev->Destroy(extC));
    RHI_EXPECT_OK(dev->Destroy(extG));
    ctx.reset();
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

}  // namespace

int main() {
    TestCommandListStateMachineAndSecondary_T02_C03();
    TestCommandContextAndParallelSecondary_T03_T04();
    TestResourcePoolAndDescriptorCache_T04_T05();
    TestRenderGraphCompileAndExecute_T06_C08_C09_C10();
    TestRenderGraphMultiQueueDagTransientAliasing();
    TestGpuDrivenCullingAndFallback_T07_T08();
    return rhi_test::Summary("Graphics_Architecture_M1_M5");
}
