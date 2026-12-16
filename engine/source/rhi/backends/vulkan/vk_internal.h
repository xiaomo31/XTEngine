#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rhi/core/rhi.h"
#include "rhi/core/format_info.h"
#include "rhi/core/transient_dag.h"
#include "vk_convert.h"
#include "vk_loader.h"

namespace rhi::vulkan_backend {

// ============================================================================
// 后端工厂入口（由 device_factory.cpp 分发）
// ============================================================================
Result EnumerateVulkanAdapters(std::span<AdapterInfo> out, uint32_t* outCount);
Result CreateVulkanDevice(const DeviceDesc& desc, std::unique_ptr<Device>& out);

// ============================================================================
// 5.1 槽位池（与 Null 后端相同不变量，携带自定义原生销毁回调）
// ============================================================================
enum class VkSlotState : uint8_t { Free, Alive, PendingDelete };

struct VkQueueWatermark {
    Queue* queue = nullptr;
    FenceValue value = 0;
};

template <typename Tag, typename Obj>
class VkSlotPool {
public:
    struct Slot {
        VkSlotState state = VkSlotState::Free;
        uint32_t generation = 0;
        DeviceId deviceId = 0;
        bool poolOwned = false;
        bool swapChainOwned = false;
        bool sbtOwned = false;
        VkQueueWatermark watermarks[kMaxQueues]{};
        uint32_t watermarkCount = 0;
        std::unique_ptr<Obj> object;
    };

    VkSlotPool() { slots_.emplace_back(); }

    Handle<Tag> Allocate(DeviceId devId, std::unique_ptr<Obj> obj, bool poolOwned = false,
                         bool swapChainOwned = false, bool sbtOwned = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        uint32_t idx = 0;
        if (!freeList_.empty()) {
            idx = freeList_.back();
            freeList_.pop_back();
            slots_[idx].generation++;
        } else {
            idx = static_cast<uint32_t>(slots_.size());
            slots_.emplace_back();
            slots_[idx].generation = 1;
        }
        Slot& s = slots_[idx];
        s.state = VkSlotState::Alive;
        s.deviceId = devId;
        s.poolOwned = poolOwned;
        s.swapChainOwned = swapChainOwned;
        s.sbtOwned = sbtOwned;
        s.watermarkCount = 0;
        s.object = std::move(obj);
        return Handle<Tag>{idx, s.generation, devId};
    }

    ErrorCode Validate(Handle<Tag> h, DeviceId expectedDevId) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ValidateLocked(h, expectedDevId);
    }

