#include "engine/streaming/world_partition.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "engine/ecs/components.h"

namespace engine::streaming {

WorldPartitionSystem::~WorldPartitionSystem() { Shutdown(); }

uint64_t WorldPartitionSystem::PackCellKey(int32_t x, int32_t z) noexcept {
    return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32u) |
           static_cast<uint64_t>(static_cast<uint32_t>(z));
}

void WorldPartitionSystem::Configure(const WorldPartitionConfig& cfg) {
    config_ = cfg;
    config_.cellSize = std::max(8.0f, config_.cellSize);
    config_.loadRadius = std::max(4.0f, config_.loadRadius);
    config_.unloadRadius = std::max(config_.loadRadius + 8.0f, config_.unloadRadius);
    config_.hlodRadius = std::max(config_.unloadRadius + 16.0f, config_.hlodRadius);
    config_.frameBudgetMs = std::clamp(config_.frameBudgetMs, 0.25f, 16.0f);
    config_.maxActivationsPerFrame = std::max(1u, config_.maxActivationsPerFrame);
    config_.maxDeactivationsPerFrame = std::max(1u, config_.maxDeactivationsPerFrame);

    for (auto& [_, cell] : cells_) {
        cell.worldCenter = ComputeCellCenter(cell.desc);
    }
}

Vec3 WorldPartitionSystem::ComputeCellCenter(const WorldPartitionCellDesc& desc) const noexcept {
    const float sz = (desc.cellSize > 0.0f) ? desc.cellSize : config_.cellSize;
    return {static_cast<float>(desc.cellX) * sz + desc.centerOffset.x, desc.centerOffset.y,
            static_cast<float>(desc.cellZ) * sz + desc.centerOffset.z};
}

void WorldPartitionSystem::RegisterCell(const WorldPartitionCellDesc& desc) {
    const uint64_t key = PackCellKey(desc.cellX, desc.cellZ);
    auto& cell = cells_[key];
    cell.desc = desc;
    if (cell.desc.cellName.empty()) {
        cell.desc.cellName =
            "Cell_" + std::to_string(desc.cellX) + "_" + std::to_string(desc.cellZ);
    }
    cell.worldCenter = ComputeCellCenter(cell.desc);
    stats_.totalCells = static_cast<uint32_t>(cells_.size());
}

bool WorldPartitionSystem::UnregisterCell(int32_t cellX, int32_t cellZ, ecs::World* world) {
    const uint64_t key = PackCellKey(cellX, cellZ);
    auto it = cells_.find(key);
    if (it == cells_.end()) return false;
    if (world) {
        DestroyDetailEntities(it->second, *world);
        DestroyHlodProxy(it->second, *world);
    } else {
        if (it->second.hlodEntity.IsValid()) {
            managedEntityIds_.erase(it->second.hlodEntity.Pack());
        }
        for (ecs::EntityId e : it->second.detailEntities) {
            managedEntityIds_.erase(e.Pack());
        }
    }
    cells_.erase(it);
    stats_.totalCells = static_cast<uint32_t>(cells_.size());
    return true;
}

void WorldPartitionSystem::ClearCells(ecs::World* world) {
    ResetRuntimeEntities(world);
    cells_.clear();
    managedEntityIds_.clear();
    stats_ = {};
}

void WorldPartitionSystem::WaitForPendingParses() {
    if (lastJobs_ && lastJobs_->IsInitialized()) {
        lastJobs_->Wait(parseJobsCounter_);
    }
}

void WorldPartitionSystem::ResetRuntimeEntities(ecs::World* world) {
    WaitForPendingParses();
    for (auto& [_, cell] : cells_) {
        if (world) {
            DestroyDetailEntities(cell, *world);
            DestroyHlodProxy(cell, *world);
        } else {
            cell.detailEntities.clear();
            cell.hlodEntity = ecs::kInvalidEntity;
        }
        cell.pendingParse.reset();
        cell.state = CellState::Unloaded;
        cell.lastDistance = 0.0f;
    }
    managedEntityIds_.clear();
    gcDelayFrames_ = 0u;
    stats_.loadedCells = 0u;
    stats_.streamingInCells = 0u;
    stats_.hlodProxyCells = 0u;
    stats_.unloadedCells = static_cast<uint32_t>(cells_.size());
    stats_.activeDetailEntities = 0u;
    stats_.activeHlodEntities = 0u;
}

void WorldPartitionSystem::Shutdown() {
    WaitForPendingParses();
    cells_.clear();
    managedEntityIds_.clear();
    lastJobs_ = nullptr;
    gcDelayFrames_ = 0u;
}

