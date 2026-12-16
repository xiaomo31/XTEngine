#include "null_internal.h"

#include <algorithm>

namespace rhi::null_backend {

// ============================================================================
// 4.14 & 5.16 NullBindlessHeap
// ============================================================================
NullBindlessHeap::NullBindlessHeap(NullDevice* device, uint32_t heapId,
                                   const BindlessHeapDesc& desc)
    : device_(device), heapId_(heapId) {
    uint32_t capsArr[4] = {desc.sampledTextures, desc.storageTextures, desc.samplers, desc.buffers};
    for (int t = 0; t < 4; ++t) {
        auto& pool = pools_[t];
        // index 0 保留为无效槽位，槽位 1..N 可用（C-50）
        pool.slots.resize(static_cast<size_t>(capsArr[t]) + 1);
        pool.freeList.reserve(capsArr[t]);
        for (uint32_t i = capsArr[t]; i >= 1; --i) {
            pool.freeList.push_back(i);
        }
    }
}

void NullBindlessHeap::RecordInFlightUse(const SubmissionToken& tok) {
    std::lock_guard<std::mutex> lock(mutex_);
    inFlightTokens_.push_back(tok);
}

bool NullBindlessHeap::HasInFlightUse() const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& tok : inFlightTokens_) {
        if (!device_->IsTokenComplete(tok)) return true;
    }
    return false;
}

void NullBindlessHeap::ReclaimPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    // 清理已完成的在飞堆引用 token
    inFlightTokens_.erase(
        std::remove_if(inFlightTokens_.begin(), inFlightTokens_.end(),
                       [&](const SubmissionToken& t) { return device_->IsTokenComplete(t); }),
        inFlightTokens_.end());

    for (int t = 0; t < 4; ++t) {
        auto& pool = pools_[t];
        std::vector<uint32_t> remaining;
        for (uint32_t slotIdx : pool.pendingFree) {
            Slot& s = pool.slots[slotIdx];
            bool allDone = true;
            for (const auto& tok : s.safeTokens) {
                if (!device_->IsTokenComplete(tok)) {
                    allDone = false;
                    break;
                }
            }
            if (allDone) {
                s.state = BindlessSlotState::Free;
                s.written = false;
                s.safeTokens.clear();
                pool.freeList.push_back(slotIdx);
            } else {
                remaining.push_back(slotIdx);
            }
        }
        pool.pendingFree.swap(remaining);
    }
}

Result NullBindlessHeap::ValidateIndexLocked(BindlessIndex idx, BindlessType expectedType) {
    if (idx.type != expectedType) {
        return Result::Failure(ErrorCode::InvalidArgument, "BindlessIndex type mismatch");
    }
    // 严格按 4.14 契约 2 / Q-100 顺序：slot==0 -> heapId -> 越界 -> state/generation
    if (idx.slot == 0) {
        return Result::Failure(ErrorCode::InvalidHandle, "BindlessIndex slot == 0");
    }
    if (idx.heapId != heapId_) {
        return Result::Failure(ErrorCode::ValidationFailed, "BindlessIndex belongs to another heap");
    }
    auto& pool = pools_[static_cast<uint32_t>(idx.type)];
    if (idx.slot >= pool.slots.size()) {
        return Result::Failure(ErrorCode::InvalidHandle, "BindlessIndex slot out of range");
    }
    const Slot& s = pool.slots[idx.slot];
    if (s.state != BindlessSlotState::Bound || s.generation != idx.generation) {
        return Result::Failure(ErrorCode::StaleHandle, "BindlessIndex stale or not bound");
    }
    return Result::Success();
}

bool NullBindlessHeap::CheckUpdateAllowedLocked() {
    if (device_->GetCaps().bindlessUpdateAfterBind) return true;
    for (const auto& tok : inFlightTokens_) {
        if (!device_->IsTokenComplete(tok)) return false;
    }
    return true;
}