    Obj* Get(Handle<Tag> h, DeviceId expectedDevId) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ValidateLocked(h, expectedDevId) != ErrorCode::Ok) return nullptr;
        return slots_[h.index].object.get();
    }

    size_t PendingDeleteCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return pendingDelete_.size();
    }

    void ForEachAlive(const std::function<void(uint32_t, Handle<Tag>, Obj&)>& fn) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (uint32_t i = 1; i < static_cast<uint32_t>(slots_.size()); ++i) {
            Slot& s = slots_[i];
            if (s.state == VkSlotState::Alive && s.object) {
                fn(i, Handle<Tag>{i, s.generation, s.deviceId}, *s.object);
            }
        }
    }

    Result MarkPendingDelete(Handle<Tag> h, DeviceId expectedDevId, const VkQueueWatermark* wms,
                             uint32_t wmCount, bool bypassOwnership = false,
                             std::function<Result(Obj&)> preCheck = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        ErrorCode ec = ValidateLocked(h, expectedDevId);
        if (ec != ErrorCode::Ok) return Result::Failure(ec);
        Slot& s = slots_[h.index];
        if (!bypassOwnership && (s.poolOwned || s.swapChainOwned || s.sbtOwned)) {
            return Result::Failure(ErrorCode::ValidationFailed,
                                   "Cannot directly Destroy managed handle");
        }
        if (preCheck && s.object) {
            Result r = preCheck(*s.object);
            if (!r.ok()) return r;
        }
        s.state = VkSlotState::PendingDelete;
        s.generation++;
        s.watermarkCount = wmCount;
        for (uint32_t i = 0; i < wmCount && i < kMaxQueues; ++i) s.watermarks[i] = wms[i];
        pendingDelete_.push_back(h.index);
        return Result::Success();
    }

    void ForceReleaseHandle(Handle<Tag> h, DeviceId expectedDevId,
                            const std::function<void(Obj&)>& onDestroy = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ValidateLocked(h, expectedDevId) != ErrorCode::Ok) return;
        Slot& s = slots_[h.index];
        if (onDestroy && s.object) onDestroy(*s.object);
        s.generation++;
        s.object.reset();
        s.state = VkSlotState::Free;
        s.poolOwned = false;
        s.swapChainOwned = false;
        s.sbtOwned = false;
        s.watermarkCount = 0;
        freeList_.push_back(h.index);
    }

    void CollectGarbage(const std::function<void(Obj&)>& onDestroy) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<uint32_t> remaining;
        for (uint32_t idx : pendingDelete_) {
            Slot& s = slots_[idx];
            if (s.state != VkSlotState::PendingDelete) continue;
            bool ready = true;
            for (uint32_t i = 0; i < s.watermarkCount; ++i) {
                if (s.watermarks[i].queue &&
                    s.watermarks[i].queue->GetCompletedValue() < s.watermarks[i].value) {
                    ready = false;
                    break;
                }
            }
            if (!ready) {
                remaining.push_back(idx);
                continue;
            }
            if (onDestroy && s.object) onDestroy(*s.object);
            s.object.reset();
            s.state = VkSlotState::Free;
            s.poolOwned = false;
            s.swapChainOwned = false;
            s.sbtOwned = false;
            s.watermarkCount = 0;
            freeList_.push_back(idx);
        }
        pendingDelete_.swap(remaining);
    }

    void ClearAll(const std::function<void(Obj&)>& onDestroy) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (uint32_t i = 1; i < static_cast<uint32_t>(slots_.size()); ++i) {
            Slot& s = slots_[i];
            if (s.state != VkSlotState::Free) {
                if (onDestroy && s.object) onDestroy(*s.object);
                s.generation++;
                s.object.reset();
                s.state = VkSlotState::Free;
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
    ErrorCode ValidateLocked(Handle<Tag> h, DeviceId expectedDevId) const {
        if (h.index == 0) return ErrorCode::InvalidHandle;
        if (h.deviceId != expectedDevId) return ErrorCode::ForeignHandle;
        if (h.index >= slots_.size()) return ErrorCode::InvalidHandle;
        const Slot& s = slots_[h.index];
        if (s.state == VkSlotState::Free && s.generation == 0) return ErrorCode::InvalidHandle;
        if (s.deviceId != expectedDevId) return ErrorCode::ForeignHandle;
        if (s.generation != h.generation) return ErrorCode::StaleHandle;
        if (s.state != VkSlotState::Alive) return ErrorCode::StaleHandle;
        return ErrorCode::Ok;
    }

    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::vector<uint32_t> freeList_;
    std::vector<uint32_t> pendingDelete_;
};

// ============================================================================
// Vulkan 原生包装对象
// ============================================================================
class VulkanDevice;
class VulkanQueue;
class VulkanCommandList;

struct VkBufferObj {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    bool ownsMemory = true;
    uint64_t internalDeviceAddress = 0;
    BufferInfo info{};
    SharingMode sharing = SharingMode::Exclusive;
    bool mapped = false;
    void* mappedPtr = nullptr;
    bool isTransient = false;
    bool isAliasedReuse = false;
    std::string debugName;
};

struct VkBufferViewObj {
    VkBufferView view = VK_NULL_HANDLE;
    Handle<Buffer> buffer;
    uint64_t offset = 0;
    uint64_t size = 0;
    Format format = Format::Undefined;
    uint32_t stride = 0;
};

struct VkTextureObj {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    bool ownsImage = true;
    bool ownsMemory = true;
    TextureInfo info{};
    SharingMode sharing = SharingMode::Exclusive;
    std::vector<Format> allowedViewFormats;
    bool isTransient = false;
    bool isAliasedReuse = false;
    bool isSwapChainImage = false;
    std::string debugName;
};

struct VkTextureViewObj {
    VkImageView view = VK_NULL_HANDLE;
    Handle<Texture> texture;
    TextureViewType viewType = TextureViewType::Texture2D;
    Format format = Format::Undefined;
    TextureAspect aspect = TextureAspect::All;
    uint32_t baseMip = 0;
    uint32_t mipCount = 1;
    uint32_t baseArrayLayer = 0;
    uint32_t arrayLayerCount = 1;
};

struct VkSamplerObj {
    VkSampler sampler = VK_NULL_HANDLE;
    std::atomic<uint32_t> immutableLayoutRefs{0};
};

struct VkShaderObj {
    VkShaderModule module = VK_NULL_HANDLE;
    ShaderStage stage = ShaderStage::Vertex;
    std::string entryPoint;
    std::vector<ShaderResourceBinding> reflectionResources;
    std::vector<ShaderVertexInput> reflectionVertexInputs;
    ShaderReflection reflection{};
    std::atomic<uint32_t> pipelineRefs{0};
};

struct VkBindingLayoutObj {
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    std::vector<BindingLayoutItem> items;
    std::vector<Handle<Sampler>> immutableSamplerHandles;
    bool isBindlessLayout = false;
    uint32_t bindlessBase = 0;
    VkFlags bindlessStageFlags = 0;
    std::atomic<uint32_t> refCount{0};
};

struct VkPipelineLayoutObj {
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::vector<Handle<BindingLayout>> bindingLayouts;
    uint32_t pushConstantSize = 0;
    VkFlags pushConstantStages = VK_SHADER_STAGE_ALL;
    std::atomic<uint32_t> pipelineRefs{0};
};

struct VkPipelineCacheEntry {
    std::string key;
    PipelineType type = PipelineType::Graphics;
    Handle<PipelineLayout> layout;
    std::vector<Handle<Shader>> shaders;
    VkPipeline pipeline = VK_NULL_HANDLE;
    std::atomic<PipelineStatus> status{PipelineStatus::Ready};
    std::atomic<uint32_t> refCount{0};
    std::atomic<bool> cancelled{false};
    std::mutex waitMutex;
    std::condition_variable waitCv;
    std::future<void> asyncFuture;
};

struct VkPipelineObj {
    std::shared_ptr<VkPipelineCacheEntry> entry;
    bool refsReleased = false;
};

struct VkDescriptorPoolChunk {
    VkDevice vkDev = VK_NULL_HANDLE;
    PFN_vkDestroyDescriptorPool destroyFn = nullptr;
    VkDescriptorPool pool = VK_NULL_HANDLE;

    ~VkDescriptorPoolChunk() {
        if (pool && vkDev && destroyFn) {
            destroyFn(vkDev, pool, nullptr);
            pool = VK_NULL_HANDLE;
        }
    }
};

struct VkBindingSetObj {
    std::shared_ptr<VkDescriptorPoolChunk> poolChunk;
    VkDescriptorSet set = VK_NULL_HANDLE;
    Handle<BindingLayout> layout;
    std::vector<BindingItem> items;
};

struct VkQueryPoolObj {
    VkQueryPool pool = VK_NULL_HANDLE;
    QueryType type = QueryType::Timestamp;
    uint32_t count = 0;
    PipelineStatisticFlags statistics = PipelineStatisticFlags::None;
    Queue* lastWriteQueue = nullptr;
    FenceValue lastWriteValue = 0;
};

// ============================================================================
// M8 VulkanBindlessHeap & M9 Ray Tracing Objects
// ============================================================================
enum class VkBindlessSlotState : uint8_t { Free, Bound, PendingFree };

class VulkanBindlessHeap : public BindlessHeap {
public:
    VulkanBindlessHeap(VulkanDevice* device, uint32_t heapId, const BindlessHeapDesc& desc,
                       VkDescriptorPool pool);
    ~VulkanBindlessHeap() override;

    Result Allocate(BindlessType, BindlessIndex* out) override;
    Result WriteTexture(BindlessIndex, Handle<TextureView>) override;
    Result WriteStorageTexture(BindlessIndex, Handle<TextureView>) override;
    Result WriteSampler(BindlessIndex, Handle<Sampler>) override;
    Result WriteBuffer(BindlessIndex, Handle<Buffer>, uint64_t offset, uint64_t size) override;
    Result Free(BindlessIndex, std::span<const SubmissionToken> lastUses) override;

    void RecordInFlightUse(const SubmissionToken& tok);
    void ReclaimPending();
    VkDescriptorSet GetOrCreateDescriptorSet(uint32_t bindingBase, VkFlags stageFlags,
                                             VkDescriptorSetLayout compatibleLayout);
    void CollectWrittenResources(std::vector<Handle<TextureView>>& outSampledViews,
                                 std::vector<Handle<TextureView>>& outStorageViews,
                                 std::vector<Handle<Buffer>>& outStorageBuffers) const;
    void DestroyNative();

private:
    struct Slot {
        VkBindlessSlotState state = VkBindlessSlotState::Free;
        uint32_t generation = 1;
        bool written = false;
        Handle<TextureView> viewH{};
        Handle<Sampler> samplerH{};
        Handle<Buffer> bufferH{};
        VkImageView vkView = VK_NULL_HANDLE;
        VkSampler vkSampler = VK_NULL_HANDLE;
        VkBuffer vkBuffer = VK_NULL_HANDLE;
        uint64_t bufOffset = 0;
        uint64_t bufSize = 0;
        std::vector<SubmissionToken> safeTokens;
    };
    struct TypePool {
        std::vector<Slot> slots;
        std::vector<uint32_t> freeList;
        std::vector<uint32_t> pendingFree;
    };
    struct CachedSetKey {
        uint32_t bindingBase = 0;
        VkFlags stageFlags = 0;
        bool operator<(const CachedSetKey& o) const {
            return std::tie(bindingBase, stageFlags) < std::tie(o.bindingBase, o.stageFlags);
        }
    };

    Result ValidateIndexLocked(BindlessIndex idx, BindlessType expectedType);
    bool CheckUpdateAllowedLocked();
    void WriteSlotToSetLocked(VkDescriptorSet set, uint32_t bindingBase, BindlessType type,
                              uint32_t slotIdx, const Slot& s);

    VulkanDevice* device_ = nullptr;
    uint32_t heapId_ = 0;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    mutable std::mutex mutex_;
    TypePool pools_[4];
    std::vector<SubmissionToken> inFlightTokens_;
    std::map<CachedSetKey, VkDescriptorSet> cachedSets_;
};

struct VkAccelerationStructureObj : public AccelerationStructure {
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

    VkAccelerationStructureKHR accel = VK_NULL_HANDLE;
    Handle<Buffer> backingBuffer;
    VkQueryPool compactQueryPool = VK_NULL_HANDLE;
    AccelerationStructureType type = AccelerationStructureType::BottomLevel;
    uint64_t sizeBytes = 0;
    uint64_t buildScratchBytes = 0;
    uint64_t updateScratchBytes = 0;
    mutable std::atomic<uint64_t> cachedCompactedSize{0};
    uint64_t deviceAddress = 0;
    bool allowUpdate = false;
    bool allowCompaction = false;
    bool isCompactTarget = false;
    Handle<AccelerationStructure> compactSource;
    uint32_t maxInstanceCount = 0;
    uint32_t builtInstanceCount = 0;
    bool clonedWithoutInputBuffers = false;
    std::vector<GeomSignature> geomSigs;
    std::vector<GeometryDesc> lastGeometries;
    Handle<Buffer> lastInstanceBuffer;
    uint64_t lastInstanceOffset = 0;

    VulkanQueue* initialBuildQueue = nullptr;
    FenceValue initialBuildValue = 0;
    VulkanQueue* lastWriteQueue = nullptr;
    FenceValue lastWriteValue = 0;

    AccelerationStructureType GetType() const override { return type; }
    uint64_t GetDeviceAddress() const override { return deviceAddress; }
    uint64_t GetSize() const override { return sizeBytes; }
    bool IsBuilt() const override { return initialBuildQueue != nullptr && initialBuildValue != 0; }
    bool IsBuildCompleteOnCpu() const;
};

struct VkRayTracingPipelineObj : public RayTracingPipeline {
    VkPipeline pipeline = VK_NULL_HANDLE;
    Handle<PipelineLayout> layout;
    std::vector<ShaderGroupDesc> groups;
    std::vector<Handle<Shader>> shaders;
    std::vector<std::byte> groupHandlesBlob;
    uint32_t handleSize = 32;
    uint32_t maxRecursionDepth = 1;
    uint32_t maxPayloadSize = 0;
    uint32_t maxAttributeSize = 8;
    PipelineStatus status = PipelineStatus::Ready;
    std::atomic<uint32_t> sbtRefs{0};

    PipelineStatus GetStatus() const override { return status; }
    uint32_t GetGroupCount() const override { return static_cast<uint32_t>(groups.size()); }
    Result GetGroupType(uint32_t groupIndex, ShaderStage* out) const override {
        if (!out) return Result::Failure(ErrorCode::InvalidArgument);
        if (groupIndex >= groups.size()) return Result::Failure(ErrorCode::InvalidArgument);
        *out = groups[groupIndex].type;
        return Result::Success();
    }
};

struct VkShaderBindingTableObj : public ShaderBindingTable {
    VulkanDevice* device = nullptr;
    Handle<RayTracingPipeline> pipeline;
    Handle<Buffer> internalBuffer;
    void* mappedBase = nullptr;
    uint64_t baseDeviceAddress = 0;
    uint32_t handleSize = 32;
    uint32_t counts[4] = {0, 0, 0, 0};
    uint32_t strides[4] = {0, 0, 0, 0};
    uint64_t regionOffsets[4] = {0, 0, 0, 0};
    uint32_t maxLocalDataSize = 0;
    bool allowLocalDataUpdate = false;
    bool built = false;
    bool everSubmitted = false;
    std::vector<bool> written[4];
    std::vector<uint32_t> groupIndices[4];
    std::vector<std::vector<std::byte>> localData[4];

    Result WriteRecord(const SbtRecord&) override;
    Result Build() override;
    Result UpdateLocalData(SbtRegion, uint32_t index, std::span<const std::byte> data,
                           const SubmissionToken& readyAfter) override;
    bool IsBuilt() const override { return built; }
    uint32_t GetRecordCount(SbtRegion r) const override {
        uint32_t idx = static_cast<uint32_t>(r);
        return idx < 4 ? counts[idx] : 0;
    }
    uint32_t GetRecordStride(SbtRegion r) const override {
        uint32_t idx = static_cast<uint32_t>(r);
        return idx < 4 ? strides[idx] : 0;
    }
    Handle<Buffer> GetBuffer() const override { return internalBuffer; }
    VkStridedDeviceAddressRegionKHR GetVkRegion(SbtRegion r, uint32_t startIndex,
                                                bool singleRecord) const;
};

class VkDebugLayer : public DebugLayer {
public:
    explicit VkDebugLayer(bool enabled) : enabled_(enabled) {}
    bool IsValidationEnabled() const override { return enabled_; }
    void ReportMessage(Severity severity, const char* category, const char* message) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ring_.size() >= 512) ring_.erase(ring_.begin());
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

private:
    bool enabled_ = false;
    mutable std::mutex mutex_;
    std::vector<Diagnostic> ring_;
    mutable std::vector<Diagnostic> snapshot_;
};