void WorldPartitionSystem::SpawnHlodProxy(CellRuntime& cell, ecs::World& world) {
    if (!cell.desc.enableHlodProxy) return;
    if (cell.hlodEntity.IsValid() && world.IsAlive(cell.hlodEntity)) return;

    const ecs::EntityId e = world.CreateEntity("WP_HLOD_" + cell.desc.cellName);
    auto& tr = world.Emplace<ecs::TransformComponent>(e);
    tr.SetPosition({cell.worldCenter.x, cell.worldCenter.y + cell.desc.hlodScale.y * 0.5f,
                    cell.worldCenter.z});
    tr.SetScale(cell.desc.hlodScale);

    auto& mr = world.Emplace<ecs::MeshRendererComponent>(e);
    mr.meshId = cell.desc.hlodPrimitiveMeshId;
    mr.placeholderMeshId = cell.desc.hlodPrimitiveMeshId;
    mr.meshAssetPath = cell.desc.hlodMeshVfsPath;
    mr.materialSlot = cell.desc.hlodMaterialSlot;
    mr.color[0] = cell.desc.hlodColor[0];
    mr.color[1] = cell.desc.hlodColor[1];
    mr.color[2] = cell.desc.hlodColor[2];
    mr.color[3] = cell.desc.hlodColor[3];
    mr.localBoundingRadius =
        std::max({cell.desc.hlodScale.x, cell.desc.hlodScale.y, cell.desc.hlodScale.z}) * 0.75f;
    mr.visible = true;

    cell.hlodEntity = e;
    managedEntityIds_.insert(e.Pack());
}

void WorldPartitionSystem::DestroyHlodProxy(CellRuntime& cell, ecs::World& world) {
    if (cell.hlodEntity.IsValid()) {
        managedEntityIds_.erase(cell.hlodEntity.Pack());
        if (world.IsAlive(cell.hlodEntity)) {
            world.DestroyEntity(cell.hlodEntity);
        }
        cell.hlodEntity = ecs::kInvalidEntity;
    }
}

void WorldPartitionSystem::DestroyDetailEntities(CellRuntime& cell, ecs::World& world) {
    for (ecs::EntityId e : cell.detailEntities) {
        managedEntityIds_.erase(e.Pack());
    }
    for (ecs::EntityId e : cell.detailEntities) {
        if (e.IsValid() && world.IsAlive(e)) {
            world.DestroyEntity(e);
        }
    }
    cell.detailEntities.clear();
}

void WorldPartitionSystem::BeginAsyncStreamIn(CellRuntime& cell, const Vfs& vfs, JobSystem& jobs) {
    auto slot = std::make_shared<AsyncParseSlot>();
    cell.pendingParse = slot;
    cell.state = CellState::StreamingIn;

    if (cell.desc.prefabVfsPath.empty()) {
        slot->prefab = cell.desc.inlinePrefab;
        slot->ok = slot->prefab.IsValid();
        if (!slot->ok) {
            slot->error = "Cell has neither prefabVfsPath nor valid inlinePrefab";
        }
        slot->finished.store(true, std::memory_order_release);
        return;
    }

    const std::string prefabPath = cell.desc.prefabVfsPath;
    const assets::PrefabAsset fallback = cell.desc.inlinePrefab;
    const Vfs* vfsPtr = &vfs;

    auto work = [slot, vfsPtr, prefabPath, fallback]() {
        std::string err;
        if (assets::LoadPrefabFromVfs(*vfsPtr, prefabPath, slot->prefab, &err) &&
            slot->prefab.IsValid()) {
            slot->ok = true;
        } else if (fallback.IsValid()) {
            slot->prefab = fallback;
            slot->ok = true;
        } else {
            slot->ok = false;
            slot->error = err.empty() ? ("Failed loading prefab: " + prefabPath) : err;
        }
        slot->finished.store(true, std::memory_order_release);
    };

    lastJobs_ = &jobs;
    if (jobs.IsInitialized()) {
        jobs.Submit(std::move(work), &parseJobsCounter_);
    } else {
        work();
    }
}

