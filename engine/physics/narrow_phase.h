#pragma once

#include <cstdint>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/physics/terrain_heightfield.h"

namespace engine::physics {

struct Triangle {
    Vec3 a{};
    Vec3 b{};
    Vec3 c{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

struct WorldShape {
    ecs::ColliderShape type = ecs::ColliderShape::Box;
    Vec3 center{};
    Quat rotation = Quat::Identity();
    Mat3 rotMat = Mat3::Identity();
    Vec3 halfExtents{0.5f, 0.5f, 0.5f};  // Box
    float radius = 0.5f;                 // Sphere / Capsule
    float halfHeight = 0.5f;             // Capsule
    const std::vector<Triangle>* triangles = nullptr;  // StaticMesh
    const TerrainHeightFieldData* heightField = nullptr;  // HeightField
};

struct ContactPoint {
    Vec3 point{};
    Vec3 normal{0.0f, 1.0f, 0.0f};  // Always points from body A toward body B
    float penetration = 0.0f;
    // Cached solver impulses (for warm-starting or telemetry)
    float normalImpulse = 0.0f;
    float tangentImpulse1 = 0.0f;
    float tangentImpulse2 = 0.0f;
};

struct ContactManifold {
    static constexpr uint32_t kMaxContacts = 4u;
    uint32_t count = 0u;
    ContactPoint points[kMaxContacts]{};

    void Add(const Vec3& pt, const Vec3& n, float pen) noexcept {
        if (pen <= 0.0f) return;
        if (count < kMaxContacts) {
            points[count++] = {pt, n, pen, 0.0f, 0.0f, 0.0f};
            return;
        }
        // Replace the shallowest contact if the new one is deeper
        uint32_t minIdx = 0u;
        for (uint32_t i = 1u; i < kMaxContacts; ++i) {
            if (points[i].penetration < points[minIdx].penetration) minIdx = i;
        }
        if (pen > points[minIdx].penetration) {
            points[minIdx] = {pt, n, pen, 0.0f, 0.0f, 0.0f};
        }
    }
};

// Computes tight world-space AABB for any WorldShape.
Aabb ComputeWorldAabb(const WorldShape& s) noexcept;

// Generates up to 4 contact points between shapes A and B.
// Contact normal always points from A toward B.
bool CollideShapes(const WorldShape& a, const WorldShape& b, ContactManifold& out) noexcept;

// Exact ray intersection against Sphere, OBB, Capsule, or StaticMesh.
bool RaycastShape(const Vec3& origin, const Vec3& unitDir, float maxDist, const WorldShape& s,
                  float& outDist, Vec3& outNormal) noexcept;

// Utility: closest points on two line segments [p1,q1] and [p2,q2].
void ClosestPointsOnSegments(const Vec3& p1, const Vec3& q1, const Vec3& p2, const Vec3& q2,
                             Vec3& outC1, Vec3& outC2) noexcept;

// Utility: closest point on triangle (a,b,c) to point p.
Vec3 ClosestPointOnTriangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) noexcept;

}  // namespace engine::physics
