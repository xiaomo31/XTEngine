#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/core/math.h"
#include "engine/core/vfs.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"

namespace engine::assets {

struct PrefabNodeData {
    uint32_t nodeIndex = 0u;
    int32_t parentNodeIndex = -1;
    std::string name;
    // (ComponentTypeName, 反射序列化的 JSON 对象字符串)
    std::vector<std::pair<std::string, std::string>> components;
};

// E12：层级预制体资产（.prefab.json），全量组件由 ReflectionRegistry 自动驱动序列化与属性覆写
struct PrefabAsset {
    uint32_t schemaVersion = 1u;
    std::string name;
    std::vector<PrefabNodeData> nodes;

    bool IsValid() const noexcept { return !nodes.empty(); }

    std::string SerializeToJson() const;
    static bool DeserializeFromJson(std::string_view json, PrefabAsset& outPrefab,
                                    std::string* outErr = nullptr);
};

// 将 ECS 实体及其全部后代子树捕获为可复用的 PrefabAsset（自动排除 PrefabInstanceComponent 自身）
PrefabAsset CaptureEntitySubtreeAsPrefab(const ecs::World& world, ecs::EntityId rootEntity,
                                         std::string prefabName = {},
                                         bool normalizeRootOrigin = true);

bool SavePrefabToVfs(const Vfs& vfs, std::string_view vfsPath, const PrefabAsset& prefab,
                     std::string* outErr = nullptr);

bool LoadPrefabFromVfs(const Vfs& vfs, std::string_view vfsPath, PrefabAsset& outPrefab,
                       std::string* outErr = nullptr);

// 将覆写 JSON（格式：{"ComponentName":{"field":value,...}}）经 ReflectionRegistry 局部应用到目标实体
bool ApplyOverridesJsonToEntity(ecs::World& world, ecs::EntityId entity,
                                std::string_view overridesJson, std::string* outErr = nullptr);

// 计算实体相对预制体原型的最小反射字段差量 JSON（仅包含相对原型被修改的字段）
std::string ComputeEntityOverridesJson(const ecs::World& world, ecs::EntityId entity,
                                       const PrefabAsset& prototype, uint32_t prefabNodeIndex = 0u);

// 刷新单个预制体实例节点（或其整棵子树）上 PrefabInstanceComponent::overridesJson
bool RefreshInstanceOverrides(ecs::World& world, ecs::EntityId entity,
                              const PrefabAsset& prototype);
uint32_t RefreshSubtreeOverrides(ecs::World& world, ecs::EntityId rootEntity,
                                 const PrefabAsset& prototype);

// 实例化预制体层级到 ECS World，自动挂载 PrefabInstanceComponent 并记录根位置与自定义覆写
ecs::EntityId InstantiatePrefab(ecs::World& world, const PrefabAsset& prefab,
                                std::string_view prefabVfsPath,
                                const Vec3& worldPosition = {0.0f, 0.0f, 0.0f},
                                std::string_view rootOverridesJson = {},
                                std::vector<ecs::EntityId>* outSpawnedEntities = nullptr);

// ENG-C-14：将更新后的原型变更自动同步传播至场景内全部匹配实例，同时 100% 保留每个实例各自的 overridesJson 覆写
uint32_t SyncPrototypeToWorld(ecs::World& world, const PrefabAsset& updatedPrototype,
                              std::string_view prefabVfsPath);

}  // namespace engine::assets
