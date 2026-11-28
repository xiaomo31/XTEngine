#include "rhi/core/rhi.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/platform/null_swapchain.h"
#include "../renderer/minimal_renderer.h"
#include "test_framework.h"

#include <array>
#include <cstring>
#include <thread>

using namespace rhi;

static void TestMinimalDrawLoopAndFallback_M2_T07() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.enableStats = true;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    Handle<SwapChain> sch;
    platform::NullSwapChainCreateDesc scd{};
    scd.width = 640;
    scd.height = 480;
    scd.imageCount = 2;
    RHI_EXPECT_OK(platform::CreateNullSwapChain(*dev, scd, sch));

    {
        renderer::MinimalRenderer mr(*dev, sch);
        RHI_EXPECT_OK(mr.Initialize());
        RHI_EXPECT(mr.UsedComputePath());
        for (uint64_t f = 0; f < 4; ++f) {
            RHI_EXPECT_OK(mr.RenderFrame(f));
        }
        StatsSnapshot st = dev->GetStats();
        RHI_EXPECT(st.enabled);
        RHI_EXPECT(st.frame.drawCalls >= 4);
        RHI_EXPECT(st.frame.uploadFlushes >= 1);
        mr.ShutdownResources();
    }
    RHI_EXPECT_OK(dev->WaitIdle());
    RHI_EXPECT_OK(dev->Shutdown());

    // T-07: computeShader=false 时回退到 Fragment 路径
    Caps noCompute = null_backend::MakeDefaultNullCaps();
    noCompute.computeShader = false;
    noCompute.maxComputeWorkgroupSize[0] = 0;
    noCompute.maxComputeWorkgroupSize[1] = 0;
    noCompute.maxComputeWorkgroupSize[2] = 0;
    null_backend::SetNullCapsOverride(noCompute);
    {
        std::unique_ptr<Device> dev2;
        RHI_EXPECT_OK(CreateDevice(dd, dev2));
        Handle<SwapChain> sch2;
        RHI_EXPECT_OK(platform::CreateNullSwapChain(*dev2, scd, sch2));
        renderer::MinimalRenderer mr(*dev2, sch2);
        RHI_EXPECT_OK(mr.Initialize());
        RHI_EXPECT(!mr.UsedComputePath());
        RHI_EXPECT_OK(mr.RenderFrame(0));
        mr.ShutdownResources();
        RHI_EXPECT_OK(dev2->Shutdown());
    }
    null_backend::SetNullCapsOverride(std::nullopt);
}

static void TestPerQueueWatermarkAndDelayedDestroy_T06_T19() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    std::array<QueueType, 2> queues{QueueType::Graphics, QueueType::Compute};
    dd.requestedQueues = queues;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    null_backend::SetAutoCompleteSubmissions(*dev, false);
    Queue* gfx = dev->GetQueue(QueueType::Graphics);
    Queue* cmp = dev->GetQueue(QueueType::Compute);
    RHI_EXPECT(gfx != nullptr && cmp != nullptr);

    // 各自提交一次（形成不同队列时间线水位）
    SubmissionToken tg{}, tc{};
    RHI_EXPECT_OK(gfx->Submit({}, &tg));
    RHI_EXPECT_OK(cmp->Submit({}, &tc));
    RHI_EXPECT_OK(cmp->Submit({}, &tc));  // Compute 领先到 2

    Handle<Buffer> buf;
    BufferDesc bd{256, BufferUsage::Storage, MemoryType::GpuOnly};
    RHI_EXPECT_OK(dev->CreateBuffer(bd, buf));
    RHI_EXPECT_OK(dev->Destroy(buf));
    RHI_EXPECT(null_backend::GetPendingDeleteCount(*dev) >= 1);

    // 仅 Graphics 完成，Compute 滞后 -> 不得回收（C-27 / T-19）
    null_backend::AdvanceQueueCompleted(*dev, QueueType::Graphics, tg.value);
    dev->CollectGarbage();
    RHI_EXPECT(null_backend::GetPendingDeleteCount(*dev) >= 1);

    // Compute 只完成到 1（目标 2）-> 仍不得回收
    null_backend::AdvanceQueueCompleted(*dev, QueueType::Compute, 1);
    dev->CollectGarbage();
    RHI_EXPECT(null_backend::GetPendingDeleteCount(*dev) >= 1);

    // Compute 追上 2 -> 立即回收
    null_backend::AdvanceQueueCompleted(*dev, QueueType::Compute, tc.value);
    dev->CollectGarbage();
    RHI_EXPECT_EQ(null_backend::GetPendingDeleteCount(*dev), 0u);

    RHI_EXPECT_OK(dev->Shutdown());
}

