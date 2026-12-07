#include "engine/rhi/core/resource_pool.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace rhi {
namespace {

struct BufferPoolKey {
    uint64_t size = 0;
    BufferUsage usage = BufferUsage::None;
    MemoryType memory = MemoryType::GpuOnly;
    SharingMode sharing = SharingMode::Exclusive;
    uint32_t structuredStride = 0;

    bool operator==(const BufferPoolKey& o) const noexcept {
        return size == o.size && usage == o.usage && memory == o.memory && sharing == o.sharing &&
               structuredStride == o.structuredStride;
    }
};

struct BufferPoolKeyHash {
    size_t operator()(const BufferPoolKey& k) const noexcept {
        size_t h = std::hash<uint64_t>{}(k.size);
        h ^= static_cast<size_t>(k.usage) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.memory) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.sharing) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.structuredStride) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};

struct TexturePoolKey {
    TextureType type = TextureType::Texture2D;
    Format format = Format::Undefined;
    Extent3D extent{};
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    uint32_t sampleCount = 1;
    MemoryType memory = MemoryType::GpuOnly;
    TextureUsage usage = TextureUsage::None;
    SharingMode sharing = SharingMode::Exclusive;
    std::vector<Format> allowedViewFormats;

    bool operator==(const TexturePoolKey& o) const noexcept {
        return type == o.type && format == o.format && extent == o.extent &&
               mipLevels == o.mipLevels && arrayLayers == o.arrayLayers &&
               sampleCount == o.sampleCount && memory == o.memory && usage == o.usage &&
               sharing == o.sharing && allowedViewFormats == o.allowedViewFormats;
    }
};

struct TexturePoolKeyHash {
    size_t operator()(const TexturePoolKey& k) const noexcept {
        size_t h = static_cast<size_t>(k.type) * 2654435761u;
        h ^= static_cast<size_t>(k.format) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.extent.width) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.extent.height) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.extent.depth) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.mipLevels) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.arrayLayers) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.sampleCount) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.memory) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.usage) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.sharing) + 0x9e3779b9 + (h << 6) + (h >> 2);
        for (Format f : k.allowedViewFormats) {
            h ^= static_cast<size_t>(f) + 0x9e3779b9 + (h << 6) + (h >> 2);
        }
        return h;
    }
};

BufferPoolKey MakeBufferKey(const BufferDesc& d) {
    return BufferPoolKey{d.size, d.usage, d.memory, d.sharing, d.structuredStride};
}

TexturePoolKey MakeTextureKey(const TextureDesc& d) {
    TexturePoolKey k{};
    k.type = d.type;
    k.format = d.format;
    k.extent = d.extent;
    k.mipLevels = d.mipLevels;
    k.arrayLayers = d.arrayLayers;
    k.sampleCount = d.sampleCount;
    k.memory = d.memory;
    k.usage = d.usage;
    k.sharing = d.sharing;
    k.allowedViewFormats.assign(d.allowedViewFormats.begin(), d.allowedViewFormats.end());
    std::sort(k.allowedViewFormats.begin(), k.allowedViewFormats.end());
    return k;
}

class ResourcePoolImpl final : public ResourcePool {
public:
    explicit ResourcePoolImpl(Device& device) : device_(device) {}
    ~ResourcePoolImpl() override { Shutdown(); }

    Result AcquireBuffer(const BufferDesc& desc, Handle<Buffer>& out) override {
        out = {};
        BufferPoolKey key = MakeBufferKey(desc);

        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) {
            return Result::Failure(ErrorCode::InvalidState, "ResourcePool is shut down");
        }

        auto it = idleBuffers_.find(key);
        if (it != idleBuffers_.end()) {
            auto& bucket = it->second;
            for (size_t i = 0; i < bucket.size(); ++i) {
                if (AreAllTokensComplete(bucket[i].tokens)) {
                    Handle<Buffer> h = bucket[i].handle;
                    bucket.erase(bucket.begin() + static_cast<std::ptrdiff_t>(i));
                    activeBuffers_[h.index] = {h, key};
                    ++stats_.bufferHits;
                    if (stats_.idleBuffers > 0) --stats_.idleBuffers;
                    out = h;
                    return Result::Success();
                }
            }
        }

