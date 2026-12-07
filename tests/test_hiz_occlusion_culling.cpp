#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <span>
#include <vector>

#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

namespace {

int gFailures = 0;

void Check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
        ++gFailures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

std::vector<renderer::gpu_driven::GpuInstanceInput> MakeOcclusionWallScene() {
    std::vector<renderer::gpu_driven::GpuInstanceInput> insts;
    insts.reserve(29);

    // 实例 0：前景巨大遮挡墙，完全遮住屏幕中央区域
    {
        renderer::gpu_driven::GpuInstanceInput wall{};
        wall.centerAndRadius[0] = 0.0f;
        wall.centerAndRadius[1] = 0.0f;
        wall.centerAndRadius[2] = 1.5f;
        wall.centerAndRadius[3] = 2.6f;
        wall.color[0] = 0.25f;
        wall.color[1] = 0.35f;
        wall.color[2] = 0.45f;
        wall.color[3] = 1.0f;
        wall.indexCount = 36;
        wall.firstInstance = 0;
        insts.push_back(wall);
    }

    // 实例 1..24：位于墙后的 6x4 高亮红/黄立方体矩阵（被墙完全遮挡）
    uint32_t idx = 1;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 6; ++col) {
            renderer::gpu_driven::GpuInstanceInput box{};
            box.centerAndRadius[0] = -0.75f + static_cast<float>(col) * 0.30f;
            box.centerAndRadius[1] = -0.45f + static_cast<float>(row) * 0.30f;
            box.centerAndRadius[2] = -3.2f;
            box.centerAndRadius[3] = 0.22f;
            box.color[0] = 0.95f;
            box.color[1] = 0.20f + 0.15f * static_cast<float>(row);
            box.color[2] = 0.10f;
            box.color[3] = 1.0f;
            box.indexCount = 36;
            box.firstInstance = idx++;
            insts.push_back(box);
        }
    }

    // 实例 25..28：位于相机后方（z = +30）的 4 个视锥外实例
    for (int i = 0; i < 4; ++i) {
        renderer::gpu_driven::GpuInstanceInput behind{};
        behind.centerAndRadius[0] = static_cast<float>(i - 2) * 2.0f;
        behind.centerAndRadius[1] = 0.0f;
        behind.centerAndRadius[2] = 30.0f;
        behind.centerAndRadius[3] = 0.5f;
        behind.color[0] = 0.1f;
        behind.color[1] = 0.9f;
        behind.color[2] = 0.2f;
        behind.color[3] = 1.0f;
        behind.indexCount = 36;
        behind.firstInstance = idx++;
        insts.push_back(behind);
    }

    return insts;
}

bool ReadbackRgbaTexture(rhi::Device& dev, rhi::Handle<rhi::Texture> tex, uint32_t w, uint32_t h,
                         std::vector<uint8_t>& outPixels) {
    const uint64_t byteCount = static_cast<uint64_t>(w) * h * 4ull;
    rhi::BufferDesc rbDesc{};
    rbDesc.size = byteCount;
    rbDesc.usage = rhi::BufferUsage::CopyDst;
    rbDesc.memory = rhi::MemoryType::Readback;
    rbDesc.debugName = "HiZTestReadbackStaging";
    rhi::Handle<rhi::Buffer> staging{};
    if (!dev.CreateBuffer(rbDesc, staging).ok()) return false;

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "HiZTestReadbackCL";
    rhi::Handle<rhi::CommandList> clH{};
    if (!dev.CreateCommandList(cld, clH).ok()) {
        (void)dev.Destroy(staging);
        return false;
    }
    rhi::CommandList* cl = dev.GetCommandList(clH);
    if (!cl->Begin().ok()) {
        (void)dev.Destroy(clH);
        (void)dev.Destroy(staging);
        return false;
    }

    rhi::ReadbackDesc rbd{};
    rbd.stagingBuffer = staging;
    rbd.texture = tex;
    rbd.extent = {w, h, 1};
    rhi::ReadbackTicket ticket{};
    rhi::Result r = dev.GetReadbackManager()->Enqueue(*cl, rbd, &ticket);
    if (r.ok()) r = cl->End();

    rhi::SubmissionToken tok{};
    if (r.ok()) {
        std::array<rhi::CommandList*, 1> cls{cl};
        r = dev.GetQueue(rhi::QueueType::Graphics)->Submit({cls, {}, "HiZTestReadback"}, &tok);
    }
    if (r.ok()) r = dev.GetReadbackManager()->Register(tok, ticket);

    outPixels.resize(byteCount);
    if (r.ok()) {
        r = dev.GetReadbackManager()->WaitFor(
            ticket, std::as_writable_bytes(std::span(outPixels)), 5000000000ull);
    }

    (void)dev.Destroy(clH);
    (void)dev.Destroy(staging);
    dev.CollectGarbage();
    return r.ok();
}

double ComputeMeanPixelDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 255.0;
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        sum += std::abs(static_cast<double>(a[i]) - static_cast<double>(b[i]));
    }
    return sum / static_cast<double>(a.size());
}

// 1. RA-R-02 DrawIndexedIndirectCount 与 ReadbackManager Buffer 回读契约测试（Null + Vulkan）
void TestDrawIndexedIndirectCountAndBufferReadback() {
    std::cout << "[Test] RA-R-02 DrawIndexedIndirectCount & Buffer Readback Contract...\n";

    // Null 后端契约测试
    {
        rhi::DeviceDesc dd{};
        dd.backend = rhi::BackendType::Null;
        std::unique_ptr<rhi::Device> dev;
        CHECK(rhi::CreateDevice(dd, dev).ok());
        CHECK(dev->GetCaps().multiDrawIndirectCount);

        // RHI-C-45: multiDrawIndirectCount=true 要求 indirectDraw=true
        {
            rhi::Caps badCaps = dev->GetCaps();
            badCaps.indirectDraw = false;
            badCaps.multiDrawIndirectCount = true;
            CHECK(rhi::ValidateCapsCompleteness(badCaps).code == rhi::ErrorCode::InvalidState);
        }

        rhi::BufferDesc argsBd{};
        argsBd.size = 64;
        argsBd.usage = rhi::BufferUsage::Indirect | rhi::BufferUsage::Storage;
        rhi::Handle<rhi::Buffer> argsBuf{};
        CHECK(dev->CreateBuffer(argsBd, argsBuf).ok());

        rhi::BufferDesc cntBd{};
        cntBd.size = 16;
        cntBd.usage = rhi::BufferUsage::Indirect | rhi::BufferUsage::CopyDst |
                      rhi::BufferUsage::CopySrc;
        rhi::Handle<rhi::Buffer> cntBuf{};
        CHECK(dev->CreateBuffer(cntBd, cntBuf).ok());

        rhi::BufferDesc badBufDesc{};
        badBufDesc.size = 16;
        badBufDesc.usage = rhi::BufferUsage::Uniform;
        rhi::Handle<rhi::Buffer> badBuf{};
        CHECK(dev->CreateBuffer(badBufDesc, badBuf).ok());

        rhi::BufferDesc rbDesc{};
        rbDesc.size = 16;
        rbDesc.usage = rhi::BufferUsage::CopyDst;
        rbDesc.memory = rhi::MemoryType::Readback;
        rhi::Handle<rhi::Buffer> rbBuf{};
        CHECK(dev->CreateBuffer(rbDesc, rbBuf).ok());

        // 测试 Buffer -> ReadbackBuffer 异步回读
        rhi::Handle<rhi::CommandList> clH{};
        CHECK(dev->CreateCommandList({rhi::QueueType::Graphics}, clH).ok());
        rhi::CommandList* cl = dev->GetCommandList(clH);
        CHECK(cl->Begin().ok());
        cl->ClearBuffer(cntBuf, 0, 16, 0x12345678u);
        rhi::BarrierDesc b{};
        b.buffer = cntBuf;
        b.before = rhi::ResourceState::CopyDst;
        b.after = rhi::ResourceState::CopySrc;
        cl->ResourceBarrier(b);
        rhi::ReadbackDesc rbd{};
        rbd.stagingBuffer = rbBuf;
        rbd.srcBuffer = cntBuf;
        rbd.srcOffset = 0;
        rbd.srcSize = 16;
        rhi::ReadbackTicket tkt{};
        CHECK(dev->GetReadbackManager()->Enqueue(*cl, rbd, &tkt).ok());
        CHECK(cl->End().ok());

        rhi::SubmissionToken tok{};
        std::array<rhi::CommandList*, 1> cls{cl};
        CHECK(dev->GetQueue(rhi::QueueType::Graphics)->Submit({cls, {}, "NullBufRb"}, &tok).ok());
        CHECK(dev->GetReadbackManager()->Register(tok, tkt).ok());
        std::array<uint32_t, 4> outWords{};
        CHECK(dev->GetReadbackManager()
                  ->WaitFor(tkt, std::as_writable_bytes(std::span(outWords)), 1000000000ull)
                  .ok());
        CHECK(outWords[0] == 0x12345678u && outWords[3] == 0x12345678u);

        // 非 Indirect countBuffer 必须被校验拒绝
        rhi::Handle<rhi::CommandList> badClH{};
        CHECK(dev->CreateCommandList({rhi::QueueType::Graphics}, badClH).ok());
        rhi::CommandList* badCl = dev->GetCommandList(badClH);
        CHECK(badCl->Begin().ok());
        badCl->DrawIndexedIndirectCount(argsBuf, 0, badBuf, 0, 1, 32);
        rhi::Result badRes = badCl->End();
        if (badRes.ok()) {
            std::array<rhi::CommandList*, 1> badCls{badCl};
            badRes = dev->GetQueue(rhi::QueueType::Graphics)->Submit({badCls, {}, "BadMdiCount"});
        }
        CHECK(!badRes.ok());

        (void)dev->Destroy(badClH);
        (void)dev->Destroy(clH);
        (void)dev->Destroy(rbBuf);
        (void)dev->Destroy(badBuf);
        (void)dev->Destroy(cntBuf);
        (void)dev->Destroy(argsBuf);
    }

    // Vulkan 后端 Buffer 回读与 Caps 校验
    {
        rhi::DeviceDesc dd{};
        dd.backend = rhi::BackendType::Vulkan;
        dd.enableDebugLayer = true;
        std::unique_ptr<rhi::Device> dev;
        if (!rhi::CreateDevice(dd, dev).ok()) {
            std::cout << "  [SKIP] Vulkan unavailable on this machine\n";
            return;
        }
        std::cout << "  Vulkan multiDrawIndirectCount = "
                  << (dev->GetCaps().multiDrawIndirectCount ? "true" : "false") << "\n";

        rhi::BufferDesc srcDesc{};
        srcDesc.size = 16;
        srcDesc.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst |
                        rhi::BufferUsage::CopySrc;
        srcDesc.memory = rhi::MemoryType::GpuOnly;
        rhi::Handle<rhi::Buffer> srcBuf{};
        CHECK(dev->CreateBuffer(srcDesc, srcBuf).ok());

        rhi::BufferDesc rbDesc{};
        rbDesc.size = 16;
        rbDesc.usage = rhi::BufferUsage::CopyDst;
        rbDesc.memory = rhi::MemoryType::Readback;
        rhi::Handle<rhi::Buffer> rbBuf{};
        CHECK(dev->CreateBuffer(rbDesc, rbBuf).ok());

        rhi::Handle<rhi::CommandList> clH{};
        CHECK(dev->CreateCommandList({rhi::QueueType::Graphics}, clH).ok());
        rhi::CommandList* cl = dev->GetCommandList(clH);
        CHECK(cl->Begin().ok());
        cl->ClearBuffer(srcBuf, 0, 16, 0xCAFEBABEu);
        rhi::BarrierDesc b{};
        b.buffer = srcBuf;
        b.before = rhi::ResourceState::CopyDst;
        b.after = rhi::ResourceState::CopySrc;
        cl->ResourceBarrier(b);
        rhi::ReadbackDesc rbd{};
        rbd.stagingBuffer = rbBuf;
        rbd.srcBuffer = srcBuf;
        rbd.srcOffset = 0;
        rbd.srcSize = 16;
        rhi::ReadbackTicket tkt{};
        CHECK(dev->GetReadbackManager()->Enqueue(*cl, rbd, &tkt).ok());
        CHECK(cl->End().ok());

        rhi::SubmissionToken tok{};
        std::array<rhi::CommandList*, 1> cls{cl};
        CHECK(dev->GetQueue(rhi::QueueType::Graphics)->Submit({cls, {}, "VkBufRb"}, &tok).ok());
        CHECK(dev->GetReadbackManager()->Register(tok, tkt).ok());
        std::array<uint32_t, 4> outWords{};
        CHECK(dev->GetReadbackManager()
                  ->WaitFor(tkt, std::as_writable_bytes(std::span(outWords)), 5000000000ull)
                  .ok());
        CHECK(outWords[0] == 0xCAFEBABEu && outWords[1] == 0xCAFEBABEu &&
              outWords[3] == 0xCAFEBABEu);

        (void)dev->Destroy(clH);
        (void)dev->Destroy(rbBuf);
        (void)dev->Destroy(srcBuf);
        dev->CollectGarbage();
    }
}

