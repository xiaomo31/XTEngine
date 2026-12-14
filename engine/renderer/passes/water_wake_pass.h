#pragma once

#include <cstdint>
#include <span>

#include "engine/rhi/core/descriptor_cache.h"
#include "engine/rhi/core/device.h"

namespace renderer::passes {

struct alignas(16) WaterWakeSourceGpu {
    float worldX = 0.0f;
    float worldZ = 0.0f;
    float radius = 1.2f;
    float strength = 1.0f;
    float velX = 0.0f;
    float velZ = 0.0f;
    float foamIntensity = 0.85f;
    float minSpeedThreshold = 0.25f;
};
static_assert(sizeof(WaterWakeSourceGpu) == 32u, "WaterWakeSourceGpu must be 32 bytes");

struct alignas(16) WaterWakeSimUniformBlock {
    float originSizeDt[4] = {0.0f, 0.0f, 64.0f, 1.0f / 60.0f};
    float shiftWaveDamp[4] = {0.0f, 0.0f, 4.2f, 1.45f};
    float foamDecayCount[4] = {0.62f, 0.0f, 0.0f, 0.0f};
    float sourcesPosRadius[32][4]{};
    float sourcesVelFoam[32][4]{};
};
static_assert(sizeof(WaterWakeSimUniformBlock) == 1072u,
              "WaterWakeSimUniformBlock must match std140 layout");

// M27 / E14: Rolling-center 256x256 GPU Compute 2D Shallow-Water Wake & Ripple Pass.
// Maintains ping-pong RGBA16Float textures (R=h, G=v, B=foam) aligned to a 0.25m texel grid
// covering a 64m x 64m local sea window around the active boat/player with CFL-safe updates.
class WaterWakePass {
public:
    static constexpr uint32_t kGridSize = 256u;
    static constexpr uint32_t kMaxSources = 32u;
    static constexpr float kWorldSize = 64.0f;
    static constexpr float kTexelSize = kWorldSize / static_cast<float>(kGridSize);  // 0.25m

    rhi::Result Initialize(rhi::Device& device);
    void Shutdown();

    bool IsSupported() const noexcept { return supported_; }
    bool IsSlotInitialized(uint32_t slot) const noexcept { return initialized_[slot & 1u]; }
    void RequestReset() noexcept { resetPending_ = true; }

    float GetOriginX() const noexcept { return originX_; }
    float GetOriginZ() const noexcept { return originZ_; }
    float GetWorldSize() const noexcept { return kWorldSize; }

    // Prepares per-frame UBO state and advances ping-pong index deterministically
    WaterWakeSimUniformBlock PrepareFrameStep(float centerX, float centerZ, float dtSeconds,
                                              float timeSec,
                                              std::span<const WaterWakeSourceGpu> sources,
                                              uint32_t& outWriteSlot);

    // Records 256x256 compute dispatch & transitions writeSlot into ShaderRead
    rhi::Result RecordSimulate(rhi::CommandList& cl, rhi::DescriptorCache& descCache,
                               rhi::Handle<rhi::Buffer> wakeUbo, uint32_t writeSlot);

    rhi::Handle<rhi::Texture> GetWakeTexture(uint32_t slot) const noexcept {
        return wakeTex_[slot & 1u];
    }
    rhi::Handle<rhi::TextureView> GetWakeView(uint32_t slot) const noexcept {
        return wakeView_[slot & 1u];
    }
    uint32_t GetCurrentSlot() const noexcept { return currentSlot_; }

private:
    rhi::Device* device_ = nullptr;
    bool supported_ = false;
    bool initialized_[2] = {false, false};
    bool resetPending_ = true;
    uint32_t currentSlot_ = 0u;
    float originX_ = 0.0f;
    float originZ_ = 0.0f;

    rhi::Handle<rhi::Texture> wakeTex_[2]{};
    rhi::Handle<rhi::TextureView> wakeView_[2]{};
    rhi::Handle<rhi::Sampler> clampNearestSampler_{};

    rhi::Handle<rhi::Shader> simCs_{};
    rhi::Handle<rhi::BindingLayout> simBL_{};
    rhi::Handle<rhi::PipelineLayout> simPL_{};
    rhi::Handle<rhi::Pipeline> simPso_{};
};

}  // namespace renderer::passes
