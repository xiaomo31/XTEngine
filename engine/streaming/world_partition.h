#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/assets/asset_manager.h"
#include "engine/assets/prefab.h"
#include "engine/core/job_system.h"
#include "engine/core/math.h"
#include "engine/core/vfs.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/renderer/scene_renderer.h"

namespace engine::streaming {

enum class CellState : uint8_t {
    Unloaded = 0,
    HlodProxy = 1,    // Lightweight distant landmark entity active
    StreamingIn = 2,  // Background JobSystem loading/parsing prefab manifest from VFS
    Loaded = 3,       // Full high-detail prefab entities active (HLOD proxy despawned)
};

inline const char* CellStateName(CellState s) noexcept {
    switch (s) {
        case CellState::Unloaded: return "UNLOADED";
        case CellState::HlodProxy: return "HLOD";
        case CellState::StreamingIn: return "STREAMING";
        case CellState::Loaded: return "LOADED";
    }
    return "UNKNOWN";
}

struct WorldPartitionConfig {
    float cellSize = 64.0f;
    float loadRadius = 84.0f;    // Stream full detail when XZ distance <= loadRadius
    float unloadRadius = 108.0f; // Hysteresis unload threshold (strictly > loadRadius)
    float hlodRadius = 280.0f;   // Show lightweight HLOD proxy up to hlodRadius
    float frameBudgetMs = 1.5f;  // ENG-C-17: <= 1.5ms/frame main-thread activation budget
    uint32_t maxActivationsPerFrame = 2u;
    uint32_t maxDeactivationsPerFrame = 2u;
};

struct WorldPartitionCellDesc {
    int32_t cellX = 0;
    int32_t cellZ = 0;
    float cellSize = 0.0f;  // <= 0 uses WorldPartitionConfig::cellSize
    std::string cellName;
    Vec3 centerOffset = {0.0f, 0.0f, 0.0f};
    // High-detail prefab manifest loaded asynchronously via VFS + JobSystem
    std::string prefabVfsPath;
    // Optional inline fallback prefab when prefabVfsPath is empty
    assets::PrefabAsset inlinePrefab{};
    // Far-field HLOD proxy parameters (active when loadRadius < dist <= hlodRadius)
    bool enableHlodProxy = true;
    std::string hlodMeshVfsPath;
    uint32_t hlodPrimitiveMeshId = 2u;  // Default Cylinder/Beacon landmark
    uint32_t hlodMaterialSlot = 1u;
    Vec3 hlodScale = {1.35f, 3.6f, 1.35f};
    float hlodColor[4] = {0.78f, 0.82f, 0.88f, 1.0f};
    // Optional per-cell hysteresis radii overrides (<= 0 uses system config)
    float loadRadiusOverride = 0.0f;
    float unloadRadiusOverride = 0.0f;
};

struct WorldPartitionCellDebugInfo {
    int32_t cellX = 0;
    int32_t cellZ = 0;
    std::string cellName;
    Vec3 worldCenter{};
    CellState state = CellState::Unloaded;
    float lastDistance = 0.0f;
    uint32_t detailEntityCount = 0u;
    bool hasHlodProxy = false;
};

struct WorldPartitionStats {
    uint32_t totalCells = 0u;
    uint32_t loadedCells = 0u;
    uint32_t streamingInCells = 0u;
    uint32_t hlodProxyCells = 0u;
    uint32_t unloadedCells = 0u;
    uint32_t activeDetailEntities = 0u;
    uint32_t activeHlodEntities = 0u;
    uint64_t totalCellLoads = 0u;
    uint64_t totalCellUnloads = 0u;
    uint64_t totalAsyncParseFailures = 0u;
    double lastUpdateMs = 0.0;
    double maxUpdateMs = 0.0;
    int32_t focusCellX = 0;
    int32_t focusCellZ = 0;
};

// E15 (ENG-C-17): Open-world 2D grid World Partition streaming system with hysteresis radii,
// background JobSystem prefab parsing, < 1.5ms/frame budgeted entity instantiation, automatic
// far-field HLOD proxy swapping, and zero-WaitIdle zero-leak asset reclamation.
class WorldPartitionSystem {
public:
    WorldPartitionSystem() = default;
    ~WorldPartitionSystem();

