#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "rhi/core/rhi.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/core/format_info.h"
#include "rhi/core/transient_dag.h"

namespace rhi::null_backend {

// ============================================================================
// 5.1 槽位状态与逐队列水位
// ============================================================================
enum class SlotState : uint8_t { Free, Alive, PendingDelete };

struct QueueWatermark {
    Queue* queue = nullptr;
    FenceValue value = 0;
};

template <typename Tag, typename Obj>
class SlotPool {
public:
    struct Slot {
        SlotState state = SlotState::Free;
        uint32_t generation = 0;
        DeviceId deviceId = 0;
        bool poolOwned = false;
        bool swapChainOwned = false;
        bool sbtOwned = false;
        QueueWatermark watermarks[kMaxQueues]{};
        uint32_t watermarkCount = 0;
        std::unique_ptr<Obj> object;
    };

    SlotPool() {
        // index 0 保留为无效哨兵
        slots_.emplace_back();
    }

    Handle<Tag> Allocate(DeviceId devId, std::unique_ptr<Obj> obj,
                         bool poolOwned = false, bool swapChainOwned = false,
                         bool sbtOwned = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        uint32_t idx = 0;
        if (!freeList_.empty()) {
            idx = freeList_.back();
            freeList_.pop_back();
            Slot& s = slots_[idx];
            s.generation++;  // 复用时再次递增，防止 ABA（3.2 规则 3）
        } else {
            idx = static_cast<uint32_t>(slots_.size());
            slots_.emplace_back();
            slots_[idx].generation = 1;  // 首次分配从 1 开始，0 严格代表从未分配
        }
        Slot& s = slots_[idx];
        s.state = SlotState::Alive;
        s.deviceId = devId;
        s.poolOwned = poolOwned;
        s.swapChainOwned = swapChainOwned;
        s.sbtOwned = sbtOwned;
        s.watermarkCount = 0;
        s.object = std::move(obj);
        return Handle<Tag>{idx, s.generation, devId};
    }

    ErrorCode Validate(Handle<Tag> h, DeviceId expectedDeviceId) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ValidateLocked(h, expectedDeviceId);
    }

    Obj* Get(Handle<Tag> h, DeviceId expectedDeviceId) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ValidateLocked(h, expectedDeviceId) != ErrorCode::Ok) return nullptr;
        return slots_[h.index].object.get();
    }

    // 遍历存活对象（供依赖校验/视图失效使用）
    void ForEachAlive(const std::function<void(uint32_t, Handle<Tag>, Obj&)>& fn) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (uint32_t i = 1; i < static_cast<uint32_t>(slots_.size()); ++i) {
            Slot& s = slots_[i];
            if (s.state == SlotState::Alive && s.object) {
                fn(i, Handle<Tag>{i, s.generation, s.deviceId}, *s.object);
            }
        }
    }

    Result MarkPendingDelete(Handle<Tag> h, DeviceId expectedDeviceId,
                             const QueueWatermark* wms, uint32_t wmCount,
                             bool bypassOwnershipCheck = false,
                             std::function<Result(Obj&)> preCheck = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        ErrorCode ec = ValidateLocked(h, expectedDeviceId);
        if (ec != ErrorCode::Ok) return Result::Failure(ec);
        Slot& s = slots_[h.index];
        if (!bypassOwnershipCheck && (s.poolOwned || s.swapChainOwned || s.sbtOwned)) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Cannot directly Destroy managed/pool/swapchain/sbt owned handle");
        }
        if (preCheck && s.object) {
            Result r = preCheck(*s.object);
            if (!r.ok()) return r;
        }
        s.state = SlotState::PendingDelete;
        s.generation++;  // 旧句柄立即失效（3.2 规则 2）
        s.watermarkCount = wmCount;
        for (uint32_t i = 0; i < wmCount && i < kMaxQueues; ++i) {
            s.watermarks[i] = wms[i];
        }
        pendingDelete_.push_back(h.index);
        return Result::Success();
    }

    // 立即失效并回收（如 SwapChain::Resize 同步等待后立即释放旧图像）
    void ForceReleaseHandle(Handle<Tag> h, DeviceId expectedDeviceId) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ValidateLocked(h, expectedDeviceId) != ErrorCode::Ok) return;
        Slot& s = slots_[h.index];
        s.generation++;
        s.object.reset();
        s.state = SlotState::Free;
        s.poolOwned = false;
        s.swapChainOwned = false;
        s.sbtOwned = false;
        s.watermarkCount = 0;
        freeList_.push_back(h.index);
    }

    size_t CollectGarbage(const std::function<void(Obj&)>& onReclaim = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t reclaimed = 0;
        std::vector<uint32_t> remaining;
        remaining.reserve(pendingDelete_.size());
        for (uint32_t idx : pendingDelete_) {
            Slot& s = slots_[idx];
            if (s.state != SlotState::PendingDelete) continue;
            bool canReclaim = true;
            for (uint32_t i = 0; i < s.watermarkCount; ++i) {
                if (s.watermarks[i].queue &&
                    s.watermarks[i].queue->GetCompletedValue() < s.watermarks[i].value) {
                    canReclaim = false;
                    break;
                }
            }
            if (!canReclaim) {
                remaining.push_back(idx);
                continue;
            }
            if (onReclaim && s.object) onReclaim(*s.object);
            s.object.reset();
            s.state = SlotState::Free;
            s.poolOwned = false;
            s.swapChainOwned = false;
            s.sbtOwned = false;
            s.watermarkCount = 0;
            freeList_.push_back(idx);
            ++reclaimed;
        }
        pendingDelete_.swap(remaining);
        return reclaimed;
    }

    size_t PendingDeleteCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return pendingDelete_.size();
    }

    void ClearAll() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (uint32_t i = 1; i < static_cast<uint32_t>(slots_.size()); ++i) {
            Slot& s = slots_[i];
            if (s.state != SlotState::Free) {
                s.generation++;
                s.object.reset();
                s.state = SlotState::Free;
                s.poolOwned = false;
                s.swapChainOwned = false;
                s.sbtOwned = false;
                s.watermarkCount = 0;
            }
        }
        pendingDelete_.clear();
        freeList_.clear();
    }

