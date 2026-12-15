#include "rhi/core/rhi.h"
#include "rhi/backends/null/null_backend.h"
#include "test_framework.h"

#include <array>

using namespace rhi;

static void TestBindlessHeap_T22_T23_T35() {
    // 测试 bindlessUpdateAfterBind=false 与多堆跨堆拒绝
    Caps caps = null_backend::MakeDefaultNullCaps();
    caps.bindlessUpdateAfterBind = false;
    null_backend::SetNullCapsOverride(caps);

    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    // 容量全 0 拒绝
    Handle<BindlessHeap> badH;
    RHI_EXPECT_ERR(dev->CreateBindlessHeap({}, badH), ErrorCode::InvalidArgument);

    Handle<BindlessHeap> h1, h2;
    RHI_EXPECT_OK(dev->CreateBindlessHeap({2, 1, 1, 1}, h1));
    RHI_EXPECT_OK(dev->CreateBindlessHeap({2, 1, 1, 1}, h2));
    BindlessHeap* heap1 = dev->GetBindlessHeap(h1);
    BindlessHeap* heap2 = dev->GetBindlessHeap(h2);

    // T-22: 容量耗尽返回 OutOfMemory
    BindlessIndex idx1{}, idx2{}, idx3{};
    RHI_EXPECT_OK(heap1->Allocate(BindlessType::SampledTexture, &idx1));
    RHI_EXPECT_OK(heap1->Allocate(BindlessType::SampledTexture, &idx2));
    RHI_EXPECT_ERR(heap1->Allocate(BindlessType::SampledTexture, &idx3), ErrorCode::OutOfMemory);

    // T-35: 跨堆索引拒绝（ValidationFailed）
    Handle<Texture> tex;
    RHI_EXPECT_OK(dev->CreateTexture({TextureType::Texture2D, Format::RGBA8Unorm, {16, 16, 1},
                                      1, 1, 1, MemoryType::GpuOnly, TextureUsage::Sampled}, tex));
    Handle<TextureView> tv;
    RHI_EXPECT_OK(dev->CreateTextureView({tex}, tv));
    RHI_EXPECT_OK(heap1->WriteTexture(idx1, tv));
    RHI_EXPECT_ERR(heap2->WriteTexture(idx1, tv), ErrorCode::ValidationFailed);

    // T-22: Free 后在 token 完成前不得复用，且旧索引立即 StaleHandle
    null_backend::SetAutoCompleteSubmissions(*dev, false);
    SubmissionToken tok{};
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({}, &tok));
    std::array<SubmissionToken, 1> uses{tok};
    RHI_EXPECT_OK(heap1->Free(idx1, uses));
    RHI_EXPECT_ERR(heap1->WriteTexture(idx1, tv), ErrorCode::StaleHandle);
    RHI_EXPECT_ERR(heap1->Allocate(BindlessType::SampledTexture, &idx3), ErrorCode::OutOfMemory);

    null_backend::AdvanceQueueCompleted(*dev, QueueType::Graphics, tok.value);
    RHI_EXPECT_OK(heap1->Allocate(BindlessType::SampledTexture, &idx3));
    RHI_EXPECT_EQ(idx3.slot, idx1.slot);
    RHI_EXPECT(idx3.generation > idx1.generation);

    // T-35 / Q-51: BindlessTable 独占 BindingLayout，禁止混放或 CreateBindingSet
    std::array<BindingLayoutItem, 2> mixedItems{};
    mixedItems[0] = {0, BindingType::BindlessTable, 0};
    mixedItems[1] = {4, BindingType::UniformBuffer, 1};
    Handle<BindingLayout> blBad, blGood;
    RHI_EXPECT_ERR(dev->CreateBindingLayout({mixedItems}, blBad), ErrorCode::InvalidArgument);
    std::array<BindingLayoutItem, 1> blOnly{mixedItems[0]};
    RHI_EXPECT_OK(dev->CreateBindingLayout({blOnly}, blGood));
    Handle<BindingSet> bsBad;
    RHI_EXPECT_ERR(dev->CreateBindingSet({blGood, {}}, bsBad), ErrorCode::InvalidArgument);

    RHI_EXPECT_OK(dev->Shutdown());
    null_backend::SetNullCapsOverride(std::nullopt);
}

