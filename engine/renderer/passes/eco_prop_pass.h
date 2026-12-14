#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "engine/rhi/core/descriptor_cache.h"
#include "engine/rhi/core/device.h"

namespace renderer::passes {

enum class EcoPropKind : uint8_t {
    PalmTree = 0u,
    PineTree = 1u,
    BasaltRock = 2u,
};

struct alignas(16) EcoPropInstanceGpu {
    float posAndScale[4] = {0.0f, 0.0f, 0.0f, 1.0f};         // xyz = worldPos, w = scale
    float yawKindPhaseRadius[4] = {0.0f, 0.0f, 0.0f, 2.5f};  // yawRad, kind(0..2), windPhase, boundRadius
};
static_assert(sizeof(EcoPropInstanceGpu) == 32u, "EcoPropInstanceGpu must be 32 bytes");

struct alignas(16) EcoPropUniformBlock {
    float frustumPlanes[6][4]{};
    float camPosAndCounts[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float lodAndWind[4] = {52.0f, 165.0f, 12.0f, 0.0f};
    float windSunDebug[4] = {0.55f, 1.0f, 0.0f, 0.0f};
    float sunColorAndWater[4] = {1.0f, 0.94f, 0.84f, -0.35f};
    uint32_t bucketIndexCounts[2][4]{};
    uint32_t bucketFirstIndices[2][4]{};
    int32_t bucketVertexOffsets[2][4]{};
    float viewProj[16]{};
    float hizParams[4] = {0.0f, 0.0f, 1.0f, 0.0025f};
};
static_assert(sizeof(EcoPropUniformBlock) == 336u,
              "EcoPropUniformBlock must match std140 layout");

// M27 / E14: GPU-Driven Island Ecology Props Pass (Wind-Swaying Palm/Pine Trees & Basalt Rocks).
// Uses procedural 2-level LOD geometry packed into a single static VB/IB, 6-plane frustum +
// distance LOD + optional Hi-Z compute culling (eco_prop_cull.comp), and 6 DrawIndexedIndirect calls.
class EcoPropPass {
public:
    static constexpr uint32_t kMaxProps = 4096u;
    static constexpr uint32_t kBucketCount = 6u;       // 3 prop kinds x 2 LOD levels
    static constexpr uint32_t kBucketCapacity = 2048u;

    rhi::Result Initialize(rhi::Device& device, rhi::Format hdrFormat, rhi::Format depthFormat);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    uint32_t GetPropCount() const noexcept { return propCount_; }
    bool HasPendingUpload() const noexcept { return uploadPending_ && !pendingProps_.empty(); }
    uint64_t GetPendingUploadBytes() const noexcept {
        return static_cast<uint64_t>(pendingProps_.size()) * sizeof(EcoPropInstanceGpu);
    }

    // Stages new island ecology prop instances for zero-WaitIdle GPU upload on next frame
    void SetProps(std::span<const EcoPropInstanceGpu> props);
    void CopyPendingPropsToStaging(void* dstMapped) const noexcept;
    void FillBucketMetadata(EcoPropUniformBlock& ubo) const noexcept;

    // Compute pass: optional staging copy + 6-plane frustum/LOD/Hi-Z cull & indirect compaction
    rhi::Result RecordUploadAndCull(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                    rhi::Handle<rhi::Buffer> ecoUbo,
                                    rhi::Handle<rhi::Buffer> propStagingBuf,
                                    rhi::Handle<rhi::TextureView> hizView);

    // Graphics pass: draws all visible Palm/Pine/Rock LOD0+LOD1 props via DrawIndexedIndirect
    rhi::Result RecordDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                           rhi::Handle<rhi::Buffer> cameraUbo,
                           rhi::Handle<rhi::Buffer> ecoUbo,
                           uint32_t viewportWidth, uint32_t viewportHeight);

private:
    struct MeshBucketRange {
        uint32_t indexCount = 0u;
        uint32_t firstIndex = 0u;
        int32_t vertexOffset = 0;
    };

    rhi::Result BuildProceduralGeometry(rhi::Device& device);

    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool buffersInitialized_ = false;
    bool buffersInDrawRead_ = false;
    bool inputUploadedOnce_ = false;
    bool uploadPending_ = false;
    uint32_t propCount_ = 0u;
    std::vector<EcoPropInstanceGpu> pendingProps_;
    MeshBucketRange buckets_[kBucketCount]{};

    rhi::Handle<rhi::Buffer> meshVb_{};
    rhi::Handle<rhi::Buffer> meshIb_{};
    rhi::Handle<rhi::Buffer> propInputBuf_{};
    rhi::Handle<rhi::Buffer> visiblePropsBuf_{};
    rhi::Handle<rhi::Buffer> indirectBuf_{};
    rhi::Handle<rhi::Texture> fallbackHizTex_{};
    rhi::Handle<rhi::TextureView> fallbackHizView_{};
    rhi::Handle<rhi::Sampler> clampNearestSampler_{};

    rhi::Handle<rhi::Shader> cullCs_{};
    rhi::Handle<rhi::BindingLayout> cullBL_{};
    rhi::Handle<rhi::PipelineLayout> cullPL_{};
    rhi::Handle<rhi::Pipeline> cullPso_{};

    rhi::Handle<rhi::Shader> drawVs_{};
    rhi::Handle<rhi::Shader> drawFs_{};
    rhi::Handle<rhi::BindingLayout> drawBL_{};
    rhi::Handle<rhi::PipelineLayout> drawPL_{};
    rhi::Handle<rhi::Pipeline> drawPso_{};
};

}  // namespace renderer::passes
