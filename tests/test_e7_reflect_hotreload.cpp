#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/core/reflect.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/editor/undo_stack.h"
#include "engine/script/hot_reload_manager.h"

using namespace engine;
using namespace engine::ecs;
using namespace engine::reflect;
using namespace engine::editor;
using namespace engine::script;

#define CHECK(cond, msg)                                                                     \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << " — " << (msg) << "\n"; \
            return false;                                                                    \
        }                                                                                    \
    } while (false)

namespace {

std::string DetectCppCompiler() {
#ifdef XTENGINE_CXX
    return std::string(XTENGINE_CXX);
#else
    if (std::system("command -v clang++ >/dev/null 2>&1") == 0) return "clang++";
    if (std::system("command -v g++ >/dev/null 2>&1") == 0) return "g++";
    return "c++";
#endif
}

bool CompileSharedPlugin(const std::string& srcPath, const std::string& outSoPath,
                         std::string* outCmd = nullptr) {
    const std::string cxx = DetectCppCompiler();
    const std::string cmd = cxx + " -std=c++20 -shared -fPIC -O2 -I. \"" + srcPath + "\" -o \"" +
                            outSoPath + "\"";
    if (outCmd) *outCmd = cmd;
    return std::system(cmd.c_str()) == 0;
}

bool WriteTextFile(const std::string& path, const std::string& content) {
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    std::ofstream ofs(path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.is_open()) return false;
    ofs << content;
    return ofs.good();
}

void BumpFileMtimeForward(const std::string& path, int secondsAhead) {
    std::error_code ec;
    const auto cur = std::filesystem::last_write_time(path, ec);
    if (!ec) {
        std::filesystem::last_write_time(path, cur + std::chrono::seconds(secondsAhead), ec);
    }
}

bool TestComponentReflectionRegistryAndFieldMutation() {
    auto& reg = ReflectionRegistry::Instance();
    CHECK(reg.GetComponents().size() >= 16u,
          "Expected all 16 built-in ECS components to be registered in ReflectionRegistry");

    const char* requiredComps[] = {
        "TagComponent",      "TransformComponent",  "MeshRendererComponent",
        "LightComponent",    "CameraComponent",     "AtmosphereComponent",
        "OceanComponent",    "RigidBodyComponent",  "ColliderComponent",
        "BuoyancyComponent", "CharacterControllerComponent", "AnimatorComponent",
        "BoneAttachmentComponent", "AudioSourceComponent", "AudioListenerComponent",
        "ScriptBehaviorComponent",
    };
    for (const char* name : requiredComps) {
        const auto* ci = reg.FindComponent(name);
        CHECK(ci != nullptr && !ci->fields.empty(),
              std::string("Missing reflected component or fields: ") + name);
    }

    World world;
    const EntityId e = world.CreateEntity("ReflectedHero");
    auto& tr = world.Emplace<TransformComponent>(e);
    tr.dirty = false;
    auto& lt = world.Emplace<LightComponent>(e);
    auto& rb = world.Emplace<RigidBodyComponent>(e);
    rb.sleeping = true;
    auto& au = world.Emplace<AudioSourceComponent>(e);
    auto& sb = world.Emplace<ScriptBehaviorComponent>(e);

    // Mutate across 5 component types strictly through ReflectionRegistry!
    CHECK(reg.SetEntityVec3(world, e, "TransformComponent", "position", {3.5f, 2.25f, -4.0f}),
          "Reflected Vec3 set failed");
    CHECK(tr.dirty, "TransformComponent onPostEdit must mark dirty=true");
    CHECK(std::fabs(tr.position.x - 3.5f) < 1e-5f && std::fabs(tr.position.z + 4.0f) < 1e-5f,
          "Reflected Transform position mismatch");

    CHECK(reg.SetEntityFloat(world, e, "LightComponent", "intensity", 27.5f),
          "Reflected Light intensity set failed");
    CHECK(reg.SetEntityVec3(world, e, "LightComponent", "color", {0.2f, 0.8f, 0.95f}),
          "Reflected Light color set failed");
    CHECK(std::fabs(lt.intensity - 27.5f) < 1e-5f && std::fabs(lt.color[1] - 0.8f) < 1e-5f,
          "Reflected Light values mismatch");

    CHECK(reg.SetEntityFloat(world, e, "RigidBodyComponent", "mass", 42.0f),
          "Reflected RigidBody mass set failed");
    CHECK(!rb.sleeping && std::fabs(rb.mass - 42.0f) < 1e-5f,
          "RigidBody onPostEdit must wake sleeping body");

    CHECK(reg.SetEntityFloat(world, e, "AudioSourceComponent", "pitch", 1.35f),
          "Reflected Audio pitch set failed");
    CHECK(reg.SetEntityBool(world, e, "AudioSourceComponent", "spatialize", false),
          "Reflected Audio bool set failed");
    CHECK(std::fabs(au.pitch - 1.35f) < 1e-5f && !au.spatialize,
          "Reflected Audio values mismatch");

    CHECK(reg.SetEntityString(world, e, "ScriptBehaviorComponent", "scriptClass",
                              "OrreryHarmonicDriver"),
          "Reflected String set failed");
    CHECK(reg.SetEntityFloat(world, e, "ScriptBehaviorComponent", "paramA", 3.14f),
          "Reflected Script paramA set failed");
    CHECK(sb.scriptClass == "OrreryHarmonicDriver" && std::fabs(sb.paramA - 3.14f) < 1e-5f,
          "Reflected Script values mismatch");

    const auto attached = reg.GetEntityComponents(world, e);
    CHECK(attached.size() == 6u, "Expected 6 reflected components on test entity (incl. Tag)");

    std::cout << "[PASS] TestComponentReflectionRegistryAndFieldMutation ("
              << reg.GetComponents().size() << " components registered, 6-comp mutation + postEdit OK)\n";
    return true;
}

bool TestReflectedJsonSerializationAndUndoRedo() {
    auto& reg = ReflectionRegistry::Instance();
    World world;
    const EntityId e = world.CreateEntity("UndoTarget");
    auto& sb = world.Emplace<ScriptBehaviorComponent>(e);
    sb.scriptClass = "HarborBeaconPulse";
    sb.paramA = 1.5f;
    sb.paramB = 0.25f;
    sb.paramC = 0.75f;
    sb.customData = "beacon_north";
    sb.elapsedTime = 12.25f;
    sb.tickCount = 735u;
    sb.stateTag = 7;
    sb.stateValue = 0.88f;

    // 1. Generic Reflected Component JSON round-trip
    const auto* sbInfo = reg.FindComponent("ScriptBehaviorComponent");
    CHECK(sbInfo != nullptr, "Missing ScriptBehaviorComponent reflection");
    const std::string jBefore = ReflectionRegistry::SerializeComponentJson(*sbInfo, &sb);

    ScriptBehaviorComponent copy{};
    std::string err;
    CHECK(ReflectionRegistry::DeserializeComponentJson(*sbInfo, &copy, jBefore, &err),
          "Reflected JSON deserialize failed: " + err);
    CHECK(copy.scriptClass == sb.scriptClass && copy.customData == sb.customData &&
              copy.tickCount == sb.tickCount && copy.stateTag == sb.stateTag &&
              std::fabs(copy.paramA - sb.paramA) < 1e-4f &&
              std::fabs(copy.elapsedTime - sb.elapsedTime) < 1e-4f,
          "Reflected JSON round-trip field mismatch");

    // 2. Reflection-driven Undo/Redo via ReflectedComponentCommand
    sb.scriptClass = "OrreryHarmonicDriver";
    sb.paramA = 4.25f;
    sb.customData = "edited_payload";
    const std::string jAfter = ReflectionRegistry::SerializeComponentJson(*sbInfo, &sb);

    UndoStack undo(32u);
    undo.PushExecuted(std::make_unique<ReflectedComponentCommand>(
        e, "ScriptBehaviorComponent", jBefore, jAfter, "Edit ScriptBehavior"));

    CHECK(undo.Undo(world), "Reflected Undo failed");
    CHECK(sb.scriptClass == "HarborBeaconPulse" && std::fabs(sb.paramA - 1.5f) < 1e-4f &&
              sb.customData == "beacon_north",
          "Reflected Undo did not restore exact original fields");

    CHECK(undo.Redo(world), "Reflected Redo failed");
    CHECK(sb.scriptClass == "OrreryHarmonicDriver" && std::fabs(sb.paramA - 4.25f) < 1e-4f &&
              sb.customData == "edited_payload",
          "Reflected Redo did not re-apply edited fields");

    // 3. Full World .scene.json round-trip with ScriptBehaviorComponent (ENG-C-10)
    const std::string wj1 = world.SerializeSceneJson();
    World w2;
    CHECK(w2.DeserializeSceneJson(wj1, &err), "World JSON deserialize failed: " + err);
    const std::string wj2 = w2.SerializeSceneJson();
    CHECK(wj1 == wj2, "ScriptBehaviorComponent .scene.json round-trip mismatch (ENG-C-10)");

    std::cout << "[PASS] TestReflectedJsonSerializationAndUndoRedo (Reflected JSON + Undo/Redo + ENG-C-10 exact)\n";
    return true;
}

bool TestLiveSoCompileHotReloadAndStatePreservation() {
    const std::string workDir = "build/e7_test_plugin";
    const std::string srcPath = workDir + "/test_game.cpp";
    const std::string soPath = workDir + "/libtest_e7.so";

    // Version 1 C++ gameplay module: moves +X at 2 m/s, stateValue += 1.0*dt, stateTag = 101
    const std::string codeV1 = R"CPP(
#include "engine/script/gameplay_abi.h"
static void StepV1(const XTEngineScriptBehaviorView* v, void* ud) {
    const auto* api = static_cast<const XTEngineGameplayHostApi*>(ud);
    const float dt = 1.0f / 60.0f;
    *v->elapsedTime += dt;
    *v->tickCount += 1u;
    *v->stateTag = 101;
    *v->stateValue += 1.0f * dt;
    float p[3]{};
    if (api->getPosition(api->ctx, v->entityPacked, p)) {
        p[0] += 2.0f * dt;
        api->setPosition(api->ctx, v->entityPacked, p);
    }
}
static int32_t OnLoadV1(const XTEngineGameplayHostApi*, int32_t) { return 1; }
static void OnFixedV1(const XTEngineGameplayHostApi* api, float) {
    api->forEachScriptBehavior(api->ctx, &StepV1, const_cast<XTEngineGameplayHostApi*>(api));
}
static const XTEngineGameplayModuleVTable kVt = {
    XTENGINE_GAMEPLAY_ABI_VERSION, 1u, "TestGameE7", &OnLoadV1, nullptr, &OnFixedV1, nullptr
};
extern "C" XTENGINE_GAMEPLAY_API const XTEngineGameplayModuleVTable* XTEngine_GetGameplayModule(void) {
    return &kVt;
}
)CPP";

