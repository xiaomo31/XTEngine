#include "engine/script/hot_reload_manager.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "engine/audio/audio_engine.h"
#include "engine/core/reflect.h"
#include "engine/ecs/components.h"
#include "engine/renderer/ui/debug_ui.h"
#include "engine/vfx/particle_system.h"

#if defined(__unix__) || defined(__ANDROID__) || defined(__APPLE__)
#include <dlfcn.h>
#endif

struct XTEngineHostContext {
    engine::ecs::World* world = nullptr;
    engine::audio::AudioEngine* audio = nullptr;
    renderer::ui::DebugUiContext* ui = nullptr;
    engine::vfx::ParticleSystem* particles = nullptr;
};

namespace engine::script {

namespace {

using namespace engine::ecs;

EntityId UnpackEntity(uint64_t packed) noexcept {
    EntityId id{};
    id.index = static_cast<uint32_t>(packed & 0xFFFFFFFFull);
    id.generation = static_cast<uint32_t>(packed >> 32u);
    return id;
}

uint64_t HostFindEntityByName(XTEngineHostContext* ctx, const char* name) {
    if (!ctx || !ctx->world || !name) return kInvalidEntity.Pack();
    EntityId found = kInvalidEntity;
    const std::string_view target(name);
    ctx->world->ForEach<TagComponent>([&](EntityId eid, const TagComponent& tag) {
        if (!found.IsValid() && tag.name == target) {
            found = eid;
        }
    });
    return found.Pack();
}

uint64_t HostCreateEntity(XTEngineHostContext* ctx, const char* name) {
    if (!ctx || !ctx->world) return kInvalidEntity.Pack();
    return ctx->world->CreateEntity(name ? name : "ScriptEntity").Pack();
}

void HostDestroyEntity(XTEngineHostContext* ctx, uint64_t entityPacked) {
    if (!ctx || !ctx->world) return;
    ctx->world->DestroyEntity(UnpackEntity(entityPacked));
}

int32_t HostIsAlive(XTEngineHostContext* ctx, uint64_t entityPacked) {
    if (!ctx || !ctx->world) return 0;
    return ctx->world->IsAlive(UnpackEntity(entityPacked)) ? 1 : 0;
}

uint32_t HostGetAliveEntityCount(XTEngineHostContext* ctx) {
    if (!ctx || !ctx->world) return 0u;
    return ctx->world->GetAliveEntityCount();
}

int32_t HostGetPosition(XTEngineHostContext* ctx, uint64_t entityPacked, float outPos[3]) {
    if (!ctx || !ctx->world || !outPos) return 0;
    const auto* tr = ctx->world->TryGet<TransformComponent>(UnpackEntity(entityPacked));
    if (!tr) return 0;
    outPos[0] = tr->position.x;
    outPos[1] = tr->position.y;
    outPos[2] = tr->position.z;
    return 1;
}

int32_t HostSetPosition(XTEngineHostContext* ctx, uint64_t entityPacked, const float pos[3]) {
    if (!ctx || !ctx->world || !pos) return 0;
    auto* tr = ctx->world->TryGet<TransformComponent>(UnpackEntity(entityPacked));
    if (!tr) return 0;
    tr->SetPosition({pos[0], pos[1], pos[2]});
    return 1;
}

int32_t HostGetWorldPosition(XTEngineHostContext* ctx, uint64_t entityPacked, float outPos[3]) {
    if (!ctx || !ctx->world || !outPos) return 0;
    const auto* tr = ctx->world->TryGet<TransformComponent>(UnpackEntity(entityPacked));
    if (!tr) return 0;
    const Vec3 wp = tr->worldMatrix.ExtractTranslation();
    outPos[0] = wp.x;
    outPos[1] = wp.y;
    outPos[2] = wp.z;
    return 1;
}

int32_t HostGetScale(XTEngineHostContext* ctx, uint64_t entityPacked, float outScale[3]) {
    if (!ctx || !ctx->world || !outScale) return 0;
    const auto* tr = ctx->world->TryGet<TransformComponent>(UnpackEntity(entityPacked));
    if (!tr) return 0;
    outScale[0] = tr->scale.x;
    outScale[1] = tr->scale.y;
    outScale[2] = tr->scale.z;
    return 1;
}

int32_t HostSetScale(XTEngineHostContext* ctx, uint64_t entityPacked, const float scale[3]) {
    if (!ctx || !ctx->world || !scale) return 0;
    auto* tr = ctx->world->TryGet<TransformComponent>(UnpackEntity(entityPacked));
    if (!tr) return 0;
    tr->SetScale({scale[0], scale[1], scale[2]});
    return 1;
}

int32_t HostSetMeshColor(XTEngineHostContext* ctx, uint64_t entityPacked, const float rgba[4]) {
    if (!ctx || !ctx->world || !rgba) return 0;
    auto* mr = ctx->world->TryGet<MeshRendererComponent>(UnpackEntity(entityPacked));
    if (!mr) return 0;
    mr->color[0] = rgba[0];
    mr->color[1] = rgba[1];
    mr->color[2] = rgba[2];
    mr->color[3] = rgba[3];
    mr->dirty = true;
    return 1;
}

int32_t HostSetLightColorIntensity(XTEngineHostContext* ctx, uint64_t entityPacked,
                                   const float rgb[3], float intensity) {
    if (!ctx || !ctx->world || !rgb) return 0;
    auto* lt = ctx->world->TryGet<LightComponent>(UnpackEntity(entityPacked));
    if (!lt) return 0;
    lt->color[0] = rgb[0];
    lt->color[1] = rgb[1];
    lt->color[2] = rgb[2];
    lt->intensity = intensity;
    return 1;
}

int32_t HostAddRigidBodyImpulse(XTEngineHostContext* ctx, uint64_t entityPacked,
                                const float impulse[3]) {
    if (!ctx || !ctx->world || !impulse) return 0;
    auto* rb = ctx->world->TryGet<RigidBodyComponent>(UnpackEntity(entityPacked));
    if (!rb) return 0;
    rb->AddImpulse({impulse[0], impulse[1], impulse[2]});
    return 1;
}

int32_t HostGetReflectedFloat(XTEngineHostContext* ctx, uint64_t entityPacked,
                              const char* compName, const char* fieldName, float* outVal) {
    if (!ctx || !ctx->world || !compName || !fieldName || !outVal) return 0;
    return reflect::ReflectionRegistry::Instance().GetEntityFloat(
               *ctx->world, UnpackEntity(entityPacked), compName, fieldName, *outVal)
               ? 1
               : 0;
}

int32_t HostSetReflectedFloat(XTEngineHostContext* ctx, uint64_t entityPacked,
                              const char* compName, const char* fieldName, float val) {
    if (!ctx || !ctx->world || !compName || !fieldName) return 0;
    return reflect::ReflectionRegistry::Instance().SetEntityFloat(
               *ctx->world, UnpackEntity(entityPacked), compName, fieldName, val)
               ? 1
               : 0;
}

int32_t HostGetReflectedBool(XTEngineHostContext* ctx, uint64_t entityPacked, const char* compName,
                             const char* fieldName, int32_t* outVal) {
    if (!ctx || !ctx->world || !compName || !fieldName || !outVal) return 0;
    bool b = false;
    if (!reflect::ReflectionRegistry::Instance().GetEntityBool(
            *ctx->world, UnpackEntity(entityPacked), compName, fieldName, b)) {
        return 0;
    }
    *outVal = b ? 1 : 0;
    return 1;
}

int32_t HostSetReflectedBool(XTEngineHostContext* ctx, uint64_t entityPacked, const char* compName,
                             const char* fieldName, int32_t val) {
    if (!ctx || !ctx->world || !compName || !fieldName) return 0;
    return reflect::ReflectionRegistry::Instance().SetEntityBool(
               *ctx->world, UnpackEntity(entityPacked), compName, fieldName, val != 0)
               ? 1
               : 0;
}

int32_t HostGetReflectedVec3(XTEngineHostContext* ctx, uint64_t entityPacked, const char* compName,
                             const char* fieldName, float outVec[3]) {
    if (!ctx || !ctx->world || !compName || !fieldName || !outVec) return 0;
    Vec3 v{};
    if (!reflect::ReflectionRegistry::Instance().GetEntityVec3(
            *ctx->world, UnpackEntity(entityPacked), compName, fieldName, v)) {
        return 0;
    }
    outVec[0] = v.x;
    outVec[1] = v.y;
    outVec[2] = v.z;
    return 1;
}

int32_t HostSetReflectedVec3(XTEngineHostContext* ctx, uint64_t entityPacked, const char* compName,
                             const char* fieldName, const float vec[3]) {
    if (!ctx || !ctx->world || !compName || !fieldName || !vec) return 0;
    return reflect::ReflectionRegistry::Instance().SetEntityVec3(
               *ctx->world, UnpackEntity(entityPacked), compName, fieldName,
               {vec[0], vec[1], vec[2]})
               ? 1
               : 0;
}

int32_t HostSetScriptCustomData(XTEngineHostContext* ctx, uint64_t entityPacked,
                                const char* customData) {
    if (!ctx || !ctx->world || !customData) return 0;
    auto* sb = ctx->world->TryGet<ScriptBehaviorComponent>(UnpackEntity(entityPacked));
    if (!sb) return 0;
    sb->customData = customData;
    return 1;
}

void HostForEachScriptBehavior(XTEngineHostContext* ctx, XTEngineScriptBehaviorVisitorFn visitor,
                               void* userData) {
    if (!ctx || !ctx->world || !visitor) return;
    ctx->world->ForEach<ScriptBehaviorComponent>(
        [&](EntityId eid, ScriptBehaviorComponent& sb) {
            if (!sb.enabled) return;
            const auto* tag = ctx->world->TryGet<TagComponent>(eid);
            XTEngineScriptBehaviorView view{};
            view.entityPacked = eid.Pack();
            view.entityName = tag ? tag->name.c_str() : "";
            view.scriptClass = sb.scriptClass.c_str();
            view.customData = sb.customData.c_str();
            view.paramA = &sb.paramA;
            view.paramB = &sb.paramB;
            view.paramC = &sb.paramC;
            view.elapsedTime = &sb.elapsedTime;
            view.tickCount = &sb.tickCount;
            view.stateTag = &sb.stateTag;
            view.stateValue = &sb.stateValue;
            visitor(&view, userData);
        });
}

uint32_t HostPlayOneShot3D(XTEngineHostContext* ctx, const char* clipName, const float pos[3],
                           float volume, float pitch) {
    if (!ctx || !ctx->audio || !ctx->audio->IsInitialized() || !clipName || !pos) return 0u;
    return ctx->audio->PlayOneShot3D(clipName, {pos[0], pos[1], pos[2]}, volume, pitch,
                                     audio::AudioBus::Sfx);
}

void HostShowToast(XTEngineHostContext* ctx, const char* text, float durationSec,
                   int32_t isWarning) {
    if (!ctx || !ctx->ui || !text) return;
    ctx->ui->ShowToast(text, durationSec, isWarning != 0);
}

void HostLogInfo(XTEngineHostContext*, const char* text) {
    if (!text) return;
    std::cout << "[GameplaySO] " << text << "\n";
}

void HostSpawnParticleBurst(XTEngineHostContext* ctx, const float pos[3], uint32_t count,
                            const float rgb[3], float speed, float size, int32_t additive) {
    if (!ctx || !ctx->particles || !pos || !rgb || count == 0u) return;
    ctx->particles->SpawnBurst({pos[0], pos[1], pos[2]}, count, rgb, speed, size, additive != 0);
}

XTEngineGameplayHostApi MakeHostApi(XTEngineHostContext* ctx) noexcept {
    XTEngineGameplayHostApi api{};
    api.abiVersion = XTENGINE_GAMEPLAY_ABI_VERSION;
    api.structSize = static_cast<uint32_t>(sizeof(XTEngineGameplayHostApi));
    api.ctx = ctx;
    api.findEntityByName = &HostFindEntityByName;
    api.createEntity = &HostCreateEntity;
    api.destroyEntity = &HostDestroyEntity;
    api.isAlive = &HostIsAlive;
    api.getAliveEntityCount = &HostGetAliveEntityCount;
    api.getPosition = &HostGetPosition;
    api.setPosition = &HostSetPosition;
    api.getWorldPosition = &HostGetWorldPosition;
    api.getScale = &HostGetScale;
    api.setScale = &HostSetScale;
    api.setMeshColor = &HostSetMeshColor;
    api.setLightColorIntensity = &HostSetLightColorIntensity;
    api.addRigidBodyImpulse = &HostAddRigidBodyImpulse;
    api.getReflectedFloat = &HostGetReflectedFloat;
    api.setReflectedFloat = &HostSetReflectedFloat;
    api.getReflectedBool = &HostGetReflectedBool;
    api.setReflectedBool = &HostSetReflectedBool;
    api.getReflectedVec3 = &HostGetReflectedVec3;
    api.setReflectedVec3 = &HostSetReflectedVec3;
    api.setScriptCustomData = &HostSetScriptCustomData;
    api.forEachScriptBehavior = &HostForEachScriptBehavior;
    api.playOneShot3D = &HostPlayOneShot3D;
    api.showToast = &HostShowToast;
    api.logInfo = &HostLogInfo;
    api.spawnParticleBurst = &HostSpawnParticleBurst;
    return api;
}

bool CopyBinaryFile(const std::string& src, const std::string& dst, std::string& outErr) {
    std::error_code ec;
    const auto parent = std::filesystem::path(dst).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ifstream ifs(src, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
        outErr = "Failed to open source .so: " + src;
        return false;
    }
    std::ofstream ofs(dst, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.is_open()) {
        outErr = "Failed to create shadow .so: " + dst;
        return false;
    }
    ofs << ifs.rdbuf();
    ofs.flush();
    if (!ofs.good()) {
        outErr = "Failed while copying shadow .so";
        return false;
    }
    const auto sz = std::filesystem::file_size(dst, ec);
    if (ec || sz < 64u) {
        outErr = "Candidate .so file is empty or truncated";
        return false;
    }
    return true;
}

bool OpenAndValidateSharedLib(const std::string& shadowPath, void*& outHandle,
                              const XTEngineGameplayModuleVTable*& outVtable,
                              std::string& outErr) {
    outHandle = nullptr;
    outVtable = nullptr;
#if defined(__unix__) || defined(__ANDROID__) || defined(__APPLE__)
    (void)dlerror();
    void* h = dlopen(shadowPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        const char* e = dlerror();
        outErr = e ? std::string("dlopen failed: ") + e : "dlopen failed";
        return false;
    }
    auto getFn = reinterpret_cast<XTEngineGetGameplayModuleFn>(
        dlsym(h, XTENGINE_GAMEPLAY_EXPORT_SYMBOL));
    if (!getFn) {
        dlclose(h);
        outErr = std::string("Missing export symbol ") + XTENGINE_GAMEPLAY_EXPORT_SYMBOL;
        return false;
    }
    const XTEngineGameplayModuleVTable* vt = getFn();
    if (!vt) {
        dlclose(h);
        outErr = "XTEngine_GetGameplayModule returned nullptr";
        return false;
    }
    if (vt->abiVersion != XTENGINE_GAMEPLAY_ABI_VERSION) {
        const uint32_t gotAbi = vt->abiVersion;
        dlclose(h);
        outErr = "Gameplay ABI mismatch (got " + std::to_string(gotAbi) + ", expected " +
                 std::to_string(XTENGINE_GAMEPLAY_ABI_VERSION) + ")";
        return false;
    }
    outHandle = h;
    outVtable = vt;
    return true;
#else
    (void)shadowPath;
    outErr = "Dynamic .so loading is unsupported on this platform";
    return false;
#endif
}

void CloseSharedLib(void*& handle) noexcept {
#if defined(__unix__) || defined(__ANDROID__) || defined(__APPLE__)
    if (handle) {
        dlclose(handle);
        handle = nullptr;
    }
#else
    handle = nullptr;
#endif
}

}  // namespace

HotReloadManager::~HotReloadManager() { UnloadModule(nullptr, nullptr, nullptr); }

void HotReloadManager::CleanupShadowFile(const std::string& path) noexcept {
    if (path.empty()) return;
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

bool HotReloadManager::LoadModule(const std::string& soPath, ecs::World& world,
                                  audio::AudioEngine* audio, renderer::ui::DebugUiContext* ui) {
    UnloadModule(&world, audio, ui);
    sourcePath_ = soPath;
    watcher_.Clear();
    pendingReload_ = false;
    pollAccumSec_ = 0.0f;

    if (sourcePath_.empty()) return false;
    watcher_.SetPollInterval(pollIntervalSec_);
    watcher_.Watch(sourcePath_, sourcePath_,
                   [this](const std::string&, const std::string&) { pendingReload_ = true; });
    return ReloadInternal(world, audio, ui, /*isHotReload=*/false);
}

void HotReloadManager::UnloadModule(ecs::World* world, audio::AudioEngine* audio,
                                    renderer::ui::DebugUiContext* ui) {
    if (activeHandle_ && activeVtable_ && activeVtable_->onUnload && world) {
        XTEngineHostContext ctx{world, audio, ui, particles_};
        const XTEngineGameplayHostApi api = MakeHostApi(&ctx);
        activeVtable_->onUnload(&api, 0);
    }
    CloseSharedLib(activeHandle_);
    activeVtable_ = nullptr;
    CleanupShadowFile(activeShadowPath_);
    activeShadowPath_.clear();
}

bool HotReloadManager::PollAndReload(float dtSeconds, ecs::World& world,
                                     audio::AudioEngine* audio,
                                     renderer::ui::DebugUiContext* ui) {
    if (sourcePath_.empty()) return false;
    watcher_.SetPollInterval(pollIntervalSec_);
    (void)watcher_.Poll(std::max(0.0f, dtSeconds), false);
    if (!pendingReload_) return false;
    pendingReload_ = false;
    return ReloadInternal(world, audio, ui, /*isHotReload=*/IsLoaded());
}

bool HotReloadManager::ForceReload(ecs::World& world, audio::AudioEngine* audio,
                                   renderer::ui::DebugUiContext* ui) {
    if (sourcePath_.empty()) return false;
    pendingReload_ = false;
    return ReloadInternal(world, audio, ui, /*isHotReload=*/IsLoaded());
}

bool HotReloadManager::ReloadInternal(ecs::World& world, audio::AudioEngine* audio,
                                      renderer::ui::DebugUiContext* ui, bool isHotReload) {
    const auto t0 = std::chrono::steady_clock::now();

    // Phase 1: Shadow-copy (when shadowDir_ is set) & validate candidate .so BEFORE disrupting World!
    // When shadowDir_ is empty (e.g. Android nativeLibraryDir under W^X SELinux policy), dlopen
    // sourcePath_ directly without copying or unlinking the installed shared library.
    std::string candidateShadow;
    std::string loadPath = sourcePath_;
    std::string err;
    if (!shadowDir_.empty()) {
        const std::string stem = std::filesystem::path(sourcePath_).stem().string();
        const uint32_t gen = ++shadowGen_;
        candidateShadow = shadowDir_ + "/" + (stem.empty() ? "gameplay" : stem) + "_g" +
                          std::to_string(gen) + ".so";
        if (!CopyBinaryFile(sourcePath_, candidateShadow, err)) {
            CleanupShadowFile(candidateShadow);
            ++failedReloadCount_;
            lastError_ = err;
            if (ui) ui->ShowToast("HOT-RELOAD FAILED (KEPT LIVE): " + err, 3.0f, true);
            return false;
        }
        loadPath = candidateShadow;
    }

    void* candHandle = nullptr;
    const XTEngineGameplayModuleVTable* candVtable = nullptr;
    if (!OpenAndValidateSharedLib(loadPath, candHandle, candVtable, err)) {
        CleanupShadowFile(candidateShadow);
        ++failedReloadCount_;
        lastError_ = err;
        if (ui) ui->ShowToast("HOT-RELOAD REJECTED: " + err, 3.0f, true);
        return false;
    }

    // Phase 2: Transactional World JSON snapshot + unload old + restore + activate new
    const std::string worldSnapshotJson = isHotReload ? world.SerializeSceneJson() : std::string{};
    const std::string prevShadowPath = activeShadowPath_;

    XTEngineHostContext ctx{&world, audio, ui, particles_};
    const XTEngineGameplayHostApi api = MakeHostApi(&ctx);

    if (activeHandle_ && activeVtable_) {
        if (activeVtable_->onUnload) {
            activeVtable_->onUnload(&api, 1);
        }
        CloseSharedLib(activeHandle_);
        activeVtable_ = nullptr;
    }

    if (isHotReload && !worldSnapshotJson.empty()) {
        std::string parseErr;
        if (!world.DeserializeSceneJson(worldSnapshotJson, &parseErr)) {
            CloseSharedLib(candHandle);
            CleanupShadowFile(candidateShadow);
            ++failedReloadCount_;
            lastError_ = "World snapshot restore failed: " + parseErr;
            return false;
        }
        if (onWorldRestored_) onWorldRestored_(world);
    }

    int32_t loadOk = 1;
    if (candVtable->onLoad) {
        loadOk = candVtable->onLoad(&api, isHotReload ? 1 : 0);
    }

    if (loadOk == 0) {
        // Candidate self-rejected during onLoad -> transactional rollback to previous shadow .so & snapshot!
        CloseSharedLib(candHandle);
        CleanupShadowFile(candidateShadow);
        ++failedReloadCount_;
        lastError_ = "Gameplay module onLoad() returned failure; rolled back safely";

        if (isHotReload && !worldSnapshotJson.empty()) {
            (void)world.DeserializeSceneJson(worldSnapshotJson);
            if (onWorldRestored_) onWorldRestored_(world);
        }
        if (!prevShadowPath.empty()) {
            std::string rbErr;
            if (OpenAndValidateSharedLib(prevShadowPath, activeHandle_, activeVtable_, rbErr)) {
                if (activeVtable_->onLoad) (void)activeVtable_->onLoad(&api, 1);
            }
        }
        if (ui) ui->ShowToast("HOT-RELOAD ROLLED BACK SAFELY", 3.0f, true);
        return false;
    }

    // Commit new module & discard superseded shadow .so
    if (!prevShadowPath.empty() && prevShadowPath != candidateShadow) {
        CleanupShadowFile(prevShadowPath);
    }
    activeHandle_ = candHandle;
    activeVtable_ = candVtable;
    activeShadowPath_ = candidateShadow;
    if (isHotReload) ++reloadCount_;
    lastError_.clear();

    const auto t1 = std::chrono::steady_clock::now();
    lastReloadMs_ =
        std::chrono::duration<float, std::milli>(t1 - t0).count();

    if (isHotReload && ui) {
        char toast[128]{};
        std::snprintf(toast, sizeof(toast), "HOT-RELOADED %s v%u (#%u, %.1fms)",
                      activeVtable_->moduleName ? activeVtable_->moduleName : "Module",
                      activeVtable_->moduleVersion, reloadCount_,
                      static_cast<double>(lastReloadMs_));
        ui->ShowToast(toast, 2.8f, false);
    }
    return true;
}

void HotReloadManager::FixedUpdate(ecs::World& world, float fixedDt, audio::AudioEngine* audio,
                                   renderer::ui::DebugUiContext* ui) {
    if (!activeHandle_ || !activeVtable_ || !activeVtable_->onFixedUpdate) return;
    XTEngineHostContext ctx{&world, audio, ui, particles_};
    const XTEngineGameplayHostApi api = MakeHostApi(&ctx);
    activeVtable_->onFixedUpdate(&api, fixedDt);
}

void HotReloadManager::Update(ecs::World& world, float dtSeconds, audio::AudioEngine* audio,
                              renderer::ui::DebugUiContext* ui) {
    if (!activeHandle_ || !activeVtable_ || !activeVtable_->onUpdate) return;
    XTEngineHostContext ctx{&world, audio, ui, particles_};
    const XTEngineGameplayHostApi api = MakeHostApi(&ctx);
    activeVtable_->onUpdate(&api, dtSeconds);
}

HotReloadStats HotReloadManager::GetStats(const ecs::World* world) const {
    HotReloadStats st{};
    st.loaded = IsLoaded();
    st.watching = !sourcePath_.empty();
    st.sourcePath = sourcePath_;
    if (activeVtable_) {
        st.moduleName = activeVtable_->moduleName ? activeVtable_->moduleName : "Unnamed";
        st.moduleVersion = activeVtable_->moduleVersion;
    }
    st.reloadCount = reloadCount_;
    st.failedReloadCount = failedReloadCount_;
    st.lastReloadMs = lastReloadMs_;
    st.lastError = lastError_;
    if (world) {
        uint32_t count = 0u;
        for (ecs::EntityId e : world->GetAliveEntities()) {
            if (const auto* sb = world->TryGet<ecs::ScriptBehaviorComponent>(e)) {
                if (sb->enabled) ++count;
            }
        }
        st.activeScriptEntities = count;
    }
    return st;
}

}  // namespace engine::script
