#include "engine/assets/prefab.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <unordered_map>

#include "engine/core/reflect.h"
#include "engine/ecs/components.h"

namespace engine::assets {
namespace {

std::string EscapeJson(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8u);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

struct PrefabJsonReader {
    std::string_view s;
    size_t pos = 0u;

    void SkipWs() noexcept {
        while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
    }

    bool Consume(char ch) noexcept {
        SkipWs();
        if (pos < s.size() && s[pos] == ch) {
            ++pos;
            return true;
        }
        return false;
    }

    bool Peek(char ch) noexcept {
        SkipWs();
        return pos < s.size() && s[pos] == ch;
    }

    bool ReadString(std::string& out) {
        SkipWs();
        if (pos >= s.size() || s[pos] != '"') return false;
        ++pos;
        out.clear();
        while (pos < s.size()) {
            const char c = s[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= s.size()) return false;
                const char e = s[pos++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ReadInt(int64_t& out) {
        SkipWs();
        if (pos >= s.size()) return false;
        const size_t start = pos;
        if (s[pos] == '-' || s[pos] == '+') ++pos;
        if (pos >= s.size() || !std::isdigit(static_cast<unsigned char>(s[pos]))) return false;
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
        std::string tmp(s.substr(start, pos - start));
        char* endPtr = nullptr;
        out = std::strtoll(tmp.c_str(), &endPtr, 10);
        return endPtr != tmp.c_str();
    }

    // 精确跳过并截取任意 JSON 值（对象 / 数组 / 字符串 / 数字 / 字面量）的原始切片
    bool CaptureRawValue(std::string& outRaw) {
        SkipWs();
        if (pos >= s.size()) return false;
        const size_t start = pos;
        const char c = s[pos];
        if (c == '"') {
            std::string tmp;
            if (!ReadString(tmp)) return false;
            outRaw.assign(s.substr(start, pos - start));
            return true;
        }
        if (c == '{' || c == '[') {
            const char open = c;
            const char close = (c == '{') ? '}' : ']';
            int depth = 0;
            bool inStr = false;
            while (pos < s.size()) {
                const char ch = s[pos++];
                if (inStr) {
                    if (ch == '\\') {
                        if (pos < s.size()) ++pos;
                    } else if (ch == '"') {
                        inStr = false;
                    }
                    continue;
                }
                if (ch == '"') {
                    inStr = true;
                } else if (ch == open) {
                    ++depth;
                } else if (ch == close) {
                    --depth;
                    if (depth == 0) {
                        outRaw.assign(s.substr(start, pos - start));
                        return true;
                    }
                }
            }
            return false;
        }
        while (pos < s.size()) {
            const char ch = s[pos];
            if (ch == ',' || ch == '}' || ch == ']' ||
                std::isspace(static_cast<unsigned char>(ch))) {
                break;
            }
            ++pos;
        }
        if (pos == start) return false;
        outRaw.assign(s.substr(start, pos - start));
        return true;
    }

    bool SkipValue() {
        std::string dummy;
        return CaptureRawValue(dummy);
    }
};

// 解析形如 {"CompA":{...},"CompB":{...}} 的组件键值表
bool ParseComponentMapJson(std::string_view json,
                           std::vector<std::pair<std::string, std::string>>& outMap,
                           std::string* outErr) {
    outMap.clear();
    PrefabJsonReader r{json, 0u};
    r.SkipWs();
    if (r.pos >= r.s.size()) return true;
    if (!r.Consume('{')) {
        if (outErr) *outErr = "Expected JSON object for component map";
        return false;
    }
    if (r.Consume('}')) return true;

    while (true) {
        std::string compName;
        if (!r.ReadString(compName) || !r.Consume(':')) {
            if (outErr) *outErr = "Malformed component key in JSON";
            return false;
        }
        std::string rawCompObj;
        if (!r.CaptureRawValue(rawCompObj)) {
            if (outErr) *outErr = "Malformed component object value in JSON";
            return false;
        }
        outMap.emplace_back(std::move(compName), std::move(rawCompObj));
        if (r.Consume(',')) continue;
        if (!r.Consume('}')) {
            if (outErr) *outErr = "Unclosed component map JSON object";
            return false;
        }
        break;
    }
    return true;
}

void ApplyNodeComponentsToEntity(ecs::World& world, ecs::EntityId entity,
                                 const PrefabNodeData& node) {
    auto& reg = reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();

    for (const auto& [compName, compJson] : node.components) {
        if (compName == "PrefabInstanceComponent") continue;
        const auto* ci = reg.FindComponent(compName);
        if (!ci || !ci->tryGetOnEntity || !ci->emplaceDefaultOnEntity) continue;
        void* ptr = ci->tryGetOnEntity(world, entity);
        if (!ptr) {
            ptr = ci->emplaceDefaultOnEntity(world, entity);
        }
        if (ptr) {
            (void)reflect::ReflectionRegistry::DeserializeComponentJson(*ci, ptr, compJson);
        }
    }
}

void CollectSubtreeDfs(const ecs::World& world, ecs::EntityId entity, int32_t parentIdx,
                       std::vector<std::pair<ecs::EntityId, int32_t>>& outOrder) {
    if (!world.IsAlive(entity)) return;
    const int32_t myIdx = static_cast<int32_t>(outOrder.size());
    outOrder.emplace_back(entity, parentIdx);
    const auto children = world.GetChildren(entity);
    for (ecs::EntityId ch : children) {
        CollectSubtreeDfs(world, ch, myIdx, outOrder);
    }
}

}  // namespace

std::string PrefabAsset::SerializeToJson() const {
    std::ostringstream os;
    os << "{\n";
    os << "  \"schemaVersion\": " << schemaVersion << ",\n";
    os << "  \"assetType\": \"prefab\",\n";
    os << "  \"name\": \"" << EscapeJson(name) << "\",\n";
    os << "  \"nodes\": [\n";
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& n = nodes[i];
        os << "    {\n";
        os << "      \"nodeIndex\": " << n.nodeIndex << ",\n";
        os << "      \"parentNodeIndex\": " << n.parentNodeIndex << ",\n";
        os << "      \"name\": \"" << EscapeJson(n.name) << "\",\n";
        os << "      \"components\": {\n";
        for (size_t c = 0; c < n.components.size(); ++c) {
            os << "        \"" << EscapeJson(n.components[c].first)
               << "\": " << n.components[c].second
               << ((c + 1u < n.components.size()) ? "," : "") << "\n";
        }
        os << "      }\n";
        os << "    }" << ((i + 1u < nodes.size()) ? "," : "") << "\n";
    }
    os << "  ]\n";
    os << "}\n";
    return os.str();
}

bool PrefabAsset::DeserializeFromJson(std::string_view json, PrefabAsset& outPrefab,
                                      std::string* outErr) {
    outPrefab = PrefabAsset{};
    auto fail = [&](const char* msg) {
        if (outErr) *outErr = msg;
        return false;
    };

    PrefabJsonReader r{json, 0u};
    if (!r.Consume('{')) return fail("Prefab JSON must start with '{'");
    if (r.Consume('}')) return fail("Empty prefab JSON");

    bool foundNodes = false;
    while (true) {
        std::string key;
        if (!r.ReadString(key) || !r.Consume(':')) return fail("Malformed prefab root key");
        if (key == "schemaVersion") {
            int64_t v = 1;
            if (!r.ReadInt(v)) return fail("Bad prefab schemaVersion");
            outPrefab.schemaVersion = static_cast<uint32_t>(std::max<int64_t>(1, v));
        } else if (key == "name") {
            if (!r.ReadString(outPrefab.name)) return fail("Bad prefab name");
        } else if (key == "nodes") {
            foundNodes = true;
            if (!r.Consume('[')) return fail("Prefab 'nodes' must be an array");
            if (!r.Consume(']')) {
                while (true) {
                    if (!r.Consume('{')) return fail("Expected prefab node object");
                    PrefabNodeData node{};
                    node.nodeIndex = static_cast<uint32_t>(outPrefab.nodes.size());
                    if (!r.Consume('}')) {
                        while (true) {
                            std::string nk;
                            if (!r.ReadString(nk) || !r.Consume(':')) {
                                return fail("Bad prefab node key");
                            }
                            if (nk == "nodeIndex") {
                                int64_t v = 0;
                                if (!r.ReadInt(v)) return fail("Bad nodeIndex");
                                node.nodeIndex = static_cast<uint32_t>(std::max<int64_t>(0, v));
                            } else if (nk == "parentNodeIndex") {
                                int64_t v = -1;
                                if (!r.ReadInt(v)) return fail("Bad parentNodeIndex");
                                node.parentNodeIndex = static_cast<int32_t>(v);
                            } else if (nk == "name") {
                                if (!r.ReadString(node.name)) return fail("Bad node name");
                            } else if (nk == "components") {
                                std::string compMapRaw;
                                if (!r.CaptureRawValue(compMapRaw)) {
                                    return fail("Bad node components object");
                                }
                                if (!ParseComponentMapJson(compMapRaw, node.components, outErr)) {
                                    return false;
                                }
                            } else if (!r.SkipValue()) {
                                return fail("Bad prefab node field");
                            }
                            if (r.Consume(',')) continue;
                            if (!r.Consume('}')) return fail("Unclosed prefab node object");
                            break;
                        }
                    }
                    outPrefab.nodes.push_back(std::move(node));
                    if (r.Consume(',')) continue;
                    if (!r.Consume(']')) return fail("Unclosed prefab nodes array");
                    break;
                }
            }
        } else if (!r.SkipValue()) {
            return fail("Bad prefab root field");
        }
        if (r.Consume(',')) continue;
        if (!r.Consume('}')) return fail("Unclosed prefab root object");
        break;
    }

    if (!foundNodes || outPrefab.nodes.empty()) {
        return fail("Prefab must contain at least one node");
    }
    return true;
}

PrefabAsset CaptureEntitySubtreeAsPrefab(const ecs::World& world, ecs::EntityId rootEntity,
                                         std::string prefabName, bool normalizeRootOrigin) {
    PrefabAsset asset{};
    if (!world.IsAlive(rootEntity)) return asset;

    auto& reg = reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();

    if (prefabName.empty()) {
        if (const auto* tag = world.TryGet<ecs::TagComponent>(rootEntity)) {
            prefabName = tag->name;
        }
        if (prefabName.empty()) prefabName = "Prefab";
    }
    asset.name = std::move(prefabName);

    std::vector<std::pair<ecs::EntityId, int32_t>> order;
    CollectSubtreeDfs(world, rootEntity, -1, order);

    asset.nodes.reserve(order.size());
    for (size_t i = 0; i < order.size(); ++i) {
        const ecs::EntityId e = order[i].first;
        PrefabNodeData node{};
        node.nodeIndex = static_cast<uint32_t>(i);
        node.parentNodeIndex = order[i].second;
        if (const auto* tag = world.TryGet<ecs::TagComponent>(e)) {
            node.name = tag->name;
        }

        const auto comps = reg.GetEntityComponents(world, e);
        for (const auto* ci : comps) {
            if (!ci || !ci->tryGetConstOnEntity) continue;
            if (ci->name == "PrefabInstanceComponent") continue;
            const void* ptr = ci->tryGetConstOnEntity(world, e);
            if (!ptr) continue;

            if (i == 0u && normalizeRootOrigin && ci->name == "TransformComponent") {
                ecs::TransformComponent trCopy =
                    *static_cast<const ecs::TransformComponent*>(ptr);
                trCopy.position = {0.0f, 0.0f, 0.0f};
                node.components.emplace_back(
                    ci->name, reflect::ReflectionRegistry::SerializeComponentJson(*ci, &trCopy));
            } else {
                node.components.emplace_back(
                    ci->name, reflect::ReflectionRegistry::SerializeComponentJson(*ci, ptr));
            }
        }
        asset.nodes.push_back(std::move(node));
    }
    return asset;
}

bool SavePrefabToVfs(const Vfs& vfs, std::string_view vfsPath, const PrefabAsset& prefab,
                     std::string* outErr) {
    if (!prefab.IsValid()) {
        if (outErr) *outErr = "Cannot save empty PrefabAsset";
        return false;
    }
    const std::string json = prefab.SerializeToJson();
    if (!vfs.WriteText(vfsPath, json)) {
        if (outErr) *outErr = "Vfs::WriteText failed for prefab";
        return false;
    }
    return true;
}

bool LoadPrefabFromVfs(const Vfs& vfs, std::string_view vfsPath, PrefabAsset& outPrefab,
                       std::string* outErr) {
    std::string text;
    if (!vfs.ReadText(vfsPath, text)) {
        if (outErr) *outErr = "Vfs::ReadText failed for prefab";
        return false;
    }
    return PrefabAsset::DeserializeFromJson(text, outPrefab, outErr);
}

bool ApplyOverridesJsonToEntity(ecs::World& world, ecs::EntityId entity,
                                std::string_view overridesJson, std::string* outErr) {
    if (!world.IsAlive(entity)) {
        if (outErr) *outErr = "Entity not alive";
        return false;
    }
    if (overridesJson.empty() || overridesJson == "{}") return true;

    std::vector<std::pair<std::string, std::string>> compMap;
    if (!ParseComponentMapJson(overridesJson, compMap, outErr)) return false;

    auto& reg = reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();

    for (const auto& [compName, fieldDiffJson] : compMap) {
        if (compName == "PrefabInstanceComponent") continue;
        const auto* ci = reg.FindComponent(compName);
        if (!ci || !ci->tryGetOnEntity || !ci->emplaceDefaultOnEntity) continue;
        void* ptr = ci->tryGetOnEntity(world, entity);
        if (!ptr) {
            ptr = ci->emplaceDefaultOnEntity(world, entity);
        }
        if (ptr) {
            if (!reflect::ReflectionRegistry::DeserializeComponentJson(*ci, ptr, fieldDiffJson,
                                                                       outErr)) {
                return false;
            }
        }
    }
    return true;
}

std::string ComputeEntityOverridesJson(const ecs::World& world, ecs::EntityId entity,
                                       const PrefabAsset& prototype, uint32_t prefabNodeIndex) {
    if (!world.IsAlive(entity) || prefabNodeIndex >= prototype.nodes.size()) return "{}";

    auto& reg = reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();

    // 在极轻量临时 World 中构建单节点原型状态，再利用反射逐字段精确求最小差量
    ecs::World scratchWorld;
    const ecs::EntityId protoEnt = scratchWorld.CreateEntity(prototype.nodes[prefabNodeIndex].name);
    ApplyNodeComponentsToEntity(scratchWorld, protoEnt, prototype.nodes[prefabNodeIndex]);

    std::ostringstream os;
    os << "{";
    bool firstComp = true;
    const auto liveComps = reg.GetEntityComponents(world, entity);
    for (const auto* ci : liveComps) {
        if (!ci || !ci->tryGetConstOnEntity) continue;
        if (ci->name == "PrefabInstanceComponent") continue;
        const void* livePtr = ci->tryGetConstOnEntity(world, entity);
        const void* basePtr = ci->tryGetConstOnEntity(scratchWorld, protoEnt);
        if (!livePtr) continue;

        std::string diffJson;
        if (basePtr) {
            diffJson = reflect::ReflectionRegistry::ComputeComponentDiffJson(*ci, basePtr, livePtr);
        } else {
            diffJson = reflect::ReflectionRegistry::SerializeComponentJson(*ci, livePtr);
        }
        if (diffJson == "{}" || diffJson.empty()) continue;

        if (!firstComp) os << ",";
        firstComp = false;
        os << "\"" << EscapeJson(ci->name) << "\":" << diffJson;
    }
    os << "}";
    return os.str();
}

bool RefreshInstanceOverrides(ecs::World& world, ecs::EntityId entity,
                              const PrefabAsset& prototype) {
    auto* pf = world.TryGet<ecs::PrefabInstanceComponent>(entity);
    if (!pf || pf->prefabNodeIndex >= prototype.nodes.size()) return false;
    pf->overridesJson = ComputeEntityOverridesJson(world, entity, prototype, pf->prefabNodeIndex);
    return true;
}

uint32_t RefreshSubtreeOverrides(ecs::World& world, ecs::EntityId rootEntity,
                                 const PrefabAsset& prototype) {
    if (!world.IsAlive(rootEntity)) return 0u;
    std::vector<std::pair<ecs::EntityId, int32_t>> order;
    CollectSubtreeDfs(world, rootEntity, -1, order);
    uint32_t updated = 0u;
    for (const auto& [e, _] : order) {
        if (RefreshInstanceOverrides(world, e, prototype)) {
            ++updated;
        }
    }
    return updated;
}

ecs::EntityId InstantiatePrefab(ecs::World& world, const PrefabAsset& prefab,
                                std::string_view prefabVfsPath, const Vec3& worldPosition,
                                std::string_view rootOverridesJson,
                                std::vector<ecs::EntityId>* outSpawnedEntities) {
    if (!prefab.IsValid()) return ecs::kInvalidEntity;

    auto& reg = reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();

    std::vector<ecs::EntityId> spawned;
    spawned.reserve(prefab.nodes.size());

    for (size_t i = 0; i < prefab.nodes.size(); ++i) {
        const auto& node = prefab.nodes[i];
        const ecs::EntityId e = world.CreateEntity(node.name.empty() ? prefab.name : node.name);
        ApplyNodeComponentsToEntity(world, e, node);

        ecs::PrefabInstanceComponent pf{};
        pf.prefabVfsPath = std::string(prefabVfsPath);
        pf.prefabNodeIndex = node.nodeIndex;
        pf.overridesJson = "{}";
        world.Emplace<ecs::PrefabInstanceComponent>(e, std::move(pf));

        spawned.push_back(e);
    }

    // 恢复层级父子关系
    for (size_t i = 0; i < prefab.nodes.size(); ++i) {
        const int32_t pIdx = prefab.nodes[i].parentNodeIndex;
        if (pIdx >= 0 && static_cast<size_t>(pIdx) < spawned.size()) {
            (void)world.SetParent(spawned[i], spawned[static_cast<size_t>(pIdx)]);
        }
    }

    // 设置根节点生成位置、叠加自定义覆写，并自动计算规范化最小差量 overridesJson
    const ecs::EntityId rootEnt = spawned[0];
    if (auto* tr = world.TryGet<ecs::TransformComponent>(rootEnt)) {
        tr->position = worldPosition;
        tr->dirty = true;
    }
    if (!rootOverridesJson.empty() && rootOverridesJson != "{}") {
        (void)ApplyOverridesJsonToEntity(world, rootEnt, rootOverridesJson);
    }
    (void)RefreshInstanceOverrides(world, rootEnt, prefab);

    world.UpdateTransformHierarchy();
    if (outSpawnedEntities) {
        *outSpawnedEntities = std::move(spawned);
    }
    return rootEnt;
}

uint32_t SyncPrototypeToWorld(ecs::World& world, const PrefabAsset& updatedPrototype,
                              std::string_view prefabVfsPath) {
    if (!updatedPrototype.IsValid() || prefabVfsPath.empty()) return 0u;

    uint32_t syncedCount = 0u;
    std::vector<ecs::EntityId> matching;
    world.ForEach<ecs::PrefabInstanceComponent>(
        [&](ecs::EntityId e, const ecs::PrefabInstanceComponent& pf) {
            if (pf.prefabVfsPath == prefabVfsPath &&
                pf.prefabNodeIndex < updatedPrototype.nodes.size()) {
                matching.push_back(e);
            }
        });

    for (ecs::EntityId e : matching) {
        const auto* pf = world.TryGet<ecs::PrefabInstanceComponent>(e);
        if (!pf) continue;
        const uint32_t nodeIdx = pf->prefabNodeIndex;
        const std::string savedOverrides = pf->overridesJson;

        // 1. 先同步原型最新全部字段（未覆写字段即刻自动传播）
        ApplyNodeComponentsToEntity(world, e, updatedPrototype.nodes[nodeIdx]);
        // 2. 再叠回该实例的最小反射覆写（已覆写字段与实例位置 100% 保留）
        if (!savedOverrides.empty() && savedOverrides != "{}") {
            (void)ApplyOverridesJsonToEntity(world, e, savedOverrides);
        }
        ++syncedCount;
    }

    if (syncedCount > 0u) {
        world.UpdateTransformHierarchy();
    }
    return syncedCount;
}

}  // namespace engine::assets
