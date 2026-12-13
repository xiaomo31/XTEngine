#include "engine/rhi/core/descriptor_cache.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace rhi {
namespace {

inline void HashCombine64(uint64_t& h, uint64_t v) noexcept {
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdULL;
    v ^= v >> 33;
    v *= 0xc4ceb9fe1a85ec53ULL;
    v ^= v >> 33;
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
}

template <typename Tag>
inline void HashHandle(uint64_t& h, const Handle<Tag>& handle) noexcept {
    HashCombine64(h, handle.deviceId);
    HashCombine64(h, (static_cast<uint64_t>(handle.index) << 32) | handle.generation);
}

template <typename Tag>
inline bool SameHandleExact(const Handle<Tag>& a, const Handle<Tag>& b) noexcept {
    return a.deviceId == b.deviceId && a.index == b.index && a.generation == b.generation;
}

bool SameBindingItemExact(const BindingItem& a, const BindingItem& b) noexcept {
    return a.binding == b.binding && a.arrayElement == b.arrayElement &&
           SameHandleExact(a.buffer, b.buffer) && SameHandleExact(a.bufferView, b.bufferView) &&
           SameHandleExact(a.textureView, b.textureView) &&
           SameHandleExact(a.sampler, b.sampler) &&
           SameHandleExact(a.accelerationStructure, b.accelerationStructure) &&
           a.offset == b.offset && a.size == b.size;
}

bool IsCanonicalSorted(std::span<const BindingItem> items) noexcept {
    for (size_t i = 1; i < items.size(); ++i) {
        const auto& a = items[i - 1];
        const auto& b = items[i];
        if (b.binding < a.binding || (b.binding == a.binding && b.arrayElement < a.arrayElement)) {
            return false;
        }
    }
    return true;
}

uint64_t HashCanonicalSpan(Handle<BindingLayout> layout,
                           std::span<const BindingItem> canonical) noexcept {
    uint64_t h = 0xcbf29ce484222325ULL;
    HashHandle(h, layout);
    HashCombine64(h, canonical.size());
    for (const auto& item : canonical) {
        HashCombine64(h, (static_cast<uint64_t>(item.binding) << 32) | item.arrayElement);
        HashHandle(h, item.buffer);
        HashHandle(h, item.bufferView);
        HashHandle(h, item.textureView);
        HashHandle(h, item.sampler);
        HashHandle(h, item.accelerationStructure);
        HashCombine64(h, item.offset);
        HashCombine64(h, item.size);
    }
    return (h == 0) ? 1ULL : h;
}

std::vector<BindingItem> CanonicalizeItems(std::span<const BindingItem> items) {
    std::vector<BindingItem> sorted(items.begin(), items.end());
    if (!IsCanonicalSorted(sorted)) {
        std::sort(sorted.begin(), sorted.end(), [](const BindingItem& x, const BindingItem& y) {
            if (x.binding != y.binding) return x.binding < y.binding;
            return x.arrayElement < y.arrayElement;
        });
    }
    return sorted;
}

struct CachedBindingEntry {
    Handle<BindingLayout> layout;
    std::vector<BindingItem> canonicalItems;
    Handle<BindingSet> handle;
    uint64_t lastUsedFrame = 0;
    std::vector<SubmissionToken> tokens;
};

class DescriptorCacheImpl final : public DescriptorCache {
public:
    DescriptorCacheImpl(Device& device, const DescriptorCacheDesc& desc)
        : device_(device),
          maxIdleFrames_(std::max<uint32_t>(1u, desc.maxIdleFrames)),
          setsPerPoolHint_(std::max<uint32_t>(1u, desc.setsPerPoolHint)) {}

    ~DescriptorCacheImpl() override { Shutdown(); }

    void BeginFrame(uint64_t frameIndex) override {
        std::lock_guard<std::mutex> lock(mutex_);
        currentFrame_ = frameIndex;
    }

