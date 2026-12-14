#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/assets/asset_manager.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/vfx/particle_system.h"

namespace engine::ecs {

struct BridgeSyncStats {
    uint32_t activeMeshInstances = 0;
    uint32_t activeLights = 0;
    uint32_t upsertsThisFrame = 0;
    uint32_t removalsThisFrame = 0;
    uint32_t poolCapacity = 0;
    uint32_t droppedDueToCapacity = 0;
    // E2: Streamed mesh asset resolution telemetry
    uint32_t streamedReadyInstances = 0;
    uint32_t streamedPlaceholderInstances = 0;
    // E9: GPU Compute particle telemetry
    uint32_t activeParticleEmitters = 0;
    uint32_t particleSpawnsThisFrame = 0;
    // E14: Interactive water wake & projected decal telemetry
    uint32_t activeWakeSources = 0;
    uint32_t activeDecals = 0;
};

// E1/E2: Zero-WaitIdle incremental ECS World -> SceneRenderer bridge (ENG-C-01 / ENG-C-02 / ENG-C-06).
// Maps generational EntityIds to stable dynamic instance slots, recycles slots on despawn,
// interpolates prevWorldMatrix -> worldMatrix by FixedClock alpha, resolves async streamed glTF
// meshes with seamless placeholder->ready switching & ref-count tracking, and syncs lights/env.
class RenderSceneBridge {
public:
    RenderSceneBridge() = default;
    ~RenderSceneBridge() = default;

    // Resets slot table (optionally clearing occupied slots on renderer and releasing asset refs)
    void Reset(renderer::SceneRenderer* renderer = nullptr,
               assets::AssetManager* assetManager = nullptr);

    // Synchronizes ECS World entities, transforms, streamed meshes, lights, atmosphere, ocean & particles.
    // Performs zero device WaitIdle and skips redundant GPU uploads for static entities.
    BridgeSyncStats Sync(World& world, float interpAlpha, renderer::SceneRenderer& renderer,
                         bool syncPrimaryCamera = false,
                         assets::AssetManager* assetManager = nullptr,
                         vfx::ParticleSystem* particleSystem = nullptr,
                         float dtSeconds = 1.0f / 60.0f);

    // Look up the assigned GPU instance slot for a living entity (returns UINT32_MAX if none)
    uint32_t FindSlot(EntityId e) const noexcept;
    // E3: O(1) reverse lookup from GPU Visibility Buffer instance slot -> generational EntityId
    EntityId FindEntityBySlot(uint32_t slot) const noexcept;
    uint32_t GetTrackedEntityCount() const noexcept {
        return static_cast<uint32_t>(entityToSlot_.size());
    }

private:
    struct CachedSlotState {
        renderer::DynamicInstanceDesc desc{};
        bool valid = false;
    };

    struct BoundMeshAsset {
        std::string vfsPath;
        assets::AssetHandle<assets::MeshAsset> handle{};
    };

    static bool NearlyEqualDesc(const renderer::DynamicInstanceDesc& a,
                                const renderer::DynamicInstanceDesc& b) noexcept;

    std::unordered_map<EntityId, uint32_t, EntityIdHash> entityToSlot_;
    std::vector<EntityId> slotToEntity_;
    std::unordered_map<EntityId, BoundMeshAsset, EntityIdHash> entityAssets_;
    std::vector<uint32_t> freeSlots_;
    std::vector<CachedSlotState> slotCache_;
    uint32_t nextFreshSlot_ = 0u;
    bool hadLightsLastFrame_ = false;
    std::vector<renderer::passes::ClusterLightGpu> scratchClusterLights_;
    std::vector<renderer::PointLightGpu> scratchPointLights_;
    std::vector<renderer::passes::ParticleEmitterInput> scratchParticles_;
    std::vector<renderer::passes::WaterWakeSourceGpu> scratchWakeSources_;
    std::vector<renderer::passes::DecalInstanceGpu> scratchDecals_;
    std::vector<EntityId> scratchExpiredDecals_;
};

}  // namespace engine::ecs
