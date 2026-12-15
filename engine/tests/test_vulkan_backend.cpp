#include "rhi/core/rhi.h"
#include "rhi/platform/vulkan_wsi.h"
#include "test_framework.h"
#include "vk_test_shaders.h"

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>

using namespace rhi;
using namespace rhi_vk_test_shaders;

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

    // 6. VulkanTransientPool 内存别名测试（线性兼容 + DAG 可达性约束）
    Handle<TransientResourcePool> tph;
    RHI_EXPECT_OK(dev->CreateTransientPool({0, 8, 8}, tph));
    TransientResourcePool* pool = dev->GetTransientPool(tph);
    pool->BeginFrame(1);
    RHI_EXPECT_OK(pool->DeclarePasses(2));
    Handle<Buffer> tb1, tb2;
    RHI_EXPECT_OK(pool->AcquireBuffer({{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 1, 1}, tb1));
    RHI_EXPECT_OK(pool->AcquireBuffer({{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 2, 2}, tb2));
    const uint64_t linearPeak = pool->GetPeakBytes();
    RHI_EXPECT(linearPeak >= 4096u);
    RHI_EXPECT_ERR(dev->Destroy(tb1), ErrorCode::ValidationFailed);
    RHI_EXPECT_OK(pool->EndFrame());
    RHI_EXPECT_ERR(dev->Destroy(tb1), ErrorCode::StaleHandle);

    // 6b. 空同步图（两并发 Pass 间无可达边）禁止复用，峰值显存须翻倍（至少 2x linearPeak）
    pool->BeginFrame(2);
    RHI_EXPECT_OK(pool->DeclarePasses(2));
    const std::array<TransientPassSyncEdge, 2> badCycle{{{1, 2}, {2, 1}}};
    RHI_EXPECT_ERR(pool->DeclarePassSyncGraph(badCycle), ErrorCode::ValidationFailed);
    RHI_EXPECT_OK(pool->DeclarePassSyncGraph({}));
    RHI_EXPECT_OK(pool->AcquireBuffer({{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 1, 1}, tb1));
    RHI_EXPECT_OK(pool->AcquireBuffer({{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 2, 2}, tb2));
    RHI_EXPECT(pool->GetPeakBytes() >= linearPeak * 2u);
    RHI_EXPECT_OK(pool->EndFrame());

    // 6c. 声明同步边 1 -> 2 后，允许安全别名且不再额外增长峰值显存
    const uint64_t peakBeforeSynced = pool->GetPeakBytes();
    pool->BeginFrame(3);
    RHI_EXPECT_OK(pool->DeclarePasses(2));
    const std::array<TransientPassSyncEdge, 1> sync12{{{1, 2}}};
    RHI_EXPECT_OK(pool->DeclarePassSyncGraph(sync12));
    RHI_EXPECT_OK(pool->AcquireBuffer({{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 1, 1}, tb1));
    RHI_EXPECT_OK(pool->AcquireBuffer({{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 2, 2}, tb2));
    RHI_EXPECT_EQ(pool->GetPeakBytes(), peakBeforeSynced);
    RHI_EXPECT_OK(pool->EndFrame());

    // 7. 清理与 Shutdown 幂等
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
    RHI_EXPECT_OK(dev->Shutdown());
}


static void TestVulkanWsiExtensionsAndSkeleton() {
    // 1. 启用呈现模式（VK_KHR_surface + 平台表面扩展 + VK_KHR_swapchain）在 llvmpipe 上创建设备
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.adapterIndex = 0;
    dd.framesInFlight = 2;
    dd.enablePresentation = true;
    RHI_EXPECT_OK(CreateDevice(dd, dev));
    RHI_EXPECT(dev != nullptr);
    RHI_EXPECT(dev->GetAdapterInfo().supportsPresent);

    // 2. 校验 Device::CreateSwapChain 对空 surface 的参数拒绝
    Handle<SwapChain> badSc;
    SwapChainDesc scd{};
    scd.nativeSurface = nullptr;
    RHI_EXPECT_ERR(dev->CreateSwapChain(scd, badSc), ErrorCode::InvalidArgument);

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
    dd.enablePresentation = false;
    dd.requiredInstanceExtensions = fakeExts;
    std::unique_ptr<Device> badDev;
    RHI_EXPECT_ERR(CreateDevice(dd, badDev), ErrorCode::Unsupported);
    RHI_EXPECT(badDev == nullptr);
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

    // 回归验证 ToVkBlendFactor：SrcAlpha/OneMinusSrcAlpha 混合到纯黑背景应与非混合像素一致
    // （若误映射为 VK_BLEND_FACTOR_DST_COLOR，纯黑背景会得出 (0,0,0)）
    {
        BlendTargetState alphaBlend{};
        alphaBlend.blendEnable = true;
        alphaBlend.srcColor = BlendFactor::SrcAlpha;
        alphaBlend.dstColor = BlendFactor::OneMinusSrcAlpha;
        alphaBlend.colorOp = BlendOp::Add;
        alphaBlend.srcAlpha = BlendFactor::One;
        alphaBlend.dstAlpha = BlendFactor::OneMinusSrcAlpha;
        alphaBlend.alphaOp = BlendOp::Add;
        std::array<BlendTargetState, 1> blendTargets{alphaBlend};

        PipelineDesc bpd = pd;
        bpd.blend.targets = blendTargets;
        Handle<Pipeline> blendPso;
        RHI_EXPECT_OK(dev->CreatePipeline(bpd, blendPso));

        RHI_EXPECT_OK(cl->Reset());
        RHI_EXPECT_OK(cl->Begin());
        cl->BeginRenderPass({cas});
        cl->SetPipeline(blendPso);
        cl->SetVertexBuffer(0, vb, 0);
        cl->Draw(3, 1, 0, 0);
        cl->EndRenderPass();

        ReadbackTicket bTicket{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *cl, {rb, rt, 0, 0, TextureAspect::All, {64, 64, 1}, 0, 0}, &bTicket));
        RHI_EXPECT_OK(cl->End());

        SubmissionToken bTok{};
        RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({lists}, &bTok));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(bTok, bTicket));
        std::vector<std::byte> bpx(static_cast<size_t>(bTicket.size));
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(bTicket, bpx, 5000000000ull));

        RHI_EXPECT_EQ(static_cast<uint8_t>(bpx[cIdx + 0]), cr);
        RHI_EXPECT_EQ(static_cast<uint8_t>(bpx[cIdx + 1]), cg);
        RHI_EXPECT_EQ(static_cast<uint8_t>(bpx[cIdx + 2]), cb);
        RHI_EXPECT_EQ(static_cast<uint8_t>(bpx[cIdx + 3]), 255u);
    }

    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

static void ExpectNoVulkanValidationErrors(Device& dev, const char* phase) {
    auto diags = dev.GetDebugLayer()->GetRecentDiagnostics();
    uint32_t errCount = 0;
    for (const auto& d : diags) {
        if (d.severity == Severity::Error) {
            std::cerr << "[VulkanValidationError][" << phase << "][" << d.category
                      << "] " << d.message << "\n";
            ++errCount;
        }
    }
    RHI_EXPECT_EQ(errCount, 0u);
}

static void TestVulkanHighEndCoreAndBindless() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableStats = true;
    dd.enableDebugLayer = true;
    dd.appName = "RHI_Vulkan_HighEnd_Core_Bindless";
    RHI_EXPECT_OK(CreateDevice(dd, dev));
    RHI_EXPECT(dev->GetDebugLayer()->IsValidationEnabled());

    const auto& caps = dev->GetCaps();
    std::cout << "[Vulkan] High-end caps: bindless=" << caps.bindless
              << ", nullDescriptor=" << caps.bindlessPartiallyBound
              << ", customBorderColor=" << caps.customBorderColor
              << ", divisor=" << caps.vertexAttributeDivisor
              << ", depthResolve=" << caps.depthResolve
              << ", meshShader=" << caps.meshShader
              << ", rayTracing=" << caps.rayTracing
              << ", rayQuery=" << caps.rayQuery << "\n";

    // 1. SPIR-V 二进制反射与超限工作组尺寸管线拦截
    {
        auto overLimitSpv = std::to_array(kMinimalComputeSpv);
        overLimitSpv[18] = caps.maxComputeWorkgroupSize[0] + 1u;  // 超出 maxComputeWorkgroupSize[0]
        Handle<Shader> overCs;
        RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Compute, ShaderLanguage::SPIRV,
                                         std::span<const std::byte>(
                                             reinterpret_cast<const std::byte*>(overLimitSpv.data()),
                                             sizeof(overLimitSpv)),
                                         "main"}, overCs));
        RHI_EXPECT_EQ(dev->GetReflection(overCs)->workgroupSize[0],
                      caps.maxComputeWorkgroupSize[0] + 1u);
        Handle<PipelineLayout> emptyPl;
        RHI_EXPECT_OK(dev->CreatePipelineLayout({}, emptyPl));
        PipelineDesc badPd{};
        badPd.type = PipelineType::Compute;
        badPd.computeShader = overCs;
        badPd.layout = emptyPl;
        Handle<Pipeline> badPso;
        RHI_EXPECT_ERR(dev->CreatePipeline(badPd, badPso), ErrorCode::Unsupported);
    }

    Handle<Shader> bindlessCs, divVs, flatFs;
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Compute, ShaderLanguage::SPIRV,
                                     SpvBytes(kBindlessComputeSpv), "main"}, bindlessCs));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Vertex, ShaderLanguage::SPIRV,
                                     SpvBytes(kDivisorVertSpv), "main"}, divVs));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Fragment, ShaderLanguage::SPIRV,
                                     SpvBytes(kFlatColorFragSpv), "main"}, flatFs));

    const ShaderReflection* csRefl = dev->GetReflection(bindlessCs);
    RHI_EXPECT(csRefl != nullptr);
    RHI_EXPECT_EQ(csRefl->workgroupSize[0], 1u);
    RHI_EXPECT_EQ(csRefl->workgroupSize[1], 1u);
    RHI_EXPECT_EQ(csRefl->workgroupSize[2], 1u);
    RHI_EXPECT_EQ(csRefl->pushConstantSize, 24u);
    RHI_EXPECT_EQ(csRefl->resources.size(), 4u);
    RHI_EXPECT_EQ(csRefl->resources[0].type, BindingType::SampledTexture);
    RHI_EXPECT_EQ(csRefl->resources[1].type, BindingType::StorageTexture);
    RHI_EXPECT_EQ(csRefl->resources[2].type, BindingType::Sampler);
    RHI_EXPECT_EQ(csRefl->resources[3].type, BindingType::ReadOnlyStorageBuffer);

    const ShaderReflection* vsRefl = dev->GetReflection(divVs);
    RHI_EXPECT(vsRefl != nullptr);
    RHI_EXPECT_EQ(vsRefl->vertexInputs.size(), 3u);
    RHI_EXPECT_EQ(vsRefl->vertexInputs[0].location, 0u);
    RHI_EXPECT_EQ(vsRefl->vertexInputs[1].location, 1u);
    RHI_EXPECT_EQ(vsRefl->vertexInputs[2].location, 2u);

    Queue* gfx = dev->GetQueue(QueueType::Graphics);
    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);

    // 2. CreatePipelineAsync + VertexAttributeDivisor + MSAA 4x DepthResolve + PipelineStatistics
    if (caps.vertexAttributeDivisor && caps.depthResolve) {
        Handle<Texture> msaaColor, resColor, msaaDepth, resDepth;
        RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::RGBA8Unorm, {32, 32, 1},
                                          1, 1, 4, MemoryType::GpuOnly,
                                          TextureUsage::ColorAttachment}, msaaColor));
        RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::RGBA8Unorm, {32, 32, 1},
                                          1, 1, 1, MemoryType::GpuOnly,
                                          TextureUsage::ColorAttachment | TextureUsage::CopySrc}, resColor));
        RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::D32Float, {32, 32, 1},
                                          1, 1, 4, MemoryType::GpuOnly,
                                          TextureUsage::DepthStencil | TextureUsage::Sampled}, msaaDepth));
        RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::D32Float, {32, 32, 1},
                                          1, 1, 1, MemoryType::GpuOnly,
                                          TextureUsage::DepthStencil | TextureUsage::CopySrc}, resDepth));

        Handle<TextureView> msaaCv, resCv, msaaDv, resDv;
        RHI_EXPECT_OK(dev->CreateTextureView({msaaColor}, msaaCv));
        RHI_EXPECT_OK(dev->CreateTextureView({resColor}, resCv));
        RHI_EXPECT_OK(dev->CreateTextureView({msaaDepth}, msaaDv));
        RHI_EXPECT_OK(dev->CreateTextureView({resDepth}, resDv));

        Handle<PipelineLayout> gfxLayout;
        RHI_EXPECT_OK(dev->CreatePipelineLayout({}, gfxLayout));

        std::array<VertexBinding, 3> vbs{{
            {0, 12, false, 1},  // per-vertex pos
            {1, 16, true, 2},   // per-instance color, divisor=2!
            {2, 4, true, 1},    // per-instance offsetX, divisor=1
        }};
        std::array<VertexAttribute, 3> vas{{
            {0, 0, Format::RGB32Float, 0},
            {1, 1, Format::RGBA32Float, 0},
            {2, 2, Format::R32Float, 0},
        }};
        std::array<Format, 1> colorFmts{Format::RGBA8Unorm};
        PipelineDesc pd{};
        pd.type = PipelineType::Graphics;
        pd.vertexShader = divVs;
        pd.fragmentShader = flatFs;
        pd.layout = gfxLayout;
        pd.vertexInput = {vbs, vas};
        pd.rasterizer.cullMode = CullMode::None;
        pd.depthStencil.depthTest = true;
        pd.depthStencil.depthWrite = true;
        pd.depthStencil.depthCompare = CompareOp::Less;
        pd.renderTargetFormats = colorFmts;
        pd.depthFormat = Format::D32Float;
        pd.sampleCount = 4;

        Handle<Pipeline> asyncPso;
        RHI_EXPECT_OK(dev->CreatePipelineAsync(pd, asyncPso));
        RHI_EXPECT_OK(dev->WaitPipelineReady(asyncPso, 5000000000ull));
        RHI_EXPECT_EQ(dev->GetPipelineStatus(asyncPso), PipelineStatus::Ready);
        RHI_EXPECT(dev->GetStats().pipelines.asyncCompiles >= 1);

        const float triVerts[9] = {
             0.0f, -0.6f, 0.25f,
            -0.22f, 0.6f, 0.25f,
             0.22f, 0.6f, 0.25f,
        };
        const float instColors[8] = {
            0.0f, 1.0f, 0.0f, 1.0f,  // instances 0 & 1 -> Green
            0.0f, 0.0f, 1.0f, 1.0f,  // instances 2 & 3 -> Blue
        };
        const float instOffsets[4] = {-0.75f, -0.25f, 0.25f, 0.75f};

        Handle<Buffer> vbPos, vbCol, vbOff, rbColor, rbDepth;
        RHI_EXPECT_OK(dev->CreateBuffer({sizeof(triVerts), BufferUsage::Vertex | BufferUsage::CopyDst,
                                         MemoryType::GpuOnly}, vbPos));
        RHI_EXPECT_OK(dev->CreateBuffer({sizeof(instColors), BufferUsage::Vertex | BufferUsage::CopyDst,
                                         MemoryType::GpuOnly}, vbCol));
        RHI_EXPECT_OK(dev->CreateBuffer({sizeof(instOffsets), BufferUsage::Vertex | BufferUsage::CopyDst,
                                         MemoryType::GpuOnly}, vbOff));
        RHI_EXPECT_OK(dev->CreateBuffer({32 * 32 * 4, BufferUsage::CopyDst, MemoryType::Readback}, rbColor));
        RHI_EXPECT_OK(dev->CreateBuffer({32 * 32 * 4, BufferUsage::CopyDst, MemoryType::Readback}, rbDepth));

        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {vbPos, 0, sizeof(triVerts)},
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(triVerts), sizeof(triVerts))));
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {vbCol, 0, sizeof(instColors)},
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(instColors), sizeof(instColors))));
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {vbOff, 0, sizeof(instOffsets)},
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(instOffsets), sizeof(instOffsets))));

        Handle<QueryPool> statQp;
        PipelineStatisticFlags statFlags = PipelineStatisticFlags::InputAssemblyVertices |
                                           PipelineStatisticFlags::InputAssemblyPrimitives |
                                           PipelineStatisticFlags::VertexShaderInvocations |
                                           PipelineStatisticFlags::FragmentShaderInvocations |
                                           PipelineStatisticFlags::ClipperInvocations |
                                           PipelineStatisticFlags::ClipperPrimitivesOut;
        if (caps.pipelineStatisticsQuery) {
            RHI_EXPECT_OK(dev->CreateQueryPool({QueryType::PipelineStatistics, 1, statFlags}, statQp));
        }

        RHI_EXPECT_OK(cl->Begin());
        cl->BeginDebugLabel("HighEnd_Graphics_Divisor_DepthResolve");
        RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));
        if (statQp.IsValid()) {
            cl->ResetQueryPool(statQp, 0, 1);
        }

        RenderPassAttachment ca{};
        ca.view = msaaCv;
        ca.resolveView = resCv;
        ca.loadOp = LoadOp::Clear;
        ca.storeOp = StoreOp::DontCare;
        ca.clear.kind = ClearValue::Kind::Color;
        ca.clear.color = {0.0f, 0.0f, 0.0f, 1.0f};
        std::array<RenderPassAttachment, 1> cas{ca};

        RenderPassDesc rp{};
        rp.colorAttachments = cas;
        rp.hasDepthStencil = true;
        rp.depthStencil.view = msaaDv;
        rp.depthStencil.resolveView = resDv;
        rp.depthStencil.loadOp = LoadOp::Clear;
        rp.depthStencil.storeOp = StoreOp::DontCare;
        rp.depthStencil.clear.kind = ClearValue::Kind::DepthStencil;
        rp.depthStencil.clear.depth = 1.0f;
        rp.depthStencil.clear.stencil = 0;

        cl->BeginRenderPass(rp);
        if (statQp.IsValid()) {
            cl->BeginQuery(statQp, 0);
        }
        cl->SetPipeline(asyncPso);
        std::array<Handle<Buffer>, 3> vbufs{vbPos, vbCol, vbOff};
        std::array<uint64_t, 3> voffs{0, 0, 0};
        cl->SetVertexBuffers(0, vbufs, voffs);
        cl->Draw(3, 4, 0, 0);
        if (statQp.IsValid()) {
            cl->EndQuery(statQp, 0);
        }
        cl->EndRenderPass();

        ReadbackTicket tCol{}, tDep{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *cl, {rbColor, resColor, 0, 0, TextureAspect::All, {32, 32, 1}, 0, 0}, &tCol));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *cl, {rbDepth, resDepth, 0, 0, TextureAspect::DepthOnly, {32, 32, 1}, 0, 0}, &tDep));
        cl->EndDebugLabel();
        RHI_EXPECT_OK(cl->End());

        SubmissionToken tok{};
        std::array<CommandList*, 1> lists{cl};
        RHI_EXPECT_OK(gfx->Submit({lists}, &tok));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok, tCol));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok, tDep));

        std::vector<std::byte> colBytes(static_cast<size_t>(tCol.size));
        std::vector<std::byte> depBytes(static_cast<size_t>(tDep.size));
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(tCol, colBytes, 5000000000ull));
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(tDep, depBytes, 5000000000ull));

        auto pxAt = [&](uint32_t x, uint32_t y) {
            size_t idx = (y * 32 + x) * 4;
            return std::array<uint8_t, 4>{
                static_cast<uint8_t>(colBytes[idx + 0]),
                static_cast<uint8_t>(colBytes[idx + 1]),
                static_cast<uint8_t>(colBytes[idx + 2]),
                static_cast<uint8_t>(colBytes[idx + 3]),
            };
        };
        auto depthAt = [&](uint32_t x, uint32_t y) {
            float d = 0.0f;
            std::memcpy(&d, depBytes.data() + (y * 32 + x) * 4, sizeof(float));
            return d;
        };

        // 实例 0 (x=4,y=16) 与实例 1 (x=12,y=16) 均为绿色；实例 2 (x=19,y=16) 与实例 3 (x=27,y=16) 均为蓝色
        auto p0 = pxAt(4, 16);
        auto p1 = pxAt(12, 16);
        auto p2 = pxAt(19, 16);
        auto p3 = pxAt(27, 16);
        RHI_EXPECT(p0[0] == 0 && p0[1] == 255 && p0[2] == 0 && p0[3] == 255);
        RHI_EXPECT(p1[0] == 0 && p1[1] == 255 && p1[2] == 0 && p1[3] == 255);
        RHI_EXPECT(p2[0] == 0 && p2[1] == 0 && p2[2] == 255 && p2[3] == 255);
        RHI_EXPECT(p3[0] == 0 && p3[1] == 0 && p3[2] == 255 && p3[3] == 255);

        // MSAA 4x DepthResolve：命中处深度应解析为 0.25f，背景 (0,0) 应为 1.0f
        RHI_EXPECT(std::abs(depthAt(12, 16) - 0.25f) < 1e-3f);
        RHI_EXPECT(std::abs(depthAt(0, 0) - 1.0f) < 1e-3f);

        if (statQp.IsValid()) {
            std::array<QueryResult, 1> qr{};
            RHI_EXPECT_OK(dev->GetQueryResults(statQp, 0, qr, 5000000000ull));
            RHI_EXPECT(qr[0].available);
            std::cout << "[Vulkan] PipelineStats: iaVerts=" << qr[0].pipelineStats.inputAssemblyVertices
                      << ", iaPrims=" << qr[0].pipelineStats.inputAssemblyPrimitives
                      << ", vsInv=" << qr[0].pipelineStats.vertexShaderInvocations
                      << ", clipInv=" << qr[0].pipelineStats.clipperInvocations
                      << ", clipOut=" << qr[0].pipelineStats.clipperPrimitivesOut
                      << ", fsInv=" << qr[0].pipelineStats.fragmentShaderInvocations << "\n";
            RHI_EXPECT_EQ(qr[0].pipelineStats.inputAssemblyVertices, 12u);
            RHI_EXPECT_EQ(qr[0].pipelineStats.inputAssemblyPrimitives, 4u);
            RHI_EXPECT_EQ(qr[0].pipelineStats.vertexShaderInvocations, 12u);
            RHI_EXPECT_EQ(qr[0].pipelineStats.clipperInvocations, 4u);
            RHI_EXPECT_EQ(qr[0].pipelineStats.clipperPrimitivesOut, 4u);
            RHI_EXPECT(qr[0].pipelineStats.fragmentShaderInvocations > 0u);
            RHI_EXPECT_OK(dev->Destroy(statQp));
        }
        ExpectNoVulkanValidationErrors(*dev, "Divisor_DepthResolve_PipelineStats");
    }

    // 3. M8 BindlessHeap + CustomBorderColor + nullDescriptor + 水位槽位回收
    if (caps.bindless) {
        std::array<BindingLayoutItem, 1> blItems{{
            {0, BindingType::BindlessTable, 0, ShaderStageFlags::Compute},
        }};
        Handle<BindingLayout> bindlessLayout;
        RHI_EXPECT_OK(dev->CreateBindingLayout({blItems}, bindlessLayout));

        // Q-51: 禁止用含 BindlessTable 的布局创建普通 BindingSet
        Handle<BindingSet> badBs;
        RHI_EXPECT_ERR(dev->CreateBindingSet({bindlessLayout, {}}, badBs),
                       ErrorCode::InvalidArgument);

        std::array<Handle<BindingLayout>, 1> setLayouts{bindlessLayout};
        PipelineLayoutDesc pld{};
        pld.bindingLayouts = setLayouts;
        pld.pushConstantSize = 24;
        Handle<PipelineLayout> csLayout;
        RHI_EXPECT_OK(dev->CreatePipelineLayout(pld, csLayout));

        PipelineDesc cpd{};
        cpd.type = PipelineType::Compute;
        cpd.computeShader = bindlessCs;
        cpd.layout = csLayout;
        Handle<Pipeline> bindlessPso;
        RHI_EXPECT_OK(dev->CreatePipeline(cpd, bindlessPso));

        Handle<BindlessHeap> heapH;
        RHI_EXPECT_OK(dev->CreateBindlessHeap({4, 4, 4, 4, "TestBindlessHeap"}, heapH));
        BindlessHeap* heap = dev->GetBindlessHeap(heapH);
        RHI_EXPECT(heap != nullptr);

        // 创建 2x2 纯白采样纹理、1x1 存储输出纹理、StorageBuffer 与采样器
        Handle<Texture> srcTex, outTex;
        RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::RGBA8Unorm, {2, 2, 1},
                                          1, 1, 1, MemoryType::GpuOnly,
                                          TextureUsage::Sampled | TextureUsage::CopyDst}, srcTex));
        RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::RGBA8Unorm, {1, 1, 1},
                                          1, 1, 1, MemoryType::GpuOnly,
                                          TextureUsage::Storage | TextureUsage::CopySrc}, outTex));
        Handle<TextureView> srcView, outView;
        RHI_EXPECT_OK(dev->CreateTextureView({srcTex}, srcView));
        RHI_EXPECT_OK(dev->CreateTextureView({outTex}, outView));

        const uint32_t whitePx[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
        UploadTextureDesc utd{};
        utd.texture = srcTex;
        utd.data = whitePx;
        utd.dataSize = sizeof(whitePx);
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadTexture(utd));

        Handle<Buffer> tintBufA, tintBufB, rbOnePx;
        RHI_EXPECT_OK(dev->CreateBuffer({16, BufferUsage::Storage | BufferUsage::CopyDst,
                                         MemoryType::GpuOnly}, tintBufA));
        RHI_EXPECT_OK(dev->CreateBuffer({16, BufferUsage::Storage | BufferUsage::CopyDst,
                                         MemoryType::GpuOnly}, tintBufB));
        RHI_EXPECT_OK(dev->CreateBuffer({64, BufferUsage::CopyDst, MemoryType::Readback}, rbOnePx));

        const float tintA[4] = {0.5f, 1.0f, 0.25f, 1.0f};
        const float tintB[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {tintBufA, 0, sizeof(tintA)},
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(tintA), sizeof(tintA))));
        RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
            {tintBufB, 0, sizeof(tintB)},
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(tintB), sizeof(tintB))));

        Handle<Sampler> clampSamp, customBorderSamp;
        SamplerDesc sdClamp{};
        sdClamp.addressU = AddressMode::ClampToEdge;
        sdClamp.addressV = AddressMode::ClampToEdge;
        RHI_EXPECT_OK(dev->CreateSampler(sdClamp, clampSamp));

        if (caps.customBorderColor) {
            SamplerDesc sdCustom{};
            sdCustom.addressU = AddressMode::ClampToBorder;
            sdCustom.addressV = AddressMode::ClampToBorder;
            sdCustom.border = BorderColor::Custom;
            sdCustom.customBorderColor = {0.25f, 0.5f, 0.75f, 1.0f};
            RHI_EXPECT_OK(dev->CreateSampler(sdCustom, customBorderSamp));
        }

        BindlessIndex texIdx{}, unwrittenTexIdx{}, imgIdx{}, sampClampIdx{}, sampCustomIdx{}, bufAIdx{}, bufBIdx{};
        RHI_EXPECT_OK(heap->Allocate(BindlessType::SampledTexture, &texIdx));
        RHI_EXPECT_OK(heap->Allocate(BindlessType::SampledTexture, &unwrittenTexIdx));
        RHI_EXPECT_OK(heap->Allocate(BindlessType::StorageTexture, &imgIdx));
        RHI_EXPECT_OK(heap->Allocate(BindlessType::Sampler, &sampClampIdx));
        if (customBorderSamp.IsValid()) {
            RHI_EXPECT_OK(heap->Allocate(BindlessType::Sampler, &sampCustomIdx));
        }
        RHI_EXPECT_OK(heap->Allocate(BindlessType::Buffer, &bufAIdx));
        RHI_EXPECT_OK(heap->Allocate(BindlessType::Buffer, &bufBIdx));

        RHI_EXPECT_OK(heap->WriteTexture(texIdx, srcView));
        RHI_EXPECT_OK(heap->WriteStorageTexture(imgIdx, outView));
        RHI_EXPECT_OK(heap->WriteSampler(sampClampIdx, clampSamp));
        if (customBorderSamp.IsValid()) {
            RHI_EXPECT_OK(heap->WriteSampler(sampCustomIdx, customBorderSamp));
        }
        RHI_EXPECT_OK(heap->WriteBuffer(bufAIdx, tintBufA, 0, 16));
        RHI_EXPECT_OK(heap->WriteBuffer(bufBIdx, tintBufB, 0, 16));

        struct BindlessPush {
            uint32_t texSlot;
            uint32_t imgSlot;
            uint32_t sampSlot;
            uint32_t bufSlot;
            float u;
            float v;
        };

        auto runBindlessDispatch = [&](const BindlessPush& pc, bool flushUploads) {
            RHI_EXPECT_OK(cl->Reset());
            RHI_EXPECT_OK(cl->Begin());
            if (flushUploads) {
                RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));
            }
            cl->SetPipeline(bindlessPso);
            cl->SetBindlessHeap(0, 0, heapH);
            cl->SetPushConstants(
                0, std::span<const std::byte>(reinterpret_cast<const std::byte*>(&pc), sizeof(pc)));
            cl->Dispatch(1, 1, 1);
            ReadbackTicket tk{};
            RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
                *cl, {rbOnePx, outTex, 0, 0, TextureAspect::All, {1, 1, 1}, 0, 0}, &tk));
            RHI_EXPECT_OK(cl->End());
            SubmissionToken subTok{};
            std::array<CommandList*, 1> lists{cl};
            RHI_EXPECT_OK(gfx->Submit({lists}, &subTok));
            RHI_EXPECT_OK(dev->GetReadbackManager()->Register(subTok, tk));
            std::array<std::byte, 4> outBytes{};
            RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(tk, outBytes, 5000000000ull));
            return std::pair<SubmissionToken, std::array<uint8_t, 4>>{
                subTok,
                {static_cast<uint8_t>(outBytes[0]), static_cast<uint8_t>(outBytes[1]),
                 static_cast<uint8_t>(outBytes[2]), static_cast<uint8_t>(outBytes[3])},
            };
        };

        // Pass A: 正常 Bindless 采样白纹理 * tintA(0.5, 1.0, 0.25, 1.0) -> (127/128, 255, 63/64, 255)
        auto [tokA, pxA] = runBindlessDispatch(
            {texIdx.slot, imgIdx.slot, sampClampIdx.slot, bufAIdx.slot, 0.5f, 0.5f}, true);
        RHI_EXPECT(pxA[0] >= 126 && pxA[0] <= 129);
        RHI_EXPECT_EQ(pxA[1], 255u);
        RHI_EXPECT(pxA[2] >= 62 && pxA[2] <= 65);
        RHI_EXPECT_EQ(pxA[3], 255u);

        // Pass B: CustomBorderColor 越界 UV (-1.5, 2.5) -> 精确返回自定义边界色 (0.25, 0.5, 0.75, 1.0)
        if (customBorderSamp.IsValid()) {
            auto [tokB, pxB] = runBindlessDispatch(
                {texIdx.slot, imgIdx.slot, sampCustomIdx.slot, bufBIdx.slot, -1.5f, 2.5f}, false);
            RHI_EXPECT(pxB[0] >= 62 && pxB[0] <= 65);
            RHI_EXPECT(pxB[1] >= 126 && pxB[1] <= 129);
            RHI_EXPECT(pxB[2] >= 190 && pxB[2] <= 193);
            RHI_EXPECT_EQ(pxB[3], 255u);
            (void)tokB;
        }

        // Pass C: PartiallyBound + nullDescriptor 未写入槽位安全读取为全 0
        if (caps.bindlessPartiallyBound) {
            auto [tokC, pxC] = runBindlessDispatch(
                {unwrittenTexIdx.slot, imgIdx.slot, sampClampIdx.slot, bufBIdx.slot, 0.5f, 0.5f},
                false);
            RHI_EXPECT_EQ(pxC[0], 0u);
            RHI_EXPECT_EQ(pxC[1], 0u);
            RHI_EXPECT_EQ(pxC[2], 0u);
            RHI_EXPECT_EQ(pxC[3], 0u);
            (void)tokC;
        }

        // 契约顺序校验：slot==0 -> InvalidHandle (Q-100)；释放后代际失效 -> StaleHandle；水位完成后复用槽位且代际递增
        BindlessIndex zeroIdx{};
        zeroIdx.slot = 0;
        zeroIdx.heapId = 999999u;
        RHI_EXPECT_ERR(heap->Free(zeroIdx, {}), ErrorCode::InvalidHandle);

        std::array<SubmissionToken, 1> tokASpan{tokA};
        RHI_EXPECT_OK(heap->Free(texIdx, tokASpan));
        RHI_EXPECT_ERR(heap->Free(texIdx, tokASpan), ErrorCode::StaleHandle);
        RHI_EXPECT_ERR(heap->WriteTexture(texIdx, srcView), ErrorCode::StaleHandle);

        BindlessIndex reused{};
        // Allocate 入口自动调用 ReclaimPending，由于 tokA 已完成，立即以递增 generation 复用 texIdx.slot (LIFO)
        RHI_EXPECT_OK(heap->Allocate(BindlessType::SampledTexture, &reused));
        RHI_EXPECT_EQ(reused.slot, texIdx.slot);
        RHI_EXPECT(reused.generation > texIdx.generation);

        ExpectNoVulkanValidationErrors(*dev, "Bindless_CustomBorder_NullDescriptor");
    }

    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