static void TestTransientResourcePool_T24_T25() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    // 预算 4096B，允许复用非重叠区间，重叠超预算返回 OutOfMemory
    Handle<TransientResourcePool> ph, phDup;
    RHI_EXPECT_OK(dev->CreateTransientPool({4096, 4, 4}, ph));
    RHI_EXPECT_ERR(dev->CreateTransientPool({4096, 4, 4}, phDup), ErrorCode::InvalidState);
    TransientResourcePool* pool = dev->GetTransientPool(ph);

    pool->BeginFrame(1);
    RHI_EXPECT_ERR(pool->DeclarePasses(0), ErrorCode::InvalidArgument);
    RHI_EXPECT_OK(pool->DeclarePasses(3));

    Handle<Buffer> b1, b2, b3;
    TransientBufferDesc d1{};
    d1.desc = {4096, BufferUsage::Storage, MemoryType::GpuOnly};
    d1.firstUse = 1;
    d1.lastUse = 1;
    RHI_EXPECT_OK(pool->AcquireBuffer(d1, b1));

    // 与 b1 重叠区间 [1,2] -> 需新块 -> 超 4096B 预算 -> OutOfMemory (C-38)
    TransientBufferDesc dOverlap = d1;
    dOverlap.firstUse = 1;
    dOverlap.lastUse = 2;
    RHI_EXPECT_ERR(pool->AcquireBuffer(dOverlap, b2), ErrorCode::OutOfMemory);

    // 与 b1 不重叠 [2,3] -> 共享内存成功 (C-36)
    TransientBufferDesc dReuse = d1;
    dReuse.firstUse = 2;
    dReuse.lastUse = 3;
    RHI_EXPECT_OK(pool->AcquireBuffer(dReuse, b2));
    RHI_EXPECT_EQ(pool->GetPeakBytes(), 4096u);

    // 区间越过 declaredPasses -> InvalidArgument
    TransientBufferDesc dOob = d1;
    dOob.firstUse = 2;
    dOob.lastUse = 5;
    RHI_EXPECT_ERR(pool->AcquireBuffer(dOob, b3), ErrorCode::InvalidArgument);

    // T-25 / C-35: 池拥有句柄禁止 Device::Destroy
    RHI_EXPECT_ERR(dev->Destroy(b1), ErrorCode::ValidationFailed);

    RHI_EXPECT_OK(pool->EndFrame());
    // EndFrame 后句柄立即失效（StaleHandle）
    RHI_EXPECT_ERR(dev->Destroy(b1), ErrorCode::StaleHandle);

    // C-37: 瞬态纹理首次使用禁止 LoadOp::Load；经前序 Pass Clear 初始化后后续 Pass 允许 LoadOp::Load
    pool->BeginFrame(2);
    RHI_EXPECT_OK(pool->DeclarePasses(2));
    Handle<Texture> tDepth{};
    TransientTextureDesc td{};
    td.desc = {TextureType::Texture2D, Format::D32Float, {16, 16, 1}, 1, 1, 1,
               MemoryType::GpuOnly, TextureUsage::DepthStencil};
    td.firstUse = 1;
    td.lastUse = 2;
    RHI_EXPECT_OK(pool->AcquireTexture(td, tDepth));
    Handle<TextureView> tDepthView{};
    RHI_EXPECT_OK(dev->CreateTextureView({tDepth}, tDepthView));

    Handle<CommandList> clBadH{}, clInitH{}, clLoadH{};
    RHI_EXPECT_OK(dev->CreateCommandList({}, clBadH));
    RHI_EXPECT_OK(dev->CreateCommandList({}, clInitH));
    RHI_EXPECT_OK(dev->CreateCommandList({}, clLoadH));

    // 负例：首次使用即 LoadOp::Load -> Submit 返回 ValidationFailed (C-37)
    CommandList* clBad = dev->GetCommandList(clBadH);
    RHI_EXPECT_OK(clBad->Begin());
    RenderPassAttachment badAtt{};
    badAtt.view = tDepthView;
    badAtt.loadOp = LoadOp::Load;
    badAtt.storeOp = StoreOp::Store;
    badAtt.readOnly = true;
    RenderPassDesc badRp{};
    badRp.depthStencil = badAtt;
    badRp.hasDepthStencil = true;
    clBad->BeginRenderPass(badRp);
    clBad->EndRenderPass();
    RHI_EXPECT_OK(clBad->End());
    std::array<CommandList*, 1> badSub{clBad};
    RHI_EXPECT_ERR(dev->GetQueue(QueueType::Graphics)->Submit({badSub}), ErrorCode::ValidationFailed);

    // 正例：Pass 1 LoadOp::Clear 初始化后，Pass 2（即使在不同 CommandList 中）允许 LoadOp::Load
    CommandList* clInit = dev->GetCommandList(clInitH);
    RHI_EXPECT_OK(clInit->Begin());
    RenderPassAttachment initAtt{};
    initAtt.view = tDepthView;
    initAtt.loadOp = LoadOp::Clear;
    initAtt.storeOp = StoreOp::Store;
    initAtt.clear.kind = ClearValue::Kind::DepthStencil;
    initAtt.clear.depth = 1.0f;
    initAtt.clear.stencil = 0;
    RenderPassDesc initRp{};
    initRp.depthStencil = initAtt;
    initRp.hasDepthStencil = true;
    clInit->BeginRenderPass(initRp);
    clInit->EndRenderPass();
    RHI_EXPECT_OK(clInit->End());

    CommandList* clLoad = dev->GetCommandList(clLoadH);
    RHI_EXPECT_OK(clLoad->Begin());
    clLoad->BeginRenderPass(badRp);
    clLoad->EndRenderPass();
    RHI_EXPECT_OK(clLoad->End());

    std::array<CommandList*, 2> okSub{clInit, clLoad};
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({okSub}));
    RHI_EXPECT_OK(pool->EndFrame());

    // DAG 可达性约束多队列瞬态资源复用测试
    {
        // 1) 空同步图：Pass 1 与 Pass 2 可在异构队列并发 -> 禁止别名（4096B 预算下返回 OutOfMemory）
        pool->BeginFrame(3);
        RHI_EXPECT_OK(pool->DeclarePasses(4));
        RHI_EXPECT_OK(pool->DeclarePassSyncGraph({}));
        RHI_EXPECT_ERR(pool->DeclarePassSyncGraph({}), ErrorCode::InvalidState);

        Handle<Buffer> p1{}, p2{};
        TransientBufferDesc td1{};
        td1.desc = {4096, BufferUsage::Storage, MemoryType::GpuOnly};
        td1.firstUse = 1;
        td1.lastUse = 1;
        RHI_EXPECT_OK(pool->AcquireBuffer(td1, p1));

        TransientBufferDesc td2 = td1;
        td2.firstUse = 2;
        td2.lastUse = 2;
        RHI_EXPECT_ERR(pool->AcquireBuffer(td2, p2), ErrorCode::OutOfMemory);
        RHI_EXPECT_OK(pool->EndFrame());

        // 2) 多读者跨队列分叉：1->2, 1->3, 2->4（Pass 3 不达 Pass 4）
        //    资源 A 使用 {1, 2, 3}（线性 [1,3]），资源 B 使用 {4}（线性 [4,4]）。
        //    尽管线性区间不重叠，但 Pass 3 与 Pass 4 可并发 -> 禁止别名！
        pool->BeginFrame(4);
        RHI_EXPECT_OK(pool->DeclarePasses(4));
        const std::array<TransientPassSyncEdge, 3> forkEdges{{{1, 2}, {1, 3}, {2, 4}}};
        RHI_EXPECT_OK(pool->DeclarePassSyncGraph(forkEdges));
        const std::array<uint32_t, 3> usesA{1, 2, 3};
        const std::array<uint32_t, 1> usesB{4};
        TransientBufferDesc dA{{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 1, 3, usesA};
        TransientBufferDesc dB{{4096, BufferUsage::Storage, MemoryType::GpuOnly}, 4, 4, usesB};
        Handle<Buffer> bA{}, bB{};
        RHI_EXPECT_OK(pool->AcquireBuffer(dA, bA));
        RHI_EXPECT_ERR(pool->AcquireBuffer(dB, bB), ErrorCode::OutOfMemory);
        RHI_EXPECT_OK(pool->EndFrame());

        // 3) 补齐汇聚边 3 -> 4 后，A 的全部使用点 {1, 2, 3} 均严格可达 {4} -> 允许安全别名复用
        pool->BeginFrame(5);
        RHI_EXPECT_OK(pool->DeclarePasses(4));
        const std::array<TransientPassSyncEdge, 4> joinEdges{{{1, 2}, {1, 3}, {2, 4}, {3, 4}}};
        RHI_EXPECT_OK(pool->DeclarePassSyncGraph(joinEdges));
        RHI_EXPECT_OK(pool->AcquireBuffer(dA, bA));
        RHI_EXPECT_OK(pool->AcquireBuffer(dB, bB));
        RHI_EXPECT_EQ(pool->GetPeakBytes(), 4096u);
        RHI_EXPECT_OK(pool->EndFrame());

        // 4) 负例：环形同步图、自环、越界边、Acquire 后声明同步图均按契约拒绝
        pool->BeginFrame(6);
        RHI_EXPECT_OK(pool->DeclarePasses(3));
        const std::array<TransientPassSyncEdge, 2> cycleEdges{{{1, 2}, {2, 1}}};
        RHI_EXPECT_ERR(pool->DeclarePassSyncGraph(cycleEdges), ErrorCode::ValidationFailed);
        const std::array<TransientPassSyncEdge, 1> selfLoop{{{2, 2}}};
        RHI_EXPECT_ERR(pool->DeclarePassSyncGraph(selfLoop), ErrorCode::ValidationFailed);
        const std::array<TransientPassSyncEdge, 1> oobEdge{{{1, 5}}};
        RHI_EXPECT_ERR(pool->DeclarePassSyncGraph(oobEdge), ErrorCode::InvalidArgument);
        RHI_EXPECT_OK(pool->AcquireBuffer(td1, p1));
        RHI_EXPECT_ERR(pool->DeclarePassSyncGraph({}), ErrorCode::InvalidState);
        RHI_EXPECT_OK(pool->EndFrame());
    }

    RHI_EXPECT_OK(dev->Shutdown());
}

