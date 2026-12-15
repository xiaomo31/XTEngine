#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "ecs/entity.h"
#include "ecs/world.h"

namespace engine::ecs {

// Lightweight placeholder handle returned by CommandBuffer::CreateEntity().
// Valid within the owning CommandBuffer and resolvable via Resolve() after Flush().
struct DeferredEntity {
    static constexpr uint32_t kInvalidSlot = 0xFFFFFFFFu;

    uint32_t slot = kInvalidSlot;

    constexpr bool IsValid() const noexcept { return slot != kInvalidSlot; }
    constexpr explicit operator bool() const noexcept { return IsValid(); }
    constexpr bool operator==(const DeferredEntity& o) const noexcept { return slot == o.slot; }
    constexpr bool operator!=(const DeferredEntity& o) const noexcept { return !(*this == o); }
};

// Unified target accepted by CommandBuffer commands: either an existing EntityId
// or a DeferredEntity placeholder created earlier in the same CommandBuffer.
struct EntityTarget {
    EntityId entity = kInvalidEntity;
    DeferredEntity deferred{};
    bool isDeferred = false;

    constexpr EntityTarget() noexcept = default;
    constexpr EntityTarget(EntityId e) noexcept : entity(e), isDeferred(false) {}
    constexpr EntityTarget(DeferredEntity d) noexcept : deferred(d), isDeferred(true) {}
};

// Deferred structural command buffer for ECS World.
//
// Contract:
// - Record structural mutations (CreateEntity, DestroyEntity, Emplace, Remove, SetParent,
//   ClearWorld, Defer) during World::ForEach(...) without mutating World pools mid-iteration.
// - Call Flush(world) AFTER all enclosing World::ForEach(...) scopes have exited.
// - Commands execute strictly in FIFO recording order.
// - Flush(world) may invalidate any previously held component pointers/references; store
//   generational EntityId handles and re-query via World::TryGet<T>() after Flush().
class CommandBuffer {
public:
    CommandBuffer() = default;
    ~CommandBuffer() = default;

    CommandBuffer(const CommandBuffer&) = delete;
    CommandBuffer& operator=(const CommandBuffer&) = delete;
    CommandBuffer(CommandBuffer&&) noexcept = default;
    CommandBuffer& operator=(CommandBuffer&&) noexcept = default;

    DeferredEntity CreateEntity(std::string_view name = "Entity") {
        const uint32_t slot = pendingCreateCount_++;
        commands_.push_back(std::make_unique<CreateEntityCmd>(slot, std::string(name)));
        return DeferredEntity{slot};
    }

    void DestroyEntity(EntityTarget target) {
        commands_.push_back(std::make_unique<DestroyEntityCmd>(target));
    }

    template <typename T, typename... Args>
    void Emplace(EntityTarget target, Args&&... args) {
        commands_.push_back(
            std::make_unique<EmplaceCmd<T>>(target, T(std::forward<Args>(args)...)));
    }

    template <typename T>
    void Remove(EntityTarget target) {
        commands_.push_back(std::make_unique<RemoveCmd<T>>(target));
    }

    void SetParent(EntityTarget child, EntityTarget newParent) {
        commands_.push_back(std::make_unique<SetParentCmd>(child, newParent));
    }

    void ClearWorld() { commands_.push_back(std::make_unique<ClearWorldCmd>()); }

    template <typename Fn>
    void Defer(Fn&& fn) {
        commands_.push_back(std::make_unique<DeferCmd<std::decay_t<Fn>>>(std::forward<Fn>(fn)));
    }

    // Executes all recorded commands in FIFO order and clears the pending queue.
    // Must NOT be called while `world.IsIterating()` is true.
    size_t Flush(World& world) {
        if (world.IsIterating()) {
            world.ReportStructuralViolation(
                "ECS CommandBuffer::Flush called while World::ForEach is active");
            return 0u;
        }
        if (commands_.empty()) {
            lastResolvedEntities_.clear();
            return 0u;
        }

        std::vector<std::unique_ptr<ICommand>> pending;
        pending.swap(commands_);
        const uint32_t createCount = pendingCreateCount_;
        pendingCreateCount_ = 0u;

        lastResolvedEntities_.assign(createCount, kInvalidEntity);
        for (auto& cmd : pending) {
            cmd->Execute(world, lastResolvedEntities_);
        }
        return pending.size();
    }