    // Version 2 C++ gameplay module: reverses -X at 2 m/s, stateValue += 10.0*dt, stateTag = 202,
    // and mutates LightComponent::intensity via reflection API!
    const std::string codeV2 = R"CPP(
#include "engine/script/gameplay_abi.h"
static void StepV2(const XTEngineScriptBehaviorView* v, void* ud) {
    const auto* api = static_cast<const XTEngineGameplayHostApi*>(ud);
    const float dt = 1.0f / 60.0f;
    *v->elapsedTime += dt;
    *v->tickCount += 1u;
    *v->stateTag = 202;
    *v->stateValue += 10.0f * dt;
    float p[3]{};
    if (api->getPosition(api->ctx, v->entityPacked, p)) {
        p[0] -= 2.0f * dt;
        api->setPosition(api->ctx, v->entityPacked, p);
    }
    api->setReflectedFloat(api->ctx, v->entityPacked, "LightComponent", "intensity", 33.5f);
}
static int32_t OnLoadV2(const XTEngineGameplayHostApi*, int32_t) { return 1; }
static void OnFixedV2(const XTEngineGameplayHostApi* api, float) {
    api->forEachScriptBehavior(api->ctx, &StepV2, const_cast<XTEngineGameplayHostApi*>(api));
}
static const XTEngineGameplayModuleVTable kVt = {
    XTENGINE_GAMEPLAY_ABI_VERSION, 2u, "TestGameE7", &OnLoadV2, nullptr, &OnFixedV2, nullptr
};
extern "C" XTENGINE_GAMEPLAY_API const XTEngineGameplayModuleVTable* XTEngine_GetGameplayModule(void) {
    return &kVt;
}
)CPP";

    CHECK(WriteTextFile(srcPath, codeV1), "Failed to write v1 plugin source");
    std::string cmd;
    CHECK(CompileSharedPlugin(srcPath, soPath, &cmd), "Failed to compile v1 .so: " + cmd);

    World world;
    const EntityId hero = world.CreateEntity("ScriptedBeacon");
    world.Emplace<TransformComponent>(hero).SetPosition({0.5f, 1.0f, 0.0f});
    world.Emplace<LightComponent>(hero).intensity = 5.0f;
    auto& sb0 = world.Emplace<ScriptBehaviorComponent>(hero);
    sb0.scriptClass = "TestMover";
    sb0.customData = "keep_me_across_reload";
    (void)world.UpdateTransformHierarchy();

    HotReloadManager mgr;
    mgr.SetShadowDirectory(workDir + "/shadow");
    mgr.SetPollInterval(0.05f);
    uint32_t restoreCount = 0u;
    mgr.SetWorldRestoredCallback([&](World&) { ++restoreCount; });

    CHECK(mgr.LoadModule(soPath, world), "Initial LoadModule(v1) failed");
    CHECK(mgr.GetStats(&world).moduleVersion == 1u, "Expected module v1 loaded");

    // Step 30 fixed frames (0.5 s) under v1
    for (int i = 0; i < 30; ++i) {
        mgr.FixedUpdate(world, 1.0f / 60.0f);
    }

    auto findHero = [&]() -> EntityId {
        EntityId out = kInvalidEntity;
        world.ForEach<TagComponent>([&](EntityId eid, const TagComponent& t) {
            if (t.name == "ScriptedBeacon") out = eid;
        });
        return out;
    };

    {
        const EntityId h = findHero();
        const auto* sb = world.TryGet<ScriptBehaviorComponent>(h);
        const auto* tr = world.TryGet<TransformComponent>(h);
        CHECK(sb && tr, "Hero missing components after v1 ticks");
        CHECK(sb->tickCount == 30u && sb->stateTag == 101, "v1 tickCount/stateTag mismatch");
        CHECK(std::fabs(sb->stateValue - 0.5f) < 1e-3f, "v1 stateValue mismatch");
        CHECK(std::fabs(tr->position.x - 1.5f) < 1e-3f, "v1 position.x mismatch");
    }

    // Recompile v2 IN PLACE while v1 is loaded, bump mtime, and trigger FileWatcher hot-reload!
    CHECK(WriteTextFile(srcPath, codeV2), "Failed to write v2 plugin source");
    CHECK(CompileSharedPlugin(srcPath, soPath, &cmd), "Failed to compile v2 .so: " + cmd);
    BumpFileMtimeForward(soPath, 2);

    CHECK(mgr.PollAndReload(0.1f, world), "FileWatcher hot-reload of v2 failed");
    const auto stV2 = mgr.GetStats(&world);
    CHECK(stV2.loaded && stV2.moduleVersion == 2u && stV2.reloadCount == 1u,
          "Hot-reload stats mismatch after v2 swap");
    CHECK(stV2.lastReloadMs < 1000.0f, "Hot-reload must complete in well under 1 second");
    CHECK(restoreCount == 1u, "WorldRestoredCallback must fire on transactional hot-reload");

    // Verify 100% world state preserved across the .so swap BEFORE any v2 ticks run!
    {
        const EntityId h = findHero();
        const auto* sb = world.TryGet<ScriptBehaviorComponent>(h);
        const auto* tr = world.TryGet<TransformComponent>(h);
        CHECK(sb && tr, "Hero missing after hot-reload snapshot restore");
        CHECK(sb->tickCount == 30u && std::fabs(sb->elapsedTime - 0.5f) < 1e-3f &&
                  std::fabs(sb->stateValue - 0.5f) < 1e-3f &&
                  sb->customData == "keep_me_across_reload" &&
                  std::fabs(tr->position.x - 1.5f) < 1e-3f,
              "World state was lost during .so hot-reload!");
    }

    // Step 30 more fixed frames (0.5 s) under v2
    for (int i = 0; i < 30; ++i) {
        mgr.FixedUpdate(world, 1.0f / 60.0f);
    }

    {
        const EntityId h = findHero();
        const auto* sb = world.TryGet<ScriptBehaviorComponent>(h);
        const auto* tr = world.TryGet<TransformComponent>(h);
        const auto* lt = world.TryGet<LightComponent>(h);
        CHECK(sb && tr && lt, "Hero missing components after v2 ticks");
        CHECK(sb->tickCount == 60u && sb->stateTag == 202, "v2 tickCount/stateTag mismatch");
        CHECK(std::fabs(sb->stateValue - 5.5f) < 1e-2f, "v2 accumulated stateValue mismatch");
        CHECK(std::fabs(tr->position.x - 0.5f) < 1e-2f, "v2 reversed position.x mismatch");
        CHECK(std::fabs(lt->intensity - 33.5f) < 1e-3f,
              "v2 reflected LightComponent::intensity mutation failed");
    }

    // --- Failure & Rollback Recovery Verification (T-10) ---
    // A. Corrupt/truncated .so binary -> rejected without crashing or losing live v2 module!
    CHECK(WriteTextFile(soPath, "CORRUPT_NOT_AN_ELF_SHARED_OBJECT_BYTES_1234567890_PADDING_EXTRA"),
          "Failed writing corrupt .so");
    CHECK(!mgr.ForceReload(world), "Corrupt .so must be rejected");
    CHECK(mgr.GetStats(&world).loaded && mgr.GetStats(&world).moduleVersion == 2u &&
              mgr.GetStats(&world).failedReloadCount == 1u,
          "Corrupt .so reload must keep v2 alive and record failure");
    for (int i = 0; i < 5; ++i) mgr.FixedUpdate(world, 1.0f / 60.0f);
    CHECK(world.TryGet<ScriptBehaviorComponent>(findHero())->tickCount == 65u,
          "Live v2 must continue ticking cleanly after corrupt .so rejection");

    // B. Wrong ABI version (999) -> rejected cleanly with live v2 intact!
    const std::string codeBadAbi = R"CPP(
