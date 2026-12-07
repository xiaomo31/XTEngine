#pragma once

#include <memory>

#include "engine/rhi/core/command_list.h"
#include "engine/rhi/core/debug.h"
#include "engine/rhi/core/queue.h"
#include "engine/rhi/core/subsystems.h"
#include "engine/rhi/core/swapchain.h"
#include "engine/rhi/core/caps.h"

namespace rhi {

class Device {
public:
    virtual ~Device() = default;

    virtual DeviceId GetId() const = 0;
    virtual const Caps& GetCaps() const = 0;
    virtual FormatSupport QueryFormatSupport(Format) const = 0;
    virtual FormatInfo GetFormatInfo(Format, TextureAspect aspect = TextureAspect::All) const = 0;
    virtual const ShaderReflection* GetReflection(Handle<Shader>) const = 0;
    virtual bool IsLost() const = 0;
    virtual Result GetLastError() const = 0;
    virtual const AdapterInfo& GetAdapterInfo() const = 0;
    virtual bool IsTokenComplete(const SubmissionToken&) const = 0;
    [[nodiscard]] virtual Result WaitForToken(const SubmissionToken&, uint64_t timeoutNs) = 0;

    [[nodiscard]] virtual Result CreateBuffer(const BufferDesc&, Handle<Buffer>& out) = 0;
    [[nodiscard]] virtual Result CreateBufferView(const BufferViewDesc&,
                                                  Handle<BufferView>& out) = 0;
    [[nodiscard]] virtual Result CreateTexture(const TextureDesc&, Handle<Texture>& out) = 0;
    [[nodiscard]] virtual Result CreateTextureView(const TextureViewDesc&,
                                                   Handle<TextureView>& out) = 0;
    virtual BufferInfo GetBufferInfo(Handle<Buffer>) const = 0;
    virtual TextureInfo GetTextureInfo(Handle<Texture>) const = 0;
    [[nodiscard]] virtual Result MapBuffer(Handle<Buffer>, void** outMapped) = 0;
    virtual void UnmapBuffer(Handle<Buffer>) = 0;

    [[nodiscard]] virtual Result CreateSampler(const SamplerDesc&, Handle<Sampler>& out) = 0;
    [[nodiscard]] virtual Result CreateShader(const ShaderDesc&, Handle<Shader>& out) = 0;
    [[nodiscard]] virtual Result CreatePipelineLayout(const PipelineLayoutDesc&,
                                                      Handle<PipelineLayout>&) = 0;
    [[nodiscard]] virtual Result CreateBindingLayout(const BindingLayoutDesc&,
                                                     Handle<BindingLayout>&) = 0;
    [[nodiscard]] virtual Result CreatePipeline(const PipelineDesc&, Handle<Pipeline>& out) = 0;
    [[nodiscard]] virtual Result CreatePipelineAsync(const PipelineDesc&,
                                                     Handle<Pipeline>& out) = 0;
    virtual PipelineStatus GetPipelineStatus(Handle<Pipeline>) const = 0;
    [[nodiscard]] virtual Result WaitPipelineReady(Handle<Pipeline>, uint64_t timeoutNs) = 0;
    [[nodiscard]] virtual Result CreateBindingSet(const BindingSetDesc&,
                                                  Handle<BindingSet>& out) = 0;
    [[nodiscard]] virtual Result CreateQueryPool(const QueryPoolDesc&,
                                                 Handle<QueryPool>& out) = 0;
    [[nodiscard]] virtual Result CreateCommandList(const CommandListDesc&,
                                                   Handle<CommandList>& out) = 0;
    [[nodiscard]] virtual Result CreateBindlessHeap(const BindlessHeapDesc&,
                                                    Handle<BindlessHeap>& out) = 0;
    [[nodiscard]] virtual Result CreateTransientPool(const TransientPoolDesc&,
                                                     Handle<TransientResourcePool>& out) = 0;
    [[nodiscard]] virtual Result CreateAccelerationStructure(
        const AccelerationStructureDesc&, Handle<AccelerationStructure>& out) = 0;
    [[nodiscard]] virtual Result CreateRayTracingPipeline(
        const RayTracingPipelineDesc&, Handle<RayTracingPipeline>& out) = 0;
    [[nodiscard]] virtual Result CreateShaderBindingTable(
        const ShaderBindingTableDesc&, Handle<ShaderBindingTable>& out) = 0;
    [[nodiscard]] virtual Result CreateSwapChain(const SwapChainDesc&,
                                                 Handle<SwapChain>& out) = 0;
    [[nodiscard]] virtual Result GetAccelerationStructureBuildSizes(
        const AccelerationStructureDesc&, AccelerationStructureBuildFlags flags,
        AccelerationStructureBuildSizes* out) const = 0;
    [[nodiscard]] virtual Result GetAccelerationStructureCompactedSize(
        Handle<AccelerationStructure> src, uint64_t* out) const = 0;