Result NullBindlessHeap::Allocate(BindlessType type, BindlessIndex* out) {
    if (!out) return Result::Failure(ErrorCode::InvalidArgument, "BindlessIndex out is null");
    *out = {};
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;

    ReclaimPending();
    std::lock_guard<std::mutex> lock(mutex_);
    auto& pool = pools_[static_cast<uint32_t>(type)];
    if (pool.freeList.empty()) {
        return Result::Failure(ErrorCode::OutOfMemory, "BindlessHeap type capacity exhausted");
    }
    uint32_t slot = pool.freeList.back();
    pool.freeList.pop_back();
    Slot& s = pool.slots[slot];
    s.state = BindlessSlotState::Bound;
    s.written = false;
    out->type = type;
    out->slot = slot;
    out->generation = s.generation;
    out->heapId = heapId_;
    return Result::Success();
}

Result NullBindlessHeap::WriteTexture(BindlessIndex idx, Handle<TextureView> viewH) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);
    r = ValidateIndexLocked(idx, BindlessType::SampledTexture);
    if (!r.ok()) return r;
    if (!CheckUpdateAllowedLocked()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind=false forbids Write while heap is in flight (C-34)");
    }
    ErrorCode ec = device_->textureViews_.Validate(viewH, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* tv = device_->textureViews_.Get(viewH, device_->GetId());
    auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
    if (!tex || !Has(tex->info.usage, TextureUsage::Sampled) ||
        !Has(device_->QueryFormatSupport(tv->format), FormatSupport::Sampled)) {
        return Result::Failure(ErrorCode::ValidationFailed,
                               "WriteTexture requires Sampled texture and supported format");
    }
    FormatInfo fi = GetStaticFormatInfo(tv->format, TextureAspect::All);
    if (fi.depth && fi.stencil && tv->aspect == TextureAspect::All) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "Combined depth/stencil Bindless sampled view forbids TextureAspect::All");
    }
    pools_[static_cast<uint32_t>(idx.type)].slots[idx.slot].written = true;
    return Result::Success();
}

Result NullBindlessHeap::WriteStorageTexture(BindlessIndex idx, Handle<TextureView> viewH) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);
    r = ValidateIndexLocked(idx, BindlessType::StorageTexture);
    if (!r.ok()) return r;
    if (!CheckUpdateAllowedLocked()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind=false forbids Write while heap is in flight");
    }
    ErrorCode ec = device_->textureViews_.Validate(viewH, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* tv = device_->textureViews_.Get(viewH, device_->GetId());
    auto* tex = device_->textures_.Get(tv->texture, device_->GetId());
    if (!tex || !Has(tex->info.usage, TextureUsage::Storage) || tex->info.sampleCount != 1 ||
        tv->mipCount != 1 || tv->viewType == TextureViewType::Cube ||
        tv->viewType == TextureViewType::CubeArray ||
        !Has(device_->QueryFormatSupport(tv->format), FormatSupport::Storage)) {
        return Result::Failure(ErrorCode::ValidationFailed, "Invalid StorageTexture for BindlessHeap");
    }
    pools_[static_cast<uint32_t>(idx.type)].slots[idx.slot].written = true;
    return Result::Success();
}

Result NullBindlessHeap::WriteSampler(BindlessIndex idx, Handle<Sampler> sampH) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);
    r = ValidateIndexLocked(idx, BindlessType::Sampler);
    if (!r.ok()) return r;
    if (!CheckUpdateAllowedLocked()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind=false forbids Write while heap is in flight");
    }
    ErrorCode ec = device_->samplers_.Validate(sampH, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    pools_[static_cast<uint32_t>(idx.type)].slots[idx.slot].written = true;
    return Result::Success();
}

