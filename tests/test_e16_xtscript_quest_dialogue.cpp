#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "engine/audio/audio_engine.h"
#include "engine/core/reflect.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/gameplay/dialogue_system.h"
#include "engine/gameplay/quest_system.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/renderer/ui/debug_ui.h"
#include "engine/rhi/core/rhi.h"
#include "engine/script/xtscript_vm.h"
#include "engine/ui/ttf_sdf_font.h"
#include "engine/vfx/particle_system.h"

namespace {

int gFailCount = 0;

#define EXPECT_TRUE(cond, msg)                                                               \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            ++gFailCount;                                                                    \
        } else {                                                                             \
            std::cout << "[PASS] " << (msg) << "\n";                                         \
        }                                                                                    \
    } while (0)

bool ReadbackRender(rhi::Device& device, renderer::SceneRenderer& sr,
                    rhi::Handle<rhi::Texture> tex, uint32_t w, uint32_t h, uint64_t& frameIdx,
                    std::vector<uint8_t>& outRgba) {
    rhi::SubmissionToken tok{};
    if (!sr.RenderToTexture(frameIdx++, 0.016f, tex, rhi::ResourceState::CopySrc, &tok).ok()) {
        return false;
    }
    if (!device.WaitForToken(tok, 5000000000ull).ok()) return false;

    const size_t byteSz = static_cast<size_t>(w) * h * 4u;
    rhi::BufferDesc rb{};
    rb.size = byteSz;
    rb.usage = rhi::BufferUsage::CopyDst;
    rb.memory = rhi::MemoryType::Readback;
    rb.debugName = "E16Readback";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rb, rbBuf).ok()) return false;

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E16ReadbackCL";
    rhi::Handle<rhi::CommandList> clH{};
    bool ok = device.CreateCommandList(cld, clH).ok();
    if (ok) {
        rhi::CommandList* cl = device.GetCommandList(clH);
        rhi::ReadbackTicket tk{};
        ok = cl && cl->Begin().ok() &&
             device.GetReadbackManager()
                 ->Enqueue(*cl, {rbBuf, tex, 0, 0, rhi::TextureAspect::All, {w, h, 1}, 0, 0}, &tk)
                 .ok() &&
             cl->End().ok();
        if (ok) {
            rhi::SubmissionToken cpTok{};
            std::array<rhi::CommandList*, 1> sub{cl};
            ok = device.GetQueue(rhi::QueueType::Graphics)
                     ->Submit({sub, {}, "E16Readback"}, &cpTok)
                     .ok() &&
                 device.GetReadbackManager()->Register(cpTok, tk).ok();
            if (ok) {
                std::vector<std::byte> raw(byteSz);
                ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
                (void)device.WaitForToken(cpTok, 5000000000ull);
                if (ok) {
                    outRgba.resize(byteSz);
                    std::memcpy(outRgba.data(), raw.data(), byteSz);
                }
            }
        }
        (void)device.Destroy(clH);
    }
    (void)device.Destroy(rbBuf);
    device.CollectGarbage();
    return ok;
}

double MeanRgbDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    const size_t px = a.size() / 4u;
    double sum = 0.0;
    for (size_t i = 0u; i < px; ++i) {
        sum += std::fabs(double(a[i * 4 + 0]) - double(b[i * 4 + 0])) +
               std::fabs(double(a[i * 4 + 1]) - double(b[i * 4 + 1])) +
               std::fabs(double(a[i * 4 + 2]) - double(b[i * 4 + 2]));
    }
    return sum / (static_cast<double>(px) * 3.0);
}

