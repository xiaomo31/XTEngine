#pragma once

#include "rhi/core/descs.h"

namespace rhi {

class UploadManager {
public:
    virtual ~UploadManager() = default;

    [[nodiscard]] virtual Result UploadBuffer(const UploadBufferDesc&,
                                              std::span<const std::byte> data) = 0;
    [[nodiscard]] virtual Result UploadTexture(const UploadTextureDesc&) = 0;
    [[nodiscard]] virtual Result Flush(CommandList& list) = 0;
    virtual uint64_t GetPendingBytes() const = 0;
};

class ReadbackManager {
public:
    virtual ~ReadbackManager() = default;

    [[nodiscard]] virtual Result Enqueue(CommandList& list, const ReadbackDesc&,
                                         ReadbackTicket* out) = 0;
    [[nodiscard]] virtual Result Register(const SubmissionToken& ready,
                                          ReadbackTicket& ticket) = 0;
    [[nodiscard]] virtual Result WaitFor(const ReadbackTicket&, std::span<std::byte> out,
                                         uint64_t timeoutNs) = 0;
};

class BindlessHeap {
public:
    virtual ~BindlessHeap() = default;

    [[nodiscard]] virtual Result Allocate(BindlessType, BindlessIndex* out) = 0;
    [[nodiscard]] virtual Result WriteTexture(BindlessIndex, Handle<TextureView>) = 0;
    [[nodiscard]] virtual Result WriteStorageTexture(BindlessIndex, Handle<TextureView>) = 0;
    [[nodiscard]] virtual Result WriteSampler(BindlessIndex, Handle<Sampler>) = 0;
    [[nodiscard]] virtual Result WriteBuffer(BindlessIndex, Handle<Buffer>,
                                             uint64_t offset, uint64_t size) = 0;
    [[nodiscard]] virtual Result Free(BindlessIndex,
                                      std::span<const SubmissionToken> lastUses) = 0;
};

class TransientResourcePool {
public:
    virtual ~TransientResourcePool() = default;

    virtual void BeginFrame(uint64_t frameIndex) = 0;
    [[nodiscard]] virtual Result DeclarePasses(uint32_t passCount) = 0;
    // Optional DAG execution-synchronization graph (same-queue sequential edges + cross-queue
    // semaphore sync edges). Must be called after DeclarePasses() and before Acquire*.
    // When declared, two transient resources may alias physical memory ONLY IF every pass using
    // one strictly reaches every pass using the other in the transitive closure of `edges`.
    // When omitted, the pool falls back to legacy single-queue linear order (1 -> 2 -> ... -> N).
    [[nodiscard]] virtual Result DeclarePassSyncGraph(
        std::span<const TransientPassSyncEdge> edges) = 0;
    virtual uint32_t BeginPass() = 0;
    virtual void EndPass() = 0;
    [[nodiscard]] virtual Result AcquireTexture(const TransientTextureDesc&,
                                                Handle<Texture>& out) = 0;
    [[nodiscard]] virtual Result AcquireBuffer(const TransientBufferDesc&,
                                               Handle<Buffer>& out) = 0;
    [[nodiscard]] virtual Result EndFrame() = 0;
    virtual uint64_t GetPeakBytes() const = 0;
    virtual uint64_t GetBudgetBytes() const = 0;
};

class AccelerationStructure {
public:
    virtual ~AccelerationStructure() = default;

    virtual AccelerationStructureType GetType() const = 0;
    virtual uint64_t GetDeviceAddress() const = 0;
    virtual uint64_t GetSize() const = 0;
    virtual bool IsBuilt() const = 0;
};

class ShaderBindingTable {
public:
    virtual ~ShaderBindingTable() = default;

    [[nodiscard]] virtual Result WriteRecord(const SbtRecord&) = 0;
    [[nodiscard]] virtual Result Build() = 0;
    [[nodiscard]] virtual Result UpdateLocalData(SbtRegion, uint32_t index,
                                                 std::span<const std::byte> localData,
                                                 const SubmissionToken& readyAfter) = 0;
    virtual bool IsBuilt() const = 0;
    virtual uint32_t GetRecordCount(SbtRegion) const = 0;
    virtual uint32_t GetRecordStride(SbtRegion) const = 0;
    virtual Handle<Buffer> GetBuffer() const = 0;
};

class RayTracingPipeline {
public:
    virtual ~RayTracingPipeline() = default;

    virtual PipelineStatus GetStatus() const = 0;
    virtual uint32_t GetGroupCount() const = 0;
    [[nodiscard]] virtual Result GetGroupType(uint32_t groupIndex, ShaderStage* out) const = 0;
};

}  // namespace rhi