private:
    ErrorCode ValidateLocked(Handle<Tag> h, DeviceId expectedDeviceId) const {
        if (h.index == 0) return ErrorCode::InvalidHandle;
        if (h.deviceId != expectedDeviceId) return ErrorCode::ForeignHandle;
        if (h.index >= slots_.size()) return ErrorCode::InvalidHandle;
        const Slot& s = slots_[h.index];
        if (s.state == SlotState::Free && s.generation == 0) return ErrorCode::InvalidHandle;
        if (s.deviceId != expectedDeviceId) return ErrorCode::ForeignHandle;
        if (s.generation != h.generation) return ErrorCode::StaleHandle;
        if (s.state != SlotState::Alive) return ErrorCode::StaleHandle;
        return ErrorCode::Ok;
    }

    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::vector<uint32_t> freeList_;
    std::vector<uint32_t> pendingDelete_;
};

// ============================================================================
// Null 内部资源数据结构
// ============================================================================
class NullDevice;
class NullQueue;
class NullCommandList;

struct NullBufferObj {
    BufferInfo info{};
    SharingMode sharing = SharingMode::Exclusive;
    ResourceState initialState = ResourceState::Undefined;
    std::string debugName;
    std::vector<std::byte> data;
    bool mapped = false;
    bool isTransient = false;
    bool isAliasedReuse = false;
    bool hasPendingUnflushedUpload = false;
    FenceValue uploadReadyValue = 0;
};

struct NullBufferViewObj {
    Handle<Buffer> buffer;
    uint64_t offset = 0;
    uint64_t size = 0;
    Format format = Format::Undefined;
    uint32_t stride = 0;
    std::string debugName;
};

struct NullTextureObj {
    TextureInfo info{};
    SharingMode sharing = SharingMode::Exclusive;
    ResourceState initialState = ResourceState::Undefined;
    std::vector<Format> allowedViewFormats;
    std::string debugName;
    std::vector<std::byte> data;
    bool isTransient = false;
    bool isAliasedReuse = false;
    bool isSwapChainImage = false;
    bool transferOwnership = true;
    bool hasPendingUnflushedUpload = false;
};

struct NullTextureViewObj {
    Handle<Texture> texture;
    TextureViewType viewType = TextureViewType::Texture2D;
    Format format = Format::Undefined;
    TextureAspect aspect = TextureAspect::All;
    uint32_t baseMip = 0;
    uint32_t mipCount = 1;
    uint32_t baseArrayLayer = 0;
    uint32_t arrayLayerCount = 1;
    std::string debugName;
};

struct NullSamplerObj {
    SamplerDesc desc{};
    std::string debugName;
    std::atomic<uint32_t> immutableLayoutRefs{0};
};

struct NullShaderObj {
    ShaderStage stage = ShaderStage::Vertex;
    ShaderLanguage language = ShaderLanguage::SPIRV;
    std::vector<std::byte> bytecode;
    std::string entryPoint;
    std::string debugName;
    std::vector<ShaderResourceBinding> reflectionResources;
    std::vector<ShaderVertexInput> reflectionVertexInputs;
    ShaderReflection reflection{};
    std::atomic<uint32_t> pipelineRefs{0};
};

struct NullBindingLayoutObj {
    std::vector<BindingLayoutItem> items;
    bool isBindlessLayout = false;
    uint32_t bindlessBase = 0;
    std::string debugName;
    std::atomic<uint32_t> refCount{0};
};

struct NullPipelineLayoutObj {
    std::vector<Handle<BindingLayout>> bindingLayouts;
    uint32_t pushConstantSize = 0;
    std::string debugName;
    std::atomic<uint32_t> pipelineRefs{0};
};

struct NullPipelineCacheEntry {
    std::string key;
    PipelineType type = PipelineType::Graphics;
    Handle<PipelineLayout> layout;
    std::vector<Handle<Shader>> shaders;
    std::vector<Format> renderTargetFormats;
    Format depthFormat = Format::Undefined;
    uint32_t sampleCount = 1;
    bool depthWrite = false;
    bool stencilWrite = false;
    std::atomic<PipelineStatus> status{PipelineStatus::Ready};
    std::atomic<uint32_t> refCount{0};
    std::atomic<bool> cancelled{false};
    std::mutex waitMutex;
    std::condition_variable waitCv;
    std::future<void> asyncFuture;
};

struct NullPipelineObj {
    std::shared_ptr<NullPipelineCacheEntry> entry;
    std::string debugName;
    bool refsReleased = false;
};

struct NullBindingSetObj {
    Handle<BindingLayout> layout;
    std::vector<BindingItem> items;
    std::string debugName;
};

struct NullQueryPoolObj {
    QueryType type = QueryType::Timestamp;
    uint32_t count = 0;
    PipelineStatisticFlags statistics = PipelineStatisticFlags::None;
    std::string debugName;
    std::vector<bool> resetFlags;
    std::vector<QueryResult> results;
    Queue* lastWriteQueue = nullptr;
    FenceValue lastWriteValue = 0;
};

// ============================================================================
// 5.7 NullDebugLayer
// ============================================================================
class NullDebugLayer : public DebugLayer {
public:
    explicit NullDebugLayer(bool enabled) : enabled_(enabled) {}

    bool IsValidationEnabled() const override { return enabled_; }

    void ReportMessage(Severity severity, const char* category, const char* message) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ring_.size() >= kMaxDiagnostics) {
            ring_.erase(ring_.begin());
        }
        ring_.push_back(Diagnostic{severity, category ? category : "", message ? message : ""});
    }

    std::span<const Diagnostic> GetRecentDiagnostics() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot_ = ring_;
        return snapshot_;
    }

    void ClearDiagnostics() override {
        std::lock_guard<std::mutex> lock(mutex_);
        ring_.clear();
    }

    void SetEnabled(bool enabled) { enabled_ = enabled; }

private:
    static constexpr size_t kMaxDiagnostics = 512;
    bool enabled_ = false;
    mutable std::mutex mutex_;
    std::vector<Diagnostic> ring_;
    mutable std::vector<Diagnostic> snapshot_;
};

// ============================================================================
// 4.4 NullFence 与 NullQueue
// ============================================================================
class NullFence : public Fence {
public:
    Result Wait(FenceValue value, uint64_t timeoutNs) override;
    FenceValue GetCompletedValue() const override { return completed_.load(std::memory_order_acquire); }
    FenceValue GetLastSignaledValue() const override { return signaled_.load(std::memory_order_acquire); }