Result NullBindlessHeap::WriteBuffer(BindlessIndex idx, Handle<Buffer> bufH, uint64_t offset,
                                     uint64_t size) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);
    r = ValidateIndexLocked(idx, BindlessType::Buffer);
    if (!r.ok()) return r;
    if (!CheckUpdateAllowedLocked()) {
        return Result::Failure(ErrorCode::InvalidState,
                               "bindlessUpdateAfterBind=false forbids Write while heap is in flight");
    }
    ErrorCode ec = device_->buffers_.Validate(bufH, device_->GetId());
    if (ec != ErrorCode::Ok) return Result::Failure(ec);
    auto* buf = device_->buffers_.Get(bufH, device_->GetId());
    if (!Has(buf->info.usage, BufferUsage::Storage) || buf->info.memory == MemoryType::Upload) {
        return Result::Failure(ErrorCode::ValidationFailed,
                               "Bindless WriteBuffer requires non-Upload BufferUsage::Storage");
    }
    if (offset >= buf->info.size) {
        return Result::Failure(ErrorCode::InvalidArgument, "WriteBuffer offset out of bounds");
    }
    uint64_t resolvedSize = (size == 0) ? (buf->info.size - offset) : size;
    const auto& caps = device_->GetCaps();
    if (resolvedSize == 0 || (resolvedSize % 4) != 0 || offset + resolvedSize > buf->info.size ||
        (offset % caps.minStorageBufferOffsetAlignment) != 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "WriteBuffer range/alignment invalid");
    }
    if (caps.maxStorageBufferRange != kUnlimited && resolvedSize > caps.maxStorageBufferRange) {
        return Result::Failure(ErrorCode::Unsupported, "WriteBuffer size exceeds maxStorageBufferRange");
    }
    pools_[static_cast<uint32_t>(idx.type)].slots[idx.slot].written = true;
    return Result::Success();
}

Result NullBindlessHeap::Free(BindlessIndex idx, std::span<const SubmissionToken> lastUses) {
    Result r = device_->CheckUsable();
    if (!r.ok()) return r;
    std::lock_guard<std::mutex> lock(mutex_);

    if (idx.slot == 0) return Result::Failure(ErrorCode::InvalidHandle);
    if (idx.heapId != heapId_) return Result::Failure(ErrorCode::ValidationFailed);
    auto& pool = pools_[static_cast<uint32_t>(idx.type)];
    if (idx.slot >= pool.slots.size()) return Result::Failure(ErrorCode::InvalidHandle);
    Slot& s = pool.slots[idx.slot];
    if (s.state != BindlessSlotState::Bound || s.generation != idx.generation) {
        return Result::Failure(ErrorCode::StaleHandle);
    }
    for (const auto& t : lastUses) {
        if (!device_->IsIssuedQueueSubmitToken(t)) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "BindlessHeap::Free requires valid issued queue SubmissionTokens (Q-98)");
        }
    }
    s.state = BindlessSlotState::PendingFree;
    s.safeTokens.assign(lastUses.begin(), lastUses.end());
    s.generation++;  // 立即失效（5.16）
    pool.pendingFree.push_back(idx.slot);
    return Result::Success();
}

Result NullDevice::CreateBindlessHeap(const BindlessHeapDesc& desc, Handle<BindlessHeap>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.bindless) {
        return Result::Failure(ErrorCode::Unsupported, "Bindless unsupported by Caps");
    }
    uint64_t total = static_cast<uint64_t>(desc.sampledTextures) + desc.storageTextures +
                     desc.samplers + desc.buffers;
    if (total == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "BindlessHeap capacities cannot all be 0");
    }
    if (desc.sampledTextures > caps_.maxBindlessSampledTextures ||
        desc.storageTextures > caps_.maxBindlessStorageTextures ||
        desc.samplers > caps_.maxBindlessSamplers ||
        desc.buffers > caps_.maxBindlessBuffers ||
        total > caps_.maxBindlessDescriptors) {
        return Result::Failure(ErrorCode::Unsupported, "BindlessHeap capacity exceeds Caps");
    }

    uint32_t hid = nextBindlessHeapId_.fetch_add(1, std::memory_order_acq_rel);
    auto obj = std::make_unique<NullBindlessHeap>(this, hid, desc);
    out = bindlessHeaps_.Allocate(id_, std::move(obj));
    return Result::Success();
}

// ============================================================================
// 4.15 & 5.17 NullTransientResourcePool
// ============================================================================
NullTransientResourcePool::NullTransientResourcePool(NullDevice* device,
                                                     const TransientPoolDesc& desc)
    : device_(device), desc_(desc) {}

