#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/entity.h"

namespace engine::ecs {
class World;
}

namespace engine::reflect {

enum class FieldType : uint8_t {
    Bool = 0,
    Int32,
    UInt32,
    UInt8,
    Float,
    Vec3,
    Quat,
    Color3,
    Color4,
    String,
    EnumU8,
    EnumU32,
};

enum FieldFlags : uint32_t {
    kFieldNone = 0u,
    kFieldSerializable = 1u << 0,
    kFieldEditable = 1u << 1,
    kFieldReadOnly = 1u << 2,
    kFieldDirtyTrigger = 1u << 3,
    kFieldDefault = kFieldSerializable | kFieldEditable,
    kFieldDefaultDirty = kFieldSerializable | kFieldEditable | kFieldDirtyTrigger,
    kFieldTelemetry = kFieldReadOnly,
    kFieldPersistentState = kFieldSerializable | kFieldReadOnly,
};

struct FieldInfo {
    std::string name;
    std::string label;
    std::string tooltip;
    FieldType type = FieldType::Float;
    size_t offset = 0u;
    float minVal = -1000.0f;
    float maxVal = 1000.0f;
    float step = 0.05f;
    uint32_t flags = kFieldDefault;
    std::vector<std::string> enumNames;

    bool IsSerializable() const noexcept { return (flags & kFieldSerializable) != 0u; }
    bool IsEditable() const noexcept {
        return (flags & kFieldEditable) != 0u && (flags & kFieldReadOnly) == 0u;
    }
    bool IsReadOnly() const noexcept { return (flags & kFieldReadOnly) != 0u; }
    bool TriggersPostEdit() const noexcept { return (flags & kFieldDirtyTrigger) != 0u; }
};

struct ComponentTypeInfo {
    std::string name;
    std::string displayName;
    std::string category = "General";
    size_t sizeBytes = 0u;
    std::vector<FieldInfo> fields;

    // Type-erased ECS World binding hooks
    bool (*hasOnEntity)(const ecs::World&, ecs::EntityId) = nullptr;
    void* (*tryGetOnEntity)(ecs::World&, ecs::EntityId) = nullptr;
    const void* (*tryGetConstOnEntity)(const ecs::World&, ecs::EntityId) = nullptr;
    void* (*emplaceDefaultOnEntity)(ecs::World&, ecs::EntityId) = nullptr;
    void (*removeFromEntity)(ecs::World&, ecs::EntityId) = nullptr;
    void (*onPostEdit)(void* compPtr) = nullptr;
};

// E7: Zero-dependency C++20 Component Reflection Registry driving:
//  1) Generic component inspection / Editor Inspector automation
//  2) Generic JSON component serialization & deserialization (Undo/Redo + hot-reload state)
//  3) Runtime property access across the C-ABI boundary for hot-reloaded C++ .so gameplay modules
class ReflectionRegistry {
public:
    static ReflectionRegistry& Instance();

    void RegisterBuiltinComponents();
    void RegisterComponent(ComponentTypeInfo info);

    const ComponentTypeInfo* FindComponent(std::string_view name) const noexcept;
    const std::vector<ComponentTypeInfo>& GetComponents() const noexcept { return components_; }
    static const FieldInfo* FindField(const ComponentTypeInfo& comp,
                                      std::string_view fieldName) noexcept;

    // Low-level pointer field read/write
    static bool GetFieldBool(const void* compPtr, const FieldInfo& field, bool& outVal) noexcept;
    static bool SetFieldBool(void* compPtr, const FieldInfo& field, bool val) noexcept;
    static bool GetFieldInt(const void* compPtr, const FieldInfo& field, int32_t& outVal) noexcept;
    static bool SetFieldInt(void* compPtr, const FieldInfo& field, int32_t val) noexcept;
    static bool GetFieldFloat(const void* compPtr, const FieldInfo& field, float& outVal) noexcept;
    static bool SetFieldFloat(void* compPtr, const FieldInfo& field, float val) noexcept;
    static bool GetFieldVec3(const void* compPtr, const FieldInfo& field, Vec3& outVal) noexcept;
    static bool SetFieldVec3(void* compPtr, const FieldInfo& field, const Vec3& val) noexcept;
    static bool GetFieldString(const void* compPtr, const FieldInfo& field,
                               std::string& outVal);
    static bool SetFieldString(void* compPtr, const FieldInfo& field, std::string_view val);
    static std::string FormatFieldValue(const void* compPtr, const FieldInfo& field);

