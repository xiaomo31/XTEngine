#include "engine/physics/ocean_height_field.h"

#include <algorithm>
#include <cmath>

namespace engine::physics {

namespace {

inline float WrapUnit(float u) noexcept {
    const float f = u - std::floor(u);
    return (f < 0.0f) ? (f + 1.0f) : f;
}

}  // namespace

void OceanHeightField::Clear() noexcept {
    gridRes_ = 0u;
    generation_ = 0u;
    heights_.clear();
    dispX_.clear();
    dispZ_.clear();
}

void OceanHeightField::SetWaterLevelOnly(float waterLevel) noexcept {
    waterLevel_ = waterLevel;
}

void OceanHeightField::SetGrid(const float* heights, uint32_t gridRes, float patchSizeL1,
                               float waterLevel, float patchSizeL2, const float* dispX,
                               const float* dispZ, uint64_t generation, float oceanTimeSec) {
    waterLevel_ = waterLevel;
    patchSizeL1_ = std::max(patchSizeL1, 1.0f);
    patchSizeL2_ = std::max(patchSizeL2, 0.0f);
    dualOctave_ = (patchSizeL2 > 0.5f);
    oceanTimeSec_ = oceanTimeSec;

    if (!heights || gridRes < 2u) {
        gridRes_ = 0u;
        heights_.clear();
        dispX_.clear();
        dispZ_.clear();
        return;
    }

    gridRes_ = gridRes;
    const size_t n = static_cast<size_t>(gridRes) * gridRes;
    heights_.assign(heights, heights + n);
    if (dispX) {
        dispX_.assign(dispX, dispX + n);
    } else {
        dispX_.assign(n, 0.0f);
    }
    if (dispZ) {
        dispZ_.assign(dispZ, dispZ + n);
    } else {
        dispZ_.assign(n, 0.0f);
    }
    generation_ = (generation > 0u) ? generation : (generation_ + 1u);
}

Vec3 OceanHeightField::SampleGridBilinear(float u, float v) const noexcept {
    const float wu = WrapUnit(u) * static_cast<float>(gridRes_);
    const float wv = WrapUnit(v) * static_cast<float>(gridRes_);

    const uint32_t x0 = static_cast<uint32_t>(std::floor(wu)) % gridRes_;
    const uint32_t z0 = static_cast<uint32_t>(std::floor(wv)) % gridRes_;
    const uint32_t x1 = (x0 + 1u) % gridRes_;
    const uint32_t z1 = (z0 + 1u) % gridRes_;
    const float fx = wu - std::floor(wu);
    const float fz = wv - std::floor(wv);

    const size_t i00 = static_cast<size_t>(z0) * gridRes_ + x0;
    const size_t i10 = static_cast<size_t>(z0) * gridRes_ + x1;
    const size_t i01 = static_cast<size_t>(z1) * gridRes_ + x0;
    const size_t i11 = static_cast<size_t>(z1) * gridRes_ + x1;

    auto bilerp = [&](const std::vector<float>& arr) -> float {
        const float a = arr[i00] + (arr[i10] - arr[i00]) * fx;
        const float b = arr[i01] + (arr[i11] - arr[i01]) * fx;
        return a + (b - a) * fz;
    };

    return {bilerp(dispX_), bilerp(heights_), bilerp(dispZ_)};
}

Vec3 OceanHeightField::EvaluateDisplacement(float worldX, float worldZ) const noexcept {
    if (!HasGrid()) return {0.0f, 0.0f, 0.0f};
    const float invL1 = 1.0f / patchSizeL1_;
    const Vec3 d1 = SampleGridBilinear(worldX * invL1, worldZ * invL1);
    if (!dualOctave_) return d1;

    // Exact 37-degree rotation + offset matching engine/shaders/ocean_water.vert Rotate37()
    const float rx = worldX * 0.7986355f - worldZ * 0.6018150f;
    const float rz = worldX * 0.6018150f + worldZ * 0.7986355f;
    const float invL2 = 1.0f / patchSizeL2_;
    const Vec3 d2 = SampleGridBilinear(rx * invL2 + 0.37f, rz * invL2 + 0.19f) * 0.32f;
    return d1 + d2;
}

OceanSample OceanHeightField::Sample(float worldX, float worldZ) const noexcept {
    OceanSample out{};
    if (!HasGrid()) {
        out.surfaceY = waterLevel_;
        out.displacement = {0.0f, 0.0f, 0.0f};
        out.normal = {0.0f, 1.0f, 0.0f};
        return out;
    }

    const Vec3 d = EvaluateDisplacement(worldX, worldZ);
    out.displacement = d;
    out.surfaceY = waterLevel_ + d.y;

    constexpr float kEps = 0.35f;
    const float hL = EvaluateDisplacement(worldX - kEps, worldZ).y;
    const float hR = EvaluateDisplacement(worldX + kEps, worldZ).y;
    const float hD = EvaluateDisplacement(worldX, worldZ - kEps).y;
    const float hU = EvaluateDisplacement(worldX, worldZ + kEps).y;
    const float dHx = (hR - hL) / (2.0f * kEps);
    const float dHz = (hU - hD) / (2.0f * kEps);
    out.normal = Normalize({-dHx, 1.0f, -dHz});
    return out;
}

}  // namespace engine::physics