    FenceValue AdvanceSignaled() { return signaled_.fetch_add(1, std::memory_order_acq_rel) + 1; }
    void RollbackSignaled(FenceValue prev) { signaled_.store(prev, std::memory_order_release); }
    void SetCompleted(FenceValue v);

private:
    std::atomic<FenceValue> signaled_{0};
    std::atomic<FenceValue> completed_{0};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
};

class NullQueue : public Queue {
public:
    NullQueue(NullDevice* device, QueueType type, uint32_t queueId);

    Result Submit(const SubmitDesc& desc, SubmissionToken* out) override;
    Result WaitIdle() override;

    QueueType GetQueueType() const override { return type_; }
    Fence* GetTimelineFence() override { return &fence_; }
    FenceValue GetLastSubmittedValue() const override { return fence_.GetLastSignaledValue(); }
    FenceValue GetCompletedValue() const override { return fence_.GetCompletedValue(); }

    uint32_t GetQueueId() const { return queueId_; }
    NullFence& GetNullFence() { return fence_; }

private:
    NullDevice* device_ = nullptr;
    QueueType type_ = QueueType::Graphics;
    uint32_t queueId_ = 0;
    NullFence fence_;
    std::mutex submitMutex_;
};

// ============================================================================
// 5.2 两阶段 IR 命令列表
// ============================================================================
struct UsageEvent {
    enum class Kind : uint8_t { Buffer, Texture, AccelerationStructure };
    Kind kind = Kind::Buffer;
    uint32_t resourceSlot = 0;
    TextureSubresourceRange range{};
    ResourceState requiredState = ResourceState::Undefined;
    bool isWrite = false;
    bool isRenderPassAttachment = false;
    bool isManualBarrier = false;
    ResourceState manualBefore = ResourceState::Undefined;
    bool isTransientAliased = false;
    bool isTransientTexture = false;
    bool isTransientLoadOpLoad = false;
    bool isGlobalAsSync = false;
    uint32_t commandOrdinal = 0;
};

struct IrCommand {
    enum class Type : uint8_t {
        SetPipeline,
        SetRayTracingPipeline,
        SetBindingSet,
        SetBindlessHeap,
        SetPushConstants,
        SetVertexBuffer,
        SetIndexBuffer,
        SetViewport,
        SetScissor,
        SetStencilReference,
        SetBlendConstants,
        BeginRenderPass,
        EndRenderPass,
        Draw,
        DrawIndexed,
        DrawIndirect,
        DrawIndexedIndirect,
        DrawIndexedIndirectCount,
        Dispatch,
        DispatchIndirect,
        DispatchMesh,
        DispatchMeshIndirect,
        BuildAccelerationStructure,
        CopyAccelerationStructure,
        DispatchRays,
        DispatchRaysIndirect,
        CopyBuffer,
        CopyTexture,
        CopyBufferToTexture,
        CopyTextureToBuffer,
        ResolveTexture,
        ClearRenderTarget,
        ClearDepthStencil,
        ClearBuffer,
        ResetQueryPool,
        BeginQuery,
        EndQuery,
        WriteTimestamp,
        PrepareForPresent,
        ResourceBarrier,
        DebugLabel,
        UploadBufferCopy,
        UploadTextureCopy,
    };

    Type type = Type::Draw;
    uint32_t ordinal = 0;
    // 拷贝持有的数据（5.2/5.3 IR 边界要求）
    std::vector<std::byte> payload;
    Handle<Buffer> bufA;
    Handle<Buffer> bufB;
    Handle<Texture> texA;
    Handle<Texture> texB;
    Handle<TextureView> viewA;
    Handle<QueryPool> queryPool;
    Handle<SwapChain> swapChain;
    Handle<AccelerationStructure> asDst;
    Handle<AccelerationStructure> asSrc;
    Handle<ShaderBindingTable> sbt;
    Handle<BindlessHeap> bindlessHeap;
    uint64_t offsetA = 0;
    uint64_t offsetB = 0;
    uint64_t size = 0;
    uint32_t u32A = 0;
    uint32_t u32B = 0;
    uint32_t u32C = 0;
    uint32_t u32D = 0;
    AccelerationStructureBuildMode asBuildMode = AccelerationStructureBuildMode::Build;
    AccelerationStructureCopyMode asCopyMode = AccelerationStructureCopyMode::Clone;
    std::vector<GeometryDesc> asGeometries;
    BarrierDesc barrier{};
    CopyBufferTextureDesc copyBufTex{};
    std::string label;
};

class NullCommandList : public CommandList {
public:
    NullCommandList(NullDevice* device, const CommandListDesc& desc, bool autoBarriers);

    Result Begin() override;
    Result End() override;
    Result Reset() override;
    CommandListState GetState() const override { return state_; }
    CommandListLevel GetLevel() const override { return level_; }