static void TestVulkanMeshAndTaskShaders() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableDebugLayer = true;
    dd.appName = "RHI_Vulkan_MeshTask";
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    if (!dev->GetCaps().meshShader || !dev->GetCaps().taskShader) {
        std::cout << "[Vulkan] Mesh/Task shaders unsupported on adapter, skipping.\n";
        RHI_EXPECT_OK(dev->Shutdown());
        return;
    }

    Handle<Shader> ts, ms, fs;
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Task, ShaderLanguage::SPIRV,
                                     SpvBytes(kTaskShaderSpv), "main"}, ts));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Mesh, ShaderLanguage::SPIRV,
                                     SpvBytes(kMeshShaderSpv), "main"}, ms));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Fragment, ShaderLanguage::SPIRV,
                                     SpvBytes(kFlatColorFragSpv), "main"}, fs));

    // 验证 SPIR-V 1.6 OpExecutionModeId(LocalSizeId) 反射
    RHI_EXPECT_EQ(dev->GetReflection(ts)->workgroupSize[0], 1u);
    RHI_EXPECT_EQ(dev->GetReflection(ts)->pushConstantSize, 16u);
    RHI_EXPECT_EQ(dev->GetReflection(ms)->workgroupSize[0], 1u);

    PipelineLayoutDesc pld{};
    pld.pushConstantSize = 16;
    Handle<PipelineLayout> layout;
    RHI_EXPECT_OK(dev->CreatePipelineLayout(pld, layout));

    std::array<Format, 1> fmts{Format::RGBA8Unorm};
    PipelineDesc pd{};
    pd.type = PipelineType::Mesh;
    pd.taskShader = ts;
    pd.meshShader = ms;
    pd.fragmentShader = fs;
    pd.layout = layout;
    pd.rasterizer.cullMode = CullMode::None;
    pd.renderTargetFormats = fmts;
    Handle<Pipeline> meshPso;
    RHI_EXPECT_OK(dev->CreatePipeline(pd, meshPso));

    Handle<Texture> rt;
    RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::RGBA8Unorm, {64, 64, 1},
                                      1, 1, 1, MemoryType::GpuOnly,
                                      TextureUsage::ColorAttachment | TextureUsage::CopySrc}, rt));
    Handle<TextureView> rtv;
    RHI_EXPECT_OK(dev->CreateTextureView({rt}, rtv));
    Handle<Buffer> rb, indirectBuf;
    RHI_EXPECT_OK(dev->CreateBuffer({64 * 64 * 4, BufferUsage::CopyDst, MemoryType::Readback}, rb));
    RHI_EXPECT_OK(dev->CreateBuffer({16, BufferUsage::Indirect | BufferUsage::CopyDst,
                                     MemoryType::GpuOnly}, indirectBuf));
    const uint32_t meshIndirectArgs[3] = {1u, 1u, 1u};
    RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
        {indirectBuf, 0, sizeof(meshIndirectArgs)},
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(meshIndirectArgs),
                                   sizeof(meshIndirectArgs))));

    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);
    Queue* gfx = dev->GetQueue(QueueType::Graphics);

    // 1. 直接 DispatchMesh(1, 1, 1)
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
    cl->SetPipeline(meshPso);
    const float orange[4] = {1.0f, 0.5f, 0.0f, 1.0f};
    cl->SetPushConstants(
        0, std::span<const std::byte>(reinterpret_cast<const std::byte*>(orange), sizeof(orange)));
    cl->DispatchMesh(1, 1, 1);
    cl->EndRenderPass();

    ReadbackTicket tk1{};
    RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
        *cl, {rb, rt, 0, 0, TextureAspect::All, {64, 64, 1}, 0, 0}, &tk1));
    RHI_EXPECT_OK(cl->End());

    SubmissionToken tok1{};
    std::array<CommandList*, 1> lists{cl};
    RHI_EXPECT_OK(gfx->Submit({lists}, &tok1));
    RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok1, tk1));
    std::vector<std::byte> px(static_cast<size_t>(tk1.size));
    RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(tk1, px, 5000000000ull));

    size_t cIdx = (32 * 64 + 32) * 4;
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[0]), 0u);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[cIdx + 0]), 255u);
    RHI_EXPECT(static_cast<uint8_t>(px[cIdx + 1]) >= 126 && static_cast<uint8_t>(px[cIdx + 1]) <= 129);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[cIdx + 2]), 0u);
    RHI_EXPECT_EQ(static_cast<uint8_t>(px[cIdx + 3]), 255u);

    // 2. DispatchMeshIndirect
    if (dev->GetCaps().meshShaderIndirect) {
        RHI_EXPECT_OK(cl->Reset());
        RHI_EXPECT_OK(cl->Begin());
        cl->BeginRenderPass({cas});
        cl->SetPipeline(meshPso);
        const float skyBlue[4] = {0.0f, 0.5f, 1.0f, 1.0f};
        cl->SetPushConstants(
            0, std::span<const std::byte>(reinterpret_cast<const std::byte*>(skyBlue), sizeof(skyBlue)));
        cl->DispatchMeshIndirect(indirectBuf, 0);
        cl->EndRenderPass();

        ReadbackTicket tk2{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *cl, {rb, rt, 0, 0, TextureAspect::All, {64, 64, 1}, 0, 0}, &tk2));
        RHI_EXPECT_OK(cl->End());

        SubmissionToken tok2{};
        RHI_EXPECT_OK(gfx->Submit({lists}, &tok2));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok2, tk2));
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(tk2, px, 5000000000ull));

        RHI_EXPECT_EQ(static_cast<uint8_t>(px[cIdx + 0]), 0u);
        RHI_EXPECT(static_cast<uint8_t>(px[cIdx + 1]) >= 126 &&
                   static_cast<uint8_t>(px[cIdx + 1]) <= 129);
        RHI_EXPECT_EQ(static_cast<uint8_t>(px[cIdx + 2]), 255u);
    }

    ExpectNoVulkanValidationErrors(*dev, "MeshAndTaskShaders");
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

