#include "ecs/world.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <stdexcept>

namespace engine::ecs {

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

struct JsonReader {
    std::string_view src;
    size_t pos = 0;

    void SkipWs() {
        while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) {
            ++pos;
        }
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
        if (src.substr(pos, 4) == "true") {
            pos += 4;
            out = true;
            return true;
        }
        if (src.substr(pos, 5) == "false") {
            pos += 5;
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
        bool hasDigit = false;
        while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
            hasDigit = true;
            ++pos;
        }
        if (pos < src.size() && src[pos] == '.') {
            ++pos;
            while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
                hasDigit = true;
                ++pos;
            }
        }
        if (pos < src.size() && (src[pos] == 'e' || src[pos] == 'E')) {
            ++pos;
            if (pos < src.size() && (src[pos] == '-' || src[pos] == '+')) ++pos;
            while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
                ++pos;
            }
        }
        if (!hasDigit) return false;
        const std::string tok(src.substr(start, pos - start));
        out = std::strtod(tok.c_str(), nullptr);
        return true;
    }

    bool ReadFloat(float& out) {
        double v = 0.0;
        if (!ReadDouble(v)) return false;
        out = static_cast<float>(v);
        return true;
    }

    bool ReadInt(int& out) {
        double v = 0.0;
        if (!ReadDouble(v)) return false;
        out = static_cast<int>(std::llround(v));
        return true;
    }

    bool ReadUint(uint32_t& out) {
        double v = 0.0;
        if (!ReadDouble(v) || v < 0.0) return false;
        out = static_cast<uint32_t>(std::llround(v));
        return true;
    }

    bool ReadFloatArray(float* dst, size_t count) {
        if (!Consume('[')) return false;
        for (size_t i = 0; i < count; ++i) {
            if (i > 0 && !Consume(',')) return false;
            if (!ReadFloat(dst[i])) return false;
        }
        return Consume(']');
    }

    bool SkipValue() {
        const char c = Peek();
        if (c == '"') {
            std::string tmp;
            return ReadString(tmp);
        }
        if (c == '{') {
            Consume('{');
            if (Consume('}')) return true;
            while (true) {
                std::string k;
                if (!ReadString(k) || !Consume(':') || !SkipValue()) return false;
                if (Consume(',')) continue;
                return Consume('}');
            }
        }
        if (c == '[') {
            Consume('[');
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
        if (src.substr(pos, 4) == "null") {
            pos += 4;
            return true;
        }
        double d = 0.0;
        return ReadDouble(d);
    }
};

}  // namespace

EntityId World::CreateEntity(std::string_view name) {
    uint32_t idx = 0;
    if (!freeIndices_.empty()) {
        idx = freeIndices_.back();
        freeIndices_.pop_back();
    } else {
        idx = static_cast<uint32_t>(slots_.size());
        slots_.push_back({});
    }
    slots_[idx].alive = true;
    ++aliveCount_;
    ++structuralVersion_;
    const EntityId e{idx, slots_[idx].generation};

    Emplace<TagComponent>(e, TagComponent{std::string(name)});
    Emplace<TransformComponent>(e);
    Emplace<HierarchyComponent>(e);
    return e;
}

void World::ReportStructuralViolation(std::string_view reason) const {
    ++structuralViolationCount_;
    lastStructuralViolation_.assign(reason.data(), reason.size());
    if (violationCallback_) {
        violationCallback_(lastStructuralViolation_);
    }
    if (violationPolicy_ == StructuralViolationPolicy::Throw) {
#if defined(__cpp_exceptions)
        throw std::logic_error(lastStructuralViolation_);
#else
        std::fprintf(stderr, "[ECS FATAL] %s\n", lastStructuralViolation_.c_str());
        std::abort();
#endif
    } else if (violationPolicy_ == StructuralViolationPolicy::Abort) {
        std::fprintf(stderr, "[ECS FATAL] %s\n", lastStructuralViolation_.c_str());
        std::abort();
    }
}

void World::HandleForEachStructuralViolation(std::string_view reason) const {
    if (violationReportedInActiveIteration_) {
        return;
    }
    violationReportedInActiveIteration_ = true;
    ReportStructuralViolation(reason);
}

bool World::IsAlive(EntityId e) const noexcept {
    if (!e.IsValid() || e.index >= slots_.size()) return false;
    const Slot& s = slots_[e.index];
    return s.alive && s.generation == e.generation;
}

void World::DestroyEntity(EntityId e) {
    if (!IsAlive(e)) return;

    // Collect full subtree iteratively to avoid deep recursion
    std::vector<EntityId> toDestroy;
    toDestroy.push_back(e);
    for (size_t i = 0; i < toDestroy.size(); ++i) {
        const EntityId cur = toDestroy[i];
        if (const auto* h = TryGet<HierarchyComponent>(cur)) {
            EntityId ch = h->firstChild;
            while (IsAlive(ch)) {
                toDestroy.push_back(ch);
                const auto* chH = TryGet<HierarchyComponent>(ch);
                ch = chH ? chH->nextSibling : kInvalidEntity;
            }
        }
    }

    DetachFromParent(e);

    // Destroy from leaves up to root
    for (auto it = toDestroy.rbegin(); it != toDestroy.rend(); ++it) {
        const EntityId victim = *it;
        if (!IsAlive(victim)) continue;
        for (auto& [_, pool] : pools_) {
            pool->RemoveIfPresent(victim);
        }
        Slot& s = slots_[victim.index];
        s.alive = false;
        ++s.generation;
        if (s.generation == 0u) s.generation = 1u;
        freeIndices_.push_back(victim.index);
        if (aliveCount_ > 0u) --aliveCount_;
    }
    ++structuralVersion_;
}

std::vector<EntityId> World::GetAliveEntities() const {
    std::vector<EntityId> out;
    out.reserve(aliveCount_);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].alive) {
            out.push_back({i, slots_[i].generation});
        }
    }
    return out;
}

void World::Clear() {
    for (auto& [_, pool] : pools_) {
        pool->Clear();
    }
    freeIndices_.clear();
    freeIndices_.reserve(slots_.size());
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].alive) {
            slots_[i].alive = false;
            ++slots_[i].generation;
            if (slots_[i].generation == 0u) slots_[i].generation = 1u;
        }
    }
    // Push in descending order so LIFO CreateEntity allocates indices 0, 1, 2, ... deterministically
    for (size_t i = slots_.size(); i > 0u; --i) {
        freeIndices_.push_back(static_cast<uint32_t>(i - 1u));
    }
    aliveCount_ = 0u;
    depthBuckets_.clear();
    topoNodes_.clear();
    updatedMask_.clear();
    topoDirty_ = true;
    ++structuralVersion_;
}

bool World::IsDescendantOf(EntityId candidate, EntityId potentialAncestor) const noexcept {
    EntityId cur = candidate;
    while (IsAlive(cur)) {
        if (cur == potentialAncestor) return true;
        const auto* h = TryGet<HierarchyComponent>(cur);
        cur = h ? h->parent : kInvalidEntity;
    }
    return false;
}

void World::DetachFromParent(EntityId child) {
    auto* ch = TryGet<HierarchyComponent>(child);
    if (!ch || !IsAlive(ch->parent)) return;

    auto* ph = TryGet<HierarchyComponent>(ch->parent);
    if (ph && ph->firstChild == child) {
        ph->firstChild = ch->nextSibling;
    }
    if (IsAlive(ch->prevSibling)) {
        if (auto* prevH = TryGet<HierarchyComponent>(ch->prevSibling)) {
            prevH->nextSibling = ch->nextSibling;
        }
    }
    if (IsAlive(ch->nextSibling)) {
        if (auto* nextH = TryGet<HierarchyComponent>(ch->nextSibling)) {
            nextH->prevSibling = ch->prevSibling;
        }
    }
    ch->parent = kInvalidEntity;
    ch->prevSibling = kInvalidEntity;
    ch->nextSibling = kInvalidEntity;
}

void World::UpdateSubtreeDepth(EntityId root, uint32_t depth) {
    std::vector<std::pair<EntityId, uint32_t>> stack;
    stack.push_back({root, depth});
    while (!stack.empty()) {
        const auto [cur, d] = stack.back();
        stack.pop_back();
        auto* h = TryGet<HierarchyComponent>(cur);
        if (!h) continue;
        h->depth = d;
        EntityId ch = h->firstChild;
        while (IsAlive(ch)) {
            stack.push_back({ch, d + 1u});
            const auto* chH = TryGet<HierarchyComponent>(ch);
            ch = chH ? chH->nextSibling : kInvalidEntity;
        }
    }
}

void World::MarkSubtreeDirty(EntityId root) {
    std::vector<EntityId> stack;
    stack.push_back(root);
    while (!stack.empty()) {
        const EntityId cur = stack.back();
        stack.pop_back();
        if (auto* tr = TryGet<TransformComponent>(cur)) {
            tr->dirty = true;
        }
        if (const auto* h = TryGet<HierarchyComponent>(cur)) {
            EntityId ch = h->firstChild;
            while (IsAlive(ch)) {
                stack.push_back(ch);
                const auto* chH = TryGet<HierarchyComponent>(ch);
                ch = chH ? chH->nextSibling : kInvalidEntity;
            }
        }
    }
}

bool World::SetParent(EntityId child, EntityId newParent) {
    if (!IsAlive(child)) return false;
    if (newParent.IsValid()) {
        if (!IsAlive(newParent) || child == newParent) return false;
        // ENG-C-03: Reject cyclic hierarchy links
        if (IsDescendantOf(newParent, child)) return false;
    }

    auto* ch = TryGet<HierarchyComponent>(child);
    if (!ch) ch = &Emplace<HierarchyComponent>(child);
    if (ch->parent == newParent) return true;

    DetachFromParent(child);

    uint32_t newDepth = 0u;
    if (newParent.IsValid()) {
        auto* ph = TryGet<HierarchyComponent>(newParent);
        if (!ph) ph = &Emplace<HierarchyComponent>(newParent);
        ch->parent = newParent;
        ch->nextSibling = ph->firstChild;
        ch->prevSibling = kInvalidEntity;
        if (IsAlive(ph->firstChild)) {
            if (auto* oldFirst = TryGet<HierarchyComponent>(ph->firstChild)) {
                oldFirst->prevSibling = child;
            }
        }
        ph->firstChild = child;
        newDepth = ph->depth + 1u;
    }

    UpdateSubtreeDepth(child, newDepth);
    MarkSubtreeDirty(child);
    topoDirty_ = true;
    return true;
}

EntityId World::GetParent(EntityId e) const noexcept {
    const auto* h = TryGet<HierarchyComponent>(e);
    return (h && IsAlive(h->parent)) ? h->parent : kInvalidEntity;
}

std::vector<EntityId> World::GetChildren(EntityId parent) const {
    std::vector<EntityId> out;
    const auto* ph = TryGet<HierarchyComponent>(parent);
    if (!ph) return out;
    EntityId ch = ph->firstChild;
    while (IsAlive(ch)) {
        out.push_back(ch);
        const auto* chH = TryGet<HierarchyComponent>(ch);
        ch = chH ? chH->nextSibling : kInvalidEntity;
    }
    return out;
}

void World::SnapshotPreviousTransforms() {
    auto* tPool = TryGetPool<TransformComponent>();
    if (!tPool) return;
    for (auto& tr : tPool->Data()) {
        tr.SnapshotPrevious();
    }
}

