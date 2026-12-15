#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "ecs/entity.h"

namespace engine::ecs {

class ISparseSet {
public:
    virtual ~ISparseSet() = default;
    // Returns true if `e` was present and removed (structural mutation).
    virtual bool RemoveIfPresent(EntityId e) = 0;
    virtual void Clear() = 0;
    virtual size_t Size() const noexcept = 0;
    virtual uint64_t Version() const noexcept = 0;
};

// E1 (ENG-Q-01): Cache-contiguous O(1) Sparse-Set component storage.
//
// Reference / Iterator Lifetime Contract:
// - `Emplace()` on a new entity appends to `entities_`/`data_`, increments `Version()`, and
//   may reallocate the backing vectors, invalidating all pointers, references, and iterators.
// - `RemoveIfPresent()` performs swap-and-pop on `entities_`/`data_`, increments `Version()`,
//   and invalidates dense indices as well as references to the removed and swapped-in elements.
// - `Clear()` increments `Version()` and invalidates all pointers, references, and dense indices.
template <typename T>
class SparseSet final : public ISparseSet {
public:
    static constexpr uint32_t kEmpty = 0xFFFFFFFFu;

    bool Contains(EntityId e) const noexcept {
        if (!e.IsValid() || e.index >= sparse_.size()) return false;
        const uint32_t denseIdx = sparse_[e.index];
        return denseIdx != kEmpty && denseIdx < entities_.size() && entities_[denseIdx] == e;
    }

    uint32_t DenseIndexOf(EntityId e) const noexcept {
        if (!e.IsValid() || e.index >= sparse_.size()) return kEmpty;
        const uint32_t denseIdx = sparse_[e.index];
        return (denseIdx != kEmpty && denseIdx < entities_.size() && entities_[denseIdx] == e)
                   ? denseIdx
                   : kEmpty;
    }

    uint64_t Version() const noexcept override { return version_; }

    template <typename... Args>
    T& Emplace(EntityId e, Args&&... args) {
        if (Contains(e)) {
            const uint32_t di = sparse_[e.index];
            data_[di] = T(std::forward<Args>(args)...);
            return data_[di];
        }
        if (e.index >= sparse_.size()) {
            sparse_.resize(static_cast<size_t>(e.index) + 1u, kEmpty);
        }
        const uint32_t di = static_cast<uint32_t>(data_.size());
        sparse_[e.index] = di;
        entities_.push_back(e);
        data_.emplace_back(std::forward<Args>(args)...);
        ++version_;
        return data_.back();
    }

    T* TryGet(EntityId e) noexcept {
        if (!Contains(e)) return nullptr;
        return &data_[sparse_[e.index]];
    }

    const T* TryGet(EntityId e) const noexcept {
        if (!Contains(e)) return nullptr;
        return &data_[sparse_[e.index]];
    }

    bool RemoveIfPresent(EntityId e) override {
        if (!Contains(e)) return false;
        const uint32_t di = sparse_[e.index];
        const uint32_t lastIdx = static_cast<uint32_t>(data_.size() - 1u);
        if (di != lastIdx) {
            const EntityId movedEntity = entities_[lastIdx];
            entities_[di] = movedEntity;
            data_[di] = std::move(data_[lastIdx]);
            sparse_[movedEntity.index] = di;
        }
        entities_.pop_back();
        data_.pop_back();
        sparse_[e.index] = kEmpty;
        ++version_;
        return true;
    }

    void Clear() override {
        sparse_.clear();
        entities_.clear();
        data_.clear();
        ++version_;
    }

    size_t Size() const noexcept override { return data_.size(); }
    const std::vector<EntityId>& Entities() const noexcept { return entities_; }
    std::vector<T>& Data() noexcept { return data_; }
    const std::vector<T>& Data() const noexcept { return data_; }

private:
    std::vector<uint32_t> sparse_;
    std::vector<EntityId> entities_;
    std::vector<T> data_;
    uint64_t version_ = 1u;
};

}  // namespace engine::ecs