#include "engine/script/gameplay_abi.h"
static const XTEngineGameplayModuleVTable kVt = {
    999u, 3u, "BadAbiMod", nullptr, nullptr, nullptr, nullptr
};
extern "C" XTENGINE_GAMEPLAY_API const XTEngineGameplayModuleVTable* XTEngine_GetGameplayModule(void) {
    return &kVt;
}
)CPP";
    CHECK(WriteTextFile(srcPath, codeBadAbi), "Failed writing bad-ABI source");
    CHECK(CompileSharedPlugin(srcPath, soPath), "Failed compiling bad-ABI .so");
    CHECK(!mgr.ForceReload(world), "ABI mismatch .so must be rejected");
    CHECK(mgr.GetStats(&world).moduleVersion == 2u && mgr.GetStats(&world).failedReloadCount == 2u &&
              mgr.GetStats(&world).lastError.find("ABI") != std::string::npos,
          "ABI mismatch must roll back and report ABI error");
    for (int i = 0; i < 5; ++i) mgr.FixedUpdate(world, 1.0f / 60.0f);
    CHECK(world.TryGet<ScriptBehaviorComponent>(findHero())->tickCount == 70u,
          "Live v2 must continue ticking cleanly after ABI mismatch rejection");

    // C. Runtime onLoad() failure -> transactional rollback restores previous shadow v2 + world snapshot!
    const std::string codeBadInit = R"CPP(