uint32_t World::UpdateTransformHierarchy() {
    auto* tPool = TryGetPool<TransformComponent>();
    if (!tPool) return 0u;

    const auto& ents = tPool->Entities();
    auto& trs = tPool->Data();
    const size_t n = trs.size();
    if (n == 0u) return 0u;

    // Fast L1-contiguous early-out if no transform is dirty
    bool anyDirty = false;
    for (size_t i = 0; i < n; ++i) {
        if (trs[i].dirty) {
            anyDirty = true;
            break;
        }
    }
    if (!anyDirty) return 0u;

    auto* hPool = TryGetPool<HierarchyComponent>();
    const uint64_t tVer = tPool->Version();
    const uint64_t hVer = hPool ? hPool->Version() : 0u;

    // Rebuild flat topological parent->child array only when hierarchy or pool layout changed
    if (topoDirty_ || tVer != cachedTransformVersion_ || hVer != cachedHierarchyVersion_) {
        for (auto& b : depthBuckets_) b.clear();
        uint32_t maxDepth = 0u;
        for (size_t i = 0; i < n; ++i) {
            const HierarchyComponent* h = hPool ? hPool->TryGet(ents[i]) : nullptr;
            const uint32_t d = h ? h->depth : 0u;
            if (d >= depthBuckets_.size()) {
                depthBuckets_.resize(static_cast<size_t>(d) + 1u);
            }
            if (d > maxDepth) maxDepth = d;
            uint32_t parentDense = SparseSet<TransformComponent>::kEmpty;
            if (d > 0u && h && IsAlive(h->parent)) {
                parentDense = tPool->DenseIndexOf(h->parent);
            }
            depthBuckets_[d].push_back({static_cast<uint32_t>(i), parentDense});
        }
        topoNodes_.clear();
        topoNodes_.reserve(n);
        for (uint32_t d = 0; d <= maxDepth; ++d) {
            topoNodes_.insert(topoNodes_.end(), depthBuckets_[d].begin(), depthBuckets_[d].end());
        }
        topoDirty_ = false;
        cachedTransformVersion_ = tVer;
        cachedHierarchyVersion_ = hVer;
    }

    if (updatedMask_.size() < n) {
        updatedMask_.resize(n, 0u);
    }

    constexpr uint32_t kNoParent = SparseSet<TransformComponent>::kEmpty;
    uint32_t updatedCount = 0u;
    for (const auto& node : topoNodes_) {
        const uint32_t di = node.denseIdx;
        const uint32_t pdi = node.parentDenseIdx;
        TransformComponent& tr = trs[di];
        const bool parentUpdated = (pdi != kNoParent) && (updatedMask_[pdi] != 0u);
        if (!tr.dirty && !parentUpdated) {
            updatedMask_[di] = 0u;
            continue;
        }

        tr.localMatrix = Mat4::FromTRS(tr.position, tr.rotation, tr.scale);
        if (pdi != kNoParent) {
            tr.worldMatrix = Mat4::Multiply(trs[pdi].worldMatrix, tr.localMatrix);
        } else {
            tr.worldMatrix = tr.localMatrix;
        }
        if (!tr.hasPrevSnapshot) {
            tr.prevWorldMatrix = tr.worldMatrix;
            tr.hasPrevSnapshot = true;
        }
        tr.dirty = false;
        updatedMask_[di] = 1u;
        ++updatedCount;
    }
    return updatedCount;
}

