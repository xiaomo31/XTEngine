#include "rhi/core/rhi.h"
#include "rhi/platform/vulkan_swapchain.h"
#include "rhi/platform/vulkan_wsi.h"
#include "test_framework.h"

#include <array>
#include <cstring>
#include <iostream>

using namespace rhi;

// 最小合法 SPIR-V 1.0 Compute 着色器 (void main() {}, LocalSize 1x1x1)
static constexpr uint32_t kMinimalComputeSpv[] = {
    0x07230203u, 0x00010000u, 0x00080001u, 0x00000006u, 0x00000000u,  // Header (bound=6)
    0x00020011u, 0x00000001u,                                          // OpCapability Shader
    0x0003000Eu, 0x00000000u, 0x00000001u,                             // OpMemoryModel Logical GLSL450
    0x0005000Fu, 0x00000005u, 0x00000004u, 0x6E69616Du, 0x00000000u,   // OpEntryPoint GLCompute %4 "main"
    0x00060010u, 0x00000004u, 0x00000011u, 1u, 1u, 1u,                 // OpExecutionMode %4 LocalSize 1 1 1
    0x00020013u, 0x00000002u,                                          // %2 = OpTypeVoid
    0x00030021u, 0x00000003u, 0x00000002u,                             // %3 = OpTypeFunction %2
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u,   // %4 = OpFunction %2 None %3
    0x000200F8u, 0x00000005u,                                          // %5 = OpLabel
    0x000100FDu,                                                       // OpReturn
    0x00010038u,                                                       // OpFunctionEnd
};

