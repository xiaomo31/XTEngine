#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace engine::ecs {

// E1 (ENG-C-02): 64-bit generational EntityId preventing dangling references after destroy/reuse
struct EntityId {
    static constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;

    uint32_t index = kInvalidIndex;
    uint32_t generation = 0u;

    constexpr bool IsValid() const noexcept { return index != kInvalidIndex; }
    constexpr explicit operator bool() const noexcept { return IsValid(); }
    constexpr bool operator==(const EntityId& o) const noexcept {
        return index == o.index && generation == o.generation;
    }
    constexpr bool operator!=(const EntityId& o) const noexcept { return !(*this == o); }
    constexpr uint64_t Pack() const noexcept {
        return (static_cast<uint64_t>(generation) << 32u) | static_cast<uint64_t>(index);
    }
};

inline constexpr EntityId kInvalidEntity{};

struct EntityIdHash {
    size_t operator()(const EntityId& id) const noexcept {
        return std::hash<uint64_t>{}(id.Pack());
    }
};

}  // namespace engine::ecs