    Result AcquireOrUpdateSet(const BindingSetDesc& desc, uint64_t contentHash,
                              Handle<BindingSet>& out) override {
        out = {};
        if (!desc.layout.IsValid()) {
            return Result::Failure(ErrorCode::InvalidArgument,
                                   "DescriptorCache requires valid BindingLayout");
        }

        // Zero-allocation fast path on cache hit (99% of calls have <= 32 already-sorted items)
        BindingItem stackBuf[32];
        std::vector<BindingItem> heapBuf;
        std::span<const BindingItem> canonicalView = desc.items;
        if (!IsCanonicalSorted(desc.items)) {
            if (desc.items.size() <= 32u) {
                std::copy(desc.items.begin(), desc.items.end(), stackBuf);
                std::sort(stackBuf, stackBuf + desc.items.size(),
                          [](const BindingItem& x, const BindingItem& y) {
                              if (x.binding != y.binding) return x.binding < y.binding;
                              return x.arrayElement < y.arrayElement;
                          });
                canonicalView = std::span<const BindingItem>(stackBuf, desc.items.size());
            } else {
                heapBuf = CanonicalizeItems(desc.items);
                canonicalView = heapBuf;
            }
        }
        uint64_t keyHash =
            (contentHash != 0) ? contentHash : HashCanonicalSpan(desc.layout, canonicalView);

        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) {
            return Result::Failure(ErrorCode::InvalidState, "DescriptorCache is shut down");
        }

        auto bucketIt = buckets_.find(keyHash);
        if (bucketIt != buckets_.end()) {
            for (auto& entry : bucketIt->second) {
                if (!SameHandleExact(entry.layout, desc.layout)) continue;
                if (entry.canonicalItems.size() != canonicalView.size()) continue;
                bool allMatch = true;
                for (size_t i = 0; i < canonicalView.size(); ++i) {
                    if (!SameBindingItemExact(entry.canonicalItems[i], canonicalView[i])) {
                        allMatch = false;
                        break;
                    }
                }
                if (allMatch) {
                    entry.lastUsedFrame = currentFrame_;
                    ++cacheHits_;
                    out = entry.handle;
                    return Result::Success();
                }
            }
        }

        Handle<BindingSet> created{};
        Result r = device_.CreateBindingSet(desc, created);
        if (!r.ok()) return r;

        CachedBindingEntry entry{};
        entry.layout = desc.layout;
        if (!heapBuf.empty()) {
            entry.canonicalItems = std::move(heapBuf);
        } else {
            entry.canonicalItems.assign(canonicalView.begin(), canonicalView.end());
        }
        entry.handle = created;
        entry.lastUsedFrame = currentFrame_;
        buckets_[keyHash].push_back(std::move(entry));
        ++allocatedSets_;
        ++cacheMisses_;
        out = created;
        return Result::Success();
    }

    Result AcquireStageSplitSet(const BindingSetDesc& desc, const StageSplitBindingHint& hint,
                                Handle<BindingSet>& out) override {
        if (hint.allowCachedReuse) {
            return AcquireOrUpdateSet(desc, 0, out);
        }
        out = {};
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) {
            return Result::Failure(ErrorCode::InvalidState, "DescriptorCache is shut down");
        }
        Handle<BindingSet> created{};
        Result r = device_.CreateBindingSet(desc, created);
        if (!r.ok()) return r;

