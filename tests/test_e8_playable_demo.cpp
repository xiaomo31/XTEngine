#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "engine/animation/animation_system.h"
#include "engine/assets/asset_manager.h"
#include "engine/audio/audio_engine.h"
#include "engine/core/event_bus.h"
#include "engine/core/fixed_clock.h"
#include "engine/core/job_system.h"
#include "engine/core/math.h"
#include "engine/core/reflect.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/editor/editor_context.h"
#include "engine/physics/physics_world.h"
#include "engine/script/hot_reload_manager.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

using namespace engine;
using namespace engine::ecs;
using namespace engine::physics;
using namespace engine::animation;
using namespace engine::audio;
using namespace engine::script;
using namespace engine::editor;
using namespace engine::assets;

#define CHECK(cond, msg)                                                                     \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << " — " << (msg) << "\n"; \
            return false;                                                                    \
        }                                                                                    \
    } while (false)

namespace {

struct HarborHandles {
    EntityId atmosphere = kInvalidEntity;
    EntityId ocean = kInvalidEntity;
    EntityId orrery = kInvalidEntity;
    EntityId player = kInvalidEntity;
    EntityId boat = kInvalidEntity;
    EntityId beacons[5] = {kInvalidEntity, kInvalidEntity, kInvalidEntity, kInvalidEntity,
                           kInvalidEntity};
};

HarborHandles BuildPlayableHarborWorld(World& world, bool includeStreamedGltf) {
    world.Clear();
    HarborHandles h{};

    h.atmosphere = world.CreateEntity("SkyAtmosphere");
    auto& at = world.Emplace<AtmosphereComponent>(h.atmosphere);
    at.enabled = true;
    at.cloudsEnabled = true;
    at.sunAzimuthDeg = 180.0f;
    at.sunElevationDeg = 7.5f;
    at.cloudCoverage = 0.56f;
    at.cloudDensity = 1.25f;
    at.dirty = true;

    h.ocean = world.CreateEntity("PacificOcean");
    world.Emplace<TransformComponent>(h.ocean).SetPosition({0.0f, -0.35f, 0.0f});
    auto& oc = world.Emplace<OceanComponent>(h.ocean);
    oc.enabled = true;
    oc.waterLevel = -0.35f;
    oc.windSpeed = 14.5f;
    oc.choppiness = 1.35f;
    oc.waveAmplitude = 1.15f;
    oc.dirty = true;
    auto& ocAud = world.Emplace<AudioSourceComponent>(h.ocean);
    ocAud.clipName = "OceanSurf";
    ocAud.bus = static_cast<uint8_t>(AudioBus::Ambient);
    ocAud.volume = 0.62f;
    ocAud.spatialize = false;

    // Harbor Deck + Jetty + 3-Step Staircase
    const EntityId deck = world.CreateEntity("HarborDeck");
    world.Emplace<TransformComponent>(deck).SetPosition({0.0f, 0.35f, 0.0f});
    world.TryGet<TransformComponent>(deck)->SetUniformScale(5.2f);
    world.Emplace<MeshRendererComponent>(deck).meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
    auto& dCol = world.Emplace<ColliderComponent>(deck);
    dCol.shape = ColliderShape::Box;
    dCol.halfExtents = {0.70f, 0.08f, 0.70f};

    for (int j = 0; j < 2; ++j) {
        const EntityId jetty = world.CreateEntity("OceanJetty_" + std::to_string(j));
        auto& jTr = world.Emplace<TransformComponent>(jetty);
        jTr.SetPosition({0.0f, 0.56f, 4.85f + static_cast<float>(j) * 2.85f});
        jTr.SetUniformScale(2.25f);
        world.Emplace<MeshRendererComponent>(jetty).meshId =
            static_cast<uint32_t>(PrimitiveMesh::Plane);
        auto& jCol = world.Emplace<ColliderComponent>(jetty);
        jCol.shape = ColliderShape::Box;
        jCol.halfExtents = {0.70f, 0.08f, 0.70f};
    }

    for (int s = 0; s < 3; ++s) {
        const EntityId step = world.CreateEntity("DeckStep_" + std::to_string(s));
        auto& sTr = world.Emplace<TransformComponent>(step);
        sTr.SetPosition({2.35f, 0.88f + static_cast<float>(s) * 0.22f,
                         1.55f - static_cast<float>(s) * 1.05f});
        sTr.SetUniformScale(1.25f);
        world.Emplace<MeshRendererComponent>(step).meshId =
            static_cast<uint32_t>(PrimitiveMesh::Plane);
        auto& sCol = world.Emplace<ColliderComponent>(step);
        sCol.shape = ColliderShape::Box;
        sCol.halfExtents = {0.70f, 0.08f, 0.70f};
    }

    // 4 Scripted Harbor Pier Beacons
    const float corners[4][2] = {{-3.15f, -3.15f}, {3.15f, -3.15f}, {3.15f, 3.15f}, {-3.15f, 3.15f}};
    for (int i = 0; i < 4; ++i) {
        const EntityId b = world.CreateEntity("PierBeacon_" + std::to_string(i));
        auto& tr = world.Emplace<TransformComponent>(b);
        tr.SetPosition({corners[i][0], 1.05f, corners[i][1]});
        tr.SetUniformScale(0.32f);
        world.Emplace<MeshRendererComponent>(b).meshId =
            static_cast<uint32_t>(PrimitiveMesh::Sphere);
        auto& lt = world.Emplace<LightComponent>(b);
        lt.intensity = 15.0f;
        lt.range = 14.0f;
        auto& sb = world.Emplace<ScriptBehaviorComponent>(b);
        sb.scriptClass = "HarborBeaconPulse";
        sb.paramA = 2.2f;
        sb.paramB = 0.14f;
        sb.paramC = static_cast<float>(i) * 1.57f;
    }

    // Orrery Root with Harmonic Script + 3D Audio
    h.orrery = world.CreateEntity("OrreryRoot");
    world.Emplace<TransformComponent>(h.orrery).SetPosition({0.0f, 2.55f, 0.0f});
    world.Emplace<MeshRendererComponent>(h.orrery).meshId =
        static_cast<uint32_t>(PrimitiveMesh::Sphere);
    auto& orAud = world.Emplace<AudioSourceComponent>(h.orrery);
    orAud.clipName = "OrreryHum";
    orAud.bus = static_cast<uint8_t>(AudioBus::Ambient);
    orAud.volume = 0.55f;
    auto& orScr = world.Emplace<ScriptBehaviorComponent>(h.orrery);
    orScr.scriptClass = "OrreryHarmonicDriver";
    orScr.paramA = 1.6f;
    orScr.paramB = 0.22f;

    // Optional E2 Async Streamed glTF Showcase Exhibits
    if (includeStreamedGltf) {
        const char* models[3] = {
            "assets://assets/models/animated_robot_showcase.glb",
            "assets://assets/models/pbr_showcase.glb",
            "assets://assets/models/gi_clearcoat_glass_showcase.glb",
        };
        const float xs[3] = {0.0f, -2.35f, 2.35f};
        const float zs[3] = {2.35f, 0.0f, 0.0f};
        for (int i = 0; i < 3; ++i) {
            const EntityId g = world.CreateEntity("StreamedGltf_" + std::to_string(i));
            auto& tr = world.Emplace<TransformComponent>(g);
            tr.SetPosition({xs[i], 1.20f, zs[i]});
            tr.SetUniformScale(0.84f);
            auto& mr = world.Emplace<MeshRendererComponent>(g);
            mr.meshAssetPath = models[i];
            mr.placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
            mr.materialSlot = static_cast<uint32_t>(i + 1);
        }
    }

    // Articulated 15-Bone KCC Player Character with FSM + 2-Bone Foot IK + LookAt IK
    h.player = world.CreateEntity("PlayerCharacter");
    world.Emplace<TransformComponent>(h.player).SetPosition({0.0f, 1.56f, 5.25f});
    auto& kcc = world.Emplace<CharacterControllerComponent>(h.player);
    kcc.radius = 0.34f;
    kcc.halfHeight = 0.44f;
    kcc.stepHeight = 0.38f;
    kcc.moveSpeed = 4.8f;
    auto& anim = world.Emplace<AnimatorComponent>(h.player);
    anim.enabled = true;
    anim.driveFromKcc = true;
    anim.enableFootIk = true;
    anim.enableLookAtIk = true;
    anim.lookAtTarget = {0.0f, 3.0f, 12.0f};

    const char* limbBones[6] = {"Chest", "Head", "FootL", "FootR", "ForeArmL", "ForeArmR"};
    for (int i = 0; i < 6; ++i) {
        const EntityId limb = world.CreateEntity(std::string("PlayerLimb_") + limbBones[i]);
        world.Emplace<TransformComponent>(limb).SetUniformScale(0.28f);
        world.Emplace<MeshRendererComponent>(limb).meshId =
            static_cast<uint32_t>(PrimitiveMesh::Cube);
        world.Emplace<BoneAttachmentComponent>(limb).boneName = limbBones[i];
        world.SetParent(limb, h.player);
    }

    // 6-Point Archimedes Buoyancy Sailboat + 3D BuoyBell + Sail Children
    h.boat = world.CreateEntity("BuoyantBoat");
    world.Emplace<TransformComponent>(h.boat).SetPosition({3.65f, -0.22f, 6.75f});
    world.Emplace<MeshRendererComponent>(h.boat).meshId =
        static_cast<uint32_t>(PrimitiveMesh::Cube);
    auto& rb = world.Emplace<RigidBodyComponent>(h.boat);
    rb.motionType = BodyMotionType::Dynamic;
    rb.mass = 760.0f;
    rb.allowSleep = false;
    auto& col = world.Emplace<ColliderComponent>(h.boat);
    col.shape = ColliderShape::Box;
    col.halfExtents = {0.85f, 0.28f, 1.75f};
    auto& bu = world.Emplace<BuoyancyComponent>(h.boat);
    bu.waterDensity = 1025.0f;
    bu.volumeScale = 1.18f;
    bu.pointCount = 6u;
    bu.points[0] = {{-0.72f, -0.22f, -1.35f}, 0.44f};
    bu.points[1] = {{0.72f, -0.22f, -1.35f}, 0.44f};
    bu.points[2] = {{-0.78f, -0.24f, 0.0f}, 0.46f};
    bu.points[3] = {{0.78f, -0.24f, 0.0f}, 0.46f};
    bu.points[4] = {{-0.62f, -0.22f, 1.35f}, 0.44f};
    bu.points[5] = {{0.62f, -0.22f, 1.35f}, 0.44f};
    auto& bAud = world.Emplace<AudioSourceComponent>(h.boat);
    bAud.clipName = "BuoyBell";
    bAud.bus = static_cast<uint8_t>(AudioBus::Sfx);
    bAud.volume = 0.85f;
    bAud.spatialize = true;

    const EntityId sail = world.CreateEntity("BoatSail_Lower");
    auto& slTr = world.Emplace<TransformComponent>(sail);
    slTr.SetPosition({0.0f, 1.35f, 0.45f});
    slTr.SetRotation(Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, 1.48f));
    slTr.SetUniformScale(1.35f);
    auto& slMr = world.Emplace<MeshRendererComponent>(sail);
    slMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
    slMr.color[0] = 0.98f;
    slMr.color[1] = 0.94f;
    slMr.color[2] = 0.86f;
    world.SetParent(sail, h.boat);