static void TestVulkanRayTracingPipelineAndRayQuery() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableDebugLayer = true;
    dd.appName = "RHI_Vulkan_RayTracing";
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    const auto& caps = dev->GetCaps();
    if (!caps.rayTracing && !caps.rayQuery) {
        std::cout << "[Vulkan] Ray tracing / RayQuery unsupported on adapter, skipping.\n";
        RHI_EXPECT_OK(dev->Shutdown());
        return;
    }

    Queue* gfx = dev->GetQueue(QueueType::Graphics);
    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);
    std::array<CommandList*, 1> lists{cl};

    // 1. 上传 BLAS 三角形顶点并构建 BLAS (allowUpdate + allowCompaction)
    const float rtTri[9] = {
        -0.7f, -0.7f, 0.0f,
         0.7f, -0.7f, 0.0f,
         0.0f,  0.7f, 0.0f,
    };
    Handle<Buffer> blasVb;
    RHI_EXPECT_OK(dev->CreateBuffer(
        {sizeof(rtTri), BufferUsage::AccelerationStructureInput | BufferUsage::CopyDst,
         MemoryType::GpuOnly},
        blasVb));
    RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
        {blasVb, 0, sizeof(rtTri)},
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(rtTri), sizeof(rtTri))));

    GeometryDesc geom{};
    geom.kind = GeometryDesc::Kind::Triangles;
    geom.triangles.vertexBuffer = blasVb;
    geom.triangles.vertexCount = 3;
    geom.triangles.vertexStride = 12;
    geom.triangles.opaque = true;
    std::array<GeometryDesc, 1> geoms{geom};

    AccelerationStructureDesc blasDesc{};
    blasDesc.type = AccelerationStructureType::BottomLevel;
    blasDesc.geometries = geoms;
    blasDesc.allowUpdate = caps.rayTracingUpdate;
    blasDesc.allowCompaction = caps.rayTracingCompaction;

    AccelerationStructureBuildSizes blasSizes{};
    RHI_EXPECT_OK(dev->GetAccelerationStructureBuildSizes(
        blasDesc, AccelerationStructureBuildFlags::PreferFastTrace, &blasSizes));
    RHI_EXPECT(blasSizes.resultBytes > 0 && blasSizes.buildScratchBytes > 0);

    Handle<AccelerationStructure> blasH;
    RHI_EXPECT_OK(dev->CreateAccelerationStructure(blasDesc, blasH));
    RHI_EXPECT(dev->GetAccelerationStructure(blasH)->GetDeviceAddress() != 0);

    RHI_EXPECT_OK(cl->Begin());
    RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));
    AccelerationStructureBuildDesc blasBuild{};
    blasBuild.dst = blasH;
    blasBuild.mode = AccelerationStructureBuildMode::Build;
    blasBuild.flags = AccelerationStructureBuildFlags::PreferFastTrace;
    blasBuild.geometries = geoms;
    cl->BuildAccelerationStructure(blasBuild);
    RHI_EXPECT_OK(cl->End());

    SubmissionToken blasTok{};
    RHI_EXPECT_OK(gfx->Submit({lists}, &blasTok));
    RHI_EXPECT_OK(dev->WaitForToken(blasTok, 5000000000ull));

    // 2. BLAS 压缩查询与 Compact 拷贝
    Handle<AccelerationStructure> activeBlasH = blasH;
    if (caps.rayTracingCompaction) {
        uint64_t compactedBytes = 0;
        RHI_EXPECT_OK(dev->GetAccelerationStructureCompactedSize(blasH, &compactedBytes));
        RHI_EXPECT(compactedBytes > 0);
        std::cout << "[Vulkan] BLAS original=" << blasSizes.resultBytes
                  << "B, compacted=" << compactedBytes << "B\n";

        AccelerationStructureDesc compactDesc{};
        compactDesc.type = AccelerationStructureType::BottomLevel;
        compactDesc.compactSource = blasH;
        compactDesc.explicitSize = compactedBytes;
        Handle<AccelerationStructure> compactBlasH;
        RHI_EXPECT_OK(dev->CreateAccelerationStructure(compactDesc, compactBlasH));

        RHI_EXPECT_OK(cl->Reset());
        RHI_EXPECT_OK(cl->Begin());
        cl->CopyAccelerationStructure(compactBlasH, blasH, AccelerationStructureCopyMode::Compact);
        RHI_EXPECT_OK(cl->End());
        SubmissionToken compTok{};
        RHI_EXPECT_OK(gfx->Submit({lists}, &compTok));
        RHI_EXPECT_OK(dev->WaitForToken(compTok, 5000000000ull));
        activeBlasH = compactBlasH;
    }

    // 3. 构建并在线 Update 64B 实例 TLAS
    AccelerationStructureInstance inst{};
    inst.transform[0][0] = 1.0f;
    inst.transform[1][1] = 1.0f;
    inst.transform[2][2] = 1.0f;
    inst.instanceCustomIndexAndMask = (0xFFu << 24u) | 0u;
    inst.sbtRecordOffsetAndFlags =
        (static_cast<uint32_t>(AccelerationStructureInstanceFlags::TriangleCullDisable) << 24u) | 0u;
    inst.accelerationStructureAddress = dev->GetAccelerationStructure(activeBlasH)->GetDeviceAddress();

    Handle<Buffer> instBuf;
    RHI_EXPECT_OK(dev->CreateBuffer(
        {sizeof(inst), BufferUsage::AccelerationStructureInput | BufferUsage::CopyDst,
         MemoryType::GpuOnly},
        instBuf));
    RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
        {instBuf, 0, sizeof(inst)},
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(&inst), sizeof(inst))));

    AccelerationStructureDesc tlasDesc{};
    tlasDesc.type = AccelerationStructureType::TopLevel;
    tlasDesc.maxInstanceCount = 1;
    tlasDesc.allowUpdate = caps.rayTracingUpdate;
    Handle<AccelerationStructure> tlasH;
    RHI_EXPECT_OK(dev->CreateAccelerationStructure(tlasDesc, tlasH));

    RHI_EXPECT_OK(cl->Reset());
    RHI_EXPECT_OK(cl->Begin());
    RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));
    AccelerationStructureBuildDesc tlasBuild{};
    tlasBuild.dst = tlasH;
    tlasBuild.mode = AccelerationStructureBuildMode::Build;
    tlasBuild.instanceBuffer = instBuf;
    tlasBuild.instanceCount = 1;
    cl->BuildAccelerationStructure(tlasBuild);
    if (caps.rayTracingUpdate) {
        AccelerationStructureBuildDesc tlasUpdate{};
        tlasUpdate.dst = tlasH;
        tlasUpdate.mode = AccelerationStructureBuildMode::Update;
        cl->BuildAccelerationStructure(tlasUpdate);  // 空实例缓冲沿用首次 Build 参数 (Q-69)
    }
    RHI_EXPECT_OK(cl->End());
    SubmissionToken tlasTok{};
    RHI_EXPECT_OK(gfx->Submit({lists}, &tlasTok));
    RHI_EXPECT_OK(dev->WaitForToken(tlasTok, 5000000000ull));

    // 创建共享输出 StorageTexture (32x32 RGBA8Unorm) 与 BindingSet
    Handle<Texture> outImg;
    RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::RGBA8Unorm, {32, 32, 1},
                                      1, 1, 1, MemoryType::GpuOnly,
                                      TextureUsage::Storage | TextureUsage::CopySrc}, outImg));
    Handle<TextureView> outImgView;
    RHI_EXPECT_OK(dev->CreateTextureView({outImg}, outImgView));
    Handle<Buffer> rbBuf;
    RHI_EXPECT_OK(dev->CreateBuffer({32 * 32 * 4, BufferUsage::CopyDst, MemoryType::Readback}, rbBuf));

    ShaderStageFlags rtAndCsStages =
        (caps.rayQuery ? ShaderStageFlags::Compute : ShaderStageFlags::None) |
        (caps.rayTracing ? ShaderStageFlags::RayGen : ShaderStageFlags::None);
    std::array<BindingLayoutItem, 2> rtItems{{
        {0, BindingType::AccelerationStructure, 1, rtAndCsStages},
        {1, BindingType::StorageTexture, 1, rtAndCsStages},
    }};
    Handle<BindingLayout> rtBindLayout;
    RHI_EXPECT_OK(dev->CreateBindingLayout({rtItems}, rtBindLayout));

    std::array<Handle<BindingLayout>, 1> rtSetLayouts{rtBindLayout};
    Handle<PipelineLayout> rtPipeLayout;
    RHI_EXPECT_OK(dev->CreatePipelineLayout({rtSetLayouts}, rtPipeLayout));

    BindingItem itemAs{};
    itemAs.binding = 0;
    itemAs.accelerationStructure = tlasH;
    BindingItem itemImg{};
    itemImg.binding = 1;
    itemImg.textureView = outImgView;
    std::array<BindingItem, 2> bsItems{itemAs, itemImg};
    Handle<BindingSet> rtBindingSet;
    RHI_EXPECT_OK(dev->CreateBindingSet({rtBindLayout, bsItems}, rtBindingSet));

    // 4. RayTracingPipeline + SBT (含 shaderRecordEXT localData 与 UpdateLocalData) + DispatchRays(/Indirect)
    if (caps.rayTracing) {
        Handle<Shader> rgenS, rmissS, rchitS;
        RHI_EXPECT_OK(dev->CreateShader({ShaderStage::RayGen, ShaderLanguage::SPIRV,
                                         SpvBytes(kRayGenSpv), "main"}, rgenS));
        RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Miss, ShaderLanguage::SPIRV,
                                         SpvBytes(kRayMissSpv), "main"}, rmissS));
        RHI_EXPECT_OK(dev->CreateShader({ShaderStage::ClosestHit, ShaderLanguage::SPIRV,
                                         SpvBytes(kRayChitSpv), "main"}, rchitS));

        std::array<ShaderGroupDesc, 3> groups{{
            {ShaderStage::RayGen, rgenS, {}, {}, {}},
            {ShaderStage::Miss, rmissS, {}, {}, {}},
            {ShaderStage::ClosestHit, {}, rchitS, {}, {}},
        }};
        RayTracingPipelineDesc rtpd{};
        rtpd.layout = rtPipeLayout;
        rtpd.groups = groups;
        rtpd.maxRecursionDepth = 1;
        rtpd.maxPayloadSize = 16;
        rtpd.maxAttributeSize = 8;
        Handle<RayTracingPipeline> rtPso;
        RHI_EXPECT_OK(dev->CreateRayTracingPipeline(rtpd, rtPso));

        ShaderBindingTableDesc sbtd{};
        sbtd.pipeline = rtPso;
        sbtd.rayGenRecords = 1;
        sbtd.missRecords = 1;
        sbtd.hitRecords = 1;
        sbtd.maxLocalDataSize = 16;
        sbtd.allowLocalDataUpdate = true;
        Handle<ShaderBindingTable> sbtH;
        RHI_EXPECT_OK(dev->CreateShaderBindingTable(sbtd, sbtH));
        ShaderBindingTable* sbt = dev->GetShaderBindingTable(sbtH);

        const float missCol[4] = {0.1f, 0.2f, 0.3f, 1.0f};
        const float hitCol1[4] = {1.0f, 0.0f, 0.5f, 1.0f};
        RHI_EXPECT_OK(sbt->WriteRecord({SbtRegion::RayGen, 0, 0, {}}));
        RHI_EXPECT_OK(sbt->WriteRecord(
            {SbtRegion::Miss, 0, 1,
             std::span<const std::byte>(reinterpret_cast<const std::byte*>(missCol), sizeof(missCol))}));
        RHI_EXPECT_OK(sbt->WriteRecord(
            {SbtRegion::Hit, 0, 2,
             std::span<const std::byte>(reinterpret_cast<const std::byte*>(hitCol1), sizeof(hitCol1))}));
        RHI_EXPECT_OK(sbt->Build());
        RHI_EXPECT(sbt->IsBuilt());

        // SBT 内部缓冲禁止外部直接 Destroy (Q-91)
        RHI_EXPECT_ERR(dev->Destroy(sbt->GetBuffer()), ErrorCode::ValidationFailed);

        // Pass 1: DispatchRays(32x32x1)
        RHI_EXPECT_OK(cl->Reset());
        RHI_EXPECT_OK(cl->Begin());
        cl->SetRayTracingPipeline(rtPso);
        cl->SetBindingSet(0, rtBindingSet);
        DispatchRaysDesc drd{};
        drd.sbt = sbtH;
        drd.width = 32;
        drd.height = 32;
        drd.depth = 1;
        cl->DispatchRays(drd);
        ReadbackTicket rtTk1{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *cl, {rbBuf, outImg, 0, 0, TextureAspect::All, {32, 32, 1}, 0, 0}, &rtTk1));
        RHI_EXPECT_OK(cl->End());

        SubmissionToken rtTok1{};
        RHI_EXPECT_OK(gfx->Submit({lists}, &rtTok1));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(rtTok1, rtTk1));
        std::vector<std::byte> px(static_cast<size_t>(rtTk1.size));
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(rtTk1, px, 5000000000ull));

        size_t hitIdx = (16 * 32 + 16) * 4;
        RHI_EXPECT_EQ(static_cast<uint8_t>(px[hitIdx + 0]), 255u);
        RHI_EXPECT_EQ(static_cast<uint8_t>(px[hitIdx + 1]), 0u);
        RHI_EXPECT(static_cast<uint8_t>(px[hitIdx + 2]) >= 126 &&
                   static_cast<uint8_t>(px[hitIdx + 2]) <= 129);
        RHI_EXPECT(static_cast<uint8_t>(px[0]) >= 24 && static_cast<uint8_t>(px[0]) <= 27);
        RHI_EXPECT(static_cast<uint8_t>(px[1]) >= 50 && static_cast<uint8_t>(px[1]) <= 52);

        // Pass 2: UpdateLocalData + DispatchRaysIndirect
        const float hitCol2[4] = {0.0f, 1.0f, 0.25f, 1.0f};
        RHI_EXPECT_OK(sbt->UpdateLocalData(
            SbtRegion::Hit, 0,
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(hitCol2), sizeof(hitCol2)),
            rtTok1));

        if (caps.rayTracingIndirect) {
            Handle<Buffer> rtIndBuf;
            RHI_EXPECT_OK(dev->CreateBuffer(
                {16, BufferUsage::Indirect | BufferUsage::Storage | BufferUsage::CopyDst,
                 MemoryType::GpuOnly},
                rtIndBuf));
            const uint32_t rtArgs[3] = {32u, 32u, 1u};
            RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer(
                {rtIndBuf, 0, sizeof(rtArgs)},
                std::span<const std::byte>(reinterpret_cast<const std::byte*>(rtArgs), sizeof(rtArgs))));

            RHI_EXPECT_OK(cl->Reset());
            RHI_EXPECT_OK(cl->Begin());
            RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));
            cl->SetRayTracingPipeline(rtPso);
            cl->SetBindingSet(0, rtBindingSet);
            DispatchRaysIndirectDesc drid{};
            drid.sbt = sbtH;
            drid.args = rtIndBuf;
            drid.argsOffset = 0;
            cl->DispatchRaysIndirect(drid);
            ReadbackTicket rtTk2{};
            RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
                *cl, {rbBuf, outImg, 0, 0, TextureAspect::All, {32, 32, 1}, 0, 0}, &rtTk2));
            RHI_EXPECT_OK(cl->End());

            SubmissionToken rtTok2{};
            RHI_EXPECT_OK(gfx->Submit({lists}, &rtTok2));
            RHI_EXPECT_OK(dev->GetReadbackManager()->Register(rtTok2, rtTk2));
            RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(rtTk2, px, 5000000000ull));

            RHI_EXPECT_EQ(static_cast<uint8_t>(px[hitIdx + 0]), 0u);
            RHI_EXPECT_EQ(static_cast<uint8_t>(px[hitIdx + 1]), 255u);
            RHI_EXPECT(static_cast<uint8_t>(px[hitIdx + 2]) >= 62 &&
                       static_cast<uint8_t>(px[hitIdx + 2]) <= 65);
        }
    }

    // 5. RayQuery Compute 着色器对同一压缩 BLAS + TLAS 求交验证
    if (caps.rayQuery) {
        Handle<Shader> rqCs;
        RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Compute, ShaderLanguage::SPIRV,
                                         SpvBytes(kRayQueryCompSpv), "main"}, rqCs));
        PipelineDesc rqPd{};
        rqPd.type = PipelineType::Compute;
        rqPd.computeShader = rqCs;
        rqPd.layout = rtPipeLayout;
        Handle<Pipeline> rqPso;
        RHI_EXPECT_OK(dev->CreatePipeline(rqPd, rqPso));

        RHI_EXPECT_OK(cl->Reset());
        RHI_EXPECT_OK(cl->Begin());
        cl->SetPipeline(rqPso);
        cl->SetBindingSet(0, rtBindingSet);
        cl->Dispatch(8, 8, 1);
        ReadbackTicket rqTk{};
        RHI_EXPECT_OK(dev->GetReadbackManager()->Enqueue(
            *cl, {rbBuf, outImg, 0, 0, TextureAspect::All, {32, 32, 1}, 0, 0}, &rqTk));
        RHI_EXPECT_OK(cl->End());

        SubmissionToken rqTok{};
        RHI_EXPECT_OK(gfx->Submit({lists}, &rqTok));
        RHI_EXPECT_OK(dev->GetReadbackManager()->Register(rqTok, rqTk));
        std::vector<std::byte> px(static_cast<size_t>(rqTk.size));
        RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(rqTk, px, 5000000000ull));

        size_t hitIdx = (16 * 32 + 16) * 4;
        // 命中中心像素 -> 青色 (0, 255, 255, 255)；未命中左上角 -> 紫黑色 (51, 0, 51, 255)
        RHI_EXPECT_EQ(static_cast<uint8_t>(px[hitIdx + 0]), 0u);
        RHI_EXPECT_EQ(static_cast<uint8_t>(px[hitIdx + 1]), 255u);
        RHI_EXPECT_EQ(static_cast<uint8_t>(px[hitIdx + 2]), 255u);
        RHI_EXPECT(static_cast<uint8_t>(px[0]) >= 50 && static_cast<uint8_t>(px[0]) <= 52);
        RHI_EXPECT_EQ(static_cast<uint8_t>(px[1]), 0u);
    }

    ExpectNoVulkanValidationErrors(*dev, "RayTracingPipelineAndRayQuery");
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());
}

int main() {
    TestVulkanBackendEndToEnd();
    TestVulkanWsiExtensionsAndSkeleton();
    TestVulkanTriangleRasterization();
    TestVulkanHighEndCoreAndBindless();
    TestVulkanMeshAndTaskShaders();
    TestVulkanRayTracingPipelineAndRayQuery();
    return rhi_test::Summary("Vulkan_Backend_Lavapipe");
}