    // High-level entity property access by (componentName, fieldName) with automatic onPostEdit
    bool GetEntityBool(const ecs::World& world, ecs::EntityId entity,
                       std::string_view compName, std::string_view fieldName,
                       bool& outVal) const noexcept;
    bool SetEntityBool(ecs::World& world, ecs::EntityId entity,
                       std::string_view compName, std::string_view fieldName,
                       bool val) const noexcept;
    bool GetEntityFloat(const ecs::World& world, ecs::EntityId entity,
                        std::string_view compName, std::string_view fieldName,
                        float& outVal) const noexcept;
    bool SetEntityFloat(ecs::World& world, ecs::EntityId entity,
                        std::string_view compName, std::string_view fieldName,
                        float val) const noexcept;
    bool GetEntityVec3(const ecs::World& world, ecs::EntityId entity,
                       std::string_view compName, std::string_view fieldName,
                       Vec3& outVal) const noexcept;
    bool SetEntityVec3(ecs::World& world, ecs::EntityId entity,
                       std::string_view compName, std::string_view fieldName,
                       const Vec3& val) const noexcept;
    bool GetEntityString(const ecs::World& world, ecs::EntityId entity,
                         std::string_view compName, std::string_view fieldName,
                         std::string& outVal) const;
    bool SetEntityString(ecs::World& world, ecs::EntityId entity,
                         std::string_view compName, std::string_view fieldName,
                         std::string_view val) const;

    // Generic reflected component JSON serialization / deserialization & diff (Undo/Redo, Prefab overrides)
    static std::string SerializeFieldJson(const FieldInfo& field, const void* compPtr);
    static bool FieldsEqual(const FieldInfo& field, const void* aPtr,
                            const void* bPtr) noexcept;
    static std::string ComputeComponentDiffJson(const ComponentTypeInfo& comp, const void* basePtr,
                                                const void* targetPtr);
    static std::string SerializeComponentJson(const ComponentTypeInfo& comp, const void* compPtr);
    static bool DeserializeComponentJson(const ComponentTypeInfo& comp, void* compPtr,
                                         std::string_view json, std::string* outErr = nullptr);

    // Returns all reflected component descriptors currently attached to an entity
    std::vector<const ComponentTypeInfo*> GetEntityComponents(const ecs::World& world,
                                                              ecs::EntityId entity) const;

private:
    ReflectionRegistry() = default;
    std::vector<ComponentTypeInfo> components_;
    bool builtinsRegistered_ = false;
};

// Lightweight component reflection macros (ENG 4.7)
#define ENG_REFLECT_COMPONENT_BEGIN(Type, DisplayName, Category)                                  \
    do {                                                                                          \
        using ReflectCompT = Type;                                                                \
        ::engine::reflect::ComponentTypeInfo _ci{};                                               \
        _ci.name = #Type;                                                                         \
        _ci.displayName = (DisplayName);                                                          \
        _ci.category = (Category);                                                                \
        _ci.sizeBytes = sizeof(Type);                                                             \
        _ci.hasOnEntity = [](const ::engine::ecs::World& w, ::engine::ecs::EntityId e) -> bool {  \
            return w.Has<Type>(e);                                                                \
        };                                                                                        \
        _ci.tryGetOnEntity = [](::engine::ecs::World& w, ::engine::ecs::EntityId e) -> void* {    \
            return w.TryGet<Type>(e);                                                             \
        };                                                                                        \
        _ci.tryGetConstOnEntity = [](const ::engine::ecs::World& w,                               \
                                     ::engine::ecs::EntityId e) -> const void* {                  \
            return w.TryGet<Type>(e);                                                             \
        };                                                                                        \
        _ci.emplaceDefaultOnEntity = [](::engine::ecs::World& w,                                  \
                                        ::engine::ecs::EntityId e) -> void* {                     \
            if (auto* existing = w.TryGet<Type>(e)) return existing;                              \
            return &w.Emplace<Type>(e);                                                           \
        };                                                                                        \
        _ci.removeFromEntity = [](::engine::ecs::World& w, ::engine::ecs::EntityId e) {           \
            w.Remove<Type>(e);                                                                    \
        };

#define ENG_REFLECT_POST_EDIT(Fn) _ci.onPostEdit = (Fn);

#define ENG_REFLECT_FIELD(Member, Label, TypeEnum, Flags)                                         \
    _ci.fields.push_back(::engine::reflect::FieldInfo{                                            \
        #Member, (Label), {}, (TypeEnum), offsetof(ReflectCompT, Member), -1000.0f, 1000.0f,      \
        0.05f, (Flags), {}});

#define ENG_REFLECT_RANGE(Member, Label, TypeEnum, MinV, MaxV, StepV, Flags)                      \
    _ci.fields.push_back(::engine::reflect::FieldInfo{                                            \
        #Member, (Label), {}, (TypeEnum), offsetof(ReflectCompT, Member), (MinV), (MaxV),         \
        (StepV), (Flags), {}});

#define ENG_REFLECT_ENUM(Member, Label, TypeEnum, Flags, ...)                                     \
    _ci.fields.push_back(::engine::reflect::FieldInfo{                                            \
        #Member, (Label), {}, (TypeEnum), offsetof(ReflectCompT, Member), 0.0f, 16.0f, 1.0f,      \
        (Flags), std::vector<std::string>{__VA_ARGS__}});

#define ENG_REFLECT_COMPONENT_END(Registry)                                                       \
    (Registry).RegisterComponent(std::move(_ci));                                                 \
    }                                                                                             \
    while (false)

}  // namespace engine::reflect