// ============================================================================
// VulkanFence（基于真实 Vulkan 1.2 Timeline VkSemaphore）与 VulkanQueue
// ============================================================================
class VulkanFence : public Fence {
public:
    VulkanFence(VulkanDevice* device, VkSemaphore timelineSem);
    ~VulkanFence() override;

    Result Wait(FenceValue value, uint64_t timeoutNs) override;
    FenceValue GetCompletedValue() const override;
    FenceValue GetLastSignaledValue() const override {
        return signaled_.load(std::memory_order_acquire);
    }

    VkSemaphore GetVkSemaphore() const { return semaphore_; }
    FenceValue AdvanceSignaled() { return signaled_.fetch_add(1, std::memory_order_acq_rel) + 1; }

private:
    VulkanDevice* device_ = nullptr;
    VkSemaphore semaphore_ = VK_NULL_HANDLE;
    std::atomic<FenceValue> signaled_{0};
};

class VulkanQueue : public Queue {
public:
    VulkanQueue(VulkanDevice* device, QueueType type, uint32_t queueId, uint32_t familyIndex,
                VkFlags queueFlags, VkQueue queue, VkSemaphore timelineSem);
    ~VulkanQueue() override;

    Result Submit(const SubmitDesc& desc, SubmissionToken* out) override;
    Result WaitIdle() override;