    void SetPipeline(Handle<Pipeline>) override;
    void SetBindingSet(uint32_t slot, Handle<BindingSet>) override;
    void SetBindlessHeap(uint32_t setSlot, uint32_t bindingBase, Handle<BindlessHeap>) override;
    void SetPushConstants(uint32_t offset, std::span<const std::byte>) override;
    void SetVertexBuffer(uint32_t slot, Handle<Buffer>, uint64_t offset) override;
    void SetVertexBuffers(uint32_t firstSlot, std::span<const Handle<Buffer>> buffers,
                          std::span<const uint64_t> offsets) override;
    void SetIndexBuffer(Handle<Buffer>, uint64_t offset, IndexFormat) override;
    void SetViewport(const Viewport&) override;
    void SetScissor(const Rect&) override;
    void SetStencilReference(uint8_t reference) override;
    void SetBlendConstants(std::span<const float, 4> rgba) override;
    void BeginRenderPass(const RenderPassDesc&) override;
    void EndRenderPass() override;
    void ExecuteSecondary(std::span<CommandList* const> secondaries) override;
    void Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex,
              uint32_t firstInstance) override;
    void DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex,
                     int32_t vertexOffset, uint32_t firstInstance) override;
    void DrawIndirect(Handle<Buffer> args, uint64_t offset, uint32_t drawCount,
                      uint32_t stride) override;
    void DrawIndexedIndirect(Handle<Buffer> args, uint64_t offset, uint32_t drawCount,
                             uint32_t stride) override;
    void DrawIndexedIndirectCount(Handle<Buffer> args, uint64_t argsOffset,
                                  Handle<Buffer> countBuffer, uint64_t countOffset,
                                  uint32_t maxDrawCount, uint32_t stride) override;
    void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
    void DispatchIndirect(Handle<Buffer> args, uint64_t offset) override;
    void DispatchMesh(uint32_t x, uint32_t y, uint32_t z) override;
    void DispatchMeshIndirect(Handle<Buffer> args, uint64_t offset) override;
    void SetRayTracingPipeline(Handle<RayTracingPipeline>) override;
    void BuildAccelerationStructure(const AccelerationStructureBuildDesc&) override;
    void CopyAccelerationStructure(Handle<AccelerationStructure> dst,
                                   Handle<AccelerationStructure> src,
                                   AccelerationStructureCopyMode mode) override;
    void DispatchRays(const DispatchRaysDesc&) override;
    void DispatchRaysIndirect(const DispatchRaysIndirectDesc&) override;
    void CopyBuffer(Handle<Buffer> dst, uint64_t dstOffset, Handle<Buffer> src,
                    uint64_t srcOffset, uint64_t size) override;
    void CopyTexture(const CopyTextureDesc&) override;
    void CopyBufferToTexture(const CopyBufferTextureDesc&) override;
    void CopyTextureToBuffer(const CopyBufferTextureDesc&) override;
    void ResolveTexture(const ResolveTextureDesc&) override;
    void ClearRenderTarget(Handle<TextureView>, const ClearValue&) override;
    void ClearDepthStencil(Handle<TextureView>, float depth, uint8_t stencil) override;
    void ClearBuffer(Handle<Buffer>, uint64_t offset, uint64_t size, uint32_t value) override;
    void ResetQueryPool(Handle<QueryPool>, uint32_t first, uint32_t count) override;
    void BeginQuery(Handle<QueryPool>, uint32_t index) override;
    void EndQuery(Handle<QueryPool>, uint32_t index) override;
    void WriteTimestamp(Handle<QueryPool>, uint32_t index, TimestampPoint point) override;
    void PrepareForPresent(Handle<SwapChain>, uint32_t imageIndex) override;
    void ResourceBarrier(const BarrierDesc&) override;
    void ResourceBarriers(std::span<const BarrierDesc>) override;
    void BeginDebugLabel(const char* name) override;
    void EndDebugLabel() override;

    // 内部访问器
    QueueType GetQueueType() const { return queueType_; }
    bool IsAutomaticBarriers() const { return autoBarriers_; }
    bool IsInRenderPass() const { return inRenderPass_; }
    void UpdateInheritedRenderArea(const Rect& area) { inheritedRenderArea_ = area; }
    void MarkSubmitted(NullQueue* q, FenceValue v) {
        state_ = CommandListState::Submitted;
        submittedQueue_ = q;
        submittedValue_ = v;
    }
    void MarkInvalid() { state_ = CommandListState::Invalid; }
    bool HasRecordingError() const { return hasValidationError_; }
    const std::string& LastRecordingError() const { return lastValidationError_; }
    const std::vector<IrCommand>& GetCommands() const { return commands_; }
    const std::vector<UsageEvent>& GetUsageEvents() const { return usageEvents_; }
    const std::vector<Handle<BindlessHeap>>& GetReferencedBindlessHeaps() const {
        return referencedBindlessHeaps_;
    }
    const std::vector<NullCommandList*>& GetReferencedSecondaries() const {
        return referencedSecondaries_;
    }
    DynamicStateSnapshot GetDynamicState() const { return dynamicState_; }
    uint32_t GetRecordedDraws() const { return recordedDraws_; }
    uint32_t GetRecordedDispatches() const { return recordedDispatches_; }

    // 供 UploadManager / ReadbackManager 录制内部 IR 命令
    void AppendUploadBufferCommand(Handle<Buffer> dst, uint64_t offset,
                                   std::vector<std::byte> bytes);
    void AppendUploadTextureCommand(Handle<Texture> dst, std::vector<std::byte> bytes);
    void AppendReadbackCopyCommand(const CopyBufferTextureDesc& desc);

private:
    enum class BindPoint : uint8_t { None, Graphics, Compute, RayTracing };

    bool EnsureRecording(const char* op);
    void ReportValidation(const char* category, const std::string& msg);
    void RecordUsage(UsageEvent ev);

    NullDevice* device_ = nullptr;
    QueueType queueType_ = QueueType::Graphics;
    CommandListLevel level_ = CommandListLevel::Primary;
    bool autoBarriers_ = true;
    bool enableDebugLabels_ = true;
    std::string debugName_;
    CommandListState state_ = CommandListState::Initial;
    NullQueue* submittedQueue_ = nullptr;
    FenceValue submittedValue_ = 0;

    // Secondary 继承参数
    std::vector<Format> inheritedColorFormats_;
    Format inheritedDepthFormat_ = Format::Undefined;
    uint32_t inheritedSampleCount_ = 1;
    bool inheritedDepthReadOnly_ = false;
    Rect inheritedRenderArea_{};

    bool inRenderPass_ = false;
    bool hasValidationError_ = false;
    std::string lastValidationError_;

    // 当前 RenderPass 元数据
    std::vector<Format> currentPassColorFormats_;
    Format currentPassDepthFormat_ = Format::Undefined;
    uint32_t currentPassSampleCount_ = 1;
    bool currentPassDepthReadOnly_ = false;
    Extent2D currentPassExtent_{0, 0};

    // 三独立绑定点（Q-62）
    BindPoint activeBindPoint_ = BindPoint::None;
    Handle<Pipeline> boundGraphicsPipeline_;
    Handle<Pipeline> boundComputePipeline_;
    Handle<RayTracingPipeline> boundRtPipeline_;
    Handle<Buffer> boundIndexBuffer_;
    bool hasIndexBuffer_ = false;
    std::map<uint32_t, Handle<BindingSet>> boundSets_[3];
    std::map<std::pair<uint32_t, uint32_t>, Handle<BindlessHeap>> boundBindless_[3];

    // 查询嵌套校验
    bool queryActive_ = false;
    Handle<QueryPool> activeQueryPool_;
    uint32_t activeQueryIndex_ = 0;
    bool activeQueryStartedInPass_ = false;

    DynamicStateSnapshot dynamicState_{};
    uint32_t nextOrdinal_ = 0;
    uint32_t recordedDraws_ = 0;
    uint32_t recordedDispatches_ = 0;
    std::vector<IrCommand> commands_;
    std::vector<UsageEvent> usageEvents_;
    std::vector<Handle<BindlessHeap>> referencedBindlessHeaps_;
    std::vector<NullCommandList*> referencedSecondaries_;
};

