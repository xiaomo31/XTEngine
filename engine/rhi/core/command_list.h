#pragma once

#include "engine/rhi/core/descs.h"

namespace rhi {

enum class CommandListState : uint32_t {
    Initial = 0,
    ReadyForBegin = Initial,
    Recording = 1,
    InsideRenderPass = 2,
    Executable = 3,
    Submitted = 4,
    Invalid = 5,
};

enum class TimestampPoint : uint32_t {
    TopOfPipe, BottomOfPipe, VertexShader, FragmentShader, ComputeShader, Transfer
};

class CommandList {
public:
    virtual ~CommandList() = default;

    [[nodiscard]] virtual Result Begin() = 0;
    [[nodiscard]] virtual Result End() = 0;
    [[nodiscard]] virtual Result Reset() = 0;
    virtual CommandListState GetState() const = 0;
    virtual CommandListLevel GetLevel() const = 0;

    virtual void SetPipeline(Handle<Pipeline>) = 0;
    virtual void SetBindingSet(uint32_t slot, Handle<BindingSet>) = 0;
    virtual void SetBindlessHeap(uint32_t setSlot, uint32_t bindingBase,
                                 Handle<BindlessHeap>) = 0;
    virtual void SetPushConstants(uint32_t offset, std::span<const std::byte>) = 0;

    virtual void SetVertexBuffer(uint32_t slot, Handle<Buffer>, uint64_t offset) = 0;
    virtual void SetVertexBuffers(uint32_t firstSlot,
                                  std::span<const Handle<Buffer>> buffers,
                                  std::span<const uint64_t> offsets) = 0;
    virtual void SetIndexBuffer(Handle<Buffer>, uint64_t offset, IndexFormat) = 0;

    virtual void SetViewport(const Viewport&) = 0;
    virtual void SetScissor(const Rect&) = 0;

    virtual void SetStencilReference(uint8_t reference) = 0;
    virtual void SetBlendConstants(std::span<const float, 4> rgba) = 0;

    virtual void BeginRenderPass(const RenderPassDesc&) = 0;
    virtual void EndRenderPass() = 0;
    virtual void ExecuteSecondary(std::span<CommandList* const> secondaries) = 0;

    virtual void Draw(uint32_t vertexCount, uint32_t instanceCount,
                      uint32_t firstVertex, uint32_t firstInstance) = 0;
    virtual void DrawIndexed(uint32_t indexCount, uint32_t instanceCount,
                             uint32_t firstIndex, int32_t vertexOffset,
                             uint32_t firstInstance) = 0;
    virtual void DrawIndirect(Handle<Buffer> args, uint64_t offset,
                              uint32_t drawCount, uint32_t stride) = 0;
    virtual void DrawIndexedIndirect(Handle<Buffer> args, uint64_t offset,
                                     uint32_t drawCount, uint32_t stride) = 0;
    virtual void DrawIndexedIndirectCount(Handle<Buffer> args, uint64_t argsOffset,
                                          Handle<Buffer> countBuffer, uint64_t countOffset,
                                          uint32_t maxDrawCount, uint32_t stride) = 0;
    virtual void Dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;
    virtual void DispatchIndirect(Handle<Buffer> args, uint64_t offset) = 0;
    virtual void DispatchMesh(uint32_t x, uint32_t y, uint32_t z) = 0;
    virtual void DispatchMeshIndirect(Handle<Buffer> args, uint64_t offset) = 0;

    virtual void SetRayTracingPipeline(Handle<RayTracingPipeline>) = 0;
    virtual void BuildAccelerationStructure(const AccelerationStructureBuildDesc&) = 0;
    virtual void CopyAccelerationStructure(Handle<AccelerationStructure> dst,
                                           Handle<AccelerationStructure> src,
                                           AccelerationStructureCopyMode mode) = 0;
    virtual void DispatchRays(const DispatchRaysDesc&) = 0;
    virtual void DispatchRaysIndirect(const DispatchRaysIndirectDesc&) = 0;

    virtual void CopyBuffer(Handle<Buffer> dst, uint64_t dstOffset,
                            Handle<Buffer> src, uint64_t srcOffset, uint64_t size) = 0;
    virtual void CopyTexture(const CopyTextureDesc&) = 0;
    virtual void CopyBufferToTexture(const CopyBufferTextureDesc&) = 0;
    virtual void CopyTextureToBuffer(const CopyBufferTextureDesc&) = 0;
    virtual void ResolveTexture(const ResolveTextureDesc&) = 0;
    virtual void ClearRenderTarget(Handle<TextureView>, const ClearValue&) = 0;
    virtual void ClearDepthStencil(Handle<TextureView>, float depth, uint8_t stencil) = 0;
    virtual void ClearBuffer(Handle<Buffer>, uint64_t offset, uint64_t size, uint32_t value) = 0;

    virtual void ResetQueryPool(Handle<QueryPool>, uint32_t first, uint32_t count) = 0;
    virtual void BeginQuery(Handle<QueryPool>, uint32_t index) = 0;
    virtual void EndQuery(Handle<QueryPool>, uint32_t index) = 0;
    virtual void WriteTimestamp(Handle<QueryPool>, uint32_t index,
                                TimestampPoint point = TimestampPoint::BottomOfPipe) = 0;

    virtual void PrepareForPresent(Handle<SwapChain>, uint32_t imageIndex) = 0;

    virtual void ResourceBarrier(const BarrierDesc&) = 0;
    virtual void ResourceBarriers(std::span<const BarrierDesc>) = 0;

    virtual void BeginDebugLabel(const char* name) = 0;
    virtual void EndDebugLabel() = 0;
};

}  // namespace rhi