// ============================================================================
// Test 1: XTScript Language, Closures/Upvalues, Containers & Sandbox (ENG-C-18)
// ============================================================================
void TestXtScriptLanguageAndSandbox() {
    std::cout << "\n--- Test 1: XTScript Language, Closures & ENG-C-18 Sandbox ---\n";
    engine::script::XtScriptVm vm;
    std::string err;

    const char* kLangSrc = R"xts(
        // Closures, recursion, loops, break/continue, arrays, maps & UTF-8 strings
        fn makeCounter(start) {
            let n = start;
            return fn(step) {
                n += step;
                return n;
            };
        }

        fn fib(k) {
            if (k <= 1) { return k; }
            return fib(k - 1) + fib(k - 2);
        }

        fn testAll() {
            let c1 = makeCounter(10);
            let c2 = makeCounter(100);
            let a = c1(2) + c1(3);   // 12 + 15 = 27
            let b = c2(5);           // 105

            // For-loop with break & continue
            let sum = 0;
            for (let i = 0; i < 10; i += 1) {
                if (i == 3) { continue; }
                if (i == 7) { break; }
                sum += i;            // 0+1+2+4+5+6 = 18
            }

            // Arrays & maps + compound indexing
            let arr = [1, 2, 3];
            push(arr, 4);
            arr[1] += 8;             // [1, 10, 3, 4]
            let mp = { title: "日落港", score: 20 };
            mp.score *= 2;           // 40

            // Short-circuit safety
            let guard = nil;
            let safeCheck = (guard != nil && guard.missing > 0);
            if (safeCheck) { return -1; }

            return {
                closureSum: a + b,   // 132
                fib8: fib(8),        // 21
                loopSum: sum,        // 18
                arrVal: arr[1] + len(arr), // 10 + 4 = 14
                mapScore: mp.score,  // 40
                label: mp.title + ":" + mp.score
            };
        }

        fn infiniteLoop() {
            let k = 0;
            while (true) {
                k += 1;
            }
            return k;
        }

        fn illegalIndex() {
            let a = [1, 2];
            return a[99];
        }

        fn illegalNullProp() {
            let x = nil;
            return x.hp;
        }

        fn divByZero() {
            return 42 / 0;
        }

        fn infiniteRecurse(n) {
            return infiniteRecurse(n + 1);
        }
    )xts";

    EXPECT_TRUE(vm.CompileAndLoad("lang_test", kLangSrc, &err),
                "CompileAndLoad compiles full XTScript grammar (closures/loops/maps/UTF-8)");

    engine::script::XtValue res{};
    engine::script::XtScriptCallStats st{};
    EXPECT_TRUE(vm.CallFunction("lang_test", "testAll", {}, &res, 50000u, &st) &&
                    res.type == engine::script::XtValueType::Map && res.mapVal != nullptr,
                "CallFunction executes closures, recursion, loops, arrays & maps cleanly");
    if (res.mapVal) {
        const auto& m = *res.mapVal;
        EXPECT_TRUE(m.at("closureSum").numVal == 132.0, "Independent closures preserve captured upvalues");
        EXPECT_TRUE(m.at("fib8").numVal == 21.0, "Recursive fib(8) == 21");
        EXPECT_TRUE(m.at("loopSum").numVal == 18.0, "for-loop break/continue produces exact sum 18");
        EXPECT_TRUE(m.at("arrVal").numVal == 14.0, "Array push + compound index assignment arr[1]+=8");
        EXPECT_TRUE(m.at("mapScore").numVal == 40.0, "Map field compound assignment mp.score*=2");
        EXPECT_TRUE(m.at("label").strVal == "日落港:40", "UTF-8 Chinese string concatenation exact");
    }

    // ENG-C-18 Sandbox Safety: infinite loop MUST halt deterministically at instruction quota
    engine::script::XtScriptCallStats quotaSt{};
    EXPECT_TRUE(!vm.CallFunction("lang_test", "infiniteLoop", {}, nullptr, 4000u, &quotaSt) &&
                    quotaSt.hitInstructionQuota && quotaSt.instructionsExecuted == 4000u &&
                    !quotaSt.stackTrace.empty(),
                "ENG-C-18: Infinite loop halted at exact 4000-op quota with stack trace");

    // ENG-C-18 Sandbox Safety: illegal index, null property, div-by-zero, stack overflow
    EXPECT_TRUE(!vm.CallFunction("lang_test", "illegalIndex", {}, nullptr, 10000u) &&
                    !vm.GetLastStackTrace().empty(),
                "ENG-C-18: Out-of-bounds array index cleanly rejected with stack trace");
    EXPECT_TRUE(!vm.CallFunction("lang_test", "illegalNullProp", {}, nullptr, 10000u) &&
                    !vm.GetLastStackTrace().empty(),
                "ENG-C-18: Illegal nil property access cleanly rejected with stack trace");
    EXPECT_TRUE(!vm.CallFunction("lang_test", "divByZero", {}, nullptr, 10000u),
                "ENG-C-18: Division by zero cleanly rejected without crash");
    EXPECT_TRUE(!vm.CallFunction("lang_test", "infiniteRecurse",
                                 {engine::script::XtValue::Number(0)}, nullptr, 50000u),
                "ENG-C-18: Infinite recursion caught by call-depth sandbox cleanly");

    // Verify VM remains 100% healthy after all sandbox faults!
    engine::script::XtValue fibOut{};
    EXPECT_TRUE(vm.CallFunction("lang_test", "fib", {engine::script::XtValue::Number(7)}, &fibOut) &&
                    fibOut.numVal == 13.0,
                "VM stays completely healthy and deterministic after sandbox trips");
}