static void TestBarriersIrRollbackAndDynamicState_T04_T21_T32_T33() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    Handle<Buffer> buf;
    RHI_EXPECT_OK(dev->CreateBuffer({256, BufferUsage::CopyDst | BufferUsage::Storage}, buf));

    // T-33: 同状态连续写（CopyDst -> CopyDst）必须发射执行/内存/UAV 屏障
    Handle<CommandList> clAutoH, clManualH;
    RHI_EXPECT_OK(dev->CreateCommandList({QueueType::Graphics, AutomaticBarrierMode::Enabled}, clAutoH));
    RHI_EXPECT_OK(dev->CreateCommandList({QueueType::Graphics, AutomaticBarrierMode::Disabled}, clManualH));
    CommandList* clAuto = dev->GetCommandList(clAutoH);
    CommandList* clManual = dev->GetCommandList(clManualH);

    RHI_EXPECT_OK(clAuto->Begin());
    clAuto->ClearBuffer(buf, 0, 128, 0x11223344u);
    clAuto->ClearBuffer(buf, 0, 128, 0x55667788u);
    RHI_EXPECT_OK(clAuto->End());
    RHI_EXPECT_EQ(null_backend::GetRecordedIrCommandCount(*clAuto), 2u);

    // T-04 / C-15: 同一次 Submit 禁止混用自动与手动 CommandList
    RHI_EXPECT_OK(clManual->Begin());
    RHI_EXPECT_OK(clManual->End());
    std::array<CommandList*, 2> mixed{clAuto, clManual};
    RHI_EXPECT_ERR(dev->GetQueue(QueueType::Graphics)->Submit({mixed}), ErrorCode::ValidationFailed);

    // T-32: 注入提交期失败，校验全局状态表回滚，随后正常提交仍看到 Undefined -> CopyDst
    null_backend::InjectNextSubmitFailure(*dev, true);
    std::array<CommandList*, 1> single{clAuto};
    RHI_EXPECT_ERR(dev->GetQueue(QueueType::Graphics)->Submit({single}), ErrorCode::ValidationFailed);

    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({single}));
    auto barriers = null_backend::GetLastSubmitBarriers(*dev);
    RHI_EXPECT_EQ(barriers.size(), 2u);
    RHI_EXPECT_EQ(barriers[0].before, ResourceState::Undefined);
    RHI_EXPECT_EQ(barriers[0].after, ResourceState::CopyDst);
    RHI_EXPECT(barriers[1].isExecutionOrUavBarrier);  // 第二次 ClearBuffer 发射 WAW 屏障 (C-48)

    // T-21: 动态状态默认值与 Reset 复位
    RHI_EXPECT_OK(clAuto->Reset());
    auto ds = null_backend::GetCommandListDynamicState(*clAuto);
    RHI_EXPECT_EQ(ds.stencilRef, 0u);
    RHI_EXPECT_EQ(ds.blendConstants[0], 0.0f);
    RHI_EXPECT_OK(clAuto->Begin());
    clAuto->SetStencilReference(0xAB);
    std::array<float, 4> bc{1.0f, 0.5f, 0.25f, 1.0f};
    clAuto->SetBlendConstants(bc);
    ds = null_backend::GetCommandListDynamicState(*clAuto);
    RHI_EXPECT_EQ(ds.stencilRef, 0xABu);
    RHI_EXPECT_EQ(ds.blendConstants[1], 0.5f);
    RHI_EXPECT_OK(clAuto->Reset());
    ds = null_backend::GetCommandListDynamicState(*clAuto);
    RHI_EXPECT_EQ(ds.stencilRef, 0u);
    RHI_EXPECT_EQ(ds.blendConstants[1], 0.0f);

    RHI_EXPECT_OK(dev->Shutdown());
}

