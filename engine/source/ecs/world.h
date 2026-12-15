#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <typeindex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ecs/components.h"
#include "ecs/entity.h"
#include "ecs/sparse_set.h"

namespace engine::ecs {

class CommandBuffer;

// Policy applied when an illegal structural modification (CreateEntity, DestroyEntity,
// Emplace inserting a new component/pool, Remove removing a component, Clear, or
// CommandBuffer::Flush) is detected during an active World::ForEach traversal.
enum class StructuralViolationPolicy : uint8_t {
    Throw = 0,           // Record violation and throw std::logic_error (aborts if exceptions disabled)
    RecordAndBreak = 1,  // Record violation and immediately abort the active ForEach loop safely
    Abort = 2,           // Record violation and terminate via std::abort()
};

// E1: Sparse-Set ECS World with generational EntityId, depth-ordered dirty transform propagation,
// and lossless zero-dependency .scene.json serialization (ENG-C-02, ENG-C-03, ENG-C-10).
//
// Traversal & Component Reference Lifetime Contract:
// 1. Structural modifications (CreateEntity, DestroyEntity, Emplace adding a new component/pool,
//    Remove removing a component, Clear, DeserializeSceneJson, or CommandBuffer::Flush) are
//    FORBIDDEN during World::ForEach. Record deferred changes into an ecs::CommandBuffer and call
//    Flush(world) after all enclosing ForEach loops exit.
// 2. Illegal structural modifications during ForEach are detected via World::structuralVersion_
//    and SparseSet::Version() and handled according to StructuralViolationPolicy.
// 3. Component references passed into ForEach callbacks (and pointers/references from TryGet/Emplace)
//    are valid ONLY during the current iteration step and until the next structural modification.
//    Never cache component pointers or references across iterations, across CommandBuffer::Flush(),
//    or across frames; store generational EntityId handles instead and re-query via TryGet<T>().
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

    // Monotonic structural version incremented on entity/pool/component membership changes.
    uint64_t GetStructuralVersion() const noexcept { return structuralVersion_; }
    bool IsIterating() const noexcept { return iterationDepth_ > 0u; }

    void SetStructuralViolationPolicy(StructuralViolationPolicy policy) noexcept {
        violationPolicy_ = policy;
    }
    StructuralViolationPolicy GetStructuralViolationPolicy() const noexcept {
        return violationPolicy_;
    }
    void SetStructuralViolationCallback(std::function<void(std::string_view)> callback) {
        violationCallback_ = std::move(callback);
    }
    uint64_t GetStructuralViolationCount() const noexcept { return structuralViolationCount_; }
    const std::string& GetLastStructuralViolation() const noexcept {
        return lastStructuralViolation_;
    }
    void ClearStructuralViolationStats() noexcept {
        structuralViolationCount_ = 0u;
        lastStructuralViolation_.clear();
    }

    // Adds or replaces component T on `e`. Adding a new pool or inserting a new component
    // increments structuralVersion_ and may invalidate existing component references/pointers.
    template <typename T, typename... Args>
    T& Emplace(EntityId e, Args&&... args) {
        auto& pool = GetOrCreatePool<T>();
        const uint64_t prevPoolVer = pool.Version();
        T& ref = pool.Emplace(e, std::forward<Args>(args)...);
        if (pool.Version() != prevPoolVer) {
            ++structuralVersion_;
        }
        return ref;
    }

    // Returned pointer is valid only until the next structural modification of pool T / World.
    template <typename T>
    T* TryGet(EntityId e) noexcept {
        if (!IsAlive(e)) return nullptr;
        auto* pool = TryGetPool<T>();
        return pool ? pool->TryGet(e) : nullptr;
    }

    // Returned pointer is valid only until the next structural modification of pool T / World.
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

