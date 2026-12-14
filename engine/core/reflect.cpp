#include "engine/core/reflect.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "engine/ecs/components.h"
#include "engine/ecs/world.h"

namespace engine::reflect {

namespace {

std::string EscapeJson(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8u);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

std::string FmtFloat(float v) {
    if (!std::isfinite(v)) return "0.0";
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "%.6g", static_cast<double>(v));
    return std::string(buf);
}

struct MiniJsonReader {
    std::string_view src;
    size_t pos = 0u;

    void SkipWs() {
        while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) ++pos;
    }
    bool Consume(char ch) {
        SkipWs();
        if (pos < src.size() && src[pos] == ch) {
            ++pos;
            return true;
        }
        return false;
    }
    char Peek() {
        SkipWs();
        return (pos < src.size()) ? src[pos] : '\0';
    }
    bool ReadString(std::string& out) {
        SkipWs();
        if (pos >= src.size() || src[pos] != '"') return false;
        ++pos;
        out.clear();
        while (pos < src.size()) {
            const char c = src[pos++];
            if (c == '"') return true;
            if (c == '\\' && pos < src.size()) {
                const char e = src[pos++];
                if (e == 'n') out.push_back('\n');
                else if (e == 'r') out.push_back('\r');
                else if (e == 't') out.push_back('\t');
                else out.push_back(e);
            } else {
                out.push_back(c);
            }
        }
        return false;
    }
    bool ReadBool(bool& out) {
        SkipWs();
        if (src.substr(pos, 4u) == "true") {
            pos += 4u;
            out = true;
            return true;
        }
        if (src.substr(pos, 5u) == "false") {
            pos += 5u;
            out = false;
            return true;
        }
        return false;
    }
    bool ReadDouble(double& out) {
        SkipWs();
        if (pos >= src.size()) return false;
        const size_t start = pos;
        if (src[pos] == '-' || src[pos] == '+') ++pos;
        bool digit = false;
        while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
            digit = true;
            ++pos;
        }
        if (pos < src.size() && src[pos] == '.') {
            ++pos;
            while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
                digit = true;
                ++pos;
            }
        }
        if (!digit) return false;
        if (pos < src.size() && (src[pos] == 'e' || src[pos] == 'E')) {
            ++pos;
            if (pos < src.size() && (src[pos] == '-' || src[pos] == '+')) ++pos;
            while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) ++pos;
        }
        const std::string token(src.substr(start, pos - start));
        char* endp = nullptr;
        out = std::strtod(token.c_str(), &endp);
        return endp != token.c_str();
    }
    bool ReadFloatArray(float* dst, size_t n) {
        if (!Consume('[')) return false;
        for (size_t i = 0u; i < n; ++i) {
            if (i > 0u && !Consume(',')) return false;
            double v = 0.0;
            if (!ReadDouble(v)) return false;
            dst[i] = static_cast<float>(v);
        }
        return Consume(']');
    }
    bool SkipValue() {
        const char c = Peek();
        if (c == '"') {
            std::string dummy;
            return ReadString(dummy);
        }
        if (c == '{') {
            ++pos;
            if (Consume('}')) return true;
            while (true) {
                std::string k;
                if (!ReadString(k) || !Consume(':') || !SkipValue()) return false;
                if (Consume(',')) continue;
                return Consume('}');
            }
        }
        if (c == '[') {
            ++pos;
            if (Consume(']')) return true;
            while (true) {
                if (!SkipValue()) return false;
                if (Consume(',')) continue;
                return Consume(']');
            }
        }
        if (c == 't' || c == 'f') {
            bool b = false;
            return ReadBool(b);
        }
        if (src.substr(pos, 4u) == "null") {
            pos += 4u;
            return true;
        }
        double d = 0.0;
        return ReadDouble(d);
    }
};

}  // namespace

ReflectionRegistry& ReflectionRegistry::Instance() {
    static ReflectionRegistry sRegistry;
    if (!sRegistry.builtinsRegistered_) {
        sRegistry.RegisterBuiltinComponents();
    }
    return sRegistry;
}

void ReflectionRegistry::RegisterComponent(ComponentTypeInfo info) {
    for (auto& existing : components_) {
        if (existing.name == info.name) {
            existing = std::move(info);
            return;
        }
    }
    components_.push_back(std::move(info));
}