static void TestUploadReadbackMapBufferAndMultithread_T03_T05_T09_T36_T40() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    // T-40: MapBuffer 仅允许 Upload 缓冲，拒绝 GpuOnly/Readback 与重复映射
    Handle<Buffer> gpuBuf, upBuf, rbBuf;
    RHI_EXPECT_OK(dev->CreateBuffer({64, BufferUsage::CopyDst | BufferUsage::CopySrc, MemoryType::GpuOnly}, gpuBuf));
    RHI_EXPECT_OK(dev->CreateBuffer({64, BufferUsage::Vertex | BufferUsage::CopySrc, MemoryType::Upload}, upBuf));
    RHI_EXPECT_OK(dev->CreateBuffer({64, BufferUsage::CopyDst, MemoryType::Readback}, rbBuf));

    void* ptr = nullptr;
    RHI_EXPECT_ERR(dev->MapBuffer(gpuBuf, &ptr), ErrorCode::InvalidArgument);
    RHI_EXPECT_ERR(dev->MapBuffer(rbBuf, &ptr), ErrorCode::InvalidArgument);
    RHI_EXPECT_OK(dev->MapBuffer(upBuf, &ptr));
    RHI_EXPECT(ptr != nullptr);
    void* ptr2 = nullptr;
    RHI_EXPECT_ERR(dev->MapBuffer(upBuf, &ptr2), ErrorCode::AlreadyInUse);
    uint32_t magic = 0xCAFEBABEu;
    std::memcpy(ptr, &magic, 4);
    dev->UnmapBuffer(upBuf);

    // T-05 & T-09: UploadBuffer -> Flush -> CopyBuffer -> ReadbackTicket -> WaitFor
    std::array<uint32_t, 4> srcData{10, 20, 30, 40};
    std::span<const std::byte> srcSpan(reinterpret_cast<const std::byte*>(srcData.data()), sizeof(srcData));
    RHI_EXPECT_OK(dev->GetUploadManager()->UploadBuffer({gpuBuf, 0, sizeof(srcData)}, srcSpan));
    RHI_EXPECT_EQ(dev->GetUploadManager()->GetPendingBytes(), sizeof(srcData));

    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);
    RHI_EXPECT_OK(cl->Begin());
    RHI_EXPECT_OK(dev->GetUploadManager()->Flush(*cl));
    cl->CopyBuffer(rbBuf, 0, gpuBuf, 0, sizeof(srcData));
    RHI_EXPECT_OK(cl->End());

    null_backend::SetAutoCompleteSubmissions(*dev, false);
    SubmissionToken tok{};
    std::array<CommandList*, 1> lists{cl};
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({lists}, &tok));

    ReadbackTicket ticket{};
    ticket.stagingBuffer = rbBuf;
    ticket.bufferOffset = 0;
    ticket.size = sizeof(srcData);
    ticket.stagingSize = sizeof(srcData);
    RHI_EXPECT_OK(dev->GetReadbackManager()->Register(tok, ticket));

    std::array<std::byte, 16> outBytes{};
    RHI_EXPECT_ERR(dev->GetReadbackManager()->WaitFor(ticket, outBytes, 0), ErrorCode::NotReady);
    null_backend::AdvanceQueueCompleted(*dev, QueueType::Graphics, tok.value);
    RHI_EXPECT_OK(dev->GetReadbackManager()->WaitFor(ticket, outBytes, 0));
    uint32_t readVals[4]{};
    std::memcpy(readVals, outBytes.data(), sizeof(readVals));
    RHI_EXPECT_EQ(readVals[0], 10u);
    RHI_EXPECT_EQ(readVals[3], 40u);

    // T-36: 对齐负例（非 4 字节对齐的 UploadBuffer 被拒）
    std::array<std::byte, 3> unaligned{};
    RHI_EXPECT_ERR(dev->GetUploadManager()->UploadBuffer({gpuBuf, 0, 3}, unaligned),
                   ErrorCode::InvalidArgument);

    // T-03: 多线程并行录制独立 CommandList
    null_backend::SetAutoCompleteSubmissions(*dev, true);
    constexpr int kThreads = 4;
    std::vector<Handle<CommandList>> thLists(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        RHI_EXPECT_OK(dev->CreateCommandList({}, thLists[i]));
    }
    std::vector<std::thread> workers;
    for (int i = 0; i < kThreads; ++i) {
        workers.emplace_back([&, i]() {
            CommandList* c = dev->GetCommandList(thLists[i]);
            RHI_EXPECT_OK(c->Begin());
            c->ClearBuffer(gpuBuf, 0, 16, static_cast<uint32_t>(i + 1));
            RHI_EXPECT_OK(c->End());
        });
    }
    for (auto& t : workers) t.join();
    std::vector<CommandList*> rawLists;
    for (auto h : thLists) rawLists.push_back(dev->GetCommandList(h));
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({rawLists}));

    RHI_EXPECT_OK(dev->Shutdown());
}

int main() {
    TestMinimalDrawLoopAndFallback_M2_T07();
    TestPerQueueWatermarkAndDelayedDestroy_T06_T19();
    TestBarriersIrRollbackAndDynamicState_T04_T21_T32_T33();
    TestUploadReadbackMapBufferAndMultithread_T03_T05_T09_T36_T40();
    return rhi_test::Summary("M2_M3_Barriers_Transfer");
}
