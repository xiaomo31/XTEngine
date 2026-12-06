#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "renderer/scene_renderer.h"

namespace engine::ecs {

struct BridgeSyncStats {
    uint32_t activeMeshInstances = 0;
    uint32_t activeLights = 0;
    uint32_t upsertsThisFrame = 0;
    uint32_t removalsThisFrame = 0;
    uint32_t poolCapacity = 0;
    uint32_t droppedDueToCapacity = 0;
};

// E1: Zero-WaitIdle incremental ECS World -> SceneRenderer bridge (ENG-C-01 / ENG-C-02).
// Maps generational EntityIds to stable dynamic instance slots, recycles slots on despawn,
// interpolates prevWorldMatrix -> worldMatrix by FixedClock alpha, and syncs lights/environment.
class RenderSceneBridge {
public:
    RenderSceneBridge() = default;
    ~RenderSceneBridge() = default;

    // Resets slot table (optionally clearing currently occupied slots on renderer)
    void Reset(renderer::SceneRenderer* renderer = nullptr);

    // Synchronizes ECS World entities, transforms, lights, atmosphere, and ocean to SceneRenderer.
    // Performs zero device WaitIdle and skips redundant GPU uploads for static entities.
    BridgeSyncStats Sync(World& world, float interpAlpha, renderer::SceneRenderer& renderer,
                         bool syncPrimaryCamera = false);

    // Look up the assigned GPU instance slot for a living entity (returns UINT32_MAX if none)
    uint32_t FindSlot(EntityId e) const noexcept;
    uint32_t GetTrackedEntityCount() const noexcept {
        return static_cast<uint32_t>(entityToSlot_.size());
    }

private:
    struct CachedSlotState {
        renderer::DynamicInstanceDesc desc{};
        bool valid = false;
    };

    static bool NearlyEqualDesc(const renderer::DynamicInstanceDesc& a,
                                const renderer::DynamicInstanceDesc& b) noexcept;

    std::unordered_map<EntityId, uint32_t, EntityIdHash> entityToSlot_;
    std::vector<uint32_t> freeSlots_;
    std::vector<CachedSlotState> slotCache_;
    uint32_t nextFreshSlot_ = 0u;
    bool hadLightsLastFrame_ = false;
    std::vector<renderer::passes::ClusterLightGpu> scratchClusterLights_;
    std::vector<renderer::PointLightGpu> scratchPointLights_;
};

}  // namespace engine::ecs