#include "engine/script/gameplay_abi.h"
static int32_t FailLoad(const XTEngineGameplayHostApi*, int32_t) { return 0; }
static const XTEngineGameplayModuleVTable kVt = {
    XTENGINE_GAMEPLAY_ABI_VERSION, 4u, "FailInitMod", &FailLoad, nullptr, nullptr, nullptr
};
extern "C" XTENGINE_GAMEPLAY_API const XTEngineGameplayModuleVTable* XTEngine_GetGameplayModule(void) {
    return &kVt;
}
)CPP";
    CHECK(WriteTextFile(srcPath, codeBadInit), "Failed writing fail-init source");
    CHECK(CompileSharedPlugin(srcPath, soPath), "Failed compiling fail-init .so");
    CHECK(!mgr.ForceReload(world), "Failing onLoad() .so must trigger transactional rollback");
    CHECK(mgr.GetStats(&world).loaded && mgr.GetStats(&world).moduleVersion == 2u &&
              mgr.GetStats(&world).failedReloadCount == 3u,
          "Transactional rollback must restore previous v2 module cleanly");
    for (int i = 0; i < 5; ++i) mgr.FixedUpdate(world, 1.0f / 60.0f);
    CHECK(world.TryGet<ScriptBehaviorComponent>(findHero())->tickCount == 75u,
          "Rolled-back v2 must continue ticking cleanly (tickCount==75)");

    mgr.UnloadModule(&world);
    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);

    std::cout << "[PASS] TestLiveSoCompileHotReloadAndStatePreservation (v1->v2 swap in "
              << stV2.lastReloadMs << "ms, ticks 30->60->75 preserved, 3/3 fault rollbacks OK)\n";
    return true;
}

