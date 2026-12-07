#pragma once

#include <cstdint>
#include <vector>

#include "engine/core/math.h"

namespace engine::physics {

struct OceanSample {
    float surfaceY = -0.35f;   // World-space wave surface Y (waterLevel + dispY)
    Vec3 displacement{};       // World-space (Dx, Dy, Dz) displacement from base plane
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

// E4: CPU-side periodic wave height-field sampler mirroring M23 ocean_water.vert dual-octave UV
// mapping (L1 = 28.0m, L2 = 7.5m rotated 37 deg, 0.32 detail blend).
// Fed asynchronously from SceneRenderer::GetLatestOceanHeightField (32x32 readback, 0 WaitIdle)
// or directly populated in headless unit tests.
class OceanHeightField {
public:
    OceanHeightField() = default;

    void Clear() noexcept;

    void SetGrid(const float* heights, uint32_t gridRes, float patchSizeL1, float waterLevel,
                 float patchSizeL2 = 7.5f, const float* dispX = nullptr,
                 const float* dispZ = nullptr, uint64_t generation = 0u,
                 float oceanTimeSec = 0.0f);

    void SetWaterLevelOnly(float waterLevel) noexcept;

    bool HasGrid() const noexcept { return gridRes_ >= 2u && heights_.size() == gridRes_ * gridRes_; }
    uint32_t GetGridRes() const noexcept { return gridRes_; }
    uint64_t GetGeneration() const noexcept { return generation_; }
    float GetWaterLevel() const noexcept { return waterLevel_; }
    float GetPatchSizeL1() const noexcept { return patchSizeL1_; }
    float GetOceanTimeSec() const noexcept { return oceanTimeSec_; }

    // Dual-octave periodic bilinear sample matching engine/shaders/ocean_water.vert
    OceanSample Sample(float worldX, float worldZ) const noexcept;

private:
    Vec3 SampleGridBilinear(float u, float v) const noexcept;
    Vec3 EvaluateDisplacement(float worldX, float worldZ) const noexcept;

    uint32_t gridRes_ = 0u;
    uint64_t generation_ = 0u;
    float waterLevel_ = -0.35f;
    float patchSizeL1_ = 28.0f;
    float patchSizeL2_ = 7.5f;
    float oceanTimeSec_ = 0.0f;
    bool dualOctave_ = true;
    std::vector<float> heights_;
    std::vector<float> dispX_;
    std::vector<float> dispZ_;
};

}  // namespace engine::physics