    QueueType GetQueueType() const override { return type_; }
    Fence* GetTimelineFence() override { return &fence_; }
    FenceValue GetLastSubmittedValue() const override { return fence_.GetLastSignaledValue(); }
    FenceValue GetCompletedValue() const override { return fence_.GetCompletedValue(); }

    uint32_t GetQueueId() const { return queueId_; }
    uint32_t GetFamilyIndex() const { return familyIndex_; }
    VkFlags GetQueueFlags() const { return queueFlags_; }
    VkQueue GetVkQueue() const { return queue_; }
    VulkanFence& GetVulkanFence() { return fence_; }

private:
    VulkanDevice* device_ = nullptr;
    QueueType type_ = QueueType::Graphics;
    uint32_t queueId_ = 0;
    uint32_t familyIndex_ = 0;
    VkFlags queueFlags_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;
    VulkanFence fence_;
    std::mutex submitMutex_;
};

inline bool VkAccelerationStructureObj::IsBuildCompleteOnCpu() const {
    return initialBuildQueue != nullptr && initialBuildValue != 0 &&
           initialBuildQueue->GetCompletedValue() >= initialBuildValue;
}

// ============================================================================
// VulkanCommandList（两阶段 IR 录制，Submit 期 finalize 到真实 VkCommandBuffer）
// ============================================================================
struct VkIrCommand {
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
        BeginDebugLabel,
        EndDebugLabel,
    };

    Type type = Type::Draw;
    Handle<Pipeline> pipeline;
    Handle<RayTracingPipeline> rtPipeline;
    Handle<BindingSet> bindingSet;
    Handle<BindlessHeap> bindlessHeap;
    Handle<AccelerationStructure> asDst;
    Handle<AccelerationStructure> asSrc;
    Handle<ShaderBindingTable> sbt;
    Handle<Buffer> bufA;
    Handle<Buffer> bufB;
    Handle<Texture> texA;
    Handle<Texture> texB;
    Handle<TextureView> viewA;
    Handle<QueryPool> queryPool;
    Handle<SwapChain> swapChain;
    uint64_t offsetA = 0;
    uint64_t offsetB = 0;
    uint64_t size = 0;
    uint32_t u32A = 0;
    uint32_t u32B = 0;
    uint32_t u32C = 0;
    uint32_t u32D = 0;
    int32_t i32A = 0;
    AccelerationStructureBuildMode asBuildMode = AccelerationStructureBuildMode::Build;
    AccelerationStructureBuildFlags asBuildFlags = AccelerationStructureBuildFlags::None;
    AccelerationStructureCopyMode asCopyMode = AccelerationStructureCopyMode::Clone;
    std::vector<GeometryDesc> asGeometries;
    Viewport viewport{};
    Rect scissor{};
    float blendConstants[4] = {0, 0, 0, 0};
    ClearValue clearValue{};
    float clearDepth = 1.0f;
    uint8_t clearStencil = 0;
    TimestampPoint tsPoint = TimestampPoint::BottomOfPipe;
    std::string debugLabel;
    std::vector<std::byte> pushData;
    std::vector<RenderPassAttachment> passColors;
    RenderPassAttachment passDepth{};
    bool hasPassDepth = false;
    Rect passArea{};
    CopyTextureDesc copyTex{};
    CopyBufferTextureDesc copyBufTex{};
    ResolveTextureDesc resolveTex{};
    BarrierDesc barrier{};
};