bool TestShippedHarborGameplaySoIntegration() {
    const std::string soPath = "build/libharbor_gameplay.so";
    std::error_code ec;
    CHECK(std::filesystem::exists(soPath, ec),
          "Shipped build/libharbor_gameplay.so missing (build it via Makefile/CMake)");

    World world;
    const EntityId beacon = world.CreateEntity("PierBeacon_0");
    world.Emplace<TransformComponent>(beacon).SetPosition({0.0f, 1.05f, 0.0f});
    world.Emplace<MeshRendererComponent>(beacon);
    world.Emplace<LightComponent>(beacon).intensity = 10.0f;
    auto& bScr = world.Emplace<ScriptBehaviorComponent>(beacon);
    bScr.scriptClass = "HarborBeaconPulse";
    bScr.paramA = 2.2f;
    bScr.paramB = 0.14f;
    bScr.paramC = 0.0f;

    const EntityId orrery = world.CreateEntity("OrreryRoot");
    world.Emplace<TransformComponent>(orrery).SetPosition({0.0f, 2.55f, 0.0f});
    world.Emplace<AudioSourceComponent>(orrery).pitch = 1.0f;
    auto& oScr = world.Emplace<ScriptBehaviorComponent>(orrery);
    oScr.scriptClass = "OrreryHarmonicDriver";
    oScr.paramA = 1.6f;
    oScr.paramB = 0.22f;
    (void)world.UpdateTransformHierarchy();

    HotReloadManager mgr;
    CHECK(mgr.LoadModule(soPath, world), "Failed loading build/libharbor_gameplay.so");
    CHECK(mgr.GetStats(&world).moduleName == "HarborGameplay" &&
              mgr.GetStats(&world).activeScriptEntities == 2u,
          "Unexpected HarborGameplay stats");

    for (int i = 0; i < 30; ++i) mgr.FixedUpdate(world, 1.0f / 60.0f);

    const float pitchAfter30 = world.TryGet<AudioSourceComponent>(orrery)->pitch;
    const float beaconY = world.TryGet<TransformComponent>(beacon)->position.y;
    CHECK(std::fabs(pitchAfter30 - 1.0f) > 0.02f,
          "OrreryHarmonicDriver must modulate reflected AudioSourceComponent::pitch");
    CHECK(std::fabs(beaconY - 1.05f) > 0.04f,
          "HarborBeaconPulse must animate beacon local Y");

    // Hot-reload live HarborGameplay .so and verify continuous state accumulation
    CHECK(mgr.ForceReload(world), "ForceReload of libharbor_gameplay.so failed");
    for (int i = 0; i < 30; ++i) mgr.FixedUpdate(world, 1.0f / 60.0f);

    EntityId reloadedBeacon = kInvalidEntity;
    world.ForEach<TagComponent>([&](EntityId eid, const TagComponent& t) {
        if (t.name == "PierBeacon_0") reloadedBeacon = eid;
    });
    CHECK(reloadedBeacon.IsValid(), "PierBeacon_0 missing after reload");
    CHECK(world.TryGet<ScriptBehaviorComponent>(reloadedBeacon)->tickCount == 60u,
          "HarborGameplay tickCount must preserve continuity (30 -> 60)");

    const uint32_t modVer = mgr.GetStats().moduleVersion;
    mgr.UnloadModule(&world);
    std::cout << "[PASS] TestShippedHarborGameplaySoIntegration (HarborGameplay v" << modVer
              << ", reflected pitch=" << pitchAfter30 << ", beaconY=" << beaconY
              << ", continuous ticks=60)\n";
    return true;
}

}  // namespace

int main() {
    bool ok = true;
    ok &= TestComponentReflectionRegistryAndFieldMutation();
    ok &= TestReflectedJsonSerializationAndUndoRedo();
    ok &= TestLiveSoCompileHotReloadAndStatePreservation();
    ok &= TestShippedHarborGameplaySoIntegration();

    if (!ok) {
        std::cerr << "\n[E7 REFLECTION & HOT-RELOAD TEST SUITE FAILED]\n";
        return 1;
    }
    std::cout << "\nALL E7 COMPONENT REFLECTION & C++ .SO HOT-RELOAD TESTS PASSED!\n";
    return 0;
}
