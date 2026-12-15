#include "renderer/graph/render_graph.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <queue>
#include <sstream>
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
        case ResourceAccess::WriteAccelerationStructure:
        case ResourceAccess::CopyDst:
            return true;
        default:
            return false;
    }
}

bool IsUnorderedOrCopyWriteState(rhi::ResourceState st) noexcept {
    return st == rhi::ResourceState::StorageWrite ||
           st == rhi::ResourceState::StorageReadWrite ||
           st == rhi::ResourceState::AccelerationStructureWrite ||
           st == rhi::ResourceState::CopyDst;
}

bool IsStateValidOnQueue(rhi::ResourceState st, rhi::QueueType queue) noexcept {
    if (queue == rhi::QueueType::Copy) {
        return st == rhi::ResourceState::Undefined || st == rhi::ResourceState::Common ||
               st == rhi::ResourceState::CopySrc || st == rhi::ResourceState::CopyDst;
    }
    if (queue == rhi::QueueType::Compute) {
        return st != rhi::ResourceState::RenderTarget && st != rhi::ResourceState::DepthRead &&
               st != rhi::ResourceState::DepthWrite &&
               st != rhi::ResourceState::DepthReadWrite &&
               st != rhi::ResourceState::ResolveSrc && st != rhi::ResourceState::ResolveDst &&
               st != rhi::ResourceState::Present && st != rhi::ResourceState::VertexBuffer &&
               st != rhi::ResourceState::IndexBuffer &&
               st != rhi::ResourceState::AccelerationStructureWrite;
    }
    return true;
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

rhi::Handle<rhi::AccelerationStructure> RenderGraphPassResources::GetAccelerationStructure(
    uint32_t id) const {
    return (id < accelStructs_.size()) ? accelStructs_[id]
                                       : rhi::Handle<rhi::AccelerationStructure>{};
}

struct RenderGraph::RecordWorkerPool {
    std::vector<std::thread> threads;
    std::mutex mutex;
    std::condition_variable cvWork;
    std::condition_variable cvDone;
    std::function<void(size_t)> taskFn;
    uint64_t epoch = 0;
    size_t activeWorkers = 0;
    size_t remaining = 0;
    bool stop = false;

    ~RecordWorkerPool() { Shutdown(); }

    void EnsureThreads(size_t bgThreadCount) {
        if (threads.size() >= bgThreadCount) return;
        const size_t oldCount = threads.size();
        threads.reserve(bgThreadCount);
        for (size_t idx = oldCount; idx < bgThreadCount; ++idx) {
            const size_t workerSlice = idx + 1;  // Main thread executes slice 0
            threads.emplace_back([this, workerSlice]() {
                uint64_t seenEpoch = 0;
                for (;;) {
                    std::function<void(size_t)> fn;
                    {
                        std::unique_lock<std::mutex> lk(mutex);
                        cvWork.wait(lk, [&]() { return stop || epoch > seenEpoch; });
                        if (stop) return;
                        seenEpoch = epoch;
                        if (workerSlice < activeWorkers) {
                            fn = taskFn;
                        }
                    }
                    if (fn) {
                        fn(workerSlice);
                        std::lock_guard<std::mutex> lk(mutex);
                        if (--remaining == 0) {
                            cvDone.notify_one();
                        }
                    }
                }
            });
        }
    }

    void Run(size_t totalWorkers, const std::function<void(size_t)>& fn) {
        if (totalWorkers <= 1) {
            fn(0);
            return;
        }
        EnsureThreads(totalWorkers - 1);
        {
            std::lock_guard<std::mutex> lk(mutex);
            taskFn = fn;
            activeWorkers = totalWorkers;
            remaining = totalWorkers - 1;
            ++epoch;
        }
        cvWork.notify_all();
        // Main thread participates as worker 0 (zero wasted wake-up!)
        fn(0);
        {
            std::unique_lock<std::mutex> lk(mutex);
            cvDone.wait(lk, [&]() { return remaining == 0; });
            taskFn = nullptr;
        }
    }

    void Shutdown() {
        if (threads.empty()) return;
        {
            std::lock_guard<std::mutex> lk(mutex);
            stop = true;
            ++epoch;
        }
        cvWork.notify_all();
        for (auto& t : threads) {
            if (t.joinable()) t.join();
        }
        threads.clear();
        stop = false;
    }
};

void RenderGraph::DestroyCachedDefaultViews(rhi::Device& device) {
    for (auto& [_, entry] : defaultViewCache_) {
        if (entry.view.IsValid()) {
            (void)device.Destroy(entry.view);
        }
    }
    defaultViewCache_.clear();
}

void RenderGraph::PruneStaleDefaultViews(rhi::Device& device, uint64_t currentFrame) {
    for (auto it = defaultViewCache_.begin(); it != defaultViewCache_.end();) {
        const auto& e = it->second;
        const bool expired = (currentFrame > e.lastUsedFrame + 60ull);
        const bool dead =
            expired || (device.GetTextureInfo(e.texture).format == rhi::Format::Undefined);
        if (dead) {
            if (e.view.IsValid()) (void)device.Destroy(e.view);
            it = defaultViewCache_.erase(it);
        } else {
            ++it;
        }
    }
}

RenderGraph::RenderGraph() = default;

RenderGraph::~RenderGraph() {
    if (workerPool_) {
        workerPool_->Shutdown();
        workerPool_.reset();
    }
    if (boundDevice_) {
        DestroyCachedDefaultViews(*boundDevice_);
        if (ownedTransientPool_.IsValid()) {
            (void)boundDevice_->Destroy(ownedTransientPool_);
            ownedTransientPool_ = {};
        }
    }
}

void RenderGraph::Reset() {
    resources_.clear();
    passes_.clear();
    frameBindlessHeap_ = {};
    isCompiled_ = false;
    activePlan_ = nullptr;
}

void RenderGraph::Shutdown(rhi::Device& device) {
    Reset();
    planCache_.clear();
    lastSubmittedTokens_.clear();
    DestroyCachedDefaultViews(device);
    if (workerPool_) {
        workerPool_->Shutdown();
        workerPool_.reset();
    }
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

uint32_t RenderGraph::ImportExternalAccelerationStructure(
    rhi::Handle<rhi::AccelerationStructure> as, rhi::ResourceState initialState,
    rhi::ResourceState finalState) {
    VirtualResourceNode node{};
    node.kind = ResourceKind::ExternalAccelerationStructure;
    node.externalAs = as;
    node.initialState = initialState;
    node.finalState = finalState;
    uint32_t id = static_cast<uint32_t>(resources_.size());
    resources_.push_back(std::move(node));
    isCompiled_ = false;
    return id;
}

uint32_t RenderGraph::ImportSwapChainImage(rhi::Handle<rhi::SwapChain> swapChain,
                                           rhi::Handle<rhi::Texture> backbufferTex,
                                           uint32_t imageIndex,
                                           const rhi::SubmissionToken& imageReadyToken) {
    VirtualResourceNode node{};
    node.kind = ResourceKind::ExternalTexture;
    node.externalTex = backbufferTex;
    node.initialState = rhi::ResourceState::Undefined;
    node.finalState = rhi::ResourceState::Present;
    node.swapChain = swapChain;
    node.swapChainImageIndex = imageIndex;
    node.acquireWaitToken = imageReadyToken;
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
        case ResourceAccess::ReadAccelerationStructure:
            return {rhi::ResourceState::AccelerationStructureRead, false};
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
        case ResourceAccess::WriteAccelerationStructure:
            return {rhi::ResourceState::AccelerationStructureWrite, true};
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
        HashCombine(sig, r.swapChain.IsValid() ? 1ULL : 0ULL);
        HashCombine(sig, r.acquireWaitToken.IsValid() ? 1ULL : 0ULL);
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
    if (boundDevice_ && boundDevice_ != &device) {
        DestroyCachedDefaultViews(*boundDevice_);
        planCache_.clear();
        activePlan_ = nullptr;
    }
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
        if (rn.kind == ResourceKind::ExternalAccelerationStructure && !rn.externalAs.IsValid()) {
            return rhi::Result::Failure(
                rhi::ErrorCode::InvalidArgument,
                "Imported external acceleration structure handle is invalid");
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
            bool isAs = (rn.kind == ResourceKind::ExternalAccelerationStructure);
            bool isAsAccess = (u.access == ResourceAccess::ReadAccelerationStructure ||
                               u.access == ResourceAccess::WriteAccelerationStructure);
            if (isAs != isAsAccess) {
                return rhi::Result::Failure(
                    rhi::ErrorCode::ValidationFailed,
                    "AccelerationStructure ResourceAccess mismatch with resource kind");
            }
            if (u.access == ResourceAccess::WriteAccelerationStructure &&
                p.requestedQueue != rhi::QueueType::Graphics) {
                return rhi::Result::Failure(rhi::ErrorCode::ValidationFailed,
                                            "WriteAccelerationStructure requires Graphics queue");
            }
            if (isAs) continue;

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

    // 8-entry LRU topology plan cache (zero-copy hit even on alternating even/odd readback frames!)
    const uint64_t sig = ComputeTopologySignature();
    for (size_t ci = 0; ci < planCache_.size(); ++ci) {
        if (planCache_[ci] && planCache_[ci]->signature == sig) {
            if (ci > 0) {
                auto hit = std::move(planCache_[ci]);
                planCache_.erase(planCache_.begin() + static_cast<std::ptrdiff_t>(ci));
                planCache_.insert(planCache_.begin(), std::move(hit));
            }
            activePlan_ = planCache_.front().get();
            isCompiled_ = true;
            stats_.totalPasses = static_cast<uint32_t>(passes_.size());
            stats_.livePasses = static_cast<uint32_t>(activePlan_->passes.size());
            stats_.culledPasses = stats_.totalPasses - stats_.livePasses;
            stats_.submissionBatches = static_cast<uint32_t>(activePlan_->batches.size());
            stats_.crossQueueSyncCount = activePlan_->crossQueueSyncCount;
            stats_.asyncOverlapPasses = activePlan_->asyncOverlapPasses;
            stats_.emittedBarriers = activePlan_->emittedBarriers;
            stats_.redundantBarriersEliminated = activePlan_->redundantEliminated;
            stats_.compiledCacheHit = true;
            return rhi::Result::Success();
        }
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
                                   rn.kind == ResourceKind::ExternalBuffer ||
                                   rn.kind == ResourceKind::ExternalAccelerationStructure);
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

    std::vector<rhi::QueueType> resolvedQueues(numPasses, rhi::QueueType::Graphics);
    for (uint32_t u = 0; u < numPasses; ++u) {
        if (live[u]) {
            resolvedQueues[u] = resolveQueue(passes_[u].requestedQueue);
        }
    }

    // 4. R-01 队列感知重叠拓扑调度（Kahn + 跨队列祖先分层 + 同队列内聚）
    // 思想：先将无跨队列前驱的独立 Graphics 与 Async Compute/Copy 通道按各自队列连续编组，
    // 使两者能在各自硬件队列上零等待并行重叠，再汇入依赖跨队列产物的下游通道。
    std::vector<uint32_t> indegree(numPasses, 0);
    uint32_t liveCount = 0;
    for (uint32_t u = 0; u < numPasses; ++u) {
        if (!live[u]) continue;
        ++liveCount;
        for (uint32_t v : adj[u]) {
            if (live[v]) ++indegree[v];
        }
    }

    // 预扫描计算每个通道的跨队列同步深度（crossQueueDepth == 0 代表无跨队列前驱）
    std::vector<uint32_t> crossQueueDepth(numPasses, 0);
    {
        std::vector<uint32_t> tmpIndeg = indegree;
        std::queue<uint32_t> q;
        for (uint32_t u = 0; u < numPasses; ++u) {
            if (live[u] && tmpIndeg[u] == 0) q.push(u);
        }
        uint32_t visited = 0;
        while (!q.empty()) {
            uint32_t u = q.front();
            q.pop();
            ++visited;
            for (uint32_t v : adj[u]) {
                if (!live[v]) continue;
                uint32_t step = (resolvedQueues[u] != resolvedQueues[v]) ? 1u : 0u;
                crossQueueDepth[v] = std::max(crossQueueDepth[v], crossQueueDepth[u] + step);
                if (--tmpIndeg[v] == 0) q.push(v);
            }
        }
        if (visited != liveCount) {
            return rhi::Result::Failure(rhi::ErrorCode::ValidationFailed,
                                        "Cycle detected in RenderGraph pass dependencies");
        }
    }

    std::vector<uint32_t> ready;
    ready.reserve(liveCount);
    for (uint32_t u = 0; u < numPasses; ++u) {
        if (live[u] && indegree[u] == 0) ready.push_back(u);
    }

    std::vector<uint32_t> sortedLive;
    sortedLive.reserve(liveCount);
    bool hasCurrentQueue = false;
    rhi::QueueType currentQueue = rhi::QueueType::Graphics;

    while (!ready.empty()) {
        // 选择最优就绪 Pass：
        // 1) crossQueueDepth 最小优先（所有无跨队列等待的前置工作先于汇合点发射）；
        // 2) 同层内优先延续当前活跃队列以消除无谓的队列乒乓切换；
        // 3) 原始注册索引最小保底确定性。
        auto bestIt = ready.begin();
        for (auto it = ready.begin() + 1; it != ready.end(); ++it) {
            const uint32_t cand = *it;
            const uint32_t best = *bestIt;
            if (crossQueueDepth[cand] != crossQueueDepth[best]) {
                if (crossQueueDepth[cand] < crossQueueDepth[best]) bestIt = it;
                continue;
            }
            if (hasCurrentQueue) {
                bool candSameQ = (resolvedQueues[cand] == currentQueue);
                bool bestSameQ = (resolvedQueues[best] == currentQueue);
                if (candSameQ != bestSameQ) {
                    if (candSameQ) bestIt = it;
                    continue;
                }
            }
            if (cand < best) {
                bestIt = it;
            }
        }

        const uint32_t u = *bestIt;
        ready.erase(bestIt);
        sortedLive.push_back(u);
        currentQueue = resolvedQueues[u];
        hasCurrentQueue = true;

        for (uint32_t v : adj[u]) {
            if (!live[v]) continue;
            if (--indegree[v] == 0) {
                ready.push_back(v);
            }
        }
    }

    // 5. 计算瞬态资源的 1-indexed [firstUse, lastUse] 生存区间与精确使用 Pass 集合（C-10）
    CompiledPlan built{};
    built.signature = sig;
    built.lifetimes.resize(numRes);
    built.resourceUsePasses.resize(numRes);

    built.passes.resize(sortedLive.size());
    std::vector<int32_t> origToLive(numPasses, -1);
    for (size_t idx = 0; idx < sortedLive.size(); ++idx) {
        const uint32_t origIdx = sortedLive[idx];
        origToLive[origIdx] = static_cast<int32_t>(idx);
        const uint32_t passNumber1Based = static_cast<uint32_t>(idx + 1);
        built.passes[idx].originalPassIndex = origIdx;
        built.passes[idx].resolvedQueue = resolvedQueues[origIdx];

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
            auto& usePasses = built.resourceUsePasses[u.virtualResourceId];
            if (usePasses.empty() || usePasses.back() != passNumber1Based) {
                usePasses.push_back(passNumber1Based);
            }
        }
    }
    for (uint32_t srcLive = 0; srcLive < static_cast<uint32_t>(sortedLive.size()); ++srcLive) {
        const uint32_t srcOrig = sortedLive[srcLive];
        for (uint32_t dstOrig : adj[srcOrig]) {
            if (origToLive[dstOrig] >= 0) {
                built.liveEdges.emplace_back(srcLive, static_cast<uint32_t>(origToLive[dstOrig]));
            }
        }
    }

    // 6. 推导两阶段状态转换与批处理屏障（折叠连续相同只读状态，保留 WAW 强同步 C-08，兼容跨队列状态 Q-104）
    struct TrackState {
        rhi::ResourceState state = rhi::ResourceState::Undefined;
        bool lastWasWrite = false;
        int32_t lastLivePass = -1;
    };
    std::vector<TrackState> curStates(numRes);
    for (uint32_t rid = 0; rid < numRes; ++rid) {
        curStates[rid].state = resources_[rid].initialState;
        curStates[rid].lastWasWrite = false;
        curStates[rid].lastLivePass = -1;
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
                st.lastLivePass = static_cast<int32_t>(idx);
                continue;
            }

            bool needWawBarrier =
                isWrite && (st.state == targetState) && IsUnorderedOrCopyWriteState(targetState);
            if (st.state != targetState || st.lastWasWrite || isWrite || needWawBarrier) {
                if (!IsStateValidOnQueue(st.state, cp.resolvedQueue) && st.lastLivePass >= 0) {
                    auto& prevCp = built.passes[static_cast<size_t>(st.lastLivePass)];
                    if (IsStateValidOnQueue(targetState, prevCp.resolvedQueue)) {
                        PlannedBarrier releasePb{};
                        releasePb.virtualResourceId = u.virtualResourceId;
                        releasePb.range = u.range;
                        releasePb.before = st.state;
                        releasePb.after = targetState;
                        prevCp.postBarriers.push_back(releasePb);
                        ++built.emittedBarriers;
                    } else {
                        PlannedBarrier toCommon{};
                        toCommon.virtualResourceId = u.virtualResourceId;
                        toCommon.range = u.range;
                        toCommon.before = st.state;
                        toCommon.after = rhi::ResourceState::Common;
                        prevCp.postBarriers.push_back(toCommon);
                        ++built.emittedBarriers;

                        PlannedBarrier fromCommon{};
                        fromCommon.virtualResourceId = u.virtualResourceId;
                        fromCommon.range = u.range;
                        fromCommon.before = rhi::ResourceState::Common;
                        fromCommon.after = targetState;
                        cp.preBarriers.push_back(fromCommon);
                        ++built.emittedBarriers;
                    }
                } else {
                    PlannedBarrier pb{};
                    pb.virtualResourceId = u.virtualResourceId;
                    pb.range = u.range;
                    pb.before = st.state;
                    pb.after = targetState;
                    cp.preBarriers.push_back(pb);
                    ++built.emittedBarriers;
                }
            }
            st.state = targetState;
            st.lastWasWrite = isWrite;
            st.lastLivePass = static_cast<int32_t>(idx);
        }
    }

    // 闭合所有外部导入资源的 finalState（即使全部消费者 Pass 被剔除仍严格闭合 C-09）
    for (uint32_t rid = 0; rid < numRes; ++rid) {
        const auto& rn = resources_[rid];
        bool isExt = (rn.kind == ResourceKind::ExternalTexture ||
                      rn.kind == ResourceKind::ExternalBuffer ||
                      rn.kind == ResourceKind::ExternalAccelerationStructure);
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

    // 7. 按队列类型划分连续提交批次，并基于真实跨队列数据边插入最小栅栏（R-01 Async Overlap）
    std::vector<uint32_t> passToBatch(built.passes.size(), 0);
    for (size_t idx = 0; idx < built.passes.size(); ++idx) {
        rhi::QueueType q = built.passes[idx].resolvedQueue;
        if (built.batches.empty() || built.batches.back().queue != q) {
            SubmissionBatch batch{};
            batch.queue = q;
            batch.firstCompiledPass = static_cast<uint32_t>(idx);
            batch.passCount = 1;
            built.batches.push_back(std::move(batch));
        } else {
            ++built.batches.back().passCount;
        }
        passToBatch[idx] = static_cast<uint32_t>(built.batches.size() - 1);
    }

    // 为导入的 SwapChain 图像定位首个访问它的批次以精确挂载 imageReady 信号量
    for (uint32_t rid = 0; rid < numRes; ++rid) {
        if (!resources_[rid].acquireWaitToken.IsValid()) continue;
        const auto& lt = built.lifetimes[rid];
        if (lt.isLive && lt.firstUse >= 1 && lt.firstUse <= built.passes.size()) {
            uint32_t bIdx = passToBatch[lt.firstUse - 1];
            built.batches[bIdx].acquireWaitResourceIds.push_back(rid);
        }
    }

    // 基于真实 DAG 数据边计算每个批次需要等待的上游异构队列批次（无数据依赖的异构队列批次零等待并行重叠）
    for (uint32_t bIdx = 0; bIdx < static_cast<uint32_t>(built.batches.size()); ++bIdx) {
        auto& batch = built.batches[bIdx];
        std::map<rhi::QueueType, uint32_t> latestProducerBatchByQueue;

        for (uint32_t k = 0; k < batch.passCount; ++k) {
            const uint32_t dstLiveIdx = batch.firstCompiledPass + k;
            const uint32_t dstOrig = built.passes[dstLiveIdx].originalPassIndex;

            for (uint32_t srcLiveIdx = 0; srcLiveIdx < dstLiveIdx; ++srcLiveIdx) {
                const uint32_t srcBatchIdx = passToBatch[srcLiveIdx];
                if (srcBatchIdx == bIdx) continue;
                const rhi::QueueType srcQueue = built.batches[srcBatchIdx].queue;
                if (srcQueue == batch.queue) continue;

                const uint32_t srcOrig = built.passes[srcLiveIdx].originalPassIndex;
                const auto& outEdges = adj[srcOrig];
                if (std::find(outEdges.begin(), outEdges.end(), dstOrig) != outEdges.end()) {
                    auto it = latestProducerBatchByQueue.find(srcQueue);
                    if (it == latestProducerBatchByQueue.end() || srcBatchIdx > it->second) {
                        latestProducerBatchByQueue[srcQueue] = srcBatchIdx;
                    }
                }
            }
        }

        for (const auto& [_, prodBatchIdx] : latestProducerBatchByQueue) {
            batch.waitBatchIndices.push_back(prodBatchIdx);
        }
        std::sort(batch.waitBatchIndices.begin(), batch.waitBatchIndices.end());
        built.crossQueueSyncCount += static_cast<uint32_t>(batch.waitBatchIndices.size());

        // 统计与其它队列并行重叠执行的 Async Compute / Copy 通道数：
        // 若当前异构队列批次不等待紧邻前驱异构批次，或紧邻后继异构批次不等待当前批次，则两者在 GPU 上并行重叠
        if (batch.queue != rhi::QueueType::Graphics && built.batches.size() > 1) {
            bool waitsPrevOtherQueue =
                (bIdx > 0 && built.batches[bIdx - 1].queue != batch.queue &&
                 std::find(batch.waitBatchIndices.begin(), batch.waitBatchIndices.end(),
                           bIdx - 1) != batch.waitBatchIndices.end());
            if (!waitsPrevOtherQueue && bIdx > 0) {
                built.asyncOverlapPasses += batch.passCount;
            }
        }
    }
    // 补充检查：若首个批次为 Compute/Copy 且后续存在不等待它的 Graphics 批次，也计入并行重叠通道
    for (uint32_t bIdx = 0; bIdx + 1 < static_cast<uint32_t>(built.batches.size()); ++bIdx) {
        const auto& batch = built.batches[bIdx];
        if (batch.queue == rhi::QueueType::Graphics || bIdx > 0) continue;
        const auto& nextBatch = built.batches[bIdx + 1];
        if (nextBatch.queue != batch.queue &&
            std::find(nextBatch.waitBatchIndices.begin(), nextBatch.waitBatchIndices.end(),
                      bIdx) == nextBatch.waitBatchIndices.end()) {
            built.asyncOverlapPasses += batch.passCount;
        }
    }

    // 8. 构建真实执行同步 DAG 边集（同队列连续顺序边 + 跨队列信号量 waitBatchIndices 边），
    //    供 RHI TransientResourcePool 按 DAG 可达性精确约束多队列瞬态资源复用
    auto addSyncEdge = [&](uint32_t srcPass1, uint32_t dstPass1) {
        if (srcPass1 == 0 || dstPass1 == 0 || srcPass1 == dstPass1) return;
        for (const auto& e : built.passSyncEdges) {
            if (e.srcPass == srcPass1 && e.dstPass == dstPass1) return;
        }
        built.passSyncEdges.push_back({srcPass1, dstPass1});
    };
    {
        std::map<rhi::QueueType, uint32_t> lastPassOnQueue;
        for (size_t idx = 0; idx < built.passes.size(); ++idx) {
            const rhi::QueueType q = built.passes[idx].resolvedQueue;
            const uint32_t pass1 = static_cast<uint32_t>(idx + 1);
            auto it = lastPassOnQueue.find(q);
            if (it != lastPassOnQueue.end()) {
                addSyncEdge(it->second, pass1);
            }
            lastPassOnQueue[q] = pass1;
        }
        for (uint32_t bIdx = 0; bIdx < static_cast<uint32_t>(built.batches.size()); ++bIdx) {
            const auto& batch = built.batches[bIdx];
            const uint32_t dstFirstPass1 = batch.firstCompiledPass + 1u;
            for (uint32_t srcBatchIdx : batch.waitBatchIndices) {
                if (srcBatchIdx >= bIdx) continue;
                const auto& srcBatch = built.batches[srcBatchIdx];
                const uint32_t srcLastPass1 = srcBatch.firstCompiledPass + srcBatch.passCount;
                addSyncEdge(srcLastPass1, dstFirstPass1);
            }
        }
    }

    auto planPtr = std::make_unique<CompiledPlan>(std::move(built));
    activePlan_ = planPtr.get();
    planCache_.insert(planCache_.begin(), std::move(planPtr));
    if (planCache_.size() > kMaxCachedPlans) {
        planCache_.pop_back();
    }
    isCompiled_ = true;

    stats_.totalPasses = numPasses;
    stats_.livePasses = static_cast<uint32_t>(activePlan_->passes.size());
    stats_.culledPasses = stats_.totalPasses - stats_.livePasses;
    stats_.submissionBatches = static_cast<uint32_t>(activePlan_->batches.size());
    stats_.crossQueueSyncCount = activePlan_->crossQueueSyncCount;
    stats_.asyncOverlapPasses = activePlan_->asyncOverlapPasses;
    stats_.emittedBarriers = activePlan_->emittedBarriers;
    stats_.redundantBarriersEliminated = activePlan_->redundantEliminated;
    stats_.compiledCacheHit = false;
    return rhi::Result::Success();
}

rhi::BarrierDesc RenderGraph::MaterializeBarrier(const PlannedBarrier& pb,
                                                 const RenderGraphPassResources& res) {
    rhi::BarrierDesc bd{};
    bd.buffer = res.GetBuffer(pb.virtualResourceId);
    bd.texture = res.GetTexture(pb.virtualResourceId);
    bd.accelerationStructure = res.GetAccelerationStructure(pb.virtualResourceId);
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
    lastSubmittedTokens_.clear();
    if (contexts.empty() || !contexts[0]) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "ExecuteParallel requires at least one valid CommandContext");
    }
    if (!isCompiled_ || !activePlan_) {
        rhi::Result cr = Compile(device);
        if (!cr.ok()) return cr;
    }
    const CompiledPlan& plan = *activePlan_;
    const uint64_t execFrame = ++executionFrameCounter_;
    if (defaultViewCache_.size() > 64u || (execFrame & 63ull) == 0ull) {
        PruneStaleDefaultViews(device, execFrame);
    }

    const uint32_t numRes = static_cast<uint32_t>(resources_.size());
    const uint32_t numLivePasses = static_cast<uint32_t>(plan.passes.size());

    bool hasSwapChainPrepare = false;
    for (const auto& rn : resources_) {
        if (rn.swapChain.IsValid()) {
            hasSwapChainPrepare = true;
            break;
        }
    }

    // 若没有任何存活 Pass 且也无外部闭合屏障与呈现准备，则无需提交
    if (numLivePasses == 0 && plan.epilogueBarriers.empty() && !hasSwapChainPrepare) {
        if (profiler_) profiler_->EndFrame({});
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
        transientPool->BeginFrame(execFrame);
        rhi::Result dr = transientPool->DeclarePasses(numLivePasses);
        if (!dr.ok()) {
            (void)transientPool->EndFrame();
            return dr;
        }
        rhi::Result sr = transientPool->DeclarePassSyncGraph(plan.passSyncEdges);
        if (!sr.ok()) {
            (void)transientPool->EndFrame();
            return sr;
        }
    }

    RenderGraphPassResources passRes{};
    passRes.textures_.resize(numRes);
    passRes.textureViews_.resize(numRes);
    passRes.buffers_.resize(numRes);
    passRes.accelStructs_.resize(numRes);
    passRes.bindlessHeap_ = frameBindlessHeap_;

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

    auto recordSwapChainPrepares = [&](rhi::CommandList& cl) {
        for (const auto& rn : resources_) {
            if (rn.swapChain.IsValid()) {
                cl.PrepareForPresent(rn.swapChain, rn.swapChainImageIndex);
            }
        }
    };

    for (uint32_t rid = 0; rid < numRes; ++rid) {
        const auto& rn = resources_[rid];
        const auto& lt = plan.lifetimes[rid];
        bool isFallbackTex = false;
        if (rn.kind == ResourceKind::ExternalTexture) {
            passRes.textures_[rid] = rn.externalTex;
        } else if (rn.kind == ResourceKind::ExternalBuffer) {
            passRes.buffers_[rid] = rn.externalBuf;
        } else if (rn.kind == ResourceKind::ExternalAccelerationStructure) {
            passRes.accelStructs_[rid] = rn.externalAs;
        } else if (rn.kind == ResourceKind::TransientTexture && lt.isLive) {
            rhi::Handle<rhi::Texture> th{};
            if (transientPool) {
                rhi::TransientTextureDesc ttd{rn.texDesc, lt.firstUse, lt.lastUse,
                                              plan.resourceUsePasses[rid]};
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
                isFallbackTex = true;
            }
            passRes.textures_[rid] = th;
        } else if (rn.kind == ResourceKind::TransientBuffer && lt.isLive) {
            rhi::Handle<rhi::Buffer> bh{};
            if (transientPool) {
                rhi::TransientBufferDesc tbd{rn.bufDesc, lt.firstUse, lt.lastUse,
                                             plan.resourceUsePasses[rid]};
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

        // Reuse generation-safe cached default TextureView (zero vkCreateImageView/DescriptorCache churn!)
        if (passRes.textures_[rid].IsValid()) {
            const rhi::Handle<rhi::Texture> th = passRes.textures_[rid];
            const uint64_t viewKey = (static_cast<uint64_t>(th.index) << 32) |
                                     static_cast<uint64_t>(th.generation);
            if (!isFallbackTex) {
                auto it = defaultViewCache_.find(viewKey);
                if (it != defaultViewCache_.end() && it->second.view.IsValid()) {
                    it->second.lastUsedFrame = execFrame;
                    passRes.textureViews_[rid] = it->second.view;
                    continue;
                }
            }
            rhi::TextureInfo ti = device.GetTextureInfo(th);
            if (ti.format != rhi::Format::Undefined) {
                rhi::TextureViewDesc tvd{};
                tvd.texture = th;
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
                    if (isFallbackTex) {
                        tempViews.push_back(vh);
                    } else {
                        CachedDefaultView entry{};
                        entry.texture = th;
                        entry.view = vh;
                        entry.format = ti.format;
                        entry.type = ti.type;
                        entry.arrayLayers = ti.arrayLayers;
                        entry.lastUsedFrame = execFrame;
                        defaultViewCache_[viewKey] = entry;
                    }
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
        if (!plan.epilogueBarriers.empty()) {
            std::vector<rhi::BarrierDesc> bds;
            bds.reserve(plan.epilogueBarriers.size());
            for (const auto& pb : plan.epilogueBarriers) {
                bds.push_back(MaterializeBarrier(pb, passRes));
            }
            cl->ResourceBarriers(bds);
        }
        recordSwapChainPrepares(*cl);
        r = cl->End();
        if (!r.ok()) {
            cleanupTempResources();
            return r;
        }
        std::vector<rhi::SubmissionToken> waits;
        for (const auto& rn : resources_) {
            if (rn.acquireWaitToken.IsValid()) {
                waits.push_back(rn.acquireWaitToken);
            }
        }
        rhi::Queue* q = device.GetQueue(rhi::QueueType::Graphics);
        std::span<rhi::CommandList* const> lists(&cl, 1);
        rhi::SubmissionToken tok{};
        r = q->Submit({lists, waits, "RenderGraphEpilogue"}, &tok);
        (void)contexts[0]->FinalizeAndTrack(clH, tok);
        cleanupTempResources();
        if (r.ok()) {
            lastSubmittedTokens_.push_back(tok);
            if (outLastToken) *outLastToken = tok;
        }
        return r;
    }

    // 推进 TransientResourcePool 的 Pass 计数生命周期
    if (transientPool) {
        for (uint32_t i = 0; i < numLivePasses; ++i) {
            (void)transientPool->BeginPass();
            transientPool->EndPass();
        }
    }

    // 2. 录制每个存活 Pass（复用常驻线程池，消除每帧创建/销毁 OS 线程与堆分配开销）
    if (profiler_) {
        scratchLiveNames_.clear();
        scratchLiveQueues_.clear();
        scratchLiveNames_.reserve(numLivePasses);
        scratchLiveQueues_.reserve(numLivePasses);
        for (uint32_t i = 0; i < numLivePasses; ++i) {
            scratchLiveNames_.push_back(passes_[plan.passes[i].originalPassIndex].name);
            scratchLiveQueues_.push_back(plan.passes[i].resolvedQueue);
        }
        profiler_->PreparePasses(scratchLiveNames_, scratchLiveQueues_);
    }

    scratchPassCmdHandles_.assign(numLivePasses, rhi::Handle<rhi::CommandList>{});
    scratchPassCmdPtrs_.assign(numLivePasses, nullptr);
    scratchPassCtxIndex_.assign(numLivePasses, 0);
    scratchPassResults_.assign(numLivePasses, rhi::Result::Success());

    auto recordSinglePass = [&](uint32_t liveIdx, size_t ctxIdx) {
        rhi::CommandContext* c = contexts[ctxIdx];
        const auto& cp = plan.passes[liveIdx];
        const auto& pn = passes_[cp.originalPassIndex];

        rhi::CommandListDesc clDesc{};
        clDesc.queueType = cp.resolvedQueue;
        clDesc.automaticBarriers = rhi::AutomaticBarrierMode::Disabled;
        clDesc.debugName = pn.name.c_str();

        rhi::Handle<rhi::CommandList> clH{};
        rhi::Result r = c->AcquireCommandList(clDesc, clH);
        if (!r.ok()) {
            scratchPassResults_[liveIdx] = r;
            return;
        }
        scratchPassCmdHandles_[liveIdx] = clH;
        scratchPassCtxIndex_[liveIdx] = ctxIdx;
        rhi::CommandList* cl = device.GetCommandList(clH);
        scratchPassCmdPtrs_[liveIdx] = cl;

        r = cl->Begin();
        if (!r.ok()) {
            scratchPassResults_[liveIdx] = r;
            return;
        }
        cl->BeginDebugLabel(pn.name.c_str());

        rhi::Handle<rhi::QueryPool> profPool{};
        uint32_t profBeg = 0;
        uint32_t profEnd = 0;
        const bool profActive =
            profiler_ && profiler_->GetPassQueryRange(liveIdx, profPool, profBeg, profEnd);
        if (profActive) {
            cl->ResetQueryPool(profPool, profBeg, 2u);
        }

        if (!cp.preBarriers.empty()) {
            std::vector<rhi::BarrierDesc> bds;
            bds.reserve(cp.preBarriers.size());
            for (const auto& pb : cp.preBarriers) {
                bds.push_back(MaterializeBarrier(pb, passRes));
            }
            cl->ResourceBarriers(bds);
        }

        if (profActive) {
            cl->WriteTimestamp(profPool, profBeg, rhi::TimestampPoint::TopOfPipe);
        }

        if (pn.recordFn) {
            pn.recordFn(*cl, passRes);
        }

        if (profActive) {
            cl->WriteTimestamp(profPool, profEnd, rhi::TimestampPoint::BottomOfPipe);
        }

        if (!cp.postBarriers.empty()) {
            std::vector<rhi::BarrierDesc> pbds;
            pbds.reserve(cp.postBarriers.size());
            for (const auto& pb : cp.postBarriers) {
                pbds.push_back(MaterializeBarrier(pb, passRes));
            }
            cl->ResourceBarriers(pbds);
        }

        // 若是最后一个 Graphics Pass，顺带合入外部导入资源收尾屏障与 SwapChain 呈现准备
        if (liveIdx + 1 == numLivePasses && cp.resolvedQueue == rhi::QueueType::Graphics) {
            if (!plan.epilogueBarriers.empty()) {
                std::vector<rhi::BarrierDesc> ebds;
                ebds.reserve(plan.epilogueBarriers.size());
                for (const auto& pb : plan.epilogueBarriers) {
                    ebds.push_back(MaterializeBarrier(pb, passRes));
                }
                cl->ResourceBarriers(ebds);
            }
            recordSwapChainPrepares(*cl);
        }

        cl->EndDebugLabel();
        scratchPassResults_[liveIdx] = cl->End();
    };

    if (contexts.size() == 1 || numLivePasses == 1) {
        for (uint32_t i = 0; i < numLivePasses; ++i) {
            recordSinglePass(i, 0);
        }
    } else {
        const size_t workerCount = std::min<size_t>(contexts.size(), numLivePasses);
        if (!workerPool_) {
            workerPool_ = std::make_unique<RecordWorkerPool>();
        }
        workerPool_->Run(workerCount, [&](size_t w) {
            for (uint32_t i = static_cast<uint32_t>(w); i < numLivePasses;
                 i += static_cast<uint32_t>(workerCount)) {
                recordSinglePass(i, w);
            }
        });
    }

    for (uint32_t i = 0; i < numLivePasses; ++i) {
        if (!scratchPassResults_[i].ok()) {
            for (uint32_t j = 0; j < numLivePasses; ++j) {
                if (scratchPassCmdHandles_[j].IsValid()) {
                    (void)contexts[scratchPassCtxIndex_[j]]->FinalizeAndTrack(
                        scratchPassCmdHandles_[j], {});
                }
            }
            if (profiler_) profiler_->EndFrame({});
            cleanupTempResources();
            return scratchPassResults_[i];
        }
    }

    // 3. 主线程按拓扑批次提交，仅注入真实跨队列依赖 waitBatchIndices 与 SwapChain imageReady（R-01）
    std::vector<rhi::SubmissionToken> batchTokens(plan.batches.size());
    rhi::SubmissionToken finalToken{};

    for (size_t bIdx = 0; bIdx < plan.batches.size(); ++bIdx) {
        const auto& batch = plan.batches[bIdx];
        rhi::Queue* q = device.GetQueue(batch.queue);
        if (!q) {
            cleanupTempResources();
            return rhi::Result::Failure(rhi::ErrorCode::Unsupported, "Batch Queue unavailable");
        }

        std::vector<rhi::CommandList*> cmdPtrs;
        cmdPtrs.reserve(batch.passCount);
        for (uint32_t k = 0; k < batch.passCount; ++k) {
            cmdPtrs.push_back(scratchPassCmdPtrs_[batch.firstCompiledPass + k]);
        }

        std::vector<rhi::SubmissionToken> waits;
        for (uint32_t depBatchIdx : batch.waitBatchIndices) {
            if (depBatchIdx < bIdx && batchTokens[depBatchIdx].IsValid()) {
                waits.push_back(batchTokens[depBatchIdx]);
            }
        }
        for (uint32_t rid : batch.acquireWaitResourceIds) {
            if (rid < resources_.size() && resources_[rid].acquireWaitToken.IsValid()) {
                waits.push_back(resources_[rid].acquireWaitToken);
            }
        }

        rhi::SubmissionToken batchTok{};
        rhi::Result sr = q->Submit({cmdPtrs, waits, "RenderGraphBatch"}, &batchTok);
        for (uint32_t k = 0; k < batch.passCount; ++k) {
            uint32_t pIdx = batch.firstCompiledPass + k;
            (void)contexts[scratchPassCtxIndex_[pIdx]]->FinalizeAndTrack(
                scratchPassCmdHandles_[pIdx], batchTok);
        }
        if (!sr.ok()) {
            cleanupTempResources();
            return sr;
        }
        batchTokens[bIdx] = batchTok;
        lastSubmittedTokens_.push_back(batchTok);
        finalToken = batchTok;
    }

    // 若最后一个 Pass 不在 Graphics 队列且仍有外部纹理需在 Graphics 闭合（如 Present），补发收尾批次
    if ((!plan.epilogueBarriers.empty() || hasSwapChainPrepare) &&
        plan.passes.back().resolvedQueue != rhi::QueueType::Graphics) {
        rhi::CommandListDesc clDesc{};
        clDesc.queueType = rhi::QueueType::Graphics;
        clDesc.automaticBarriers = rhi::AutomaticBarrierMode::Disabled;
        clDesc.debugName = "RenderGraphPresentEpilogue";
        rhi::Handle<rhi::CommandList> clH{};
        rhi::Result r = contexts[0]->AcquireCommandList(clDesc, clH);
        if (r.ok()) {
            rhi::CommandList* cl = device.GetCommandList(clH);
            if (cl->Begin().ok()) {
                if (!plan.epilogueBarriers.empty()) {
                    std::vector<rhi::BarrierDesc> ebds;
                    for (const auto& pb : plan.epilogueBarriers) {
                        ebds.push_back(MaterializeBarrier(pb, passRes));
                    }
                    cl->ResourceBarriers(ebds);
                }
                recordSwapChainPrepares(*cl);
                (void)cl->End();
                std::span<rhi::CommandList* const> lists(&cl, 1);
                std::vector<rhi::SubmissionToken> waits;
                if (finalToken.IsValid()) waits.push_back(finalToken);
                for (uint32_t rid = 0; rid < numRes; ++rid) {
                    if (resources_[rid].acquireWaitToken.IsValid() && !plan.lifetimes[rid].isLive) {
                        waits.push_back(resources_[rid].acquireWaitToken);
                    }
                }
                rhi::SubmissionToken epTok{};
                r = device.GetQueue(rhi::QueueType::Graphics)
                        ->Submit({lists, waits, "RenderGraphPresentEpilogue"}, &epTok);
                (void)contexts[0]->FinalizeAndTrack(clH, epTok);
                if (r.ok()) {
                    lastSubmittedTokens_.push_back(epTok);
                    finalToken = epTok;
                }
            }
        }
    }

    if (profiler_) {
        profiler_->EndFrame(lastSubmittedTokens_);
    }
    cleanupTempResources();
    if (outLastToken) *outLastToken = finalToken;
    return rhi::Result::Success();
}

LifetimeInterval RenderGraph::GetResourceLifetime(uint32_t virtualResourceId) const {
    if (!isCompiled_ || !activePlan_ || virtualResourceId >= activePlan_->lifetimes.size()) {
        return {};
    }
    return activePlan_->lifetimes[virtualResourceId];
}

std::span<const rhi::TransientPassSyncEdge> RenderGraph::GetPassSyncEdges() const noexcept {
    if (!isCompiled_ || !activePlan_) {
        return {};
    }
    return activePlan_->passSyncEdges;
}

std::vector<std::string> RenderGraph::GetCompiledPassNames() const {
    std::vector<std::string> names;
    if (!isCompiled_ || !activePlan_) return names;
    names.reserve(activePlan_->passes.size());
    for (const auto& cp : activePlan_->passes) {
        names.push_back(passes_[cp.originalPassIndex].name);
    }
    return names;
}

std::string RenderGraph::ExportGraphvizDot() const {
    std::ostringstream oss;
    oss << "digraph RenderGraph {\n";
    oss << "  rankdir=LR;\n";
    oss << "  node [shape=box, style=\"rounded,filled\", fontname=\"monospace\", fontsize=10];\n";
    if (!isCompiled_ || !activePlan_) {
        oss << "}\n";
        return oss.str();
    }
    const CompiledPlan& plan = *activePlan_;

    auto queueTag = [](rhi::QueueType q) -> const char* {
        switch (q) {
            case rhi::QueueType::Graphics: return "Graphics";
            case rhi::QueueType::Compute: return "AsyncCompute";
            case rhi::QueueType::Copy: return "Copy";
        }
        return "Graphics";
    };
    auto queueColor = [](rhi::QueueType q) -> const char* {
        switch (q) {
            case rhi::QueueType::Graphics: return "#d6ecff";
            case rhi::QueueType::Compute: return "#ffe5c4";
            case rhi::QueueType::Copy: return "#dff7df";
        }
        return "#d6ecff";
    };

    std::vector<bool> isLiveOrig(passes_.size(), false);
    for (size_t bIdx = 0; bIdx < plan.batches.size(); ++bIdx) {
        const auto& batch = plan.batches[bIdx];
        oss << "  subgraph cluster_batch_" << bIdx << " {\n";
        oss << "    label=\"Batch " << bIdx << " [" << queueTag(batch.queue) << "]\";\n";
        oss << "    style=dashed; color=\"#8899aa\";\n";
        for (uint32_t k = 0; k < batch.passCount; ++k) {
            const uint32_t liveIdx = batch.firstCompiledPass + k;
            const auto& cp = plan.passes[liveIdx];
            isLiveOrig[cp.originalPassIndex] = true;
            const auto& pn = passes_[cp.originalPassIndex];
            oss << "    p" << liveIdx << " [label=\"#" << liveIdx << " " << pn.name << "\\n("
                << queueTag(cp.resolvedQueue) << ", preB=" << cp.preBarriers.size()
                << ", postB=" << cp.postBarriers.size() << ")\", fillcolor=\""
                << queueColor(cp.resolvedQueue) << "\"];\n";
        }
        oss << "  }\n";
    }

    for (size_t origIdx = 0; origIdx < passes_.size(); ++origIdx) {
        if (!isLiveOrig[origIdx]) {
            oss << "  culled_" << origIdx << " [label=\"[CULLED] " << passes_[origIdx].name
                << "\", style=\"dashed,filled\", fillcolor=\"#eeeeee\", fontcolor=\"#777777\"];\n";
        }
    }

    for (const auto& [src, dst] : plan.liveEdges) {
        const bool crossQ = (plan.passes[src].resolvedQueue != plan.passes[dst].resolvedQueue);
        oss << "  p" << src << " -> p" << dst;
        if (crossQ) {
            oss << " [color=\"#d9534f\", penwidth=1.8, label=\"sync\"]";
        }
        oss << ";\n";
    }
    oss << "}\n";
    return oss.str();
}

std::string RenderGraph::ExportMermaid() const {
    std::ostringstream oss;
    oss << "flowchart LR\n";
    if (!isCompiled_ || !activePlan_) return oss.str();
    const CompiledPlan& plan = *activePlan_;

    auto queueTag = [](rhi::QueueType q) -> const char* {
        switch (q) {
            case rhi::QueueType::Graphics: return "GFX";
            case rhi::QueueType::Compute: return "ASYNC";
            case rhi::QueueType::Copy: return "COPY";
        }
        return "GFX";
    };

    for (size_t i = 0; i < plan.passes.size(); ++i) {
        const auto& cp = plan.passes[i];
        const auto& pn = passes_[cp.originalPassIndex];
        oss << "  P" << i << "[\"" << pn.name << " (" << queueTag(cp.resolvedQueue) << ")\"]\n";
    }
    for (const auto& [src, dst] : plan.liveEdges) {
        const bool crossQ = (plan.passes[src].resolvedQueue != plan.passes[dst].resolvedQueue);
        if (crossQ) {
            oss << "  P" << src << " -. sync .-> P" << dst << "\n";
        } else {
            oss << "  P" << src << " --> P" << dst << "\n";
        }
    }
    return oss.str();
}

}  // namespace renderer::graph