    [[nodiscard]] virtual Result GetQueryResults(Handle<QueryPool>, uint32_t first,
                                                 std::span<QueryResult> out,
                                                 uint64_t timeoutNs = 0) = 0;

    virtual StatsSnapshot GetStats() const = 0;
    virtual void ResetStats() = 0;

    [[nodiscard]] virtual Result GetPipelineCacheBlob(std::vector<std::byte>& out) const = 0;
    [[nodiscard]] virtual Result SetPipelineCacheBlob(std::span<const std::byte>) = 0;

    virtual Queue* GetQueue(QueueType) = 0;
    virtual CommandList* GetCommandList(Handle<CommandList>) = 0;
    virtual UploadManager* GetUploadManager() = 0;
    virtual ReadbackManager* GetReadbackManager() = 0;
    virtual DebugLayer* GetDebugLayer() = 0;
    virtual BindlessHeap* GetBindlessHeap(Handle<BindlessHeap>) = 0;
    virtual TransientResourcePool* GetTransientPool(Handle<TransientResourcePool>) = 0;
    virtual RayTracingPipeline* GetRayTracingPipeline(Handle<RayTracingPipeline>) = 0;
    virtual ShaderBindingTable* GetShaderBindingTable(Handle<ShaderBindingTable>) = 0;
    virtual AccelerationStructure* GetAccelerationStructure(Handle<AccelerationStructure>) = 0;
    virtual SwapChain* GetSwapChain(Handle<SwapChain>) = 0;

    virtual Result Destroy(Handle<Buffer>) = 0;
    virtual Result Destroy(Handle<BufferView>) = 0;
    virtual Result Destroy(Handle<Texture>) = 0;
    virtual Result Destroy(Handle<TextureView>) = 0;
    virtual Result Destroy(Handle<Sampler>) = 0;
    virtual Result Destroy(Handle<Shader>) = 0;
    virtual Result Destroy(Handle<PipelineLayout>) = 0;
    virtual Result Destroy(Handle<BindingLayout>) = 0;
    virtual Result Destroy(Handle<Pipeline>) = 0;
    virtual Result Destroy(Handle<BindingSet>) = 0;
    virtual Result Destroy(Handle<QueryPool>) = 0;
    virtual Result Destroy(Handle<CommandList>) = 0;
    virtual Result Destroy(Handle<SwapChain>) = 0;
    virtual Result Destroy(Handle<BindlessHeap>) = 0;
    virtual Result Destroy(Handle<TransientResourcePool>) = 0;
    virtual Result Destroy(Handle<AccelerationStructure>) = 0;
    virtual Result Destroy(Handle<RayTracingPipeline>) = 0;
    virtual Result Destroy(Handle<ShaderBindingTable>) = 0;

    virtual void CollectGarbage() = 0;

    [[nodiscard]] virtual Result WaitIdle() = 0;
    [[nodiscard]] virtual Result Shutdown() = 0;

    virtual NativeHandle GetNativeHandle(NativeTypeTag) = 0;
    [[nodiscard]] virtual Result QueryExtension(const char* name, uint32_t version,
                                                void** out) = 0;
    [[nodiscard]] virtual Result WrapNativeTexture(const NativeTextureImportDesc&,
                                                   Handle<Texture>& out) = 0;
};

[[nodiscard]] Result EnumerateAdapters(BackendType, std::span<AdapterInfo> out,
                                       uint32_t* outCount);
[[nodiscard]] Result CreateDevice(const DeviceDesc&, std::unique_ptr<Device>& out);

}  // namespace rhi