class VulkanCommandList : public CommandList {
public:
    VulkanCommandList(VulkanDevice* device, const CommandListDesc& desc, bool autoBarriers,
                      uint32_t familyIndex);
    ~VulkanCommandList() override;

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

    QueueType GetQueueType() const { return queueType_; }
    bool IsAutomaticBarriers() const { return autoBarriers_; }
    bool IsInRenderPass() const { return inRenderPass_; }
    bool HasRecordingError() const { return hasError_; }
    const std::string& LastRecordingError() const { return lastError_; }
    const std::vector<VkIrCommand>& GetCommands() const { return commands_; }
    const std::vector<VulkanCommandList*>& GetReferencedSecondaries() const {
        return referencedSecondaries_;
    }
    const std::vector<Handle<BindlessHeap>>& GetReferencedBindlessHeaps() const {
        return referencedBindlessHeaps_;
    }
    VkCommandBuffer GetVkCommandBuffer() const { return cmdBuf_; }
    void MarkSubmitted(VulkanQueue* q, FenceValue v) {
        state_ = CommandListState::Submitted;
        submittedQueue_ = q;
        submittedValue_ = v;
    }
    void MarkInvalid() { state_ = CommandListState::Invalid; }
    void AddFlushedStagingBuffer(Handle<Buffer> h) { flushedStagingBuffers_.push_back(h); }
    void RetireFlushedStagingBuffers();

private:
    enum class BindPoint : uint8_t { None, Graphics, Compute, RayTracing };
    bool EnsureRecording(const char* op);
    void ReportError(const char* cat, const std::string& msg);