const ComponentTypeInfo* ReflectionRegistry::FindComponent(std::string_view name) const noexcept {
    for (const auto& c : components_) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

const FieldInfo* ReflectionRegistry::FindField(const ComponentTypeInfo& comp,
                                               std::string_view fieldName) noexcept {
    for (const auto& f : comp.fields) {
        if (f.name == fieldName) return &f;
    }
    return nullptr;
}

bool ReflectionRegistry::GetFieldBool(const void* compPtr, const FieldInfo& field,
                                      bool& outVal) noexcept {
    if (!compPtr || field.type != FieldType::Bool) return false;
    const auto* base = static_cast<const uint8_t*>(compPtr);
    std::memcpy(&outVal, base + field.offset, sizeof(bool));
    return true;
}

bool ReflectionRegistry::SetFieldBool(void* compPtr, const FieldInfo& field, bool val) noexcept {
    if (!compPtr || field.type != FieldType::Bool) return false;
    auto* base = static_cast<uint8_t*>(compPtr);
    std::memcpy(base + field.offset, &val, sizeof(bool));
    return true;
}

bool ReflectionRegistry::GetFieldInt(const void* compPtr, const FieldInfo& field,
                                     int32_t& outVal) noexcept {
    if (!compPtr) return false;
    const auto* base = static_cast<const uint8_t*>(compPtr);
    switch (field.type) {
        case FieldType::Int32: {
            std::memcpy(&outVal, base + field.offset, sizeof(int32_t));
            return true;
        }
        case FieldType::UInt32:
        case FieldType::EnumU32: {
            uint32_t u = 0u;
            std::memcpy(&u, base + field.offset, sizeof(uint32_t));
            outVal = static_cast<int32_t>(u);
            return true;
        }
        case FieldType::UInt8:
        case FieldType::EnumU8: {
            uint8_t u = 0u;
            std::memcpy(&u, base + field.offset, sizeof(uint8_t));
            outVal = static_cast<int32_t>(u);
            return true;
        }
        case FieldType::Bool: {
            bool b = false;
            std::memcpy(&b, base + field.offset, sizeof(bool));
            outVal = b ? 1 : 0;
            return true;
        }
        default:
            return false;
    }
}

bool ReflectionRegistry::SetFieldInt(void* compPtr, const FieldInfo& field, int32_t val) noexcept {
    if (!compPtr) return false;
    auto* base = static_cast<uint8_t*>(compPtr);
    switch (field.type) {
        case FieldType::Int32: {
            std::memcpy(base + field.offset, &val, sizeof(int32_t));
            return true;
        }
        case FieldType::UInt32:
        case FieldType::EnumU32: {
            const uint32_t u = static_cast<uint32_t>(std::max<int32_t>(0, val));
            std::memcpy(base + field.offset, &u, sizeof(uint32_t));
            return true;
        }
        case FieldType::UInt8:
        case FieldType::EnumU8: {
            const uint8_t u = static_cast<uint8_t>(std::clamp<int32_t>(val, 0, 255));
            std::memcpy(base + field.offset, &u, sizeof(uint8_t));
            return true;
        }
        case FieldType::Bool: {
            const bool b = (val != 0);
            std::memcpy(base + field.offset, &b, sizeof(bool));
            return true;
        }
        default:
            return false;
    }
}

bool ReflectionRegistry::GetFieldFloat(const void* compPtr, const FieldInfo& field,
                                       float& outVal) noexcept {
    if (!compPtr) return false;
    const auto* base = static_cast<const uint8_t*>(compPtr);
    if (field.type == FieldType::Float) {
        std::memcpy(&outVal, base + field.offset, sizeof(float));
        return true;
    }
    int32_t iv = 0;
    if (GetFieldInt(compPtr, field, iv)) {
        outVal = static_cast<float>(iv);
        return true;
    }
    return false;
}

bool ReflectionRegistry::SetFieldFloat(void* compPtr, const FieldInfo& field, float val) noexcept {
    if (!compPtr) return false;
    auto* base = static_cast<uint8_t*>(compPtr);
    if (field.type == FieldType::Float) {
        std::memcpy(base + field.offset, &val, sizeof(float));
        return true;
    }
    return SetFieldInt(compPtr, field, static_cast<int32_t>(std::lround(val)));
}

bool ReflectionRegistry::GetFieldVec3(const void* compPtr, const FieldInfo& field,
                                      Vec3& outVal) noexcept {
    if (!compPtr) return false;
    const auto* base = static_cast<const uint8_t*>(compPtr);
    if (field.type == FieldType::Vec3) {
        std::memcpy(&outVal, base + field.offset, sizeof(Vec3));
        return true;
    }
    if (field.type == FieldType::Color3 || field.type == FieldType::Color4) {
        float c[3]{};
        std::memcpy(c, base + field.offset, sizeof(c));
        outVal = {c[0], c[1], c[2]};
        return true;
    }
    return false;
}

bool ReflectionRegistry::SetFieldVec3(void* compPtr, const FieldInfo& field,
                                      const Vec3& val) noexcept {
    if (!compPtr) return false;
    auto* base = static_cast<uint8_t*>(compPtr);
    if (field.type == FieldType::Vec3) {
        std::memcpy(base + field.offset, &val, sizeof(Vec3));
        return true;
    }
    if (field.type == FieldType::Color3 || field.type == FieldType::Color4) {
        const float c[3] = {val.x, val.y, val.z};
        std::memcpy(base + field.offset, c, sizeof(c));
        return true;
    }
    return false;
}

bool ReflectionRegistry::GetFieldString(const void* compPtr, const FieldInfo& field,
                                        std::string& outVal) {
    if (!compPtr || field.type != FieldType::String) return false;
    const auto* base = static_cast<const uint8_t*>(compPtr);
    const auto* strPtr = reinterpret_cast<const std::string*>(base + field.offset);
    outVal = *strPtr;
    return true;
}

bool ReflectionRegistry::SetFieldString(void* compPtr, const FieldInfo& field,
                                        std::string_view val) {
    if (!compPtr || field.type != FieldType::String) return false;
    auto* base = static_cast<uint8_t*>(compPtr);
    auto* strPtr = reinterpret_cast<std::string*>(base + field.offset);
    *strPtr = std::string(val);
    return true;
}

std::string ReflectionRegistry::FormatFieldValue(const void* compPtr, const FieldInfo& field) {
    if (!compPtr) return {};
    const auto* base = static_cast<const uint8_t*>(compPtr);
    char buf[96]{};
    switch (field.type) {
        case FieldType::Bool: {
            bool b = false;
            std::memcpy(&b, base + field.offset, sizeof(bool));
            return b ? "TRUE" : "FALSE";
        }
        case FieldType::Int32: {
            int32_t v = 0;
            std::memcpy(&v, base + field.offset, sizeof(int32_t));
            std::snprintf(buf, sizeof(buf), "%d", v);
            return buf;
        }
        case FieldType::UInt32: {
            uint32_t v = 0u;
            std::memcpy(&v, base + field.offset, sizeof(uint32_t));
            std::snprintf(buf, sizeof(buf), "%u", v);
            return buf;
        }
        case FieldType::UInt8: {
            uint8_t v = 0u;
            std::memcpy(&v, base + field.offset, sizeof(uint8_t));
            std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(v));
            return buf;
        }
        case FieldType::EnumU8:
        case FieldType::EnumU32: {
            int32_t idx = 0;
            (void)GetFieldInt(compPtr, field, idx);
            if (idx >= 0 && static_cast<size_t>(idx) < field.enumNames.size()) {
                return field.enumNames[static_cast<size_t>(idx)];
            }
            std::snprintf(buf, sizeof(buf), "%d", idx);
            return buf;
        }
        case FieldType::Float: {
            float f = 0.0f;
            std::memcpy(&f, base + field.offset, sizeof(float));
            std::snprintf(buf, sizeof(buf), "%.3f", static_cast<double>(f));
            return buf;
        }
        case FieldType::Vec3:
        case FieldType::Color3: {
            Vec3 v{};
            (void)GetFieldVec3(compPtr, field, v);
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f, %.2f)", static_cast<double>(v.x),
                          static_cast<double>(v.y), static_cast<double>(v.z));
            return buf;
        }
        case FieldType::Color4: {
            float c[4]{};
            std::memcpy(c, base + field.offset, sizeof(c));
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f, %.2f, %.2f)", static_cast<double>(c[0]),
                          static_cast<double>(c[1]), static_cast<double>(c[2]),
                          static_cast<double>(c[3]));
            return buf;
        }
        case FieldType::Quat: {
            Quat q{};
            std::memcpy(&q, base + field.offset, sizeof(Quat));
            std::snprintf(buf, sizeof(buf), "(%.2f, %.2f, %.2f, %.2f)", static_cast<double>(q.x),
                          static_cast<double>(q.y), static_cast<double>(q.z),
                          static_cast<double>(q.w));
            return buf;
        }
        case FieldType::String: {
            std::string s;
            (void)GetFieldString(compPtr, field, s);
            return s;
        }
    }
    return {};
}