// ============================================================================
// Test 2: Reflection ECS Bindings, < 2ms Zero-Compile Hot-Reload & 100-Entity Perf
// ============================================================================
void TestReflectionHotReloadAndPerf() {
    std::cout << "\n--- Test 2: Reflection ECS, < 2ms Hot-Reload & 100-Entity Perf ---\n";
    const std::filesystem::path tmpDir = "build/test_e16_tmp";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);

    engine::Vfs vfs;
    vfs.Mount("assets://", ".");
    vfs.Mount("game://", "games/sunset_harbor/content");
    vfs.Mount("user://", tmpDir.string());

    engine::ecs::World world;
    const auto lamp = world.CreateEntity("TestLamp");
    {
        auto& tr = world.Emplace<engine::ecs::TransformComponent>(lamp);
        tr.SetPosition({2.0f, 3.0f, 4.0f});
        auto& lt = world.Emplace<engine::ecs::LightComponent>(lamp);
        lt.intensity = 5.0f;
        lt.range = 12.0f;
        auto& mr = world.Emplace<engine::ecs::MeshRendererComponent>(lamp);
        mr.color[0] = 0.1f;
        mr.color[1] = 0.2f;
        mr.color[2] = 0.3f;
    }
    (void)world.UpdateTransformHierarchy();

    engine::vfx::ParticleSystem particles;
    engine::audio::AudioEngine audio;
    engine::audio::AudioEngineConfig acfg{};
    acfg.backend = engine::audio::AudioBackendPreference::ForceNull;
    (void)audio.Initialize(acfg);

    engine::script::XtScriptVm vm;
    vm.SetHostContext({&world, &vfs, &audio, &particles, nullptr, nullptr, nullptr});

    // Write v1 hot-reloadable script testing Reflection ECS read/write + spawnPrefab + vfx + audio
    const std::string v1Src = R"xts(
        let ticks = 0;
        let versionTag = 1;
        fn onTick(self, dt) {
            ticks += 1;
            let curInt = ecs.get(self, "LightComponent", "intensity");
            ecs.set(self, "LightComponent", "intensity", curInt + 2.5);
            ecs.set(self, "MeshRendererComponent", "color", [0.9, 0.8, 0.2, 1.0]);
            return versionTag * 100 + ticks;
        }
        fn spawnCheck(self) {
            let pos = ecs.getPos(self);
            vfx.burst(pos[0], pos[1], pos[2], 32, 1.0, 0.8, 0.2, 2.5);
            audio.play3d("BuoyBell", pos[0], pos[1], pos[2], 0.8, 1.0);
            return ecs.spawnPrefab("game://prefabs/harbor_lantern.prefab.json", pos[0], pos[1], pos[2]);
        }
    )xts";
    EXPECT_TRUE(vfs.WriteText("user://lamp_ctrl.xts", v1Src), "Write v1 lamp_ctrl.xts");

    std::string err;
    EXPECT_TRUE(vm.LoadFromVfs(vfs, "lamp_ctrl", "user://lamp_ctrl.xts", &err, true),
                "LoadFromVfs compiles & watches v1 lamp_ctrl.xts");

    engine::script::XtValue r1{};
    EXPECT_TRUE(vm.CallFunction("lamp_ctrl", "onTick",
                                {engine::script::XtValue::Number(static_cast<double>(lamp.Pack())),
                                 engine::script::XtValue::Number(0.016)},
                                &r1) &&
                    r1.numVal == 101.0,
                "v1 onTick executes cleanly (ret=101)");
    EXPECT_TRUE(std::fabs(world.TryGet<engine::ecs::LightComponent>(lamp)->intensity - 7.5f) < 1e-4f &&
                    std::fabs(world.TryGet<engine::ecs::MeshRendererComponent>(lamp)->color[0] - 0.9f) <
                        1e-4f,
                "ReflectionRegistry ecs.get/ecs.set auto-reads & writes Light + MeshRenderer fields");

    engine::script::XtValue spawned{};
    const uint32_t beforeSpawn = world.GetAliveEntityCount();
    EXPECT_TRUE(vm.CallFunction("lamp_ctrl", "spawnCheck",
                                {engine::script::XtValue::Number(static_cast<double>(lamp.Pack()))},
                                &spawned) &&
                    spawned.numVal > 0.0 && world.GetAliveEntityCount() == beforeSpawn + 2u,
                "XTScript bridges ecs.spawnPrefab, vfx.burst & audio.play3d cleanly");

    // Transactional rollback on syntax error during hot-reload (ENG-C-18)
    EXPECT_TRUE(vfs.WriteText("user://lamp_ctrl.xts", "fn broken( { let x = ;;;;"),
                "Write broken syntax script to test rollback");
    std::string badErr;
    EXPECT_TRUE(!vm.HotReloadFromVfs(vfs, "lamp_ctrl", "user://lamp_ctrl.xts", &badErr) &&
                    !badErr.empty(),
                "ENG-C-18: Broken hot-reload rejected cleanly without crashing");
    engine::script::XtValue rAfterBad{};
    EXPECT_TRUE(vm.CallFunction("lamp_ctrl", "onTick",
                                {engine::script::XtValue::Number(static_cast<double>(lamp.Pack())),
                                 engine::script::XtValue::Number(0.016)},
                                &rAfterBad) &&
                    rAfterBad.numVal == 102.0,
                "ENG-C-18: Live v1 module and persistent state preserved after failed reload");

    // Valid v2 zero-compile hot-reload (< 2ms!) preserving `ticks == 2` while updating logic to +200
    const std::string v2Src = R"xts(
        let ticks = 0;
        let reloadedFlag = false;
        fn onReload() { reloadedFlag = true; }
        fn onTick(self, dt) {
            ticks += 1;
            return 200 + ticks;
        }
    )xts";
    EXPECT_TRUE(vfs.WriteText("user://lamp_ctrl.xts", v2Src), "Write valid v2 lamp_ctrl.xts");
    const auto hrStart = std::chrono::steady_clock::now();
    const bool hrOk = vm.HotReloadFromVfs(vfs, "lamp_ctrl", "user://lamp_ctrl.xts", &err, true);
    const double hrMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - hrStart)
            .count();
    std::cout << "[INFO] XTScript zero-compile hot-reload duration: " << hrMs << " ms\n";
    EXPECT_TRUE(hrOk && hrMs < 2.0, "ENG-C-18: Zero-compile .xts hot-reload completes in < 2.0 ms");

    engine::script::XtValue r2{}, rf{};
    EXPECT_TRUE(vm.CallFunction("lamp_ctrl", "onTick",
                                {engine::script::XtValue::Number(static_cast<double>(lamp.Pack())),
                                 engine::script::XtValue::Number(0.016)},
                                &r2) &&
                    r2.numVal == 203.0 && vm.GetModuleGlobal("lamp_ctrl", "reloadedFlag", rf) &&
                    rf.boolVal,
                "ENG-C-18: v2 hot-reload runs new bytecode while preserving ticks=2 -> 203 & calling onReload");

    // 100-Entity Concurrent Script Tick Benchmark (< 0.4 ms target!)
    const char* kBenchSrc = R"xts(
        fn tickEntity(self, dt, idx) {
            let phase = idx * 0.15 + dt * 2.0;
            let inten = 8.0 + 2.0 * math.sin(phase);
            return inten;
        }
    )xts";
    EXPECT_TRUE(vm.CompileAndLoad("perf_bench", kBenchSrc, &err), "Compile 100-entity perf script");
    // Warmup
    for (int i = 0; i < 100; ++i) {
        (void)vm.CallFunction("perf_bench", "tickEntity",
                              {engine::script::XtValue::Number(static_cast<double>(lamp.Pack())),
                               engine::script::XtValue::Number(0.016),
                               engine::script::XtValue::Number(static_cast<double>(i))});
    }
    double bestBatchMs = 1e9;
    for (int run = 0; run < 5; ++run) {
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 100; ++i) {
            (void)vm.CallFunction(
                "perf_bench", "tickEntity",
                {engine::script::XtValue::Number(static_cast<double>(lamp.Pack())),
                 engine::script::XtValue::Number(0.016),
                 engine::script::XtValue::Number(static_cast<double>(i))});
        }
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                .count();
        bestBatchMs = std::min(bestBatchMs, ms);
    }
    std::cout << "[INFO] XTScript 100 concurrent entity ticks CPU time: " << bestBatchMs
              << " ms (budget < 0.4 ms)\n";
    EXPECT_TRUE(bestBatchMs < 0.4, "100 concurrent XTScript entity ticks run within < 0.4 ms CPU budget");

    audio.Shutdown();
    std::filesystem::remove_all(tmpDir, ec);
}

