#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "engine/rhi/core/descriptor_cache.h"
#include "engine/rhi/core/device.h"

namespace renderer::passes {

struct alignas(16) TerrainUniformBlock {
    float originSizeRes[4] = {0.0f, 0.0f, 160.0f, 257.0f};  // originX, originZ, worldSizeXZ, res
    float heightWaterWind[4] = {-6.0f, 18.0f, -0.35f, 12.0f};  // minY, maxY, waterLevel, windSpeed
    float foliageTimeDebug[4] = {0.65f, 0.0f, 0.0f, 1.0f};  // density, timeSec, debugView, dayFactor
    float sunColorWindAngle[4] = {1.0f, 0.94f, 0.84f, 0.55f};  // sunRGB, windAngleRad
    float frustumPlanes[6][4]{};
};
static_assert(sizeof(TerrainUniformBlock) == 160u, "TerrainUniformBlock must be 160 bytes");

struct TerrainHeightFieldUpload {
    uint32_t resolution = 0u;
    float originX = 0.0f;
    float originZ = 0.0f;
    float worldSizeXZ = 160.0f;
    float minY = -6.0f;
    float maxY = 18.0f;
    std::span<const float> heights;
};

// M25 / E10: CDLOD Island Terrain (4-Layer Biome Splatting) + GPU Compute Wind-Swaying Foliage
// Uses exact texelFetch barycentric height sampling on R32Float to guarantee < 1 mm visual/physics
// agreement (ENG-C-12), pure GPU DrawIndirect with zero CPU readback and zero frame WaitIdle.
class TerrainFoliagePass {
public:
    static constexpr uint32_t kPatchesPerSide = 16u;
    static constexpr uint32_t kMaxTerrainPatches = kPatchesPerSide * kPatchesPerSide;  // 256
    static constexpr uint32_t kFoliageGridSide = 192u;
    static constexpr uint32_t kMaxFoliageInstances = 32768u;

    rhi::Result Initialize(rhi::Device& device, rhi::Format hdrFormat, rhi::Format depthFormat);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool HasHeightField() const noexcept { return heightRes_ >= 2u; }
    bool HasPendingHeightUpload() const noexcept { return uploadPending_ && !pendingHeights_.empty(); }
    uint64_t GetPendingUploadBytes() const noexcept {
        return static_cast<uint64_t>(pendingHeights_.size()) * sizeof(float);
    }
    uint32_t GetHeightResolution() const noexcept { return heightRes_; }
    float GetOriginX() const noexcept { return originX_; }
    float GetOriginZ() const noexcept { return originZ_; }
    float GetWorldSizeXZ() const noexcept { return worldSizeXZ_; }
    float GetMinY() const noexcept { return minY_; }
    float GetMaxY() const noexcept { return maxY_; }

    // Stages new R32Float heightfield bytes for zero-WaitIdle GPU upload on the next RenderFrame
    void SetHeightField(const TerrainHeightFieldUpload& desc);
    void CopyPendingHeightDataToStaging(void* dstMapped) const noexcept;

    // Compute pass: optional heightmap upload + CDLOD patch frustum cull + 36K foliage scatter/cull
    rhi::Result RecordUploadAndCull(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                                    rhi::Handle<rhi::Buffer> cameraUbo,
                                    rhi::Handle<rhi::Buffer> terrainUbo,
                                    rhi::Handle<rhi::Buffer> heightStagingBuf,
                                    bool drawFoliage);

    // Graphics pass: draws CDLOD terrain + wind-swaying 5-blade grass tufts via pure GPU DrawIndirect
    rhi::Result RecordDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                           rhi::Handle<rhi::Buffer> cameraUbo,
                           rhi::Handle<rhi::Buffer> terrainUbo,
                           uint32_t viewportWidth, uint32_t viewportHeight, bool drawFoliage,
                           rhi::Handle<rhi::TextureView> shadowAoView = {});

private:
    rhi::Result EnsureHeightMapTexture(uint32_t res);

    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool buffersInitialized_ = false;
    bool buffersInDrawRead_ = false;
    bool heightTexInitialized_ = false;
    bool uploadPending_ = false;

    uint32_t heightRes_ = 0u;
    uint32_t heightTexRes_ = 0u;
    float originX_ = 0.0f;
    float originZ_ = 0.0f;
    float worldSizeXZ_ = 160.0f;
    float minY_ = -6.0f;
    float maxY_ = 18.0f;
    std::vector<float> pendingHeights_;

    rhi::Handle<rhi::Texture> heightMapTex_{};
    rhi::Handle<rhi::TextureView> heightMapView_{};
    rhi::Handle<rhi::Sampler> clampLinearSampler_{};

    rhi::Handle<rhi::Buffer> visiblePatchesBuf_{};
    rhi::Handle<rhi::Buffer> terrainIndirectBuf_{};
    rhi::Handle<rhi::Buffer> visibleFoliageBuf_{};
    rhi::Handle<rhi::Buffer> foliageIndirectBuf_{};

    // Compute PSOs
    rhi::Handle<rhi::Shader> terrainCullCs_{};
    rhi::Handle<rhi::BindingLayout> terrainCullBL_{};
    rhi::Handle<rhi::PipelineLayout> terrainCullPL_{};
    rhi::Handle<rhi::Pipeline> terrainCullPso_{};

    rhi::Handle<rhi::Shader> foliageCullCs_{};
    rhi::Handle<rhi::BindingLayout> foliageCullBL_{};
    rhi::Handle<rhi::PipelineLayout> foliageCullPL_{};
    rhi::Handle<rhi::Pipeline> foliageCullPso_{};

    // Graphics PSOs
    rhi::Handle<rhi::Shader> terrainVs_{};
    rhi::Handle<rhi::Shader> terrainFs_{};
    rhi::Handle<rhi::BindingLayout> terrainDrawBL_{};
    rhi::Handle<rhi::PipelineLayout> terrainDrawPL_{};
    rhi::Handle<rhi::Pipeline> terrainDrawPso_{};

    rhi::Handle<rhi::Shader> foliageVs_{};
    rhi::Handle<rhi::Shader> foliageFs_{};
    rhi::Handle<rhi::BindingLayout> foliageDrawBL_{};
    rhi::Handle<rhi::PipelineLayout> foliageDrawPL_{};
    rhi::Handle<rhi::Pipeline> foliageDrawPso_{};
};

}  // namespace renderer::passes
