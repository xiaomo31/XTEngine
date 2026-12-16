#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "renderer/graph/gpu_profiler.h"
#include "rhi/core/rhi.h"

namespace renderer::graph {

enum class ResourceAccess : uint32_t {
    ReadSampled,
    ReadUniform,
    ReadStorage,
    ReadVertex,
    ReadIndex,
    ReadIndirectArgs,
    ReadAccelerationStructure,
    WriteRenderTarget,
    WriteDepthStencil,
    ReadDepthStencil,
    WriteStorage,
    ReadWriteStorage,
    WriteAccelerationStructure,
    CopySrc,
    CopyDst,
};

struct PassResourceUsage {
    uint32_t virtualResourceId = 0;
    ResourceAccess access = ResourceAccess::ReadSampled;
    rhi::TextureSubresourceRange range{};
};

struct LifetimeInterval {
    uint32_t firstUse = 0;  // 1-indexed live pass index (0 if culled/unused)
    uint32_t lastUse = 0;   // 1-indexed live pass index
    bool isLive = false;
};

class RenderGraphPassResources {
public:
    rhi::Handle<rhi::Texture> GetTexture(uint32_t virtualResourceId) const;
    rhi::Handle<rhi::TextureView> GetTextureView(uint32_t virtualResourceId) const;
    rhi::Handle<rhi::Buffer> GetBuffer(uint32_t virtualResourceId) const;
    rhi::Handle<rhi::AccelerationStructure> GetAccelerationStructure(
        uint32_t virtualResourceId) const;
    rhi::Handle<rhi::BindlessHeap> GetBindlessHeap() const noexcept { return bindlessHeap_; }

private:
    friend class RenderGraph;
    std::vector<rhi::Handle<rhi::Texture>> textures_;
    std::vector<rhi::Handle<rhi::TextureView>> textureViews_;
    std::vector<rhi::Handle<rhi::Buffer>> buffers_;
    std::vector<rhi::Handle<rhi::AccelerationStructure>> accelStructs_;
    rhi::Handle<rhi::BindlessHeap> bindlessHeap_{};
};

struct RenderGraphStats {
    uint32_t totalPasses = 0;
    uint32_t livePasses = 0;
    uint32_t culledPasses = 0;
    uint32_t submissionBatches = 0;
    uint32_t crossQueueSyncCount = 0;
    uint32_t asyncOverlapPasses = 0;
    uint64_t emittedBarriers = 0;
    uint64_t redundantBarriersEliminated = 0;
    uint64_t transientPeakBytes = 0;
    bool compiledCacheHit = false;
};

class RenderGraphBuilder {
public:
    virtual ~RenderGraphBuilder() = default;

    virtual uint32_t CreateTransientTexture(const rhi::TextureDesc& desc) = 0;
    virtual uint32_t CreateTransientBuffer(const rhi::BufferDesc& desc) = 0;

    virtual uint32_t ImportExternalTexture(rhi::Handle<rhi::Texture> tex,
                                           rhi::ResourceState initialState,
                                           rhi::ResourceState finalState) = 0;
    virtual uint32_t ImportExternalBuffer(rhi::Handle<rhi::Buffer> buf,
                                          rhi::ResourceState initialState,
                                          rhi::ResourceState finalState) = 0;
    virtual uint32_t ImportExternalAccelerationStructure(
        rhi::Handle<rhi::AccelerationStructure> as, rhi::ResourceState initialState,
        rhi::ResourceState finalState) = 0;

    // 导入交换链当前帧后备缓冲：自动按需挂载 imageReady 等待信号，并在帧末转换至 Present 及录制 PrepareForPresent
    virtual uint32_t ImportSwapChainImage(rhi::Handle<rhi::SwapChain> swapChain,
                                          rhi::Handle<rhi::Texture> backbufferTex,
                                          uint32_t imageIndex,
                                          const rhi::SubmissionToken& imageReadyToken = {}) = 0;

    virtual void AddPass(const char* name, rhi::QueueType queue,
                         std::span<const PassResourceUsage> usages,
                         std::function<void(rhi::CommandList&)> recordFn) = 0;

    virtual void AddPass(
        const char* name, rhi::QueueType queue, std::span<const PassResourceUsage> usages,
        std::function<void(rhi::CommandList&, const RenderGraphPassResources&)> recordFn,
        bool hasSideEffects = false) = 0;
};

class RenderGraph final : public RenderGraphBuilder {
public:
    RenderGraph();
    ~RenderGraph() override;

    // 清空当前帧声明的虚拟资源与 Pass，但保留拓扑编译缓存与内部瞬态池
    void Reset();