    // 5 Collectible Sea-Beacons driven by HarborGameplay .so
    const float bPos[5][4] = {
        {2.35f, 2.15f, -0.55f, 1.00f},
        {0.0f, 1.55f, 7.60f, 1.12f},
        {3.65f, 0.72f, 11.40f, 1.26f},
        {-6.80f, 0.72f, 11.50f, 1.41f},
        {-9.50f, 0.72f, 1.80f, 1.50f},
    };
    for (int i = 0; i < 5; ++i) {
        const EntityId cb = world.CreateEntity("SeaBeacon_" + std::to_string(i));
        h.beacons[i] = cb;
        auto& tr = world.Emplace<TransformComponent>(cb);
        tr.SetPosition({bPos[i][0], bPos[i][1], bPos[i][2]});
        tr.SetUniformScale(0.46f);
        auto& mr = world.Emplace<MeshRendererComponent>(cb);
        mr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
        mr.materialSlot = 3u;
        mr.color[0] = 0.28f;
        mr.color[1] = 0.96f;
        mr.color[2] = 0.86f;
        auto& lt = world.Emplace<LightComponent>(cb);
        lt.intensity = 16.0f;
        lt.range = 12.0f;
        auto& sb = world.Emplace<ScriptBehaviorComponent>(cb);
        sb.scriptClass = "SeaCrystalCollectible";
        sb.paramA = 2.4f;
        sb.paramB = bPos[i][1];
        sb.paramC = bPos[i][3];
    }