void WorldPartitionSystem::Update(ecs::World& world, const Vfs& vfs, JobSystem& jobs,
                                  const Vec3& focusPos, assets::AssetManager* assets,
                                  renderer::SceneRenderer* renderer) {
    const auto tStart = std::chrono::steady_clock::now();
    auto elapsedMs = [&tStart]() {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tStart)
            .count();
    };

    // Delayed zero-WaitIdle GC pass so RenderSceneBridge has already released destroyed mesh refs
    if (gcDelayFrames_ > 0u) {
        --gcDelayFrames_;
        if (gcDelayFrames_ == 0u && assets) {
            (void)assets->CollectUnused(renderer);
        }
    }

    if (cells_.empty()) {
        RefreshStats(focusPos, elapsedMs());
        return;
    }

    // Build distance-sorted traversal order (closest cells activate first)
    std::vector<CellRuntime*> ordered;
    ordered.reserve(cells_.size());
    for (auto& [_, cell] : cells_) {
        const float dx = focusPos.x - cell.worldCenter.x;
        const float dz = focusPos.z - cell.worldCenter.z;
        cell.lastDistance = std::sqrt(dx * dx + dz * dz);
        ordered.push_back(&cell);
    }
    std::sort(ordered.begin(), ordered.end(), [](const CellRuntime* a, const CellRuntime* b) {
        return a->lastDistance < b->lastDistance;
    });

    uint32_t activationsThisFrame = 0u;
    uint32_t deactivationsThisFrame = 0u;
    bool worldMutated = false;

    for (CellRuntime* cellPtr : ordered) {
        CellRuntime& cell = *cellPtr;
        const float loadR =
            (cell.desc.loadRadiusOverride > 0.0f) ? cell.desc.loadRadiusOverride : config_.loadRadius;
        const float unloadR = std::max(loadR + 8.0f, (cell.desc.unloadRadiusOverride > 0.0f)
                                                         ? cell.desc.unloadRadiusOverride
                                                         : config_.unloadRadius);
        const float hlodR = std::max(config_.hlodRadius, unloadR + 16.0f);
        const float hlodUnloadR = hlodR + (unloadR - loadR);
        const float dist = cell.lastDistance;

        const bool budgetAvailable = (elapsedMs() < static_cast<double>(config_.frameBudgetMs));

        switch (cell.state) {
            case CellState::Unloaded: {
                if (dist <= loadR) {
                    if (cell.desc.enableHlodProxy) {
                        SpawnHlodProxy(cell, world);
                        worldMutated = true;
                    }
                    BeginAsyncStreamIn(cell, vfs, jobs);
                } else if (cell.desc.enableHlodProxy && dist <= hlodR && budgetAvailable) {
                    SpawnHlodProxy(cell, world);
                    cell.state = CellState::HlodProxy;
                    worldMutated = true;
                }
                break;
            }
            case CellState::HlodProxy: {
                if (dist <= loadR) {
                    BeginAsyncStreamIn(cell, vfs, jobs);
                } else if (dist > hlodUnloadR) {
                    DestroyHlodProxy(cell, world);
                    cell.state = CellState::Unloaded;
                    worldMutated = true;
                }
                break;
            }
            case CellState::StreamingIn: {
                if (!cell.pendingParse) {
                    cell.state = cell.hlodEntity.IsValid() ? CellState::HlodProxy : CellState::Unloaded;
                    break;
                }
                if (!cell.pendingParse->finished.load(std::memory_order_acquire)) {
                    break;  // Still decoding on worker thread (non-blocking!)
                }
                // Check if player already left unloadRadius before activating
                if (dist > unloadR) {
                    cell.pendingParse.reset();
                    if (cell.desc.enableHlodProxy && dist <= hlodR) {
                        SpawnHlodProxy(cell, world);
                        cell.state = CellState::HlodProxy;
                    } else {
                        DestroyHlodProxy(cell, world);
                        cell.state = CellState::Unloaded;
                    }
                    worldMutated = true;
                    break;
                }
                // Respect strict < 1.5ms frame budget & maxActivationsPerFrame
                if (activationsThisFrame >= config_.maxActivationsPerFrame ||
                    (activationsThisFrame > 0u && !budgetAvailable)) {
                    break;
                }
                auto slot = std::move(cell.pendingParse);
                if (slot->ok && slot->prefab.IsValid()) {
                    std::vector<ecs::EntityId> spawned;
                    const ecs::EntityId root = assets::InstantiatePrefab(
                        world, slot->prefab, cell.desc.prefabVfsPath, cell.worldCenter, {},
                        &spawned);
                    if (root != ecs::kInvalidEntity && !spawned.empty()) {
                        cell.detailEntities = std::move(spawned);
                        for (ecs::EntityId e : cell.detailEntities) {
                            managedEntityIds_.insert(e.Pack());
                        }
                        DestroyHlodProxy(cell, world);
                        cell.state = CellState::Loaded;
                        ++stats_.totalCellLoads;
                        ++activationsThisFrame;
                        worldMutated = true;
                    } else {
                        ++stats_.totalAsyncParseFailures;
                        cell.state =
                            cell.hlodEntity.IsValid() ? CellState::HlodProxy : CellState::Unloaded;
                    }
                } else {
                    ++stats_.totalAsyncParseFailures;
                    cell.state =
                        cell.hlodEntity.IsValid() ? CellState::HlodProxy : CellState::Unloaded;
                }
                break;
            }
            case CellState::Loaded: {
                // Strict hysteresis: stay Loaded as long as dist <= unloadR (zero boundary thrash!)
                if (dist > unloadR) {
                    if (deactivationsThisFrame >= config_.maxDeactivationsPerFrame ||
                        (deactivationsThisFrame > 0u && !budgetAvailable)) {
                        break;
                    }
                    DestroyDetailEntities(cell, world);
                    ++stats_.totalCellUnloads;
                    ++deactivationsThisFrame;
                    worldMutated = true;
                    if (cell.desc.enableHlodProxy && dist <= hlodR) {
                        SpawnHlodProxy(cell, world);
                        cell.state = CellState::HlodProxy;
                    } else {
                        cell.state = CellState::Unloaded;
                    }
                    if (assets) {
                        gcDelayFrames_ = 2u;
                    }
                }
                break;
            }
        }
    }

    if (worldMutated) {
        (void)world.UpdateTransformHierarchy();
    }

    RefreshStats(focusPos, elapsedMs());
}