bool ReflectionRegistry::GetEntityBool(const ecs::World& world, ecs::EntityId entity,
                                       std::string_view compName, std::string_view fieldName,
                                       bool& outVal) const noexcept {
    const auto* ci = FindComponent(compName);
    if (!ci || !ci->tryGetConstOnEntity) return false;
    const auto* fi = FindField(*ci, fieldName);
    if (!fi) return false;
    return GetFieldBool(ci->tryGetConstOnEntity(world, entity), *fi, outVal);
}

bool ReflectionRegistry::SetEntityBool(ecs::World& world, ecs::EntityId entity,
                                       std::string_view compName, std::string_view fieldName,
                                       bool val) const noexcept {
    const auto* ci = FindComponent(compName);
    if (!ci || !ci->tryGetOnEntity) return false;
    const auto* fi = FindField(*ci, fieldName);
    if (!fi) return false;
    void* ptr = ci->tryGetOnEntity(world, entity);
    if (!SetFieldBool(ptr, *fi, val)) return false;
    if (ci->onPostEdit && fi->TriggersPostEdit()) ci->onPostEdit(ptr);
    return true;
}

bool ReflectionRegistry::GetEntityFloat(const ecs::World& world, ecs::EntityId entity,
                                        std::string_view compName, std::string_view fieldName,
                                        float& outVal) const noexcept {
    const auto* ci = FindComponent(compName);
    if (!ci || !ci->tryGetConstOnEntity) return false;
    const auto* fi = FindField(*ci, fieldName);
    if (!fi) return false;
    return GetFieldFloat(ci->tryGetConstOnEntity(world, entity), *fi, outVal);
}

bool ReflectionRegistry::SetEntityFloat(ecs::World& world, ecs::EntityId entity,
                                        std::string_view compName, std::string_view fieldName,
                                        float val) const noexcept {
    const auto* ci = FindComponent(compName);
    if (!ci || !ci->tryGetOnEntity) return false;
    const auto* fi = FindField(*ci, fieldName);
    if (!fi) return false;
    void* ptr = ci->tryGetOnEntity(world, entity);
    if (!SetFieldFloat(ptr, *fi, val)) return false;
    if (ci->onPostEdit && fi->TriggersPostEdit()) ci->onPostEdit(ptr);
    return true;
}

bool ReflectionRegistry::GetEntityVec3(const ecs::World& world, ecs::EntityId entity,
                                       std::string_view compName, std::string_view fieldName,
                                       Vec3& outVal) const noexcept {
    const auto* ci = FindComponent(compName);
    if (!ci || !ci->tryGetConstOnEntity) return false;
    const auto* fi = FindField(*ci, fieldName);
    if (!fi) return false;
    return GetFieldVec3(ci->tryGetConstOnEntity(world, entity), *fi, outVal);
}

bool ReflectionRegistry::SetEntityVec3(ecs::World& world, ecs::EntityId entity,
                                       std::string_view compName, std::string_view fieldName,
                                       const Vec3& val) const noexcept {
    const auto* ci = FindComponent(compName);
    if (!ci || !ci->tryGetOnEntity) return false;
    const auto* fi = FindField(*ci, fieldName);
    if (!fi) return false;
    void* ptr = ci->tryGetOnEntity(world, entity);
    if (!SetFieldVec3(ptr, *fi, val)) return false;
    if (ci->onPostEdit && fi->TriggersPostEdit()) ci->onPostEdit(ptr);
    return true;
}

bool ReflectionRegistry::GetEntityString(const ecs::World& world, ecs::EntityId entity,
                                         std::string_view compName, std::string_view fieldName,
                                         std::string& outVal) const {
    const auto* ci = FindComponent(compName);
    if (!ci || !ci->tryGetConstOnEntity) return false;
    const auto* fi = FindField(*ci, fieldName);
    if (!fi) return false;
    return GetFieldString(ci->tryGetConstOnEntity(world, entity), *fi, outVal);
}

bool ReflectionRegistry::SetEntityString(ecs::World& world, ecs::EntityId entity,
                                         std::string_view compName, std::string_view fieldName,
                                         std::string_view val) const {
    const auto* ci = FindComponent(compName);
    if (!ci || !ci->tryGetOnEntity) return false;
    const auto* fi = FindField(*ci, fieldName);
    if (!fi) return false;
    void* ptr = ci->tryGetOnEntity(world, entity);
    if (!SetFieldString(ptr, *fi, val)) return false;
    if (ci->onPostEdit && fi->TriggersPostEdit()) ci->onPostEdit(ptr);
    return true;
}

std::string ReflectionRegistry::SerializeFieldJson(const FieldInfo& f, const void* compPtr) {
    if (!compPtr) return "null";
    const auto* base = static_cast<const uint8_t*>(compPtr);
    std::ostringstream os;
    switch (f.type) {
        case FieldType::Bool: {
            bool b = false;
            std::memcpy(&b, base + f.offset, sizeof(bool));
            os << (b ? "true" : "false");
            break;
        }
        case FieldType::Int32: {
            int32_t v = 0;
            std::memcpy(&v, base + f.offset, sizeof(int32_t));
            os << v;
            break;
        }
        case FieldType::UInt32:
        case FieldType::EnumU32: {
            uint32_t v = 0u;
            std::memcpy(&v, base + f.offset, sizeof(uint32_t));
            os << v;
            break;
        }
        case FieldType::UInt8:
        case FieldType::EnumU8: {
            uint8_t v = 0u;
            std::memcpy(&v, base + f.offset, sizeof(uint8_t));
            os << static_cast<uint32_t>(v);
            break;
        }
        case FieldType::Float: {
            float v = 0.0f;
            std::memcpy(&v, base + f.offset, sizeof(float));
            os << FmtFloat(v);
            break;
        }
        case FieldType::Vec3:
        case FieldType::Color3: {
            Vec3 v{};
            (void)GetFieldVec3(compPtr, f, v);
            os << "[" << FmtFloat(v.x) << "," << FmtFloat(v.y) << "," << FmtFloat(v.z) << "]";
            break;
        }
        case FieldType::Color4: {
            float c[4]{};
            std::memcpy(c, base + f.offset, sizeof(c));
            os << "[" << FmtFloat(c[0]) << "," << FmtFloat(c[1]) << "," << FmtFloat(c[2]) << ","
               << FmtFloat(c[3]) << "]";
            break;
        }
        case FieldType::Quat: {
            Quat q{};
            std::memcpy(&q, base + f.offset, sizeof(Quat));
            os << "[" << FmtFloat(q.x) << "," << FmtFloat(q.y) << "," << FmtFloat(q.z) << ","
               << FmtFloat(q.w) << "]";
            break;
        }
        case FieldType::String: {
            std::string s;
            (void)GetFieldString(compPtr, f, s);
            os << "\"" << EscapeJson(s) << "\"";
            break;
        }
    }
    return os.str();
}

