#pragma once

#include <cstdint>

#include "engine/rhi/core/descriptor_cache.h"
#include "engine/rhi/core/device.h"

namespace renderer::passes {

struct alignas(16) DecalUniformBlock {
    float params[4] = {0.0f, 0.0f, 0.0f, 1.0f};      // decalCount, timeSec, debugMode, dayFactor
    float sunColor[4] = {1.0f, 0.94f, 0.84f, 0.0f};  // sunRGB, pad
};
static_assert(sizeof(DecalUniformBlock) == 32u, "DecalUniformBlock must be 32 bytes");

struct alignas(16) DecalInstanceGpu {
    float model[16]{};
    float invModel[16]{};
    float tintAndAlpha[4] = {0.15f, 0.12f, 0.10f, 0.72f};
    float typeFadeRough[4] = {0.0f, 0.22f, 0.0f, 0.0f};  // type, roughnessOverride, ageSec, pad
};
static_assert(sizeof(DecalInstanceGpu) == 160u, "DecalInstanceGpu must be 160 bytes");

// M27 / E14: Screen-Space Depth-Projected OBB Decals Pass (up to 256 instanced decals).
// Draws front-face culled unit boxes over read-only scene depth to project wet beach footprints,
// glossy harbor dock puddles, coastal rock moss, and pulsing glowing runes with zero geometry rebuild.
class DecalPass {
public:
    static constexpr uint32_t kMaxDecals = 256u;

    rhi::Result Initialize(rhi::Device& device, rhi::Format hdrFormat);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }

    rhi::Result RecordDraw(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                           rhi::Handle<rhi::Buffer> cameraUbo,
                           rhi::Handle<rhi::Buffer> decalUbo,
                           rhi::Handle<rhi::Buffer> decalBuf,
                           uint32_t decalCount,
                           rhi::Handle<rhi::TextureView> sceneDepthCopyView,
                           uint32_t viewportWidth, uint32_t viewportHeight);

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;

    rhi::Handle<rhi::Buffer> cubeVb_{};
    rhi::Handle<rhi::Buffer> cubeIb_{};
    rhi::Handle<rhi::Sampler> clampNearestSampler_{};

    rhi::Handle<rhi::Shader> vs_{};
    rhi::Handle<rhi::Shader> fs_{};
    rhi::Handle<rhi::BindingLayout> bl_{};
    rhi::Handle<rhi::PipelineLayout> pl_{};
    rhi::Handle<rhi::Pipeline> pso_{};
};

}  // namespace renderer::passes