// ============================================================================
// 4.5 & 4.6 UploadManager / ReadbackManager
// ============================================================================
class NullUploadManager : public UploadManager {
public:
    explicit NullUploadManager(NullDevice* device) : device_(device) {}

    Result UploadBuffer(const UploadBufferDesc&, std::span<const std::byte> data) override;
    Result UploadTexture(const UploadTextureDesc&) override;
    Result Flush(CommandList& list) override;
    uint64_t GetPendingBytes() const override { return pendingBytes_.load(std::memory_order_acquire); }

private:
    struct PendingOp {
        bool isBuffer = true;
        Handle<Buffer> buffer;
        Handle<Texture> texture;
        uint64_t offset = 0;
        std::vector<std::byte> data;
    };

    static constexpr uint64_t kStagingBudgetBytes = 64ull * 1024ull * 1024ull;
    NullDevice* device_ = nullptr;
    mutable std::mutex mutex_;
    std::vector<PendingOp> pending_;
    std::atomic<uint64_t> pendingBytes_{0};
};

class NullReadbackManager : public ReadbackManager {
public:
    explicit NullReadbackManager(NullDevice* device) : device_(device) {}

    Result Enqueue(CommandList& list, const ReadbackDesc&, ReadbackTicket* out) override;
    Result Register(const SubmissionToken& ready, ReadbackTicket& ticket) override;
    Result WaitFor(const ReadbackTicket&, std::span<std::byte> out, uint64_t timeoutNs) override;

private:
    NullDevice* device_ = nullptr;
};

// ============================================================================
// 4.14 BindlessHeap
// ============================================================================
enum class BindlessSlotState : uint8_t { Free, Bound, PendingFree };

class NullBindlessHeap : public BindlessHeap {
public:
    NullBindlessHeap(NullDevice* device, uint32_t heapId, const BindlessHeapDesc& desc);

    Result Allocate(BindlessType, BindlessIndex* out) override;
    Result WriteTexture(BindlessIndex, Handle<TextureView>) override;
    Result WriteStorageTexture(BindlessIndex, Handle<TextureView>) override;
    Result WriteSampler(BindlessIndex, Handle<Sampler>) override;
    Result WriteBuffer(BindlessIndex, Handle<Buffer>, uint64_t offset, uint64_t size) override;
    Result Free(BindlessIndex, std::span<const SubmissionToken> lastUses) override;

    uint32_t GetHeapId() const { return heapId_; }
    void RecordInFlightUse(const SubmissionToken& tok);
    bool HasInFlightUse() const;
    void ReclaimPending();

private:
    struct Slot {
        BindlessSlotState state = BindlessSlotState::Free;
        uint32_t generation = 1;
        bool written = false;
        std::vector<SubmissionToken> safeTokens;
    };
    struct TypePool {
        std::vector<Slot> slots;  // index 0 保留
        std::vector<uint32_t> freeList;
        std::vector<uint32_t> pendingFree;
    };

    Result ValidateIndexLocked(BindlessIndex idx, BindlessType expectedType);
    bool CheckUpdateAllowedLocked();

    NullDevice* device_ = nullptr;
    uint32_t heapId_ = 0;
    mutable std::mutex mutex_;
    TypePool pools_[4];
    std::vector<SubmissionToken> inFlightTokens_;
};

// ============================================================================
// 4.15 TransientResourcePool
// ============================================================================
class NullTransientResourcePool : public TransientResourcePool {
public:
    NullTransientResourcePool(NullDevice* device, const TransientPoolDesc& desc);

    void BeginFrame(uint64_t frameIndex) override;
    Result DeclarePasses(uint32_t passCount) override;
    Result DeclarePassSyncGraph(std::span<const TransientPassSyncEdge> edges) override;
    uint32_t BeginPass() override;
    void EndPass() override;
    Result AcquireTexture(const TransientTextureDesc&, Handle<Texture>& out) override;
    Result AcquireBuffer(const TransientBufferDesc&, Handle<Buffer>& out) override;
    Result EndFrame() override;
    uint64_t GetPeakBytes() const override { return peakBytes_.load(std::memory_order_acquire); }
    uint64_t GetBudgetBytes() const override { return desc_.budgetBytes; }

    bool IsFrameActive() const { return frameActive_; }
    void ForceFinalizeOnDestroy();

private:
    struct IntervalBlock {
        uint64_t sizeBytes = 0;
        std::vector<TransientPassReachability::ResourceUseSet> usedSets;
    };

    bool FindOrAllocBlock(uint64_t sizeBytes, TransientPassReachability::ResourceUseSet useSet,
                          bool& outAliasedReuse);

    NullDevice* device_ = nullptr;
    TransientPoolDesc desc_{};
    bool frameActive_ = false;
    uint32_t declaredPasses_ = 0;
    bool syncGraphDeclared_ = false;
    uint32_t passActive_ = 0;
    uint32_t nextPass_ = 1;
    uint32_t liveTextures_ = 0;
    uint32_t liveBuffers_ = 0;
    uint64_t currentBytes_ = 0;
    std::atomic<uint64_t> peakBytes_{0};
    TransientPassReachability reachability_;
    std::vector<IntervalBlock> blocks_;
    std::vector<Handle<Texture>> frameTextures_;
    std::vector<Handle<Buffer>> frameBuffers_;
};

// ============================================================================
// 4.16 ~ 4.18 光追对象
// ============================================================================
struct NullAccelerationStructureObj : public AccelerationStructure {
    AccelerationStructureType type = AccelerationStructureType::BottomLevel;
    uint64_t deviceAddress = 0;
    uint64_t sizeBytes = 0;
    uint64_t compactedSizeBytes = 0;
    bool allowUpdate = false;
    bool allowCompaction = false;
    bool isCompactTarget = false;
    Handle<AccelerationStructure> compactSource;
    uint32_t maxInstanceCount = 0;
    uint32_t builtInstanceCount = 0;
    bool clonedWithoutInputBuffers = false;