    VulkanDevice* device_ = nullptr;
    QueueType queueType_ = QueueType::Graphics;
    CommandListLevel level_ = CommandListLevel::Primary;
    bool autoBarriers_ = true;
    CommandListState state_ = CommandListState::Initial;
    VulkanQueue* submittedQueue_ = nullptr;
    FenceValue submittedValue_ = 0;

    VkCommandPool cmdPool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmdBuf_ = VK_NULL_HANDLE;

    std::vector<Format> inheritedColorFormats_;
    Format inheritedDepthFormat_ = Format::Undefined;
    uint32_t inheritedSampleCount_ = 1;
    bool inheritedDepthReadOnly_ = false;
    Rect inheritedRenderArea_{};

    std::vector<Format> currentPassColorFormats_;
    Format currentPassDepthFormat_ = Format::Undefined;
    uint32_t currentPassSampleCount_ = 1;
    bool currentPassDepthReadOnly_ = false;
    Rect currentPassArea_{};

    BindPoint activeBindPoint_ = BindPoint::None;
    Handle<Pipeline> boundGraphicsPipeline_{};
    Handle<Pipeline> boundComputePipeline_{};
    Handle<RayTracingPipeline> boundRtPipeline_{};
    bool hasIndexBuffer_ = false;

    bool inRenderPass_ = false;
    bool hasError_ = false;
    std::string lastError_;
    std::vector<VkIrCommand> commands_;
    std::vector<VulkanCommandList*> referencedSecondaries_;
    std::vector<Handle<BindlessHeap>> referencedBindlessHeaps_;
    std::vector<Handle<Buffer>> flushedStagingBuffers_;
};

// ============================================================================
// VulkanUploadManager / VulkanReadbackManager / TransientPool
// ============================================================================
class VulkanUploadManager : public UploadManager {
public:
    explicit VulkanUploadManager(VulkanDevice* device) : device_(device) {}
    ~VulkanUploadManager() override;

    Result UploadBuffer(const UploadBufferDesc&, std::span<const std::byte> data) override;
    Result UploadTexture(const UploadTextureDesc&) override;
    Result Flush(CommandList& list) override;
    uint64_t GetPendingBytes() const override { return pendingBytes_.load(std::memory_order_acquire); }
    void DestroyPendingStaging();

private:
    struct PendingOp {
        bool isBuffer = true;
        Handle<Buffer> stagingBuf;
        Handle<Buffer> dstBuf;
        Handle<Texture> dstTex;
        uint64_t dstOffset = 0;
        uint64_t size = 0;
        CopyBufferTextureDesc texCopy{};
    };

    VulkanDevice* device_ = nullptr;
    mutable std::mutex mutex_;
    std::vector<PendingOp> pending_;
    std::atomic<uint64_t> pendingBytes_{0};
};

class VulkanReadbackManager : public ReadbackManager {
public:
    explicit VulkanReadbackManager(VulkanDevice* device) : device_(device) {}

    Result Enqueue(CommandList& list, const ReadbackDesc&, ReadbackTicket* out) override;
    Result Register(const SubmissionToken& ready, ReadbackTicket& ticket) override;
    Result WaitFor(const ReadbackTicket&, std::span<std::byte> out, uint64_t timeoutNs) override;

private:
    VulkanDevice* device_ = nullptr;
};

class VulkanTransientPool : public TransientResourcePool {
public:
    VulkanTransientPool(VulkanDevice* device, const TransientPoolDesc& desc);
    ~VulkanTransientPool() override;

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
    void ForceFinalizeOnDestroy();

private:
    struct MemoryChunk {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint64_t sizeBytes = 0;
        uint32_t memoryTypeIndex = 0;
        std::vector<TransientPassReachability::ResourceUseSet> usedSets;
        VkQueueWatermark inFlightWatermarks[kMaxQueues]{};
        uint32_t inFlightWatermarkCount = 0;
        bool usedInCurrentFrame = false;
    };

