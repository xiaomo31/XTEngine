#include "engine/rhi/core/rhi.h"
#include "engine/rhi/backends/null/null_backend.h"
#include "test_framework.h"

#include <array>

using namespace rhi;

static void TestViewsAspectAndReadOnlyDepth_T08_T20_T38_T39() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    // T-08: 格式重解释必须在 allowedViewFormats 内；源资源销毁后视图立即 StaleHandle
    std::array<Format, 1> allowed{Format::RGBA8UnormSrgb};
    TextureDesc td{};
    td.type = TextureType::Texture2D;
    td.format = Format::RGBA8Unorm;
    td.extent = {64, 64, 1};
    td.mipLevels = 2;
    td.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    td.allowedViewFormats = allowed;
    Handle<Texture> tex;
    RHI_EXPECT_OK(dev->CreateTexture(td, tex));

    TextureViewDesc tvd{};
    tvd.texture = tex;
    tvd.format = Format::RGBA8Uint;  // 不在 allowedViewFormats 内 (C-31)
    Handle<TextureView> badView;
    RHI_EXPECT_ERR(dev->CreateTextureView(tvd, badView), ErrorCode::Unsupported);

    tvd.format = Format::RGBA8UnormSrgb;
    tvd.mipCount = 1;
    Handle<TextureView> okView;
    RHI_EXPECT_OK(dev->CreateTextureView(tvd, okView));

    // 越界 mip 拒绝
    tvd.baseMip = 5;
    RHI_EXPECT_ERR(dev->CreateTextureView(tvd, badView), ErrorCode::InvalidArgument);

    RHI_EXPECT_OK(dev->Destroy(tex));
    RHI_EXPECT_ERR(dev->Destroy(okView), ErrorCode::StaleHandle);

    // T-39 / C-54: 组合深度模板格式采样视图禁止 All，必须 DepthOnly/StencilOnly
    TextureDesc dtd{};
    dtd.type = TextureType::Texture2D;
    dtd.format = Format::D24UnormS8Uint;
    dtd.extent = {64, 64, 1};
    dtd.usage = TextureUsage::DepthStencil | TextureUsage::Sampled | TextureUsage::CopyDst;
    Handle<Texture> dtex;
    RHI_EXPECT_OK(dev->CreateTexture(dtd, dtex));

    Handle<TextureView> dAllView, dOnlyView;
    RHI_EXPECT_OK(dev->CreateTextureView({dtex, TextureViewType::Texture2D, Format::Undefined,
                                          TextureAspect::All, 0, 1, 0, 1}, dAllView));
    RHI_EXPECT_OK(dev->CreateTextureView({dtex, TextureViewType::Texture2D, Format::Undefined,
                                          TextureAspect::DepthOnly, 0, 1, 0, 1}, dOnlyView));

    // 组合深度格式 UploadTexture 传 All 被拒
    std::array<std::byte, 64 * 64 * 4> dummyDepth{};
    UploadTextureDesc utd{};
    utd.texture = dtex;
    utd.aspect = TextureAspect::All;
    utd.data = dummyDepth.data();
    utd.dataSize = dummyDepth.size();
    RHI_EXPECT_ERR(dev->GetUploadManager()->UploadTexture(utd), ErrorCode::InvalidArgument);
    utd.aspect = TextureAspect::DepthOnly;
    RHI_EXPECT_OK(dev->GetUploadManager()->UploadTexture(utd));

    // T-38 / C-53: 只读深度附件禁止 LoadOp::Clear
    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);
    RHI_EXPECT_OK(cl->Begin());
    RenderPassDesc rpd{};
    rpd.hasDepthStencil = true;
    rpd.depthStencil.view = dAllView;
    rpd.depthStencil.readOnly = true;
    rpd.depthStencil.loadOp = LoadOp::Clear;  // 违规！
    rpd.depthStencil.storeOp = StoreOp::Store;
    rpd.depthStencil.clear.kind = ClearValue::Kind::DepthStencil;
    cl->BeginRenderPass(rpd);
    RHI_EXPECT_OK(cl->End());
    std::array<CommandList*, 1> lists{cl};
    RHI_EXPECT_ERR(dev->GetQueue(QueueType::Graphics)->Submit({lists}), ErrorCode::ValidationFailed);

    RHI_EXPECT_OK(dev->Shutdown());
}