bool ReflectionRegistry::FieldsEqual(const FieldInfo& f, const void* aPtr,
                                     const void* bPtr) noexcept {
    if (!aPtr || !bPtr) return aPtr == bPtr;
    const auto* a = static_cast<const uint8_t*>(aPtr);
    const auto* b = static_cast<const uint8_t*>(bPtr);
    constexpr float kEps = 1e-4f;
    switch (f.type) {
        case FieldType::Bool: {
            bool va = false, vb = false;
            std::memcpy(&va, a + f.offset, sizeof(bool));
            std::memcpy(&vb, b + f.offset, sizeof(bool));
            return va == vb;
        }
        case FieldType::Int32: {
            int32_t va = 0, vb = 0;
            std::memcpy(&va, a + f.offset, sizeof(int32_t));
            std::memcpy(&vb, b + f.offset, sizeof(int32_t));
            return va == vb;
        }
        case FieldType::UInt32:
        case FieldType::EnumU32: {
            uint32_t va = 0u, vb = 0u;
            std::memcpy(&va, a + f.offset, sizeof(uint32_t));
            std::memcpy(&vb, b + f.offset, sizeof(uint32_t));
            return va == vb;
        }
        case FieldType::UInt8:
        case FieldType::EnumU8: {
            uint8_t va = 0u, vb = 0u;
            std::memcpy(&va, a + f.offset, sizeof(uint8_t));
            std::memcpy(&vb, b + f.offset, sizeof(uint8_t));
            return va == vb;
        }
        case FieldType::Float: {
            float va = 0.0f, vb = 0.0f;
            std::memcpy(&va, a + f.offset, sizeof(float));
            std::memcpy(&vb, b + f.offset, sizeof(float));
            return std::fabs(va - vb) <= kEps;
        }
        case FieldType::Vec3:
        case FieldType::Color3: {
            Vec3 va{}, vb{};
            (void)GetFieldVec3(aPtr, f, va);
            (void)GetFieldVec3(bPtr, f, vb);
            return std::fabs(va.x - vb.x) <= kEps && std::fabs(va.y - vb.y) <= kEps &&
                   std::fabs(va.z - vb.z) <= kEps;
        }
        case FieldType::Color4: {
            float ca[4]{}, cb[4]{};
            std::memcpy(ca, a + f.offset, sizeof(ca));
            std::memcpy(cb, b + f.offset, sizeof(cb));
            return std::fabs(ca[0] - cb[0]) <= kEps && std::fabs(ca[1] - cb[1]) <= kEps &&
                   std::fabs(ca[2] - cb[2]) <= kEps && std::fabs(ca[3] - cb[3]) <= kEps;
        }
        case FieldType::Quat: {
            Quat qa{}, qb{};
            std::memcpy(&qa, a + f.offset, sizeof(Quat));
            std::memcpy(&qb, b + f.offset, sizeof(Quat));
            return std::fabs(qa.x - qb.x) <= kEps && std::fabs(qa.y - qb.y) <= kEps &&
                   std::fabs(qa.z - qb.z) <= kEps && std::fabs(qa.w - qb.w) <= kEps;
        }
        case FieldType::String: {
            const auto* sa = reinterpret_cast<const std::string*>(a + f.offset);
            const auto* sb = reinterpret_cast<const std::string*>(b + f.offset);
            return *sa == *sb;
        }
    }
    return false;
}

std::string ReflectionRegistry::ComputeComponentDiffJson(const ComponentTypeInfo& comp,
                                                         const void* basePtr,
                                                         const void* targetPtr) {
    if (!basePtr || !targetPtr) return "{}";
    std::ostringstream os;
    os << "{";
    bool first = true;
    for (const auto& f : comp.fields) {
        if (!f.IsSerializable()) continue;
        if (FieldsEqual(f, basePtr, targetPtr)) continue;
        if (!first) os << ",";
        first = false;
        os << "\"" << EscapeJson(f.name) << "\":" << SerializeFieldJson(f, targetPtr);
    }
    os << "}";
    return os.str();
}

std::string ReflectionRegistry::SerializeComponentJson(const ComponentTypeInfo& comp,
                                                       const void* compPtr) {
    if (!compPtr) return "{}";
    std::ostringstream os;
    os << "{";
    bool first = true;
    for (const auto& f : comp.fields) {
        if (!f.IsSerializable()) continue;
        if (!first) os << ",";
        first = false;
        os << "\"" << EscapeJson(f.name) << "\":" << SerializeFieldJson(f, compPtr);
    }
    os << "}";
    return os.str();
}