    // 显式释放内部持有的 RHI 瞬态资源池
    void Shutdown(rhi::Device& device);

    // 可选注入外部创建的 TransientResourcePool（若未设置且后端支持 memoryAliasing 则按需自建）
    void SetTransientPool(rhi::Handle<rhi::TransientResourcePool> externalPool);

    // 注册本帧供各 Pass 共用的全局 BindlessHeap 句柄（通过 RenderGraphPassResources::GetBindlessHeap 获取）
    void SetBindlessHeap(rhi::Handle<rhi::BindlessHeap> heap) noexcept {
        frameBindlessHeap_ = heap;
    }
    rhi::Handle<rhi::BindlessHeap> GetBindlessHeap() const noexcept { return frameBindlessHeap_; }

    // 挂载可选 GPU 时间戳剖析器（由外部持有生命周期，RenderGraph 仅在 ExecuteParallel 录制期注入查询）
    void SetGpuProfiler(GpuProfiler* profiler) noexcept { profiler_ = profiler; }
    GpuProfiler* GetGpuProfiler() const noexcept { return profiler_; }

    uint32_t CreateTransientTexture(const rhi::TextureDesc& desc) override;
    uint32_t CreateTransientBuffer(const rhi::BufferDesc& desc) override;

    uint32_t ImportExternalTexture(rhi::Handle<rhi::Texture> tex,
                                   rhi::ResourceState initialState,
                                   rhi::ResourceState finalState) override;
    uint32_t ImportExternalBuffer(rhi::Handle<rhi::Buffer> buf,
                                  rhi::ResourceState initialState,
                                  rhi::ResourceState finalState) override;
    uint32_t ImportExternalAccelerationStructure(rhi::Handle<rhi::AccelerationStructure> as,
                                                 rhi::ResourceState initialState,
                                                 rhi::ResourceState finalState) override;
    uint32_t ImportSwapChainImage(rhi::Handle<rhi::SwapChain> swapChain,
                                  rhi::Handle<rhi::Texture> backbufferTex,
                                  uint32_t imageIndex,
                                  const rhi::SubmissionToken& imageReadyToken = {}) override;

    void AddPass(const char* name, rhi::QueueType queue,
                 std::span<const PassResourceUsage> usages,
                 std::function<void(rhi::CommandList&)> recordFn) override;

    void AddPass(
        const char* name, rhi::QueueType queue, std::span<const PassResourceUsage> usages,
        std::function<void(rhi::CommandList&, const RenderGraphPassResources&)> recordFn,
        bool hasSideEffects = false) override;

    // 1. 裁剪无输出贡献的死 Pass；2. 队列感知拓扑排序（R-01）；3. 计算瞬态寿命；4. 生成屏障与精确跨队列等待计划
    [[nodiscard]] rhi::Result Compile(rhi::Device& device);

    // 驱动 RHI TransientResourcePool 分配别名资源、录制屏障并按拓扑批次提交执行
    [[nodiscard]] rhi::Result Execute(rhi::Device& device, rhi::CommandContext& ctx,
                                      rhi::SubmissionToken* outLastToken = nullptr);

    // 多工作线程并行录制各 Pass，主线程按编译拓扑序统一提交
    [[nodiscard]] rhi::Result ExecuteParallel(
        rhi::Device& device, std::span<rhi::CommandContext* const> contexts,
        rhi::SubmissionToken* outLastToken = nullptr);

    LifetimeInterval GetResourceLifetime(uint32_t virtualResourceId) const;
    std::span<const rhi::TransientPassSyncEdge> GetPassSyncEdges() const noexcept;
    std::vector<std::string> GetCompiledPassNames() const;
    std::string ExportGraphvizDot() const;
    std::string ExportMermaid() const;
    std::span<const rhi::SubmissionToken> GetLastSubmittedTokens() const noexcept {
        return lastSubmittedTokens_;
    }
    RenderGraphStats GetStats() const { return stats_; }

private:
    enum class ResourceKind : uint8_t {
        TransientTexture,
        TransientBuffer,
        ExternalTexture,
        ExternalBuffer,
        ExternalAccelerationStructure,
    };

    struct VirtualResourceNode {
        ResourceKind kind = ResourceKind::TransientTexture;
        rhi::TextureDesc texDesc{};
        rhi::BufferDesc bufDesc{};
        rhi::Handle<rhi::Texture> externalTex{};
        rhi::Handle<rhi::Buffer> externalBuf{};
        rhi::Handle<rhi::AccelerationStructure> externalAs{};
        rhi::ResourceState initialState = rhi::ResourceState::Undefined;
        rhi::ResourceState finalState = rhi::ResourceState::Undefined;
        rhi::Handle<rhi::SwapChain> swapChain{};
        uint32_t swapChainImageIndex = 0;
        rhi::SubmissionToken acquireWaitToken{};
    };