        TransientEntry te{};
        te.handle = created;
        te.createdFrame = currentFrame_;
        transientSets_.push_back(std::move(te));
        ++allocatedSets_;
        ++cacheMisses_;
        out = created;
        return Result::Success();
    }

    void TrackSetSubmission(Handle<BindingSet> set, const SubmissionToken& token) override {
        if (!set.IsValid() || !token.IsValid()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& [hash, vec] : buckets_) {
            for (auto& entry : vec) {
                if (SameHandleExact(entry.handle, set)) {
                    entry.tokens.push_back(token);
                    return;
                }
            }
        }
        for (auto& te : transientSets_) {
            if (SameHandleExact(te.handle, set)) {
                te.tokens.push_back(token);
                return;
            }
        }
    }

    void CollectExpiredSets(uint64_t completedFrameIndex) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) return;

        auto tokensReady = [&](const std::vector<SubmissionToken>& toks) {
            for (const auto& t : toks) {
                if (t.IsValid() && !device_.IsTokenComplete(t)) return false;
            }
            return true;
        };

        for (auto it = buckets_.begin(); it != buckets_.end();) {
            auto& vec = it->second;
            size_t writeIdx = 0;
            for (size_t i = 0; i < vec.size(); ++i) {
                bool expired =
                    (completedFrameIndex >= vec[i].lastUsedFrame + maxIdleFrames_) &&
                    tokensReady(vec[i].tokens);
                if (expired) {
                    (void)device_.Destroy(vec[i].handle);
                    if (allocatedSets_ > 0) --allocatedSets_;
                } else {
                    if (writeIdx != i) vec[writeIdx] = std::move(vec[i]);
                    ++writeIdx;
                }
            }
            vec.resize(writeIdx);
            if (vec.empty()) {
                it = buckets_.erase(it);
            } else {
                ++it;
            }
        }

        size_t tWrite = 0;
        for (size_t i = 0; i < transientSets_.size(); ++i) {
            bool expired = (completedFrameIndex > transientSets_[i].createdFrame) &&
                           tokensReady(transientSets_[i].tokens);
            if (expired) {
                (void)device_.Destroy(transientSets_[i].handle);
                if (allocatedSets_ > 0) --allocatedSets_;
            } else {
                if (tWrite != i) transientSets_[tWrite] = std::move(transientSets_[i]);
                ++tWrite;
            }
        }
        transientSets_.resize(tWrite);
    }

    DescriptorCacheStats GetCacheStats() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        DescriptorCacheStats s{};
        s.cacheHits = cacheHits_;
        s.cacheMisses = cacheMisses_;
        s.allocatedSets = allocatedSets_;
        s.activePools = (allocatedSets_ == 0)
                            ? 0
                            : ((allocatedSets_ + setsPerPoolHint_ - 1) / setsPerPoolHint_);
        return s;
    }

    void Shutdown() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) return;
        isShutdown_ = true;
        for (auto& [hash, vec] : buckets_) {
            for (auto& entry : vec) {
                (void)device_.Destroy(entry.handle);
            }
        }
        buckets_.clear();
        for (auto& te : transientSets_) {
            (void)device_.Destroy(te.handle);
        }
        transientSets_.clear();
        allocatedSets_ = 0;
    }

private:
    struct TransientEntry {
        Handle<BindingSet> handle;
        uint64_t createdFrame = 0;
        std::vector<SubmissionToken> tokens;
    };

    Device& device_;
    uint32_t maxIdleFrames_ = 64;
    uint32_t setsPerPoolHint_ = 128;

    mutable std::mutex mutex_;
    bool isShutdown_ = false;
    uint64_t currentFrame_ = 0;
    uint64_t cacheHits_ = 0;
    uint64_t cacheMisses_ = 0;
    uint64_t allocatedSets_ = 0;
    std::unordered_map<uint64_t, std::vector<CachedBindingEntry>> buckets_;
    std::vector<TransientEntry> transientSets_;
};

}  // namespace

uint64_t ComputeBindingSetHash(const BindingSetDesc& desc) {
    if (IsCanonicalSorted(desc.items)) {
        return HashCanonicalSpan(desc.layout, desc.items);
    }
    if (desc.items.size() <= 32u) {
        BindingItem stackBuf[32];
        std::copy(desc.items.begin(), desc.items.end(), stackBuf);
        std::sort(stackBuf, stackBuf + desc.items.size(),
                  [](const BindingItem& x, const BindingItem& y) {
                      if (x.binding != y.binding) return x.binding < y.binding;
                      return x.arrayElement < y.arrayElement;
                  });
        return HashCanonicalSpan(desc.layout, std::span<const BindingItem>(stackBuf, desc.items.size()));
    }
    auto canonical = CanonicalizeItems(desc.items);
    return HashCanonicalSpan(desc.layout, canonical);
}

Result CreateDescriptorCache(Device& device, std::unique_ptr<DescriptorCache>& out,
                             const DescriptorCacheDesc& desc) {
    out = std::make_unique<DescriptorCacheImpl>(device, desc);
    return Result::Success();
}

}  // namespace rhi