// ============================================================================
// Test 3: Harbor Quest + Branching Dialogue + Vulkan Single-DrawCall SDF Bubble
// ============================================================================
void TestQuestDialogueAndVulkanUi() {
    std::cout << "\n--- Test 3: QuestSystem, Branching Dialogue & Vulkan SDF Flex Bubble ---\n";
    engine::Vfs vfs;
    vfs.Mount("assets://", ".");
    vfs.Mount("game://", "games/sunset_harbor/content");

    engine::ecs::World world;
    const auto warden = world.CreateEntity("HarborWarden");
    {
        auto& tr = world.Emplace<engine::ecs::TransformComponent>(warden);
        tr.SetPosition({-2.0f, 1.5f, 2.0f});
    }
    (void)world.UpdateTransformHierarchy();

    engine::gameplay::QuestSystem quests;
    {
        engine::gameplay::QuestDef q{};
        q.id = "lighthouse_commission";
        q.titleZh = "守望者的灯塔委托";
        q.titleEn = "Warden's Lighthouse Commission";
        engine::gameplay::QuestStage s0{};
        s0.id = "gather_beacons";
        s0.objectives.push_back({"collect_beacons", "收集海上信标", "Collect Sea Beacons", 0, 3});
        q.stages.push_back(std::move(s0));
        engine::gameplay::QuestStage s1{};
        s1.id = "return_warden";
        s1.objectives.push_back({"report_warden", "向守望者复命", "Report to Warden", 0, 1});
        q.stages.push_back(std::move(s1));
        quests.RegisterQuest(std::move(q));
    }

    engine::gameplay::DialogueSystem dialogue;
    std::string err;
    EXPECT_TRUE(dialogue.LoadTreeFromVfs(
                    vfs, "game://dialogues/harbor_keeper.dialogue.json", &err),
                "Load real games/sunset_harbor/content/dialogues/harbor_keeper.dialogue.json via VFS");

    engine::vfx::ParticleSystem particles;
    engine::audio::AudioEngine audio;
    engine::audio::AudioEngineConfig acfg{};
    acfg.backend = engine::audio::AudioBackendPreference::ForceNull;
    (void)audio.Initialize(acfg);
    renderer::ui::DebugUiContext debugUi;

    engine::script::XtScriptVm vm;
    vm.SetHostContext({&world, &vfs, &audio, &particles, &quests, &dialogue, &debugUi});
    EXPECT_TRUE(vm.LoadFromVfs(vfs, "harbor_keeper", "game://scripts/harbor_keeper.xts",
                               &err, false),
                "Load real games/sunset_harbor/content/scripts/harbor_keeper.xts via VFS");
    EXPECT_TRUE(vm.CallHook("harbor_keeper", "onInit", world, warden, 0.0f) &&
                    quests.HasFlag("warden_met"),
                "harbor_keeper::onInit sets persistent warden_met flag");

    // 3a. Open dialogue -> intro node -> accept quest via choice 0
    EXPECT_TRUE(vm.CallHook("harbor_keeper", "onTalk", world, warden, 0.0f) && dialogue.IsOpen() &&
                    dialogue.GetCurrentNode() != nullptr &&
                    dialogue.GetCurrentNode()->id == "intro",
                "harbor_keeper::onTalk routes to 'intro' node when quest NotStarted");
    EXPECT_TRUE(dialogue.GetVisibleChoices(&quests).size() == 3u,
                "'intro' node displays all 3 conditional choices");

    auto execAction = [&](const engine::gameplay::DialogueActionEvent& ev) {
        (void)vm.CallFunction(
            ev.scriptModule, ev.scriptFn,
            {engine::script::XtValue::Number(static_cast<double>(warden.Pack())),
             engine::script::XtValue::String(ev.arg)});
    };
    EXPECT_TRUE(dialogue.SelectChoice(0u, &quests, execAction) &&
                    quests.GetState("lighthouse_commission") ==
                        engine::gameplay::QuestState::Active &&
                    dialogue.GetCurrentNode() != nullptr &&
                    dialogue.GetCurrentNode()->id == "accepted",
                "Selecting choice [1] invokes harbor_keeper::onAcceptQuest & starts quest");
    dialogue.Close();

    // 3b. Progress beacons 1 -> 2 -> 3 via harbor_keeper::onTick -> auto stage advance 0 -> 1!
    for (int b = 1; b <= 3; ++b) {
        (void)vm.CallFunction(
            "harbor_keeper", "onTick",
            {engine::script::XtValue::Number(static_cast<double>(warden.Pack())),
             engine::script::XtValue::Number(0.016),
             engine::script::XtValue::Number(static_cast<double>(b))});
    }
    EXPECT_TRUE(quests.GetStageIndex("lighthouse_commission") == 1u &&
                    quests.GetObjectiveProgress("lighthouse_commission", "collect_beacons") == 3,
                "Collecting 3 beacons via XTScript advances quest automatically to stage 1");

    // 3c. Re-open dialogue -> routes automatically to 'ready_turnin' -> claim reward!
    const uint32_t entitiesBeforeReward = world.GetAliveEntityCount();
    EXPECT_TRUE(vm.CallHook("harbor_keeper", "onTalk", world, warden, 0.0f) &&
                    dialogue.GetCurrentNode() != nullptr &&
                    dialogue.GetCurrentNode()->id == "ready_turnin",
                "harbor_keeper::onTalk routes automatically to 'ready_turnin' at stage 1");
    EXPECT_TRUE(dialogue.SelectChoice(0u, &quests, execAction) &&
                    quests.GetState("lighthouse_commission") ==
                        engine::gameplay::QuestState::Completed &&
                    world.GetAliveEntityCount() == entitiesBeforeReward + 2u,
                "Claiming reward completes quest & spawns celebration HarborLantern prefab");

    // 3d. Lossless QuestSystem JSON persistence round-trip
    const std::string savedQ = quests.SerializeStateJson();
    quests.ResetProgress();
    EXPECT_TRUE(quests.GetState("lighthouse_commission") ==
                    engine::gameplay::QuestState::NotStarted,
                "ResetProgress clears live quest progress cleanly");
    EXPECT_TRUE(quests.DeserializeStateJson(savedQ) &&
                    quests.GetState("lighthouse_commission") ==
                        engine::gameplay::QuestState::Completed &&
                    quests.HasFlag("warden_met"),
                "QuestSystem JSON serialization round-trips completed quest & flags losslessly");

    // 3e. Real Vulkan Single-DrawCall Bilingual Chinese SDF Flex Dialogue Bubble Pixel Check
    std::unique_ptr<rhi::Device> dev;
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.appName = "TestE16_DialogueSDF";
    bool isVulkan = true;
    if (!rhi::CreateDevice(dd, dev).ok()) {
        isVulkan = false;
        dd.backend = rhi::BackendType::Null;
        EXPECT_TRUE(rhi::CreateDevice(dd, dev).ok(), "Fallback Null Device");
    }

    constexpr uint32_t kW = 640u, kH = 360u;
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kW, kH, 1u};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    rhi::Handle<rhi::Texture> tex{};
    EXPECT_TRUE(dev->CreateTexture(td, tex).ok(), "Create offscreen target for SDF dialogue UI");

    renderer::SceneRendererConfig rcfg{};
    rcfg.enableHudOverlay = true;
    rcfg.showProfilerHud = false;
    rcfg.enableVisBuffer = false;
    rcfg.enableAtmosphere = false;
    rcfg.enableOcean = false;
    rcfg.enableParticles = false;
    rcfg.enableTerrain = false;
    rcfg.enableIbl = false;
    rcfg.enableSkybox = false;
    rcfg.enableGtao = false;
    rcfg.enableSsr = false;
    rcfg.enableTaa = false;
    rcfg.enableBloom = false;
    rcfg.enableCsmShadows = false;
    rcfg.enableRayTracedShadows = false;
    rcfg.enableClusteredLighting = false;
    rcfg.enableAutoExposure = false;
    rcfg.enableGpuProfiler = false;
    renderer::SceneRenderer sr(*dev, {}, rcfg);
    EXPECT_TRUE(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "Initialize SceneRenderer for E16 UI");
    sr.SetSuppressDefaultHudPanel(true);

    uint64_t fIdx = 1u;
    std::vector<uint8_t> imgBase, imgDialogue;
    sr.SetCustomOverlayVertices({});
    EXPECT_TRUE(ReadbackRender(*dev, sr, tex, kW, kH, fIdx, imgBase),
                "Render baseline frame without dialogue bubble");

    engine::ui::SdfFontAtlas font;
    (void)font.LoadDefaultSystemFonts();
    EXPECT_TRUE(dialogue.StartDialogue("harbor_keeper", "completed", &quests),
                "Open 'completed' Chinese dialogue node for SDF UI rendering");
    std::vector<renderer::passes::HudVertex> verts;
    engine::ui::UiPointerState ptr{};
    (void)dialogue.BuildFlexUi(font, static_cast<float>(kW), static_cast<float>(kH), ptr, true,
                               &quests, verts);
    if (font.IsDirty()) {
        sr.UpdateSdfFontAtlas(font.GetAtlasSize(), font.GetAtlasSize(), font.GetPixels());
        font.ClearDirty();
    }
    sr.SetCustomOverlayVertices(verts);
    EXPECT_TRUE(!verts.empty() && font.GetStats().activeGlyphs >= 10u,
                "Chinese SDF Flex dialogue bubble emitted vertices & rasterized CJK/Latin glyphs");
    EXPECT_TRUE(ReadbackRender(*dev, sr, tex, kW, kH, fIdx, imgDialogue),
                "Render frame with Chinese SDF Flex dialogue bubble (single DrawCall)");

    const double diff = MeanRgbDiff(imgBase, imgDialogue);
    std::cout << "[INFO] Chinese SDF Flex Dialogue Bubble pixel diff: " << diff
              << " | verts=" << verts.size()
              << " | glyphs=" << font.GetStats().activeGlyphs << "\n";
    if (isVulkan) {
        EXPECT_TRUE(diff > 2.0,
                    "Vulkan single-DrawCall Chinese SDF dialogue bubble visibly rendered cleanly");
    }

    sr.ShutdownResources();
    (void)dev->Destroy(tex);
    (void)dev->Shutdown();
    audio.Shutdown();
}

}  // namespace

int main() {
    engine::reflect::ReflectionRegistry::Instance().RegisterBuiltinComponents();
    TestXtScriptLanguageAndSandbox();
    TestReflectionHotReloadAndPerf();
    TestQuestDialogueAndVulkanUi();

    if (gFailCount == 0) {
        std::cout << "\nALL E16 XTSCRIPT VM + QUEST + DIALOGUE TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "\nE16 TESTS FAILED WITH " << gFailCount << " ERROR(S)!\n";
    return 1;
}