    bool IsChunkIdleFromPriorFrames(const MemoryChunk& c) const;

    VulkanDevice* device_ = nullptr;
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
    std::vector<MemoryChunk> chunks_;
    std::vector<Handle<Texture>> frameTextures_;
    std::vector<Handle<Buffer>> frameBuffers_;
};

// ============================================================================
// VulkanDevice
// ============================================================================
class VulkanDevice : public Device {
public:
    VulkanDevice(DeviceId id, VkInstance instance, const VkInstanceProcs& ip,
                 VkPhysicalDevice physDev, VkDevice vkDev, const VkDeviceProcs& dp,
                 const AdapterInfo& adapter, const DeviceDesc& desc,
                 const std::vector<std::tuple<QueueType, uint32_t, VkFlags>>& queueFamilies,
                 bool swapchainExtEnabled = false,
                 VkDebugUtilsMessengerEXT debugMessenger = VK_NULL_HANDLE);
    ~VulkanDevice() override;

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

    // 内部辅助
    Result CheckUsable() const;
    bool IsShutdown() const { return isShutdown_.load(std::memory_order_acquire); }
    void SetFatalError(ErrorCode code, const std::string& msg);
    uint32_t FindMemoryTypeIndex(uint32_t typeBits, VkFlags requiredProps) const;
    uint32_t CaptureQueueWatermarks(VkQueueWatermark out[kMaxQueues]) const;
    VulkanQueue* FindQueueById(uint32_t qid) const;
    VulkanQueue* FindQueueByType(QueueType qt) const;
    bool IsIssuedQueueSubmitToken(const SubmissionToken& t) const;
    Result AllocateInternalDeviceBuffer(uint64_t sizeBytes, VkFlags vkUsage, VkFlags memProps,
                                        bool poolOwned, bool sbtOwned, Handle<Buffer>& out);
    void ReleaseInternalDeviceBuffer(Handle<Buffer> h);
    void DestroyAccelerationStructureNative(VkAccelerationStructureObj& as);
    void DestroyRayTracingPipelineNative(VkRayTracingPipelineObj& rt);
    void DestroyShaderBindingTableNative(VkShaderBindingTableObj& sbt);

    uint32_t GetRtHandleSize() const { return rtHandleSize_; }
    uint32_t GetRtBaseAlignment() const { return rtBaseAlign_; }
    uint32_t GetAsScratchAlignment() const { return asScratchAlign_; }
    const uint32_t* GetMaxTaskWorkgroupSize() const { return maxTaskWorkgroupSize_; }
    bool IsNullDescriptorEnabled() const { return nullDescriptorEnabled_; }

    // 供平台层 SwapChain 访问
    VkInstance GetVkInstance() const { return instance_; }
    VkPhysicalDevice GetVkPhysicalDevice() const { return physDev_; }
    VkDevice GetVkDevice() const { return vkDev_; }
    const VkInstanceProcs& Ip() const { return ip_; }
    const VkDeviceProcs& Dp() const { return dp_; }
    uint32_t AllocateSwapChainQueueId();
    SubmissionToken IssueSwapChainToken(uint32_t scQueueId, VkSemaphore binarySem);
    VkSemaphore ConsumeSwapChainBinarySemaphore(const SubmissionToken& t);
    bool IsSwapchainExtensionEnabled() const { return swapchainExtEnabled_; }
    void SetSwapChainRenderFinishedSemaphores(Handle<SwapChain> sc, const std::vector<VkSemaphore>& sems);
    void ClearSwapChainRenderFinishedSemaphores(Handle<SwapChain> sc);
    VkSemaphore FindSwapChainRenderFinishedSemaphore(Handle<SwapChain> sc, uint32_t imageIndex) const;
    void BindTokenToPresentSemaphore(const SubmissionToken& tok, VkSemaphore sem);
    VkSemaphore ConsumePresentWaitSemaphore(const SubmissionToken& tok);
    Result RegisterSwapChainImage(VkImage img, Format fmt, Extent2D ext, TextureUsage usage,
                                  Handle<Texture>& outTex, Handle<TextureView>& outView);
    void UnregisterSwapChainImage(Handle<Texture> tex, Handle<TextureView> view);