    // Removes component T from `e` if present (structural modification; may swap-and-pop pool T).
    template <typename T>
    void Remove(EntityId e) {
        if (!IsAlive(e)) return;
        if (auto* pool = TryGetPool<T>()) {
            if (pool->RemoveIfPresent(e)) {
                ++structuralVersion_;
            }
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

    // Iterates all entities owning component T.
    // - Component reference passed to `fn` is valid ONLY during the current callback invocation.
    // - Structural modifications during traversal are forbidden; use ecs::CommandBuffer + Flush().
    // - Returns true if traversal completed cleanly, false if aborted on structural violation
    //   under StructuralViolationPolicy::RecordAndBreak.
    template <typename T, typename Fn>
    bool ForEach(Fn&& fn) {
        auto* pool = TryGetPool<T>();
        if (!pool) return true;

        const uint64_t startWorldVersion = structuralVersion_;
        const uint64_t startPoolVersion = pool->Version();
        IterationScope scope(*this);

        const size_t count = pool->Size();
        for (size_t i = 0; i < count; ++i) {
            const EntityId e = pool->Entities()[i];
            fn(e, pool->Data()[i]);
            if (structuralVersion_ != startWorldVersion || pool->Version() != startPoolVersion) {
                HandleForEachStructuralViolation(
                    "ECS World structural modification detected during ForEach<T>");
                return false;
            }
        }
        return true;
    }

    template <typename T, typename Fn>
    bool ForEach(Fn&& fn) const {
        const auto* pool = TryGetPool<T>();
        if (!pool) return true;

        const uint64_t startWorldVersion = structuralVersion_;
        const uint64_t startPoolVersion = pool->Version();
        IterationScope scope(*this);

        const size_t count = pool->Size();
        for (size_t i = 0; i < count; ++i) {
            const EntityId e = pool->Entities()[i];
            fn(e, pool->Data()[i]);
            if (structuralVersion_ != startWorldVersion || pool->Version() != startPoolVersion) {
                HandleForEachStructuralViolation(
                    "ECS World structural modification detected during const ForEach<T>");
                return false;
            }
        }
        return true;
    }

    // Iterates all entities owning both T1 and T2.
    // - Component references passed to `fn` are valid ONLY during the current callback invocation.
    // - Structural modifications during traversal are forbidden; use ecs::CommandBuffer + Flush().
    // - Returns true if traversal completed cleanly, false if aborted on structural violation
    //   under StructuralViolationPolicy::RecordAndBreak.
    template <typename T1, typename T2, typename Fn>
    bool ForEach(Fn&& fn) {
        auto* p1 = TryGetPool<T1>();
        auto* p2 = TryGetPool<T2>();
        if (!p1 || !p2) return true;

        const uint64_t startWorldVersion = structuralVersion_;
        const uint64_t startP1Version = p1->Version();
        const uint64_t startP2Version = p2->Version();
        IterationScope scope(*this);

        if (p1->Size() <= p2->Size()) {
            const size_t count = p1->Size();
            for (size_t i = 0; i < count; ++i) {
                const EntityId e = p1->Entities()[i];
                if (T2* c2 = p2->TryGet(e)) {
                    fn(e, p1->Data()[i], *c2);
                    if (structuralVersion_ != startWorldVersion ||
                        p1->Version() != startP1Version || p2->Version() != startP2Version) {
                        HandleForEachStructuralViolation(
                            "ECS World structural modification detected during ForEach<T1, T2>");
                        return false;
                    }
                }
            }
        } else {
            const size_t count = p2->Size();
            for (size_t i = 0; i < count; ++i) {
                const EntityId e = p2->Entities()[i];
                if (T1* c1 = p1->TryGet(e)) {
                    fn(e, *c1, p2->Data()[i]);
                    if (structuralVersion_ != startWorldVersion ||
                        p1->Version() != startP1Version || p2->Version() != startP2Version) {
                        HandleForEachStructuralViolation(
                            "ECS World structural modification detected during ForEach<T1, T2>");
                        return false;
                    }
                }
            }
        }
        return true;
    }

    template <typename T1, typename T2, typename Fn>
    bool ForEach(Fn&& fn) const {
        const auto* p1 = TryGetPool<T1>();
        const auto* p2 = TryGetPool<T2>();
        if (!p1 || !p2) return true;

        const uint64_t startWorldVersion = structuralVersion_;
        const uint64_t startP1Version = p1->Version();
        const uint64_t startP2Version = p2->Version();
        IterationScope scope(*this);

        if (p1->Size() <= p2->Size()) {
            const size_t count = p1->Size();
            for (size_t i = 0; i < count; ++i) {
                const EntityId e = p1->Entities()[i];
                if (const T2* c2 = p2->TryGet(e)) {
                    fn(e, p1->Data()[i], *c2);
                    if (structuralVersion_ != startWorldVersion ||
                        p1->Version() != startP1Version || p2->Version() != startP2Version) {
                        HandleForEachStructuralViolation(
                            "ECS World structural modification detected during const ForEach<T1, T2>");
                        return false;
                    }
                }
            }
        } else {
            const size_t count = p2->Size();
            for (size_t i = 0; i < count; ++i) {
                const EntityId e = p2->Entities()[i];
                if (const T1* c1 = p1->TryGet(e)) {
                    fn(e, *c1, p2->Data()[i]);
                    if (structuralVersion_ != startWorldVersion ||
                        p1->Version() != startP1Version || p2->Version() != startP2Version) {
                        HandleForEachStructuralViolation(
                            "ECS World structural modification detected during const ForEach<T1, T2>");
                        return false;
                    }
                }
            }
        }
        return true;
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
    friend class CommandBuffer;

    class IterationScope {
    public:
        explicit IterationScope(const World& world) noexcept : world_(world) {
            if (world_.iterationDepth_ == 0u) {
                world_.violationReportedInActiveIteration_ = false;
            }
            ++world_.iterationDepth_;
        }
        ~IterationScope() noexcept {
            if (world_.iterationDepth_ > 0u) {
                --world_.iterationDepth_;
            }
            if (world_.iterationDepth_ == 0u) {
                world_.violationReportedInActiveIteration_ = false;
            }
        }

        IterationScope(const IterationScope&) = delete;
        IterationScope& operator=(const IterationScope&) = delete;

    private:
        const World& world_;
    };

    void ReportStructuralViolation(std::string_view reason) const;
    void HandleForEachStructuralViolation(std::string_view reason) const;

    template <typename T>
    SparseSet<T>& GetOrCreatePool() {
        const std::type_index key(typeid(T));
        auto it = pools_.find(key);
        if (it == pools_.end()) {
            auto ptr = std::make_unique<SparseSet<T>>();
            auto* raw = ptr.get();
            pools_.emplace(key, std::move(ptr));
            ++structuralVersion_;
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

    uint64_t structuralVersion_ = 1u;
    mutable uint32_t iterationDepth_ = 0u;
    mutable bool violationReportedInActiveIteration_ = false;
    StructuralViolationPolicy violationPolicy_ = StructuralViolationPolicy::Throw;
    mutable uint64_t structuralViolationCount_ = 0u;
    mutable std::string lastStructuralViolation_;
    std::function<void(std::string_view)> violationCallback_;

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