void WorldPartitionSystem::RefreshStats(const Vec3& focusPos, double elapsedMs) {
    stats_.totalCells = static_cast<uint32_t>(cells_.size());
    stats_.loadedCells = 0u;
    stats_.streamingInCells = 0u;
    stats_.hlodProxyCells = 0u;
    stats_.unloadedCells = 0u;
    stats_.activeDetailEntities = 0u;
    stats_.activeHlodEntities = 0u;

    for (const auto& [_, cell] : cells_) {
        switch (cell.state) {
            case CellState::Unloaded: ++stats_.unloadedCells; break;
            case CellState::HlodProxy: ++stats_.hlodProxyCells; break;
            case CellState::StreamingIn: ++stats_.streamingInCells; break;
            case CellState::Loaded: ++stats_.loadedCells; break;
        }
        stats_.activeDetailEntities += static_cast<uint32_t>(cell.detailEntities.size());
        if (cell.hlodEntity.IsValid()) {
            ++stats_.activeHlodEntities;
        }
    }
    stats_.lastUpdateMs = elapsedMs;
    if (elapsedMs > stats_.maxUpdateMs) {
        stats_.maxUpdateMs = elapsedMs;
    }
    stats_.focusCellX = static_cast<int32_t>(std::floor((focusPos.x / config_.cellSize) + 0.5f));
    stats_.focusCellZ = static_cast<int32_t>(std::floor((focusPos.z / config_.cellSize) + 0.5f));
}

CellState WorldPartitionSystem::GetCellState(int32_t cellX, int32_t cellZ) const noexcept {
    auto it = cells_.find(PackCellKey(cellX, cellZ));
    return (it != cells_.end()) ? it->second.state : CellState::Unloaded;
}

std::vector<WorldPartitionCellDebugInfo> WorldPartitionSystem::GetCellsDebugInfo() const {
    std::vector<WorldPartitionCellDebugInfo> out;
    out.reserve(cells_.size());
    for (const auto& [_, cell] : cells_) {
        WorldPartitionCellDebugInfo d{};
        d.cellX = cell.desc.cellX;
        d.cellZ = cell.desc.cellZ;
        d.cellName = cell.desc.cellName;
        d.worldCenter = cell.worldCenter;
        d.state = cell.state;
        d.lastDistance = cell.lastDistance;
        d.detailEntityCount = static_cast<uint32_t>(cell.detailEntities.size());
        d.hasHlodProxy = cell.hlodEntity.IsValid();
        out.push_back(std::move(d));
    }
    std::sort(out.begin(), out.end(),
              [](const WorldPartitionCellDebugInfo& a, const WorldPartitionCellDebugInfo& b) {
                  if (a.cellX != b.cellX) return a.cellX < b.cellX;
                  return a.cellZ < b.cellZ;
              });
    return out;
}

}  // namespace engine::streaming