void NullTransientResourcePool::BeginFrame(uint64_t /*frameIndex*/) {
    if (frameActive_) {
        device_->GetDebugLayer()->ReportMessage(Severity::Error, "validation",
                                                "BeginFrame called while frame already active");
        return;
    }
    frameActive_ = true;
    declaredPasses_ = 0;
    passActive_ = 0;
    nextPass_ = 1;
    syncGraphDeclared_ = false;
    liveTextures_ = 0;
    liveBuffers_ = 0;
    currentBytes_ = 0;
    reachability_.Reset();
    blocks_.clear();
    frameTextures_.clear();
    frameBuffers_.clear();
}

Result NullTransientResourcePool::DeclarePasses(uint32_t passCount) {
    if (!frameActive_ || declaredPasses_ != 0 || liveTextures_ > 0 || liveBuffers_ > 0) {
        return Result::Failure(ErrorCode::InvalidState,
                               "DeclarePasses must be called once after BeginFrame and before Acquire");
    }
    if (passCount == 0) {
        return Result::Failure(ErrorCode::InvalidArgument, "DeclarePasses passCount must be >= 1");
    }
    Result r = reachability_.ConfigureLinear(passCount);
    if (!r.ok()) return r;
    declaredPasses_ = passCount;
    return Result::Success();
}

Result NullTransientResourcePool::DeclarePassSyncGraph(
    std::span<const TransientPassSyncEdge> edges) {
    if (!frameActive_ || declaredPasses_ == 0 || syncGraphDeclared_ || liveTextures_ > 0 ||
        liveBuffers_ > 0) {
        return Result::Failure(
            ErrorCode::InvalidState,
            "DeclarePassSyncGraph must be called once after DeclarePasses and before Acquire");
    }
    Result r = reachability_.ConfigureSyncGraph(declaredPasses_, edges);
    if (!r.ok()) return r;
    syncGraphDeclared_ = true;
    return Result::Success();
}

uint32_t NullTransientResourcePool::BeginPass() {
    ++passActive_;
    return nextPass_++;
}

void NullTransientResourcePool::EndPass() {
    if (passActive_ == 0) {
        device_->GetDebugLayer()->ReportMessage(Severity::Error, "validation",
                                                "EndPass without matching BeginPass");
        return;
    }
    --passActive_;
}

bool NullTransientResourcePool::FindOrAllocBlock(
    uint64_t sizeBytes, TransientPassReachability::ResourceUseSet useSet, bool& outAliasedReuse) {
    outAliasedReuse = false;
    // 在已有块中查找满足 DAG 可达性约束（或线性无重叠）的 best-fit 块（C-36）
    IntervalBlock* best = nullptr;
    for (auto& blk : blocks_) {
        if (blk.sizeBytes < sizeBytes) continue;
        bool conflict = false;
        for (const auto& existing : blk.usedSets) {
            if (!reachability_.CanAlias(useSet, existing)) {
                conflict = true;
                break;
            }
        }
        if (!conflict) {
            if (!best || blk.sizeBytes < best->sizeBytes) {
                best = &blk;
            }
        }
    }
    if (best) {
        best->usedSets.push_back(std::move(useSet));
        outAliasedReuse = true;
        return true;
    }
    // 分配新块，检查预算硬上限（C-38）
    if (desc_.budgetBytes > 0 && currentBytes_ + sizeBytes > desc_.budgetBytes) {
        return false;
    }
    IntervalBlock nb{};
    nb.sizeBytes = sizeBytes;
    nb.usedSets.push_back(std::move(useSet));
    blocks_.push_back(std::move(nb));
    currentBytes_ += sizeBytes;
    uint64_t prevPeak = peakBytes_.load(std::memory_order_relaxed);
    while (currentBytes_ > prevPeak &&
           !peakBytes_.compare_exchange_weak(prevPeak, currentBytes_, std::memory_order_acq_rel)) {
    }
    return true;
}