static void TestRayTracingAndMeshShaders_T26_T29_T34() {
    std::unique_ptr<Device> dev;
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    RHI_EXPECT_OK(CreateDevice(dd, dev));

    // T-26: BLAS Build -> Compact -> TLAS Build & Update
    Handle<Buffer> vb, instBuf;
    RHI_EXPECT_OK(dev->CreateBuffer({1024, BufferUsage::AccelerationStructureInput | BufferUsage::CopyDst}, vb));
    RHI_EXPECT_OK(dev->CreateBuffer({1024, BufferUsage::AccelerationStructureInput | BufferUsage::CopyDst}, instBuf));

    GeometryDesc tri{};
    tri.kind = GeometryDesc::Kind::Triangles;
    tri.triangles.vertexBuffer = vb;
    tri.triangles.vertexCount = 3;
    tri.triangles.vertexStride = 12;
    std::array<GeometryDesc, 1> geoms{tri};

    AccelerationStructureDesc blasDesc{};
    blasDesc.type = AccelerationStructureType::BottomLevel;
    blasDesc.geometries = geoms;
    blasDesc.allowUpdate = true;
    blasDesc.allowCompaction = true;

    AccelerationStructureBuildSizes sizes{};
    RHI_EXPECT_OK(dev->GetAccelerationStructureBuildSizes(
        blasDesc, AccelerationStructureBuildFlags::PreferFastTrace, &sizes));
    RHI_EXPECT(sizes.resultBytes > 0 && sizes.buildScratchBytes > 0 && sizes.updateScratchBytes > 0);

    Handle<AccelerationStructure> blas, tlas;
    RHI_EXPECT_OK(dev->CreateAccelerationStructure(blasDesc, blas));
    RHI_EXPECT(!dev->GetAccelerationStructure(blas)->IsBuilt());

    // 未构建完成查询压缩尺寸 -> NotReady
    uint64_t compSz = 0;
    RHI_EXPECT_ERR(dev->GetAccelerationStructureCompactedSize(blas, &compSz), ErrorCode::NotReady);

    AccelerationStructureDesc tlasDesc{};
    tlasDesc.type = AccelerationStructureType::TopLevel;
    tlasDesc.maxInstanceCount = 4;
    tlasDesc.allowUpdate = true;
    RHI_EXPECT_OK(dev->CreateAccelerationStructure(tlasDesc, tlas));

    Handle<CommandList> clh;
    RHI_EXPECT_OK(dev->CreateCommandList({}, clh));
    CommandList* cl = dev->GetCommandList(clh);
    RHI_EXPECT_OK(cl->Begin());
    cl->BuildAccelerationStructure({blas, AccelerationStructureBuildMode::Build,
                                    AccelerationStructureBuildFlags::None, geoms});
    cl->BuildAccelerationStructure({tlas, AccelerationStructureBuildMode::Build,
                                    AccelerationStructureBuildFlags::None, {}, instBuf, 0, 2});
    RHI_EXPECT_OK(cl->End());
    std::array<CommandList*, 1> lists{cl};
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({lists}));

    RHI_EXPECT(dev->GetAccelerationStructure(blas)->IsBuilt());
    RHI_EXPECT_OK(dev->GetAccelerationStructureCompactedSize(blas, &compSz));
    RHI_EXPECT(compSz > 0 && compSz < dev->GetAccelerationStructure(blas)->GetSize());

    // T-34: Compact 目标缺 compactSource 被拒；正确提供后成功压缩
    AccelerationStructureDesc compDesc{};
    compDesc.type = AccelerationStructureType::BottomLevel;
    compDesc.explicitSize = compSz;
    Handle<AccelerationStructure> blasCompBad, blasComp;
    RHI_EXPECT_ERR(dev->CreateAccelerationStructure(compDesc, blasCompBad), ErrorCode::InvalidArgument);
    compDesc.compactSource = blas;
    RHI_EXPECT_OK(dev->CreateAccelerationStructure(compDesc, blasComp));

    RHI_EXPECT_OK(cl->Reset());
    RHI_EXPECT_OK(cl->Begin());
    cl->CopyAccelerationStructure(blasComp, blas, AccelerationStructureCopyMode::Compact);
    RHI_EXPECT_OK(cl->End());
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({lists}));
    RHI_EXPECT_EQ(dev->GetAccelerationStructure(blasComp)->GetSize(), compSz);

    // T-27 & T-28 & T-34: RayTracingPipeline + SBT + DispatchRays
    const std::array<std::byte, 4> code{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    Handle<Shader> shRgen, shMiss, shChit;
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::RayGen, ShaderLanguage::SPIRV, code}, shRgen));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Miss, ShaderLanguage::SPIRV, code}, shMiss));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::ClosestHit, ShaderLanguage::SPIRV, code}, shChit));
    Handle<PipelineLayout> rtPl;
    RHI_EXPECT_OK(dev->CreatePipelineLayout({}, rtPl));

    // 负例：Hit 组携带 shader 被拒 (C-49)
    std::array<ShaderGroupDesc, 2> badGroups{};
    badGroups[0] = {ShaderStage::RayGen, shRgen};
    badGroups[1] = {ShaderStage::ClosestHit, shChit, shChit};
    Handle<RayTracingPipeline> rtBad, rtPipe;
    RHI_EXPECT_ERR(dev->CreateRayTracingPipeline({rtPl, badGroups, 1}, rtBad), ErrorCode::InvalidArgument);

    std::array<ShaderGroupDesc, 3> goodGroups{};
    goodGroups[0] = {ShaderStage::RayGen, shRgen};
    goodGroups[1] = {ShaderStage::Miss, shMiss};
    goodGroups[2] = {ShaderStage::ClosestHit, {}, shChit};
    RHI_EXPECT_OK(dev->CreateRayTracingPipeline({rtPl, goodGroups, 2}, rtPipe));

    Handle<ShaderBindingTable> sbth;
    ShaderBindingTableDesc sbtd{};
    sbtd.pipeline = rtPipe;
    sbtd.rayGenRecords = 1;
    sbtd.missRecords = 1;
    sbtd.hitRecords = 1;
    sbtd.callableRecords = 0;
    sbtd.maxLocalDataSize = 16;
    sbtd.allowLocalDataUpdate = true;
    RHI_EXPECT_OK(dev->CreateShaderBindingTable(sbtd, sbth));
    ShaderBindingTable* sbt = dev->GetShaderBindingTable(sbth);
    RHI_EXPECT_EQ(sbt->GetRecordStride(SbtRegion::RayGen), 64u);
    // SBT 内部缓冲受管，禁止直接 Destroy (Q-143)
    RHI_EXPECT_ERR(dev->Destroy(sbt->GetBuffer()), ErrorCode::ValidationFailed);

    // 错型组引用拒绝
    RHI_EXPECT_ERR(sbt->WriteRecord({SbtRegion::RayGen, 0, 1}), ErrorCode::InvalidArgument);
    RHI_EXPECT_OK(sbt->WriteRecord({SbtRegion::RayGen, 0, 0}));
    RHI_EXPECT_OK(sbt->WriteRecord({SbtRegion::Miss, 0, 1}));
    RHI_EXPECT_OK(sbt->WriteRecord({SbtRegion::Hit, 0, 2}));
    RHI_EXPECT_OK(sbt->Build());
    RHI_EXPECT_ERR(sbt->Build(), ErrorCode::InvalidState);  // 重复 Build 拒绝 (C-41)
    RHI_EXPECT_ERR(sbt->WriteRecord({SbtRegion::Miss, 0, 1}), ErrorCode::InvalidState);

    // DispatchRays 成功（callableRecords==0 时 callableIndex==0 合法，Q-83）
    RHI_EXPECT_OK(cl->Reset());
    RHI_EXPECT_OK(cl->Begin());
    cl->SetRayTracingPipeline(rtPipe);
    cl->DispatchRays({sbth, 16, 16, 1, 0, 0, 0, 0});
    RHI_EXPECT_OK(cl->End());
    SubmissionToken rtTok{};
    RHI_EXPECT_OK(dev->GetQueue(QueueType::Graphics)->Submit({lists}, &rtTok));

    // UpdateLocalData 在提交完成后成功
    std::array<std::byte, 8> newLocal{};
    RHI_EXPECT_OK(sbt->UpdateLocalData(SbtRegion::RayGen, 0, newLocal, rtTok));

    // T-29: Mesh + Task 管线与超限 workgroupSize 校验
    Handle<Shader> shMesh, shTask, shFs, shMeshBig;
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Mesh, ShaderLanguage::SPIRV, code}, shMesh));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Task, ShaderLanguage::SPIRV, code}, shTask));
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Fragment, ShaderLanguage::SPIRV, code}, shFs));
    const char* bigWg = "WG:999,1,1";
    std::span<const std::byte> bigCode(reinterpret_cast<const std::byte*>(bigWg), 10);
    RHI_EXPECT_OK(dev->CreateShader({ShaderStage::Mesh, ShaderLanguage::SPIRV, bigCode}, shMeshBig));

    std::array<Format, 1> rtf{Format::RGBA8Unorm};
    PipelineDesc mpDesc{};
    mpDesc.type = PipelineType::Mesh;
    mpDesc.meshShader = shMeshBig;
    mpDesc.fragmentShader = shFs;
    mpDesc.layout = rtPl;
    mpDesc.renderTargetFormats = rtf;
    Handle<Pipeline> mpBad, mpGood;
    RHI_EXPECT_ERR(dev->CreatePipeline(mpDesc, mpBad), ErrorCode::Unsupported);

    mpDesc.meshShader = shMesh;
    mpDesc.taskShader = shTask;
    RHI_EXPECT_OK(dev->CreatePipeline(mpDesc, mpGood));

    RHI_EXPECT_OK(dev->Shutdown());
}

int main() {
    TestBindlessHeap_T22_T23_T35();
    TestTransientResourcePool_T24_T25();
    TestRayTracingAndMeshShaders_T26_T29_T34();
    return rhi_test::Summary("M8_M9_Bindless_Transient_RT");
}