    struct GeomSignature {
        GeometryDesc::Kind kind = GeometryDesc::Kind::Triangles;
        bool indexed = false;
        IndexFormat indexFormat = IndexFormat::UInt32;
        uint32_t maxVertexCount = 0;
        uint32_t maxIndexCount = 0;
        uint32_t maxAabbCount = 0;
        uint32_t builtVertexCount = 0;
        uint32_t builtIndexCount = 0;
        uint32_t builtAabbCount = 0;
    };
    std::vector<GeomSignature> geomSigs;

    // 5.18 水位追踪
    NullQueue* initialBuildQueue = nullptr;
    FenceValue initialBuildValue = 0;
    NullQueue* lastWriteQueue = nullptr;
    FenceValue lastWriteValue = 0;

    AccelerationStructureType GetType() const override { return type; }
    uint64_t GetDeviceAddress() const override { return deviceAddress; }
    uint64_t GetSize() const override { return sizeBytes; }
    bool IsBuilt() const override {
        return initialBuildQueue != nullptr && initialBuildValue != 0 &&
               initialBuildQueue->GetCompletedValue() >= initialBuildValue;
    }
    bool IsBuildCompleteOnCpu() const {
        return IsBuilt() && lastWriteQueue != nullptr &&
               lastWriteQueue->GetCompletedValue() >= lastWriteValue;
    }
};

struct NullRayTracingPipelineObj : public RayTracingPipeline {
    Handle<PipelineLayout> layout;
    std::vector<ShaderGroupDesc> groups;
    uint32_t maxRecursionDepth = 1;
    uint32_t maxPayloadSize = 0;
    uint32_t maxAttributeSize = 8;
    PipelineStatus status = PipelineStatus::Ready;
    std::atomic<uint32_t> sbtRefs{0};

    PipelineStatus GetStatus() const override { return status; }
    uint32_t GetGroupCount() const override { return static_cast<uint32_t>(groups.size()); }
    Result GetGroupType(uint32_t groupIndex, ShaderStage* out) const override {
        if (!out || groupIndex >= groups.size()) {
            return Result::Failure(ErrorCode::InvalidArgument);
        }
        *out = groups[groupIndex].type;
        return Result::Success();
    }
};

struct NullShaderBindingTableObj : public ShaderBindingTable {
    NullDevice* device = nullptr;
    Handle<RayTracingPipeline> pipeline;
    uint32_t counts[4] = {0, 0, 0, 0};
    uint32_t strides[4] = {0, 0, 0, 0};
    uint64_t regionOffsets[4] = {0, 0, 0, 0};
    uint32_t maxLocalDataSize = 0;
    bool allowLocalDataUpdate = false;
    bool built = false;
    bool everSubmitted = false;
    Handle<Buffer> internalBuffer;
    std::vector<bool> written[4];
    std::vector<uint32_t> groupIndices[4];
    std::vector<std::vector<std::byte>> localData[4];

    Result WriteRecord(const SbtRecord&) override;
    Result Build() override;
    Result UpdateLocalData(SbtRegion, uint32_t index, std::span<const std::byte> localData,
                           const SubmissionToken& readyAfter) override;
    bool IsBuilt() const override { return built; }
    uint32_t GetRecordCount(SbtRegion r) const override { return counts[static_cast<uint32_t>(r)]; }
    uint32_t GetRecordStride(SbtRegion r) const override { return strides[static_cast<uint32_t>(r)]; }
    Handle<Buffer> GetBuffer() const override { return internalBuffer; }
};

// ============================================================================
// NullDevice 完整定义
// ============================================================================
class NullDevice : public Device {
public:
    NullDevice(DeviceId id, const AdapterInfo& adapter, const DeviceDesc& desc);
    ~NullDevice() override;

    DeviceId GetId() const override { return id_; }
    const Caps& GetCaps() const override { return caps_; }
    FormatSupport QueryFormatSupport(Format) const override;
    FormatInfo GetFormatInfo(Format, TextureAspect aspect) const override;
    const ShaderReflection* GetReflection(Handle<Shader>) const override;
    bool IsLost() const override { return fatalCode_.load(std::memory_order_acquire) == ErrorCode::DeviceLost; }
    Result GetLastError() const override;
    const AdapterInfo& GetAdapterInfo() const override { return adapterInfo_; }
    bool IsTokenComplete(const SubmissionToken&) const override;
    Result WaitForToken(const SubmissionToken&, uint64_t timeoutNs) override;

    Result CreateBuffer(const BufferDesc&, Handle<Buffer>& out) override;
    Result CreateBufferView(const BufferViewDesc&, Handle<BufferView>& out) override;
    Result CreateTexture(const TextureDesc&, Handle<Texture>& out) override;
    Result CreateTextureView(const TextureViewDesc&, Handle<TextureView>& out) override;
    BufferInfo GetBufferInfo(Handle<Buffer>) const override;
    TextureInfo GetTextureInfo(Handle<Texture>) const override;
    Result MapBuffer(Handle<Buffer>, void** outMapped) override;
    void UnmapBuffer(Handle<Buffer>) override;