static void TestAsyncPipelineCacheQueryAndDeviceLost_T12_T17_T31_T37() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.enableStats = true;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    const std::array<std::byte, 4> code{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    Handle<Shader> cs;
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Compute, ShaderLanguage::SPIRV, code}, cs));
    Handle<PipelineLayout> pl;
    RHI_EXPECT_OK(dev->CreatePipelineLayout({}, pl));

    // T-12 & T-14: 异步管线编译、相同描述命中缓存、WaitPipelineReady 拒绝 UINT64_MAX
    PipelineDesc pd{};
    pd.type = PipelineType::Compute;
    pd.computeShader = cs;
    pd.layout = pl;
    Handle<Pipeline> pAsync;
    RHI_EXPECT_OK(dev->CreatePipelineAsync(pd, pAsync));
    RHI_EXPECT_ERR(dev->WaitPipelineReady(pAsync, UINT64_MAX), ErrorCode::InvalidArgument);
    RHI_EXPECT_OK(dev->WaitPipelineReady(pAsync, 5000000000ull));
    RHI_EXPECT_EQ(dev->GetPipelineStatus(pAsync), PipelineStatus::Ready);

    // 同描述同步创建命中缓存
    Handle<Pipeline> pSync;
    RHI_EXPECT_OK(dev->CreatePipeline(pd, pSync));
    RHI_EXPECT(dev->GetStats().pipelines.cacheHits >= 1);

    // 异步失败管线诊断与销毁
    pd.debugName = "ASYNC_FAIL";
    Handle<Shader> cs2;
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Compute, ShaderLanguage::SPIRV, code}, cs2));
    pd.computeShader = cs2;
    Handle<Pipeline> pFail;
    RHI_EXPECT_OK(dev->CreatePipelineAsync(pd, pFail));
    RHI_EXPECT_ERR(dev->WaitPipelineReady(pFail, 5000000000ull), ErrorCode::ShaderCompileFailed);
    RHI_EXPECT_EQ(dev->GetPipelineStatus(pFail), PipelineStatus::Failed);
    RHI_EXPECT_OK(dev->Destroy(pFail));

    // T-15: 管线缓存持久化导出与损坏注入
    std::vector<std::byte> blob;
    RHI_EXPECT_OK(dev->GetPipelineCacheBlob(blob));
    RHI_EXPECT(!blob.empty());
    // 运行中不可再 SetPipelineCacheBlob
    RHI_EXPECT_ERR(dev->SetPipelineCacheBlob(blob), ErrorCode::InvalidState);

    // 新设备上验证正常加载与损坏拒绝
    {
        std::unique_ptr<Device> dev2;
        RHI_EXPECT_OK(CreateDevice(dd, dev2));
        RHI_EXPECT_OK(dev2->SetPipelineCacheBlob(blob));
        blob[blob.size() - 1] ^= std::byte{0xFF};
        RHI_EXPECT_ERR(dev2->SetPipelineCacheBlob(blob), ErrorCode::InvalidArgument);
        RHI_EXPECT_OK(dev2->Shutdown());
    }

    // T-13: QueryPool（时间戳与未就绪轮询）
    Handle<QueryPool> qp;
    RHI_EXPECT_OK(dev->CreateQueryPool({QueryType::Timestamp, 4}, qp));
    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);
    RHI_EXPECT_OK(cl->Begin());
    cl->ResetQueryPool(qp, 0, 2);
    cl->WriteTimestamp(qp, 0, TimestampPoint::TopOfPipe);
    cl->WriteTimestamp(qp, 1, TimestampPoint::BottomOfPipe);
    RHI_EXPECT_OK(cl->End());

    null_backend::SetAutoCompleteSubmissions(*dev, false);
    SubmissionToken qtok{};
    std::array<CommandList*, 1> lists{cl};
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({lists}, &qtok));

    std::array<QueryResult, 2> qr{};
    RHI_EXPECT_OK(dev->GetQueryResults(qp, 0, qr, 0));
    RHI_EXPECT(!qr[0].available);
    RHI_EXPECT_ERR(dev->GetQueryResults(qp, 0, qr, UINT64_MAX), ErrorCode::InvalidArgument);

    null_backend::AdvanceQueueCompleted(*dev, QueueType::Graphics, qtok.value);
    RHI_EXPECT_OK(dev->GetQueryResults(qp, 0, qr, 0));
    RHI_EXPECT(qr[0].available && qr[1].available);
    RHI_EXPECT(qr[1].value >= qr[0].value);

    // T-31: 手工构造 token 被拒
    SubmissionToken fakeTok{dev->GetId(), 1, 99999};
    RHI_EXPECT(!dev->IsTokenComplete(fakeTok));
    RHI_EXPECT_ERR(dev->WaitForToken(fakeTok, 0), ErrorCode::InvalidArgument);

    // T-37: SwapChain OutOfDate 恢复、不支持 PresentMode 与 imageReady 禁止重复消费（C-32）
    null_backend::SetAutoCompleteSubmissions(*dev, true);
    Handle<SwapChain> sch;
    SwapChainDesc scd{};
    scd.format = Format::RGBA8Unorm;
    RHI_EXPECT_OK(dev->CreateSwapChain(scd, sch));
    SwapChain* sc = dev->GetSwapChain(sch);
    null_backend::SetNullSwapChainPresentModeSupport(*sc, false, true);
    RHI_EXPECT_ERR(sc->SetPresentMode(PresentMode::Mailbox), ErrorCode::Unsupported);

    null_backend::InjectSwapChainOutOfDate(*sc, true);
    AcquireResult acq{};
    RHI_EXPECT_ERR(sc->AcquireNextImage(acq), ErrorCode::SwapChainOutOfDate);
    RHI_EXPECT_OK(sc->Resize(800, 600));
    RHI_EXPECT_OK(sc->AcquireNextImage(acq));
    RHI_EXPECT(acq.imageReady.IsValid());
    // imageReady 禁止传入 WaitForToken，IsTokenComplete 恒返回 false (C-32)
    RHI_EXPECT(!dev->IsTokenComplete(acq.imageReady));
    RHI_EXPECT_ERR(dev->WaitForToken(acq.imageReady, 0), ErrorCode::InvalidArgument);

    // 消费一次成功，再次消费返回 InvalidState
    std::array<SubmissionToken, 1> waits{acq.imageReady};
    SubmissionToken renderTok{};
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({{}, waits}, &renderTok));
    RHI_EXPECT_ERR(dev->GetQueue(QueueType::Graphics)->Submit({{}, waits}), ErrorCode::InvalidState);
    RHI_EXPECT_OK(sc->Present(*dev->GetQueue(QueueType::Graphics), acq.imageIndex, renderTok));

    // Resize(0,0) 最小化
    RHI_EXPECT_OK(sc->Resize(0, 0));
    RHI_EXPECT_EQ(sc->GetExtent().width, 0u);
    RHI_EXPECT_ERR(sc->AcquireNextImage(acq), ErrorCode::SwapChainOutOfDate);

    // T-16: 设备丢失注入与释放路径豁免
    null_backend::InjectDeviceLost(*dev, ErrorCode::DeviceLost);
    RHI_EXPECT(dev->IsLost());
    RHI_EXPECT_EQ(dev->GetLastError().code, ErrorCode::DeviceLost);
    Handle<Buffer> afterLost;
    RHI_EXPECT_ERR(dev->CreateBuffer({64, BufferUsage::Vertex}, afterLost), ErrorCode::DeviceLost);
    RHI_EXPECT(!dev->IsTokenComplete(qtok));
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

int main() {
    TestViewsAspectAndReadOnlyDepth_T08_T20_T38_T39();
    TestAsyncPipelineCacheQueryAndDeviceLost_T12_T17_T31_T37();
    return rhi_test::Summary("M4_M7_Pipeline_Query_Lost");
}