    // 全局资源状态表（5.2 两阶段屏障解析）
    struct StateKey {
        uint8_t kind = 0;  // 0=Buffer, 1=Texture, 2=AccelerationStructure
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
            return std::tie(resourceSlot, mip, arrayLayer) <
                   std::tie(o.resourceSlot, o.mip, o.arrayLayer);
        }
    };

    VkSlotPool<Buffer, VkBufferObj> buffers_;
    VkSlotPool<BufferView, VkBufferViewObj> bufferViews_;
    VkSlotPool<Texture, VkTextureObj> textures_;
    VkSlotPool<TextureView, VkTextureViewObj> textureViews_;
    VkSlotPool<Sampler, VkSamplerObj> samplers_;
    VkSlotPool<Shader, VkShaderObj> shaders_;
    VkSlotPool<BindingLayout, VkBindingLayoutObj> bindingLayouts_;
    VkSlotPool<PipelineLayout, VkPipelineLayoutObj> pipelineLayouts_;
    VkSlotPool<Pipeline, VkPipelineObj> pipelines_;
    VkSlotPool<BindingSet, VkBindingSetObj> bindingSets_;
    VkSlotPool<QueryPool, VkQueryPoolObj> queryPools_;
    VkSlotPool<CommandList, VulkanCommandList> commandLists_;
    VkSlotPool<SwapChain, SwapChain> swapChains_;
    VkSlotPool<BindlessHeap, VulkanBindlessHeap> bindlessHeaps_;
    VkSlotPool<TransientResourcePool, VulkanTransientPool> transientPools_;
    VkSlotPool<AccelerationStructure, VkAccelerationStructureObj> accelStructs_;
    VkSlotPool<RayTracingPipeline, VkRayTracingPipelineObj> rtPipelines_;
    VkSlotPool<ShaderBindingTable, VkShaderBindingTableObj> sbts_;

    mutable std::mutex stateMutex_;
    std::map<StateKey, TrackedState> globalStates_;
    std::set<TransientSubresourceKey> transientInitializedSubresources_;
    std::set<uint32_t> pendingBlasWritesPerQueue_[kMaxQueues];

    bool statsEnabled_ = false;
    std::atomic<uint64_t> statResourceBytes_{0};
    std::atomic<uint64_t> statBarriers_{0};
    std::atomic<uint64_t> statDrawCalls_{0};
    std::atomic<uint64_t> statDispatchCalls_{0};
    std::atomic<uint64_t> statCacheHits_{0};
    std::atomic<uint64_t> statCompiles_{0};
    std::atomic<uint64_t> statAsyncCompiles_{0};
    std::atomic<uint64_t> statFailedCompiles_{0};
    std::atomic<uint64_t> statLivePipelines_{0};

private:
    Result CreatePipelineInternal(const PipelineDesc& desc, bool async, Handle<Pipeline>& out);
    void ReleasePipelineEntryRefs(VkPipelineObj& obj);
    void DestroyBufferNative(VkBufferObj& b);
    void DestroyTextureNative(VkTextureObj& t);

    DeviceId id_ = 0;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkInstanceProcs ip_{};
    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
    VkPhysicalDevice physDev_ = VK_NULL_HANDLE;
    VkDevice vkDev_ = VK_NULL_HANDLE;
    VkDeviceProcs dp_{};
    VkPhysicalDeviceMemoryProperties memProps_{};
    VkPipelineCache vkPipelineCache_ = VK_NULL_HANDLE;

    uint32_t rtHandleSize_ = 32;
    uint32_t rtBaseAlign_ = 64;
    uint32_t asScratchAlign_ = 256;
    uint32_t maxTaskWorkgroupSize_[3] = {0, 0, 0};
    bool nullDescriptorEnabled_ = false;
    bool astcLdrEnabled_ = false;
    bool bcEnabled_ = false;
    bool etc2Enabled_ = false;

    AdapterInfo adapterInfo_{};
    Caps caps_{};
    bool defaultAutoBarriers_ = true;
    std::atomic<bool> isShutdown_{false};
    std::atomic<ErrorCode> fatalCode_{ErrorCode::Ok};
    mutable std::mutex errorMutex_;
    std::string fatalMessage_;

    std::vector<std::unique_ptr<VulkanQueue>> queues_;
    VkDebugLayer debugLayer_;
    VulkanUploadManager uploadManager_;
    VulkanReadbackManager readbackManager_;

    mutable std::mutex scMutex_;
    uint32_t nextScQueueId_ = 2000;
    std::map<uint32_t, FenceValue> scLastIssued_;
    std::map<std::pair<uint32_t, FenceValue>, VkSemaphore> scPendingSemaphores_;
    std::map<uint32_t, std::vector<VkSemaphore>> scRenderFinishedSems_;
    std::map<std::pair<uint32_t, FenceValue>, VkSemaphore> tokenPresentWaitSems_;
    bool swapchainExtEnabled_ = false;

    std::atomic<uint32_t> nextBindlessHeapId_{1};
    std::atomic<bool> hasActiveTransientPool_{false};
    mutable std::mutex pipelineCacheMutex_;
    mutable std::mutex vkPipelineBuildMutex_;
    bool anyPipelineCreated_ = false;
    std::unordered_map<std::string, std::shared_ptr<VkPipelineCacheEntry>> pipelineCache_;

    mutable std::mutex descPoolMutex_;
    std::shared_ptr<VkDescriptorPoolChunk> activeDescPool_;
    std::atomic<uint32_t> descPoolCount_{0};
};

}  // namespace rhi::vulkan_backend