bool ReflectionRegistry::DeserializeComponentJson(const ComponentTypeInfo& comp, void* compPtr,
                                                  std::string_view json, std::string* outErr) {
    if (!compPtr) {
        if (outErr) *outErr = "Null component pointer";
        return false;
    }
    MiniJsonReader r{json, 0u};
    if (!r.Consume('{')) {
        if (outErr) *outErr = "Expected JSON object";
        return false;
    }
    if (r.Consume('}')) {
        if (comp.onPostEdit) comp.onPostEdit(compPtr);
        return true;
    }

    auto* base = static_cast<uint8_t*>(compPtr);
    while (true) {
        std::string key;
        if (!r.ReadString(key) || !r.Consume(':')) {
            if (outErr) *outErr = "Malformed JSON key";
            return false;
        }
        const FieldInfo* f = FindField(comp, key);
        if (!f) {
            if (!r.SkipValue()) {
                if (outErr) *outErr = "Failed to skip unknown field";
                return false;
            }
        } else {
            switch (f->type) {
                case FieldType::Bool: {
                    bool b = false;
                    if (!r.ReadBool(b)) return false;
                    std::memcpy(base + f->offset, &b, sizeof(bool));
                    break;
                }
                case FieldType::Int32:
                case FieldType::UInt32:
                case FieldType::UInt8:
                case FieldType::EnumU8:
                case FieldType::EnumU32: {
                    double d = 0.0;
                    if (!r.ReadDouble(d)) return false;
                    (void)SetFieldInt(compPtr, *f, static_cast<int32_t>(std::llround(d)));
                    break;
                }
                case FieldType::Float: {
                    double d = 0.0;
                    if (!r.ReadDouble(d)) return false;
                    const float fv = static_cast<float>(d);
                    std::memcpy(base + f->offset, &fv, sizeof(float));
                    break;
                }
                case FieldType::Vec3:
                case FieldType::Color3: {
                    float a[3]{};
                    if (!r.ReadFloatArray(a, 3u)) return false;
                    (void)SetFieldVec3(compPtr, *f, {a[0], a[1], a[2]});
                    break;
                }
                case FieldType::Color4: {
                    float a[4]{};
                    if (!r.ReadFloatArray(a, 4u)) return false;
                    std::memcpy(base + f->offset, a, sizeof(a));
                    break;
                }
                case FieldType::Quat: {
                    float a[4]{};
                    if (!r.ReadFloatArray(a, 4u)) return false;
                    const Quat q{a[0], a[1], a[2], a[3]};
                    std::memcpy(base + f->offset, &q, sizeof(Quat));
                    break;
                }
                case FieldType::String: {
                    std::string s;
                    if (!r.ReadString(s)) return false;
                    (void)SetFieldString(compPtr, *f, s);
                    break;
                }
            }
        }
        if (r.Consume(',')) continue;
        if (!r.Consume('}')) {
            if (outErr) *outErr = "Unclosed JSON object";
            return false;
        }
        break;
    }

    if (comp.onPostEdit) comp.onPostEdit(compPtr);
    return true;
}

std::vector<const ComponentTypeInfo*> ReflectionRegistry::GetEntityComponents(
    const ecs::World& world, ecs::EntityId entity) const {
    std::vector<const ComponentTypeInfo*> out;
    if (!world.IsAlive(entity)) return out;
    for (const auto& ci : components_) {
        if (ci.hasOnEntity && ci.hasOnEntity(world, entity)) {
            out.push_back(&ci);
        }
    }
    return out;
}

