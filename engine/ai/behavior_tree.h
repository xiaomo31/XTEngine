#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"

namespace engine::ai {

class NavWorld;

enum class BtStatus : uint8_t {
    Success = 0u,
    Failure = 1u,
    Running = 2u,
};

enum class BtNodeType : uint8_t {
    Sequence = 0u,
    Selector = 1u,
    Inverter = 2u,
    Condition = 3u,
    Action = 4u,
};

class Blackboard {
public:
    void SetFloat(std::string_view key, float v) { floats_[std::string(key)] = v; }
    float GetFloat(std::string_view key, float def = 0.0f) const noexcept {
        auto it = floats_.find(std::string(key));
        return (it != floats_.end()) ? it->second : def;
    }

    void SetInt(std::string_view key, int32_t v) { ints_[std::string(key)] = v; }
    int32_t GetInt(std::string_view key, int32_t def = 0) const noexcept {
        auto it = ints_.find(std::string(key));
        return (it != ints_.end()) ? it->second : def;
    }

    void SetBool(std::string_view key, bool v) { bools_[std::string(key)] = v; }
    bool GetBool(std::string_view key, bool def = false) const noexcept {
        auto it = bools_.find(std::string(key));
        return (it != bools_.end()) ? it->second : def;
    }

    void SetVec3(std::string_view key, const Vec3& v) { vec3s_[std::string(key)] = v; }
    Vec3 GetVec3(std::string_view key, const Vec3& def = {}) const noexcept {
        auto it = vec3s_.find(std::string(key));
        return (it != vec3s_.end()) ? it->second : def;
    }

    void SetEntity(std::string_view key, ecs::EntityId e) { entities_[std::string(key)] = e; }
    ecs::EntityId GetEntity(std::string_view key) const noexcept {
        auto it = entities_.find(std::string(key));
        return (it != entities_.end()) ? it->second : ecs::kInvalidEntity;
    }

    void SetString(std::string_view key, std::string v) {
        strings_[std::string(key)] = std::move(v);
    }
    std::string GetString(std::string_view key, std::string_view def = {}) const {
        auto it = strings_.find(std::string(key));
        return (it != strings_.end()) ? it->second : std::string(def);
    }

    void Clear() {
        floats_.clear();
        ints_.clear();
        bools_.clear();
        vec3s_.clear();
        entities_.clear();
        strings_.clear();
    }

private:
    std::unordered_map<std::string, float> floats_;
    std::unordered_map<std::string, int32_t> ints_;
    std::unordered_map<std::string, bool> bools_;
    std::unordered_map<std::string, Vec3> vec3s_;
    std::unordered_map<std::string, ecs::EntityId> entities_;
    std::unordered_map<std::string, std::string> strings_;
};

struct BtContext {
    ecs::World* world = nullptr;
    const NavWorld* nav = nullptr;
    ecs::EntityId self = ecs::kInvalidEntity;
    Blackboard* blackboard = nullptr;
    float dtSeconds = 0.0f;
};

using BtConditionFn = std::function<bool(BtContext&)>;
using BtActionFn = std::function<BtStatus(BtContext&)>;

// Flat-pool zero-heap-fragmentation Behavior Tree
class BehaviorTree {
public:
    static constexpr uint32_t kInvalidNode = 0xFFFFFFFFu;

    void Clear() {
        nodes_.clear();
        root_ = kInvalidNode;
    }

    uint32_t AddComposite(BtNodeType type, std::string name, std::vector<uint32_t> children);
    uint32_t AddInverter(std::string name, uint32_t child);
    uint32_t AddCondition(std::string name, BtConditionFn fn);
    uint32_t AddAction(std::string name, BtActionFn fn);

    void SetRoot(uint32_t nodeIdx) noexcept { root_ = nodeIdx; }
    bool IsValid() const noexcept { return root_ < nodes_.size(); }
    uint32_t GetNodeCount() const noexcept { return static_cast<uint32_t>(nodes_.size()); }

    BtStatus Tick(BtContext& ctx) const;

private:
    struct Node {
        BtNodeType type = BtNodeType::Action;
        std::string name;
        std::vector<uint32_t> children;
        BtConditionFn condFn;
        BtActionFn actFn;
    };

    BtStatus EvalNode(uint32_t idx, BtContext& ctx) const;

    std::vector<Node> nodes_;
    uint32_t root_ = kInvalidNode;
};

}  // namespace engine::ai