        Handle<Buffer> created{};
        Result r = device_.CreateBuffer(desc, created);
        if (!r.ok()) return r;

        activeBuffers_[created.index] = {created, key};
        ++stats_.bufferMisses;
        ++stats_.totalAllocatedBuffers;
        out = created;
        return Result::Success();
    }

    Result AcquireTexture(const TextureDesc& desc, Handle<Texture>& out) override {
        out = {};
        TexturePoolKey key = MakeTextureKey(desc);

        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) {
            return Result::Failure(ErrorCode::InvalidState, "ResourcePool is shut down");
        }

        auto it = idleTextures_.find(key);
        if (it != idleTextures_.end()) {
            auto& bucket = it->second;
            for (size_t i = 0; i < bucket.size(); ++i) {
                if (AreAllTokensComplete(bucket[i].tokens)) {
                    Handle<Texture> h = bucket[i].handle;
                    bucket.erase(bucket.begin() + static_cast<std::ptrdiff_t>(i));
                    activeTextures_[h.index] = {h, key};
                    ++stats_.textureHits;
                    if (stats_.idleTextures > 0) --stats_.idleTextures;
                    out = h;
                    return Result::Success();
                }
            }
        }

        Handle<Texture> created{};
        Result r = device_.CreateTexture(desc, created);
        if (!r.ok()) return r;

        activeTextures_[created.index] = {created, key};
        ++stats_.textureMisses;
        ++stats_.totalAllocatedTextures;
        out = created;
        return Result::Success();
    }

    void ReleaseBuffer(Handle<Buffer> buf, std::span<const SubmissionToken> uses) override {
        if (!buf.IsValid()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) return;

        BufferPoolKey key{};
        auto it = activeBuffers_.find(buf.index);
        if (it != activeBuffers_.end() && it->second.handle == buf) {
            key = it->second.key;
            activeBuffers_.erase(it);
        } else {
            BufferInfo info = device_.GetBufferInfo(buf);
            if (info.size == 0) return;
            key = BufferPoolKey{info.size, info.usage, info.memory, SharingMode::Exclusive,
                                info.structuredStride};
        }

        IdleBufferEntry entry{};
        entry.handle = buf;
        entry.releasedFrame = currentFrame_;
        entry.tokens.assign(uses.begin(), uses.end());
        idleBuffers_[key].push_back(std::move(entry));
        ++stats_.idleBuffers;
    }

    void ReleaseTexture(Handle<Texture> tex, std::span<const SubmissionToken> uses) override {
        if (!tex.IsValid()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) return;

        TexturePoolKey key{};
        auto it = activeTextures_.find(tex.index);
        if (it != activeTextures_.end() && it->second.handle == tex) {
            key = it->second.key;
            activeTextures_.erase(it);
        } else {
            TextureInfo info = device_.GetTextureInfo(tex);
            if (info.format == Format::Undefined) return;
            key.type = info.type;
            key.format = info.format;
            key.extent = info.extent;
            key.mipLevels = info.mipLevels;
            key.arrayLayers = info.arrayLayers;
            key.sampleCount = info.sampleCount;
            key.usage = info.usage;
        }

        IdleTextureEntry entry{};
        entry.handle = tex;
        entry.releasedFrame = currentFrame_;
        entry.tokens.assign(uses.begin(), uses.end());
        idleTextures_[key].push_back(std::move(entry));
        ++stats_.idleTextures;
    }

    void AdvanceFrame() override {
        std::lock_guard<std::mutex> lock(mutex_);
        ++currentFrame_;
    }

    void TrimUnused(uint32_t maxIdleFrames) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) return;

        for (auto it = idleBuffers_.begin(); it != idleBuffers_.end();) {
            auto& vec = it->second;
            size_t w = 0;
            for (size_t i = 0; i < vec.size(); ++i) {
                bool cold = (currentFrame_ >= vec[i].releasedFrame + maxIdleFrames) &&
                            AreAllTokensComplete(vec[i].tokens);
                if (cold) {
                    (void)device_.Destroy(vec[i].handle);
                    if (stats_.idleBuffers > 0) --stats_.idleBuffers;
                    if (stats_.totalAllocatedBuffers > 0) --stats_.totalAllocatedBuffers;
                } else {
                    if (w != i) vec[w] = std::move(vec[i]);
                    ++w;
                }
            }
            vec.resize(w);
            if (vec.empty()) it = idleBuffers_.erase(it);
            else ++it;
        }

        for (auto it = idleTextures_.begin(); it != idleTextures_.end();) {
            auto& vec = it->second;
            size_t w = 0;
            for (size_t i = 0; i < vec.size(); ++i) {
                bool cold = (currentFrame_ >= vec[i].releasedFrame + maxIdleFrames) &&
                            AreAllTokensComplete(vec[i].tokens);
                if (cold) {
                    (void)device_.Destroy(vec[i].handle);
                    if (stats_.idleTextures > 0) --stats_.idleTextures;
                    if (stats_.totalAllocatedTextures > 0) --stats_.totalAllocatedTextures;
                } else {
                    if (w != i) vec[w] = std::move(vec[i]);
                    ++w;
                }
            }
            vec.resize(w);
            if (vec.empty()) it = idleTextures_.erase(it);
            else ++it;
        }
    }

    ResourcePoolStats GetStats() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

    void Shutdown() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isShutdown_) return;
        isShutdown_ = true;

        for (auto& [k, vec] : idleBuffers_) {
            for (auto& e : vec) (void)device_.Destroy(e.handle);
        }
        idleBuffers_.clear();
        for (auto& [idx, act] : activeBuffers_) {
            (void)device_.Destroy(act.handle);
        }
        activeBuffers_.clear();

        for (auto& [k, vec] : idleTextures_) {
            for (auto& e : vec) (void)device_.Destroy(e.handle);
        }
        idleTextures_.clear();
        for (auto& [idx, act] : activeTextures_) {
            (void)device_.Destroy(act.handle);
        }
        activeTextures_.clear();

        stats_.idleBuffers = 0;
        stats_.idleTextures = 0;
        stats_.totalAllocatedBuffers = 0;
        stats_.totalAllocatedTextures = 0;
    }

