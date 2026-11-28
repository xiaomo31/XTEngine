#include "renderer/graph/render_graph.h"

#include <algorithm>
#include <queue>
#include <thread>

namespace renderer::graph {
namespace {

inline void HashCombine(uint64_t& h, uint64_t v) noexcept {
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdULL;
    v ^= v >> 33;
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
}

bool IsWriteAccess(ResourceAccess a) noexcept {
    switch (a) {
        case ResourceAccess::WriteRenderTarget:
        case ResourceAccess::WriteDepthStencil:
        case ResourceAccess::WriteStorage:
        case ResourceAccess::ReadWriteStorage:
        case ResourceAccess::CopyDst:
            return true;
        default:
            return false;
    }
}

bool IsUnorderedOrCopyWriteState(rhi::ResourceState st) noexcept {
    return st == rhi::ResourceState::StorageWrite ||
           st == rhi::ResourceState::StorageReadWrite || st == rhi::ResourceState::CopyDst;
}

rhi::TextureViewType DefaultViewTypeForTexture(rhi::TextureType t, uint32_t layers) noexcept {
    switch (t) {
        case rhi::TextureType::Texture1D:
            return (layers > 1) ? rhi::TextureViewType::Texture1DArray
                                : rhi::TextureViewType::Texture1D;
        case rhi::TextureType::Texture3D:
            return rhi::TextureViewType::Texture3D;
        case rhi::TextureType::Cube:
            return (layers > 6) ? rhi::TextureViewType::CubeArray : rhi::TextureViewType::Cube;
        case rhi::TextureType::Texture2D:
        default:
            return (layers > 1) ? rhi::TextureViewType::Texture2DArray
                                : rhi::TextureViewType::Texture2D;
    }
}

}  // namespace

rhi::Handle<rhi::Texture> RenderGraphPassResources::GetTexture(uint32_t id) const {
    return (id < textures_.size()) ? textures_[id] : rhi::Handle<rhi::Texture>{};
}

rhi::Handle<rhi::TextureView> RenderGraphPassResources::GetTextureView(uint32_t id) const {
    return (id < textureViews_.size()) ? textureViews_[id] : rhi::Handle<rhi::TextureView>{};
}

rhi::Handle<rhi::Buffer> RenderGraphPassResources::GetBuffer(uint32_t id) const {
    return (id < buffers_.size()) ? buffers_[id] : rhi::Handle<rhi::Buffer>{};
}

RenderGraph::~RenderGraph() {
    if (boundDevice_ && ownedTransientPool_.IsValid()) {
        (void)boundDevice_->Destroy(ownedTransientPool_);
        ownedTransientPool_ = {};
    }
}

void RenderGraph::Reset() {
    resources_.clear();
    passes_.clear();
    isCompiled_ = false;
    plan_ = CompiledPlan{};
}

void RenderGraph::Shutdown(rhi::Device& device) {
    Reset();
    hasCachedPlan_ = false;
    cachedPlan_ = CompiledPlan{};
    if (ownedTransientPool_.IsValid()) {
        (void)device.Destroy(ownedTransientPool_);
        ownedTransientPool_ = {};
    }
    boundDevice_ = nullptr;
}

void RenderGraph::SetTransientPool(rhi::Handle<rhi::TransientResourcePool> externalPool) {
    externalTransientPool_ = externalPool;
}

uint32_t RenderGraph::CreateTransientTexture(const rhi::TextureDesc& desc) {
    VirtualResourceNode node{};
    node.kind = ResourceKind::TransientTexture;
    node.texDesc = desc;
    node.texDesc.memory = rhi::MemoryType::GpuOnly;
    node.texDesc.sharing = rhi::SharingMode::Exclusive;
    node.texDesc.initialState = rhi::ResourceState::Undefined;
    node.initialState = rhi::ResourceState::Undefined;
    node.finalState = rhi::ResourceState::Undefined;
    uint32_t id = static_cast<uint32_t>(resources_.size());
    resources_.push_back(std::move(node));
    isCompiled_ = false;
    return id;
}

uint32_t RenderGraph::CreateTransientBuffer(const rhi::BufferDesc& desc) {
    VirtualResourceNode node{};
    node.kind = ResourceKind::TransientBuffer;
    node.bufDesc = desc;
    node.bufDesc.memory = rhi::MemoryType::GpuOnly;
    node.bufDesc.sharing = rhi::SharingMode::Exclusive;
    node.bufDesc.initialState = rhi::ResourceState::Undefined;
    node.initialState = rhi::ResourceState::Undefined;
    node.finalState = rhi::ResourceState::Undefined;
    uint32_t id = static_cast<uint32_t>(resources_.size());
    resources_.push_back(std::move(node));
    isCompiled_ = false;
    return id;
}

uint32_t RenderGraph::ImportExternalTexture(rhi::Handle<rhi::Texture> tex,
                                            rhi::ResourceState initialState,
                                            rhi::ResourceState finalState) {
    VirtualResourceNode node{};
    node.kind = ResourceKind::ExternalTexture;
    node.externalTex = tex;
    node.initialState = initialState;
    node.finalState = finalState;
    uint32_t id = static_cast<uint32_t>(resources_.size());
    resources_.push_back(std::move(node));
    isCompiled_ = false;
    return id;
}

uint32_t RenderGraph::ImportExternalBuffer(rhi::Handle<rhi::Buffer> buf,
                                           rhi::ResourceState initialState,
                                           rhi::ResourceState finalState) {
    VirtualResourceNode node{};
    node.kind = ResourceKind::ExternalBuffer;
    node.externalBuf = buf;
    node.initialState = initialState;
    node.finalState = finalState;
    uint32_t id = static_cast<uint32_t>(resources_.size());
    resources_.push_back(std::move(node));
    isCompiled_ = false;
    return id;
}

void RenderGraph::AddPass(const char* name, rhi::QueueType queue,
                          std::span<const PassResourceUsage> usages,
                          std::function<void(rhi::CommandList&)> recordFn) {
    AddPass(
        name, queue, usages,
        [fn = std::move(recordFn)](rhi::CommandList& cl, const RenderGraphPassResources&) {
            if (fn) fn(cl);
        },
        false);
}

void RenderGraph::AddPass(
    const char* name, rhi::QueueType queue, std::span<const PassResourceUsage> usages,
    std::function<void(rhi::CommandList&, const RenderGraphPassResources&)> recordFn,
    bool hasSideEffects) {
    PassNode p{};
    p.name = name ? name : "UnnamedPass";
    p.requestedQueue = queue;
    p.usages.assign(usages.begin(), usages.end());
    p.recordFn = std::move(recordFn);
    p.hasSideEffects = hasSideEffects;
    passes_.push_back(std::move(p));
    isCompiled_ = false;
}

std::pair<rhi::ResourceState, bool> RenderGraph::MapAccess(ResourceAccess access) {
    switch (access) {
        case ResourceAccess::ReadSampled:
            return {rhi::ResourceState::ShaderRead, false};
        case ResourceAccess::ReadUniform:
            return {rhi::ResourceState::ConstantBuffer, false};
        case ResourceAccess::ReadStorage:
            return {rhi::ResourceState::StorageRead, false};
        case ResourceAccess::ReadVertex:
            return {rhi::ResourceState::VertexBuffer, false};
        case ResourceAccess::ReadIndex:
            return {rhi::ResourceState::IndexBuffer, false};
        case ResourceAccess::ReadIndirectArgs:
            return {rhi::ResourceState::IndirectArgument, false};
        case ResourceAccess::WriteRenderTarget:
            return {rhi::ResourceState::RenderTarget, true};
        case ResourceAccess::WriteDepthStencil:
            return {rhi::ResourceState::DepthReadWrite, true};
        case ResourceAccess::ReadDepthStencil:
            return {rhi::ResourceState::DepthRead, false};
        case ResourceAccess::WriteStorage:
            return {rhi::ResourceState::StorageWrite, true};
        case ResourceAccess::ReadWriteStorage:
            return {rhi::ResourceState::StorageReadWrite, true};
        case ResourceAccess::CopySrc:
            return {rhi::ResourceState::CopySrc, false};
        case ResourceAccess::CopyDst:
            return {rhi::ResourceState::CopyDst, true};
    }
    return {rhi::ResourceState::Common, false};
}

uint64_t RenderGraph::ComputeTopologySignature() const {
    uint64_t sig = 0x9e3779b97f4a7c15ULL;
    HashCombine(sig, resources_.size());
    for (const auto& r : resources_) {
        HashCombine(sig, static_cast<uint64_t>(r.kind));
        HashCombine(sig, static_cast<uint64_t>(r.initialState));
        HashCombine(sig, static_cast<uint64_t>(r.finalState));
        if (r.kind == ResourceKind::TransientTexture) {
            HashCombine(sig, static_cast<uint64_t>(r.texDesc.format));
            HashCombine(sig, r.texDesc.extent.width);
            HashCombine(sig, r.texDesc.extent.height);
            HashCombine(sig, r.texDesc.extent.depth);
            HashCombine(sig, static_cast<uint64_t>(r.texDesc.usage));
        } else if (r.kind == ResourceKind::TransientBuffer) {
            HashCombine(sig, r.bufDesc.size);
            HashCombine(sig, static_cast<uint64_t>(r.bufDesc.usage));
        }
    }
    HashCombine(sig, passes_.size());
    for (const auto& p : passes_) {
        HashCombine(sig, static_cast<uint64_t>(p.requestedQueue));
        HashCombine(sig, p.hasSideEffects ? 1ULL : 0ULL);
        HashCombine(sig, p.usages.size());
        for (const auto& u : p.usages) {
            HashCombine(sig, u.virtualResourceId);
            HashCombine(sig, static_cast<uint64_t>(u.access));
            HashCombine(sig, u.range.baseMip);
            HashCombine(sig, u.range.mipCount);
            HashCombine(sig, u.range.baseArrayLayer);
            HashCombine(sig, u.range.arrayLayerCount);
        }
    }
    return sig;
}

rhi::Result RenderGraph::Compile(rhi::Device& device) {
    boundDevice_ = &device;

    // 1. 校验资源 ID 与句柄合法性
    for (size_t ri = 0; ri < resources_.size(); ++ri) {
        const auto& rn = resources_[ri];
        if (rn.kind == ResourceKind::ExternalTexture && !rn.externalTex.IsValid()) {
            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                        "Imported external texture handle is invalid");
        }
        if (rn.kind == ResourceKind::ExternalBuffer && !rn.externalBuf.IsValid()) {
            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                        "Imported external buffer handle is invalid");
        }
        if (rn.kind == ResourceKind::TransientTexture &&
            rhi::Has(rn.texDesc.usage, rhi::TextureUsage::Present)) {
            return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                        "Transient texture cannot carry Present usage");
        }
    }

    for (const auto& p : passes_) {
        for (const auto& u : p.usages) {
            if (u.virtualResourceId >= resources_.size()) {
                return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                            "PassResourceUsage references invalid virtualResourceId");
            }
            const auto& rn = resources_[u.virtualResourceId];
            bool isTex = (rn.kind == ResourceKind::TransientTexture ||
                          rn.kind == ResourceKind::ExternalTexture);
            if (!isTex && (u.access == ResourceAccess::WriteRenderTarget ||
                           u.access == ResourceAccess::WriteDepthStencil ||
                           u.access == ResourceAccess::ReadDepthStencil ||
                           u.access == ResourceAccess::ReadSampled)) {
                return rhi::Result::Failure(rhi::ErrorCode::ValidationFailed,
                                            "Texture-only ResourceAccess applied to buffer");
            }
            if (isTex && (u.access == ResourceAccess::ReadVertex ||
                          u.access == ResourceAccess::ReadIndex ||
                          u.access == ResourceAccess::ReadIndirectArgs ||
                          u.access == ResourceAccess::ReadUniform)) {
                return rhi::Result::Failure(rhi::ErrorCode::ValidationFailed,
                                            "Buffer-only ResourceAccess applied to texture");
            }
        }
    }

    // 拓扑签名命中时直接复用已编译计划（7.3）
    const uint64_t sig = ComputeTopologySignature();
    if (hasCachedPlan_ && cachedPlan_.signature == sig) {
        plan_ = cachedPlan_;
        isCompiled_ = true;
        stats_.totalPasses = static_cast<uint32_t>(passes_.size());
        stats_.livePasses = static_cast<uint32_t>(plan_.passes.size());
        stats_.culledPasses = stats_.totalPasses - stats_.livePasses;
        stats_.submissionBatches = static_cast<uint32_t>(plan_.batches.size());
        stats_.emittedBarriers = plan_.emittedBarriers;
        stats_.redundantBarriersEliminated = plan_.redundantEliminated;
        stats_.compiledCacheHit = true;
        return rhi::Result::Success();
    }

    const uint32_t numPasses = static_cast<uint32_t>(passes_.size());
    const uint32_t numRes = static_cast<uint32_t>(resources_.size());

    // 2. 建立数据依赖边（RAW / WAW / WAR）与反向生产者边（用于死通道剔除）
    std::vector<std::vector<uint32_t>> adj(numPasses);
    std::vector<std::vector<uint32_t>> dataProducers(numPasses);
    std::vector<int32_t> lastWriter(numRes, -1);
    std::vector<std::vector<uint32_t>> readersSinceWrite(numRes);

    auto addEdge = [&](uint32_t from, uint32_t to) {
        if (from == to) return;
        auto& vec = adj[from];
        if (std::find(vec.begin(), vec.end(), to) == vec.end()) {
            vec.push_back(to);
        }
    };
    auto addProducer = [&](uint32_t consumer, uint32_t producer) {
        if (consumer == producer) return;
        auto& vec = dataProducers[consumer];
        if (std::find(vec.begin(), vec.end(), producer) == vec.end()) {
            vec.push_back(producer);
        }
    };

    for (uint32_t pi = 0; pi < numPasses; ++pi) {
        for (const auto& u : passes_[pi].usages) {
            const uint32_t rid = u.virtualResourceId;
            if (IsWriteAccess(u.access)) {
                if (lastWriter[rid] >= 0) {
                    uint32_t lw = static_cast<uint32_t>(lastWriter[rid]);
                    addEdge(lw, pi);
                    addProducer(pi, lw);
                }
                for (uint32_t rPass : readersSinceWrite[rid]) {
                    addEdge(rPass, pi);
                }
                readersSinceWrite[rid].clear();
                lastWriter[rid] = static_cast<int32_t>(pi);
            } else {
                if (lastWriter[rid] >= 0) {
                    uint32_t lw = static_cast<uint32_t>(lastWriter[rid]);
                    addEdge(lw, pi);
                    addProducer(pi, lw);
                }
                readersSinceWrite[rid].push_back(pi);
            }
        }
    }

    // 3. 反向可达性分析：保留所有写外部导入资源或显式标记副作用的根通道及其上游生产者
    std::vector<bool> live(numPasses, false);
    std::queue<uint32_t> bfs;
    for (uint32_t pi = 0; pi < numPasses; ++pi) {
        bool isRoot = passes_[pi].hasSideEffects;
        if (!isRoot) {
            for (const auto& u : passes_[pi].usages) {
                const auto& rn = resources_[u.virtualResourceId];
                bool isExternal = (rn.kind == ResourceKind::ExternalTexture ||
                                   rn.kind == ResourceKind::ExternalBuffer);
                if (isExternal && IsWriteAccess(u.access)) {
                    isRoot = true;
                    break;
                }
            }
        }
        if (isRoot) {
            live[pi] = true;
            bfs.push(pi);
        }
    }
    while (!bfs.empty()) {
        uint32_t cur = bfs.front();
        bfs.pop();
        for (uint32_t prod : dataProducers[cur]) {
            if (!live[prod]) {
                live[prod] = true;
                bfs.push(prod);
            }
        }
    }

    // 4. 在存活子图上执行确定性 Kahn 拓扑排序
    std::vector<uint32_t> indegree(numPasses, 0);
    uint32_t liveCount = 0;
    for (uint32_t u = 0; u < numPasses; ++u) {
        if (!live[u]) continue;
        ++liveCount;
        for (uint32_t v : adj[u]) {
            if (live[v]) ++indegree[v];
        }
    }

    std::priority_queue<uint32_t, std::vector<uint32_t>, std::greater<uint32_t>> ready;
    for (uint32_t u = 0; u < numPasses; ++u) {
        if (live[u] && indegree[u] == 0) ready.push(u);
    }

    std::vector<uint32_t> sortedLive;
    sortedLive.reserve(liveCount);
    while (!ready.empty()) {
        uint32_t u = ready.top();
        ready.pop();
        sortedLive.push_back(u);
        for (uint32_t v : adj[u]) {
            if (!live[v]) continue;
            if (--indegree[v] == 0) ready.push(v);
        }
    }
    if (sortedLive.size() != liveCount) {
        return rhi::Result::Failure(rhi::ErrorCode::ValidationFailed,
                                    "Cycle detected in RenderGraph pass dependencies");
    }

    // 5. 计算瞬态资源的 1-indexed [firstUse, lastUse] 生存区间（C-10）
    CompiledPlan built{};
    built.signature = sig;
    built.lifetimes.resize(numRes);

    auto resolveQueue = [&](rhi::QueueType req) -> rhi::QueueType {
        if (req == rhi::QueueType::Compute) {
            if (!device.GetCaps().computeQueue || !device.GetQueue(rhi::QueueType::Compute)) {
                return rhi::QueueType::Graphics;
            }
        } else if (req == rhi::QueueType::Copy) {
            if (!device.GetCaps().copyQueue || !device.GetQueue(rhi::QueueType::Copy)) {
                return rhi::QueueType::Graphics;
            }
        }
        return req;
    };

    built.passes.resize(sortedLive.size());
    for (size_t idx = 0; idx < sortedLive.size(); ++idx) {
        const uint32_t origIdx = sortedLive[idx];
        const uint32_t passNumber1Based = static_cast<uint32_t>(idx + 1);
        built.passes[idx].originalPassIndex = origIdx;
        built.passes[idx].resolvedQueue = resolveQueue(passes_[origIdx].requestedQueue);

        for (const auto& u : passes_[origIdx].usages) {
            auto& lt = built.lifetimes[u.virtualResourceId];
            if (!lt.isLive) {
                lt.isLive = true;
                lt.firstUse = passNumber1Based;
                lt.lastUse = passNumber1Based;
            } else {
                lt.firstUse = std::min(lt.firstUse, passNumber1Based);
                lt.lastUse = std::max(lt.lastUse, passNumber1Based);
            }
        }
    }

    // 6. 推导两阶段状态转换与批处理屏障（折叠连续相同只读状态，保留 WAW 强同步 C-08，闭合外部状态 C-09）
    struct TrackState {
        rhi::ResourceState state = rhi::ResourceState::Undefined;
        bool lastWasWrite = false;
    };
    std::vector<TrackState> curStates(numRes);
    for (uint32_t rid = 0; rid < numRes; ++rid) {
        curStates[rid].state = resources_[rid].initialState;
        curStates[rid].lastWasWrite = false;
    }

    for (size_t idx = 0; idx < built.passes.size(); ++idx) {
        auto& cp = built.passes[idx];
        const auto& pn = passes_[cp.originalPassIndex];
        for (const auto& u : pn.usages) {
            auto [targetState, isWrite] = MapAccess(u.access);
            auto& st = curStates[u.virtualResourceId];

            if (st.state == targetState && !st.lastWasWrite && !isWrite) {
                // 连续只读相同状态：安全折叠冗余屏障（7.3）
                ++built.redundantEliminated;
                continue;
            }

            bool needWawBarrier =
                isWrite && (st.state == targetState) && IsUnorderedOrCopyWriteState(targetState);
            if (st.state != targetState || st.lastWasWrite || isWrite || needWawBarrier) {
                PlannedBarrier pb{};
                pb.virtualResourceId = u.virtualResourceId;
                pb.range = u.range;
                pb.before = st.state;
                pb.after = targetState;
                cp.preBarriers.push_back(pb);
                ++built.emittedBarriers;
            }
            st.state = targetState;
            st.lastWasWrite = isWrite;
        }
    }

    // 闭合所有外部导入资源的 finalState（即使全部消费者 Pass 被剔除仍严格闭合 C-09）
    for (uint32_t rid = 0; rid < numRes; ++rid) {
        const auto& rn = resources_[rid];
        bool isExt =
            (rn.kind == ResourceKind::ExternalTexture || rn.kind == ResourceKind::ExternalBuffer);
        if (!isExt) continue;
        if (curStates[rid].state != rn.finalState) {
            PlannedBarrier pb{};
            pb.virtualResourceId = rid;
            pb.before = curStates[rid].state;
            pb.after = rn.finalState;
            built.epilogueBarriers.push_back(pb);
            ++built.emittedBarriers;
            curStates[rid].state = rn.finalState;
            curStates[rid].lastWasWrite = false;
        }
    }

    // 7. 按队列类型划分连续提交批次（自动插入跨队列 waitPreviousBatch）
    for (size_t idx = 0; idx < built.passes.size(); ++idx) {
        rhi::QueueType q = built.passes[idx].resolvedQueue;
        if (built.batches.empty() || built.batches.back().queue != q) {
            SubmissionBatch batch{};
            batch.queue = q;
            batch.firstCompiledPass = static_cast<uint32_t>(idx);
            batch.passCount = 1;
            batch.waitPreviousBatch = !built.batches.empty();
            built.batches.push_back(batch);
        } else {
            ++built.batches.back().passCount;
        }
    }

    plan_ = built;
    cachedPlan_ = std::move(built);
    hasCachedPlan_ = true;
    isCompiled_ = true;

    stats_.totalPasses = numPasses;
    stats_.livePasses = static_cast<uint32_t>(plan_.passes.size());
    stats_.culledPasses = stats_.totalPasses - stats_.livePasses;
    stats_.submissionBatches = static_cast<uint32_t>(plan_.batches.size());
    stats_.emittedBarriers = plan_.emittedBarriers;
    stats_.redundantBarriersEliminated = plan_.redundantEliminated;
    stats_.compiledCacheHit = false;
    return rhi::Result::Success();
}

