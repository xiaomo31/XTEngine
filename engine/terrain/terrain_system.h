#pragma once

#include <cstdint>
#include <vector>

#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/physics/physics_world.h"
#include "engine/physics/terrain_heightfield.h"
#include "engine/renderer/passes/eco_prop_pass.h"
#include "engine/renderer/passes/terrain_foliage_pass.h"

namespace renderer {
class SceneRenderer;
}

namespace engine::terrain {

struct TerrainSystemStats {
    bool active = false;
    uint32_t resolution = 0u;
    uint32_t regenerationCount = 0u;
    float worldSizeXZ = 0.0f;
    float minY = 0.0f;
    float maxY = 0.0f;
    // E14: Island ecology distribution counts (shared 1:1 with PhysicsWorld & NavWorld)
    uint32_t ecoPropCount = 0u;
    uint32_t palmCount = 0u;
    uint32_t pineCount = 0u;
    uint32_t rockCount = 0u;
};

struct EcoPropPlacement {
    Vec3 position{0.0f, 0.0f, 0.0f};
    float yawRad = 0.0f;
    float scale = 1.0f;
    renderer::passes::EcoPropKind kind = renderer::passes::EcoPropKind::PalmTree;
    float windPhase = 0.0f;
    float boundRadius = 2.8f;
    float colliderRadius = 0.34f;
    float colliderHeight = 3.2f;
};

// E10 / M25: Procedural Island Archipelago Generator & Shared CPU/GPU HeightField Sync.
// Produces a single authoritative R32Float TerrainHeightFieldData shared 1:1 between
// PhysicsWorld (ColliderShape::HeightField) and SceneRenderer (TerrainFoliagePass)
// to guarantee < 1 mm visual/physics agreement (ENG-C-12) with zero frame WaitIdle.
class TerrainSystem {
public:
    static physics::TerrainHeightFieldData GenerateHarborArchipelago(
        uint32_t seed, uint32_t resolution = 257u, float worldSizeXZ = 160.0f,
        float heightScale = 14.0f, float originX = 0.0f, float originZ = 0.0f,
        float waterLevel = -0.35f);

    // E14: Deterministic island ecology generator (Palms, Coastal Pines, Basalt Boulders)
    static std::vector<EcoPropPlacement> GenerateIslandEcology(
        const physics::TerrainHeightFieldData& heightField, uint32_t seed,
        float waterLevel = -0.35f);

    void Reset(physics::PhysicsWorld* physics = nullptr);

    void SyncWorld(ecs::World& world, physics::PhysicsWorld* physics,
                   renderer::SceneRenderer* renderer);

    bool HasActiveHeightField() const noexcept { return cachedHeightField_.IsValid(); }
    const physics::TerrainHeightFieldData& GetHeightField() const noexcept {
        return cachedHeightField_;
    }
    const std::vector<EcoPropPlacement>& GetEcoProps() const noexcept { return cachedEcoProps_; }
    const TerrainSystemStats& GetStats() const noexcept { return stats_; }

private:
    ecs::EntityId activeEntity_ = ecs::kInvalidEntity;
    uint32_t lastSeed_ = 0u;
    uint32_t lastRes_ = 0u;
    float lastWorldSize_ = 0.0f;
    float lastHeightScale_ = 0.0f;
    float lastOriginX_ = 0.0f;
    float lastOriginZ_ = 0.0f;
    bool lastColliderEnabled_ = false;
    bool hasUploadedToRenderer_ = false;

    physics::TerrainHeightFieldData cachedHeightField_{};
    std::vector<EcoPropPlacement> cachedEcoProps_;
    TerrainSystemStats stats_{};
};

}  // namespace engine::terrain
