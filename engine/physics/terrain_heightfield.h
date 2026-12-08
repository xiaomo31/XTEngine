#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "engine/core/math.h"

namespace engine::physics {

// Shared CPU/GPU exact HeightField representation (ENG-C-12: < 1 mm visual/physics agreement).
// Uses the exact same (0,0)-(1,1) cell diagonal triangulation as engine/shaders/terrain_cdlod.vert:
//   Tri 0 (fx >= fz): (0,0) - (1,1) - (1,0)
//   Tri 1 (fx <  fz): (0,0) - (0,1) - (1,1)
struct TerrainHeightFieldData {
    uint32_t resolution = 0u;
    float originX = 0.0f;
    float originZ = 0.0f;
    float worldSizeXZ = 160.0f;
    float minY = -6.0f;
    float maxY = 18.0f;
    std::vector<float> heights;

    bool IsValid() const noexcept {
        return resolution >= 2u &&
               heights.size() >= static_cast<size_t>(resolution) * resolution &&
               worldSizeXZ > 1e-3f;
    }

    float GetMinX() const noexcept { return originX - 0.5f * worldSizeXZ; }
    float GetMaxX() const noexcept { return originX + 0.5f * worldSizeXZ; }
    float GetMinZ() const noexcept { return originZ - 0.5f * worldSizeXZ; }
    float GetMaxZ() const noexcept { return originZ + 0.5f * worldSizeXZ; }
    float GetCellSize() const noexcept {
        return (resolution >= 2u) ? (worldSizeXZ / static_cast<float>(resolution - 1u)) : 1.0f;
    }

    float GetHeightAtGrid(uint32_t ix, uint32_t iz) const noexcept {
        if (!IsValid()) return 0.0f;
        const uint32_t cx = std::min(ix, resolution - 1u);
        const uint32_t cz = std::min(iz, resolution - 1u);
        return heights[static_cast<size_t>(cz) * resolution + cx];
    }

    bool ContainsXZ(float wx, float wz) const noexcept {
        if (!IsValid()) return false;
        return wx >= GetMinX() && wx <= GetMaxX() && wz >= GetMinZ() && wz <= GetMaxZ();
    }

    // Exact barycentric height & exact face normal matching terrain_cdlod.vert 1:1
    bool SampleHeightAndNormal(float wx, float wz, float& outY, Vec3& outNormal) const noexcept {
        if (!IsValid()) return false;
        const uint32_t resM1 = resolution - 1u;
        const float normX = (wx - originX) / worldSizeXZ + 0.5f;
        const float normZ = (wz - originZ) / worldSizeXZ + 0.5f;
        const float gx = std::clamp(normX, 0.0f, 1.0f) * static_cast<float>(resM1);
        const float gz = std::clamp(normZ, 0.0f, 1.0f) * static_cast<float>(resM1);

        const uint32_t ix =
            std::min(static_cast<uint32_t>(std::floor(gx)), resM1 - 1u);
        const uint32_t iz =
            std::min(static_cast<uint32_t>(std::floor(gz)), resM1 - 1u);
        const float fx = std::clamp(gx - static_cast<float>(ix), 0.0f, 1.0f);
        const float fz = std::clamp(gz - static_cast<float>(iz), 0.0f, 1.0f);

        const float h00 = GetHeightAtGrid(ix, iz);
        const float h10 = GetHeightAtGrid(ix + 1u, iz);
        const float h01 = GetHeightAtGrid(ix, iz + 1u);
        const float h11 = GetHeightAtGrid(ix + 1u, iz + 1u);
        const float step = GetCellSize();

        if (fx >= fz) {
            outY = h00 + fx * (h10 - h00) + fz * (h11 - h10);
            const Vec3 n{-(h10 - h00), step, -(h11 - h10)};
            outNormal = Normalize(n);
        } else {
            outY = h00 + fz * (h01 - h00) + fx * (h11 - h01);
            const Vec3 n{-(h11 - h01), step, -(h01 - h00)};
            outNormal = Normalize(n);
        }
        return true;
    }

    // Returns the 2 exact upward-facing (+Y) world-space triangles of cell (ix, iz)
    void GetCellTriangleVerts(uint32_t ix, uint32_t iz, Vec3 tri0[3], Vec3& n0, Vec3 tri1[3],
                              Vec3& n1) const noexcept {
        const float step = GetCellSize();
        const float x0 = GetMinX() + static_cast<float>(ix) * step;
        const float x1 = x0 + step;
        const float z0 = GetMinZ() + static_cast<float>(iz) * step;
        const float z1 = z0 + step;

        const Vec3 v00{x0, GetHeightAtGrid(ix, iz), z0};
        const Vec3 v10{x1, GetHeightAtGrid(ix + 1u, iz), z0};
        const Vec3 v01{x0, GetHeightAtGrid(ix, iz + 1u), z1};
        const Vec3 v11{x1, GetHeightAtGrid(ix + 1u, iz + 1u), z1};

        // Tri 0: (v00, v11, v10) -> (v11 - v00) x (v10 - v00) has +Y component
        tri0[0] = v00;
        tri0[1] = v11;
        tri0[2] = v10;
        n0 = Normalize(Cross(v11 - v00, v10 - v00));
        if (n0.y < 0.0f) n0 = -n0;

        // Tri 1: (v00, v01, v11) -> (v01 - v00) x (v11 - v00) has +Y component
        tri1[0] = v00;
        tri1[1] = v01;
        tri1[2] = v11;
        n1 = Normalize(Cross(v01 - v00, v11 - v00));
        if (n1.y < 0.0f) n1 = -n1;
    }

    void RecomputeMinMax() noexcept {
        if (heights.empty()) {
            minY = 0.0f;
            maxY = 0.0f;
            return;
        }
        float lo = heights[0];
        float hi = heights[0];
        for (float h : heights) {
            if (h < lo) lo = h;
            if (h > hi) hi = h;
        }
        minY = lo;
        maxY = hi;
    }
};

}  // namespace engine::physics