static void TestVulkanBackendEndToEnd() {
    uint32_t count = 0;
    Result r = EnumerateAdapters(BackendType::Vulkan, {}, &count);
    RHI_EXPECT_OK(r);
    RHI_EXPECT(count >= 1);

    std::vector<AdapterInfo> adapters(count);
    RHI_EXPECT_OK(EnumerateAdapters(BackendType::Vulkan, adapters, &count));
    std::cout << "[Vulkan] Detected adapter[0]: " << adapters[0].name
              << " (apiVersion=" << adapters[0].apiVersion << ")\n";
    RHI_EXPECT_EQ(adapters[0].backend, BackendType::Vulkan);
    RHI_EXPECT_EQ(adapters[0].capsPreview.shaderLanguage, ShaderLanguage::SPIRV);

    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.adapterIndex = 0;
    dd.framesInFlight = 2;
    dd.enableStats = true;
    dd.appName = "RHI_Vulkan_Test";
    RHI_EXPECT_OK(CreateDevice(dd, dev));
    RHI_EXPECT(dev != nullptr);
    RHI_EXPECT_EQ(dev->GetCaps().shaderLanguage, ShaderLanguage::SPIRV);
    RHI_EXPECT(dev->GetCaps().timelineFence);
    RHI_EXPECT(dev->GetCaps().dynamicRendering);
    RHI_EXPECT(Has(dev->QueryFormatSupport(Format::RGBA8Unorm), FormatSupport::ColorAttachment));

    Queue* gfx = dev->GetQueue(QueueType::Graphics);
    RHI_EXPECT(gfx != nullptr);

    // 1. UploadBuffer -> Flush -> CopyBuffer -> Readback（真实 Vulkan GPU 往返验证）
    Handle<Buffer> gpuBuf, rbBuf;
    RHI_EXPECT_OK(dev->CreateBuffer({64, BufferUsage::CopyDst | BufferUsage::CopySrc | BufferUsage::Storage,
                                     MemoryType::GpuOnly}, gpuBuf));
    RHI_EXPECT_OK(dev->CreateBuffer({64, BufferUsage::CopyDst, MemoryType::Readback}, rbBuf));

    std::array<uint32_t, 4> pattern{0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u};
    std::span<const std::byte> patBytes(reinterpret_cast<const std::byte*>(pattern.data()),
                                        sizeof(pattern));
    RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer({gpuBuf, 0, sizeof(pattern)}, patBytes));

    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);
    RHI_EXPECT_OK(cl->Begin());
    RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));
    cl->CopyBuffer(rbBuf, 0, gpuBuf, 0, sizeof(pattern));
    RHI_EXPECT_OK(cl->End());

    SubmissionToken tok{};
    std::array<CommandList*, 1> lists{cl};
    RHI_EXPECT_OK(gfx->Submit({lists}, &tok));
    RHI_EXPECT(tok.IsValid());

    ReadbackTicket ticket{};
    ticket.stagingBuffer = rbBuf;
    ticket.bufferOffset = 0;
    ticket.size = sizeof(pattern);
    ticket.stagingSize = sizeof(pattern);
    RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok, ticket));

    std::array<std::byte, 16> readBack{};
    RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(ticket, readBack, 5000000000ull));
    std::array<uint32_t, 4> got{};
    std::memcpy(got.data(), readBack.data(), sizeof(got));
    RHI_EXPECT_EQ(got[0], pattern[0]);
    RHI_EXPECT_EQ(got[1], pattern[1]);
    RHI_EXPECT_EQ(got[2], pattern[2]);
    RHI_EXPECT_EQ(got[3], pattern[3]);

    // 2. ClearBuffer (vkCmdFillBuffer) -> CopyBuffer -> Readback
    RHI_EXPECT_OK(cl->Reset());
    RHI_EXPECT_OK(cl->Begin());
    cl->ClearBuffer(gpuBuf, 0, 16, 0xCAFEBABEu);
    cl->CopyBuffer(rbBuf, 0, gpuBuf, 0, 16);
    RHI_EXPECT_OK(cl->End());
    SubmissionToken tok2{};
    RHI_EXPECT_OK(gfx->Submit({lists}, &tok2));
    ReadbackTicket t2{};
    t2.stagingBuffer = rbBuf;
    t2.size = 16;
    t2.stagingSize = 16;
    RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok2, t2));
    RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(t2, readBack, 5000000000ull));
    std::memcpy(got.data(), readBack.data(), sizeof(got));
    RHI_EXPECT_EQ(got[0], 0xCAFEBABEu);
    RHI_EXPECT_EQ(got[3], 0xCAFEBABEu);

    // 3. Texture ClearRenderTarget (Dynamic Rendering LOAD_OP_CLEAR, Q-68) -> Readback 像素验证
    Handle<Texture> rtTex;
    TextureDesc td{};
    td.type = TextureType::Texture2D;
    td.format = Format::RGBA8Unorm;
    td.extent = {4, 4, 1};
    td.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc | TextureUsage::CopyDst;
    RHI_EXPECT_OK(dev->CreateTexture(td, rtTex));
    Handle<TextureView> rtView;
    RHI_EXPECT_OK(dev->CreateTextureView({rtTex, TextureViewType::Texture2D, Format::Undefined,
                                          TextureAspect::All, 0, 1, 0, 1}, rtView));

    Handle<Buffer> texRbBuf;
    RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::CopyDst, MemoryType::Readback}, texRbBuf));
    RHI_EXPECT_OK(cl->Reset());
    RHI_EXPECT_OK(cl->Begin());
    ClearValue cv{};
    cv.kind = ClearValue::Kind::Color;
    cv.color = {1.0f, 0.0f, 0.0f, 1.0f};  // 纯红色 RGBA=(255,0,0,255)
    cl->ClearRenderTarget(rtView, cv);
    ReadbackTicket texTicket{};
    RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
        *cl, {texRbBuf, rtTex, 0, 0, TextureAspect::All, {4, 4, 1}, 0, 0}, &texTicket));
    RHI_EXPECT_OK(cl->End());

    SubmissionToken tok3{};
    RHI_EXPECT_OK(gfx->Submit({lists}, &tok3));
    RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok3, texTicket));
    std::vector<std::byte> px(static_cast<size_t>(texTicket.size));
    RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(texTicket, px, 5000000000ull));
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[0]), 255u);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[1]), 0u);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[2]), 0u);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[3]), 255u);

    // 4. Timestamp QueryPool + ResetQueryPool + WriteTimestamp + GetQueryResults
    if (dev->GetCaps().timestampQuery) {
        Handle<QueryPool> qp;
        RHI_EXPECT_OK(dev->CreateQueryPool({QueryType::Timestamp, 2}, qp));
        RHI_EXPECT_OK(cl->Reset());
        RHI_EXPECT_OK(cl->Begin());
        cl->ResetQueryPool(qp, 0, 2);
        cl->WriteTimestamp(qp, 0, TimestampPoint::TopOfPipe);
        cl->WriteTimestamp(qp, 1, TimestampPoint::BottomOfPipe);
        RHI_EXPECT_OK(cl->End());
        SubmissionToken qtok{};
        RHI_EXPECT_OK(gfx->Submit({lists}, &qtok));
        std::array<QueryResult, 2> qres{};
        RHI_EXPECT_OK(dev->GetQueryResults(qp, 0, qres, 5000000000ull));
        RHI_EXPECT(qres[0].available && qres[1].available);
        RHI_EXPECT(qres[1].value >= qres[0].value);
        RHI_EXPECT_OK(dev->Destroy(qp));
    }

    // 5. SPIR-V Shader + Compute Pipeline + Dispatch + VkPipelineCache 持久化往返
    Handle<Shader> cs;
    std::span<const std::byte> spvBytes(reinterpret_cast<const std::byte*>(kMinimalComputeSpv),
                                        sizeof(kMinimalComputeSpv));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Compute, ShaderLanguage::SPIRV, spvBytes, "main"}, cs));
    Handle<PipelineLayout> pl;
    RHI_EXPECT_OK(dev->CreatePipelineLayout({}, pl));
    PipelineDesc pd{};
    pd.type = PipelineType::Compute;
    pd.computeShader = cs;
    pd.layout = pl;
    Handle<Pipeline> cp;
    RHI_EXPECT_OK(dev->CreatePipeline(pd, cp));
    RHI_EXPECT_EQ(dev->GetPipelineStatus(cp), PipelineStatus::Ready);

    RHI_EXPECT_OK(cl->Reset());
    RHI_EXPECT_OK(cl->Begin());
    cl->SetPipeline(cp);
    cl->Dispatch(1, 1, 1);
    RHI_EXPECT_OK(cl->End());
    SubmissionToken ctok{};
    RHI_EXPECT_OK(gfx->Submit({lists}, &ctok));
    RHI_EXPECT_OK(dev->WaitForToken(ctok, 5000000000ull));

    std::vector<std::byte> cacheBlob;
    RHI_EXPECT_OK(dev->GetPipelineCacheBlob(cacheBlob));
    RHI_EXPECT(!cacheBlob.empty());
    RHI_EXPECT_ERR(dev->SetPipelineCacheBlob(cacheBlob), ErrorCode::InvalidState);

    // 6. VulkanTransientPool 内存别名测试
    Handle<TransientResourcePool> tph;
    RHI_EXPECT_OK(dev->CreateTransientPool({0, 4, 4}, tph));
    TransientResourcePool* pool = dev->GetTransientPool(tph);
    pool->BeginFrame(1);
    RHI_EXPECT_OK(pool->DeclarePasses(2));
    Handle<Buffer> tb1, tb2;
    RHI_EXPECT_OK(pool->AcquireBuffer({{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 1, 1}, tb1));
    RHI_EXPECT_OK(pool->AcquireBuffer({{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 2, 2}, tb2));
    RHI_EXPECT_ERR(dev->Destroy(tb1), ErrorCode::ValidationFailed);
    RHI_EXPECT_OK(pool->EndFrame());
    RHI_EXPECT_ERR(dev->Destroy(tb1), ErrorCode::StaleHandle);

    // 7. 清理与 Shutdown 幂等
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
    RHI_EXPECT_OK(dev->Shutdown());
}


static void TestVulkanWsiExtensionsAndSkeleton() {
    // 1. 启用呈现模式（VK_KHR_surface + 平台表面扩展 + VK_KHR_swapchain）在 llvmpipe 上创建设备
    platform::VulkanWsiConfig cfg{};
    cfg.enablePresentation = true;
    platform::SetVulkanWsiConfig(cfg);

    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.adapterIndex = 0;
    dd.framesInFlight = 2;
    RHI_EXPECT_OK(CreateDevice(dd, dev));
    RHI_EXPECT(dev != nullptr);
    RHI_EXPECT(dev->GetAdapterInfo().supportsPresent);

    // 2. 校验 CreateVulkanSwapChain 对空 surface 的参数拒绝
    Handle<SwapChain> badSc;
    platform::VulkanSwapChainCreateDesc scd{};
    scd.vkSurfaceKHR = nullptr;
    RHI_EXPECT_ERR(platform::CreateVulkanSwapChain(*dev, scd, badSc), ErrorCode::InvalidArgument);

    // 3. 校验 CreateVulkanSurfaceFromNativeWindow 对空窗口句柄的参数拒绝
    void* surf = nullptr;
    platform::NativeWindowDesc badWin{};
    RHI_EXPECT_ERR(platform::CreateVulkanSurfaceFromNativeWindow(*dev, badWin, &surf),
                   ErrorCode::InvalidArgument);
    RHI_EXPECT(surf == nullptr);

    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());

    // 4. 请求不存在的强制 Instance 扩展时必须按契约返回 Unsupported 且无泄漏
    const char* fakeExts[] = {"VK_FAKE_nonexistent_surface_ext"};
    cfg.enablePresentation = false;
    cfg.requiredInstanceExtensions = fakeExts;
    platform::SetVulkanWsiConfig(cfg);
    std::unique_ptr<Device> badDev;
    RHI_EXPECT_ERR(CreateDevice(dd, badDev), ErrorCode::Unsupported);
    RHI_EXPECT(badDev == nullptr);

    // 恢复默认离屏配置
    platform::SetVulkanWsiConfig({});
}