// 2. 两阶段 Hi-Z 遮挡剔除 + 零闪现补绘 + 异步 GPU 真实统计回读（支持 Vertex 与 Meshlet 双路径）
void RunTwoPhaseHiZScenario(bool enableMeshlet, const char* label) {
    std::cout << "[Test] Two-Phase Hi-Z Occlusion & Disocclusion (" << label << ")...\n";

    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.enableDebugLayer = true;
    std::unique_ptr<rhi::Device> dev;
    if (!rhi::CreateDevice(dd, dev).ok()) {
        std::cout << "  [SKIP] Vulkan unavailable\n";
        return;
    }

    if (enableMeshlet && (!dev->GetCaps().meshShader || !dev->GetCaps().taskShader)) {
        std::cout << "  [SKIP] Mesh/Task shader not supported on this device\n";
        return;
    }

    constexpr uint32_t kW = 160;
    constexpr uint32_t kH = 120;
    const auto sceneInsts = MakeOcclusionWallScene();

    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kW, kH, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.debugName = "HiZTestTarget";

    rhi::Handle<rhi::Texture> hizTex{};
    rhi::Handle<rhi::Texture> refTex{};
    CHECK(dev->CreateTexture(td, hizTex).ok());
    CHECK(dev->CreateTexture(td, refTex).ok());

    renderer::SceneRendererConfig hizCfg{};
    hizCfg.enableHudOverlay = false;
    hizCfg.enableCulledDiagnosticPass = false;
    hizCfg.enableBindlessMaterials = enableMeshlet;
    hizCfg.enableMeshletPipeline = enableMeshlet;
    hizCfg.enableHiZOcclusionCulling = true;
    hizCfg.enableTwoPhaseHiZ = true;
    hizCfg.enableGpuStatsReadback = true;
    hizCfg.customProceduralInstances = sceneInsts;

    renderer::SceneRendererConfig refCfg = hizCfg;
    refCfg.enableHiZOcclusionCulling = false;
    refCfg.enableGpuStatsReadback = false;

    renderer::SceneRenderer hizRenderer(*dev, {}, hizCfg);
    renderer::SceneRenderer refRenderer(*dev, {}, refCfg);
    CHECK(hizRenderer.Initialize(rhi::Format::RGBA8Unorm).ok());
    CHECK(refRenderer.Initialize(rhi::Format::RGBA8Unorm).ok());
    CHECK(hizRenderer.IsHiZOcclusionActive());
    if (enableMeshlet) {
        CHECK(hizRenderer.IsMeshletActive());
    }

    hizRenderer.GetCamera().SetPosition(0.0f, 0.0f, 5.0f);
    hizRenderer.GetCamera().SetAngles(0.0f, 0.0f);
    refRenderer.GetCamera().SetPosition(0.0f, 0.0f, 5.0f);
    refRenderer.GetCamera().SetAngles(0.0f, 0.0f);

    // 阶段 A：墙体遮挡后方 24 个立方体，跑 4 帧让 Hi-Z 建立并让异步 GPU 统计回读稳定到达
    rhi::SubmissionToken tokHiz{}, tokRef{};
    for (uint64_t f = 0; f < 5; ++f) {
        CHECK(hizRenderer
                  .RenderToTexture(f, 0.016f, hizTex, rhi::ResourceState::CopySrc, &tokHiz)
                  .ok());
        CHECK(refRenderer
                  .RenderToTexture(f, 0.016f, refTex, rhi::ResourceState::CopySrc, &tokRef)
                  .ok());
    }
    CHECK(dev->WaitForToken(tokHiz, 5000000000ull).ok());
    CHECK(dev->WaitForToken(tokRef, 5000000000ull).ok());

    const auto stOccluded = hizRenderer.GetLastFrameStats();
    std::cout << "  [Occluded] gpuStatsValid=" << stOccluded.gpuStatsValid
              << " visibleInst=" << stOccluded.gpuVisibleInstances
              << " visibleMeshlets=" << stOccluded.gpuVisibleMeshlets
              << " frustumCulled=" << stOccluded.gpuFrustumCulled
              << " hizCulled=" << stOccluded.gpuHiZCulled
              << " twoPhase=" << stOccluded.twoPhaseHiZActive
              << " mdiCount=" << stOccluded.multiDrawIndirectCountActive << "\n";

    CHECK(stOccluded.hizOcclusionActive);
    CHECK(stOccluded.twoPhaseHiZActive);
    CHECK(stOccluded.gpuStatsValid);
    CHECK(stOccluded.gpuFrustumCulled == 4u);
    CHECK(stOccluded.gpuHiZCulled >= 20u);
    if (enableMeshlet) {
        CHECK(stOccluded.gpuVisibleMeshlets > 0u && stOccluded.gpuVisibleMeshlets <= 5u);
    } else {
        CHECK(stOccluded.gpuVisibleInstances == 1u);
    }

    std::vector<uint8_t> pixHizOcc, pixRefOcc;
    CHECK(ReadbackRgbaTexture(*dev, hizTex, kW, kH, pixHizOcc));
    CHECK(ReadbackRgbaTexture(*dev, refTex, kW, kH, pixRefOcc));
    const double diffOcc = ComputeMeanPixelDiff(pixHizOcc, pixRefOcc);
    std::cout << "  [Occluded] Mean pixel diff vs non-HiZ reference = " << diffOcc << "\n";
    CHECK(diffOcc < 0.5);

    // 阶段 B：瞬间移开遮挡墙，验证 Two-Phase 在「紧接着的下一帧」即零闪现补绘全部 24 个后方立方体
    hizRenderer.UpdateInstanceBound(0, 100.0f, 0.0f, 1.5f, 2.6f);
    refRenderer.UpdateInstanceBound(0, 100.0f, 0.0f, 1.5f, 2.6f);

    CHECK(hizRenderer.RenderToTexture(5, 0.016f, hizTex, rhi::ResourceState::CopySrc, &tokHiz)
              .ok());
    CHECK(refRenderer.RenderToTexture(5, 0.016f, refTex, rhi::ResourceState::CopySrc, &tokRef)
              .ok());
    CHECK(dev->WaitForToken(tokHiz, 5000000000ull).ok());
    CHECK(dev->WaitForToken(tokRef, 5000000000ull).ok());

    std::vector<uint8_t> pixHizDisocc, pixRefDisocc;
    CHECK(ReadbackRgbaTexture(*dev, hizTex, kW, kH, pixHizDisocc));
    CHECK(ReadbackRgbaTexture(*dev, refTex, kW, kH, pixRefDisocc));
    const double diffDisocc = ComputeMeanPixelDiff(pixHizDisocc, pixRefDisocc);
    const double diffWallMoved = ComputeMeanPixelDiff(pixHizOcc, pixHizDisocc);
    std::cout << "  [Disoccluded Frame 5] Mean diff vs ref = " << diffDisocc
              << ", diff vs occluded = " << diffWallMoved << "\n";
    CHECK(diffWallMoved > 5.0);
    CHECK(diffDisocc < 0.5);

    // 再渲染 3 帧让帧 5..7 的异步 GPU 统计回读到达，确认墙移开后 hizCulled 归零、全部 24 立方体可见
    for (uint64_t f = 6; f <= 8; ++f) {
        CHECK(hizRenderer
                  .RenderToTexture(f, 0.016f, hizTex, rhi::ResourceState::CopySrc, &tokHiz)
                  .ok());
    }
    CHECK(dev->WaitForToken(tokHiz, 5000000000ull).ok());
    const auto stDisocc = hizRenderer.GetLastFrameStats();
    std::cout << "  [Disoccluded Settled] visibleInst=" << stDisocc.gpuVisibleInstances
              << " visibleMeshlets=" << stDisocc.gpuVisibleMeshlets
              << " frustumCulled=" << stDisocc.gpuFrustumCulled
              << " hizCulled=" << stDisocc.gpuHiZCulled << "\n";
    CHECK(stDisocc.gpuHiZCulled == 0u);
    if (enableMeshlet) {
        CHECK(stDisocc.gpuVisibleMeshlets >= 24u);
    } else {
        CHECK(stDisocc.gpuVisibleInstances >= 24u);
    }

    hizRenderer.ShutdownResources();
    refRenderer.ShutdownResources();
    (void)dev->Destroy(refTex);
    (void)dev->Destroy(hizTex);
    dev->CollectGarbage();
}

}  // namespace

int main() {
    TestDrawIndexedIndirectCountAndBufferReadback();
    RunTwoPhaseHiZScenario(false, "Vertex + DrawIndexedIndirectCount");
    RunTwoPhaseHiZScenario(true, "Meshlet Task+Mesh");

    if (gFailures == 0) {
        std::cout << "ALL HI-Z OCCLUSION CULLING & INDIRECT COUNT TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "HI-Z OCCLUSION CULLING TESTS FAILED: " << gFailures << " failure(s)\n";
    return 1;
}