Result NullTransientResourcePool::AcquireTexture(const TransientTextureDesc& d,
                                                 Handle<Texture>& out) {
    out = {};
    if (!frameActive_ || declaredPasses_ == 0) {
        return Result::Failure(ErrorCode::InvalidState,
                               "AcquireTexture requires BeginFrame and DeclarePasses");
    }
    TransientPassReachability::ResourceUseSet useSet{};
    Result ur = reachability_.BuildUseSet(d.firstUse, d.lastUse, d.usePasses, useSet);
    if (!ur.ok()) return ur;
    if (d.desc.memory != MemoryType::GpuOnly || d.desc.sharing != SharingMode::Exclusive ||
        Has(d.desc.usage, TextureUsage::Present) ||
        d.desc.initialState != ResourceState::Undefined) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "TransientTexture requires GpuOnly, Exclusive, non-Present, Undefined");
    }
    if (desc_.maxLiveTextures != kUnlimited && liveTextures_ >= desc_.maxLiveTextures) {
        return Result::Failure(ErrorCode::OutOfMemory, "TransientPool maxLiveTextures reached");
    }

    FormatInfo fi = GetStaticFormatInfo(d.desc.format, TextureAspect::All);
    uint64_t bpb = fi.bytesPerBlock > 0 ? fi.bytesPerBlock : 4;
    uint64_t sizeBytes = static_cast<uint64_t>(std::max<uint32_t>(1, d.desc.extent.width)) *
                         std::max<uint32_t>(1, d.desc.extent.height) *
                         std::max<uint32_t>(1, d.desc.extent.depth) * bpb;

    bool aliasedReuse = false;
    if (!FindOrAllocBlock(sizeBytes, std::move(useSet), aliasedReuse)) {
        return Result::Failure(ErrorCode::OutOfMemory, "TransientPool budgetBytes exceeded (C-38)");
    }

    out = device_->AllocateTransientTexture(d.desc, aliasedReuse);
    ++liveTextures_;
    frameTextures_.push_back(out);
    return Result::Success();
}

Result NullTransientResourcePool::AcquireBuffer(const TransientBufferDesc& d, Handle<Buffer>& out) {
    out = {};
    if (!frameActive_ || declaredPasses_ == 0) {
        return Result::Failure(ErrorCode::InvalidState,
                               "AcquireBuffer requires BeginFrame and DeclarePasses");
    }
    TransientPassReachability::ResourceUseSet useSet{};
    Result ur = reachability_.BuildUseSet(d.firstUse, d.lastUse, d.usePasses, useSet);
    if (!ur.ok()) return ur;
    if (d.desc.size == 0 || d.desc.memory != MemoryType::GpuOnly ||
        d.desc.sharing != SharingMode::Exclusive ||
        d.desc.initialState != ResourceState::Undefined) {
        return Result::Failure(ErrorCode::InvalidArgument,
                               "TransientBuffer requires size>0, GpuOnly, Exclusive, Undefined");
    }
    if (desc_.maxLiveBuffers != kUnlimited && liveBuffers_ >= desc_.maxLiveBuffers) {
        return Result::Failure(ErrorCode::OutOfMemory, "TransientPool maxLiveBuffers reached");
    }

    bool aliasedReuse = false;
    if (!FindOrAllocBlock(d.desc.size, std::move(useSet), aliasedReuse)) {
        return Result::Failure(ErrorCode::OutOfMemory, "TransientPool budgetBytes exceeded (C-38)");
    }

    out = device_->AllocateTransientBuffer(d.desc, aliasedReuse);
    ++liveBuffers_;
    frameBuffers_.push_back(out);
    return Result::Success();
}

Result NullTransientResourcePool::EndFrame() {
    if (!frameActive_) return Result::Failure(ErrorCode::InvalidState, "No active frame");
    if (passActive_ != 0) {
        return Result::Failure(ErrorCode::InvalidState, "BeginPass/EndPass mismatched at EndFrame");
    }
    device_->InvalidateTransientHandles(frameTextures_, frameBuffers_);
    frameTextures_.clear();
    frameBuffers_.clear();
    blocks_.clear();
    reachability_.Reset();
    frameActive_ = false;
    declaredPasses_ = 0;
    syncGraphDeclared_ = false;
    passActive_ = 0;
    nextPass_ = 1;
    liveTextures_ = 0;
    liveBuffers_ = 0;
    currentBytes_ = 0;
    return Result::Success();
}

void NullTransientResourcePool::ForceFinalizeOnDestroy() {
    if (!frameActive_) return;
    if (passActive_ != 0) {
        device_->GetDebugLayer()->ReportMessage(Severity::Warning, "validation",
                                                "Destroying TransientPool with unclosed passes");
        passActive_ = 0;
    }
    (void)EndFrame();
}

