#pragma once

#include <cstdint>
#include <vector>

#include "engine/core/math.h"
#include "engine/physics/physics_world.h"

namespace engine::ai {

struct NavBuildConfig {
    float minX = -32.0f;
    float maxX = 24.0f;
    float minZ = -24.0f;
    float maxZ = 24.0f;
    float cellSize = 0.55f;
    float maxSlopeAngleDeg = 42.0f;
    float waterLevel = -0.35f;
    float minWaterClearance = 0.25f;
    float agentRadius = 0.36f;
    float agentHeight = 1.65f;
    float maxStepHeight = 0.48f;
    float probeTopY = 28.0f;
    float probeBottomY = -8.0f;
};

struct NavCell {
    uint8_t walkable = 0u;
    uint8_t neighborMask = 0u;  // 8-direction bitmask matching kDirDx/kDirDz
    float heightY = 0.0f;
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

struct NavMeshStats {
    uint32_t gridW = 0u;
    uint32_t gridH = 0u;
    uint32_t walkableCells = 0u;
    uint32_t connectedEdges = 0u;
    float lastBakeMs = 0.0f;
};

struct RvoAgentState {
    Vec3 position{};
    Vec3 velocity{};
    Vec3 preferredVelocity{};
    float radius = 0.38f;
    float maxSpeed = 3.6f;
};

// Q-13: Abstract Navigation World contract allowing future drop-in backends (e.g. Recast/Detour)
// while keeping XTEngine's zero-dependency deterministic grid-connected NavMesh as the default.
class INavWorld {
public:
    virtual ~INavWorld() = default;

    virtual void BakeFromPhysics(const physics::PhysicsWorld& physics,
                                 const NavBuildConfig& cfg) = 0;
    virtual bool IsBaked() const noexcept = 0;
    virtual bool FindPath(const Vec3& start, const Vec3& goal,
                          std::vector<Vec3>& outWaypoints) const = 0;
    virtual bool SampleWalkablePoint(const Vec3& worldPos, float searchRadius,
                                     Vec3& outPoint, Vec3* outNormal = nullptr) const = 0;
    virtual NavMeshStats GetStats() const noexcept = 0;
};

// E11: Lightweight zero-dependency NavMesh baked directly from PhysicsWorld static geometry &
// E10 exact HeightField, with deterministic A*, line-of-sight Funnel string-pulling, and RVO.
class NavWorld final : public INavWorld {
public:
    void Clear();

    void BakeFromPhysics(const physics::PhysicsWorld& physics,
                         const NavBuildConfig& cfg) override;

    bool IsBaked() const noexcept override { return stats_.walkableCells > 0u; }

    // ENG-C-13: Deterministic A* + Funnel string-pulling strictly filtered by slope & waterLevel.
    // Returns false gracefully when start/goal is unreachable or submerged.
    bool FindPath(const Vec3& start, const Vec3& goal,
                  std::vector<Vec3>& outWaypoints) const override;

    bool SampleWalkablePoint(const Vec3& worldPos, float searchRadius, Vec3& outPoint,
                             Vec3* outNormal = nullptr) const override;

    // Verifies straight chord between two grid cells stays strictly on walkable terrain
    bool HasWalkableLineOfSight(int32_t ax, int32_t az, int32_t bx, int32_t bz) const noexcept;

    // Reciprocal Velocity Obstacle (RVO) pairwise local collision avoidance steering in XZ
    static Vec3 ComputeRvoVelocity(uint32_t selfIdx, const std::vector<RvoAgentState>& agents,
                                   float timeHorizonSec = 1.6f) noexcept;

    const NavBuildConfig& GetConfig() const noexcept { return cfg_; }
    const std::vector<NavCell>& GetCells() const noexcept { return cells_; }
    uint32_t GetGridWidth() const noexcept { return stats_.gridW; }
    uint32_t GetGridHeight() const noexcept { return stats_.gridH; }
    Vec3 CellToWorld(int32_t ix, int32_t iz) const noexcept;
    bool WorldToCell(float wx, float wz, int32_t& outIx, int32_t& outIz) const noexcept;
    NavMeshStats GetStats() const noexcept override { return stats_; }

private:
    bool IsCellWalkable(int32_t ix, int32_t iz) const noexcept;
    bool FindNearestWalkableCell(const Vec3& worldPos, float searchRadius, int32_t& outIx,
                                 int32_t& outIz) const noexcept;

    NavBuildConfig cfg_{};
    NavMeshStats stats_{};
    std::vector<NavCell> cells_;
};

}  // namespace engine::ai