    // Resolves a DeferredEntity recorded before the most recent Flush().
    EntityId Resolve(DeferredEntity handle) const noexcept {
        if (!handle.IsValid() || handle.slot >= lastResolvedEntities_.size()) {
            return kInvalidEntity;
        }
        return lastResolvedEntities_[handle.slot];
    }

    size_t Size() const noexcept { return commands_.size(); }
    bool Empty() const noexcept { return commands_.empty(); }

    void Reserve(size_t capacity) { commands_.reserve(capacity); }

    void Clear() noexcept {
        commands_.clear();
        lastResolvedEntities_.clear();
        pendingCreateCount_ = 0u;
    }

private:
    struct ICommand {
        virtual ~ICommand() = default;
        virtual void Execute(World& world, std::vector<EntityId>& created) = 0;
    };

    static EntityId ResolveTarget(const EntityTarget& target,
                                  const std::vector<EntityId>& created) noexcept {
        if (!target.isDeferred) return target.entity;
        if (!target.deferred.IsValid() || target.deferred.slot >= created.size()) {
            return kInvalidEntity;
        }
        return created[target.deferred.slot];
    }

    struct CreateEntityCmd final : ICommand {
        uint32_t slot = 0u;
        std::string name;

        CreateEntityCmd(uint32_t s, std::string n) noexcept : slot(s), name(std::move(n)) {}

        void Execute(World& world, std::vector<EntityId>& created) override {
            created[slot] = world.CreateEntity(name);
        }
    };

    struct DestroyEntityCmd final : ICommand {
        EntityTarget target;

        explicit DestroyEntityCmd(EntityTarget t) noexcept : target(t) {}

        void Execute(World& world, std::vector<EntityId>& created) override {
            const EntityId id = ResolveTarget(target, created);
            if (world.IsAlive(id)) {
                world.DestroyEntity(id);
            }
        }
    };

    template <typename T>
    struct EmplaceCmd final : ICommand {
        EntityTarget target;
        T value;

        EmplaceCmd(EntityTarget t, T&& v) : target(t), value(std::move(v)) {}

        void Execute(World& world, std::vector<EntityId>& created) override {
            const EntityId id = ResolveTarget(target, created);
            if (world.IsAlive(id)) {
                world.Emplace<T>(id, std::move(value));
            }
        }
    };

    template <typename T>
    struct RemoveCmd final : ICommand {
        EntityTarget target;

        explicit RemoveCmd(EntityTarget t) noexcept : target(t) {}

        void Execute(World& world, std::vector<EntityId>& created) override {
            const EntityId id = ResolveTarget(target, created);
            if (world.IsAlive(id)) {
                world.Remove<T>(id);
            }
        }
    };

    struct SetParentCmd final : ICommand {
        EntityTarget child;
        EntityTarget newParent;

        SetParentCmd(EntityTarget c, EntityTarget p) noexcept : child(c), newParent(p) {}

        void Execute(World& world, std::vector<EntityId>& created) override {
            const EntityId childId = ResolveTarget(child, created);
            const EntityId parentId = ResolveTarget(newParent, created);
            if (newParent.isDeferred && !world.IsAlive(parentId)) {
                return;
            }
            if (world.IsAlive(childId) && (!parentId.IsValid() || world.IsAlive(parentId))) {
                (void)world.SetParent(childId, parentId);
            }
        }
    };

    struct ClearWorldCmd final : ICommand {
        void Execute(World& world, std::vector<EntityId>&) override { world.Clear(); }
    };

    template <typename Fn>
    struct DeferCmd final : ICommand {
        Fn fn;

        explicit DeferCmd(Fn&& f) : fn(std::move(f)) {}

        void Execute(World& world, std::vector<EntityId>&) override { fn(world); }
    };

    std::vector<std::unique_ptr<ICommand>> commands_;
    std::vector<EntityId> lastResolvedEntities_;
    uint32_t pendingCreateCount_ = 0u;
};

}  // namespace engine::ecs