    WorldPartitionSystem(const WorldPartitionSystem&) = delete;
    WorldPartitionSystem& operator=(const WorldPartitionSystem&) = delete;

    void Configure(const WorldPartitionConfig& cfg);
    const WorldPartitionConfig& GetConfig() const noexcept { return config_; }

    // Registers or replaces a 2D grid cell descriptor
    void RegisterCell(const WorldPartitionCellDesc& desc);
    bool UnregisterCell(int32_t cellX, int32_t cellZ, ecs::World* world = nullptr);
    void ClearCells(ecs::World* world = nullptr);

    // Resets runtime spawned entities & cell states back to Unloaded (keeps registered descriptors)
    void ResetRuntimeEntities(ecs::World* world = nullptr);
    void Shutdown();

    // Per-frame non-blocking streaming tick (strictly zero WaitIdle, <= frameBudgetMs)
    void Update(ecs::World& world, const Vfs& vfs, JobSystem& jobs, const Vec3& focusPos,
                assets::AssetManager* assets = nullptr,
                renderer::SceneRenderer* renderer = nullptr);

    // Drains in-flight CPU prefab parse jobs (for deterministic tests; zero GPU WaitIdle)
    void WaitForPendingParses();

    CellState GetCellState(int32_t cellX, int32_t cellZ) const noexcept;
    uint32_t GetCellCount() const noexcept { return static_cast<uint32_t>(cells_.size()); }
    const WorldPartitionStats& GetStats() const noexcept { return stats_; }
    std::vector<WorldPartitionCellDebugInfo> GetCellsDebugInfo() const;

    // Set of all EntityId::Pack() currently owned by WorldPartition (detail + HLOD proxies),
    // passed to World::SerializeSceneJson so SaveGame never duplicates transient streamed cells.
    const std::unordered_set<uint64_t>& GetManagedEntityIds() const noexcept {
        return managedEntityIds_;
    }

private:
    struct AsyncParseSlot {
        std::atomic<bool> finished{false};
        bool ok = false;
        assets::PrefabAsset prefab{};
        std::string error;
    };

    struct CellRuntime {
        WorldPartitionCellDesc desc{};
        Vec3 worldCenter{};
        CellState state = CellState::Unloaded;
        float lastDistance = 0.0f;
        ecs::EntityId hlodEntity = ecs::kInvalidEntity;
        std::vector<ecs::EntityId> detailEntities;
        std::shared_ptr<AsyncParseSlot> pendingParse;
    };

    static uint64_t PackCellKey(int32_t x, int32_t z) noexcept;
    Vec3 ComputeCellCenter(const WorldPartitionCellDesc& desc) const noexcept;
    void SpawnHlodProxy(CellRuntime& cell, ecs::World& world);
    void DestroyHlodProxy(CellRuntime& cell, ecs::World& world);
    void DestroyDetailEntities(CellRuntime& cell, ecs::World& world);
    void BeginAsyncStreamIn(CellRuntime& cell, const Vfs& vfs, JobSystem& jobs);
    void RefreshStats(const Vec3& focusPos, double elapsedMs);

    WorldPartitionConfig config_{};
    std::unordered_map<uint64_t, CellRuntime> cells_;
    std::unordered_set<uint64_t> managedEntityIds_;
    JobSystem* lastJobs_ = nullptr;
    JobSystem::Counter parseJobsCounter_{};
    uint32_t gcDelayFrames_ = 0u;
    WorldPartitionStats stats_{};
};

}  // namespace engine::streaming