    Result CreateSampler(const SamplerDesc&, Handle<Sampler>& out) override;
    Result CreateShader(const ShaderDesc&, Handle<Shader>& out) override;
    Result CreatePipelineLayout(const PipelineLayoutDesc&, Handle<PipelineLayout>&) override;
    Result CreateBindingLayout(const BindingLayoutDesc&, Handle<BindingLayout>&) override;
    Result CreatePipeline(const PipelineDesc&, Handle<Pipeline>& out) override;
    Result CreatePipelineAsync(const PipelineDesc&, Handle<Pipeline>& out) override;
    PipelineStatus GetPipelineStatus(Handle<Pipeline>) const override;
    Result WaitPipelineReady(Handle<Pipeline>, uint64_t timeoutNs) override;
    Result CreateBindingSet(const BindingSetDesc&, Handle<BindingSet>& out) override;
    Result CreateQueryPool(const QueryPoolDesc&, Handle<QueryPool>& out) override;
    Result CreateCommandList(const CommandListDesc&, Handle<CommandList>& out) override;
    Result CreateBindlessHeap(const BindlessHeapDesc&, Handle<BindlessHeap>& out) override;
    Result CreateTransientPool(const TransientPoolDesc&, Handle<TransientResourcePool>& out) override;
    Result CreateAccelerationStructure(const AccelerationStructureDesc&,
                                       Handle<AccelerationStructure>& out) override;
    Result CreateRayTracingPipeline(const RayTracingPipelineDesc&,
                                    Handle<RayTracingPipeline>& out) override;
    Result CreateShaderBindingTable(const ShaderBindingTableDesc&,
                                    Handle<ShaderBindingTable>& out) override;
    Result CreateSwapChain(const SwapChainDesc&, Handle<SwapChain>& out) override;
    Result GetAccelerationStructureBuildSizes(const AccelerationStructureDesc&,
                                              AccelerationStructureBuildFlags flags,
                                              AccelerationStructureBuildSizes* out) const override;
    Result GetAccelerationStructureCompactedSize(Handle<AccelerationStructure> src,
                                                 uint64_t* out) const override;
    Result GetQueryResults(Handle<QueryPool>, uint32_t first, std::span<QueryResult> out,
                           uint64_t timeoutNs) override;

    StatsSnapshot GetStats() const override;
    void ResetStats() override;

    Result GetPipelineCacheBlob(std::vector<std::byte>& out) const override;
    Result SetPipelineCacheBlob(std::span<const std::byte>) override;

    Queue* GetQueue(QueueType) override;
    CommandList* GetCommandList(Handle<CommandList>) override;
    UploadManager* GetUploadManager() override { return isShutdown_ ? nullptr : &uploadManager_; }
    ReadbackManager* GetReadbackManager() override { return isShutdown_ ? nullptr : &readbackManager_; }
    DebugLayer* GetDebugLayer() override { return &debugLayer_; }
    BindlessHeap* GetBindlessHeap(Handle<BindlessHeap>) override;
    TransientResourcePool* GetTransientPool(Handle<TransientResourcePool>) override;
    RayTracingPipeline* GetRayTracingPipeline(Handle<RayTracingPipeline>) override;
    ShaderBindingTable* GetShaderBindingTable(Handle<ShaderBindingTable>) override;
    AccelerationStructure* GetAccelerationStructure(Handle<AccelerationStructure>) override;
    SwapChain* GetSwapChain(Handle<SwapChain>) override;

    Result Destroy(Handle<Buffer>) override;
    Result Destroy(Handle<BufferView>) override;
    Result Destroy(Handle<Texture>) override;
    Result Destroy(Handle<TextureView>) override;
    Result Destroy(Handle<Sampler>) override;
    Result Destroy(Handle<Shader>) override;
    Result Destroy(Handle<PipelineLayout>) override;
    Result Destroy(Handle<BindingLayout>) override;
    Result Destroy(Handle<Pipeline>) override;
    Result Destroy(Handle<BindingSet>) override;
    Result Destroy(Handle<QueryPool>) override;
    Result Destroy(Handle<CommandList>) override;
    Result Destroy(Handle<SwapChain>) override;
    Result Destroy(Handle<BindlessHeap>) override;
    Result Destroy(Handle<TransientResourcePool>) override;
    Result Destroy(Handle<AccelerationStructure>) override;
    Result Destroy(Handle<RayTracingPipeline>) override;
    Result Destroy(Handle<ShaderBindingTable>) override;

    void CollectGarbage() override;
    Result WaitIdle() override;
    Result Shutdown() override;

    NativeHandle GetNativeHandle(NativeTypeTag) override;
    Result QueryExtension(const char* name, uint32_t version, void** out) override;
    Result WrapNativeTexture(const NativeTextureImportDesc&, Handle<Texture>& out) override;

    // ---- 内部协作接口 ----
    Result CheckUsable() const;
    bool IsShutdown() const { return isShutdown_.load(std::memory_order_acquire); }
    bool IsFatal() const { return fatalCode_.load(std::memory_order_acquire) != ErrorCode::Ok; }
    void SetFatalError(ErrorCode code, const std::string& msg);
    bool IsIssuedQueueSubmitToken(const SubmissionToken& t) const;
    bool IsSwapChainImageReadyToken(const SubmissionToken& t) const;
    uint32_t AllocateSwapChainQueueId();
    SubmissionToken IssueSwapChainImageReadyToken(uint32_t swapChainQueueId);
    bool TryConsumeSwapChainToken(const SubmissionToken& t);
    void UnconsumeSwapChainToken(const SubmissionToken& t);
    bool IsSwapChainTokenConsumed(const SubmissionToken& t) const;

    // 供平台层 SwapChain 创建/释放受管图像与视图
    Result CreateManagedSwapChainImage(const TextureDesc& desc, Handle<Texture>& outTex,
                                       Handle<TextureView>& outView);
    void ReleaseManagedSwapChainImage(Handle<Texture> tex, Handle<TextureView> view);

    // 供 TransientResourcePool 创建/批量失效受管资源
    Handle<Texture> AllocateTransientTexture(const TextureDesc& desc, bool aliasedReuse);
    Handle<Buffer> AllocateTransientBuffer(const BufferDesc& desc, bool aliasedReuse);
    void InvalidateTransientHandles(const std::vector<Handle<Texture>>& textures,
                                    const std::vector<Handle<Buffer>>& buffers);

    // 供 SBT 创建受管内部缓冲
    Handle<Buffer> AllocateSbtBuffer(uint64_t sizeBytes);
    void ReleaseSbtBuffer(Handle<Buffer> h);

    uint32_t CaptureQueueWatermarks(QueueWatermark out[kMaxQueues]) const;
    NullQueue* FindQueueById(uint32_t queueId) const;
    NullQueue* FindQueueByType(QueueType type) const;