std::string World::SerializeSceneJson(
    const std::unordered_set<uint64_t>* excludePackedIds) const {
    std::vector<EntityId> alive = GetAliveEntities();
    if (excludePackedIds && !excludePackedIds->empty()) {
        alive.erase(std::remove_if(alive.begin(), alive.end(),
                                   [&](EntityId e) {
                                       return excludePackedIds->find(e.Pack()) !=
                                              excludePackedIds->end();
                                   }),
                    alive.end());
    }
    std::unordered_map<uint64_t, int> idToIndex;
    idToIndex.reserve(alive.size());
    for (size_t i = 0; i < alive.size(); ++i) {
        idToIndex[alive[i].Pack()] = static_cast<int>(i);
    }

    auto bstr = [](bool v) { return v ? "true" : "false"; };

    std::ostringstream os;
    os << "{\n  \"version\": 1,\n  \"engine\": \"XTEngine\",\n  \"entities\": [\n";
    for (size_t i = 0; i < alive.size(); ++i) {
        const EntityId e = alive[i];
        const auto* tag = TryGet<TagComponent>(e);
        const auto* tr = TryGet<TransformComponent>(e);
        const EntityId par = GetParent(e);
        int parentIdx = -1;
        if (par.IsValid()) {
            auto pit = idToIndex.find(par.Pack());
            if (pit != idToIndex.end()) parentIdx = pit->second;
        }

        os << "    {\n";
        os << "      \"name\": \"" << EscapeJson(tag ? tag->name : "Entity") << "\",\n";
        os << "      \"parent\": " << parentIdx;
        if (tr) {
            os << ",\n      \"transform\": {\n";
            os << "        \"position\": [" << FmtFloat(tr->position.x) << ", "
               << FmtFloat(tr->position.y) << ", " << FmtFloat(tr->position.z) << "],\n";
            os << "        \"rotation\": [" << FmtFloat(tr->rotation.x) << ", "
               << FmtFloat(tr->rotation.y) << ", " << FmtFloat(tr->rotation.z) << ", "
               << FmtFloat(tr->rotation.w) << "],\n";
            os << "        \"scale\": [" << FmtFloat(tr->scale.x) << ", "
               << FmtFloat(tr->scale.y) << ", " << FmtFloat(tr->scale.z) << "]\n";
            os << "      }";
        }
        if (const auto* mr = TryGet<MeshRendererComponent>(e)) {
            os << ",\n      \"meshRenderer\": {\n";
            os << "        \"meshId\": " << mr->meshId << ",\n";
            os << "        \"materialSlot\": " << mr->materialSlot << ",\n";
            os << "        \"color\": [" << FmtFloat(mr->color[0]) << ", " << FmtFloat(mr->color[1])
               << ", " << FmtFloat(mr->color[2]) << ", " << FmtFloat(mr->color[3]) << "],\n";
            os << "        \"localBoundingRadius\": " << FmtFloat(mr->localBoundingRadius) << ",\n";
            os << "        \"visible\": " << bstr(mr->visible);
            if (!mr->meshAssetPath.empty()) {
                os << ",\n        \"meshAssetPath\": \"" << EscapeJson(mr->meshAssetPath) << "\"";
                os << ",\n        \"placeholderMeshId\": " << mr->placeholderMeshId;
            }
            os << "\n      }";
        }
        if (const auto* lt = TryGet<LightComponent>(e)) {
            os << ",\n      \"light\": {\n";
            os << "        \"kind\": " << static_cast<uint32_t>(lt->kind) << ",\n";
            os << "        \"color\": [" << FmtFloat(lt->color[0]) << ", " << FmtFloat(lt->color[1])
               << ", " << FmtFloat(lt->color[2]) << "],\n";
            os << "        \"intensity\": " << FmtFloat(lt->intensity) << ",\n";
            os << "        \"range\": " << FmtFloat(lt->range) << ",\n";
            os << "        \"innerConeDeg\": " << FmtFloat(lt->innerConeDeg) << ",\n";
            os << "        \"outerConeDeg\": " << FmtFloat(lt->outerConeDeg) << ",\n";
            os << "        \"enabled\": " << bstr(lt->enabled) << "\n";
            os << "      }";
        }
        if (const auto* cam = TryGet<CameraComponent>(e)) {
            os << ",\n      \"camera\": {\n";
            os << "        \"fovYDeg\": " << FmtFloat(cam->fovYDeg) << ",\n";
            os << "        \"nearZ\": " << FmtFloat(cam->nearZ) << ",\n";
            os << "        \"farZ\": " << FmtFloat(cam->farZ) << ",\n";
            os << "        \"yawRad\": " << FmtFloat(cam->yawRad) << ",\n";
            os << "        \"pitchRad\": " << FmtFloat(cam->pitchRad) << ",\n";
            os << "        \"primary\": " << bstr(cam->primary) << "\n";
            os << "      }";
        }
        if (const auto* atmo = TryGet<AtmosphereComponent>(e)) {
            os << ",\n      \"atmosphere\": {\n";
            os << "        \"enabled\": " << bstr(atmo->enabled) << ",\n";
            os << "        \"cloudsEnabled\": " << bstr(atmo->cloudsEnabled) << ",\n";
            os << "        \"sunAzimuthDeg\": " << FmtFloat(atmo->sunAzimuthDeg) << ",\n";
            os << "        \"sunElevationDeg\": " << FmtFloat(atmo->sunElevationDeg) << ",\n";
            os << "        \"cloudCoverage\": " << FmtFloat(atmo->cloudCoverage) << ",\n";
            os << "        \"cloudDensity\": " << FmtFloat(atmo->cloudDensity) << ",\n";
            os << "        \"cloudWindSpeed\": " << FmtFloat(atmo->cloudWindSpeed) << ",\n";
            os << "        \"timeOfDayCycle\": " << bstr(atmo->timeOfDayCycle) << ",\n";
            os << "        \"timeOfDaySpeed\": " << FmtFloat(atmo->timeOfDaySpeed) << "\n";
            os << "      }";
        }
        if (const auto* oc = TryGet<OceanComponent>(e)) {
            os << ",\n      \"ocean\": {\n";
            os << "        \"enabled\": " << bstr(oc->enabled) << ",\n";
            os << "        \"waterLevel\": " << FmtFloat(oc->waterLevel) << ",\n";
            os << "        \"windSpeed\": " << FmtFloat(oc->windSpeed) << ",\n";
            os << "        \"choppiness\": " << FmtFloat(oc->choppiness) << ",\n";
            os << "        \"waveAmplitude\": " << FmtFloat(oc->waveAmplitude) << ",\n";
            os << "        \"turbidity\": " << FmtFloat(oc->turbidity) << "\n";
            os << "      }";
        }
        if (const auto* rb = TryGet<RigidBodyComponent>(e)) {
            os << ",\n      \"rigidBody\": {\n";
            os << "        \"motionType\": " << static_cast<uint32_t>(rb->motionType) << ",\n";
            os << "        \"mass\": " << FmtFloat(rb->mass) << ",\n";
            os << "        \"linearDamping\": " << FmtFloat(rb->linearDamping) << ",\n";
            os << "        \"angularDamping\": " << FmtFloat(rb->angularDamping) << ",\n";
            os << "        \"restitution\": " << FmtFloat(rb->restitution) << ",\n";
            os << "        \"friction\": " << FmtFloat(rb->friction) << ",\n";
            os << "        \"gravityScale\": " << FmtFloat(rb->gravityScale) << ",\n";
            os << "        \"lockRotation\": " << bstr(rb->lockRotation) << ",\n";
            os << "        \"allowSleep\": " << bstr(rb->allowSleep) << ",\n";
            os << "        \"linearVelocity\": [" << FmtFloat(rb->linearVelocity.x) << ", "
               << FmtFloat(rb->linearVelocity.y) << ", " << FmtFloat(rb->linearVelocity.z)
               << "],\n";
            os << "        \"angularVelocity\": [" << FmtFloat(rb->angularVelocity.x) << ", "
               << FmtFloat(rb->angularVelocity.y) << ", " << FmtFloat(rb->angularVelocity.z)
               << "],\n";
            os << "        \"sleeping\": " << bstr(rb->sleeping) << "\n";
            os << "      }";
        }
        if (const auto* col = TryGet<ColliderComponent>(e)) {
            os << ",\n      \"collider\": {\n";
            os << "        \"shape\": " << static_cast<uint32_t>(col->shape) << ",\n";
            os << "        \"halfExtents\": [" << FmtFloat(col->halfExtents.x) << ", "
               << FmtFloat(col->halfExtents.y) << ", " << FmtFloat(col->halfExtents.z) << "],\n";
            os << "        \"radius\": " << FmtFloat(col->radius) << ",\n";
            os << "        \"halfHeight\": " << FmtFloat(col->halfHeight) << ",\n";
            os << "        \"offset\": [" << FmtFloat(col->offset.x) << ", "
               << FmtFloat(col->offset.y) << ", " << FmtFloat(col->offset.z) << "],\n";
            os << "        \"isTrigger\": " << bstr(col->isTrigger) << ",\n";
            os << "        \"collisionLayer\": " << col->collisionLayer << ",\n";
            os << "        \"collisionMask\": " << col->collisionMask << "\n";
            os << "      }";
        }
        if (const auto* bu = TryGet<BuoyancyComponent>(e)) {
            const uint32_t cnt = std::min(bu->pointCount, BuoyancyComponent::kMaxPoints);
            os << ",\n      \"buoyancy\": {\n";
            os << "        \"enabled\": " << bstr(bu->enabled) << ",\n";
            os << "        \"waterDensity\": " << FmtFloat(bu->waterDensity) << ",\n";
            os << "        \"volumeScale\": " << FmtFloat(bu->volumeScale) << ",\n";
            os << "        \"linearWaterDrag\": " << FmtFloat(bu->linearWaterDrag) << ",\n";
            os << "        \"angularWaterDrag\": " << FmtFloat(bu->angularWaterDrag) << ",\n";
            os << "        \"waveHorizontalPush\": " << FmtFloat(bu->waveHorizontalPush) << ",\n";
            os << "        \"points\": [";
            for (uint32_t pi = 0; pi < cnt; ++pi) {
                const auto& pt = bu->points[pi];
                os << "[" << FmtFloat(pt.localOffset.x) << ", " << FmtFloat(pt.localOffset.y)
                   << ", " << FmtFloat(pt.localOffset.z) << ", " << FmtFloat(pt.radius) << "]";
                if (pi + 1u < cnt) os << ", ";
            }
            os << "]\n";
            os << "      }";
        }
        if (const auto* kcc = TryGet<CharacterControllerComponent>(e)) {
            os << ",\n      \"characterController\": {\n";
            os << "        \"radius\": " << FmtFloat(kcc->radius) << ",\n";
            os << "        \"halfHeight\": " << FmtFloat(kcc->halfHeight) << ",\n";
            os << "        \"maxSlopeAngleDeg\": " << FmtFloat(kcc->maxSlopeAngleDeg) << ",\n";
            os << "        \"stepHeight\": " << FmtFloat(kcc->stepHeight) << ",\n";
            os << "        \"moveSpeed\": " << FmtFloat(kcc->moveSpeed) << ",\n";
            os << "        \"sprintMultiplier\": " << FmtFloat(kcc->sprintMultiplier) << ",\n";
            os << "        \"jumpSpeed\": " << FmtFloat(kcc->jumpSpeed) << ",\n";
            os << "        \"gravity\": " << FmtFloat(kcc->gravity) << ",\n";
            os << "        \"swimBuoyancyAccel\": " << FmtFloat(kcc->swimBuoyancyAccel) << "\n";
            os << "      }";
        }
        if (const auto* anim = TryGet<AnimatorComponent>(e)) {
            os << ",\n      \"animator\": {\n";
            os << "        \"enabled\": " << bstr(anim->enabled) << ",\n";
            os << "        \"driveFromKcc\": " << bstr(anim->driveFromKcc) << ",\n";
            os << "        \"speedParam\": " << FmtFloat(anim->speedParam) << ",\n";
            os << "        \"strafeParam\": " << FmtFloat(anim->strafeParam) << ",\n";
            os << "        \"playbackSpeed\": " << FmtFloat(anim->playbackSpeed) << ",\n";
            os << "        \"upperBodyWaveWeight\": " << FmtFloat(anim->upperBodyWaveWeight)
               << ",\n";
            os << "        \"enableFootIk\": " << bstr(anim->enableFootIk) << ",\n";
            os << "        \"footIkWeight\": " << FmtFloat(anim->footIkWeight) << ",\n";
            os << "        \"enableLookAtIk\": " << bstr(anim->enableLookAtIk) << ",\n";
            os << "        \"lookAtWeight\": " << FmtFloat(anim->lookAtWeight) << ",\n";
            os << "        \"lookAtTarget\": [" << FmtFloat(anim->lookAtTarget.x) << ", "
               << FmtFloat(anim->lookAtTarget.y) << ", " << FmtFloat(anim->lookAtTarget.z) << "]\n";
            os << "      }";
        }
        if (const auto* ba = TryGet<BoneAttachmentComponent>(e)) {
            os << ",\n      \"boneAttachment\": {\n";
            os << "        \"boneName\": \"" << EscapeJson(ba->boneName) << "\",\n";
            os << "        \"localOffset\": [" << FmtFloat(ba->localOffset.x) << ", "
               << FmtFloat(ba->localOffset.y) << ", " << FmtFloat(ba->localOffset.z) << "]\n";
            os << "      }";
        }
        if (const auto* as = TryGet<AudioSourceComponent>(e)) {
            os << ",\n      \"audioSource\": {\n";
            os << "        \"clipName\": \"" << EscapeJson(as->clipName) << "\",\n";
            os << "        \"bus\": " << static_cast<uint32_t>(as->bus) << ",\n";
            os << "        \"volume\": " << FmtFloat(as->volume) << ",\n";
            os << "        \"pitch\": " << FmtFloat(as->pitch) << ",\n";
            os << "        \"looping\": " << bstr(as->looping) << ",\n";
            os << "        \"playOnStart\": " << bstr(as->playOnStart) << ",\n";
            os << "        \"spatialize\": " << bstr(as->spatialize) << ",\n";
            os << "        \"minDistance\": " << FmtFloat(as->minDistance) << ",\n";
            os << "        \"maxDistance\": " << FmtFloat(as->maxDistance) << ",\n";
            os << "        \"rolloff\": " << FmtFloat(as->rolloff) << ",\n";
            os << "        \"dopplerScale\": " << FmtFloat(as->dopplerScale) << ",\n";
            os << "        \"muted\": " << bstr(as->muted) << "\n";
            os << "      }";
        }
        if (const auto* al = TryGet<AudioListenerComponent>(e)) {
            os << ",\n      \"audioListener\": {\n";
            os << "        \"active\": " << bstr(al->active) << ",\n";
            os << "        \"masterGain\": " << FmtFloat(al->masterGain) << "\n";
            os << "      }";
        }
        if (const auto* sb = TryGet<ScriptBehaviorComponent>(e)) {
            os << ",\n      \"scriptBehavior\": {\n";
            os << "        \"scriptClass\": \"" << EscapeJson(sb->scriptClass) << "\",\n";
            os << "        \"enabled\": " << bstr(sb->enabled) << ",\n";
            os << "        \"paramA\": " << FmtFloat(sb->paramA) << ",\n";
            os << "        \"paramB\": " << FmtFloat(sb->paramB) << ",\n";
            os << "        \"paramC\": " << FmtFloat(sb->paramC) << ",\n";
            os << "        \"customData\": \"" << EscapeJson(sb->customData) << "\",\n";
            os << "        \"elapsedTime\": " << FmtFloat(sb->elapsedTime) << ",\n";
            os << "        \"tickCount\": " << sb->tickCount << ",\n";
            os << "        \"stateTag\": " << sb->stateTag << ",\n";
            os << "        \"stateValue\": " << FmtFloat(sb->stateValue) << "\n";
            os << "      }";
        }
        if (const auto* pe = TryGet<ParticleEmitterComponent>(e)) {
            os << ",\n      \"particleEmitter\": {\n";
            os << "        \"active\": " << bstr(pe->active) << ",\n";
            os << "        \"spawnRatePerSec\": " << FmtFloat(pe->spawnRatePerSec) << ",\n";
            os << "        \"minLife\": " << FmtFloat(pe->minLife) << ",\n";
            os << "        \"maxLife\": " << FmtFloat(pe->maxLife) << ",\n";
            os << "        \"initialVelocity\": [" << FmtFloat(pe->initialVelocity.x) << ", "
               << FmtFloat(pe->initialVelocity.y) << ", " << FmtFloat(pe->initialVelocity.z)
               << "],\n";
            os << "        \"velocitySpread\": " << FmtFloat(pe->velocitySpread) << ",\n";
            os << "        \"spawnHalfExtents\": [" << FmtFloat(pe->spawnHalfExtents.x) << ", "
               << FmtFloat(pe->spawnHalfExtents.y) << ", " << FmtFloat(pe->spawnHalfExtents.z)
               << "],\n";
            os << "        \"gravityScale\": " << FmtFloat(pe->gravityScale) << ",\n";
            os << "        \"drag\": " << FmtFloat(pe->drag) << ",\n";
            os << "        \"sizeStart\": " << FmtFloat(pe->sizeStart) << ",\n";
            os << "        \"sizeEnd\": " << FmtFloat(pe->sizeEnd) << ",\n";
            os << "        \"colorStart\": [" << FmtFloat(pe->colorStart[0]) << ", "
               << FmtFloat(pe->colorStart[1]) << ", " << FmtFloat(pe->colorStart[2]) << ", "
               << FmtFloat(pe->colorStart[3]) << "],\n";
            os << "        \"colorEnd\": [" << FmtFloat(pe->colorEnd[0]) << ", "
               << FmtFloat(pe->colorEnd[1]) << ", " << FmtFloat(pe->colorEnd[2]) << ", "
               << FmtFloat(pe->colorEnd[3]) << "],\n";
            os << "        \"softDepthFade\": " << FmtFloat(pe->softDepthFade) << ",\n";
            os << "        \"stretchScale\": " << FmtFloat(pe->stretchScale) << ",\n";
            os << "        \"additiveBlend\": " << bstr(pe->additiveBlend) << ",\n";
            os << "        \"velocityStretch\": " << bstr(pe->velocityStretch) << ",\n";
            os << "        \"oceanBounce\": " << bstr(pe->oceanBounce) << ",\n";
            os << "        \"cameraAnchored\": " << bstr(pe->cameraAnchored) << "\n";
            os << "      }";
        }
        if (const auto* tc = TryGet<TerrainComponent>(e)) {
            os << ",\n      \"terrain\": {\n";
            os << "        \"enabled\": " << bstr(tc->enabled) << ",\n";
            os << "        \"seed\": " << tc->seed << ",\n";
            os << "        \"gridResolution\": " << tc->gridResolution << ",\n";
            os << "        \"worldSizeXZ\": " << FmtFloat(tc->worldSizeXZ) << ",\n";
            os << "        \"heightScale\": " << FmtFloat(tc->heightScale) << ",\n";
            os << "        \"foliageDensity\": " << FmtFloat(tc->foliageDensity) << ",\n";
            os << "        \"generateCollider\": " << bstr(tc->generateCollider) << "\n";
            os << "      }";
        }
        if (const auto* na = TryGet<NavAgentComponent>(e)) {
            os << ",\n      \"navAgent\": {\n";
            os << "        \"enabled\": " << bstr(na->enabled) << ",\n";
            os << "        \"radius\": " << FmtFloat(na->radius) << ",\n";
            os << "        \"height\": " << FmtFloat(na->height) << ",\n";
            os << "        \"maxSpeed\": " << FmtFloat(na->maxSpeed) << ",\n";
            os << "        \"stoppingDistance\": " << FmtFloat(na->stoppingDistance) << ",\n";
            os << "        \"avoidanceRadius\": " << FmtFloat(na->avoidanceRadius) << ",\n";
            os << "        \"targetPosition\": [" << FmtFloat(na->targetPosition.x) << ", "
               << FmtFloat(na->targetPosition.y) << ", " << FmtFloat(na->targetPosition.z)
               << "],\n";
            os << "        \"hasTarget\": " << bstr(na->hasTarget) << ",\n";
            os << "        \"patrolEnabled\": " << bstr(na->patrolEnabled) << ",\n";
            os << "        \"patrolIndex\": " << na->patrolIndex << "\n";
            os << "      }";
        }
        if (const auto* bo = TryGet<BoidAgentComponent>(e)) {
            os << ",\n      \"boidAgent\": {\n";
            os << "        \"enabled\": " << bstr(bo->enabled) << ",\n";
            os << "        \"flockId\": " << bo->flockId << ",\n";
            os << "        \"minSpeed\": " << FmtFloat(bo->minSpeed) << ",\n";
            os << "        \"maxSpeed\": " << FmtFloat(bo->maxSpeed) << ",\n";
            os << "        \"neighborRadius\": " << FmtFloat(bo->neighborRadius) << ",\n";
            os << "        \"separationRadius\": " << FmtFloat(bo->separationRadius) << ",\n";
            os << "        \"separationWeight\": " << FmtFloat(bo->separationWeight) << ",\n";
            os << "        \"alignmentWeight\": " << FmtFloat(bo->alignmentWeight) << ",\n";
            os << "        \"cohesionWeight\": " << FmtFloat(bo->cohesionWeight) << ",\n";
            os << "        \"homeCenter\": [" << FmtFloat(bo->homeCenter.x) << ", "
               << FmtFloat(bo->homeCenter.y) << ", " << FmtFloat(bo->homeCenter.z) << "],\n";
            os << "        \"homeRadius\": " << FmtFloat(bo->homeRadius) << ",\n";
            os << "        \"minAltitude\": " << FmtFloat(bo->minAltitude) << ",\n";
            os << "        \"maxAltitude\": " << FmtFloat(bo->maxAltitude) << ",\n";
            os << "        \"velocity\": [" << FmtFloat(bo->velocity.x) << ", "
               << FmtFloat(bo->velocity.y) << ", " << FmtFloat(bo->velocity.z) << "],\n";
            os << "        \"wingPhase\": " << FmtFloat(bo->wingPhase) << "\n";
            os << "      }";
        }
        if (const auto* pf = TryGet<PrefabInstanceComponent>(e)) {
            os << ",\n      \"prefabInstance\": {\n";
            os << "        \"prefabVfsPath\": \"" << EscapeJson(pf->prefabVfsPath) << "\",\n";
            os << "        \"prefabNodeIndex\": " << pf->prefabNodeIndex << ",\n";
            os << "        \"overridesJson\": \"" << EscapeJson(pf->overridesJson) << "\"\n";
            os << "      }";
        }
        if (const auto* wk = TryGet<WaterWakeSourceComponent>(e)) {
            os << ",\n      \"waterWakeSource\": {\n";
            os << "        \"active\": " << (wk->active ? "true" : "false") << ",\n";
            os << "        \"radius\": " << FmtFloat(wk->radius) << ",\n";
            os << "        \"strength\": " << FmtFloat(wk->strength) << ",\n";
            os << "        \"foamIntensity\": " << FmtFloat(wk->foamIntensity) << ",\n";
            os << "        \"minSpeedThreshold\": " << FmtFloat(wk->minSpeedThreshold) << "\n";
            os << "      }";
        }
        if (const auto* dc = TryGet<DecalComponent>(e)) {
            os << ",\n      \"decal\": {\n";
            os << "        \"active\": " << (dc->active ? "true" : "false") << ",\n";
            os << "        \"type\": " << static_cast<uint32_t>(dc->type) << ",\n";
            os << "        \"extents\": [" << FmtFloat(dc->extents.x) << ", "
               << FmtFloat(dc->extents.y) << ", " << FmtFloat(dc->extents.z) << "],\n";
            os << "        \"tintColor\": [" << FmtFloat(dc->tintColor[0]) << ", "
               << FmtFloat(dc->tintColor[1]) << ", " << FmtFloat(dc->tintColor[2]) << ", "
               << FmtFloat(dc->tintColor[3]) << "],\n";
            os << "        \"lifetimeSec\": " << FmtFloat(dc->lifetimeSec) << ",\n";
            os << "        \"fadeOutSec\": " << FmtFloat(dc->fadeOutSec) << ",\n";
            os << "        \"roughnessOverride\": " << FmtFloat(dc->roughnessOverride) << ",\n";
            os << "        \"ageSec\": " << FmtFloat(dc->ageSec) << "\n";
            os << "      }";
        }
        if (const auto* jc = TryGet<JointComponent>(e)) {
            std::string partnerName = jc->connectedEntityName;
            if (partnerName.empty() && jc->connectedEntity.IsValid() &&
                IsAlive(jc->connectedEntity)) {
                if (const auto* pTag = TryGet<TagComponent>(jc->connectedEntity)) {
                    partnerName = pTag->name;
                }
            }
            os << ",\n      \"joint\": {\n";
            os << "        \"enabled\": " << (jc->enabled ? "true" : "false") << ",\n";
            os << "        \"type\": " << static_cast<uint32_t>(jc->type) << ",\n";
            os << "        \"connectedEntityName\": \"" << EscapeJson(partnerName) << "\",\n";
            os << "        \"localAnchorA\": [" << FmtFloat(jc->localAnchorA.x) << ", "
               << FmtFloat(jc->localAnchorA.y) << ", " << FmtFloat(jc->localAnchorA.z) << "],\n";
            os << "        \"localAnchorB\": [" << FmtFloat(jc->localAnchorB.x) << ", "
               << FmtFloat(jc->localAnchorB.y) << ", " << FmtFloat(jc->localAnchorB.z) << "],\n";
            os << "        \"localAxisA\": [" << FmtFloat(jc->localAxisA.x) << ", "
               << FmtFloat(jc->localAxisA.y) << ", " << FmtFloat(jc->localAxisA.z) << "],\n";
            os << "        \"localAxisB\": [" << FmtFloat(jc->localAxisB.x) << ", "
               << FmtFloat(jc->localAxisB.y) << ", " << FmtFloat(jc->localAxisB.z) << "],\n";
            os << "        \"restLength\": " << FmtFloat(jc->restLength) << ",\n";
            os << "        \"compliance\": " << FmtFloat(jc->compliance) << ",\n";
            os << "        \"stiffness\": " << FmtFloat(jc->stiffness) << ",\n";
            os << "        \"damping\": " << FmtFloat(jc->damping) << ",\n";
            os << "        \"breakForce\": " << FmtFloat(jc->breakForce) << ",\n";
            os << "        \"collideConnected\": " << (jc->collideConnected ? "true" : "false")
               << ",\n";
            os << "        \"broken\": " << (jc->broken ? "true" : "false") << "\n";
            os << "      }";
        }
        if (const auto* cl = TryGet<ClothComponent>(e)) {
            os << ",\n      \"cloth\": {\n";
            os << "        \"active\": " << (cl->active ? "true" : "false") << ",\n";
            os << "        \"gridWidth\": " << cl->gridWidth << ",\n";
            os << "        \"gridHeight\": " << cl->gridHeight << ",\n";
            os << "        \"sizeWidth\": " << FmtFloat(cl->sizeWidth) << ",\n";
            os << "        \"sizeHeight\": " << FmtFloat(cl->sizeHeight) << ",\n";
            os << "        \"stretchCompliance\": " << FmtFloat(cl->stretchCompliance) << ",\n";
            os << "        \"bendCompliance\": " << FmtFloat(cl->bendCompliance) << ",\n";
            os << "        \"windLiftDrag\": " << FmtFloat(cl->windLiftDrag) << ",\n";
            os << "        \"damping\": " << FmtFloat(cl->damping) << ",\n";
            os << "        \"gravityScale\": " << FmtFloat(cl->gravityScale) << ",\n";
            os << "        \"pinMask\": " << cl->pinMask << ",\n";
            os << "        \"substeps\": " << cl->substeps << ",\n";
            os << "        \"enableCapsuleCollider\": "
               << (cl->enableCapsuleCollider ? "true" : "false") << ",\n";
            os << "        \"capsuleStart\": [" << FmtFloat(cl->capsuleStart.x) << ", "
               << FmtFloat(cl->capsuleStart.y) << ", " << FmtFloat(cl->capsuleStart.z) << "],\n";
            os << "        \"capsuleEnd\": [" << FmtFloat(cl->capsuleEnd.x) << ", "
               << FmtFloat(cl->capsuleEnd.y) << ", " << FmtFloat(cl->capsuleEnd.z) << "],\n";
            os << "        \"capsuleRadius\": " << FmtFloat(cl->capsuleRadius) << ",\n";
            os << "        \"materialSlot\": " << cl->materialSlot << ",\n";
            os << "        \"color\": [" << FmtFloat(cl->color[0]) << ", " << FmtFloat(cl->color[1])
               << ", " << FmtFloat(cl->color[2]) << ", " << FmtFloat(cl->color[3]) << "]\n";
            os << "      }";
        }
        if (const auto* ni = TryGet<NetworkIdentityComponent>(e)) {
            os << ",\n      \"networkIdentity\": {\n";
            os << "        \"netId\": " << ni->netId << ",\n";
            os << "        \"ownerPeerId\": " << ni->ownerPeerId << ",\n";
            os << "        \"replicateRateHz\": " << ni->replicateRateHz << ",\n";
            os << "        \"interpolateRemote\": " << (ni->interpolateRemote ? "true" : "false")
               << ",\n";
            os << "        \"replicateTransform\": " << (ni->replicateTransform ? "true" : "false")
               << ",\n";
            os << "        \"replicateReflected\": " << (ni->replicateReflected ? "true" : "false")
               << ",\n";
            os << "        \"archetypeTag\": \"" << EscapeJson(ni->archetypeTag) << "\"\n";
            os << "      }";
        }
        os << "\n    }" << ((i + 1 < alive.size()) ? "," : "") << "\n";
    }
    os << "  ]\n}\n";
    return os.str();
}