private:
    bool AreAllTokensComplete(const std::vector<SubmissionToken>& tokens) const {
        for (const auto& t : tokens) {
            if (t.IsValid() && !device_.IsTokenComplete(t)) return false;
        }
        return true;
    }

    struct ActiveBufferEntry {
        Handle<Buffer> handle;
        BufferPoolKey key;
    };
    struct ActiveTextureEntry {
        Handle<Texture> handle;
        TexturePoolKey key;
    };
    struct IdleBufferEntry {
        Handle<Buffer> handle;
        uint64_t releasedFrame = 0;
        std::vector<SubmissionToken> tokens;
    };
    struct IdleTextureEntry {
        Handle<Texture> handle;
        uint64_t releasedFrame = 0;
        std::vector<SubmissionToken> tokens;
    };

    Device& device_;
    mutable std::mutex mutex_;
    bool isShutdown_ = false;
    uint64_t currentFrame_ = 0;
    ResourcePoolStats stats_{};

    std::unordered_map<BufferPoolKey, std::vector<IdleBufferEntry>, BufferPoolKeyHash> idleBuffers_;
    std::unordered_map<uint32_t, ActiveBufferEntry> activeBuffers_;
    std::unordered_map<TexturePoolKey, std::vector<IdleTextureEntry>, TexturePoolKeyHash>
        idleTextures_;
    std::unordered_map<uint32_t, ActiveTextureEntry> activeTextures_;
};

}  // namespace

Result CreateResourcePool(Device& device, std::unique_ptr<ResourcePool>& out) {
    out = std::make_unique<ResourcePoolImpl>(device);
    return Result::Success();
}

}  // namespace rhi
