#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "engine/rhi/core/device.h"

namespace rhi {

struct PooledResourceDesc {
    bool isTexture = false;
    BufferDesc bufferDesc{};
    TextureDesc textureDesc{};
    uint64_t reuseCooldownFrames = 2;  // 至少等待对应队列 token 完成后才允许再次出池
};

struct ResourcePoolStats {
    uint64_t bufferHits = 0;
    uint64_t bufferMisses = 0;
    uint64_t textureHits = 0;
    uint64_t textureMisses = 0;
    uint64_t idleBuffers = 0;
    uint64_t idleTextures = 0;
    uint64_t totalAllocatedBuffers = 0;
    uint64_t totalAllocatedTextures = 0;
};

class ResourcePool {
public:
    virtual ~ResourcePool() = default;

    [[nodiscard]] virtual Result AcquireBuffer(const BufferDesc& desc, Handle<Buffer>& out) = 0;
    [[nodiscard]] virtual Result AcquireTexture(const TextureDesc& desc, Handle<Texture>& out) = 0;

    // 归还资源至池中（携带最近使用提交 token，所有队列 token 完成前不得被后续请求分配）
    virtual void ReleaseBuffer(Handle<Buffer> buf, std::span<const SubmissionToken> uses) = 0;
    virtual void ReleaseTexture(Handle<Texture> tex, std::span<const SubmissionToken> uses) = 0;

    // 推进池的帧计数器，供 TrimUnused 判断冷资源闲置帧数
    virtual void AdvanceFrame() = 0;

    // 帧边界回收超时未使用的冷资源以释放显存峰值
    virtual void TrimUnused(uint32_t maxIdleFrames) = 0;

    virtual ResourcePoolStats GetStats() const = 0;
    virtual void Shutdown() = 0;
};

[[nodiscard]] Result CreateResourcePool(Device& device, std::unique_ptr<ResourcePool>& out);

}  // namespace rhi