    struct PassNode {
        std::string name;
        rhi::QueueType requestedQueue = rhi::QueueType::Graphics;
        std::vector<PassResourceUsage> usages;
        std::function<void(rhi::CommandList&, const RenderGraphPassResources&)> recordFn;
        bool hasSideEffects = false;
    };

    struct PlannedBarrier {
        uint32_t virtualResourceId = 0;
        rhi::TextureSubresourceRange range{};
        rhi::ResourceState before = rhi::ResourceState::Undefined;
        rhi::ResourceState after = rhi::ResourceState::Undefined;
    };

    struct CompiledPass {
        uint32_t originalPassIndex = 0;
        rhi::QueueType resolvedQueue = rhi::QueueType::Graphics;
        std::vector<PlannedBarrier> preBarriers;
        std::vector<PlannedBarrier> postBarriers;
    };

    struct SubmissionBatch {
        rhi::QueueType queue = rhi::QueueType::Graphics;
        uint32_t firstCompiledPass = 0;
        uint32_t passCount = 0;
        std::vector<uint32_t> waitBatchIndices;
        std::vector<uint32_t> acquireWaitResourceIds;
    };

    struct CompiledPlan {
        uint64_t signature = 0;
        std::vector<CompiledPass> passes;
        std::vector<std::pair<uint32_t, uint32_t>> liveEdges;  // (srcLiveIdx, dstLiveIdx)
        std::vector<LifetimeInterval> lifetimes;
        std::vector<std::vector<uint32_t>> resourceUsePasses;  // 1-indexed live passes per resource
        std::vector<rhi::TransientPassSyncEdge> passSyncEdges;  // execution-order sync DAG
        std::vector<PlannedBarrier> epilogueBarriers;
        std::vector<SubmissionBatch> batches;
        uint32_t crossQueueSyncCount = 0;
        uint32_t asyncOverlapPasses = 0;
        uint64_t emittedBarriers = 0;
        uint64_t redundantEliminated = 0;
    };

    struct CachedDefaultView {
        rhi::Handle<rhi::Texture> texture{};
        rhi::Handle<rhi::TextureView> view{};
        rhi::Format format = rhi::Format::Undefined;
        rhi::TextureType type = rhi::TextureType::Texture2D;
        uint32_t arrayLayers = 1;
        uint64_t lastUsedFrame = 0;
    };

    struct RecordWorkerPool;

    uint64_t ComputeTopologySignature() const;
    static std::pair<rhi::ResourceState, bool> MapAccess(ResourceAccess access);
    static rhi::BarrierDesc MaterializeBarrier(const PlannedBarrier& pb,
                                               const RenderGraphPassResources& res);
    void DestroyCachedDefaultViews(rhi::Device& device);
    void PruneStaleDefaultViews(rhi::Device& device, uint64_t currentFrame);

    rhi::Device* boundDevice_ = nullptr;
    rhi::Handle<rhi::TransientResourcePool> ownedTransientPool_{};
    rhi::Handle<rhi::TransientResourcePool> externalTransientPool_{};
    rhi::Handle<rhi::BindlessHeap> frameBindlessHeap_{};
    GpuProfiler* profiler_ = nullptr;
    uint64_t executionFrameCounter_ = 0;

    std::vector<VirtualResourceNode> resources_;
    std::vector<PassNode> passes_;

    bool isCompiled_ = false;
    static constexpr size_t kMaxCachedPlans = 8;
    std::vector<std::unique_ptr<CompiledPlan>> planCache_;
    const CompiledPlan* activePlan_ = nullptr;
    std::unordered_map<uint64_t, CachedDefaultView> defaultViewCache_;
    std::unique_ptr<RecordWorkerPool> workerPool_;

    // Reusable per-frame scratch buffers (eliminate steady-state heap churn in ExecuteParallel)
    std::vector<std::string> scratchLiveNames_;
    std::vector<rhi::QueueType> scratchLiveQueues_;
    std::vector<rhi::Handle<rhi::CommandList>> scratchPassCmdHandles_;
    std::vector<rhi::CommandList*> scratchPassCmdPtrs_;
    std::vector<size_t> scratchPassCtxIndex_;
    std::vector<rhi::Result> scratchPassResults_;

    std::vector<rhi::SubmissionToken> lastSubmittedTokens_;
    RenderGraphStats stats_{};
};

}  // namespace renderer::graph