Handle<Texture> NullDevice::AllocateTransientTexture(const TextureDesc& desc, bool aliasedReuse) {
    auto obj = std::make_unique<NullTextureObj>();
    obj->info.format = desc.format;
    obj->info.type = desc.type;
    obj->info.extent = desc.extent;
    obj->info.mipLevels = desc.mipLevels;
    obj->info.arrayLayers = desc.arrayLayers;
    obj->info.sampleCount = desc.sampleCount;
    obj->info.usage = desc.usage;
    obj->sharing = SharingMode::Exclusive;
    obj->initialState = ResourceState::Undefined;
    obj->isTransient = true;
    obj->isAliasedReuse = aliasedReuse;
    if (desc.debugName) obj->debugName = desc.debugName;
    Handle<Texture> h = textures_.Allocate(id_, std::move(obj), true, false, false);
    {
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        for (auto it = transientInitializedSubresources_.begin();
             it != transientInitializedSubresources_.end();) {
            if (it->resourceSlot == h.index) {
                it = transientInitializedSubresources_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = globalStates_.begin(); it != globalStates_.end();) {
            if (it->first.kind == UsageEvent::Kind::Texture && it->first.slot == h.index) {
                it = globalStates_.erase(it);
            } else {
                ++it;
            }
        }
    }
    return h;
}

Handle<Buffer> NullDevice::AllocateTransientBuffer(const BufferDesc& desc, bool aliasedReuse) {
    auto obj = std::make_unique<NullBufferObj>();
    obj->info.size = desc.size;
    obj->info.usage = desc.usage;
    obj->info.memory = MemoryType::GpuOnly;
    obj->sharing = SharingMode::Exclusive;
    obj->initialState = ResourceState::Undefined;
    obj->isTransient = true;
    obj->isAliasedReuse = aliasedReuse;
    if (desc.debugName) obj->debugName = desc.debugName;
    if (desc.size <= 16ull * 1024ull * 1024ull) {
        obj->data.resize(static_cast<size_t>(desc.size), std::byte{0});
    }
    Handle<Buffer> h = buffers_.Allocate(id_, std::move(obj), true, false, false);
    {
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        for (auto it = globalStates_.begin(); it != globalStates_.end();) {
            if (it->first.kind == UsageEvent::Kind::Buffer && it->first.slot == h.index) {
                it = globalStates_.erase(it);
            } else {
                ++it;
            }
        }
    }
    return h;
}

void NullDevice::InvalidateTransientHandles(const std::vector<Handle<Texture>>& textures,
                                            const std::vector<Handle<Buffer>>& buffers) {
    {
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        for (auto th : textures) {
            for (auto it = transientInitializedSubresources_.begin();
                 it != transientInitializedSubresources_.end();) {
                if (it->resourceSlot == th.index) {
                    it = transientInitializedSubresources_.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    QueueWatermark wms[kMaxQueues];
    uint32_t wmCount = CaptureQueueWatermarks(wms);
    for (auto th : textures) {
        (void)textures_.MarkPendingDelete(th, id_, wms, wmCount, true);
        InvalidateViewsOfTexture(th, wms, wmCount);
    }
    for (auto bh : buffers) {
        (void)buffers_.MarkPendingDelete(bh, id_, wms, wmCount, true);
        InvalidateViewsOfBuffer(bh, wms, wmCount);
    }
}

Result NullDevice::CreateTransientPool(const TransientPoolDesc& desc,
                                       Handle<TransientResourcePool>& out) {
    out = {};
    Result r = CheckUsable();
    if (!r.ok()) return r;
    if (!caps_.memoryAliasing) {
        return Result::Failure(ErrorCode::Unsupported, "TransientPool requires Caps.memoryAliasing");
    }
    bool expected = false;
    if (!hasActiveTransientPool_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return Result::Failure(ErrorCode::InvalidState,
                               "Only one active TransientResourcePool allowed per Device");
    }
    auto obj = std::make_unique<NullTransientResourcePool>(this, desc);
    out = transientPools_.Allocate(id_, std::move(obj));
    return Result::Success();
}

}  // namespace rhi::null_backend