rhi::BarrierDesc RenderGraph::MaterializeBarrier(const PlannedBarrier& pb,
                                                 const RenderGraphPassResources& res) {
    rhi::BarrierDesc bd{};
    bd.buffer = res.GetBuffer(pb.virtualResourceId);
    bd.texture = res.GetTexture(pb.virtualResourceId);
    bd.range = pb.range;
    bd.before = pb.before;
    bd.after = pb.after;
    return bd;
}

rhi::Result RenderGraph::Execute(rhi::Device& device, rhi::CommandContext& ctx,
                                 rhi::SubmissionToken* outLastToken) {
    rhi::CommandContext* ptr = &ctx;
    std::span<rhi::CommandContext* const> single(&ptr, 1);
    return ExecuteParallel(device, single, outLastToken);
}

rhi::Result RenderGraph::ExecuteParallel(rhi::Device& device,
                                         std::span<rhi::CommandContext* const> contexts,
                                         rhi::SubmissionToken* outLastToken) {
    if (outLastToken) *outLastToken = {};
    if (contexts.empty() || !contexts[0]) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "ExecuteParallel requires at least one valid CommandContext");
    }
    if (!isCompiled_) {
        rhi::Result cr = Compile(device);
        if (!cr.ok()) return cr;
    }

    const uint32_t numRes = static_cast<uint32_t>(resources_.size());
    const uint32_t numLivePasses = static_cast<uint32_t>(plan_.passes.size());

    // 若没有任何存活 Pass 且也无外部闭合屏障，则无需提交
    if (numLivePasses == 0 && plan_.epilogueBarriers.empty()) {
        return rhi::Result::Success();
    }

    // 1. 准备瞬态资源分配（优先通过 TransientResourcePool 进行内存别名，否则回退独立资源）
    rhi::TransientResourcePool* transientPool = nullptr;
    if (numLivePasses > 0 && device.GetCaps().memoryAliasing) {
        rhi::Handle<rhi::TransientResourcePool> poolHandle = externalTransientPool_;
        if (!poolHandle.IsValid()) {
            if (!ownedTransientPool_.IsValid()) {
                rhi::TransientPoolDesc tpDesc{};
                tpDesc.debugName = "RenderGraphTransientPool";
                (void)device.CreateTransientPool(tpDesc, ownedTransientPool_);
            }
            poolHandle = ownedTransientPool_;
        }
        if (poolHandle.IsValid()) {
            transientPool = device.GetTransientPool(poolHandle);
        }
    }

    if (transientPool) {
        transientPool->BeginFrame(++executionFrameCounter_);
        rhi::Result dr = transientPool->DeclarePasses(numLivePasses);
        if (!dr.ok()) return dr;
    }

    RenderGraphPassResources passRes{};
    passRes.textures_.resize(numRes);
    passRes.textureViews_.resize(numRes);
    passRes.buffers_.resize(numRes);

    std::vector<rhi::Handle<rhi::Texture>> fallbackTextures;
    std::vector<rhi::Handle<rhi::Buffer>> fallbackBuffers;
    std::vector<rhi::Handle<rhi::TextureView>> tempViews;

    auto cleanupTempResources = [&]() {
        for (auto vh : tempViews) (void)device.Destroy(vh);
        tempViews.clear();
        for (auto th : fallbackTextures) (void)device.Destroy(th);
        fallbackTextures.clear();
        for (auto bh : fallbackBuffers) (void)device.Destroy(bh);
        fallbackBuffers.clear();
        if (transientPool) {
            stats_.transientPeakBytes = transientPool->GetPeakBytes();
            (void)transientPool->EndFrame();
        }
    };

    for (uint32_t rid = 0; rid < numRes; ++rid) {
        const auto& rn = resources_[rid];
        const auto& lt = plan_.lifetimes[rid];
        if (rn.kind == ResourceKind::ExternalTexture) {
            passRes.textures_[rid] = rn.externalTex;
        } else if (rn.kind == ResourceKind::ExternalBuffer) {
            passRes.buffers_[rid] = rn.externalBuf;
        } else if (rn.kind == ResourceKind::TransientTexture && lt.isLive) {
            rhi::Handle<rhi::Texture> th{};
            if (transientPool) {
                rhi::TransientTextureDesc ttd{rn.texDesc, lt.firstUse, lt.lastUse};
                rhi::Result ar = transientPool->AcquireTexture(ttd, th);
                if (!ar.ok()) {
                    cleanupTempResources();
                    return ar;
                }
            } else {
                rhi::Result ar = device.CreateTexture(rn.texDesc, th);
                if (!ar.ok()) {
                    cleanupTempResources();
                    return ar;
                }
                fallbackTextures.push_back(th);
            }
            passRes.textures_[rid] = th;
        } else if (rn.kind == ResourceKind::TransientBuffer && lt.isLive) {
            rhi::Handle<rhi::Buffer> bh{};
            if (transientPool) {
                rhi::TransientBufferDesc tbd{rn.bufDesc, lt.firstUse, lt.lastUse};
                rhi::Result ar = transientPool->AcquireBuffer(tbd, bh);
                if (!ar.ok()) {
                    cleanupTempResources();
                    return ar;
                }
            } else {
                rhi::Result ar = device.CreateBuffer(rn.bufDesc, bh);
                if (!ar.ok()) {
                    cleanupTempResources();
                    return ar;
                }
                fallbackBuffers.push_back(bh);
            }
            passRes.buffers_[rid] = bh;
        }

        // 为活跃纹理建立默认视图，方便 Pass 直接作为附件或采样视图绑定
        if (passRes.textures_[rid].IsValid()) {
            rhi::TextureInfo ti = device.GetTextureInfo(passRes.textures_[rid]);
            if (ti.format != rhi::Format::Undefined) {
                rhi::TextureViewDesc tvd{};
                tvd.texture = passRes.textures_[rid];
                tvd.viewType = DefaultViewTypeForTexture(ti.type, ti.arrayLayers);
                tvd.format = ti.format;
                tvd.aspect = rhi::TextureAspect::All;
                tvd.baseMip = 0;
                tvd.mipCount = 1;
                tvd.baseArrayLayer = 0;
                tvd.arrayLayerCount = ti.arrayLayers;
                rhi::Handle<rhi::TextureView> vh{};
                if (device.CreateTextureView(tvd, vh).ok()) {
                    passRes.textureViews_[rid] = vh;
                    tempViews.push_back(vh);
                }
            }
        }
    }

    // 特殊情况：全部 Pass 被剔除但外部导入资源需要闭合 finalState（C-09）
    if (numLivePasses == 0) {
        rhi::CommandListDesc clDesc{};
        clDesc.queueType = rhi::QueueType::Graphics;
        clDesc.automaticBarriers = rhi::AutomaticBarrierMode::Disabled;
        clDesc.debugName = "RenderGraphEpilogue";
        rhi::Handle<rhi::CommandList> clH{};
        rhi::Result r = contexts[0]->AcquireCommandList(clDesc, clH);
        if (!r.ok()) {
            cleanupTempResources();
            return r;
        }
        rhi::CommandList* cl = device.GetCommandList(clH);
        r = cl->Begin();
        if (!r.ok()) {
            cleanupTempResources();
            return r;
        }
        std::vector<rhi::BarrierDesc> bds;
        bds.reserve(plan_.epilogueBarriers.size());
        for (const auto& pb : plan_.epilogueBarriers) {
            bds.push_back(MaterializeBarrier(pb, passRes));
        }
        cl->ResourceBarriers(bds);
        r = cl->End();
        if (!r.ok()) {
            cleanupTempResources();
            return r;
        }
        rhi::Queue* q = device.GetQueue(rhi::QueueType::Graphics);
        std::span<rhi::CommandList* const> lists(&cl, 1);
        rhi::SubmissionToken tok{};
        r = q->Submit({lists, {}, "RenderGraphEpilogue"}, &tok);
        (void)contexts[0]->FinalizeAndTrack(clH, tok);
        cleanupTempResources();
        if (r.ok() && outLastToken) *outLastToken = tok;
        return r;
    }

    // 推进 TransientResourcePool 的 Pass 计数生命周期
    if (transientPool) {
        for (uint32_t i = 0; i < numLivePasses; ++i) {
            (void)transientPool->BeginPass();
            transientPool->EndPass();
        }
    }

    // 2. 录制每个存活 Pass（单上下文顺序录制，或多上下文多线程并行录制）
    std::vector<rhi::Handle<rhi::CommandList>> passCmdHandles(numLivePasses);
    std::vector<rhi::CommandList*> passCmdPtrs(numLivePasses, nullptr);
    std::vector<size_t> passCtxIndex(numLivePasses, 0);
    std::vector<rhi::Result> passResults(numLivePasses, rhi::Result::Success());

    auto recordSinglePass = [&](uint32_t liveIdx, size_t ctxIdx) {
        rhi::CommandContext* c = contexts[ctxIdx];
        const auto& cp = plan_.passes[liveIdx];
        const auto& pn = passes_[cp.originalPassIndex];

        rhi::CommandListDesc clDesc{};
        clDesc.queueType = cp.resolvedQueue;
        clDesc.automaticBarriers = rhi::AutomaticBarrierMode::Disabled;
        clDesc.debugName = pn.name.c_str();

        rhi::Handle<rhi::CommandList> clH{};
        rhi::Result r = c->AcquireCommandList(clDesc, clH);
        if (!r.ok()) {
            passResults[liveIdx] = r;
            return;
        }
        passCmdHandles[liveIdx] = clH;
        passCtxIndex[liveIdx] = ctxIdx;
        rhi::CommandList* cl = device.GetCommandList(clH);
        passCmdPtrs[liveIdx] = cl;

        r = cl->Begin();
        if (!r.ok()) {
            passResults[liveIdx] = r;
            return;
        }
        cl->BeginDebugLabel(pn.name.c_str());

        if (!cp.preBarriers.empty()) {
            std::vector<rhi::BarrierDesc> bds;
            bds.reserve(cp.preBarriers.size());
            for (const auto& pb : cp.preBarriers) {
                bds.push_back(MaterializeBarrier(pb, passRes));
            }
            cl->ResourceBarriers(bds);
        }

        if (pn.recordFn) {
            pn.recordFn(*cl, passRes);
        }

        // 若是最后一个 Graphics Pass，顺带合入外部导入资源收尾屏障
        if (liveIdx + 1 == numLivePasses && cp.resolvedQueue == rhi::QueueType::Graphics &&
            !plan_.epilogueBarriers.empty()) {
            std::vector<rhi::BarrierDesc> ebds;
            ebds.reserve(plan_.epilogueBarriers.size());
            for (const auto& pb : plan_.epilogueBarriers) {
                ebds.push_back(MaterializeBarrier(pb, passRes));
            }
            cl->ResourceBarriers(ebds);
        }

        cl->EndDebugLabel();
        passResults[liveIdx] = cl->End();
    };

    if (contexts.size() == 1 || numLivePasses == 1) {
        for (uint32_t i = 0; i < numLivePasses; ++i) {
            recordSinglePass(i, 0);
        }
    } else {
        const size_t workerCount = std::min<size_t>(contexts.size(), numLivePasses);
        std::vector<std::thread> workers;
        workers.reserve(workerCount);
        for (size_t w = 0; w < workerCount; ++w) {
            workers.emplace_back([&, w]() {
                for (uint32_t i = static_cast<uint32_t>(w); i < numLivePasses;
                     i += static_cast<uint32_t>(workerCount)) {
                    recordSinglePass(i, w);
                }
            });
        }
        for (auto& t : workers) t.join();
    }

    for (uint32_t i = 0; i < numLivePasses; ++i) {
        if (!passResults[i].ok()) {
            for (uint32_t j = 0; j < numLivePasses; ++j) {
                if (passCmdHandles[j].IsValid()) {
                    (void)contexts[passCtxIndex[j]]->FinalizeAndTrack(passCmdHandles[j], {});
                }
            }
            cleanupTempResources();
            return passResults[i];
        }
    }

    // 3. 主线程按拓扑批次有序提交，跨队列自动注入 waitTokens
    rhi::SubmissionToken prevBatchToken{};
    for (const auto& batch : plan_.batches) {
        rhi::Queue* q = device.GetQueue(batch.queue);
        if (!q) {
            cleanupTempResources();
            return rhi::Result::Failure(rhi::ErrorCode::Unsupported, "Batch Queue unavailable");
        }

        std::vector<rhi::CommandList*> cmdPtrs;
        cmdPtrs.reserve(batch.passCount);
        for (uint32_t k = 0; k < batch.passCount; ++k) {
            cmdPtrs.push_back(passCmdPtrs[batch.firstCompiledPass + k]);
        }

        std::vector<rhi::SubmissionToken> waits;
        if (batch.waitPreviousBatch && prevBatchToken.IsValid()) {
            waits.push_back(prevBatchToken);
        }

        rhi::SubmissionToken batchTok{};
        rhi::Result sr = q->Submit({cmdPtrs, waits, "RenderGraphBatch"}, &batchTok);
        for (uint32_t k = 0; k < batch.passCount; ++k) {
            uint32_t pIdx = batch.firstCompiledPass + k;
            (void)contexts[passCtxIndex[pIdx]]->FinalizeAndTrack(passCmdHandles[pIdx], batchTok);
        }
        if (!sr.ok()) {
            cleanupTempResources();
            return sr;
        }
        prevBatchToken = batchTok;
    }

    // 若最后一个 Pass 不在 Graphics 队列且仍有外部纹理需在 Graphics 闭合（如 Present），补发收尾批次
    if (!plan_.epilogueBarriers.empty() &&
        plan_.passes.back().resolvedQueue != rhi::QueueType::Graphics) {
        rhi::CommandListDesc clDesc{};
        clDesc.queueType = rhi::QueueType::Graphics;
        clDesc.automaticBarriers = rhi::AutomaticBarrierMode::Disabled;
        clDesc.debugName = "RenderGraphPresentEpilogue";
        rhi::Handle<rhi::CommandList> clH{};
        rhi::Result r = contexts[0]->AcquireCommandList(clDesc, clH);
        if (r.ok()) {
            rhi::CommandList* cl = device.GetCommandList(clH);
            if (cl->Begin().ok()) {
                std::vector<rhi::BarrierDesc> ebds;
                for (const auto& pb : plan_.epilogueBarriers) {
                    ebds.push_back(MaterializeBarrier(pb, passRes));
                }
                cl->ResourceBarriers(ebds);
                (void)cl->End();
                std::span<rhi::CommandList* const> lists(&cl, 1);
                std::vector<rhi::SubmissionToken> waits;
                if (prevBatchToken.IsValid()) waits.push_back(prevBatchToken);
                rhi::SubmissionToken epTok{};
                r = device.GetQueue(rhi::QueueType::Graphics)
                        ->Submit({lists, waits, "RenderGraphPresentEpilogue"}, &epTok);
                (void)contexts[0]->FinalizeAndTrack(clH, epTok);
                if (r.ok()) prevBatchToken = epTok;
            }
        }
    }

    cleanupTempResources();
    if (outLastToken) *outLastToken = prevBatchToken;
    return rhi::Result::Success();
}

LifetimeInterval RenderGraph::GetResourceLifetime(uint32_t virtualResourceId) const {
    if (!isCompiled_ || virtualResourceId >= plan_.lifetimes.size()) return {};
    return plan_.lifetimes[virtualResourceId];
}

std::vector<std::string> RenderGraph::GetCompiledPassNames() const {
    std::vector<std::string> names;
    if (!isCompiled_) return names;
    names.reserve(plan_.passes.size());
    for (const auto& cp : plan_.passes) {
        names.push_back(passes_[cp.originalPassIndex].name);
    }
    return names;
}

}  // namespace renderer::graph
