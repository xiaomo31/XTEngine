#pragma once

#include <cstdint>
#include <string>

#include "engine/core/math.h"
#include "engine/ecs/entity.h"

namespace engine::ecs {

struct TagComponent {
    std::string name = "Entity";
};

struct TransformComponent {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 scale{1.0f, 1.0f, 1.0f};

    Mat4 localMatrix = Mat4::Identity();
    Mat4 worldMatrix = Mat4::Identity();
    Mat4 prevWorldMatrix = Mat4::Identity();
    bool dirty = true;
    bool hasPrevSnapshot = false;

    void SetPosition(const Vec3& p) noexcept {
        position = p;
        dirty = true;
    }
    void SetRotation(const Quat& r) noexcept {
        rotation = r;
        dirty = true;
    }
    void SetScale(const Vec3& s) noexcept {
        scale = s;
        dirty = true;
    }
    void SetUniformScale(float s) noexcept {
        scale = {s, s, s};
        dirty = true;
    }
    void MarkDirty() noexcept { dirty = true; }
    void SnapshotPrevious() noexcept {
        prevWorldMatrix = worldMatrix;
        hasPrevSnapshot = true;
    }
};

struct HierarchyComponent {
    EntityId parent = kInvalidEntity;
    EntityId firstChild = kInvalidEntity;
    EntityId nextSibling = kInvalidEntity;
    EntityId prevSibling = kInvalidEntity;
    uint32_t depth = 0u;
};

// Built-in dynamic primitive catalog IDs synced with SceneRenderer dynamic entity pool
enum class PrimitiveMesh : uint32_t {
    Cube = 0u,
    Sphere = 1u,
    Cylinder = 2u,
    Plane = 3u,
    Count = 4u,
};

struct MeshRendererComponent {
    uint32_t meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
    uint32_t materialSlot = 0u;
    float color[4] = {0.85f, 0.88f, 0.92f, 1.0f};
    float localBoundingRadius = 1.0f;
    bool visible = true;
    bool dirty = true;
    // E2: Optional VFS mesh asset path (e.g. "assets://assets/models/pbr_showcase.glb").
    // While streaming asynchronously, RenderSceneBridge displays placeholderMeshId seamlessly.
    std::string meshAssetPath;
    uint32_t placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
};

struct LightComponent {
    enum class Kind : uint32_t { Point = 0u, Spot = 1u };
    Kind kind = Kind::Point;
    float color[3] = {1.0f, 0.92f, 0.78f};
    float intensity = 10.0f;
    float range = 16.0f;
    float innerConeDeg = 22.0f;
    float outerConeDeg = 38.0f;
    bool enabled = true;
};

struct CameraComponent {
    float fovYDeg = 60.0f;
    float nearZ = 0.15f;
    float farZ = 280.0f;
    float yawRad = 0.0f;
    float pitchRad = -0.22f;
    bool primary = true;
};

struct AtmosphereComponent {
    bool enabled = true;
    bool cloudsEnabled = true;
    float sunAzimuthDeg = 180.0f;
    float sunElevationDeg = 6.0f;
    float cloudCoverage = 0.56f;
    float cloudDensity = 1.20f;
    float cloudWindSpeed = 0.75f;
    bool timeOfDayCycle = false;
    float timeOfDaySpeed = 4.0f;
    bool dirty = true;
};

struct OceanComponent {
    bool enabled = true;
    float waterLevel = -0.35f;
    float windSpeed = 14.5f;
    float choppiness = 1.35f;
    float waveAmplitude = 1.20f;
    float turbidity = 1.05f;
    bool dirty = true;
};

}  // namespace engine::ecs