    // 全局资源状态表（5.2 两阶段屏障解析与回滚）
    struct StateKey {
        UsageEvent::Kind kind = UsageEvent::Kind::Buffer;
        uint32_t slot = 0;
        uint32_t mip = 0;
        uint32_t layer = 0;
        uint32_t queueId = 0;
        bool operator<(const StateKey& o) const {
            return std::tie(kind, slot, mip, layer, queueId) <
                   std::tie(o.kind, o.slot, o.mip, o.layer, o.queueId);
        }
    };
    struct TrackedState {
        ResourceState state = ResourceState::Undefined;
        bool lastWasWrite = false;
    };
    struct TransientSubresourceKey {
        uint32_t resourceSlot = 0;
        uint32_t mip = 0;
        uint32_t arrayLayer = 0;
        bool operator<(const TransientSubresourceKey& o) const {
            if (resourceSlot != o.resourceSlot) return resourceSlot < o.resourceSlot;
            if (mip != o.mip) return mip < o.mip;
            return arrayLayer < o.arrayLayer;
        }
    };

    // 测试/观测钩子
    void SetAutoComplete(bool enabled) { autoComplete_.store(enabled, std::memory_order_release); }
    bool IsAutoComplete() const { return autoComplete_.load(std::memory_order_acquire); }
    void SetInjectNextSubmitFail(bool fail) { injectNextSubmitFail_.store(fail, std::memory_order_release); }
    bool ConsumeInjectNextSubmitFail() { return injectNextSubmitFail_.exchange(false, std::memory_order_acq_rel); }
    void SetLastSubmitBarriers(std::vector<EmittedBarrier> barriers) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastSubmitBarriers_ = std::move(barriers);
    }
    std::vector<EmittedBarrier> GetLastSubmitBarriers() const {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return lastSubmitBarriers_;
    }
    size_t GetTotalPendingDeletes() const;

    // 槽位池（内部友元/模块直接访问）
    SlotPool<Buffer, NullBufferObj> buffers_;
    SlotPool<BufferView, NullBufferViewObj> bufferViews_;
    SlotPool<Texture, NullTextureObj> textures_;
    SlotPool<TextureView, NullTextureViewObj> textureViews_;
    SlotPool<Sampler, NullSamplerObj> samplers_;
    SlotPool<Shader, NullShaderObj> shaders_;
    SlotPool<BindingLayout, NullBindingLayoutObj> bindingLayouts_;
    SlotPool<PipelineLayout, NullPipelineLayoutObj> pipelineLayouts_;
    SlotPool<Pipeline, NullPipelineObj> pipelines_;
    SlotPool<BindingSet, NullBindingSetObj> bindingSets_;
    SlotPool<QueryPool, NullQueryPoolObj> queryPools_;
    SlotPool<CommandList, NullCommandList> commandLists_;
    SlotPool<SwapChain, SwapChain> swapChains_;
    SlotPool<BindlessHeap, NullBindlessHeap> bindlessHeaps_;
    SlotPool<TransientResourcePool, NullTransientResourcePool> transientPools_;
    SlotPool<AccelerationStructure, NullAccelerationStructureObj> accelStructs_;
    SlotPool<RayTracingPipeline, NullRayTracingPipelineObj> rtPipelines_;
    SlotPool<ShaderBindingTable, NullShaderBindingTableObj> sbts_;

    // 状态表与统计（供 NullQueue::Submit 更新）
    mutable std::mutex stateMutex_;
    std::map<StateKey, TrackedState> globalStates_;
    std::set<TransientSubresourceKey> transientInitializedSubresources_;
    std::unordered_set<uint32_t> pendingBlasWritesPerQueue_[kMaxQueues];
    std::vector<EmittedBarrier> lastSubmitBarriers_;

    // 统计原子计数器
    bool statsEnabled_ = false;
    std::atomic<uint64_t> statResourceBytes_{0};
    std::atomic<uint64_t> statStagingBytes_{0};
    std::atomic<uint64_t> statReadbackBytes_{0};
    std::atomic<uint64_t> statCacheHits_{0};
    std::atomic<uint64_t> statCompiles_{0};
    std::atomic<uint64_t> statAsyncCompiles_{0};
    std::atomic<uint64_t> statFailedCompiles_{0};
    std::atomic<uint64_t> statLivePipelines_{0};
    std::atomic<uint64_t> statFrameIndex_{0};
    std::atomic<uint64_t> statCmdListsAcquired_{0};
    std::atomic<uint64_t> statBarriers_{0};
    std::atomic<uint64_t> statUploadFlushes_{0};
    std::atomic<uint64_t> statUploadBytes_{0};
    std::atomic<uint64_t> statDrawCalls_{0};
    std::atomic<uint64_t> statDispatchCalls_{0};

private:
    Result CreatePipelineInternal(const PipelineDesc& desc, bool async, Handle<Pipeline>& out);
    void ReleasePipelineEntryRefs(NullPipelineObj& obj);
    void InvalidateViewsOfBuffer(Handle<Buffer> buf, const QueueWatermark* wms, uint32_t wmCount);
    void InvalidateViewsOfTexture(Handle<Texture> tex, const QueueWatermark* wms, uint32_t wmCount);

    DeviceId id_ = 0;
    AdapterInfo adapterInfo_{};
    Caps caps_{};
    bool defaultAutoBarriers_ = true;
    uint32_t framesInFlight_ = 2;
    std::atomic<bool> isShutdown_{false};
    std::atomic<ErrorCode> fatalCode_{ErrorCode::Ok};
    mutable std::mutex errorMutex_;
    std::string fatalMessage_;

    std::vector<std::unique_ptr<NullQueue>> queues_;
    NullDebugLayer debugLayer_;
    NullUploadManager uploadManager_;
    NullReadbackManager readbackManager_;

    // SwapChain 一次性凭据追踪
    mutable std::mutex scTokenMutex_;
    uint32_t nextSwapChainQueueId_ = 1000;
    std::map<uint32_t, FenceValue> scLastIssued_;
    std::set<std::pair<uint32_t, FenceValue>> scConsumed_;

    // Bindless / Transient / AS 地址与缓存管理
    std::atomic<uint32_t> nextBindlessHeapId_{1};
    std::atomic<uint64_t> nextDeviceAddress_{0x100000000ull};
    std::atomic<bool> hasActiveTransientPool_{false};

    mutable std::mutex pipelineCacheMutex_;
    bool anyPipelineCreated_ = false;
    std::unordered_map<std::string, std::shared_ptr<NullPipelineCacheEntry>> pipelineCache_;
    std::unordered_set<std::string> warmedCacheKeys_;

    std::atomic<bool> autoComplete_{true};
    std::atomic<bool> injectNextSubmitFail_{false};
};

}  // namespace rhi::null_backend