    (void)world.UpdateTransformHierarchy();
    return h;
}

uint32_t CountCollectedBeacons(const World& world) {
    uint32_t c = 0u;
    for (EntityId e : world.GetAliveEntities()) {
        if (const auto* sb = world.TryGet<ScriptBehaviorComponent>(e)) {
            if (sb->scriptClass == "SeaCrystalCollectible" && sb->stateTag != 0) ++c;
        }
    }
    return c;
}

EntityId FindByName(const World& world, std::string_view name) {
    for (EntityId e : world.GetAliveEntities()) {
        if (const auto* t = world.TryGet<TagComponent>(e)) {
            if (t->name == name) return e;
        }
    }
    return kInvalidEntity;
}

bool RenderAndReadbackRgba8(rhi::Device& device, renderer::SceneRenderer& sr,
                            rhi::Handle<rhi::Texture> tex, uint64_t frameIdx, float dt,
                            uint32_t w, uint32_t h, std::vector<uint8_t>& outRgba) {
    rhi::SubmissionToken tok{};
    if (!sr.RenderToTexture(frameIdx, dt, tex, rhi::ResourceState::CopySrc, &tok).ok()) {
        return false;
    }
    if (tok.IsValid()) {
        (void)device.WaitForToken(tok, 5000000000ull);
    }

    const uint64_t byteCount = static_cast<uint64_t>(w) * h * 4ull;
    rhi::BufferDesc sbDesc{};
    sbDesc.size = byteCount;
    sbDesc.usage = rhi::BufferUsage::CopyDst;
    sbDesc.memory = rhi::MemoryType::Readback;
    rhi::Handle<rhi::Buffer> staging{};
    if (!device.CreateBuffer(sbDesc, staging).ok()) return false;

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E8ReadbackCL";
    rhi::Handle<rhi::CommandList> clH{};
    if (!device.CreateCommandList(cld, clH).ok()) {
        (void)device.Destroy(staging);
        return false;
    }
    rhi::CommandList* cl = device.GetCommandList(clH);
    if (!cl || !cl->Begin().ok()) {
        (void)device.Destroy(clH);
        (void)device.Destroy(staging);
        return false;
    }
    rhi::ReadbackDesc rd{};
    rd.stagingBuffer = staging;
    rd.texture = tex;
    rd.aspect = rhi::TextureAspect::All;
    rd.extent = {w, h, 1u};
    rhi::ReadbackTicket ticket{};
    const bool enqOk = device.GetReadbackManager()->Enqueue(*cl, rd, &ticket).ok();
    const bool endOk = cl->End().ok();
    std::array<rhi::CommandList*, 1> lists{cl};
    rhi::SubmitDesc sd{};
    sd.commandLists = lists;
    rhi::SubmissionToken copyTok{};
    const bool subOk =
        enqOk && endOk && device.GetQueue(rhi::QueueType::Graphics)->Submit(sd, &copyTok).ok();
    bool readOk = false;
    outRgba.resize(static_cast<size_t>(byteCount));
    if (subOk && device.GetReadbackManager()->Register(copyTok, ticket).ok()) {
        readOk = device.GetReadbackManager()
                     ->WaitFor(ticket,
                               std::span<std::byte>(reinterpret_cast<std::byte*>(outRgba.data()),
                                                    outRgba.size()),
                               5000000000ull)
                     .ok();
    }
    (void)device.Destroy(clH);
    (void)device.Destroy(staging);
    return readOk;
}

double MeanRgbDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double sum = 0.0;
    const size_t px = a.size() / 4u;
    for (size_t i = 0; i < px; ++i) {
        sum += std::abs(int(a[i * 4 + 0]) - int(b[i * 4 + 0])) +
               std::abs(int(a[i * 4 + 1]) - int(b[i * 4 + 1])) +
               std::abs(int(a[i * 4 + 2]) - int(b[i * 4 + 2]));
    }
    return sum / (static_cast<double>(px) * 3.0);
}

bool TestEndToEndPlayableHarborGameplayLoop() {
    reflect::ReflectionRegistry::Instance().RegisterBuiltinComponents();
    World world;
    HarborHandles h = BuildPlayableHarborWorld(world, false);

    // 1. Lossless .scene.json round-trip across ALL E1-E7 components (ENG-C-10)
    const std::string j1 = world.SerializeSceneJson();
    World wCopy;
    std::string err;
    CHECK(wCopy.DeserializeSceneJson(j1, &err), "E8 Harbor JSON deserialize failed: " + err);
    CHECK(j1 == wCopy.SerializeSceneJson(), "E8 Harbor .scene.json round-trip mismatch");

    PhysicsWorld physics;
    physics.SyncBroadphase(world);
    AnimationSystem anim;
    EventBus events;
    AudioEngine audio;
    CHECK(audio.Initialize({48000u, AudioBackendPreference::ForceNull, true}),
          "AudioEngine ForceNull init failed");

    uint32_t footstepAudioCount = 0u;
    events.Subscribe<AnimationEventNotification>([&](const AnimationEventNotification& n) {
        if (n.event.eventName == "FootstepL" || n.event.eventName == "FootstepR") {
            ++footstepAudioCount;
            (void)audio.PlayOneShot3D("FootstepWood", {0.0f, 1.0f, 6.0f}, 0.72f, 1.0f,
                                      AudioBus::Sfx);
        }
    });

    HotReloadManager scripts;
    CHECK(std::filesystem::exists("build/libharbor_gameplay.so"),
          "build/libharbor_gameplay.so missing");
    CHECK(scripts.LoadModule("build/libharbor_gameplay.so", world, &audio),
          "Failed loading HarborGameplay .so");

    constexpr float kDt = 1.0f / 60.0f;

    // 2. Phase A: Walk 15-bone KCC PlayerCharacter along jetty to collect SeaBeacon_1
    for (int step = 0; step < 90; ++step) {
        if (auto* kcc = world.TryGet<CharacterControllerComponent>(h.player)) {
            kcc->desiredMoveDir = {0.0f, 0.0f, 1.0f};
        }
        scripts.FixedUpdate(world, kDt, &audio);
        physics.Step(world, kDt);
        anim.Update(world, kDt, &physics, &events);
        events.Flush();
        (void)world.UpdateTransformHierarchy();
        audio.SyncWorld(world, {0.0f, 3.0f, 12.0f}, {0.0f, -0.2f, -1.0f}, {0.0f, 1.0f, 0.0f}, kDt,
                        true);
    }
    CHECK(CountCollectedBeacons(world) >= 1u,
          "Walking along jetty must collect SeaBeacon_1 via HarborGameplay .so");
    CHECK(footstepAudioCount >= 2u,
          "Walking KCC must fire E5 animation footstep events into E6 3D audio");

    // 3. Phase B: Board & sail BuoyantBoat across analytic ocean waves to collect SeaBeacon_2
    const Vec3 boatStart = world.TryGet<TransformComponent>(h.boat)->position;
    if (auto* kcc = world.TryGet<CharacterControllerComponent>(h.player)) {
        kcc->gravity = 0.0f;
        kcc->desiredMoveDir = {};
    }
    for (int step = 0; step < 120; ++step) {
        if (auto* bTr = world.TryGet<TransformComponent>(h.boat)) {
            if (auto* bRb = world.TryGet<RigidBodyComponent>(h.boat)) {
                const Vec3 fwd = Normalize(Quat::RotateVec(bTr->rotation, {0.0f, 0.0f, 1.0f}),
                                           {0.0f, 0.0f, 1.0f});
                bRb->AddForce({fwd.x * bRb->mass * 8.4f, 0.0f, fwd.z * bRb->mass * 8.4f});
                bRb->WakeUp();
            }
            if (auto* pTr = world.TryGet<TransformComponent>(h.player)) {
                pTr->SetPosition(bTr->position + Vec3{0.0f, 0.88f, 0.0f});
            }
        }
        scripts.FixedUpdate(world, kDt, &audio);
        physics.Step(world, kDt);
        anim.Update(world, kDt, &physics, &events);
        events.Flush();
        (void)world.UpdateTransformHierarchy();
    }
    const Vec3 boatEnd = world.TryGet<TransformComponent>(h.boat)->position;
    const float sailedDist = Length(Vec3{boatEnd.x - boatStart.x, 0.0f, boatEnd.z - boatStart.z});
    CHECK(sailedDist > 4.0f, "Piloted BuoyantBoat must sail > 4.0m across waves");
    CHECK(CountCollectedBeacons(world) >= 2u,
          "Sailing BuoyantBoat through East Cove must collect SeaBeacon_2");

    // 4. Phase C: Mid-game transactional C++ .so hot-reload preserves hunt progress & boat state
    const uint32_t collectedBefore = CountCollectedBeacons(world);
    CHECK(scripts.ForceReload(world, &audio), "Mid-game .so hot-reload failed");
    CHECK(CountCollectedBeacons(world) == collectedBefore,
          "Hot-reload must preserve exact collected Sea-Beacon count");
    const EntityId boatAfter = FindByName(world, "BuoyantBoat");
    CHECK(boatAfter.IsValid() &&
              Length(world.TryGet<TransformComponent>(boatAfter)->position - boatEnd) < 0.05f,
          "Hot-reload must preserve BuoyantBoat position");

    // 5. Phase D: Render stereo 3D audio mix & confirm zero dropped commands
    std::vector<float> pcm(4096u * 2u, 0.0f);
    CHECK(audio.RenderOffline(pcm.data(), 4096u), "Offline stereo audio render failed");
    double sumL = 0.0, sumR = 0.0;
    for (uint32_t i = 0; i < 4096u; ++i) {
        CHECK(std::isfinite(pcm[i * 2]) && std::isfinite(pcm[i * 2 + 1]), "Audio PCM NaN/Inf");
        sumL += static_cast<double>(pcm[i * 2]) * pcm[i * 2];
        sumR += static_cast<double>(pcm[i * 2 + 1]) * pcm[i * 2 + 1];
    }
    const double rmsL = std::sqrt(sumL / 4096.0);
    const double rmsR = std::sqrt(sumR / 4096.0);
    CHECK(rmsL > 0.01 && rmsR > 0.01, "Expected audible stereo 3D harbor soundscape");
    CHECK(audio.GetStats().droppedCommands == 0u, "Zero SPSC audio commands should be dropped");

    scripts.UnloadModule(&world, &audio);
    audio.Shutdown();
    std::cout << "[PASS] TestEndToEndPlayableHarborGameplayLoop (beacons=" << collectedBefore
              << "/5, sailed=" << sailedDist << "m, footsteps=" << footstepAudioCount
              << ", stereoRMS=" << rmsL << "/" << rmsR << ", hot-reload preserved)\n";
    return true;
}