void ReflectionRegistry::RegisterBuiltinComponents() {
    if (builtinsRegistered_) return;
    builtinsRegistered_ = true;

    using namespace engine::ecs;

    ENG_REFLECT_COMPONENT_BEGIN(TagComponent, "TAG", "Core")
        ENG_REFLECT_FIELD(name, "NAME", FieldType::String, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(TransformComponent, "TRANSFORM", "Core")
        ENG_REFLECT_RANGE(position, "POSITION", FieldType::Vec3, -100.0f, 100.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_FIELD(rotation, "ROTATION", FieldType::Quat, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(scale, "SCALE", FieldType::Vec3, 0.05f, 20.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_POST_EDIT([](void* p) {
            static_cast<TransformComponent*>(p)->dirty = true;
        })
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(MeshRendererComponent, "MESH RENDERER", "Rendering")
        ENG_REFLECT_ENUM(meshId, "PRIMITIVE", FieldType::EnumU32, kFieldDefaultDirty,
                         "Cube", "Sphere", "Cylinder", "Plane")
        ENG_REFLECT_RANGE(materialSlot, "MATERIAL", FieldType::UInt32, 0.0f, 3.0f, 1.0f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(color, "COLOR", FieldType::Color4, 0.0f, 1.0f, 0.02f, kFieldDefaultDirty)
        ENG_REFLECT_FIELD(visible, "VISIBLE", FieldType::Bool, kFieldDefaultDirty)
        ENG_REFLECT_FIELD(meshAssetPath, "GLTF ASSET", FieldType::String, kFieldDefaultDirty)
        ENG_REFLECT_POST_EDIT([](void* p) {
            static_cast<MeshRendererComponent*>(p)->dirty = true;
        })
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(LightComponent, "LIGHT", "Rendering")
        ENG_REFLECT_ENUM(kind, "KIND", FieldType::EnumU32, kFieldDefault, "Point", "Spot")
        ENG_REFLECT_RANGE(color, "COLOR", FieldType::Color3, 0.0f, 1.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(intensity, "INTENSITY", FieldType::Float, 0.0f, 50.0f, 0.25f, kFieldDefault)
        ENG_REFLECT_RANGE(range, "RANGE", FieldType::Float, 1.0f, 60.0f, 0.5f, kFieldDefault)
        ENG_REFLECT_RANGE(innerConeDeg, "INNER CONE", FieldType::Float, 5.0f, 75.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_RANGE(outerConeDeg, "OUTER CONE", FieldType::Float, 10.0f, 89.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(CameraComponent, "CAMERA", "Rendering")
        ENG_REFLECT_RANGE(fovYDeg, "FOV Y", FieldType::Float, 25.0f, 110.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_RANGE(nearZ, "NEAR Z", FieldType::Float, 0.05f, 5.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(farZ, "FAR Z", FieldType::Float, 20.0f, 2000.0f, 10.0f, kFieldDefault)
        ENG_REFLECT_FIELD(primary, "PRIMARY", FieldType::Bool, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(AtmosphereComponent, "ATMOSPHERE", "Environment")
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefaultDirty)
        ENG_REFLECT_FIELD(cloudsEnabled, "CLOUDS", FieldType::Bool, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(sunAzimuthDeg, "SUN AZIMUTH", FieldType::Float, 0.0f, 360.0f, 1.0f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(sunElevationDeg, "SUN ELEV", FieldType::Float, -18.0f, 85.0f, 0.5f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(cloudCoverage, "CLOUD COV", FieldType::Float, 0.0f, 1.0f, 0.02f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(cloudDensity, "CLOUD DENS", FieldType::Float, 0.0f, 3.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(cloudWindSpeed, "CLOUD WIND", FieldType::Float, 0.0f, 5.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_FIELD(timeOfDayCycle, "DAY CYCLE", FieldType::Bool, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(timeOfDaySpeed, "DAY SPEED", FieldType::Float, 0.0f, 30.0f, 0.25f, kFieldDefaultDirty)
        ENG_REFLECT_POST_EDIT([](void* p) {
            static_cast<AtmosphereComponent*>(p)->dirty = true;
        })
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(OceanComponent, "FFT OCEAN", "Environment")
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(waterLevel, "WATER LEVEL", FieldType::Float, -5.0f, 5.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(windSpeed, "WIND SPEED", FieldType::Float, 2.0f, 30.0f, 0.25f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(choppiness, "CHOPPINESS", FieldType::Float, 0.0f, 2.5f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(waveAmplitude, "WAVE AMP", FieldType::Float, 0.1f, 3.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(turbidity, "TURBIDITY", FieldType::Float, 0.0f, 3.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_POST_EDIT([](void* p) {
            static_cast<OceanComponent*>(p)->dirty = true;
        })
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(RigidBodyComponent, "RIGID BODY", "Physics")
        ENG_REFLECT_ENUM(motionType, "MOTION", FieldType::EnumU8, kFieldDefaultDirty,
                         "Static", "Dynamic", "Kinematic")
        ENG_REFLECT_RANGE(mass, "MASS", FieldType::Float, 0.1f, 5000.0f, 1.0f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(linearDamping, "LIN DAMP", FieldType::Float, 0.0f, 5.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(angularDamping, "ANG DAMP", FieldType::Float, 0.0f, 5.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(restitution, "RESTITUTION", FieldType::Float, 0.0f, 1.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(friction, "FRICTION", FieldType::Float, 0.0f, 2.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(gravityScale, "GRAV SCALE", FieldType::Float, -2.0f, 3.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_FIELD(lockRotation, "LOCK ROT", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(allowSleep, "ALLOW SLEEP", FieldType::Bool, kFieldDefaultDirty)
        ENG_REFLECT_FIELD(linearVelocity, "LIN VEL", FieldType::Vec3, kFieldPersistentState)
        ENG_REFLECT_FIELD(sleeping, "SLEEPING", FieldType::Bool, kFieldTelemetry)
        ENG_REFLECT_POST_EDIT([](void* p) {
            static_cast<RigidBodyComponent*>(p)->WakeUp();
        })
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(ColliderComponent, "COLLIDER", "Physics")
        ENG_REFLECT_ENUM(shape, "SHAPE", FieldType::EnumU8, kFieldDefault,
                         "Box", "Sphere", "Capsule", "StaticMesh", "HeightField")
        ENG_REFLECT_RANGE(halfExtents, "HALF EXT", FieldType::Vec3, 0.05f, 10.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(radius, "RADIUS", FieldType::Float, 0.05f, 5.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(halfHeight, "HALF HEIGHT", FieldType::Float, 0.05f, 5.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_FIELD(isTrigger, "TRIGGER", FieldType::Bool, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(BuoyancyComponent, "OCEAN BUOYANCY", "Physics")
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(waterDensity, "DENSITY", FieldType::Float, 200.0f, 2500.0f, 10.0f, kFieldDefault)
        ENG_REFLECT_RANGE(volumeScale, "VOL SCALE", FieldType::Float, 0.2f, 3.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(linearWaterDrag, "LIN DRAG", FieldType::Float, 0.0f, 10.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(angularWaterDrag, "ANG DRAG", FieldType::Float, 0.0f, 10.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(waveHorizontalPush, "WAVE PUSH", FieldType::Float, 0.0f, 2.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_FIELD(lastSubmersionRatio, "SUBMERGED", FieldType::Float, kFieldTelemetry)
        ENG_REFLECT_FIELD(lastWaveHeight, "WAVE Y", FieldType::Float, kFieldTelemetry)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(CharacterControllerComponent, "CHARACTER KCC", "Physics")
        ENG_REFLECT_RANGE(moveSpeed, "MOVE SPEED", FieldType::Float, 1.0f, 12.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(jumpSpeed, "JUMP SPEED", FieldType::Float, 1.0f, 14.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(stepHeight, "STEP HEIGHT", FieldType::Float, 0.05f, 0.8f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(maxSlopeAngleDeg, "MAX SLOPE", FieldType::Float, 15.0f, 75.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_FIELD(isGrounded, "GROUNDED", FieldType::Bool, kFieldTelemetry)
        ENG_REFLECT_FIELD(isSwimming, "SWIMMING", FieldType::Bool, kFieldTelemetry)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(AnimatorComponent, "ANIMATOR FSM", "Animation")
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(driveFromKcc, "DRIVE KCC", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(speedParam, "SPEED", FieldType::Float, 0.0f, 8.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(playbackSpeed, "PLAY RATE", FieldType::Float, 0.0f, 3.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(upperBodyWaveWeight, "WAVE MASK", FieldType::Float, 0.0f, 1.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_FIELD(enableFootIk, "FOOT IK", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(footIkWeight, "FOOT WT", FieldType::Float, 0.0f, 1.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_FIELD(enableLookAtIk, "LOOKAT IK", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(lookAtWeight, "LOOKAT WT", FieldType::Float, 0.0f, 1.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_FIELD(activeStateName, "STATE", FieldType::String, kFieldTelemetry)
        ENG_REFLECT_FIELD(totalEventsFired, "EVENTS", FieldType::UInt32, kFieldTelemetry)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(BoneAttachmentComponent, "BONE ATTACH", "Animation")
        ENG_REFLECT_FIELD(boneName, "BONE", FieldType::String, kFieldDefault)
        ENG_REFLECT_RANGE(localOffset, "OFFSET", FieldType::Vec3, -2.0f, 2.0f, 0.02f, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(AudioSourceComponent, "3D AUDIO SOURCE", "Audio")
        ENG_REFLECT_FIELD(clipName, "CLIP", FieldType::String, kFieldDefault)
        ENG_REFLECT_ENUM(bus, "BUS", FieldType::EnumU8, kFieldDefault,
                         "Master", "Ambient", "Sfx", "Voice")
        ENG_REFLECT_RANGE(volume, "VOLUME", FieldType::Float, 0.0f, 1.5f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(pitch, "PITCH", FieldType::Float, 0.4f, 2.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_FIELD(looping, "LOOPING", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(playOnStart, "PLAY START", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(spatialize, "3D SPATIAL", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(minDistance, "MIN DIST", FieldType::Float, 0.5f, 20.0f, 0.25f, kFieldDefault)
        ENG_REFLECT_RANGE(maxDistance, "MAX DIST", FieldType::Float, 5.0f, 100.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_RANGE(dopplerScale, "DOPPLER", FieldType::Float, 0.0f, 2.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_FIELD(muted, "MUTED", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(lastDistance, "DIST", FieldType::Float, kFieldTelemetry)
        ENG_REFLECT_FIELD(lastPan, "PAN", FieldType::Float, kFieldTelemetry)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(AudioListenerComponent, "AUDIO LISTENER", "Audio")
        ENG_REFLECT_FIELD(active, "ACTIVE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(masterGain, "GAIN", FieldType::Float, 0.0f, 2.0f, 0.05f, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(ScriptBehaviorComponent, "SCRIPT BEHAVIOR", "Gameplay")
        ENG_REFLECT_FIELD(scriptClass, "SCRIPT", FieldType::String, kFieldDefault)
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(paramA, "PARAM A", FieldType::Float, -10.0f, 10.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(paramB, "PARAM B", FieldType::Float, -10.0f, 10.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(paramC, "PARAM C", FieldType::Float, -10.0f, 10.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_FIELD(customData, "DATA", FieldType::String, kFieldDefault)
        ENG_REFLECT_FIELD(elapsedTime, "TIME", FieldType::Float, kFieldPersistentState)
        ENG_REFLECT_FIELD(tickCount, "TICKS", FieldType::UInt32, kFieldPersistentState)
        ENG_REFLECT_FIELD(stateTag, "STATE TAG", FieldType::Int32, kFieldPersistentState)
        ENG_REFLECT_FIELD(stateValue, "STATE VAL", FieldType::Float, kFieldPersistentState)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(ParticleEmitterComponent, "GPU PARTICLES", "VFX")
        ENG_REFLECT_FIELD(active, "ACTIVE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(spawnRatePerSec, "RATE/S", FieldType::Float, 0.0f, 5000.0f, 10.0f, kFieldDefault)
        ENG_REFLECT_RANGE(minLife, "MIN LIFE", FieldType::Float, 0.05f, 8.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(maxLife, "MAX LIFE", FieldType::Float, 0.1f, 10.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(initialVelocity, "INIT VEL", FieldType::Vec3, -25.0f, 25.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(velocitySpread, "SPREAD", FieldType::Float, 0.0f, 12.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(spawnHalfExtents, "BOX HALF", FieldType::Vec3, 0.0f, 30.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(gravityScale, "GRAVITY", FieldType::Float, -4.0f, 4.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(drag, "DRAG", FieldType::Float, 0.0f, 4.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(sizeStart, "SIZE 0", FieldType::Float, 0.005f, 2.0f, 0.01f, kFieldDefault)
        ENG_REFLECT_RANGE(sizeEnd, "SIZE 1", FieldType::Float, 0.002f, 3.0f, 0.01f, kFieldDefault)
        ENG_REFLECT_RANGE(colorStart, "COLOR 0", FieldType::Color4, 0.0f, 1.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(colorEnd, "COLOR 1", FieldType::Color4, 0.0f, 1.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(softDepthFade, "SOFT FADE", FieldType::Float, 0.0f, 3.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(stretchScale, "STRETCH", FieldType::Float, 1.0f, 16.0f, 0.25f, kFieldDefault)
        ENG_REFLECT_FIELD(additiveBlend, "ADDITIVE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(velocityStretch, "VEL STRETCH", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(oceanBounce, "OCEAN BOUNCE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(cameraAnchored, "CAM ANCHOR", FieldType::Bool, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(TerrainComponent, "ISLAND TERRAIN", "Environment")
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(seed, "SEED", FieldType::UInt32, 1.0f, 99999.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_RANGE(gridResolution, "GRID RES", FieldType::UInt32, 33.0f, 513.0f, 32.0f, kFieldDefault)
        ENG_REFLECT_RANGE(worldSizeXZ, "WORLD SIZE", FieldType::Float, 32.0f, 512.0f, 4.0f, kFieldDefault)
        ENG_REFLECT_RANGE(heightScale, "HEIGHT SCALE", FieldType::Float, 2.0f, 48.0f, 0.5f, kFieldDefault)
        ENG_REFLECT_RANGE(foliageDensity, "FOLIAGE", FieldType::Float, 0.0f, 1.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_FIELD(generateCollider, "COLLIDER", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_POST_EDIT([](void* p) {
            static_cast<TerrainComponent*>(p)->dirty = true;
        })
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(NavAgentComponent, "NAV AGENT", "AI")
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(radius, "RADIUS", FieldType::Float, 0.15f, 2.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(height, "HEIGHT", FieldType::Float, 0.5f, 4.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(maxSpeed, "MAX SPEED", FieldType::Float, 0.5f, 10.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(stoppingDistance, "STOP DIST", FieldType::Float, 0.1f, 3.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(avoidanceRadius, "RVO RADIUS", FieldType::Float, 0.2f, 3.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(targetPosition, "TARGET", FieldType::Vec3, -120.0f, 120.0f, 0.25f, kFieldDefault)
        ENG_REFLECT_FIELD(hasTarget, "HAS TARGET", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(patrolEnabled, "PATROL BT", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(patrolIndex, "PATROL IDX", FieldType::UInt32, kFieldDefault)
        ENG_REFLECT_FIELD(hasValidPath, "PATH OK", FieldType::Bool, kFieldTelemetry)
        ENG_REFLECT_FIELD(pathWaypointCount, "WAYPOINTS", FieldType::UInt32, kFieldTelemetry)
        ENG_REFLECT_FIELD(btStateName, "BT STATE", FieldType::String, kFieldTelemetry)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(BoidAgentComponent, "BOID AGENT", "AI")
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(flockId, "FLOCK ID", FieldType::UInt32, kFieldDefault)
        ENG_REFLECT_RANGE(minSpeed, "MIN SPEED", FieldType::Float, 1.0f, 12.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(maxSpeed, "MAX SPEED", FieldType::Float, 2.0f, 20.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(neighborRadius, "NEIGHBOR R", FieldType::Float, 1.5f, 20.0f, 0.25f, kFieldDefault)
        ENG_REFLECT_RANGE(separationRadius, "SEP RAD", FieldType::Float, 0.5f, 8.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(separationWeight, "SEP WT", FieldType::Float, 0.0f, 6.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(alignmentWeight, "ALIGN WT", FieldType::Float, 0.0f, 6.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(cohesionWeight, "COHES WT", FieldType::Float, 0.0f, 6.0f, 0.1f, kFieldDefault)
        ENG_REFLECT_RANGE(homeCenter, "HOME", FieldType::Vec3, -120.0f, 120.0f, 0.5f, kFieldDefault)
        ENG_REFLECT_RANGE(homeRadius, "HOME RAD", FieldType::Float, 5.0f, 80.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_RANGE(minAltitude, "MIN ALT", FieldType::Float, 1.5f, 25.0f, 0.25f, kFieldDefault)
        ENG_REFLECT_RANGE(maxAltitude, "MAX ALT", FieldType::Float, 4.0f, 40.0f, 0.25f, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(PrefabInstanceComponent, "PREFAB INSTANCE", "Assets")
        ENG_REFLECT_FIELD(prefabVfsPath, "PREFAB", FieldType::String, kFieldDefault)
        ENG_REFLECT_FIELD(prefabNodeIndex, "NODE IDX", FieldType::UInt32, kFieldPersistentState)
        ENG_REFLECT_FIELD(overridesJson, "OVERRIDES", FieldType::String, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(WaterWakeSourceComponent, "WATER WAKE", "Environment")
        ENG_REFLECT_FIELD(active, "ACTIVE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(radius, "RADIUS", FieldType::Float, 0.15f, 8.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(strength, "STRENGTH", FieldType::Float, 0.0f, 4.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(foamIntensity, "FOAM", FieldType::Float, 0.0f, 2.5f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(minSpeedThreshold, "MIN SPEED", FieldType::Float, 0.0f, 4.0f, 0.05f, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(DecalComponent, "PROJECTED DECAL", "Rendering")
        ENG_REFLECT_FIELD(active, "ACTIVE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_ENUM(type, "TYPE", FieldType::EnumU8, kFieldDefault,
                         "WetFootprint", "DockPuddle", "RockMoss", "GlowingRune")
        ENG_REFLECT_RANGE(extents, "EXTENTS", FieldType::Vec3, 0.05f, 12.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(tintColor, "TINT RGBA", FieldType::Color4, 0.0f, 1.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_RANGE(lifetimeSec, "LIFETIME", FieldType::Float, 0.0f, 300.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_RANGE(fadeOutSec, "FADE OUT", FieldType::Float, 0.0f, 30.0f, 0.25f, kFieldDefault)
        ENG_REFLECT_RANGE(roughnessOverride, "ROUGHNESS", FieldType::Float, 0.04f, 1.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_FIELD(ageSec, "AGE SEC", FieldType::Float, kFieldPersistentState)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(JointComponent, "PHYSICS JOINT", "Physics")
        ENG_REFLECT_FIELD(enabled, "ENABLED", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_ENUM(type, "JOINT TYPE", FieldType::EnumU8, kFieldDefault,
                         "Distance", "BallSocket", "Hinge", "Spring")
        ENG_REFLECT_FIELD(connectedEntityName, "PARTNER", FieldType::String, kFieldDefault)
        ENG_REFLECT_RANGE(localAnchorA, "ANCHOR A", FieldType::Vec3, -20.0f, 20.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(localAnchorB, "ANCHOR B", FieldType::Vec3, -20.0f, 20.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(localAxisA, "AXIS A", FieldType::Vec3, -1.0f, 1.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(localAxisB, "AXIS B", FieldType::Vec3, -1.0f, 1.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(restLength, "REST LEN", FieldType::Float, 0.0f, 30.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(compliance, "COMPLIANCE", FieldType::Float, 0.0f, 0.5f, 0.0005f, kFieldDefault)
        ENG_REFLECT_RANGE(stiffness, "STIFFNESS", FieldType::Float, 0.0f, 500.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_RANGE(damping, "DAMPING", FieldType::Float, 0.0f, 50.0f, 0.2f, kFieldDefault)
        ENG_REFLECT_RANGE(breakForce, "BREAK FORCE", FieldType::Float, 0.0f, 5000.0f, 5.0f, kFieldDefault)
        ENG_REFLECT_FIELD(collideConnected, "COLLIDE PAIR", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(broken, "BROKEN", FieldType::Bool, kFieldPersistentState)
        ENG_REFLECT_FIELD(lastAppliedForce, "LAST FORCE", FieldType::Float, kFieldTelemetry)
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(ClothComponent, "XPBD CLOTH", "Physics")
        ENG_REFLECT_FIELD(active, "ACTIVE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(gridWidth, "GRID W", FieldType::UInt32, 2.0f, 32.0f, 1.0f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(gridHeight, "GRID H", FieldType::UInt32, 2.0f, 32.0f, 1.0f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(sizeWidth, "WIDTH", FieldType::Float, 0.2f, 16.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(sizeHeight, "HEIGHT", FieldType::Float, 0.2f, 16.0f, 0.05f, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(stretchCompliance, "STRETCH", FieldType::Float, 0.0f, 0.1f, 0.0002f, kFieldDefault)
        ENG_REFLECT_RANGE(bendCompliance, "BEND", FieldType::Float, 0.0f, 1.0f, 0.005f, kFieldDefault)
        ENG_REFLECT_RANGE(windLiftDrag, "WIND DRAG", FieldType::Float, 0.0f, 4.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(damping, "DAMPING", FieldType::Float, 0.0f, 0.25f, 0.005f, kFieldDefault)
        ENG_REFLECT_RANGE(gravityScale, "GRAVITY", FieldType::Float, 0.0f, 3.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_FIELD(pinMask, "PIN MASK", FieldType::UInt32, kFieldDefaultDirty)
        ENG_REFLECT_RANGE(substeps, "SUBSTEPS", FieldType::UInt32, 1.0f, 8.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_FIELD(enableCapsuleCollider, "MAST CAPSULE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_RANGE(capsuleStart, "CAP START", FieldType::Vec3, -10.0f, 10.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(capsuleEnd, "CAP END", FieldType::Vec3, -10.0f, 10.0f, 0.05f, kFieldDefault)
        ENG_REFLECT_RANGE(capsuleRadius, "CAP RAD", FieldType::Float, 0.02f, 2.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_FIELD(materialSlot, "MAT SLOT", FieldType::UInt32, kFieldDefault)
        ENG_REFLECT_RANGE(color, "COLOR RGBA", FieldType::Color4, 0.0f, 1.0f, 0.02f, kFieldDefault)
        ENG_REFLECT_POST_EDIT([](void* ptr) {
            static_cast<ClothComponent*>(ptr)->dirty = true;
        })
    ENG_REFLECT_COMPONENT_END(*this);

    ENG_REFLECT_COMPONENT_BEGIN(NetworkIdentityComponent, "NETWORK IDENTITY", "Networking")
        ENG_REFLECT_FIELD(netId, "NET ID", FieldType::UInt32, kFieldPersistentState)
        ENG_REFLECT_FIELD(ownerPeerId, "OWNER PEER", FieldType::UInt32, kFieldDefault)
        ENG_REFLECT_RANGE(replicateRateHz, "RATE HZ", FieldType::UInt32, 1.0f, 60.0f, 1.0f, kFieldDefault)
        ENG_REFLECT_FIELD(interpolateRemote, "INTERPOLATE", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(replicateTransform, "SYNC XFORM", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(replicateReflected, "SYNC REFLECT", FieldType::Bool, kFieldDefault)
        ENG_REFLECT_FIELD(archetypeTag, "ARCHETYPE", FieldType::String, kFieldDefault)
    ENG_REFLECT_COMPONENT_END(*this);
}

}  // namespace engine::reflect
