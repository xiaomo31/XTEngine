#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <typeindex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/sparse_set.h"

namespace engine::ecs {

// E1: Sparse-Set ECS World with generational EntityId, depth-ordered dirty transform propagation,
// and lossless zero-dependency .scene.json serialization (ENG-C-02, ENG-C-03, ENG-C-10).
class World {
public:
    World() = default;
    ~World() = default;

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    EntityId CreateEntity(std::string_view name = "Entity");
    // Destroys entity and its entire child hierarchy, incrementing generations safely
    void DestroyEntity(EntityId e);
    bool IsAlive(EntityId e) const noexcept;

    uint32_t GetAliveEntityCount() const noexcept { return aliveCount_; }
    std::vector<EntityId> GetAliveEntities() const;
    void Clear();

    template <typename T, typename... Args>
    T& Emplace(EntityId e, Args&&... args) {
        return GetOrCreatePool<T>().Emplace(e, std::forward<Args>(args)...);
    }

    template <typename T>
    T* TryGet(EntityId e) noexcept {
        if (!IsAlive(e)) return nullptr;
        auto* pool = TryGetPool<T>();
        return pool ? pool->TryGet(e) : nullptr;
    }

    template <typename T>
    const T* TryGet(EntityId e) const noexcept {
        if (!IsAlive(e)) return nullptr;
        const auto* pool = TryGetPool<T>();
        return pool ? pool->TryGet(e) : nullptr;
    }

    template <typename T>
    bool Has(EntityId e) const noexcept {
        if (!IsAlive(e)) return false;
        const auto* pool = TryGetPool<T>();
        return pool && pool->Contains(e);
    }

    template <typename T>
    void Remove(EntityId e) {
        if (!IsAlive(e)) return;
        if (auto* pool = TryGetPool<T>()) {
            pool->RemoveIfPresent(e);
        }
    }

    template <typename T>
    SparseSet<T>* TryGetPool() noexcept {
        auto it = pools_.find(std::type_index(typeid(T)));
        if (it == pools_.end()) return nullptr;
        return static_cast<SparseSet<T>*>(it->second.get());
    }

    template <typename T>
    const SparseSet<T>* TryGetPool() const noexcept {
        auto it = pools_.find(std::type_index(typeid(T)));
        if (it == pools_.end()) return nullptr;
        return static_cast<const SparseSet<T>*>(it->second.get());
    }

    template <typename T, typename Fn>
    void ForEach(Fn&& fn) {
        auto* pool = TryGetPool<T>();
        if (!pool) return;
        const auto& ents = pool->Entities();
        auto& data = pool->Data();
        for (size_t i = 0; i < ents.size(); ++i) {
            fn(ents[i], data[i]);
        }
    }

    template <typename T1, typename T2, typename Fn>
    void ForEach(Fn&& fn) {
        auto* p1 = TryGetPool<T1>();
        auto* p2 = TryGetPool<T2>();
        if (!p1 || !p2) return;
        if (p1->Size() <= p2->Size()) {
            const auto& ents = p1->Entities();
            auto& d1 = p1->Data();
            for (size_t i = 0; i < ents.size(); ++i) {
                if (T2* c2 = p2->TryGet(ents[i])) {
                    fn(ents[i], d1[i], *c2);
                }
            }
        } else {
            const auto& ents = p2->Entities();
            auto& d2 = p2->Data();
            for (size_t i = 0; i < ents.size(); ++i) {
                if (T1* c1 = p1->TryGet(ents[i])) {
                    fn(ents[i], *c1, d2[i]);
                }
            }
        }
    }

    // Parenting with cycle detection & subtree depth update (ENG-C-03)
    bool SetParent(EntityId child, EntityId newParent);
    EntityId GetParent(EntityId e) const noexcept;
    std::vector<EntityId> GetChildren(EntityId parent) const;

    // Captures worldMatrix -> prevWorldMatrix before fixed-step updates for smooth render interpolation
    void SnapshotPreviousTransforms();

    // Depth-bucketed single-pass topological dirty world-matrix propagation (ENG-C-03)
    uint32_t UpdateTransformHierarchy();

    // Zero-dependency .scene.json serialization & lossless deserialization (ENG-C-10)
    // Optional excludePackedIds skips transient entities (e.g. E15 WorldPartition streamed cells).
    std::string SerializeSceneJson(
        const std::unordered_set<uint64_t>* excludePackedIds = nullptr) const;
    bool DeserializeSceneJson(std::string_view json, std::string* outErr = nullptr);

private:
    template <typename T>
    SparseSet<T>& GetOrCreatePool() {
        const std::type_index key(typeid(T));
        auto it = pools_.find(key);
        if (it == pools_.end()) {
            auto ptr = std::make_unique<SparseSet<T>>();
            auto* raw = ptr.get();
            pools_.emplace(key, std::move(ptr));
            return *raw;
        }
        return *static_cast<SparseSet<T>*>(it->second.get());
    }

    bool IsDescendantOf(EntityId candidate, EntityId potentialAncestor) const noexcept;
    void DetachFromParent(EntityId child);
    void UpdateSubtreeDepth(EntityId root, uint32_t depth);
    void MarkSubtreeDirty(EntityId root);

    struct Slot {
        uint32_t generation = 1u;
        bool alive = false;
    };

    std::vector<Slot> slots_;
    std::vector<uint32_t> freeIndices_;
    uint32_t aliveCount_ = 0u;
    std::unordered_map<std::type_index, std::unique_ptr<ISparseSet>> pools_;

    // Cached topological hierarchy order reused across frames for cache-hot linear transform updates
    struct TopoNode {
        uint32_t denseIdx = 0u;
        uint32_t parentDenseIdx = 0xFFFFFFFFu;
    };
    std::vector<std::vector<TopoNode>> depthBuckets_;
    std::vector<TopoNode> topoNodes_;
    std::vector<uint8_t> updatedMask_;
    bool topoDirty_ = true;
    uint64_t cachedTransformVersion_ = 0u;
    uint64_t cachedHierarchyVersion_ = 0u;
};

}  // namespace engine::ecs
