#pragma once

#include <cstdint>
#include <memory>

#include "engine/rhi/core/device.h"

namespace rhi {

struct DescriptorCacheStats {
    uint64_t cacheHits = 0;
    uint64_t cacheMisses = 0;
    uint64_t activePools = 0;
    uint64_t allocatedSets = 0;
};

// 按着色器阶段与更新频率拆分的绑定布局约定
struct StageSplitBindingHint {
    ShaderStageFlags stageMask = ShaderStageFlags::AllGraphics;
    uint32_t setSlot = 0;          // 0: 帧全局, 1: Pass级, 2: Vertex阶段, 3: Fragment阶段
    bool allowCachedReuse = true;  // 命中相同资源版本摘要时跳过后端描述符重写
};

struct DescriptorCacheDesc {
    uint32_t maxIdleFrames = 64;
    uint32_t setsPerPoolHint = 128;
};

uint64_t ComputeBindingSetHash(const BindingSetDesc& desc);

class DescriptorCache {
public:
    virtual ~DescriptorCache() = default;

    virtual void BeginFrame(uint64_t frameIndex) = 0;

    // 根据 BindingLayout 与绑定项摘要查找或分配缓存的后端描述符集
    [[nodiscard]] virtual Result AcquireOrUpdateSet(const BindingSetDesc& desc,
                                                    uint64_t contentHash,
                                                    Handle<BindingSet>& out) = 0;

    // 按阶段提示辅助获取（allowCachedReuse == false 时直接创建受帧生命周期托管的临时集）
    [[nodiscard]] virtual Result AcquireStageSplitSet(const BindingSetDesc& desc,
                                                      const StageSplitBindingHint& hint,
                                                      Handle<BindingSet>& out) = 0;

    // 可选绑定提交水位，确保未完成 GPU 引用的描述符集不会被提前回收
    virtual void TrackSetSubmission(Handle<BindingSet> set, const SubmissionToken& token) = 0;

    // 推进帧槽；安全回收已超过帧生命周期且无未完成 GPU 引用的临时描述符集
    virtual void CollectExpiredSets(uint64_t completedFrameIndex) = 0;

    virtual DescriptorCacheStats GetCacheStats() const = 0;
    virtual void Shutdown() = 0;
};

[[nodiscard]] Result CreateDescriptorCache(Device& device,
                                           std::unique_ptr<DescriptorCache>& out,
                                           const DescriptorCacheDesc& desc = {});

}  // namespace rhi