static constexpr uint32_t kTestTriVertSpv[] = {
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
static constexpr uint32_t kTestTriFragSpv[] = {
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

static void TestVulkanTriangleRasterization() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.framesInFlight = 2;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    // 创建 64x64 离屏渲染目标
    Handle<Texture> rt;
    RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::RGBA8Unorm, {64, 64, 1},
                                      1, 1, 1, MemoryType::GpuOnly,
                                      TextureUsage::ColorAttachment | TextureUsage::CopySrc}, rt));
    Handle<TextureView> rtv;
    RHI_EXPECT_OK(dev->CreateTextureView({rt, TextureViewType::Texture2D, Format::Undefined,
                                          TextureAspect::All, 0, 1, 0, 1}, rtv));

    // 上传 RGB 三角形顶点
    struct V { float x, y, z, r, g, b; };
    const V verts[3] = {
        { 0.0f,  0.55f, 0.0f,  1.0f, 0.0f, 0.0f},
        {-0.55f, -0.50f, 0.0f, 0.0f, 1.0f, 0.0f},
        { 0.55f, -0.50f, 0.0f, 0.0f, 0.0f, 1.0f},
    };
    Handle<Buffer> vb, rb;
    RHI_EXPECT_OK(dev->CreateBuffer({sizeof(verts), BufferUsage::Vertex | BufferUsage::CopyDst,
                                     MemoryType::GpuOnly}, vb));
    RHI_EXPECT_OK(dev->CreateBuffer({64 * 64 * 4, BufferUsage::CopyDst, MemoryType::Readback}, rb));
    RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
        {vb, 0, sizeof(verts)},
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(verts), sizeof(verts))));

    // 创建真实 SPIR-V 图形管线
    Handle<Shader> vs, fs;
    RHI_EXPECT_OK(dev->CreateShader(
        {ShaderStage::Vertex, ShaderLanguage::SPIRV,
         std::span<const std::byte>(reinterpret_cast<const std::byte*>(kTestTriVertSpv),
                                    sizeof(kTestTriVertSpv)), "main"}, vs));
    RHI_EXPECT_OK(dev->CreateShader(
        {ShaderStage::Fragment, ShaderLanguage::SPIRV,
         std::span<const std::byte>(reinterpret_cast<const std::byte*>(kTestTriFragSpv),
                                    sizeof(kTestTriFragSpv)), "main"}, fs));
    Handle<PipelineLayout> pl;
    RHI_EXPECT_OK(dev->CreatePipelineLayout({}, pl));
    std::array<Format, 1> fmts{Format::RGBA8Unorm};
    std::array<VertexBinding, 1> vbs{{{0, sizeof(V), false, 1}}};
    std::array<VertexAttribute, 2> vas{{{0, 0, Format::RGB32Float, 0}, {1, 0, Format::RGB32Float, 12}}};
    PipelineDesc pd{};
    pd.type = PipelineType::Graphics;
    pd.vertexShader = vs;
    pd.fragmentShader = fs;
    pd.layout = pl;
    pd.vertexInput = {vbs, vas};
    pd.rasterizer.cullMode = CullMode::None;
    pd.renderTargetFormats = fmts;
    Handle<Pipeline> pso;
    RHI_EXPECT_OK(dev->CreatePipeline(pd, pso));

    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);
    RHI_EXPECT_OK(cl->Begin());
    RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));

    RenderPassAttachment ca{};
    ca.view = rtv;
    ca.loadOp = LoadOp::Clear;
    ca.storeOp = StoreOp::Store;
    ca.clear.kind = ClearValue::Kind::Color;
    ca.clear.color = {0.0f, 0.0f, 0.0f, 1.0f};
    std::array<RenderPassAttachment, 1> cas{ca};
    cl->BeginRenderPass({cas});
    cl->SetPipeline(pso);
    cl->SetVertexBuffer(0, vb, 0);
    cl->Draw(3, 1, 0, 0);
    cl->EndRenderPass();

    ReadbackTicket ticket{};
    RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
        *cl, {rb, rt, 0, 0, TextureAspect::All, {64, 64, 1}, 0, 0}, &ticket));
    RHI_EXPECT_OK(cl->End());

    SubmissionToken tok{};
    std::array<CommandList*, 1> lists{cl};
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({lists}, &tok));
    RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok, ticket));
    std::vector<std::byte> px(static_cast<size_t>(ticket.size));
    RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(ticket, px, 5000000000ull));

    // (0,0) 应为黑色背景 (0,0,0,255)
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[0]), 0u);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[1]), 0u);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[2]), 0u);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[3]), 255u);

    // 中心像素 (32,32) 落在三角形内部，应为 RGB 插值后的非黑像素
    size_t cIdx = (32 * 64 + 32) * 4;
    uint8_t cr = static_cast<uint8_t>(px[cIdx + 0]);
    uint8_t cg = static_cast<uint8_t>(px[cIdx + 1]);
    uint8_t cb = static_cast<uint8_t>(px[cIdx + 2]);
    uint8_t ca_px = static_cast<uint8_t>(px[cIdx + 3]);
    std::cout << "[Vulkan] Triangle center pixel RGBA=(" << int(cr) << "," << int(cg)
              << "," << int(cb) << "," << int(ca_px) << ")\n";
    RHI_EXPECT(cr > 50 && cg > 50 && cb > 50 && ca_px == 255);

    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

int main() {
    TestVulkanBackendEndToEnd();
    TestVulkanWsiExtensionsAndSkeleton();
    TestVulkanTriangleRasterization();
    return rhi_test::Summary("Vulkan_Backend_Lavapipe");
}