bool TestVulkanFullStackLongRunSoakAnd60FpsBudget() {
    const std::array<rhi::QueueType, 2> qReq{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Vulkan;
    devDesc.enableDebugLayer = true;
    devDesc.requestedQueues = qReq;
    std::unique_ptr<rhi::Device> device;
    if (!rhi::CreateDevice(devDesc, device).ok()) {
        devDesc.requestedQueues = {};
        CHECK(rhi::CreateDevice(devDesc, device).ok(), "Failed to create Vulkan device for E8 soak");
    }
    const std::string adapterName = device->GetAdapterInfo().name;
    const bool isSoftwareRenderer =
        (adapterName.find("llvmpipe") != std::string::npos ||
         adapterName.find("Lavapipe") != std::string::npos ||
         adapterName.find("SwiftShader") != std::string::npos);

    constexpr uint32_t kW = 1280u;
    constexpr uint32_t kH = 720u;
    rhi::TextureDesc capDesc{};
    capDesc.type = rhi::TextureType::Texture2D;
    capDesc.extent = {kW, kH, 1u};
    capDesc.format = rhi::Format::RGBA8Unorm;
    capDesc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc |
                    rhi::TextureUsage::Sampled;
    capDesc.memory = rhi::MemoryType::GpuOnly;
    capDesc.debugName = "E8CaptureTarget";
    rhi::Handle<rhi::Texture> capTex{};
    CHECK(device->CreateTexture(capDesc, capTex).ok(), "CreateTexture E8CaptureTarget failed");

    rhi::TextureDesc resizeDesc = capDesc;
    resizeDesc.extent = {960u, 540u, 1u};
    resizeDesc.debugName = "E8ResizeTarget";
    rhi::Handle<rhi::Texture> resizeTex{};
    CHECK(device->CreateTexture(resizeDesc, resizeTex).ok(), "CreateTexture E8ResizeTarget failed");

    // Full M1-M23 + E1-E7 SceneRenderer configuration (identical to engine_demo!)
    renderer::SceneRendererConfig cfg{};
    cfg.enableDynamicEntityPool = true;
    cfg.dynamicEntityCapacity = 256u;
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enableClusteredLighting = true;
    cfg.enablePointLights = true;
    cfg.enableCsmShadows = true;
    cfg.enableRayTracedShadows = true;
    cfg.enableGtao = true;
    cfg.enableSsr = true;
    cfg.enableBloom = true;
    cfg.enableTaa = true;
    cfg.enableAutoExposure = true;
    cfg.enableVisBuffer = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = true;
    cfg.enableOcean = true;
    cfg.enableGpuProfiler = true;
    cfg.showProfilerHud = true;
    cfg.enableHudOverlay = true;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 7.5f;
    cfg.oceanWaterLevel = -0.35f;
    cfg.oceanWindSpeed = 14.5f;
    cfg.oceanChoppiness = 1.35f;
    cfg.oceanWaveAmplitude = 1.15f;

    renderer::SceneRenderer renderer(*device, rhi::Handle<rhi::SwapChain>{}, cfg);
    CHECK(renderer.Initialize(rhi::Format::RGBA8Unorm).ok(), "SceneRenderer::Initialize failed");
    renderer.SetOceanHeightReadbackEnabled(true, 2u);
    renderer.GetCamera().SetPosition(6.6f, 5.5f, 13.6f);
    renderer.GetCamera().SetAngles(-0.36f, -0.31f);

    JobSystem jobs;
    jobs.Initialize(0u);
    Vfs vfs;
    vfs.Mount("assets://", ".");
    vfs.Mount("user://", "build");
    AssetManager assets;
    assets.Initialize(jobs, vfs, false);
    auto envHandle = assets.LoadEnvironmentAsync("assets://assets/env/studio_sunset.hdr");
    (void)envHandle;

    World world;
    (void)BuildPlayableHarborWorld(world, true);
    RenderSceneBridge bridge;
    PhysicsWorld physics;
    physics.SyncBroadphase(world);
    AnimationSystem anim;
    EventBus events;
    AudioEngine audio;
    CHECK(audio.Initialize({48000u, AudioBackendPreference::ForceNull, true}),
          "AudioEngine init failed");
    HotReloadManager scripts;
    CHECK(scripts.LoadModule("build/libharbor_gameplay.so", world, &audio),
          "HotReloadManager LoadModule failed");
    EditorContext editor;
    editor.SetEnabled(true);

    uint64_t lastOceanGen = 0u;
    float boatMinY = 1e9f;
    float boatMaxY = -1e9f;
    std::string prePieSnapshot;
    bool visPickVerified = false;

    std::vector<uint8_t> imgSunset, imgNight, imgNoon;
    double gpuMsSum = 0.0;
    double gpuMsMin = std::numeric_limits<double>::max();
    double gpuMsMax = 0.0;
    uint32_t gpuSamples = 0u;

    constexpr uint32_t kTotalFrames = 120u;
    constexpr float kDt = 1.0f / 60.0f;

    for (uint32_t f = 0u; f < kTotalFrames; ++f) {
        // Feed live GPU M23 FFT Ocean displacement readback into PhysicsWorld
        renderer::OceanHeightFieldSnapshot snap{};
        if (renderer.GetLatestOceanHeightField(snap) && snap.generation != lastOceanGen) {
            physics.SetOceanHeightField(snap.heights.data(),
                                        renderer::OceanHeightFieldSnapshot::kGridRes,
                                        snap.patchSizeL1, snap.waterLevel, snap.patchSizeL2,
                                        snap.dispX.data(), snap.dispZ.data(), snap.generation,
                                        snap.oceanTimeSec);
            lastOceanGen = snap.generation;
        }

        // Mid-soak milestone triggers:
        if (f == 25u) {
            // Request 1x1 Visibility Buffer GPU Pick at center-ish screen
            editor.TriggerViewportPick(world, renderer, 640.0f, 360.0f, kW, kH, nullptr, &physics);
        }
        if (f == 40u) {
            // Enter PIE Play Mode + capture pre-PIE exact JSON snapshot
            prePieSnapshot = world.SerializeSceneJson();
            CHECK(editor.EnterPie(world), "EnterPie during soak failed");
            // Switch to Stormy Night weather
            if (auto* at = world.TryGet<AtmosphereComponent>(FindByName(world, "SkyAtmosphere"))) {
                at->sunElevationDeg = -8.0f;
                at->cloudCoverage = 0.85f;
                at->dirty = true;
            }
            if (auto* oc = world.TryGet<OceanComponent>(FindByName(world, "PacificOcean"))) {
                oc->windSpeed = 23.0f;
                oc->waveAmplitude = 1.60f;
                oc->dirty = true;
            }
        }
        if (f == 55u) {
            // Live transactional C++ .so hot-reload mid-PIE!
            CHECK(scripts.ForceReload(world, &audio), "Mid-soak .so hot-reload failed");
            bridge.Reset(&renderer, &assets);
            physics.ResetRuntimeState();
            physics.SyncBroadphase(world);
        }
        if (f == 80u) {
            // Dynamic resize stress 1280x720 -> 960x540 -> 1280x720 + switch to Tropical Noon
            renderer.OnResize(960u, 540u);
            if (auto* at = world.TryGet<AtmosphereComponent>(FindByName(world, "SkyAtmosphere"))) {
                at->sunElevationDeg = 54.0f;
                at->cloudCoverage = 0.34f;
                at->dirty = true;
            }
        }
        if (f == 88u) {
            renderer.OnResize(kW, kH);
        }
        if (f == 110u) {
            // Lossless PIE rollback exit -> must restore exact pre-PIE JSON byte-for-byte!
            CHECK(editor.ExitPie(world, bridge, renderer, &assets), "ExitPie during soak failed");
            const std::string postPieSnapshot = world.SerializeSceneJson();
            CHECK(postPieSnapshot == prePieSnapshot,
                  "PIE exit rollback mismatch after full-stack GPU soak (ENG-C-08)");
            physics.ResetRuntimeState();
            physics.SyncBroadphase(world);
        }

        // Simulation step (fixed 60Hz)
        world.SnapshotPreviousTransforms();
        const EntityId boatId = FindByName(world, "BuoyantBoat");
        if (f >= 40u && f < 110u && boatId.IsValid()) {
            if (auto* bRb = world.TryGet<RigidBodyComponent>(boatId)) {
                bRb->AddForce({0.0f, 0.0f, bRb->mass * 3.5f});
                bRb->WakeUp();
            }
        }
        scripts.FixedUpdate(world, kDt, &audio);
        physics.Step(world, kDt);
        anim.Update(world, kDt, &physics, &events);
        events.Flush();
        (void)world.UpdateTransformHierarchy();

        if (boatId.IsValid()) {
            const float by = world.TryGet<TransformComponent>(boatId)->position.y;
            boatMinY = std::min(boatMinY, by);
            boatMaxY = std::max(boatMaxY, by);
        }

        const auto cp = renderer.GetCamera().GetPosition();
        const auto cf = renderer.GetCamera().GetForwardDir();
        const auto cu = renderer.GetCamera().GetUpDir();
        audio.SyncWorld(world, {cp.x, cp.y, cp.z}, {cf.x, cf.y, cf.z}, {cu.x, cu.y, cu.z}, kDt,
                        true);
        (void)assets.PumpMainThreadUploads(&renderer, 2.0f);
        (void)bridge.Sync(world, 1.0f, renderer, false, &assets);

        if (f == 30u) {
            CHECK(RenderAndReadbackRgba8(*device, renderer, capTex, f, kDt, kW, kH, imgSunset),
                  "Readback Sunset frame failed");
        } else if (f == 70u) {
            CHECK(RenderAndReadbackRgba8(*device, renderer, capTex, f, kDt, kW, kH, imgNight),
                  "Readback Stormy Night frame failed");
        } else if (f == 100u) {
            CHECK(RenderAndReadbackRgba8(*device, renderer, capTex, f, kDt, kW, kH, imgNoon),
                  "Readback Tropical Noon frame failed");
        } else {
            const auto targetTex = (f >= 80u && f < 88u) ? resizeTex : capTex;
            rhi::SubmissionToken tok{};
            CHECK(renderer.RenderToTexture(f, kDt, targetTex, rhi::ResourceState::CopySrc, &tok)
                      .ok(),
                  "RenderToTexture failed during soak");
            if (tok.IsValid()) {
                (void)device->WaitForToken(tok, 5000000000ull);
            }
        }

        if (editor.PollPickResults(world, bridge, renderer)) {
            visPickVerified = true;
        }

        // Collect steady-state 1280x720 GPU frame timings (skip cold warmup & resize frames)
        if ((f >= 15u && f < 78u && f != 30u && f != 70u) ||
            (f >= 92u && f < 118u && f != 100u)) {
            const double gMs = renderer.GetLastFrameStats().gpuTotalMs;
            if (gMs > 0.001 && std::isfinite(gMs)) {
                gpuMsSum += gMs;
                gpuMsMin = std::min(gpuMsMin, gMs);
                gpuMsMax = std::max(gpuMsMax, gMs);
                ++gpuSamples;
            }
        }
    }

    // Verify streamed assets, live GPU FFT ocean readback, dynamic day-night visuals & GPU FPS budget
    const auto aStats = assets.GetStats();
    CHECK(aStats.readyCount >= 3u, "All 3 async streamed glTF exhibits must reach Ready state");
    CHECK(lastOceanGen >= 10u, "GPU FFT Ocean async heightfield readback must advance smoothly");
    CHECK((boatMaxY - boatMinY) > 0.06f,
          "BuoyantBoat must visibly heave on live GPU M23 FFT ocean swells");

    const double diffSunsetNight = MeanRgbDiff(imgSunset, imgNight);
    const double diffNightNoon = MeanRgbDiff(imgNight, imgNoon);
    CHECK(diffSunsetNight > 6.0, "Sunset vs Stormy Night visual frame delta too small");
    CHECK(diffNightNoon > 12.0, "Stormy Night vs Tropical Noon visual frame delta too small");

    const double avgGpuMs = (gpuSamples > 0u) ? (gpuMsSum / static_cast<double>(gpuSamples)) : 0.0;
    if (!isSoftwareRenderer && gpuSamples >= 10u) {
        CHECK(avgGpuMs < 16.67,
              "Hardware GPU 1280x720 average frame time exceeded 16.67ms (60 FPS E8 target)");
    }

    scripts.UnloadModule(&world, &audio);
    audio.Shutdown();
    bridge.Reset(&renderer, &assets);
    assets.Shutdown(&renderer);
    renderer.ShutdownResources();
    (void)device->Destroy(resizeTex);
    (void)device->Destroy(capTex);
    (void)device->Shutdown();
    jobs.Shutdown();

    std::cout << "[PASS] TestVulkanFullStackLongRunSoakAnd60FpsBudget (Device=" << adapterName
              << ", 120f@1280x720, AvgGPU=" << avgGpuMs << "ms [min=" << gpuMsMin
              << ", max=" << gpuMsMax << "], oceanGen=" << lastOceanGen
              << ", boatHeave=" << (boatMaxY - boatMinY)
              << "m, visPick=" << (visPickVerified ? "OK" : "SKIP")
              << ", diffSunsetNight=" << diffSunsetNight << ", diffNightNoon=" << diffNightNoon
              << ", PIE+Resize+HotReload OK)\n";
    return true;
}

}  // namespace

int main() {
    bool ok = true;
    ok &= TestEndToEndPlayableHarborGameplayLoop();
    ok &= TestVulkanFullStackLongRunSoakAnd60FpsBudget();

    if (!ok) {
        std::cerr << "\n[E8 PLAYABLE SHOWCASE FULL-ENGINE SOAK FAILED]\n";
        return 1;
    }
    std::cout << "\nALL E8 PLAYABLE 3D SHOWCASE & FULL-ENGINE SOAK TESTS PASSED!\n";
    return 0;
}