bool World::DeserializeSceneJson(std::string_view json, std::string* outErr) {
    auto fail = [&](const char* msg) {
        if (outErr) *outErr = msg;
        return false;
    };

    JsonReader r{json, 0};
    if (!r.Consume('{')) return fail("Expected root JSON object");

    struct ParsedEntity {
        std::string name = "Entity";
        int parent = -1;
        bool hasTransform = false;
        TransformComponent transform{};
        bool hasMesh = false;
        MeshRendererComponent mesh{};
        bool hasLight = false;
        LightComponent light{};
        bool hasCamera = false;
        CameraComponent camera{};
        bool hasAtmo = false;
        AtmosphereComponent atmo{};
        bool hasOcean = false;
        OceanComponent ocean{};
        bool hasRigidBody = false;
        RigidBodyComponent rigidBody{};
        bool hasCollider = false;
        ColliderComponent collider{};
        bool hasBuoyancy = false;
        BuoyancyComponent buoyancy{};
        bool hasKcc = false;
        CharacterControllerComponent kcc{};
        bool hasAnimator = false;
        AnimatorComponent animator{};
        bool hasBoneAttachment = false;
        BoneAttachmentComponent boneAttachment{};
        bool hasAudioSource = false;
        AudioSourceComponent audioSource{};
        bool hasAudioListener = false;
        AudioListenerComponent audioListener{};
        bool hasScriptBehavior = false;
        ScriptBehaviorComponent scriptBehavior{};
        bool hasParticleEmitter = false;
        ParticleEmitterComponent particleEmitter{};
        bool hasTerrain = false;
        TerrainComponent terrain{};
        bool hasNavAgent = false;
        NavAgentComponent navAgent{};
        bool hasBoidAgent = false;
        BoidAgentComponent boidAgent{};
        bool hasPrefabInstance = false;
        PrefabInstanceComponent prefabInstance{};
        bool hasWaterWakeSource = false;
        WaterWakeSourceComponent waterWakeSource{};
        bool hasDecal = false;
        DecalComponent decal{};
        bool hasJoint = false;
        JointComponent joint{};
        bool hasCloth = false;
        ClothComponent cloth{};
        bool hasNetworkIdentity = false;
        NetworkIdentityComponent networkIdentity{};
    };

    std::vector<ParsedEntity> parsed;
    bool foundEntities = false;

    if (!r.Consume('}')) {
        while (true) {
            std::string rootKey;
            if (!r.ReadString(rootKey) || !r.Consume(':')) return fail("Malformed root key");
            if (rootKey == "entities") {
                foundEntities = true;
                if (!r.Consume('[')) return fail("Expected entities array");
                if (!r.Consume(']')) {
                    while (true) {
                        if (!r.Consume('{')) return fail("Expected entity object");
                        ParsedEntity pe{};
                        if (!r.Consume('}')) {
                            while (true) {
                                std::string ek;
                                if (!r.ReadString(ek) || !r.Consume(':')) {
                                    return fail("Malformed entity key");
                                }
                                if (ek == "name") {
                                    if (!r.ReadString(pe.name)) return fail("Invalid entity name");
                                } else if (ek == "parent") {
                                    if (!r.ReadInt(pe.parent)) return fail("Invalid parent index");
                                } else if (ek == "transform") {
                                    pe.hasTransform = true;
                                    if (!r.Consume('{')) return fail("Expected transform object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string tk;
                                            if (!r.ReadString(tk) || !r.Consume(':')) {
                                                return fail("Malformed transform key");
                                            }
                                            if (tk == "position") {
                                                float p[3]{};
                                                if (!r.ReadFloatArray(p, 3)) return fail("Bad pos");
                                                pe.transform.position = {p[0], p[1], p[2]};
                                            } else if (tk == "rotation") {
                                                float q[4]{};
                                                if (!r.ReadFloatArray(q, 4)) return fail("Bad rot");
                                                pe.transform.rotation = {q[0], q[1], q[2], q[3]};
                                            } else if (tk == "scale") {
                                                float s[3]{};
                                                if (!r.ReadFloatArray(s, 3)) return fail("Bad scl");
                                                pe.transform.scale = {s[0], s[1], s[2]};
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad transform field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed transform");
                                            break;
                                        }
                                    }
                                } else if (ek == "meshRenderer") {
                                    pe.hasMesh = true;
                                    if (!r.Consume('{')) return fail("Expected meshRenderer");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string mk;
                                            if (!r.ReadString(mk) || !r.Consume(':')) {
                                                return fail("Bad mesh key");
                                            }
                                            if (mk == "meshId") {
                                                if (!r.ReadUint(pe.mesh.meshId)) return fail("Bad meshId");
                                            } else if (mk == "materialSlot") {
                                                if (!r.ReadUint(pe.mesh.materialSlot)) return fail("Bad mat");
                                            } else if (mk == "color") {
                                                if (!r.ReadFloatArray(pe.mesh.color, 4)) return fail("Bad col");
                                            } else if (mk == "localBoundingRadius") {
                                                if (!r.ReadFloat(pe.mesh.localBoundingRadius)) return fail("Bad rad");
                                            } else if (mk == "visible") {
                                                if (!r.ReadBool(pe.mesh.visible)) return fail("Bad vis");
                                            } else if (mk == "meshAssetPath") {
                                                if (!r.ReadString(pe.mesh.meshAssetPath)) {
                                                    return fail("Bad meshAssetPath");
                                                }
                                            } else if (mk == "placeholderMeshId") {
                                                if (!r.ReadUint(pe.mesh.placeholderMeshId)) {
                                                    return fail("Bad placeholderMeshId");
                                                }
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad mesh field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed meshRenderer");
                                            break;
                                        }
                                    }
                                } else if (ek == "light") {
                                    pe.hasLight = true;
                                    if (!r.Consume('{')) return fail("Expected light");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string lk;
                                            if (!r.ReadString(lk) || !r.Consume(':')) return fail("Bad light key");
                                            if (lk == "kind") {
                                                uint32_t k = 0;
                                                if (!r.ReadUint(k)) return fail("Bad light kind");
                                                pe.light.kind = static_cast<LightComponent::Kind>(k);
                                            } else if (lk == "color") {
                                                if (!r.ReadFloatArray(pe.light.color, 3)) return fail("Bad lcol");
                                            } else if (lk == "intensity") {
                                                if (!r.ReadFloat(pe.light.intensity)) return fail("Bad lint");
                                            } else if (lk == "range") {
                                                if (!r.ReadFloat(pe.light.range)) return fail("Bad lrng");
                                            } else if (lk == "innerConeDeg") {
                                                if (!r.ReadFloat(pe.light.innerConeDeg)) return fail("Bad lic");
                                            } else if (lk == "outerConeDeg") {
                                                if (!r.ReadFloat(pe.light.outerConeDeg)) return fail("Bad loc");
                                            } else if (lk == "enabled") {
                                                if (!r.ReadBool(pe.light.enabled)) return fail("Bad len");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad light field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed light");
                                            break;
                                        }
                                    }
                                } else if (ek == "camera") {
                                    pe.hasCamera = true;
                                    if (!r.Consume('{')) return fail("Expected camera");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string ck;
                                            if (!r.ReadString(ck) || !r.Consume(':')) return fail("Bad cam key");
                                            if (ck == "fovYDeg") {
                                                if (!r.ReadFloat(pe.camera.fovYDeg)) return fail("Bad fov");
                                            } else if (ck == "nearZ") {
                                                if (!r.ReadFloat(pe.camera.nearZ)) return fail("Bad near");
                                            } else if (ck == "farZ") {
                                                if (!r.ReadFloat(pe.camera.farZ)) return fail("Bad far");
                                            } else if (ck == "yawRad") {
                                                if (!r.ReadFloat(pe.camera.yawRad)) return fail("Bad yaw");
                                            } else if (ck == "pitchRad") {
                                                if (!r.ReadFloat(pe.camera.pitchRad)) return fail("Bad pitch");
                                            } else if (ck == "primary") {
                                                if (!r.ReadBool(pe.camera.primary)) return fail("Bad prim");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad cam field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed camera");
                                            break;
                                        }
                                    }
                                } else if (ek == "atmosphere") {
                                    pe.hasAtmo = true;
                                    if (!r.Consume('{')) return fail("Expected atmosphere");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string ak;
                                            if (!r.ReadString(ak) || !r.Consume(':')) return fail("Bad atmo key");
                                            if (ak == "enabled") { if (!r.ReadBool(pe.atmo.enabled)) return fail("Bad"); }
                                            else if (ak == "cloudsEnabled") { if (!r.ReadBool(pe.atmo.cloudsEnabled)) return fail("Bad"); }
                                            else if (ak == "sunAzimuthDeg") { if (!r.ReadFloat(pe.atmo.sunAzimuthDeg)) return fail("Bad"); }
                                            else if (ak == "sunElevationDeg") { if (!r.ReadFloat(pe.atmo.sunElevationDeg)) return fail("Bad"); }
                                            else if (ak == "cloudCoverage") { if (!r.ReadFloat(pe.atmo.cloudCoverage)) return fail("Bad"); }
                                            else if (ak == "cloudDensity") { if (!r.ReadFloat(pe.atmo.cloudDensity)) return fail("Bad"); }
                                            else if (ak == "cloudWindSpeed") { if (!r.ReadFloat(pe.atmo.cloudWindSpeed)) return fail("Bad"); }
                                            else if (ak == "timeOfDayCycle") { if (!r.ReadBool(pe.atmo.timeOfDayCycle)) return fail("Bad"); }
                                            else if (ak == "timeOfDaySpeed") { if (!r.ReadFloat(pe.atmo.timeOfDaySpeed)) return fail("Bad"); }
                                            else if (!r.SkipValue()) return fail("Bad atmo field");
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed atmo");
                                            break;
                                        }
                                    }
                                } else if (ek == "ocean") {
                                    pe.hasOcean = true;
                                    if (!r.Consume('{')) return fail("Expected ocean");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string ok;
                                            if (!r.ReadString(ok) || !r.Consume(':')) return fail("Bad ocean key");
                                            if (ok == "enabled") { if (!r.ReadBool(pe.ocean.enabled)) return fail("Bad"); }
                                            else if (ok == "waterLevel") { if (!r.ReadFloat(pe.ocean.waterLevel)) return fail("Bad"); }
                                            else if (ok == "windSpeed") { if (!r.ReadFloat(pe.ocean.windSpeed)) return fail("Bad"); }
                                            else if (ok == "choppiness") { if (!r.ReadFloat(pe.ocean.choppiness)) return fail("Bad"); }
                                            else if (ok == "waveAmplitude") { if (!r.ReadFloat(pe.ocean.waveAmplitude)) return fail("Bad"); }
                                            else if (ok == "turbidity") { if (!r.ReadFloat(pe.ocean.turbidity)) return fail("Bad"); }
                                            else if (!r.SkipValue()) return fail("Bad ocean field");
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed ocean");
                                            break;
                                        }
                                    }
                                } else if (ek == "rigidBody") {
                                    pe.hasRigidBody = true;
                                    if (!r.Consume('{')) return fail("Expected rigidBody");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string rk;
                                            if (!r.ReadString(rk) || !r.Consume(':')) {
                                                return fail("Bad rigidBody key");
                                            }
                                            if (rk == "motionType") {
                                                uint32_t m = 1u;
                                                if (!r.ReadUint(m)) return fail("Bad motionType");
                                                pe.rigidBody.motionType =
                                                    static_cast<BodyMotionType>(std::min(m, 2u));
                                            } else if (rk == "mass") {
                                                if (!r.ReadFloat(pe.rigidBody.mass)) return fail("Bad mass");
                                            } else if (rk == "linearDamping") {
                                                if (!r.ReadFloat(pe.rigidBody.linearDamping)) return fail("Bad ld");
                                            } else if (rk == "angularDamping") {
                                                if (!r.ReadFloat(pe.rigidBody.angularDamping)) return fail("Bad ad");
                                            } else if (rk == "restitution") {
                                                if (!r.ReadFloat(pe.rigidBody.restitution)) return fail("Bad rest");
                                            } else if (rk == "friction") {
                                                if (!r.ReadFloat(pe.rigidBody.friction)) return fail("Bad fric");
                                            } else if (rk == "gravityScale") {
                                                if (!r.ReadFloat(pe.rigidBody.gravityScale)) return fail("Bad g");
                                            } else if (rk == "lockRotation") {
                                                if (!r.ReadBool(pe.rigidBody.lockRotation)) return fail("Bad lr");
                                            } else if (rk == "allowSleep") {
                                                if (!r.ReadBool(pe.rigidBody.allowSleep)) return fail("Bad as");
                                            } else if (rk == "linearVelocity") {
                                                float v[3]{};
                                                if (!r.ReadFloatArray(v, 3)) return fail("Bad lv");
                                                pe.rigidBody.linearVelocity = {v[0], v[1], v[2]};
                                            } else if (rk == "angularVelocity") {
                                                float v[3]{};
                                                if (!r.ReadFloatArray(v, 3)) return fail("Bad av");
                                                pe.rigidBody.angularVelocity = {v[0], v[1], v[2]};
                                            } else if (rk == "sleeping") {
                                                if (!r.ReadBool(pe.rigidBody.sleeping)) return fail("Bad slp");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad rigidBody field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed rigidBody");
                                            break;
                                        }
                                    }
                                } else if (ek == "collider") {
                                    pe.hasCollider = true;
                                    if (!r.Consume('{')) return fail("Expected collider");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string ck;
                                            if (!r.ReadString(ck) || !r.Consume(':')) {
                                                return fail("Bad collider key");
                                            }
                                            if (ck == "shape") {
                                                uint32_t s = 0u;
                                                if (!r.ReadUint(s)) return fail("Bad shape");
                                                pe.collider.shape =
                                                    static_cast<ColliderShape>(std::min(s, 4u));
                                            } else if (ck == "halfExtents") {
                                                float h[3]{};
                                                if (!r.ReadFloatArray(h, 3)) return fail("Bad he");
                                                pe.collider.halfExtents = {h[0], h[1], h[2]};
                                            } else if (ck == "radius") {
                                                if (!r.ReadFloat(pe.collider.radius)) return fail("Bad rad");
                                            } else if (ck == "halfHeight") {
                                                if (!r.ReadFloat(pe.collider.halfHeight)) return fail("Bad hh");
                                            } else if (ck == "offset") {
                                                float o[3]{};
                                                if (!r.ReadFloatArray(o, 3)) return fail("Bad off");
                                                pe.collider.offset = {o[0], o[1], o[2]};
                                            } else if (ck == "isTrigger") {
                                                if (!r.ReadBool(pe.collider.isTrigger)) return fail("Bad trg");
                                            } else if (ck == "collisionLayer") {
                                                if (!r.ReadUint(pe.collider.collisionLayer)) return fail("Bad cl");
                                            } else if (ck == "collisionMask") {
                                                if (!r.ReadUint(pe.collider.collisionMask)) return fail("Bad cm");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad collider field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed collider");
                                            break;
                                        }
                                    }
                                } else if (ek == "buoyancy") {
                                    pe.hasBuoyancy = true;
                                    if (!r.Consume('{')) return fail("Expected buoyancy");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string bk;
                                            if (!r.ReadString(bk) || !r.Consume(':')) {
                                                return fail("Bad buoyancy key");
                                            }
                                            if (bk == "enabled") {
                                                if (!r.ReadBool(pe.buoyancy.enabled)) return fail("Bad ben");
                                            } else if (bk == "waterDensity") {
                                                if (!r.ReadFloat(pe.buoyancy.waterDensity)) return fail("Bad wd");
                                            } else if (bk == "volumeScale") {
                                                if (!r.ReadFloat(pe.buoyancy.volumeScale)) return fail("Bad vs");
                                            } else if (bk == "linearWaterDrag") {
                                                if (!r.ReadFloat(pe.buoyancy.linearWaterDrag)) return fail("Bad lwd");
                                            } else if (bk == "angularWaterDrag") {
                                                if (!r.ReadFloat(pe.buoyancy.angularWaterDrag)) return fail("Bad awd");
                                            } else if (bk == "waveHorizontalPush") {
                                                if (!r.ReadFloat(pe.buoyancy.waveHorizontalPush)) return fail("Bad whp");
                                            } else if (bk == "points") {
                                                if (!r.Consume('[')) return fail("Expected buoyancy points");
                                                pe.buoyancy.pointCount = 0u;
                                                if (!r.Consume(']')) {
                                                    while (true) {
                                                        float pt[4]{};
                                                        if (!r.ReadFloatArray(pt, 4)) {
                                                            return fail("Bad buoyancy point");
                                                        }
                                                        if (pe.buoyancy.pointCount <
                                                            BuoyancyComponent::kMaxPoints) {
                                                            auto& dst =
                                                                pe.buoyancy
                                                                    .points[pe.buoyancy.pointCount++];
                                                            dst.localOffset = {pt[0], pt[1], pt[2]};
                                                            dst.radius = pt[3];
                                                        }
                                                        if (r.Consume(',')) continue;
                                                        if (!r.Consume(']')) {
                                                            return fail("Unclosed buoyancy points");
                                                        }
                                                        break;
                                                    }
                                                }
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad buoyancy field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed buoyancy");
                                            break;
                                        }
                                    }
                                } else if (ek == "characterController") {
                                    pe.hasKcc = true;
                                    if (!r.Consume('{')) return fail("Expected characterController");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string kk;
                                            if (!r.ReadString(kk) || !r.Consume(':')) {
                                                return fail("Bad kcc key");
                                            }
                                            if (kk == "radius") {
                                                if (!r.ReadFloat(pe.kcc.radius)) return fail("Bad krad");
                                            } else if (kk == "halfHeight") {
                                                if (!r.ReadFloat(pe.kcc.halfHeight)) return fail("Bad khh");
                                            } else if (kk == "maxSlopeAngleDeg") {
                                                if (!r.ReadFloat(pe.kcc.maxSlopeAngleDeg)) return fail("Bad kslp");
                                            } else if (kk == "stepHeight") {
                                                if (!r.ReadFloat(pe.kcc.stepHeight)) return fail("Bad kstp");
                                            } else if (kk == "moveSpeed") {
                                                if (!r.ReadFloat(pe.kcc.moveSpeed)) return fail("Bad kspd");
                                            } else if (kk == "sprintMultiplier") {
                                                if (!r.ReadFloat(pe.kcc.sprintMultiplier)) return fail("Bad kspr");
                                            } else if (kk == "jumpSpeed") {
                                                if (!r.ReadFloat(pe.kcc.jumpSpeed)) return fail("Bad kjmp");
                                            } else if (kk == "gravity") {
                                                if (!r.ReadFloat(pe.kcc.gravity)) return fail("Bad kgrv");
                                            } else if (kk == "swimBuoyancyAccel") {
                                                if (!r.ReadFloat(pe.kcc.swimBuoyancyAccel)) return fail("Bad kswm");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad kcc field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed characterController");
                                            break;
                                        }
                                    }
                                } else if (ek == "animator") {
                                    pe.hasAnimator = true;
                                    if (!r.Consume('{')) return fail("Expected animator");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string ak;
                                            if (!r.ReadString(ak) || !r.Consume(':')) {
                                                return fail("Bad animator key");
                                            }
                                            if (ak == "enabled") {
                                                if (!r.ReadBool(pe.animator.enabled)) return fail("Bad aen");
                                            } else if (ak == "driveFromKcc") {
                                                if (!r.ReadBool(pe.animator.driveFromKcc)) return fail("Bad akcc");
                                            } else if (ak == "speedParam") {
                                                if (!r.ReadFloat(pe.animator.speedParam)) return fail("Bad aspd");
                                            } else if (ak == "strafeParam") {
                                                if (!r.ReadFloat(pe.animator.strafeParam)) return fail("Bad astr");
                                            } else if (ak == "playbackSpeed") {
                                                if (!r.ReadFloat(pe.animator.playbackSpeed)) return fail("Bad apbs");
                                            } else if (ak == "upperBodyWaveWeight") {
                                                if (!r.ReadFloat(pe.animator.upperBodyWaveWeight)) return fail("Bad awav");
                                            } else if (ak == "enableFootIk") {
                                                if (!r.ReadBool(pe.animator.enableFootIk)) return fail("Bad afik");
                                            } else if (ak == "footIkWeight") {
                                                if (!r.ReadFloat(pe.animator.footIkWeight)) return fail("Bad afw");
                                            } else if (ak == "enableLookAtIk") {
                                                if (!r.ReadBool(pe.animator.enableLookAtIk)) return fail("Bad alik");
                                            } else if (ak == "lookAtWeight") {
                                                if (!r.ReadFloat(pe.animator.lookAtWeight)) return fail("Bad alw");
                                            } else if (ak == "lookAtTarget") {
                                                float lt[3]{};
                                                if (!r.ReadFloatArray(lt, 3)) return fail("Bad alt");
                                                pe.animator.lookAtTarget = {lt[0], lt[1], lt[2]};
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad animator field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed animator");
                                            break;
                                        }
                                    }
                                } else if (ek == "boneAttachment") {
                                    pe.hasBoneAttachment = true;
                                    if (!r.Consume('{')) return fail("Expected boneAttachment");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string bk;
                                            if (!r.ReadString(bk) || !r.Consume(':')) {
                                                return fail("Bad boneAttachment key");
                                            }
                                            if (bk == "boneName") {
                                                if (!r.ReadString(pe.boneAttachment.boneName)) {
                                                    return fail("Bad boneName");
                                                }
                                            } else if (bk == "localOffset") {
                                                float lo[3]{};
                                                if (!r.ReadFloatArray(lo, 3)) return fail("Bad loff");
                                                pe.boneAttachment.localOffset = {lo[0], lo[1], lo[2]};
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad boneAttachment field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed boneAttachment");
                                            break;
                                        }
                                    }
                                } else if (ek == "audioSource") {
                                    pe.hasAudioSource = true;
                                    if (!r.Consume('{')) return fail("Expected audioSource");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string sk;
                                            if (!r.ReadString(sk) || !r.Consume(':')) {
                                                return fail("Bad audioSource key");
                                            }
                                            if (sk == "clipName") {
                                                if (!r.ReadString(pe.audioSource.clipName)) return fail("Bad cn");
                                            } else if (sk == "bus") {
                                                uint32_t b = 2u;
                                                if (!r.ReadUint(b)) return fail("Bad bus");
                                                pe.audioSource.bus = static_cast<uint8_t>(std::min(b, 3u));
                                            } else if (sk == "volume") {
                                                if (!r.ReadFloat(pe.audioSource.volume)) return fail("Bad vol");
                                            } else if (sk == "pitch") {
                                                if (!r.ReadFloat(pe.audioSource.pitch)) return fail("Bad pit");
                                            } else if (sk == "looping") {
                                                if (!r.ReadBool(pe.audioSource.looping)) return fail("Bad loop");
                                            } else if (sk == "playOnStart") {
                                                if (!r.ReadBool(pe.audioSource.playOnStart)) return fail("Bad pos");
                                            } else if (sk == "spatialize") {
                                                if (!r.ReadBool(pe.audioSource.spatialize)) return fail("Bad sp");
                                            } else if (sk == "minDistance") {
                                                if (!r.ReadFloat(pe.audioSource.minDistance)) return fail("Bad mind");
                                            } else if (sk == "maxDistance") {
                                                if (!r.ReadFloat(pe.audioSource.maxDistance)) return fail("Bad maxd");
                                            } else if (sk == "rolloff") {
                                                if (!r.ReadFloat(pe.audioSource.rolloff)) return fail("Bad roll");
                                            } else if (sk == "dopplerScale") {
                                                if (!r.ReadFloat(pe.audioSource.dopplerScale)) return fail("Bad dop");
                                            } else if (sk == "muted") {
                                                if (!r.ReadBool(pe.audioSource.muted)) return fail("Bad mut");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad audioSource field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed audioSource");
                                            break;
                                        }
                                    }
                                } else if (ek == "audioListener") {
                                    pe.hasAudioListener = true;
                                    if (!r.Consume('{')) return fail("Expected audioListener");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string lk;
                                            if (!r.ReadString(lk) || !r.Consume(':')) {
                                                return fail("Bad audioListener key");
                                            }
                                            if (lk == "active") {
                                                if (!r.ReadBool(pe.audioListener.active)) return fail("Bad alact");
                                            } else if (lk == "masterGain") {
                                                if (!r.ReadFloat(pe.audioListener.masterGain)) return fail("Bad alg");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad audioListener field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed audioListener");
                                            break;
                                        }
                                    }
                                } else if (ek == "scriptBehavior") {
                                    pe.hasScriptBehavior = true;
                                    if (!r.Consume('{')) return fail("Expected scriptBehavior");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string sk;
                                            if (!r.ReadString(sk) || !r.Consume(':')) {
                                                return fail("Bad scriptBehavior key");
                                            }
                                            if (sk == "scriptClass") {
                                                if (!r.ReadString(pe.scriptBehavior.scriptClass)) return fail("Bad sbcls");
                                            } else if (sk == "enabled") {
                                                if (!r.ReadBool(pe.scriptBehavior.enabled)) return fail("Bad sben");
                                            } else if (sk == "paramA") {
                                                if (!r.ReadFloat(pe.scriptBehavior.paramA)) return fail("Bad sbpa");
                                            } else if (sk == "paramB") {
                                                if (!r.ReadFloat(pe.scriptBehavior.paramB)) return fail("Bad sbpb");
                                            } else if (sk == "paramC") {
                                                if (!r.ReadFloat(pe.scriptBehavior.paramC)) return fail("Bad sbpc");
                                            } else if (sk == "customData") {
                                                if (!r.ReadString(pe.scriptBehavior.customData)) return fail("Bad sbcd");
                                            } else if (sk == "elapsedTime") {
                                                if (!r.ReadFloat(pe.scriptBehavior.elapsedTime)) return fail("Bad sbet");
                                            } else if (sk == "tickCount") {
                                                uint32_t tc = 0u;
                                                if (!r.ReadUint(tc)) return fail("Bad sbtc");
                                                pe.scriptBehavior.tickCount = tc;
                                            } else if (sk == "stateTag") {
                                                int st = 0;
                                                if (!r.ReadInt(st)) return fail("Bad sbst");
                                                pe.scriptBehavior.stateTag = static_cast<int32_t>(st);
                                            } else if (sk == "stateValue") {
                                                if (!r.ReadFloat(pe.scriptBehavior.stateValue)) return fail("Bad sbsv");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad scriptBehavior field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed scriptBehavior");
                                            break;
                                        }
                                    }
                                } else if (ek == "particleEmitter") {
                                    pe.hasParticleEmitter = true;
                                    if (!r.Consume('{')) return fail("Expected particleEmitter object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string pk;
                                            if (!r.ReadString(pk) || !r.Consume(':')) {
                                                return fail("Bad particleEmitter key");
                                            }
                                            if (pk == "active") {
                                                if (!r.ReadBool(pe.particleEmitter.active)) {
                                                    return fail("Bad pe.active");
                                                }
                                            } else if (pk == "spawnRatePerSec") {
                                                if (!r.ReadFloat(pe.particleEmitter.spawnRatePerSec)) {
                                                    return fail("Bad pe.spawnRatePerSec");
                                                }
                                            } else if (pk == "minLife") {
                                                if (!r.ReadFloat(pe.particleEmitter.minLife)) {
                                                    return fail("Bad pe.minLife");
                                                }
                                            } else if (pk == "maxLife") {
                                                if (!r.ReadFloat(pe.particleEmitter.maxLife)) {
                                                    return fail("Bad pe.maxLife");
                                                }
                                            } else if (pk == "initialVelocity") {
                                                float v[3]{};
                                                if (!r.ReadFloatArray(v, 3)) {
                                                    return fail("Bad pe.initialVelocity");
                                                }
                                                pe.particleEmitter.initialVelocity = {v[0], v[1], v[2]};
                                            } else if (pk == "velocitySpread") {
                                                if (!r.ReadFloat(pe.particleEmitter.velocitySpread)) {
                                                    return fail("Bad pe.velocitySpread");
                                                }
                                            } else if (pk == "spawnHalfExtents") {
                                                float v[3]{};
                                                if (!r.ReadFloatArray(v, 3)) {
                                                    return fail("Bad pe.spawnHalfExtents");
                                                }
                                                pe.particleEmitter.spawnHalfExtents = {v[0], v[1], v[2]};
                                            } else if (pk == "gravityScale") {
                                                if (!r.ReadFloat(pe.particleEmitter.gravityScale)) {
                                                    return fail("Bad pe.gravityScale");
                                                }
                                            } else if (pk == "drag") {
                                                if (!r.ReadFloat(pe.particleEmitter.drag)) {
                                                    return fail("Bad pe.drag");
                                                }
                                            } else if (pk == "sizeStart") {
                                                if (!r.ReadFloat(pe.particleEmitter.sizeStart)) {
                                                    return fail("Bad pe.sizeStart");
                                                }
                                            } else if (pk == "sizeEnd") {
                                                if (!r.ReadFloat(pe.particleEmitter.sizeEnd)) {
                                                    return fail("Bad pe.sizeEnd");
                                                }
                                            } else if (pk == "colorStart") {
                                                if (!r.ReadFloatArray(pe.particleEmitter.colorStart, 4)) {
                                                    return fail("Bad pe.colorStart");
                                                }
                                            } else if (pk == "colorEnd") {
                                                if (!r.ReadFloatArray(pe.particleEmitter.colorEnd, 4)) {
                                                    return fail("Bad pe.colorEnd");
                                                }
                                            } else if (pk == "softDepthFade") {
                                                if (!r.ReadFloat(pe.particleEmitter.softDepthFade)) {
                                                    return fail("Bad pe.softDepthFade");
                                                }
                                            } else if (pk == "stretchScale") {
                                                if (!r.ReadFloat(pe.particleEmitter.stretchScale)) {
                                                    return fail("Bad pe.stretchScale");
                                                }
                                            } else if (pk == "additiveBlend") {
                                                if (!r.ReadBool(pe.particleEmitter.additiveBlend)) {
                                                    return fail("Bad pe.additiveBlend");
                                                }
                                            } else if (pk == "velocityStretch") {
                                                if (!r.ReadBool(pe.particleEmitter.velocityStretch)) {
                                                    return fail("Bad pe.velocityStretch");
                                                }
                                            } else if (pk == "oceanBounce") {
                                                if (!r.ReadBool(pe.particleEmitter.oceanBounce)) {
                                                    return fail("Bad pe.oceanBounce");
                                                }
                                            } else if (pk == "cameraAnchored") {
                                                if (!r.ReadBool(pe.particleEmitter.cameraAnchored)) {
                                                    return fail("Bad pe.cameraAnchored");
                                                }
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad particleEmitter field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) {
                                                return fail("Unclosed particleEmitter");
                                            }
                                            break;
                                        }
                                    }
                                } else if (ek == "terrain") {
                                    pe.hasTerrain = true;
                                    if (!r.Consume('{')) return fail("Expected terrain object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string tk;
                                            if (!r.ReadString(tk) || !r.Consume(':')) {
                                                return fail("Bad terrain key");
                                            }
                                            if (tk == "enabled") {
                                                if (!r.ReadBool(pe.terrain.enabled)) {
                                                    return fail("Bad terrain.enabled");
                                                }
                                            } else if (tk == "seed") {
                                                if (!r.ReadUint(pe.terrain.seed)) {
                                                    return fail("Bad terrain.seed");
                                                }
                                            } else if (tk == "gridResolution") {
                                                if (!r.ReadUint(pe.terrain.gridResolution)) {
                                                    return fail("Bad terrain.gridResolution");
                                                }
                                            } else if (tk == "worldSizeXZ") {
                                                if (!r.ReadFloat(pe.terrain.worldSizeXZ)) {
                                                    return fail("Bad terrain.worldSizeXZ");
                                                }
                                            } else if (tk == "heightScale") {
                                                if (!r.ReadFloat(pe.terrain.heightScale)) {
                                                    return fail("Bad terrain.heightScale");
                                                }
                                            } else if (tk == "foliageDensity") {
                                                if (!r.ReadFloat(pe.terrain.foliageDensity)) {
                                                    return fail("Bad terrain.foliageDensity");
                                                }
                                            } else if (tk == "generateCollider") {
                                                if (!r.ReadBool(pe.terrain.generateCollider)) {
                                                    return fail("Bad terrain.generateCollider");
                                                }
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad terrain field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) {
                                                return fail("Unclosed terrain");
                                            }
                                            break;
                                        }
                                    }
                                } else if (ek == "navAgent") {
                                    pe.hasNavAgent = true;
                                    if (!r.Consume('{')) return fail("Expected navAgent object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string nk;
                                            if (!r.ReadString(nk) || !r.Consume(':')) {
                                                return fail("Bad navAgent key");
                                            }
                                            if (nk == "enabled") {
                                                if (!r.ReadBool(pe.navAgent.enabled)) {
                                                    return fail("Bad navAgent.enabled");
                                                }
                                            } else if (nk == "radius") {
                                                if (!r.ReadFloat(pe.navAgent.radius)) {
                                                    return fail("Bad navAgent.radius");
                                                }
                                            } else if (nk == "height") {
                                                if (!r.ReadFloat(pe.navAgent.height)) {
                                                    return fail("Bad navAgent.height");
                                                }
                                            } else if (nk == "maxSpeed") {
                                                if (!r.ReadFloat(pe.navAgent.maxSpeed)) {
                                                    return fail("Bad navAgent.maxSpeed");
                                                }
                                            } else if (nk == "stoppingDistance") {
                                                if (!r.ReadFloat(pe.navAgent.stoppingDistance)) {
                                                    return fail("Bad navAgent.stoppingDistance");
                                                }
                                            } else if (nk == "avoidanceRadius") {
                                                if (!r.ReadFloat(pe.navAgent.avoidanceRadius)) {
                                                    return fail("Bad navAgent.avoidanceRadius");
                                                }
                                            } else if (nk == "targetPosition") {
                                                float v[3]{};
                                                if (!r.ReadFloatArray(v, 3)) {
                                                    return fail("Bad navAgent.targetPosition");
                                                }
                                                pe.navAgent.targetPosition = {v[0], v[1], v[2]};
                                            } else if (nk == "hasTarget") {
                                                if (!r.ReadBool(pe.navAgent.hasTarget)) {
                                                    return fail("Bad navAgent.hasTarget");
                                                }
                                            } else if (nk == "patrolEnabled") {
                                                if (!r.ReadBool(pe.navAgent.patrolEnabled)) {
                                                    return fail("Bad navAgent.patrolEnabled");
                                                }
                                            } else if (nk == "patrolIndex") {
                                                if (!r.ReadUint(pe.navAgent.patrolIndex)) {
                                                    return fail("Bad navAgent.patrolIndex");
                                                }
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad navAgent field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) {
                                                return fail("Unclosed navAgent");
                                            }
                                            break;
                                        }
                                    }
                                } else if (ek == "boidAgent") {
                                    pe.hasBoidAgent = true;
                                    if (!r.Consume('{')) return fail("Expected boidAgent object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string bk;
                                            if (!r.ReadString(bk) || !r.Consume(':')) {
                                                return fail("Bad boidAgent key");
                                            }
                                            if (bk == "enabled") {
                                                if (!r.ReadBool(pe.boidAgent.enabled)) {
                                                    return fail("Bad boidAgent.enabled");
                                                }
                                            } else if (bk == "flockId") {
                                                if (!r.ReadUint(pe.boidAgent.flockId)) {
                                                    return fail("Bad boidAgent.flockId");
                                                }
                                            } else if (bk == "minSpeed") {
                                                if (!r.ReadFloat(pe.boidAgent.minSpeed)) {
                                                    return fail("Bad boidAgent.minSpeed");
                                                }
                                            } else if (bk == "maxSpeed") {
                                                if (!r.ReadFloat(pe.boidAgent.maxSpeed)) {
                                                    return fail("Bad boidAgent.maxSpeed");
                                                }
                                            } else if (bk == "neighborRadius") {
                                                if (!r.ReadFloat(pe.boidAgent.neighborRadius)) {
                                                    return fail("Bad boidAgent.neighborRadius");
                                                }
                                            } else if (bk == "separationRadius") {
                                                if (!r.ReadFloat(pe.boidAgent.separationRadius)) {
                                                    return fail("Bad boidAgent.separationRadius");
                                                }
                                            } else if (bk == "separationWeight") {
                                                if (!r.ReadFloat(pe.boidAgent.separationWeight)) {
                                                    return fail("Bad boidAgent.separationWeight");
                                                }
                                            } else if (bk == "alignmentWeight") {
                                                if (!r.ReadFloat(pe.boidAgent.alignmentWeight)) {
                                                    return fail("Bad boidAgent.alignmentWeight");
                                                }
                                            } else if (bk == "cohesionWeight") {
                                                if (!r.ReadFloat(pe.boidAgent.cohesionWeight)) {
                                                    return fail("Bad boidAgent.cohesionWeight");
                                                }
                                            } else if (bk == "homeCenter") {
                                                float v[3]{};
                                                if (!r.ReadFloatArray(v, 3)) {
                                                    return fail("Bad boidAgent.homeCenter");
                                                }
                                                pe.boidAgent.homeCenter = {v[0], v[1], v[2]};
                                            } else if (bk == "homeRadius") {
                                                if (!r.ReadFloat(pe.boidAgent.homeRadius)) {
                                                    return fail("Bad boidAgent.homeRadius");
                                                }
                                            } else if (bk == "minAltitude") {
                                                if (!r.ReadFloat(pe.boidAgent.minAltitude)) {
                                                    return fail("Bad boidAgent.minAltitude");
                                                }
                                            } else if (bk == "maxAltitude") {
                                                if (!r.ReadFloat(pe.boidAgent.maxAltitude)) {
                                                    return fail("Bad boidAgent.maxAltitude");
                                                }
                                            } else if (bk == "velocity") {
                                                float v[3]{};
                                                if (!r.ReadFloatArray(v, 3)) {
                                                    return fail("Bad boidAgent.velocity");
                                                }
                                                pe.boidAgent.velocity = {v[0], v[1], v[2]};
                                            } else if (bk == "wingPhase") {
                                                if (!r.ReadFloat(pe.boidAgent.wingPhase)) {
                                                    return fail("Bad boidAgent.wingPhase");
                                                }
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad boidAgent field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) {
                                                return fail("Unclosed boidAgent");
                                            }
                                            break;
                                        }
                                    }
                                } else if (ek == "prefabInstance") {
                                    pe.hasPrefabInstance = true;
                                    if (!r.Consume('{')) return fail("Expected prefabInstance object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string pk;
                                            if (!r.ReadString(pk) || !r.Consume(':')) {
                                                return fail("Bad prefabInstance key");
                                            }
                                            if (pk == "prefabVfsPath") {
                                                if (!r.ReadString(pe.prefabInstance.prefabVfsPath)) {
                                                    return fail("Bad prefabInstance.prefabVfsPath");
                                                }
                                            } else if (pk == "prefabNodeIndex") {
                                                double d = 0.0;
                                                if (!r.ReadDouble(d)) {
                                                    return fail("Bad prefabInstance.prefabNodeIndex");
                                                }
                                                pe.prefabInstance.prefabNodeIndex =
                                                    static_cast<uint32_t>(std::max(0.0, d));
                                            } else if (pk == "overridesJson") {
                                                if (!r.ReadString(pe.prefabInstance.overridesJson)) {
                                                    return fail("Bad prefabInstance.overridesJson");
                                                }
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad prefabInstance field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) {
                                                return fail("Unclosed prefabInstance");
                                            }
                                            break;
                                        }
                                    }
                                } else if (ek == "waterWakeSource") {
                                    pe.hasWaterWakeSource = true;
                                    if (!r.Consume('{')) return fail("Expected waterWakeSource object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string wk;
                                            if (!r.ReadString(wk) || !r.Consume(':')) {
                                                return fail("Bad waterWakeSource key");
                                            }
                                            if (wk == "active") {
                                                if (!r.ReadBool(pe.waterWakeSource.active)) {
                                                    return fail("Bad waterWakeSource.active");
                                                }
                                            } else if (wk == "radius") {
                                                double d = 1.2;
                                                if (!r.ReadDouble(d)) return fail("Bad waterWakeSource.radius");
                                                pe.waterWakeSource.radius = static_cast<float>(d);
                                            } else if (wk == "strength") {
                                                double d = 1.0;
                                                if (!r.ReadDouble(d)) return fail("Bad waterWakeSource.strength");
                                                pe.waterWakeSource.strength = static_cast<float>(d);
                                            } else if (wk == "foamIntensity") {
                                                double d = 0.85;
                                                if (!r.ReadDouble(d)) return fail("Bad waterWakeSource.foamIntensity");
                                                pe.waterWakeSource.foamIntensity = static_cast<float>(d);
                                            } else if (wk == "minSpeedThreshold") {
                                                double d = 0.25;
                                                if (!r.ReadDouble(d)) return fail("Bad waterWakeSource.minSpeedThreshold");
                                                pe.waterWakeSource.minSpeedThreshold = static_cast<float>(d);
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad waterWakeSource field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed waterWakeSource");
                                            break;
                                        }
                                    }
                                } else if (ek == "decal") {
                                    pe.hasDecal = true;
                                    if (!r.Consume('{')) return fail("Expected decal object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string dk;
                                            if (!r.ReadString(dk) || !r.Consume(':')) {
                                                return fail("Bad decal key");
                                            }
                                            if (dk == "active") {
                                                if (!r.ReadBool(pe.decal.active)) return fail("Bad decal.active");
                                            } else if (dk == "type") {
                                                int iv = 0;
                                                if (!r.ReadInt(iv)) return fail("Bad decal.type");
                                                pe.decal.type = static_cast<DecalType>(std::clamp(iv, 0, 3));
                                            } else if (dk == "extents") {
                                                float arr[3] = {};
                                                if (!r.ReadFloatArray(arr, 3)) return fail("Bad decal.extents");
                                                pe.decal.extents = {arr[0], arr[1], arr[2]};
                                            } else if (dk == "tintColor") {
                                                if (!r.ReadFloatArray(pe.decal.tintColor, 4)) {
                                                    return fail("Bad decal.tintColor");
                                                }
                                            } else if (dk == "lifetimeSec") {
                                                double d = 18.0;
                                                if (!r.ReadDouble(d)) return fail("Bad decal.lifetimeSec");
                                                pe.decal.lifetimeSec = static_cast<float>(d);
                                            } else if (dk == "fadeOutSec") {
                                                double d = 3.0;
                                                if (!r.ReadDouble(d)) return fail("Bad decal.fadeOutSec");
                                                pe.decal.fadeOutSec = static_cast<float>(d);
                                            } else if (dk == "roughnessOverride") {
                                                double d = 0.22;
                                                if (!r.ReadDouble(d)) return fail("Bad decal.roughnessOverride");
                                                pe.decal.roughnessOverride = static_cast<float>(d);
                                            } else if (dk == "ageSec") {
                                                double d = 0.0;
                                                if (!r.ReadDouble(d)) return fail("Bad decal.ageSec");
                                                pe.decal.ageSec = static_cast<float>(d);
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad decal field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed decal");
                                            break;
                                        }
                                    }
                                } else if (ek == "joint") {
                                    pe.hasJoint = true;
                                    if (!r.Consume('{')) return fail("Expected joint object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string jk;
                                            if (!r.ReadString(jk) || !r.Consume(':'))
                                                return fail("Bad joint key");
                                            if (jk == "enabled") {
                                                if (!r.ReadBool(pe.joint.enabled))
                                                    return fail("Bad joint.enabled");
                                            } else if (jk == "type") {
                                                int iv = 0;
                                                if (!r.ReadInt(iv)) return fail("Bad joint.type");
                                                pe.joint.type =
                                                    static_cast<JointType>(std::clamp(iv, 0, 3));
                                            } else if (jk == "connectedEntityName") {
                                                if (!r.ReadString(pe.joint.connectedEntityName))
                                                    return fail("Bad joint.connectedEntityName");
                                            } else if (jk == "localAnchorA") {
                                                float arr[3];
                                                if (!r.ReadFloatArray(arr, 3))
                                                    return fail("Bad joint.localAnchorA");
                                                pe.joint.localAnchorA = {arr[0], arr[1], arr[2]};
                                            } else if (jk == "localAnchorB") {
                                                float arr[3];
                                                if (!r.ReadFloatArray(arr, 3))
                                                    return fail("Bad joint.localAnchorB");
                                                pe.joint.localAnchorB = {arr[0], arr[1], arr[2]};
                                            } else if (jk == "localAxisA") {
                                                float arr[3];
                                                if (!r.ReadFloatArray(arr, 3))
                                                    return fail("Bad joint.localAxisA");
                                                pe.joint.localAxisA = {arr[0], arr[1], arr[2]};
                                            } else if (jk == "localAxisB") {
                                                float arr[3];
                                                if (!r.ReadFloatArray(arr, 3))
                                                    return fail("Bad joint.localAxisB");
                                                pe.joint.localAxisB = {arr[0], arr[1], arr[2]};
                                            } else if (jk == "restLength") {
                                                double d = 1.0;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad joint.restLength");
                                                pe.joint.restLength = static_cast<float>(d);
                                            } else if (jk == "compliance") {
                                                double d = 0.0;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad joint.compliance");
                                                pe.joint.compliance = static_cast<float>(d);
                                            } else if (jk == "stiffness") {
                                                double d = 45.0;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad joint.stiffness");
                                                pe.joint.stiffness = static_cast<float>(d);
                                            } else if (jk == "damping") {
                                                double d = 3.5;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad joint.damping");
                                                pe.joint.damping = static_cast<float>(d);
                                            } else if (jk == "breakForce") {
                                                double d = 0.0;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad joint.breakForce");
                                                pe.joint.breakForce = static_cast<float>(d);
                                            } else if (jk == "collideConnected") {
                                                if (!r.ReadBool(pe.joint.collideConnected))
                                                    return fail("Bad joint.collideConnected");
                                            } else if (jk == "broken") {
                                                if (!r.ReadBool(pe.joint.broken))
                                                    return fail("Bad joint.broken");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad joint field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed joint");
                                            break;
                                        }
                                    }
                                } else if (ek == "cloth") {
                                    pe.hasCloth = true;
                                    if (!r.Consume('{')) return fail("Expected cloth object");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string ck;
                                            if (!r.ReadString(ck) || !r.Consume(':'))
                                                return fail("Bad cloth key");
                                            if (ck == "active") {
                                                if (!r.ReadBool(pe.cloth.active))
                                                    return fail("Bad cloth.active");
                                            } else if (ck == "gridWidth") {
                                                int iv = 9;
                                                if (!r.ReadInt(iv))
                                                    return fail("Bad cloth.gridWidth");
                                                pe.cloth.gridWidth =
                                                    static_cast<uint32_t>(std::clamp(iv, 2, 32));
                                            } else if (ck == "gridHeight") {
                                                int iv = 11;
                                                if (!r.ReadInt(iv))
                                                    return fail("Bad cloth.gridHeight");
                                                pe.cloth.gridHeight =
                                                    static_cast<uint32_t>(std::clamp(iv, 2, 32));
                                            } else if (ck == "sizeWidth") {
                                                double d = 2.2;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad cloth.sizeWidth");
                                                pe.cloth.sizeWidth = static_cast<float>(d);
                                            } else if (ck == "sizeHeight") {
                                                double d = 3.2;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad cloth.sizeHeight");
                                                pe.cloth.sizeHeight = static_cast<float>(d);
                                            } else if (ck == "stretchCompliance") {
                                                double d = 0.0002;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad cloth.stretchCompliance");
                                                pe.cloth.stretchCompliance = static_cast<float>(d);
                                            } else if (ck == "bendCompliance") {
                                                double d = 0.04;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad cloth.bendCompliance");
                                                pe.cloth.bendCompliance = static_cast<float>(d);
                                            } else if (ck == "windLiftDrag") {
                                                double d = 1.0;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad cloth.windLiftDrag");
                                                pe.cloth.windLiftDrag = static_cast<float>(d);
                                            } else if (ck == "damping") {
                                                double d = 0.015;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad cloth.damping");
                                                pe.cloth.damping = static_cast<float>(d);
                                            } else if (ck == "gravityScale") {
                                                double d = 0.85;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad cloth.gravityScale");
                                                pe.cloth.gravityScale = static_cast<float>(d);
                                            } else if (ck == "pinMask") {
                                                int iv = 1;
                                                if (!r.ReadInt(iv))
                                                    return fail("Bad cloth.pinMask");
                                                pe.cloth.pinMask =
                                                    static_cast<uint32_t>(std::max(0, iv));
                                            } else if (ck == "substeps") {
                                                int iv = 4;
                                                if (!r.ReadInt(iv))
                                                    return fail("Bad cloth.substeps");
                                                pe.cloth.substeps =
                                                    static_cast<uint32_t>(std::clamp(iv, 1, 8));
                                            } else if (ck == "enableCapsuleCollider") {
                                                if (!r.ReadBool(pe.cloth.enableCapsuleCollider))
                                                    return fail("Bad cloth.enableCapsuleCollider");
                                            } else if (ck == "capsuleStart") {
                                                float arr[3];
                                                if (!r.ReadFloatArray(arr, 3))
                                                    return fail("Bad cloth.capsuleStart");
                                                pe.cloth.capsuleStart = {arr[0], arr[1], arr[2]};
                                            } else if (ck == "capsuleEnd") {
                                                float arr[3];
                                                if (!r.ReadFloatArray(arr, 3))
                                                    return fail("Bad cloth.capsuleEnd");
                                                pe.cloth.capsuleEnd = {arr[0], arr[1], arr[2]};
                                            } else if (ck == "capsuleRadius") {
                                                double d = 0.14;
                                                if (!r.ReadDouble(d))
                                                    return fail("Bad cloth.capsuleRadius");
                                                pe.cloth.capsuleRadius = static_cast<float>(d);
                                            } else if (ck == "materialSlot") {
                                                int iv = 0;
                                                if (!r.ReadInt(iv))
                                                    return fail("Bad cloth.materialSlot");
                                                pe.cloth.materialSlot =
                                                    static_cast<uint32_t>(std::max(0, iv));
                                            } else if (ck == "color") {
                                                if (!r.ReadFloatArray(pe.cloth.color, 4))
                                                    return fail("Bad cloth.color");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad cloth field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed cloth");
                                            break;
                                        }
                                    }
                                } else if (ek == "networkIdentity") {
                                    pe.hasNetworkIdentity = true;
                                    if (!r.Consume('{')) return fail("Expected networkIdentity");
                                    if (!r.Consume('}')) {
                                        while (true) {
                                            std::string nk;
                                            if (!r.ReadString(nk) || !r.Consume(':')) {
                                                return fail("Bad networkIdentity key");
                                            }
                                            if (nk == "netId") {
                                                if (!r.ReadUint(pe.networkIdentity.netId))
                                                    return fail("Bad networkIdentity.netId");
                                            } else if (nk == "ownerPeerId") {
                                                if (!r.ReadUint(pe.networkIdentity.ownerPeerId))
                                                    return fail("Bad networkIdentity.ownerPeerId");
                                            } else if (nk == "replicateRateHz") {
                                                if (!r.ReadUint(pe.networkIdentity.replicateRateHz))
                                                    return fail("Bad networkIdentity.replicateRateHz");
                                                pe.networkIdentity.replicateRateHz = std::clamp(
                                                    pe.networkIdentity.replicateRateHz, 1u, 60u);
                                            } else if (nk == "interpolateRemote") {
                                                if (!r.ReadBool(pe.networkIdentity.interpolateRemote))
                                                    return fail("Bad networkIdentity.interpolateRemote");
                                            } else if (nk == "replicateTransform") {
                                                if (!r.ReadBool(pe.networkIdentity.replicateTransform))
                                                    return fail("Bad networkIdentity.replicateTransform");
                                            } else if (nk == "replicateReflected") {
                                                if (!r.ReadBool(pe.networkIdentity.replicateReflected))
                                                    return fail("Bad networkIdentity.replicateReflected");
                                            } else if (nk == "archetypeTag") {
                                                if (!r.ReadString(pe.networkIdentity.archetypeTag))
                                                    return fail("Bad networkIdentity.archetypeTag");
                                            } else if (!r.SkipValue()) {
                                                return fail("Bad networkIdentity field");
                                            }
                                            if (r.Consume(',')) continue;
                                            if (!r.Consume('}')) return fail("Unclosed networkIdentity");
                                            break;
                                        }
                                    }
                                } else if (!r.SkipValue()) {
                                    return fail("Bad entity field");
                                }
                                if (r.Consume(',')) continue;
                                if (!r.Consume('}')) return fail("Unclosed entity object");
                                break;
                            }
                        }
                        parsed.push_back(std::move(pe));
                        if (r.Consume(',')) continue;
                        if (!r.Consume(']')) return fail("Unclosed entities array");
                        break;
                    }
                }
            } else if (!r.SkipValue()) {
                return fail("Bad root value");
            }
            if (r.Consume(',')) continue;
            if (!r.Consume('}')) return fail("Unclosed root object");
            break;
        }
    }
    if (!foundEntities) return fail("Missing 'entities' array");

    Clear();
    std::vector<EntityId> created;
    created.reserve(parsed.size());
    for (const auto& pe : parsed) {
        const EntityId e = CreateEntity(pe.name);
        created.push_back(e);
        if (pe.hasTransform) {
            auto* tr = TryGet<TransformComponent>(e);
            *tr = pe.transform;
            tr->dirty = true;
            tr->hasPrevSnapshot = false;
        }
        if (pe.hasMesh) {
            auto m = pe.mesh;
            m.dirty = true;
            Emplace<MeshRendererComponent>(e, m);
        }
        if (pe.hasLight) Emplace<LightComponent>(e, pe.light);
        if (pe.hasCamera) Emplace<CameraComponent>(e, pe.camera);
        if (pe.hasAtmo) {
            auto a = pe.atmo;
            a.dirty = true;
            Emplace<AtmosphereComponent>(e, a);
        }
        if (pe.hasOcean) {
            auto o = pe.ocean;
            o.dirty = true;
            Emplace<OceanComponent>(e, o);
        }
        if (pe.hasRigidBody) Emplace<RigidBodyComponent>(e, pe.rigidBody);
        if (pe.hasCollider) Emplace<ColliderComponent>(e, pe.collider);
        if (pe.hasBuoyancy) Emplace<BuoyancyComponent>(e, pe.buoyancy);
        if (pe.hasKcc) Emplace<CharacterControllerComponent>(e, pe.kcc);
        if (pe.hasAnimator) Emplace<AnimatorComponent>(e, pe.animator);
        if (pe.hasBoneAttachment) Emplace<BoneAttachmentComponent>(e, pe.boneAttachment);
        if (pe.hasAudioSource) Emplace<AudioSourceComponent>(e, pe.audioSource);
        if (pe.hasAudioListener) Emplace<AudioListenerComponent>(e, pe.audioListener);
        if (pe.hasScriptBehavior) Emplace<ScriptBehaviorComponent>(e, pe.scriptBehavior);
        if (pe.hasParticleEmitter) Emplace<ParticleEmitterComponent>(e, pe.particleEmitter);
        if (pe.hasTerrain) {
            auto t = pe.terrain;
            t.dirty = true;
            Emplace<TerrainComponent>(e, t);
        }
        if (pe.hasNavAgent) Emplace<NavAgentComponent>(e, pe.navAgent);
        if (pe.hasBoidAgent) Emplace<BoidAgentComponent>(e, pe.boidAgent);
        if (pe.hasPrefabInstance) Emplace<PrefabInstanceComponent>(e, pe.prefabInstance);
        if (pe.hasWaterWakeSource) Emplace<WaterWakeSourceComponent>(e, pe.waterWakeSource);
        if (pe.hasDecal) Emplace<DecalComponent>(e, pe.decal);
        if (pe.hasJoint) Emplace<JointComponent>(e, pe.joint);
        if (pe.hasCloth) {
            auto cl = pe.cloth;
            cl.dirty = true;
            Emplace<ClothComponent>(e, cl);
        }
        if (pe.hasNetworkIdentity) Emplace<NetworkIdentityComponent>(e, pe.networkIdentity);
    }
    for (size_t i = 0; i < parsed.size(); ++i) {
        const int pIdx = parsed[i].parent;
        if (pIdx >= 0 && static_cast<size_t>(pIdx) < created.size()) {
            (void)SetParent(created[i], created[static_cast<size_t>(pIdx)]);
        }
    }
    // Resolve JointComponent::connectedEntityName -> live EntityId after all entities exist
    ForEach<JointComponent>([&](EntityId, JointComponent& jc) {
        if (!jc.connectedEntityName.empty()) {
            jc.connectedEntity = kInvalidEntity;
            for (size_t i = 0; i < parsed.size(); ++i) {
                if (parsed[i].name == jc.connectedEntityName) {
                    jc.connectedEntity = created[i];
                    break;
                }
            }
        }
    });
    UpdateTransformHierarchy();
    return true;
}

}  // namespace engine::ecs
