#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "engine/assets/prefab.h"
#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/runtime/engine_app.h"

namespace xtengine_demo {

using namespace engine;
using namespace engine::ecs;
using namespace engine::runtime;

struct DemoSpawnedEvent {
    EntityId entity = kInvalidEntity;
    uint32_t totalSpawned = 0;
};

class XTEngineE1Demo final : public EngineApp {
public:
    bool orbitCamera = false;
    bool startOrbitRequested = false;
    bool playerControlCam = true;
    bool sailingBoat = false;
    uint32_t weatherPreset = 0u;
    std::string initialLoadScenePath;
    std::string dumpScenePath;

protected:
    void OnConfigureRenderer(renderer::SceneRendererConfig& cfg) override {
        cfg.sunAzimuthDeg = 180.0f;
        cfg.sunElevationDeg = 7.5f;
        cfg.cloudCoverage = 0.56f;
        cfg.cloudDensity = 1.25f;
        cfg.cloudWindSpeed = 0.75f;
        cfg.oceanWaterLevel = -0.35f;
        cfg.oceanWindSpeed = 14.5f;
        cfg.oceanChoppiness = 1.35f;
        cfg.oceanWaveAmplitude = 1.15f;
        cfg.oceanTurbidity = 1.0f;
        cfg.enableVisBuffer = true;
        cfg.enableAtmosphere = true;
        cfg.enableVolumetricClouds = true;
        cfg.enableOcean = true;
        cfg.enableParticles = true;
        cfg.enableTerrain = true;
        cfg.enableWaterWake = true;
        cfg.enableEcoProps = true;
        cfg.enableDecals = true;
        cfg.enableCsmShadows = true;
        cfg.enableRayTracedShadows = true;
        cfg.enableClusteredLighting = true;
        cfg.enableRestirDi = true;
        cfg.restirIntensity = 1.0f;
        cfg.enablePointLights = true;
        cfg.enableGtao = true;
        cfg.enableSsr = true;
        cfg.enableBloom = true;
        cfg.enableTaa = true;
        cfg.enableAutoExposure = true;
    }

    void OnInit(World& world) override {
        GetEvents().Subscribe<DemoSpawnedEvent>([this](const DemoSpawnedEvent& ev) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "SPAWNED ENTITY #%u (GEN %u)", ev.entity.index,
                          ev.entity.generation);
            GetDebugUi().ShowToast(buf, 2.0f, false);
        });

        bool loadedFromFile = false;
        if (!initialLoadScenePath.empty()) {
            std::string json;
            if (GetVfs().ReadText(initialLoadScenePath, json)) {
                std::string err;
                if (world.DeserializeSceneJson(json, &err)) {
                    RebindNamedHandles(world);
                    loadedFromFile = true;
                    std::cout << "[EngineDemo] Loaded ECS scene from " << initialLoadScenePath
                              << " (" << world.GetAliveEntityCount() << " entities)\n";
                } else {
                    std::cerr << "[EngineDemo] Failed to parse " << initialLoadScenePath << ": "
                              << err << "\n";
                }
            }
        }

        if (!loadedFromFile) {
            BuildDefaultShowcaseWorld(world);
        }

        // Preload HDR environment asynchronously via E2 AssetManager (non-blocking worker job)
        envHandle_ = GetAssets().LoadEnvironmentAsync("assets://assets/env/studio_sunset.hdr");

        // Configure seamless Play-Mode HUD vs full Edit-Mode 3D Scene Editor (E8)
        if (GetEditor().IsEnabled()) {
            GetEditor().SetHideEditorPanelsInPlayMode(true);
            world.ForEach<TagComponent>([&](EntityId eid, const TagComponent& tag) {
                if (tag.name == "PlayerCharacter") {
                    GetEditor().SelectEntity(eid, editor::PickMethod::HierarchyPanel);
                }
            });
            if (startOrbitRequested) {
                orbitCamera = true;
                playerControlCam = false;
                SetFreeCameraKeyboardEnabled(true);
            } else {
                SetFreeCameraKeyboardEnabled(!playerControlCam && !sailingBoat);
            }
        }

        if (!dumpScenePath.empty()) {
            const std::string json = world.SerializeSceneJson();
            if (GetVfs().WriteText(dumpScenePath, json)) {
                std::cout << "[EngineDemo] Saved ECS scene JSON to " << dumpScenePath << "\n";
            }
        }

        if (auto* r = GetRenderer()) {
            r->GetCamera().SetPosition(6.6f, 5.5f, 13.6f);
            r->GetCamera().SetAngles(-0.36f, -0.31f);
        }

        // E15: Register outer archipelago WorldPartition streaming cells & inspect SaveGame slots
        RegisterArchipelagoPartitionCells();
        (void)GetSaveGame().InspectAllSlots(GetVfs());
        // E16: Register Harbor Warden quest, dialogue tree & hot-reloadable XTScript module
        InitHarborQuestAndScript(world);
    }

    void OnWorldRestored(World& world) override {
        RebindNamedHandles(world);
        if (sailingBoat && !GetEditor().IsInPlayMode()) {
            sailingBoat = false;
            if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
                kcc->gravity = 18.0f;
            }
        }
        SetFreeCameraKeyboardEnabled(!GetEditor().IsInPlayMode() ||
                                     (!playerControlCam && !sailingBoat));
    }

    void ApplyWeatherPreset(World& world, uint32_t idx) {
        struct WeatherDef {
            const char* name;
            float sunElev;
            float sunAzim;
            float cloudCov;
            float cloudDens;
            float cloudWind;
            float windSpeed;
            float choppiness;
            float waveAmp;
            float surfVol;
            float surfPitch;
        };
        static const WeatherDef kPresets[4] = {
            {"SUNSET SWELL", 7.5f, 180.0f, 0.56f, 1.25f, 0.75f, 14.5f, 1.35f, 1.15f, 0.62f, 1.00f},
            {"STORMY NIGHT", -7.5f, 205.0f, 0.86f, 1.95f, 1.85f, 23.5f, 1.82f, 1.62f, 0.92f, 0.84f},
            {"GOLDEN DAWN", 14.5f, 118.0f, 0.42f, 1.00f, 0.55f, 8.8f, 0.88f, 0.76f, 0.48f, 1.06f},
            {"TROPICAL NOON", 54.0f, 162.0f, 0.34f, 0.92f, 0.65f, 11.2f, 1.08f, 0.96f, 0.56f, 1.02f},
        };
        weatherPreset = idx % 4u;
        const auto& w = kPresets[weatherPreset];
        if (auto* at = world.TryGet<AtmosphereComponent>(atmosphereEntity_)) {
            at->sunElevationDeg = w.sunElev;
            at->sunAzimuthDeg = w.sunAzim;
            at->cloudCoverage = w.cloudCov;
            at->cloudDensity = w.cloudDens;
            at->cloudWindSpeed = w.cloudWind;
            at->dirty = true;
        }
        if (auto* oc = world.TryGet<OceanComponent>(oceanEntity_)) {
            oc->windSpeed = w.windSpeed;
            oc->choppiness = w.choppiness;
            oc->waveAmplitude = w.waveAmp;
            oc->dirty = true;
        }
        if (auto* aud = world.TryGet<AudioSourceComponent>(oceanEntity_)) {
            aud->volume = w.surfVol;
            aud->pitch = w.surfPitch;
        }
        if (auto* rain = world.TryGet<ParticleEmitterComponent>(weatherRainEntity_)) {
            rain->active = (weatherPreset == 1u);  // Dense velocity-stretched rain on STORMY NIGHT
            rain->initialVelocity = {w.windSpeed * 0.12f, -15.5f, w.windSpeed * 0.08f};
        }
        GetDebugUi().ShowToast(std::string("WEATHER: ") + w.name, 2.2f, false);
    }

    void ToggleBoardBoat(World& world) {
        if (!world.IsAlive(boatEntity_) || !world.IsAlive(playerEntity_)) return;
        sailingBoat = !sailingBoat;
        (void)TriggerHaptic(HapticPattern::BoatBoard);
        if (sailingBoat) {
            orbitCamera = false;
            playerControlCam = false;
            SetFreeCameraKeyboardEnabled(false);
            if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
                kcc->gravity = 0.0f;
                kcc->velocity = {};
                kcc->desiredMoveDir = {};
                kcc->isSwimming = false;
                kcc->isGrounded = true;
            }
            if (auto* bTr = world.TryGet<TransformComponent>(boatEntity_)) {
                const Vec3 wp = bTr->worldMatrix.ExtractTranslation();
                (void)GetAudio().PlayOneShot3D("BuoyBell", wp, 0.85f, 1.15f, audio::AudioBus::Sfx);
            }
            GetDebugUi().ShowToast("BOARDED SAILBOAT! WASD=SAIL  SHIFT=BOOST  E=DISEMBARK", 2.8f);
        } else {
            playerControlCam = true;
            SetFreeCameraKeyboardEnabled(false);
            if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
                kcc->gravity = 18.0f;
                kcc->velocity = {0.0f, 1.8f, 0.0f};
            }
            if (auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
                const Vec3 bPos = world.TryGet<TransformComponent>(boatEntity_)
                                      ? world.TryGet<TransformComponent>(boatEntity_)->position
                                      : pTr->position;
                // Step back onto jetty if close, otherwise hop safely into the water beside boat
                if (Length(bPos - Vec3{0.0f, 0.6f, 6.2f}) < 4.5f) {
                    pTr->SetPosition({0.0f, 1.65f, 6.4f});
                } else {
                    pTr->SetPosition(bPos + Vec3{-1.45f, 0.95f, 0.0f});
                }
            }
            GetDebugUi().ShowToast("DISEMBARKED SAILBOAT (ON FOOT / SWIM)", 2.2f);
        }
    }

    void OnKeyDown(uint32_t keyCode) override {
        // E16: Keyboard 1..4 selects active branching dialogue choice; X toggles Warden dialogue
        if (GetDialogue().IsOpen()) {
            if (keyCode >= '1' && keyCode <= '4') {
                const size_t choiceIdx = static_cast<size_t>(keyCode - '1');
                (void)GetDialogue().SelectChoice(
                    choiceIdx, &GetQuests(),
                    [this](const gameplay::DialogueActionEvent& ev) {
                        InvokeDialogueScriptAction(ev);
                    });
                return;
            }
            if (keyCode == 'X' || keyCode == 'x') {
                GetDialogue().Close();
                return;
            }
        } else if (keyCode == 'X' || keyCode == 'x') {
            OpenWardenDialogue(GetWorld());
            return;
        }
        if (keyCode == '=' || keyCode == '+') {
            SpawnDynamicProp(GetWorld());
        } else if (keyCode == '-') {
            DespawnLastProp(GetWorld());
        } else if (keyCode == 'G' || keyCode == 'g') {
            SpawnStreamedGltfProp(GetWorld());
        } else if (keyCode == 'U' || keyCode == 'u') {
            const uint32_t freed = GetAssets().CollectUnused(GetRenderer());
            char buf[64];
            std::snprintf(buf, sizeof(buf), "ASSET GC RECLAIMED: %u", freed);
            GetDebugUi().ShowToast(buf, 2.0f, false);
        } else if (keyCode == 'M' || keyCode == 'm') {
            const bool muted = GetAudio().ToggleMasterMute();
            GetDebugUi().ShowToast(muted ? "AUDIO: MUTED" : "AUDIO: UNMUTED", 1.8f);
        } else if (keyCode == 'H' || keyCode == 'h') {
            if (!GetScripts().ForceReload(GetWorld(), &GetAudio(), &GetDebugUi())) {
                GetDebugUi().ShowToast("NO GAMEPLAY .SO TO RELOAD", 2.0f, true);
            }
        } else if ((keyCode == 'E' || keyCode == 'e') &&
                   (!GetEditor().IsEnabled() || GetEditor().IsInPlayMode())) {
            ToggleBoardBoat(GetWorld());
        } else if ((keyCode == 'F' || keyCode == 'f') &&
                   (!GetEditor().IsEnabled() || GetEditor().IsInPlayMode())) {
            if (auto* tc = GetWorld().TryGet<TerrainComponent>(terrainEntity_)) {
                if (!tc->enabled) {
                    tc->enabled = true;
                    tc->foliageDensity = 0.68f;
                    tc->dirty = true;
                    GetDebugUi().ShowToast("ISLAND TERRAIN + WIND FOLIAGE: ON", 2.0f);
                } else if (tc->foliageDensity > 0.1f) {
                    tc->foliageDensity = 0.0f;
                    GetDebugUi().ShowToast("WIND FOLIAGE: OFF (TERRAIN ONLY)", 2.0f);
                } else {
                    tc->enabled = false;
                    GetDebugUi().ShowToast("ISLAND TERRAIN: OFF (OPEN OCEAN)", 2.0f);
                }
            }
        } else if (keyCode == 'T' || keyCode == 't') {
            if (auto* at = GetWorld().TryGet<AtmosphereComponent>(atmosphereEntity_)) {
                at->timeOfDayCycle = !at->timeOfDayCycle;
                at->timeOfDaySpeed = 8.0f;
                at->dirty = true;
                GetDebugUi().ShowToast(
                    at->timeOfDayCycle ? "DYNAMIC DAY-NIGHT CYCLE: ON"
                                       : "DYNAMIC DAY-NIGHT CYCLE: PAUSED",
                    2.0f);
            }
        } else if (keyCode == 'N' || keyCode == 'n') {
            ApplyWeatherPreset(GetWorld(), weatherPreset + 1u);
        } else if (keyCode == 'B' || keyCode == 'b') {
            SpawnPhysicsCrate(GetWorld());
        } else if (keyCode == 'R' || keyCode == 'r') {
            if (auto* anim = GetWorld().TryGet<AnimatorComponent>(playerEntity_)) {
                const bool on = anim->upperBodyWaveWeight <= 0.5f;
                anim->upperBodyWaveWeight = on ? 1.0f : 0.0f;
                GetDebugUi().ShowToast(on ? "UPPER-BODY WAVE MASK: ON"
                                          : "UPPER-BODY WAVE MASK: OFF",
                                       1.8f);
            }
        } else if (keyCode == 'C' || keyCode == 'c') {
            playerControlCam = !playerControlCam;
            if (playerControlCam) {
                orbitCamera = false;
            }
            SetFreeCameraKeyboardEnabled(!playerControlCam);
            GetDebugUi().ShowToast(playerControlCam ? "KCC PLAYER CAM: ON (WASD+SPACE)"
                                                    : "FREE CAMERA: ON (IJKL+SPACE FOR KCC)",
                                   2.2f);
        } else if (keyCode == 'O' || keyCode == 'o') {
            orbitCamera = !orbitCamera;
            if (orbitCamera) {
                playerControlCam = false;
                SetFreeCameraKeyboardEnabled(true);
            }
            GetDebugUi().ShowToast(orbitCamera ? "CAMERA ORBIT: ON" : "CAMERA ORBIT: OFF", 1.8f);
        } else if (keyCode == 'V' || keyCode == 'v') {
            if (auto* r = GetRenderer()) {
                r->CycleDebugViewMode();
                GetDebugUi().ShowToast(std::string("VIEW: ") +
                                           renderer::DebugViewModeName(r->GetDebugViewMode()),
                                       1.8f);
            }
        } else if (keyCode == '0') {
            if (auto* r = GetRenderer()) {
                r->SetDebugViewMode(renderer::DebugViewMode::Final);
            }
        } else if (keyCode == 'S' || keyCode == 's') {
            SaveSceneToVfs(GetWorld());
        } else if (keyCode == 'L' || keyCode == 'l') {
            LoadSceneFromVfs(GetWorld());
        } else if (keyCode == 'Y' || keyCode == 'y') {
            if (auto* r = GetRenderer()) {
                const bool next = !r->IsVisBufferActive();
                if (r->SetVisBufferEnabled(next)) {
                    GetDebugUi().ShowToast(next ? "VISBUFFER: ON" : "FORWARD+: ON", 1.8f);
                }
            }
        } else if (keyCode == 'K' || keyCode == 'k') {
            if (auto* r = GetRenderer()) {
                const bool next = !r->IsParticlesActive();
                if (r->SetParticlesEnabled(next)) {
                    GetDebugUi().ShowToast(next ? "GPU PARTICLES (E9): ON"
                                                : "GPU PARTICLES (E9): OFF",
                                           1.8f);
                }
            }
        }
    }

    void OnFilesDropped(const std::vector<std::string>& paths) override {
        for (const auto& p : paths) {
            if (p.size() >= 4u &&
                (p.substr(p.size() - 4u) == ".glb" ||
                 (p.size() >= 5u && p.substr(p.size() - 5u) == ".gltf"))) {
                SpawnStreamedGltfProp(GetWorld(), p);
                GetDebugUi().ShowToast("STREAMED DROPPED GLTF", 2.2f, false);
            }
        }
    }

    void OnFixedUpdate(World& world, float fixedDt) override {
        simTime_ += fixedDt;

        // 1. Animate 3-level hierarchy: OrreryRoot -> OrbitalArm[i] -> MoonSatellite[i][j]
        if (auto* rootTr = world.TryGet<TransformComponent>(orreryRoot_)) {
            const float bobY = 2.55f + 0.22f * std::sin(simTime_ * 1.4f);
            rootTr->SetPosition({0.0f, bobY, 0.0f});
            rootTr->SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, simTime_ * 0.55f));
        }
        for (size_t i = 0; i < armRoots_.size(); ++i) {
            if (auto* armTr = world.TryGet<TransformComponent>(armRoots_[i])) {
                const float spin = simTime_ * (1.35f + 0.35f * static_cast<float>(i));
                armTr->SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, spin));
            }
        }

        // 2. Drive E8 Sailboat Helm OR E4 Playable Character Controller (KCC)
        const auto& gp = GetGameplayInput();
        if (sailingBoat) {
            if (auto* bTr = world.TryGet<TransformComponent>(boatEntity_)) {
                if (auto* bRb = world.TryGet<RigidBodyComponent>(boatEntity_)) {
                    float throttle = (std::fabs(gp.wasdForward) > 0.01f) ? gp.wasdForward
                                                                         : gp.altForward;
                    float steer = (std::fabs(gp.wasdRight) > 0.01f) ? gp.wasdRight : gp.altRight;
                    const Vec3 fwd = Normalize(Quat::RotateVec(bTr->rotation, {0.0f, 0.0f, 1.0f}),
                                               {0.0f, 0.0f, 1.0f});
                    const float thrustMult = gp.sprint ? 12.8f : 8.4f;
                    if (std::fabs(throttle) > 0.01f) {
                        bRb->AddForce({fwd.x * throttle * bRb->mass * thrustMult, 0.0f,
                                       fwd.z * throttle * bRb->mass * thrustMult});
                    }
                    // Smooth nautical rudder yaw steering while FFT waves pitch & roll naturally
                    const float targetYawVel = -steer * 1.45f;
                    bRb->angularVelocity.y += (targetYawVel - bRb->angularVelocity.y) *
                                              std::min(1.0f, fixedDt * 4.5f);
                    // Lateral keel damping prevents sideways sliding during turns
                    const Vec3 right = Normalize(Quat::RotateVec(bTr->rotation, {1.0f, 0.0f, 0.0f}),
                                                 {1.0f, 0.0f, 0.0f});
                    const float sideVel = Dot(bRb->linearVelocity, right);
                    bRb->linearVelocity -= right * (sideVel * std::min(1.0f, fixedDt * 3.8f));
                    bRb->WakeUp();

                    // Rhythmic bow-wave splash sound & dynamic GPU bow spray scaling with boat speed
                    boatSplashTimer_ += fixedDt;
                    const float hSpeed = std::sqrt(bRb->linearVelocity.x * bRb->linearVelocity.x +
                                                   bRb->linearVelocity.z * bRb->linearVelocity.z);
                    if (auto* bPe = world.TryGet<ParticleEmitterComponent>(boatEntity_)) {
                        bPe->spawnRatePerSec = std::clamp(85.0f + hSpeed * 95.0f, 85.0f, 520.0f);
                    }
                    if (hSpeed > 2.4f && boatSplashTimer_ >= 0.85f) {
                        boatSplashTimer_ = 0.0f;
                        const Vec3 bowPos = bTr->position + fwd * 1.4f;
                        (void)GetAudio().PlayOneShot3D("WaterSplash", bowPos, 0.45f, 0.92f,
                                                       audio::AudioBus::Sfx);
                        const float sprayRgb[3] = {0.90f, 0.96f, 1.0f};
                        GetParticles().SpawnBurst(bowPos, 48u, sprayRgb, 2.8f, 0.12f, false, 0.95f,
                                                  0.75f, true);
                    }
                }
                // Keep 15-bone captain standing cleanly at the sailboat helm
                if (auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
                    const Vec3 helmPos =
                        bTr->position + Quat::RotateVec(bTr->rotation, {0.0f, 0.88f, -0.10f});
                    pTr->SetPosition(helmPos);
                    pTr->SetRotation(bTr->rotation);
                }
            }
            if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
                kcc->gravity = 0.0f;
                kcc->velocity = {};
                kcc->desiredMoveDir = {};
                kcc->isGrounded = true;
                kcc->isSwimming = false;
            }
        } else if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
            float fwdIn = gp.altForward;
            float rightIn = gp.altRight;
            if (playerControlCam) {
                fwdIn = (std::fabs(gp.wasdForward) > 0.01f) ? gp.wasdForward : gp.altForward;
                rightIn = (std::fabs(gp.wasdRight) > 0.01f) ? gp.wasdRight : gp.altRight;
            }
            if (auto* r = GetRenderer()) {
                const auto f = r->GetCamera().GetForwardDir();
                Vec3 camFwd{f.x, 0.0f, f.z};
                camFwd = Normalize(camFwd, {0.0f, 0.0f, -1.0f});
                Vec3 camRight = Normalize(Cross(camFwd, {0.0f, 1.0f, 0.0f}), {1.0f, 0.0f, 0.0f});
                kcc->desiredMoveDir = camFwd * fwdIn + camRight * rightIn;
            } else {
                kcc->desiredMoveDir = {rightIn, 0.0f, -fwdIn};
            }
            kcc->sprint = gp.sprint;
            if (ConsumeJumpPressed()) {
                kcc->jumpRequested = true;
            }
        }
        // Keep PlayerCharacter Head LookAt IK tracking the live camera position!
        if (auto* anim = world.TryGet<AnimatorComponent>(playerEntity_)) {
            if (auto* r = GetRenderer()) {
                const auto cp = r->GetCamera().GetPosition();
                anim->lookAtTarget = {cp.x, cp.y, cp.z};
            }
        }

        // 3. Gently bob non-physics spawned props above the harbor deck
        for (size_t i = 0; i < spawnedProps_.size(); ++i) {
            if (world.Has<RigidBodyComponent>(spawnedProps_[i])) continue;
            if (auto* tr = world.TryGet<TransformComponent>(spawnedProps_[i])) {
                const float phase = simTime_ * 1.9f + static_cast<float>(i) * 0.9f;
                Vec3 p = tr->position;
                p.y = 1.45f + 0.28f * std::sin(phase);
                tr->SetPosition(p);
            }
        }
    }

    void OnUpdate(World& world, float dtSeconds, const renderer::scene::CameraInputState& camInput,
                  bool uiCapturesMouse) override {
        const bool playMode = !GetEditor().IsEnabled() || GetEditor().IsInPlayMode();
        if (!playMode) {
            // In Editor Edit mode, yield camera freely to mouse/WASD editing unless user toggles orbit
            SetFreeCameraKeyboardEnabled(true);
            return;
        }
        // E16: Tick Harbor Warden XTScript module (zero-compile, sandboxed instruction quota)
        if (GetXtScript().HasFunction("harbor_keeper", "onTick")) {
            const std::vector<script::XtValue> tickArgs = {
                script::XtValue::Number(
                    wardenEntity_.IsValid() ? static_cast<double>(wardenEntity_.Pack()) : 0.0),
                script::XtValue::Number(static_cast<double>(dtSeconds)),
                script::XtValue::Number(static_cast<double>(lastCollectedBeacons_)),
            };
            (void)GetXtScript().CallFunction("harbor_keeper", "onTick", tickArgs);
        }
        SetFreeCameraKeyboardEnabled(!playerControlCam && !sailingBoat);
        // E13: Smooth two-finger pinch-to-zoom / mouse-wheel camera distance zoom
        if (!uiCapturesMouse) {
            const float zDelta = GetGameplayInput().zoomDelta;
            if (std::fabs(zDelta) > 1e-4f) {
                playerCamZoomDist_ =
                    PinchGestureRecognizer::ApplyZoomDelta(playerCamZoomDist_, zDelta, 2.6f, 12.0f);
            }
        }
        if (!uiCapturesMouse && !playerControlCam && !sailingBoat &&
            (camInput.moveForward != 0.0f || camInput.moveRight != 0.0f ||
             camInput.moveUp != 0.0f)) {
            orbitCamera = false;
        }
        if (sailingBoat) {
            hasPlayerCam_ = false;
            if (const auto* bTr = world.TryGet<TransformComponent>(boatEntity_)) {
                if (auto* r = GetRenderer()) {
                    const Vec3 bp = bTr->worldMatrix.ExtractTranslation();
                    Vec3 fwd = Quat::RotateVec(bTr->rotation, {0.0f, 0.0f, 1.0f});
                    fwd.y = 0.0f;
                    fwd = Normalize(fwd, {0.0f, 0.0f, 1.0f});
                    const float boatZoom = std::clamp(playerCamZoomDist_ * 1.45f, 4.5f, 15.0f);
                    const Vec3 desiredEye =
                        bp - fwd * boatZoom + Vec3{0.0f, 1.6f + boatZoom * 0.30f, 0.0f};
                    if (!hasChaseCam_) {
                        chaseCamPos_ = desiredEye;
                        hasChaseCam_ = true;
                    } else {
                        const float alpha = 1.0f - std::exp(-dtSeconds * 5.2f);
                        chaseCamPos_ = Lerp(chaseCamPos_, desiredEye, alpha);
                    }
                    const Vec3 target = bp + fwd * 1.8f + Vec3{0.0f, 1.15f, 0.0f};
                    const Vec3 d = target - chaseCamPos_;
                    const float horiz = std::sqrt(d.x * d.x + d.z * d.z);
                    r->GetCamera().SetPosition(chaseCamPos_.x, chaseCamPos_.y, chaseCamPos_.z);
                    r->GetCamera().SetAngles(std::atan2(d.x, -d.z),
                                             std::atan2(d.y, std::max(horiz, 1e-4f)));
                }
            }
        } else if (playerControlCam) {
            hasChaseCam_ = false;
            if (!uiCapturesMouse && (camInput.rawMouseDx != 0.0f || camInput.rawMouseDy != 0.0f)) {
                playerCamYaw_ -= camInput.rawMouseDx * 0.0045f;
                playerCamPitchOff_ =
                    std::clamp(playerCamPitchOff_ + camInput.rawMouseDy * 0.006f, -1.2f, 2.2f);
            }
            if (const auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
                if (auto* r = GetRenderer()) {
                    // Use FixedClock-interpolated player position (prevents 60Hz/120Hz beat judder)
                    const float interpAlpha =
                        std::clamp(static_cast<float>(GetClock().GetInterpAlpha()), 0.0f, 1.0f);
                    const Vec3 curP = pTr->worldMatrix.ExtractTranslation();
                    const Vec3 rawP = pTr->hasPrevSnapshot
                                          ? Lerp(pTr->prevWorldMatrix.ExtractTranslation(), curP,
                                                 interpAlpha)
                                          : curP;
                    const Vec3 desiredTarget = rawP + Vec3{0.0f, 0.55f, 0.0f};
                    Vec3 desiredEye =
                        desiredTarget + Vec3{std::sin(playerCamYaw_) * playerCamZoomDist_,
                                             0.45f * playerCamZoomDist_ + playerCamPitchOff_,
                                             std::cos(playerCamYaw_) * playerCamZoomDist_};
                    // Keep 3rd-person camera cleanly above sloped hillsides behind the player
                    float camGroundY = 0.0f;
                    Vec3 camGroundN{};
                    if (GetPhysics().SampleTerrainHeight(desiredEye.x, desiredEye.z, camGroundY,
                                                         camGroundN)) {
                        desiredEye.y = std::max(desiredEye.y, camGroundY + 1.25f);
                    }
                    if (!hasPlayerCam_) {
                        playerCamTarget_ = desiredTarget;
                        playerCamEye_ = desiredEye;
                        hasPlayerCam_ = true;
                    } else {
                        // Critically-damped framing: crisp XZ follow, silky damped Y on hills
                        const float kXZ = 1.0f - std::exp(-dtSeconds * 18.0f);
                        const float kY = 1.0f - std::exp(-dtSeconds * 9.5f);
                        const float kEyeXZ = 1.0f - std::exp(-dtSeconds * 16.0f);
                        const float kEyeY = 1.0f - std::exp(-dtSeconds * 9.0f);
                        playerCamTarget_.x = Lerp(playerCamTarget_.x, desiredTarget.x, kXZ);
                        playerCamTarget_.y = Lerp(playerCamTarget_.y, desiredTarget.y, kY);
                        playerCamTarget_.z = Lerp(playerCamTarget_.z, desiredTarget.z, kXZ);
                        playerCamEye_.x = Lerp(playerCamEye_.x, desiredEye.x, kEyeXZ);
                        playerCamEye_.y = Lerp(playerCamEye_.y, desiredEye.y, kEyeY);
                        playerCamEye_.z = Lerp(playerCamEye_.z, desiredEye.z, kEyeXZ);
                    }
                    const Vec3 d = playerCamTarget_ - playerCamEye_;
                    const float horiz = std::sqrt(d.x * d.x + d.z * d.z);
                    r->GetCamera().SetPosition(playerCamEye_.x, playerCamEye_.y, playerCamEye_.z);
                    r->GetCamera().SetAngles(std::atan2(d.x, -d.z),
                                             std::atan2(d.y, std::max(horiz, 1e-4f)));
                }
            }
        } else if (orbitCamera) {
            hasChaseCam_ = false;
            hasPlayerCam_ = false;
            orbitAngle_ += dtSeconds * 0.22f;
            if (auto* r = GetRenderer()) {
                constexpr float kRadius = 12.6f;
                const float cx = std::sin(orbitAngle_) * kRadius;
                const float cz = std::cos(orbitAngle_) * kRadius + 2.2f;
                const float cy = 5.45f + 0.30f * std::sin(orbitAngle_ * 0.7f);
                const float dx = -cx;
                const float dy = 1.35f - cy;
                const float dz = 2.2f - cz;
                const float horiz = std::sqrt(dx * dx + dz * dz);
                const float yaw = std::atan2(dx, -dz);
                const float pitch = std::atan2(dy, std::max(horiz, 1e-4f));
                r->GetCamera().SetPosition(cx, cy, cz);
                r->GetCamera().SetAngles(yaw, pitch);
            }
        }
    }

    void OnBuildPlayHud(World& world, renderer::ui::DebugUiContext& ui,
                        renderer::SceneRenderer& renderer,
                        const BridgeSyncStats& stats) override {
        // Count collectible Sea-Beacons & locate nearest uncollected beacon
        uint32_t collected = 0u;
        uint32_t total = 0u;
        float nearestDist = 1e9f;
        Vec3 playerPos{};
        if (const auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
            playerPos = pTr->worldMatrix.ExtractTranslation();
        }
        world.ForEach<ScriptBehaviorComponent>(
            [&](EntityId eid, const ScriptBehaviorComponent& sb) {
                if (sb.scriptClass != "SeaCrystalCollectible") return;
                ++total;
                if (sb.stateTag != 0) {
                    ++collected;
                } else if (const auto* tr = world.TryGet<TransformComponent>(eid)) {
                    const float d = Length(tr->worldMatrix.ExtractTranslation() - playerPos);
                    if (d < nearestDist) nearestDist = d;
                }
            });

        const auto rStats = renderer.GetLastFrameStats();
        const auto au = GetAudio().GetStats();
        const auto sc = GetScripts().GetStats(&world);
        static const char* kWeatherNames[4] = {
            "SUNSET SWELL", "STORMY NIGHT", "GOLDEN DAWN", "TROPICAL NOON",
        };
        const bool inspShown = !GetEditor().GetHideEditorPanelsInPlayMode();
        const float panelY = inspShown ? 10.0f : 14.0f;
        const float panelX = inspShown ? 372.0f : 14.0f;

        if (ui.BeginPanel("e8_play_hud", "XTENGINE E8 — SUNSET HARBOR", panelX, panelY, 342.0f,
                          296.0f)) {
            char line[128];
            if (total > 0u && collected >= total) {
                std::snprintf(line, sizeof(line), "SEA BEACONS: %u/%u [HARBOR COMPLETE!]",
                              collected, total);
                ui.Label(line, {1.0f, 0.88f, 0.34f, 1.0f});
            } else {
                std::snprintf(line, sizeof(line), "SEA BEACONS: %u/%u  (NEAREST: %.1fM)",
                              collected, total, nearestDist < 1e6f ? nearestDist : 0.0f);
                ui.Label(line, {0.36f, 0.96f, 0.88f, 1.0f});
            }

            const char* modeStr = "ON FOOT (WASD+SPACE)";
            float spd = 0.0f;
            if (sailingBoat) {
                modeStr = "SAILING BOAT (WASD+SHIFT)";
                if (const auto* rb = world.TryGet<RigidBodyComponent>(boatEntity_)) {
                    spd = std::sqrt(rb->linearVelocity.x * rb->linearVelocity.x +
                                    rb->linearVelocity.z * rb->linearVelocity.z);
                }
            } else if (const auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
                if (kcc->isSwimming) modeStr = "SWIMMING IN FFT OCEAN";
                spd = std::sqrt(kcc->velocity.x * kcc->velocity.x +
                                kcc->velocity.z * kcc->velocity.z);
            }
            std::snprintf(line, sizeof(line), "MODE: %s | %.1f M/S", modeStr, spd);
            ui.Label(line, {0.96f, 0.86f, 0.52f, 1.0f});

            float sunElev = 7.5f;
            bool dayCycle = false;
            if (const auto* at = world.TryGet<AtmosphereComponent>(atmosphereEntity_)) {
                sunElev = at->sunElevationDeg;
                dayCycle = at->timeOfDayCycle;
            }
            std::snprintf(line, sizeof(line), "%s | SUN:%.0fDEG | CYCLE:%s",
                          kWeatherNames[weatherPreset % 4u], sunElev, dayCycle ? "ON" : "OFF");
            ui.Label(line, {0.76f, 0.88f, 0.98f, 1.0f});

            std::snprintf(line, sizeof(line), "GPU:%.2fMS | SLOTS:%u | AUD:%s %uV | SO:v%u",
                          rStats.gpuTotalMs, stats.activeMeshInstances, au.backendName.c_str(),
                          au.activeVoices, sc.moduleVersion);
            ui.Label(line, {0.66f, 0.94f, 0.72f, 1.0f});

            ui.Separator();

            const int r1 = ui.ButtonRow2(
                "hud_boat", sailingBoat ? "DISEMBARK (E)" : "BOARD BOAT (E)", sailingBoat,
                "hud_cam", playerControlCam ? "FREE CAM (C)" : "3RD CAM (C)", playerControlCam);
            if (r1 == 1) {
                ToggleBoardBoat(world);
            } else if (r1 == 2) {
                if (sailingBoat) ToggleBoardBoat(world);
                playerControlCam = !playerControlCam;
                orbitCamera = false;
                SetFreeCameraKeyboardEnabled(!playerControlCam);
            }

            const int r2 = ui.ButtonRow2("hud_day", dayCycle ? "PAUSE DAY (T)" : "DAY CYCLE (T)",
                                         dayCycle, "hud_wx", "WEATHER (N)", false);
            if (r2 == 1) {
                if (auto* at = world.TryGet<AtmosphereComponent>(atmosphereEntity_)) {
                    at->timeOfDayCycle = !at->timeOfDayCycle;
                    at->timeOfDaySpeed = 8.0f;
                    at->dirty = true;
                }
            } else if (r2 == 2) {
                ApplyWeatherPreset(world, weatherPreset + 1u);
            }

            const int r3 = ui.ButtonRow2("hud_ed", "3D EDITOR (P)", false, "hud_insp",
                                         inspShown ? "HIDE INSPECTOR" : "INSPECTOR", inspShown);
            if (r3 == 1) {
                if (auto* r = GetRenderer()) {
                    (void)GetEditor().ExitPie(world, GetBridge(), *r, &GetAssets(), &ui);
                }
            } else if (r3 == 2) {
                GetEditor().SetHideEditorPanelsInPlayMode(inspShown);
            }

            const int r4 = ui.ButtonRow2("hud_crate", "DROP CRATE (B)", false, "hud_mute",
                                         au.masterMuted ? "UNMUTE (M)" : "MUTE (M)",
                                         au.masterMuted);
            if (r4 == 1) SpawnPhysicsCrate(world);
            if (r4 == 2) (void)GetAudio().ToggleMasterMute();
        }
        ui.EndPanel();

        // Android touchscreen ergonomic bottom-right action pad (right thumb: JUMP / WAVE / BOAT)
        if (IsAndroidNativeWindow()) {
            const rhi::Extent2D fb = GetFramebufferExtent();
            const float fbW = static_cast<float>(fb.width);
            const float fbH = static_cast<float>(fb.height);
            const float padW = 198.0f;
            const float padH = 148.0f;
            const float padX = std::max(370.0f, fbW - padW - 18.0f);
            const float padY = std::max(14.0f, fbH - padH - 18.0f);
            if (ui.BeginPanel("e8_touch_pad", "TOUCH CONTROLS", padX, padY, padW, padH)) {
                ui.Label("L-STICK:MOVE | DRAG:LOOK", {0.72f, 0.88f, 0.96f, 1.0f});
                const int ta1 = ui.ButtonRow2(
                    "touch_jump", sailingBoat ? "BOOST" : "JUMP", true,
                    "touch_boat", sailingBoat ? "DISEMBARK" : "SAIL BOAT", sailingBoat);
                if (ta1 == 1) {
                    TriggerJump();
                } else if (ta1 == 2) {
                    ToggleBoardBoat(world);
                }
                const int ta2 = ui.ButtonRow2("touch_wave", "WAVE", false, "touch_crate",
                                              "+CRATE", false);
                if (ta2 == 1) {
                    if (auto* anim = world.TryGet<AnimatorComponent>(playerEntity_)) {
                        const bool on = anim->upperBodyWaveWeight <= 0.5f;
                        anim->upperBodyWaveWeight = on ? 1.0f : 0.0f;
                        ui.ShowToast(on ? "WAVE MASK: ON" : "WAVE MASK: OFF", 1.5f);
                    }
                } else if (ta2 == 2) {
                    SpawnPhysicsCrate(world);
                }
            }
            ui.EndPanel();
        }
    }

    bool OnBuildFlexUi(World& world, ui::SdfFontAtlas& font, float viewportW, float viewportH,
                       const ui::UiPointerState& pointer,
                       std::vector<renderer::passes::HudVertex>& outOverlayVerts) override {
        if (viewportW < 420.0f || viewportH < 240.0f) return false;

        uint32_t collected = 0u;
        uint32_t total = 0u;
        world.ForEach<ScriptBehaviorComponent>(
            [&](EntityId, const ScriptBehaviorComponent& sb) {
                if (sb.scriptClass != "SeaCrystalCollectible") return;
                ++total;
                if (sb.stateTag != 0) ++collected;
            });
        // E13 + E15: Tactile haptic feedback & atomic AutoSave (Slot 0) when collecting a Sea Beacon
        if (collected > lastCollectedBeacons_) {
            (void)TriggerHaptic(HapticPattern::BeaconCollect);
            lastCollectedBeacons_ = collected;
            SaveGameToSlot(world, streaming::SaveGameManager::kAutoSaveSlot, true);
        } else {
            lastCollectedBeacons_ = collected;
        }

        const ui::SafeAreaInsets safe{16.0f, 14.0f, 16.0f, 16.0f};
        bool captured = false;
        std::vector<std::string> clicked;

        // E13: 一键沉浸纯净观景模式 — 仅保留底部居中极简半透明展开胶囊
        if (GetHudCollapse().IsImmersive()) {
            auto pill = ui::UiCanvas::MakePanel("e13_restore_pill", ui::FlexDirection::Row,
                                                {0.04f, 0.08f, 0.14f, 0.56f}, 8.0f, 6.0f, 6.0f);
            pill.interactive = true;
            pill.style.anchor = ui::FlexAnchor::BottomCenter;
            pill.style.borderColor = {0.38f, 0.84f, 0.98f, 0.60f};
            pill.AddChild(ui::UiCanvas::MakeButton("btn_restore_hud",
                                                   chineseUi_ ? "展开界面  (HUD)" : "SHOW HUD",
                                                   15.0f, {0.12f, 0.24f, 0.36f, 0.78f}));
            ui::UiCanvas::EvaluateAndEmit(pill, font, viewportW, viewportH, safe, pointer,
                                          outOverlayVerts, &clicked, &captured);
            for (const auto& cid : clicked) {
                if (cid == "btn_restore_hud") {
                    ToggleImmersiveHud();
                }
            }
            return captured;
        }

        // 1. 底部居中弹性 Flex 双语 HUD（TrueType SDF 中英矢量字体 + 安全区适配 + 单 DrawCall 合批）
        auto bar = ui::UiCanvas::MakePanel("e12_flex_bar", ui::FlexDirection::Column,
                                           {0.05f, 0.09f, 0.16f, 0.84f}, 14.0f, 9.0f, 6.0f);
        bar.interactive = true;
        bar.style.anchor = ui::FlexAnchor::BottomCenter;
        bar.style.minWidth = std::min(480.0f, viewportW * 0.62f);
        bar.style.borderColor = {0.98f, 0.72f, 0.30f, 0.78f};

        auto topRow = ui::UiCanvas::MakePanel("e12_top_row", ui::FlexDirection::Row,
                                              {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
        topRow.style.borderWidth = 0.0f;
        topRow.style.align = ui::FlexAlign::Center;
        topRow.style.justify = ui::FlexJustify::SpaceBetween;

        char titleBuf[160];
        if (chineseUi_) {
            std::snprintf(titleBuf, sizeof(titleBuf), "日落海岛港口  |  信标 %u/%u  |  灯笼 %u",
                          collected, total, spawnedLanternCount_);
        } else {
            std::snprintf(titleBuf, sizeof(titleBuf),
                          "SUNSET HARBOR  |  BEACONS %u/%u  |  LANTERNS %u", collected, total,
                          spawnedLanternCount_);
        }
        auto titleLbl = ui::UiCanvas::MakeLabel("e12_title", titleBuf, 18.0f,
                                                {1.0f, 0.92f, 0.68f, 1.0f});
        titleLbl.style.flexGrow = 1.0f;
        topRow.AddChild(std::move(titleLbl));

        auto btnLang = ui::UiCanvas::MakeButton("btn_lang", chineseUi_ ? "EN" : "中文", 15.0f,
                                                {0.16f, 0.28f, 0.44f, 0.92f});
        auto btnTalk = ui::UiCanvas::MakeButton(
            "btn_talk_warden", chineseUi_ ? "对话" : "TALK", 15.0f,
            GetDialogue().IsOpen() ? ui::UiColor{0.52f, 0.36f, 0.14f, 0.96f}
                                   : ui::UiColor{0.28f, 0.34f, 0.16f, 0.94f});
        auto btnSpawn = ui::UiCanvas::MakeButton(
            "btn_prefab_spawn", chineseUi_ ? "+灯笼" : "+PREFAB", 15.0f,
            {0.22f, 0.34f, 0.24f, 0.94f});
        auto btnClean = ui::UiCanvas::MakeButton("btn_immersive", chineseUi_ ? "沉浸" : "CLEAN",
                                                 15.0f, {0.14f, 0.30f, 0.34f, 0.94f});
        auto btnMenu = ui::UiCanvas::MakeButton("btn_pause_menu", chineseUi_ ? "菜单" : "MENU",
                                                15.0f, {0.34f, 0.22f, 0.16f, 0.94f});
        topRow.AddChild(std::move(btnLang));
        topRow.AddChild(std::move(btnTalk));
        topRow.AddChild(std::move(btnSpawn));
        topRow.AddChild(std::move(btnClean));
        topRow.AddChild(std::move(btnMenu));
        bar.AddChild(std::move(topRow));

        const float frac =
            (total > 0u) ? (static_cast<float>(collected) / static_cast<float>(total)) : 0.0f;
        auto prog = ui::UiCanvas::MakeProgressBar("e12_beacon_prog", frac, 8.0f,
                                                  {0.98f, 0.76f, 0.28f, 0.96f});
        bar.AddChild(std::move(prog));

        ui::UiCanvas::EvaluateAndEmit(bar, font, viewportW, viewportH, safe, pointer,
                                      outOverlayVerts, &clicked, &captured);

        // 1b. E16: 右上/顶部轻量化任务追踪徽章（显示当前主线委托进度，单 DrawCall 合批）
        if (const auto* q = GetQuests().GetTrackedQuest()) {
            auto qPanel = ui::UiCanvas::MakePanel("e16_quest_tracker", ui::FlexDirection::Column,
                                                  {0.05f, 0.09f, 0.16f, 0.80f}, 12.0f, 8.0f, 4.0f);
            qPanel.interactive = false;
            qPanel.style.anchor = ui::FlexAnchor::TopRight;
            qPanel.style.minWidth = 260.0f;
            qPanel.style.borderColor = (q->state == gameplay::QuestState::Completed)
                                           ? ui::UiColor{0.34f, 0.92f, 0.54f, 0.85f}
                                           : ui::UiColor{0.98f, 0.78f, 0.32f, 0.82f};
            const std::string qTitle =
                (chineseUi_ ? "委托: " : "QUEST: ") +
                (chineseUi_ ? q->def.titleZh : q->def.titleEn);
            qPanel.AddChild(ui::UiCanvas::MakeLabel("qt_title", qTitle, 14.5f,
                                                    {1.0f, 0.90f, 0.56f, 1.0f}));
            char qSub[192];
            if (q->state == gameplay::QuestState::NotStarted) {
                std::snprintf(qSub, sizeof(qSub), "%s",
                              chineseUi_ ? "点击「对话」或按 X 与港口守望者交谈"
                                         : "Click TALK or press X to speak with Warden");
            } else if (q->state == gameplay::QuestState::Completed) {
                std::snprintf(qSub, sizeof(qSub), "%s",
                              chineseUi_ ? "已完成！日落港航道已重现光明"
                                         : "COMPLETED! Sunset Harbor shines bright");
            } else if (const auto* st = q->GetCurrentStage(); st && !st->objectives.empty()) {
                const auto& ob = st->objectives.front();
                std::snprintf(qSub, sizeof(qSub), "%s (%d/%d)",
                              (chineseUi_ ? ob.titleZh : ob.titleEn).c_str(), ob.currentCount,
                              ob.targetCount);
            } else {
                std::snprintf(qSub, sizeof(qSub), "%s", chineseUi_ ? "进行中" : "In Progress");
            }
            qPanel.AddChild(ui::UiCanvas::MakeLabel("qt_obj", qSub, 13.5f,
                                                    {0.76f, 0.94f, 0.98f, 1.0f}));
            bool qCap = false;
            ui::UiCanvas::EvaluateAndEmit(qPanel, font, viewportW, viewportH, safe, pointer,
                                          outOverlayVerts, nullptr, &qCap);
        }

        // 1c. E16: 中英分支 NPC 对话气泡（位于底部 HUD 上方，支持触屏点选与键盘 1..4）
        if (GetDialogue().IsOpen() && !pauseMenuOpen_) {
            const bool dlgCap = GetDialogue().BuildFlexUi(
                font, viewportW, viewportH, pointer, chineseUi_, &GetQuests(), outOverlayVerts,
                [this](const gameplay::DialogueActionEvent& ev) {
                    InvokeDialogueScriptAction(ev);
                });
            captured = captured || dlgCap;
        }

        // 2. 居中双语暂停、多槽位原子存档、预制体工坊与 E13/E15 实机调优面板（Flex 弹性列布局）
        if (pauseMenuOpen_) {
            auto menu = ui::UiCanvas::MakePanel("e12_pause_menu", ui::FlexDirection::Column,
                                                {0.04f, 0.07f, 0.13f, 0.94f}, 16.0f, 12.0f, 7.0f);
            menu.interactive = true;
            menu.style.anchor = ui::FlexAnchor::Center;
            menu.style.minWidth = std::min(480.0f, viewportW - 44.0f);
            menu.style.borderWidth = 2.0f;
            menu.style.borderColor = {0.32f, 0.84f, 0.98f, 0.85f};

            auto hdr = ui::UiCanvas::MakeLabel(
                "menu_hdr",
                chineseUi_ ? "日落海岛 · 存档 / 分区流式 / 实机调优 (E12-E15)"
                           : "SUNSET HARBOR · SAVES / STREAMING / POLISH (E12-E15)",
                18.5f, {1.0f, 0.90f, 0.56f, 1.0f});
            hdr.style.centerText = true;
            menu.AddChild(std::move(hdr));

            const auto fs = font.GetStats();
            const auto pc = GetPipelineCacheReport();
            const auto fp = GetFramePacer().GetStats();
            const auto drs = GetRenderer() ? GetRenderer()->GetDrsTelemetry()
                                           : renderer::SceneRenderer::DrsTelemetry{};
            const auto wp = GetWorldPartition().GetStats();
            const auto paks = GetVfs().GetMountedPaks();
            const uint64_t rssMb = ReadProcessRssKb() / 1024u;

            char statBuf[200];
            if (chineseUi_) {
                std::snprintf(statBuf, sizeof(statBuf),
                              "缓存:%s | DRS:%s(%d%%) %uHz | 分区:%u/%u(HLOD %u) | %s | %lluMB",
                              pc.StateLabel(), drs.enabled ? "开" : "关",
                              static_cast<int>(drs.currentScale * 100.0f + 0.5f),
                              fp.targetRefreshHz, wp.loadedCells, wp.totalCells, wp.hlodProxyCells,
                              paks.empty() ? "散文件" : "PAK",
                              static_cast<unsigned long long>(rssMb));
            } else {
                std::snprintf(statBuf, sizeof(statBuf),
                              "PC:%s | DRS:%s(%d%%) %uHz | WP:%u/%u(HLOD %u) | %s | %lluMB | SDF:%u",
                              pc.StateLabel(), drs.enabled ? "ON" : "OFF",
                              static_cast<int>(drs.currentScale * 100.0f + 0.5f),
                              fp.targetRefreshHz, wp.loadedCells, wp.totalCells, wp.hlodProxyCells,
                              paks.empty() ? "LOOSE" : "XTPAK",
                              static_cast<unsigned long long>(rssMb), fs.activeGlyphs);
            }
            menu.AddChild(ui::UiCanvas::MakeLabel("menu_sdf_stat", statBuf, 13.5f,
                                                  {0.62f, 0.92f, 0.96f, 1.0f}));

            menu.AddChild(ui::UiCanvas::MakeButton(
                "menu_resume", chineseUi_ ? "继续探索  (RESUME)" : "RESUME EXPLORATION", 15.5f,
                {0.14f, 0.36f, 0.44f, 0.95f}));

            // E15: Multi-Slot Atomic Save / Load (Slot 0 AutoSave + Slots 1..3 Manual)
            const auto& slots = GetSaveGame().GetCachedSlots();
            auto slotRow = ui::UiCanvas::MakePanel("menu_save_slots", ui::FlexDirection::Row,
                                                   {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 6.0f);
            slotRow.style.borderWidth = 0.0f;
            for (uint32_t s = 0u; s < streaming::SaveGameManager::kSlotCount; ++s) {
                const bool sel = (selectedSaveSlot_ == s);
                const bool hasValid = slots[s].exists && slots[s].valid;
                char sLbl[48];
                if (s == 0u) {
                    std::snprintf(sLbl, sizeof(sLbl), "%s%s",
                                  chineseUi_ ? "自动" : "AUTO", hasValid ? " *" : "");
                } else {
                    std::snprintf(sLbl, sizeof(sLbl), "%s%u%s",
                                  chineseUi_ ? "槽" : "S", s, hasValid ? " *" : "");
                }
                const ui::UiColor bg = sel ? ui::UiColor{0.52f, 0.36f, 0.14f, 0.96f}
                                           : (hasValid ? ui::UiColor{0.16f, 0.28f, 0.38f, 0.94f}
                                                       : ui::UiColor{0.12f, 0.16f, 0.24f, 0.90f});
                auto btnS = ui::UiCanvas::MakeButton("menu_slot_" + std::to_string(s), sLbl, 14.0f,
                                                     bg);
                btnS.style.flexGrow = 1.0f;
                slotRow.AddChild(std::move(btnS));
            }
            menu.AddChild(std::move(slotRow));

            const auto& curMeta = slots[selectedSaveSlot_];
            char slotInfo[192];
            if (curMeta.exists && curMeta.valid) {
                if (chineseUi_) {
                    std::snprintf(slotInfo, sizeof(slotInfo),
                                  "槽位%u: %s | 信标 %u/%u | %s | %.1fKB",
                                  selectedSaveSlot_, curMeta.timestampIso.c_str(),
                                  curMeta.collectedBeacons, curMeta.totalBeacons,
                                  curMeta.weatherName.c_str(),
                                  static_cast<double>(curMeta.fileBytes) / 1024.0);
                } else {
                    std::snprintf(slotInfo, sizeof(slotInfo),
                                  "Slot %u: %s | Beacons %u/%u | %s | %.1fKB",
                                  selectedSaveSlot_, curMeta.timestampIso.c_str(),
                                  curMeta.collectedBeacons, curMeta.totalBeacons,
                                  curMeta.weatherName.c_str(),
                                  static_cast<double>(curMeta.fileBytes) / 1024.0);
                }
            } else if (curMeta.exists && !curMeta.valid) {
                std::snprintf(slotInfo, sizeof(slotInfo),
                              chineseUi_ ? "槽位%u: 存档校验失败 (CRC32损坏)"
                                         : "Slot %u: CORRUPT SAVE (CRC32 FAILED)",
                              selectedSaveSlot_);
            } else {
                std::snprintf(slotInfo, sizeof(slotInfo),
                              chineseUi_ ? "槽位%u: 空槽位 (点击下方原子存档)"
                                         : "Slot %u: EMPTY (click Save below)",
                              selectedSaveSlot_);
            }
            menu.AddChild(ui::UiCanvas::MakeLabel(
                "menu_slot_info", slotInfo, 13.5f,
                (curMeta.exists && !curMeta.valid) ? ui::UiColor{0.98f, 0.45f, 0.38f, 1.0f}
                                                   : ui::UiColor{0.92f, 0.88f, 0.70f, 1.0f}));

            auto saveActRow = ui::UiCanvas::MakePanel("menu_save_act", ui::FlexDirection::Row,
                                                      {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
            saveActRow.style.borderWidth = 0.0f;
            auto bSave = ui::UiCanvas::MakeButton(
                "menu_save_slot", chineseUi_ ? "原子存档  (SAVE)" : "ATOMIC SAVE", 14.5f,
                {0.18f, 0.40f, 0.26f, 0.95f});
            bSave.style.flexGrow = 1.0f;
            auto bLoad = ui::UiCanvas::MakeButton(
                "menu_load_slot", chineseUi_ ? "读取存档  (LOAD)" : "LOAD SLOT", 14.5f,
                {0.26f, 0.30f, 0.46f, 0.95f});
            bLoad.style.flexGrow = 1.0f;
            saveActRow.AddChild(std::move(bSave));
            saveActRow.AddChild(std::move(bLoad));
            menu.AddChild(std::move(saveActRow));

            auto e13Row = ui::UiCanvas::MakePanel("menu_e13_row", ui::FlexDirection::Row,
                                                  {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
            e13Row.style.borderWidth = 0.0f;
            char hzLabel[64];
            std::snprintf(hzLabel, sizeof(hzLabel),
                          chineseUi_ ? "帧率: %uHz" : "PACING: %uHz", fp.targetRefreshHz);
            auto bHz = ui::UiCanvas::MakeButton("menu_cycle_hz", hzLabel, 14.5f,
                                                {0.18f, 0.30f, 0.44f, 0.95f});
            bHz.style.flexGrow = 1.0f;
            auto bDrs = ui::UiCanvas::MakeButton(
                "menu_toggle_drs",
                chineseUi_ ? (drs.enabled ? "DRS: 开启" : "DRS: 关闭")
                           : (drs.enabled ? "DRS: ON" : "DRS: OFF"),
                14.5f,
                drs.enabled ? ui::UiColor{0.16f, 0.38f, 0.30f, 0.95f}
                            : ui::UiColor{0.24f, 0.24f, 0.32f, 0.95f});
            bDrs.style.flexGrow = 1.0f;
            e13Row.AddChild(std::move(bHz));
            e13Row.AddChild(std::move(bDrs));
            menu.AddChild(std::move(e13Row));

            auto prefabRow = ui::UiCanvas::MakePanel("menu_prefab_row", ui::FlexDirection::Row,
                                                     {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
            prefabRow.style.borderWidth = 0.0f;
            auto bLantern = ui::UiCanvas::MakeButton(
                "menu_spawn_lantern", chineseUi_ ? "+港口灯笼" : "+LANTERN", 14.5f,
                {0.20f, 0.36f, 0.24f, 0.95f});
            bLantern.style.flexGrow = 1.0f;
            auto bSync = ui::UiCanvas::MakeButton(
                "menu_sync_proto", chineseUi_ ? "同步灯笼原型" : "SYNC PROTOTYPE", 14.5f,
                {0.30f, 0.26f, 0.42f, 0.95f});
            bSync.style.flexGrow = 1.0f;
            prefabRow.AddChild(std::move(bLantern));
            prefabRow.AddChild(std::move(bSync));
            menu.AddChild(std::move(prefabRow));

            // E18 / M28: 128-Lantern ReSTIR DI Night Festival + Zero-Dependency LAN Multiplayer Host
            auto e18Row = ui::UiCanvas::MakePanel("menu_e18_row", ui::FlexDirection::Row,
                                                  {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
            e18Row.style.borderWidth = 0.0f;
            auto bFest = ui::UiCanvas::MakeButton(
                "menu_lantern_festival",
                chineseUi_
                    ? (lanternFestivalActive_ ? "百灯港夜: 开启" : "百灯港夜 (M28)")
                    : (lanternFestivalActive_ ? "128 LANTERNS: ON" : "128 LANTERNS (M28)"),
                14.5f,
                lanternFestivalActive_ ? ui::UiColor{0.58f, 0.36f, 0.10f, 0.96f}
                                       : ui::UiColor{0.26f, 0.24f, 0.36f, 0.95f});
            bFest.style.flexGrow = 1.0f;
            const auto netSt = GetNetSession().GetStats();
            char lanLbl[64]{};
            if (netSt.role == net::NetRole::Host) {
                std::snprintf(lanLbl, sizeof(lanLbl),
                              chineseUi_ ? "联机房主 (%u人)" : "LAN HOST (%uP)",
                              netSt.connectedPeerCount + 1u);
            } else {
                std::snprintf(lanLbl, sizeof(lanLbl), "%s",
                              chineseUi_ ? "局域网开房 :7777" : "LAN HOST :7777");
            }
            auto bLan = ui::UiCanvas::MakeButton(
                "menu_lan_host", lanLbl, 14.5f,
                netSt.role == net::NetRole::Host ? ui::UiColor{0.14f, 0.44f, 0.32f, 0.96f}
                                                 : ui::UiColor{0.20f, 0.28f, 0.42f, 0.95f});
            bLan.style.flexGrow = 1.0f;
            e18Row.AddChild(std::move(bFest));
            e18Row.AddChild(std::move(bLan));
            menu.AddChild(std::move(e18Row));

            auto bottomRow = ui::UiCanvas::MakePanel("menu_bottom_row", ui::FlexDirection::Row,
                                                     {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
            bottomRow.style.borderWidth = 0.0f;
            auto bImm = ui::UiCanvas::MakeButton(
                "menu_immersive", chineseUi_ ? "沉浸模式" : "CLEAN VIEW", 14.5f,
                {0.14f, 0.30f, 0.36f, 0.95f});
            bImm.style.flexGrow = 1.0f;
            auto bLang = ui::UiCanvas::MakeButton(
                "menu_toggle_lang", chineseUi_ ? "语言: EN" : "LANG: 中文", 14.5f,
                {0.18f, 0.24f, 0.36f, 0.95f});
            bLang.style.flexGrow = 1.0f;
            bottomRow.AddChild(std::move(bImm));
            bottomRow.AddChild(std::move(bLang));
            menu.AddChild(std::move(bottomRow));

            bool menuCap = false;
            ui::UiCanvas::EvaluateAndEmit(menu, font, viewportW, viewportH, safe, pointer,
                                          outOverlayVerts, &clicked, &menuCap);
            captured = captured || menuCap;
        }

        for (const auto& cid : clicked) {
            if (cid == "btn_lang" || cid == "menu_toggle_lang") {
                chineseUi_ = !chineseUi_;
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "btn_talk_warden") {
                if (GetDialogue().IsOpen()) {
                    GetDialogue().Close();
                } else {
                    pauseMenuOpen_ = false;
                    OpenWardenDialogue(world);
                }
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "btn_pause_menu" || cid == "menu_resume") {
                pauseMenuOpen_ = !pauseMenuOpen_;
                if (pauseMenuOpen_) {
                    (void)GetSaveGame().InspectAllSlots(GetVfs());
                }
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "menu_slot_0") {
                selectedSaveSlot_ = 0u;
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "menu_slot_1") {
                selectedSaveSlot_ = 1u;
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "menu_slot_2") {
                selectedSaveSlot_ = 2u;
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "menu_slot_3") {
                selectedSaveSlot_ = 3u;
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "menu_save_slot") {
                SaveGameToSlot(world, selectedSaveSlot_, false);
            } else if (cid == "menu_load_slot") {
                LoadGameFromSlot(world, selectedSaveSlot_);
            } else if (cid == "btn_immersive" || cid == "menu_immersive") {
                pauseMenuOpen_ = false;
                ToggleImmersiveHud();
            } else if (cid == "menu_cycle_hz") {
                const uint32_t nextHz = GetFramePacer().CycleRefreshHz();
                SetTargetRefreshHz(nextHz);
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "menu_toggle_drs") {
                if (auto* r = GetRenderer()) {
                    const bool nextDrs = !r->GetDrsTelemetry().enabled;
                    r->SetDynamicResolutionEnabled(nextDrs);
                    r->SetDrsBudget(GetFramePacer().GetRecommendedDrsBudgetMs(), 0.70f);
                    (void)TriggerHaptic(HapticPattern::LightTap);
                }
            } else if (cid == "btn_prefab_spawn" || cid == "menu_spawn_lantern") {
                SpawnHarborLanternPrefab(world);
            } else if (cid == "menu_sync_proto") {
                SyncHarborLanternPrototype(world);
            } else if (cid == "menu_lantern_festival") {
                ToggleLanternFestival(world);
                (void)TriggerHaptic(HapticPattern::LightTap);
            } else if (cid == "menu_lan_host") {
                ToggleLanHost(world);
                (void)TriggerHaptic(HapticPattern::LightTap);
            }
        }
        return captured;
    }

    void ToggleLanternFestival(World& world) {
        if (lanternFestivalActive_) {
            for (EntityId eid : festivalLanterns_) {
                if (world.IsAlive(eid)) world.DestroyEntity(eid);
            }
            festivalLanterns_.clear();
            lanternFestivalActive_ = false;
            ApplyWeatherPreset(world, 0u);  // Back to Golden Sunset
            GetDebugUi().ShowToast("128-LANTERN FESTIVAL: OFF", 2.0f, false);
            return;
        }
        // Spawn 116 festive golden/amber/cyan lanterns around pier, shoreline & harbor arches (128+ total lights!)
        festivalLanterns_.clear();
        festivalLanterns_.reserve(116u);
        for (uint32_t i = 0u; i < 116u; ++i) {
            const float ring = static_cast<float>(i % 4u);
            const float ang = static_cast<float>(i) * (6.2831853f / 29.0f) + ring * 0.21f;
            const float rad = 5.5f + ring * 4.2f + 1.1f * std::sin(ang * 3.0f);
            const float lx = std::cos(ang) * rad;
            const float lz = std::sin(ang) * rad;
            const float ly = 1.65f + 0.65f * std::fmod(static_cast<float>(i) * 0.37f, 2.2f);
            const EntityId le = world.CreateEntity("FestivalLantern_" + std::to_string(i));
            auto& lTr = world.Emplace<TransformComponent>(le);
            lTr.SetPosition({lx, ly, lz});
            lTr.SetUniformScale(1.0f);
            auto& lt = world.Emplace<LightComponent>(le);
            lt.kind = LightComponent::Kind::Point;
            if (i % 5u == 0u) {
                lt.color[0] = 0.25f; lt.color[1] = 0.88f; lt.color[2] = 1.0f;
            } else if (i % 3u == 0u) {
                lt.color[0] = 1.0f; lt.color[1] = 0.45f; lt.color[2] = 0.20f;
            } else {
                lt.color[0] = 1.0f; lt.color[1] = 0.78f; lt.color[2] = 0.36f;
            }
            lt.intensity = 6.2f;
            lt.range = 8.5f;
            lt.enabled = true;
            festivalLanterns_.push_back(le);
        }
        lanternFestivalActive_ = true;
        // Shift atmosphere to starry Harbor Night so M28 ReSTIR DI multi-lantern soft shadows shine!
        if (auto* atmo = world.TryGet<AtmosphereComponent>(atmosphereEntity_)) {
            atmo->sunElevationDeg = -4.0f;
            atmo->dirty = true;
        }
        const bool rtActive = GetRenderer() && GetRenderer()->IsRestirDiActive();
        GetDebugUi().ShowToast(rtActive ? "M28 RESTIR DI: 128-LANTERN NIGHT ACTIVE"
                                        : "128-LANTERN NIGHT (CLUSTERED FALLBACK)",
                               2.6f, false);
    }

    void ToggleLanHost(World& world) {
        if (GetNetSession().IsActive()) {
            GetNetSession().Stop(&world);
            GetDebugUi().ShowToast("LAN MULTIPLAYER STOPPED", 2.0f, false);
            return;
        }
        net::NetSessionConfig cfg{};
        cfg.maxClients = 4u;
        cfg.snapshotRateHz = 20.0f;
        cfg.localPlayerName = "HarborHost";
        auto udp = std::make_unique<net::PosixUdpTransport>();
        if (GetNetSession().StartHost(std::move(udp), 7777u, cfg)) {
            if (world.IsAlive(playerEntity_)) {
                GetNetSession().RegisterReplicatedEntity(world, playerEntity_, 0u, "player");
            }
            if (world.IsAlive(boatEntity_)) {
                GetNetSession().RegisterReplicatedEntity(world, boatEntity_, 0u, "boat");
            }
            GetDebugUi().ShowToast("LAN HOST READY ON UDP :7777 (2-4 PLAYERS)", 2.6f, false);
        } else {
            GetDebugUi().ShowToast("FAILED TO BIND UDP :7777", 2.4f, true);
        }
    }

    void SpawnHarborLanternPrefab(World& world) {
        const std::string prefabPath = "assets://assets/prefabs/harbor_lantern.prefab.json";
        assets::PrefabAsset lantern{};
        std::string err;
        if (!assets::LoadPrefabFromVfs(GetVfs(), prefabPath, lantern, &err)) {
            GetDebugUi().ShowToast(("PREFAB LOAD ERR: " + err).c_str(), 2.2f, true);
            return;
        }

        Vec3 spawnPos{2.5f + static_cast<float>(spawnedLanternCount_ % 5u) * 1.4f, 1.38f, -1.8f};
        if (const auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
            const Vec3 pp = pTr->worldMatrix.ExtractTranslation();
            const float angle = 0.65f * static_cast<float>(spawnedLanternCount_);
            spawnPos = {pp.x + std::cos(angle) * 2.2f, pp.y + 0.35f, pp.z + std::sin(angle) * 2.2f};
        }

        // 每个实例赋予独特的灯柱颜色反射覆写（验证 ENG-C-14 原型同步时覆写 100% 保留）
        static const float kPostPalette[4][3] = {
            {0.42f, 0.28f, 0.16f},
            {0.20f, 0.34f, 0.44f},
            {0.38f, 0.22f, 0.28f},
            {0.24f, 0.38f, 0.26f},
        };
        const auto& col = kPostPalette[spawnedLanternCount_ % 4u];
        char ovBuf[160];
        std::snprintf(ovBuf, sizeof(ovBuf),
                      "{\"MeshRendererComponent\":{\"color\":[%.2f,%.2f,%.2f,1.0]}}", col[0],
                      col[1], col[2]);

        const EntityId root =
            assets::InstantiatePrefab(world, lantern, prefabPath, spawnPos, ovBuf);
        if (root != kInvalidEntity) {
            ++spawnedLanternCount_;
            (void)TriggerHaptic(HapticPattern::LightTap);
            GetDebugUi().ShowToast(
                chineseUi_ ? "SPAWNED HARBOR LANTERN (.prefab.json)" : "SPAWNED HARBOR LANTERN",
                1.8f, false);
        }
    }

    void SyncHarborLanternPrototype(World& world) {
        const std::string prefabPath = "assets://assets/prefabs/harbor_lantern.prefab.json";
        assets::PrefabAsset proto{};
        if (!assets::LoadPrefabFromVfs(GetVfs(), prefabPath, proto)) {
            GetDebugUi().ShowToast("HARBOR LANTERN PREFAB NOT FOUND", 2.0f, true);
            return;
        }
        // 在原型上轮换灯光亮度并广播至全部场景实例，同时保留每盏灯笼的位置与自定义灯柱色彩覆写
        protoSyncToggle_ = !protoSyncToggle_;
        const float newIntensity = protoSyncToggle_ ? 16.5f : 10.5f;
        if (proto.nodes.size() >= 2u) {
            for (auto& [compName, compJson] : proto.nodes[1].components) {
                if (compName == "LightComponent") {
                    char lbuf[256];
                    std::snprintf(lbuf, sizeof(lbuf),
                                  "{\"kind\":0,\"color\":[1.0,%.2f,%.2f],\"intensity\":%.1f,"
                                  "\"range\":16.0,\"innerConeDeg\":25,\"outerConeDeg\":45,\"enabled\":true}",
                                  protoSyncToggle_ ? 0.86f : 0.74f,
                                  protoSyncToggle_ ? 0.56f : 0.34f, newIntensity);
                    compJson = lbuf;
                }
            }
        }
        const uint32_t synced = assets::SyncPrototypeToWorld(world, proto, prefabPath);
        char msg[96];
        std::snprintf(msg, sizeof(msg), "SYNCED %u PREFAB NODES (OVERRIDES KEPT)", synced);
        GetDebugUi().ShowToast(msg, 2.2f, false);
    }

    void OnBuildUi(World& world, renderer::ui::DebugUiContext& ui,
                   renderer::SceneRenderer& renderer,
                   const BridgeSyncStats& stats) override {
        const auto rStats = renderer.GetLastFrameStats();
        const auto aStats = GetAssets().GetStats();
        if (ui.BeginPanel("e1_world", "XTENGINE E2 WORLD", 14.0f, 266.0f, 344.0f, 444.0f)) {
            char line[128];
            std::snprintf(line, sizeof(line), "ECS ENTITIES: %u  (SLOTS %u/%u)",
                          world.GetAliveEntityCount(), stats.activeMeshInstances,
                          stats.poolCapacity);
            ui.Label(line, {0.55f, 0.95f, 0.88f, 1.0f});

            std::snprintf(line, sizeof(line), "ASSETS: %u/%u RDY | %.0fKB GPU | HR:%llu",
                          aStats.readyCount, aStats.totalRegistered,
                          static_cast<double>(aStats.totalGpuMeshBytes) / 1024.0,
                          static_cast<unsigned long long>(aStats.hotReloadCount));
            ui.Label(line, {0.72f, 0.96f, 0.68f, 1.0f});

            std::snprintf(line, sizeof(line), "LIGHTS: %u  WORKERS: %u  GPU: %.2fms",
                          stats.activeLights, GetJobs().GetWorkerCount(), rStats.gpuTotalMs);
            ui.Label(line, {0.82f, 0.88f, 0.96f, 1.0f});

            ui.Separator();

            if (ui.Section("sec_ecs", "ECS & ASYNC GLTF STREAMING", true)) {
                const int spawnAct = ui.ButtonRow2("btn_spawn", "+ SPAWN PROP", true,
                                                   "btn_despawn", "- DESPAWN", false);
                if (spawnAct == 1) SpawnDynamicProp(world);
                if (spawnAct == 2) DespawnLastProp(world);

                const int streamAct = ui.ButtonRow2("btn_glb", "+ STREAM GLB", true,
                                                    "btn_gc", "GC UNUSED", false);
                if (streamAct == 1) SpawnStreamedGltfProp(world);
                if (streamAct == 2) {
                    const uint32_t freed = GetAssets().CollectUnused(&renderer);
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "ASSET GC FREED %u ENTRY", freed);
                    ui.ShowToast(buf, 2.0f, false);
                }

                const int ioAct = ui.ButtonRow2("btn_save", "SAVE SCENE.JSON", false,
                                                "btn_load", "RELOAD JSON", false);
                if (ioAct == 1) SaveSceneToVfs(world);
                if (ioAct == 2) LoadSceneFromVfs(world);
            }

            if (ui.Section("sec_env", "ENVIRONMENT & LIGHTING", true)) {
                if (auto* atmo = world.TryGet<AtmosphereComponent>(atmosphereEntity_)) {
                    const int mood = ui.ButtonRow2("btn_sunset", "GOLDEN SUNSET",
                                                   atmo->sunElevationDeg < 15.0f,
                                                   "btn_noon", "BRIGHT NOON",
                                                   atmo->sunElevationDeg >= 15.0f);
                    if (mood == 1) {
                        atmo->sunAzimuthDeg = 180.0f;
                        atmo->sunElevationDeg = 7.5f;
                        atmo->cloudCoverage = 0.56f;
                        atmo->dirty = true;
                        ui.ShowToast("MOOD: GOLDEN SUNSET", 1.8f);
                    } else if (mood == 2) {
                        atmo->sunAzimuthDeg = 140.0f;
                        atmo->sunElevationDeg = 46.0f;
                        atmo->cloudCoverage = 0.44f;
                        atmo->dirty = true;
                        ui.ShowToast("MOOD: BRIGHT NOON", 1.8f);
                    }
                    if (ui.SliderFloat("s_sun_el", "SUN ELEV", &atmo->sunElevationDeg, -4.0f,
                                       65.0f, "%.1f")) {
                        atmo->dirty = true;
                    }
                    if (ui.SliderFloat("s_clouds", "CLOUDS", &atmo->cloudCoverage, 0.15f, 0.85f,
                                       "%.2f")) {
                        atmo->dirty = true;
                    }
                }
                if (auto* oc = world.TryGet<OceanComponent>(oceanEntity_)) {
                    if (ui.SliderFloat("s_wind", "OCEAN WIND", &oc->windSpeed, 3.0f, 26.0f,
                                       "%.1f")) {
                        oc->dirty = true;
                    }
                    if (ui.SliderFloat("s_chop", "CHOPPINESS", &oc->choppiness, 0.2f, 2.2f,
                                       "%.2f")) {
                        oc->dirty = true;
                    }
                }
                if (auto* tc = world.TryGet<TerrainComponent>(terrainEntity_)) {
                    if (ui.Checkbox("chk_terr", "ISLAND TERRAIN (E10)", &tc->enabled)) {
                        tc->dirty = true;
                    }
                    if (tc->enabled) {
                        ui.SliderFloat("s_fol", "GRASS FOLIAGE", &tc->foliageDensity, 0.0f, 1.0f,
                                       "%.2f");
                    }
                }
            }

            if (ui.Section("sec_view", "PIPELINE & CAMERA", true)) {
                ui.Checkbox("chk_orbit", "AUTO-ORBIT CAMERA", &orbitCamera);
                bool visOn = renderer.IsVisBufferActive();
                if (ui.Checkbox("chk_visbuf", "VISIBILITY BUFFER", &visOn)) {
                    (void)renderer.SetVisBufferEnabled(visOn);
                }
                const int viewStep = ui.CycleSelector(
                    "cyc_view", "DEBUG VIEW",
                    renderer::DebugViewModeName(renderer.GetDebugViewMode()));
                if (viewStep > 0) {
                    renderer.CycleDebugViewMode();
                } else if (viewStep < 0) {
                    const uint32_t cur = static_cast<uint32_t>(renderer.GetDebugViewMode());
                    const uint32_t cnt = static_cast<uint32_t>(renderer::DebugViewMode::Count);
                    renderer.SetDebugViewMode(
                        static_cast<renderer::DebugViewMode>((cur + cnt - 1u) % cnt));
                }
            }
        }
        ui.EndPanel();
    }

private:
    void BuildDefaultShowcaseWorld(World& world) {
        world.Clear();
        armRoots_.clear();
        spawnedProps_.clear();

        // 1. Environment singletons (Atmosphere + Ocean)
        atmosphereEntity_ = world.CreateEntity("SkyAtmosphere");
        auto& atmo = world.Emplace<AtmosphereComponent>(atmosphereEntity_);
        atmo.enabled = true;
        atmo.cloudsEnabled = true;
        atmo.sunAzimuthDeg = 180.0f;
        atmo.sunElevationDeg = 7.5f;
        atmo.cloudCoverage = 0.56f;
        atmo.cloudDensity = 1.25f;
        atmo.cloudWindSpeed = 0.75f;
        atmo.dirty = true;

        oceanEntity_ = world.CreateEntity("PacificOcean");
        world.Emplace<TransformComponent>(oceanEntity_).SetPosition({0.0f, -0.35f, 0.0f});
        auto& oc = world.Emplace<OceanComponent>(oceanEntity_);
        oc.enabled = true;
        oc.waterLevel = -0.35f;
        oc.windSpeed = 14.5f;
        oc.choppiness = 1.35f;
        oc.waveAmplitude = 1.15f;
        oc.turbidity = 1.0f;
        oc.dirty = true;
        auto& ocAud = world.Emplace<AudioSourceComponent>(oceanEntity_);
        ocAud.clipName = "OceanSurf";
        ocAud.bus = static_cast<uint8_t>(audio::AudioBus::Ambient);
        ocAud.volume = 0.62f;
        ocAud.looping = true;
        ocAud.playOnStart = true;
        ocAud.spatialize = false;

        // 1b. E10 / M25 Procedural CDLOD Volcanic Island Archipelago + Wind-Swaying Foliage
        // Shares the exact R32Float HeightField with PhysicsWorld (ENG-C-12 < 1 mm) and leaves
        // the central Harbor Lagoon & South Jetty channel open while connecting a walkable sandy
        // beach causeway off the West side of HarborDeck up onto lush emerald meadow hills.
        terrainEntity_ = world.CreateEntity("HarborArchipelago");
        world.Emplace<TransformComponent>(terrainEntity_).SetPosition({0.0f, 0.0f, 0.0f});
        auto& tc = world.Emplace<TerrainComponent>(terrainEntity_);
        tc.enabled = true;
        tc.seed = 2026u;
        tc.gridResolution = 257u;
        tc.worldSizeXZ = 160.0f;
        tc.heightScale = 14.0f;
        tc.foliageDensity = 0.68f;
        tc.generateCollider = true;
        tc.dirty = true;

        // 2. Architectural Harbor Platform above FFT Ocean
        const EntityId harborRoot = world.CreateEntity("HarborRoot");
        auto& hrTr = world.Emplace<TransformComponent>(harborRoot);
        hrTr.SetPosition({0.0f, 0.35f, 0.0f});

        // Main tiled marble/stone deck slab (exact static collider matching Plane half-extents 0.70x0.08x0.70)
        const EntityId deck = world.CreateEntity("HarborDeck");
        auto& deckTr = world.Emplace<TransformComponent>(deck);
        deckTr.SetPosition({0.0f, 0.0f, 0.0f});
        deckTr.SetUniformScale(5.2f);
        auto& deckMr = world.Emplace<MeshRendererComponent>(deck);
        deckMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
        deckMr.materialSlot = 0u;
        deckMr.color[0] = 0.88f;
        deckMr.color[1] = 0.83f;
        deckMr.color[2] = 0.76f;
        auto& deckCol = world.Emplace<ColliderComponent>(deck);
        deckCol.shape = ColliderShape::Box;
        deckCol.halfExtents = {0.70f, 0.08f, 0.70f};
        world.SetParent(deck, harborRoot);

        // Stepped inner plinth (0.144m step above deck -> smoothly climbable by KCC!)
        const EntityId plinth = world.CreateEntity("HarborPlinth");
        auto& plTr = world.Emplace<TransformComponent>(plinth);
        plTr.SetPosition({0.0f, 0.36f, 0.0f});
        plTr.SetUniformScale(2.5f);
        auto& plMr = world.Emplace<MeshRendererComponent>(plinth);
        plMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
        plMr.materialSlot = 2u;
        plMr.color[0] = 0.78f;
        plMr.color[1] = 0.82f;
        plMr.color[2] = 0.88f;
        auto& plCol = world.Emplace<ColliderComponent>(plinth);
        plCol.shape = ColliderShape::Box;
        plCol.halfExtents = {0.70f, 0.08f, 0.70f};
        world.SetParent(plinth, harborRoot);

        // Central pedestal anchoring the floating Orrery cleanly to the harbor deck
        const EntityId pedestal = world.CreateEntity("OrreryPedestal");
        auto& pedTr = world.Emplace<TransformComponent>(pedestal);
        pedTr.SetPosition({0.0f, 1.02f, 0.0f});
        pedTr.SetUniformScale(0.88f);
        auto& pedMr = world.Emplace<MeshRendererComponent>(pedestal);
        pedMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cylinder);
        pedMr.materialSlot = 2u;
        pedMr.color[0] = 0.76f;
        pedMr.color[1] = 0.82f;
        pedMr.color[2] = 0.90f;
        auto& pedCol = world.Emplace<ColliderComponent>(pedestal);
        pedCol.shape = ColliderShape::Capsule;
        pedCol.radius = 0.56f;
        pedCol.halfHeight = 0.55f;
        world.SetParent(pedestal, harborRoot);

        // 4 corner mooring pillars piercing into the FFT ocean + glowing beacon spheres & lights
        const float cornerCoords[4][2] = {
            {-3.15f, -3.15f}, {3.15f, -3.15f}, {3.15f, 3.15f}, {-3.15f, 3.15f},
        };
        const float beaconColors[4][3] = {
            {1.0f, 0.65f, 0.25f}, {0.32f, 0.88f, 1.0f}, {1.0f, 0.58f, 0.32f}, {0.42f, 0.92f, 0.82f},
        };
        for (int i = 0; i < 4; ++i) {
            const EntityId pillar = world.CreateEntity("PierPillar_" + std::to_string(i));
            auto& pTr = world.Emplace<TransformComponent>(pillar);
            pTr.SetPosition({cornerCoords[i][0], 0.10f, cornerCoords[i][1]});
            pTr.SetUniformScale(1.45f);
            auto& pMr = world.Emplace<MeshRendererComponent>(pillar);
            pMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cylinder);
            pMr.materialSlot = 1u;
            pMr.color[0] = 0.86f;
            pMr.color[1] = 0.74f;
            pMr.color[2] = 0.52f;
            auto& pCol = world.Emplace<ColliderComponent>(pillar);
            pCol.shape = ColliderShape::Box;
            pCol.halfExtents = {0.56f, 0.82f, 0.56f};
            world.SetParent(pillar, harborRoot);

            const EntityId beacon = world.CreateEntity("PierBeacon_" + std::to_string(i));
            auto& bTr = world.Emplace<TransformComponent>(beacon);
            bTr.SetPosition({0.0f, 1.05f, 0.0f});
            bTr.SetUniformScale(0.30f);
            auto& bMr = world.Emplace<MeshRendererComponent>(beacon);
            bMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
            bMr.materialSlot = 3u;
            bMr.color[0] = beaconColors[i][0];
            bMr.color[1] = beaconColors[i][1];
            bMr.color[2] = beaconColors[i][2];
            auto& bLt = world.Emplace<LightComponent>(beacon);
            bLt.kind = LightComponent::Kind::Point;
            bLt.color[0] = beaconColors[i][0];
            bLt.color[1] = beaconColors[i][1];
            bLt.color[2] = beaconColors[i][2];
            bLt.intensity = 16.0f;
            bLt.range = 14.0f;
            auto& bScr = world.Emplace<ScriptBehaviorComponent>(beacon);
            bScr.scriptClass = "HarborBeaconPulse";
            bScr.paramA = 2.2f;
            bScr.paramB = 0.14f;
            bScr.paramC = static_cast<float>(i) * 1.5707963f;
            world.SetParent(beacon, pillar);
        }

        // 3. Multi-level animated hierarchical Orbital Orrery (Root -> Arm -> Satellites + Lights)
        orreryRoot_ = world.CreateEntity("OrreryRoot");
        auto& orTr = world.Emplace<TransformComponent>(orreryRoot_);
        orTr.SetPosition({0.0f, 2.55f, 0.0f});
        auto& orAud = world.Emplace<AudioSourceComponent>(orreryRoot_);
        orAud.clipName = "OrreryHum";
        orAud.bus = static_cast<uint8_t>(audio::AudioBus::Ambient);
        orAud.volume = 0.55f;
        orAud.looping = true;
        orAud.playOnStart = true;
        orAud.spatialize = true;
        orAud.minDistance = 4.5f;
        orAud.maxDistance = 32.0f;
        auto& orScr = world.Emplace<ScriptBehaviorComponent>(orreryRoot_);
        orScr.scriptClass = "OrreryHarmonicDriver";
        orScr.paramA = 1.6f;
        orScr.paramB = 0.22f;
        orScr.paramC = 0.0f;
        world.Emplace<ParticleEmitterComponent>(orreryRoot_,
                                                vfx::ParticleSystem::MakeOrrerySparksPreset());

        const EntityId coreSphere = world.CreateEntity("SolarCore");
        auto& csTr = world.Emplace<TransformComponent>(coreSphere);
        csTr.SetUniformScale(1.05f);
        auto& csMr = world.Emplace<MeshRendererComponent>(coreSphere);
        csMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
        csMr.materialSlot = 1u;
        csMr.color[0] = 1.0f;
        csMr.color[1] = 0.80f;
        csMr.color[2] = 0.36f;
        world.SetParent(coreSphere, orreryRoot_);

        const float armColors[3][3] = {
            {0.96f, 0.42f, 0.30f},
            {0.28f, 0.84f, 0.96f},
            {0.96f, 0.82f, 0.34f},
        };
        for (int a = 0; a < 3; ++a) {
            const float ang = static_cast<float>(a) * 2.0943951f;  // 120 deg
            const EntityId arm = world.CreateEntity("OrbitalArm_" + std::to_string(a));
            auto& aTr = world.Emplace<TransformComponent>(arm);
            aTr.SetPosition({std::cos(ang) * 2.75f, 0.15f * std::sin(ang * 2.0f),
                             std::sin(ang) * 2.75f});
            aTr.SetUniformScale(0.58f);
            auto& aMr = world.Emplace<MeshRendererComponent>(arm);
            aMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
            aMr.materialSlot = static_cast<uint32_t>((a + 2) % 4);
            aMr.color[0] = armColors[a][0];
            aMr.color[1] = armColors[a][1];
            aMr.color[2] = armColors[a][2];
            auto& aLt = world.Emplace<LightComponent>(arm);
            aLt.kind = LightComponent::Kind::Point;
            aLt.color[0] = armColors[a][0];
            aLt.color[1] = armColors[a][1];
            aLt.color[2] = armColors[a][2];
            aLt.intensity = 14.0f;
            aLt.range = 12.0f;
            world.SetParent(arm, orreryRoot_);
            armRoots_.push_back(arm);

            // Grandchildren orbiting each arm (depth = 2!)
            for (int m = 0; m < 2; ++m) {
                const float sign = (m == 0) ? 1.0f : -1.0f;
                const EntityId moon =
                    world.CreateEntity("Moon_" + std::to_string(a) + "_" + std::to_string(m));
                auto& mTr = world.Emplace<TransformComponent>(moon);
                mTr.SetPosition({sign * 1.65f, sign * 0.55f, 0.0f});
                mTr.SetUniformScale(0.46f);
                auto& mMr = world.Emplace<MeshRendererComponent>(moon);
                mMr.meshId = static_cast<uint32_t>(m == 0 ? PrimitiveMesh::Sphere
                                                          : PrimitiveMesh::Cylinder);
                mMr.materialSlot = static_cast<uint32_t>((a + m) % 4);
                mMr.color[0] = 0.88f;
                mMr.color[1] = 0.92f;
                mMr.color[2] = 0.98f;
                world.SetParent(moon, arm);
            }
        }

        // 4. E2: Async Multi-glTF Streamed Showcase Models on the harbor deck edges
        // (start with placeholder Cube, seamlessly swap to real glTF geometry + BLAS at 0 WaitIdle!)
        struct StreamedExhibit {
            const char* name;
            const char* vfsPath;
            float x, y, z;
            float scale;
            uint32_t matSlot;
            float r, g, b;
        };
        const StreamedExhibit exhibits[3] = {
            {"StreamedGltf_Robot", "assets://assets/models/animated_robot_showcase.glb",
             0.0f, 1.25f, 2.35f, 0.88f, 1u, 0.96f, 0.86f, 0.72f},
            {"StreamedGltf_Pbr", "assets://assets/models/pbr_showcase.glb",
             -2.35f, 1.15f, 0.0f, 0.82f, 2u, 0.78f, 0.92f, 1.0f},
            {"StreamedGltf_Glass", "assets://assets/models/gi_clearcoat_glass_showcase.glb",
             2.35f, 1.15f, 0.0f, 0.82f, 3u, 1.0f, 0.82f, 0.68f},
        };
        for (const auto& ex : exhibits) {
            const EntityId gEnt = world.CreateEntity(ex.name);
            auto& gTr = world.Emplace<TransformComponent>(gEnt);
            gTr.SetPosition({ex.x, ex.y, ex.z});
            gTr.SetUniformScale(ex.scale);
            auto& gMr = world.Emplace<MeshRendererComponent>(gEnt);
            gMr.meshAssetPath = ex.vfsPath;
            gMr.placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
            gMr.materialSlot = ex.matSlot;
            gMr.color[0] = ex.r;
            gMr.color[1] = ex.g;
            gMr.color[2] = ex.b;
            world.SetParent(gEnt, harborRoot);
        }

        // 5. E4 Physics, KCC Staircase/Jetty, Stackable Crates & M23 FFT Ocean Buoyancy Fleet
        // (All rendered meshes use uniform scale so visual geometry matches physics colliders 1:1!)
        // 5a. Two-segment Wooden Jetty extending straight out over the live FFT waves (top y = 0.74m)
        for (int j = 0; j < 2; ++j) {
            const EntityId jetty = world.CreateEntity("OceanJetty_" + std::to_string(j));
            auto& jTr = world.Emplace<TransformComponent>(jetty);
            jTr.SetPosition({0.0f, 0.56f, 4.85f + static_cast<float>(j) * 2.85f});
            jTr.SetUniformScale(2.25f);
            auto& jMr = world.Emplace<MeshRendererComponent>(jetty);
            jMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
            jMr.materialSlot = 1u;
            jMr.color[0] = 0.72f;
            jMr.color[1] = 0.54f;
            jMr.color[2] = 0.36f;
            auto& jCol = world.Emplace<ColliderComponent>(jetty);
            jCol.shape = ColliderShape::Box;
            jCol.halfExtents = {0.70f, 0.08f, 0.70f};
        }

        // 5b. 3-Step Uniform Staircase inside East deck edge for KCC automatic step-up testing
        for (int s = 0; s < 3; ++s) {
            const EntityId step = world.CreateEntity("DeckStep_" + std::to_string(s));
            auto& sTr = world.Emplace<TransformComponent>(step);
            // Each Plane slab at uniform scale 1.25 has half-height 0.10m; step rises 0.22m/step
            sTr.SetPosition({2.35f, 0.88f + static_cast<float>(s) * 0.22f,
                             1.55f - static_cast<float>(s) * 1.05f});
            sTr.SetUniformScale(1.25f);
            auto& sMr = world.Emplace<MeshRendererComponent>(step);
            sMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
            sMr.materialSlot = 2u;
            sMr.color[0] = 0.76f + 0.05f * static_cast<float>(s);
            sMr.color[1] = 0.80f + 0.04f * static_cast<float>(s);
            sMr.color[2] = 0.88f;
            auto& sCol = world.Emplace<ColliderComponent>(step);
            sCol.shape = ColliderShape::Box;
            sCol.halfExtents = {0.70f, 0.08f, 0.70f};
        }

        // 5c. E5 Articulated 15-Bone Bipedal KCC Character (FSM + 1D BlendTree + 2-Bone Foot IK + LookAt IK + Wave Mask)
        {
            playerEntity_ = world.CreateEntity("PlayerCharacter");
            auto& pTr = world.Emplace<TransformComponent>(playerEntity_);
            pTr.SetPosition({-0.42f, 1.54f, 5.25f});
            pTr.SetUniformScale(1.0f);  // Unit scale so bone offsets match world meters 1:1
            auto& kcc = world.Emplace<CharacterControllerComponent>(playerEntity_);
            kcc.radius = 0.34f;
            kcc.halfHeight = 0.44f;
            kcc.maxSlopeAngleDeg = 46.0f;
            kcc.stepHeight = 0.38f;
            kcc.moveSpeed = 4.8f;
            kcc.jumpSpeed = 6.4f;
            auto& pWake = world.Emplace<WaterWakeSourceComponent>(playerEntity_);
            pWake.radius = 0.65f;
            pWake.strength = 0.95f;
            pWake.foamIntensity = 0.72f;
            pWake.minSpeedThreshold = 0.20f;

            auto& anim = world.Emplace<AnimatorComponent>(playerEntity_);
            anim.enabled = true;
            anim.driveFromKcc = true;
            anim.enableFootIk = true;
            anim.footIkWeight = 1.0f;
            anim.enableLookAtIk = true;
            anim.lookAtWeight = 0.78f;
            anim.lookAtTarget = {6.6f, 5.5f, 13.6f};
            auto& pNet = world.Emplace<NetworkIdentityComponent>(playerEntity_);
            pNet.netId = 1u;
            pNet.ownerPeerId = 0u;
            pNet.archetypeTag = "player";

            struct LimbPart {
                const char* name;
                const char* bone;
                Vec3 localOff;
                PrimitiveMesh prim;
                float scale;
                uint32_t mat;
                float r, g, b;
            };
            const LimbPart parts[] = {
                {"PlayerPelvis", "Pelvis", {0.0f, 0.0f, 0.0f}, PrimitiveMesh::Cube, 0.32f, 2u,
                 0.16f, 0.28f, 0.46f},
                {"PlayerChest", "Chest", {0.0f, 0.0f, 0.0f}, PrimitiveMesh::Cube, 0.44f, 2u,
                 0.18f, 0.70f, 0.96f},
                {"PlayerHead", "Head", {0.0f, 0.02f, 0.0f}, PrimitiveMesh::Sphere, 0.24f, 3u,
                 0.96f, 0.84f, 0.48f},
                {"PlayerVisor", "Head", {0.0f, 0.04f, 0.19f}, PrimitiveMesh::Sphere, 0.12f, 3u,
                 0.32f, 0.96f, 1.0f},
                {"PlayerArmL", "UpperArmL", {0.0f, -0.15f, 0.0f}, PrimitiveMesh::Cylinder, 0.20f,
                 0u, 0.76f, 0.84f, 0.94f},
                {"PlayerHandL", "ForeArmL", {0.0f, -0.24f, 0.0f}, PrimitiveMesh::Sphere, 0.12f, 1u,
                 0.96f, 0.74f, 0.32f},
                {"PlayerArmR", "UpperArmR", {0.0f, -0.15f, 0.0f}, PrimitiveMesh::Cylinder, 0.20f,
                 0u, 0.76f, 0.84f, 0.94f},
                {"PlayerHandR", "ForeArmR", {0.0f, -0.24f, 0.0f}, PrimitiveMesh::Sphere, 0.13f, 3u,
                 1.0f, 0.68f, 0.24f},
                {"PlayerThighL", "ThighL", {0.0f, -0.19f, 0.0f}, PrimitiveMesh::Cylinder, 0.22f,
                 2u, 0.22f, 0.42f, 0.72f},
                {"PlayerShinL", "ShinL", {0.0f, -0.19f, 0.0f}, PrimitiveMesh::Cylinder, 0.19f, 0u,
                 0.70f, 0.78f, 0.88f},
                {"PlayerFootL", "FootL", {0.0f, 0.03f, 0.06f}, PrimitiveMesh::Cube, 0.21f, 1u,
                 0.96f, 0.52f, 0.18f},
                {"PlayerThighR", "ThighR", {0.0f, -0.19f, 0.0f}, PrimitiveMesh::Cylinder, 0.22f,
                 2u, 0.22f, 0.42f, 0.72f},
                {"PlayerShinR", "ShinR", {0.0f, -0.19f, 0.0f}, PrimitiveMesh::Cylinder, 0.19f, 0u,
                 0.70f, 0.78f, 0.88f},
                {"PlayerFootR", "FootR", {0.0f, 0.03f, 0.06f}, PrimitiveMesh::Cube, 0.21f, 1u,
                 0.96f, 0.52f, 0.18f},
            };
            for (const auto& lp : parts) {
                const EntityId limb = world.CreateEntity(lp.name);
                auto& lTr = world.Emplace<TransformComponent>(limb);
                lTr.SetUniformScale(lp.scale);
                auto& lMr = world.Emplace<MeshRendererComponent>(limb);
                lMr.meshId = static_cast<uint32_t>(lp.prim);
                lMr.materialSlot = lp.mat;
                lMr.color[0] = lp.r;
                lMr.color[1] = lp.g;
                lMr.color[2] = lp.b;
                auto& ba = world.Emplace<BoneAttachmentComponent>(limb);
                ba.boneName = lp.bone;
                ba.localOffset = lp.localOff;
                world.SetParent(limb, playerEntity_);
            }
        }

        // 5d. 3 Pushable Dynamic Buoyant Crates stacked cleanly on the Jetty end
        const float crateColors[3][3] = {
            {0.86f, 0.58f, 0.28f},
            {0.76f, 0.48f, 0.26f},
            {0.92f, 0.70f, 0.36f},
        };
        const float crateYaws[3] = {0.0f, 0.16f, -0.12f};
        for (int c = 0; c < 3; ++c) {
            const EntityId crate = world.CreateEntity("StackCrate_" + std::to_string(c));
            auto& cTr = world.Emplace<TransformComponent>(crate);
            constexpr float kScale = 0.58f;
            constexpr float kHalfY = 0.57735f * kScale;
            cTr.SetPosition({0.55f,
                             0.74f + kHalfY + static_cast<float>(c) * (2.0f * kHalfY + 0.004f),
                             7.65f});
            cTr.SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, crateYaws[c]));
            cTr.SetUniformScale(kScale);
            auto& cMr = world.Emplace<MeshRendererComponent>(crate);
            cMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
            cMr.materialSlot = static_cast<uint32_t>((c + 1) % 4);
            cMr.color[0] = crateColors[c][0];
            cMr.color[1] = crateColors[c][1];
            cMr.color[2] = crateColors[c][2];
            auto& rb = world.Emplace<RigidBodyComponent>(crate);
            rb.motionType = BodyMotionType::Dynamic;
            rb.mass = 155.0f;
            rb.restitution = 0.08f;
            rb.friction = 0.65f;
            auto& col = world.Emplace<ColliderComponent>(crate);
            col.shape = ColliderShape::Box;
            col.halfExtents = {0.57735f, 0.57735f, 0.57735f};
            auto& bu = world.Emplace<BuoyancyComponent>(crate);
            bu.waterDensity = 1025.0f;
            bu.volumeScale = 1.0f;
            bu.linearWaterDrag = 2.8f;
            bu.angularWaterDrag = 3.2f;
        }

        // 5e. Multi-Part Floating Wooden Harbor Sailboat with 6-point Archimedes buoyancy + Sail + Lantern
        // Placed in clear sunlit center-right foreground water so pitch/roll/heave shine on camera!
        {
            const EntityId boat = world.CreateEntity("BuoyantBoat");
            boatEntity_ = boat;
            auto& bTr = world.Emplace<TransformComponent>(boat);
            bTr.SetPosition({3.65f, -0.22f, 6.75f});
            bTr.SetUniformScale(1.0f);
            auto& bNet = world.Emplace<NetworkIdentityComponent>(boat);
            bNet.netId = 2u;
            bNet.ownerPeerId = 0u;
            bNet.archetypeTag = "boat";
            auto& rb = world.Emplace<RigidBodyComponent>(boat);
            rb.motionType = BodyMotionType::Dynamic;
            rb.mass = 760.0f;
            rb.linearDamping = 0.14f;
            rb.angularDamping = 0.25f;
            rb.allowSleep = false;
            auto& col = world.Emplace<ColliderComponent>(boat);
            col.shape = ColliderShape::Box;
            col.halfExtents = {0.85f, 0.28f, 1.75f};
            auto& bu = world.Emplace<BuoyancyComponent>(boat);
            bu.waterDensity = 1025.0f;
            bu.volumeScale = 1.18f;
            bu.linearWaterDrag = 2.4f;
            bu.angularWaterDrag = 3.2f;
            bu.waveHorizontalPush = 0.28f;
            bu.pointCount = 6u;
            bu.points[0] = {{-0.72f, -0.22f, -1.35f}, 0.44f};
            bu.points[1] = {{0.72f, -0.22f, -1.35f}, 0.44f};
            bu.points[2] = {{-0.78f, -0.24f, 0.0f}, 0.46f};
            bu.points[3] = {{0.78f, -0.24f, 0.0f}, 0.46f};
            bu.points[4] = {{-0.62f, -0.22f, 1.35f}, 0.44f};
            bu.points[5] = {{0.62f, -0.22f, 1.35f}, 0.44f};
            auto& bAud = world.Emplace<AudioSourceComponent>(boat);
            bAud.clipName = "BuoyBell";
            bAud.bus = static_cast<uint8_t>(audio::AudioBus::Sfx);
            bAud.volume = 0.85f;
            bAud.looping = true;
            bAud.playOnStart = true;
            bAud.spatialize = true;
            bAud.minDistance = 4.2f;
            bAud.maxDistance = 36.0f;
            bAud.dopplerScale = 1.0f;
            world.Emplace<ParticleEmitterComponent>(boat,
                                                    vfx::ParticleSystem::MakeOceanSprayPreset());
            auto& bowWake = world.Emplace<WaterWakeSourceComponent>(boat);
            bowWake.radius = 1.65f;
            bowWake.strength = 1.45f;
            bowWake.foamIntensity = 1.15f;
            bowWake.minSpeedThreshold = 0.25f;

            // E14: Stern wake emitter child for trailing Kelvin V-wake froth
            const EntityId sternWake = world.CreateEntity("BoatSternWake");
            auto& swTr = world.Emplace<TransformComponent>(sternWake);
            swTr.SetPosition({0.0f, -0.15f, -1.65f});
            auto& swWk = world.Emplace<WaterWakeSourceComponent>(sternWake);
            swWk.radius = 1.15f;
            swWk.strength = 1.10f;
            swWk.foamIntensity = 1.35f;
            swWk.minSpeedThreshold = 0.25f;
            world.SetParent(sternWake, boat);

            // 3 uniform-scale mahogany hull sections -> visually pitches & rolls with boat quaternion!
            struct HullPart {
                const char* name;
                float y, z, scale;
                float r, g, b;
            };
            const HullPart hullParts[3] = {
                {"BoatHull_Stern", 0.02f, -1.05f, 1.25f, 0.64f, 0.36f, 0.18f},
                {"BoatHull_Mid", 0.00f, 0.00f, 1.42f, 0.72f, 0.42f, 0.22f},
                {"BoatHull_Bow", 0.06f, 1.05f, 1.12f, 0.68f, 0.38f, 0.20f},
            };
            for (const auto& hp : hullParts) {
                const EntityId seg = world.CreateEntity(hp.name);
                auto& sTr = world.Emplace<TransformComponent>(seg);
                sTr.SetPosition({0.0f, hp.y, hp.z});
                sTr.SetUniformScale(hp.scale);
                auto& sMr = world.Emplace<MeshRendererComponent>(seg);
                sMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
                sMr.materialSlot = 1u;
                sMr.color[0] = hp.r;
                sMr.color[1] = hp.g;
                sMr.color[2] = hp.b;
                world.SetParent(seg, boat);
            }

            // Wheelhouse cabin riding with the boat's pitch & roll
            const EntityId cabin = world.CreateEntity("BoatCabin");
            auto& cTr = world.Emplace<TransformComponent>(cabin);
            cTr.SetPosition({0.0f, 0.46f, -0.45f});
            cTr.SetUniformScale(0.68f);
            auto& cMr = world.Emplace<MeshRendererComponent>(cabin);
            cMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
            cMr.materialSlot = 0u;
            cMr.color[0] = 0.94f;
            cMr.color[1] = 0.90f;
            cMr.color[2] = 0.82f;
            world.SetParent(cabin, boat);

            // Tall Sailboat Mast, Billowing Cream-White Sail & Masthead Pennant (E8)
            const EntityId mast = world.CreateEntity("BoatMast");
            auto& mTr = world.Emplace<TransformComponent>(mast);
            mTr.SetPosition({0.0f, 1.05f, 0.35f});
            mTr.SetUniformScale(0.76f);
            auto& mMr = world.Emplace<MeshRendererComponent>(mast);
            mMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cylinder);
            mMr.materialSlot = 2u;
            mMr.color[0] = 0.88f;
            mMr.color[1] = 0.72f;
            mMr.color[2] = 0.42f;
            world.SetParent(mast, boat);

            // E17: Live XPBD Wind-Driven Mainsail Cloth (10x13 = 130 nodes, pinned at yardarm & lower corners,
            //      mast capsule anti-penetration, coupled to OceanComponent::windSpeed & boat pitch/roll!)
            const EntityId sailCloth = world.CreateEntity("BoatSail_XPBD");
            auto& scTr = world.Emplace<TransformComponent>(sailCloth);
            scTr.SetPosition({0.0f, 1.68f, 0.46f});
            auto& scCl = world.Emplace<ClothComponent>(sailCloth);
            scCl.gridWidth = 10u;
            scCl.gridHeight = 13u;
            scCl.sizeWidth = 1.95f;
            scCl.sizeHeight = 2.35f;
            scCl.stretchCompliance = 0.00018f;
            scCl.bendCompliance = 0.035f;
            scCl.windLiftDrag = 1.15f;
            scCl.damping = 0.014f;
            scCl.gravityScale = 0.72f;
            scCl.pinMask = 0x11u;  // Top yardarm + bottom tack/clew corners
            scCl.substeps = 4u;
            scCl.enableCapsuleCollider = true;
            scCl.capsuleStart = {0.0f, -1.25f, -0.14f};
            scCl.capsuleEnd = {0.0f, 1.25f, -0.14f};
            scCl.capsuleRadius = 0.14f;
            scCl.materialSlot = 0u;
            scCl.color[0] = 0.99f;
            scCl.color[1] = 0.95f;
            scCl.color[2] = 0.87f;
            scCl.color[3] = 1.0f;
            world.SetParent(sailCloth, boat);

            // E17: Masthead Pennant Flag (XPBD cloth 7x6 = 42 nodes pinned along mast luff)
            const EntityId pennant = world.CreateEntity("BoatPennant");
            auto& pnTr = world.Emplace<TransformComponent>(pennant);
            pnTr.SetPosition({0.48f, 2.95f, 0.35f});
            auto& pnCl = world.Emplace<ClothComponent>(pennant);
            pnCl.gridWidth = 7u;
            pnCl.gridHeight = 6u;
            pnCl.sizeWidth = 0.96f;
            pnCl.sizeHeight = 0.44f;
            pnCl.stretchCompliance = 0.00025f;
            pnCl.bendCompliance = 0.045f;
            pnCl.windLiftDrag = 1.35f;
            pnCl.damping = 0.012f;
            pnCl.gravityScale = 0.55f;
            pnCl.pinMask = 0x2u;  // Left edge pinned to masthead
            pnCl.substeps = 4u;
            pnCl.materialSlot = 1u;
            pnCl.color[0] = 0.96f;
            pnCl.color[1] = 0.24f;
            pnCl.color[2] = 0.16f;
            pnCl.color[3] = 1.0f;
            world.SetParent(pennant, boat);

            const EntityId lantern = world.CreateEntity("BoatLantern");
            auto& lTr = world.Emplace<TransformComponent>(lantern);
            lTr.SetPosition({0.0f, 1.38f, -0.45f});
            lTr.SetUniformScale(0.28f);
            auto& lMr = world.Emplace<MeshRendererComponent>(lantern);
            lMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
            lMr.materialSlot = 3u;
            lMr.color[0] = 1.0f;
            lMr.color[1] = 0.76f;
            lMr.color[2] = 0.34f;
            auto& lLt = world.Emplace<LightComponent>(lantern);
            lLt.kind = LightComponent::Kind::Point;
            lLt.color[0] = 1.0f;
            lLt.color[1] = 0.72f;
            lLt.color[2] = 0.30f;
            lLt.intensity = 18.0f;
            lLt.range = 14.0f;
            world.SetParent(lantern, boat);
        }

        // 5g. E8 Playable Harbor Sea-Beacon Hunt (5 Glowing Collectibles driven by HarborGameplay .so!)
        {
            struct BeaconDef {
                const char* name;
                float x, y, z;
                float pitch;
            };
            const BeaconDef beacons[5] = {
                {"SeaBeacon_Stairs", 2.35f, 2.15f, -0.55f, 1.00f},
                {"SeaBeacon_Jetty", 0.0f, 1.55f, 8.25f, 1.12f},
                {"SeaBeacon_EastCove", 9.20f, 0.72f, 10.80f, 1.26f},
                {"SeaBeacon_Channel", -6.80f, 0.72f, 11.50f, 1.41f},
                {"SeaBeacon_Lagoon", -9.50f, 0.72f, 1.80f, 1.50f},
            };
            for (const auto& bd : beacons) {
                const EntityId b = world.CreateEntity(bd.name);
                auto& bTr = world.Emplace<TransformComponent>(b);
                bTr.SetPosition({bd.x, bd.y, bd.z});
                bTr.SetUniformScale(0.46f);
                auto& bMr = world.Emplace<MeshRendererComponent>(b);
                bMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
                bMr.materialSlot = 3u;
                bMr.color[0] = 0.28f;
                bMr.color[1] = 0.96f;
                bMr.color[2] = 0.86f;
                auto& bLt = world.Emplace<LightComponent>(b);
                bLt.kind = LightComponent::Kind::Point;
                bLt.color[0] = 0.28f;
                bLt.color[1] = 0.96f;
                bLt.color[2] = 0.86f;
                bLt.intensity = 16.0f;
                bLt.range = 12.0f;
                auto& bScr = world.Emplace<ScriptBehaviorComponent>(b);
                bScr.scriptClass = "SeaCrystalCollectible";
                bScr.paramA = 2.4f;
                bScr.paramB = bd.y;
                bScr.paramC = bd.pitch;
            }
        }

        // 5f. Floating Ocean Cargo Crates & Navigation Buoy bobbing on the FFT waves
        const float oceanCratePos[2][3] = {
            {-2.75f, -0.18f, 6.85f},
            {1.95f, -0.18f, 10.15f},
        };
        for (int i = 0; i < 2; ++i) {
            const EntityId ocEnt = world.CreateEntity("OceanCrate_" + std::to_string(i));
            auto& tr = world.Emplace<TransformComponent>(ocEnt);
            tr.SetPosition({oceanCratePos[i][0], oceanCratePos[i][1], oceanCratePos[i][2]});
            tr.SetUniformScale(0.70f + 0.06f * static_cast<float>(i));
            auto& mr = world.Emplace<MeshRendererComponent>(ocEnt);
            mr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
            mr.materialSlot = 1u;
            mr.color[0] = 0.88f;
            mr.color[1] = 0.56f + 0.14f * static_cast<float>(i);
            mr.color[2] = 0.28f;
            auto& rb = world.Emplace<RigidBodyComponent>(ocEnt);
            rb.motionType = BodyMotionType::Dynamic;
            rb.mass = 210.0f;
            rb.allowSleep = false;
            auto& col = world.Emplace<ColliderComponent>(ocEnt);
            col.shape = ColliderShape::Box;
            col.halfExtents = {0.57735f, 0.57735f, 0.57735f};
            auto& bu = world.Emplace<BuoyancyComponent>(ocEnt);
            bu.waterDensity = 1025.0f;
            bu.volumeScale = 1.05f;
        }

        {
            const EntityId buoy = world.CreateEntity("ChannelBuoy");
            auto& tr = world.Emplace<TransformComponent>(buoy);
            tr.SetPosition({-4.25f, -0.15f, 3.95f});
            tr.SetUniformScale(0.72f);
            auto& mr = world.Emplace<MeshRendererComponent>(buoy);
            mr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cylinder);
            mr.materialSlot = 3u;
            mr.color[0] = 0.96f;
            mr.color[1] = 0.26f;
            mr.color[2] = 0.22f;
            auto& rb = world.Emplace<RigidBodyComponent>(buoy);
            rb.motionType = BodyMotionType::Dynamic;
            rb.mass = 260.0f;
            rb.allowSleep = false;
            auto& col = world.Emplace<ColliderComponent>(buoy);
            col.shape = ColliderShape::Capsule;
            col.radius = 0.56f;
            col.halfHeight = 0.45f;
            auto& bu = world.Emplace<BuoyancyComponent>(buoy);
            bu.waterDensity = 1025.0f;
            bu.volumeScale = 1.15f;
            bu.angularWaterDrag = 4.2f;
            auto& bWake = world.Emplace<WaterWakeSourceComponent>(buoy);
            bWake.radius = 0.85f;
            bWake.strength = 0.55f;
            bWake.foamIntensity = 0.35f;
            bWake.minSpeedThreshold = 0.35f;
        }

        // 5g-2. E14 Scenic Screen-Space Projected Decals (Harbor Compass Rune, Dock Puddles, Rock Moss & Beach Footprints)
        {
            const EntityId runeEnt = world.CreateEntity("HarborCompassRune");
            auto& rTr = world.Emplace<TransformComponent>(runeEnt);
            rTr.SetPosition({0.0f, 0.74f, 0.2f});
            auto& rDec = world.Emplace<DecalComponent>(runeEnt);
            rDec.type = DecalType::GlowingRune;
            rDec.extents = {1.45f, 0.35f, 1.45f};
            rDec.tintColor[0] = 0.26f;
            rDec.tintColor[1] = 0.86f;
            rDec.tintColor[2] = 1.00f;
            rDec.tintColor[3] = 0.84f;
            rDec.lifetimeSec = 0.0f;  // Permanent harbor centerpiece rune
            rDec.roughnessOverride = 0.16f;

            const Vec3 puddleCoords[3] = {
                {-2.35f, 0.74f, 2.15f},
                {1.75f, 0.74f, 4.35f},
                {-0.65f, 0.74f, 6.10f},
            };
            for (int pi = 0; pi < 3; ++pi) {
                const EntityId pEnt = world.CreateEntity("DockPuddle_" + std::to_string(pi));
                auto& pTr = world.Emplace<TransformComponent>(pEnt);
                pTr.SetPosition(puddleCoords[pi]);
                pTr.SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, static_cast<float>(pi) * 1.1f));
                auto& pDec = world.Emplace<DecalComponent>(pEnt);
                pDec.type = DecalType::DockPuddle;
                pDec.extents = {0.95f + 0.15f * static_cast<float>(pi), 0.30f, 0.78f};
                pDec.tintColor[0] = 0.10f;
                pDec.tintColor[1] = 0.16f;
                pDec.tintColor[2] = 0.22f;
                pDec.tintColor[3] = 0.76f;
                pDec.lifetimeSec = 0.0f;
                pDec.roughnessOverride = 0.08f;
            }

            // Scenic beach wet footprints leading from HarborDeck West edge onto the golden beach ramp
            for (int fi = 0; fi < 4; ++fi) {
                const EntityId fEnt = world.CreateEntity("BeachFootprint_" + std::to_string(fi));
                auto& fTr = world.Emplace<TransformComponent>(fEnt);
                const float fx = -4.2f - static_cast<float>(fi) * 0.85f;
                const float fz = 0.4f + ((fi & 1) ? 0.18f : -0.18f);
                const float fy = 0.75f + static_cast<float>(fi) * 0.18f;
                fTr.SetPosition({fx, fy, fz});
                fTr.SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, -1.5707963f));
                auto& fDec = world.Emplace<DecalComponent>(fEnt);
                fDec.type = DecalType::WetFootprint;
                fDec.extents = {0.18f, 0.35f, 0.28f};
                fDec.tintColor[0] = 0.14f;
                fDec.tintColor[1] = 0.11f;
                fDec.tintColor[2] = 0.08f;
                fDec.tintColor[3] = 0.76f;
                fDec.lifetimeSec = 0.0f;  // Permanent scenic trail on sandy causeway
                fDec.roughnessOverride = 0.18f;
            }
        }

        // 5h. E9 Camera-Anchored Stormy Night GPU Precipitation Emitter
        {
            weatherRainEntity_ = world.CreateEntity("HarborWeatherRain");
            auto& rTr = world.Emplace<TransformComponent>(weatherRainEntity_);
            rTr.SetPosition({0.0f, 9.5f, 0.0f});
            world.Emplace<ParticleEmitterComponent>(weatherRainEntity_,
                                                    vfx::ParticleSystem::MakeStormRainPreset());
        }

        // 6. E11 AI Ecosystem: Patrolling Harbor Warden NPC (NavMesh + A* + Funnel + RVO + BT +
        //    15-Bone Foot IK) & 12 Circling 3D Boids Seagulls with Flapping Wings & 3D Calls
        {
            const EntityId warden = world.CreateEntity("HarborWarden");
            auto& wTr = world.Emplace<TransformComponent>(warden);
            wTr.SetPosition({-2.1f, 1.56f, 1.9f});
            wTr.SetUniformScale(1.0f);
            auto& wKcc = world.Emplace<CharacterControllerComponent>(warden);
            wKcc.radius = 0.34f;
            wKcc.halfHeight = 0.44f;
            wKcc.maxSlopeAngleDeg = 46.0f;
            wKcc.stepHeight = 0.38f;
            wKcc.moveSpeed = 2.6f;

            auto& wAnim = world.Emplace<AnimatorComponent>(warden);
            wAnim.enabled = true;
            wAnim.driveFromKcc = true;
            wAnim.enableFootIk = true;
            wAnim.footIkWeight = 1.0f;
            wAnim.enableLookAtIk = false;

            auto& wNav = world.Emplace<NavAgentComponent>(warden);
            wNav.enabled = true;
            wNav.radius = 0.36f;
            wNav.height = 1.68f;
            wNav.maxSpeed = 2.6f;
            wNav.stoppingDistance = 0.75f;
            wNav.avoidanceRadius = 0.70f;
            wNav.patrolEnabled = true;
            wNav.patrolIndex = 1u;

            struct WardenPart {
                const char* name;
                const char* bone;
                Vec3 localOff;
                PrimitiveMesh prim;
                float scale;
                uint32_t mat;
                float r, g, b;
            };
            const WardenPart wParts[] = {
                {"WardenPelvis", "Pelvis", {0.0f, 0.0f, 0.0f}, PrimitiveMesh::Cube, 0.31f, 2u,
                 0.20f, 0.24f, 0.34f},
                {"WardenCoat", "Chest", {0.0f, 0.0f, 0.0f}, PrimitiveMesh::Cube, 0.43f, 1u,
                 0.94f, 0.66f, 0.16f},
                {"WardenHead", "Head", {0.0f, 0.02f, 0.0f}, PrimitiveMesh::Sphere, 0.23f, 0u,
                 0.96f, 0.82f, 0.68f},
                {"WardenCap", "Head", {0.0f, 0.16f, 0.02f}, PrimitiveMesh::Cylinder, 0.24f, 3u,
                 0.82f, 0.20f, 0.18f},
                {"WardenArmL", "UpperArmL", {0.0f, -0.15f, 0.0f}, PrimitiveMesh::Cylinder, 0.19f,
                 1u, 0.92f, 0.62f, 0.16f},
                {"WardenArmR", "UpperArmR", {0.0f, -0.15f, 0.0f}, PrimitiveMesh::Cylinder, 0.19f,
                 1u, 0.92f, 0.62f, 0.16f},
                {"WardenHandR", "ForeArmR", {0.0f, -0.24f, 0.0f}, PrimitiveMesh::Sphere, 0.12f, 3u,
                 1.0f, 0.90f, 0.55f},
                {"WardenLegL", "ThighL", {0.0f, -0.19f, 0.0f}, PrimitiveMesh::Cylinder, 0.21f, 2u,
                 0.18f, 0.26f, 0.40f},
                {"WardenBootL", "FootL", {0.0f, 0.03f, 0.05f}, PrimitiveMesh::Cube, 0.20f, 1u,
                 0.36f, 0.22f, 0.12f},
                {"WardenLegR", "ThighR", {0.0f, -0.19f, 0.0f}, PrimitiveMesh::Cylinder, 0.21f, 2u,
                 0.18f, 0.26f, 0.40f},
                {"WardenBootR", "FootR", {0.0f, 0.03f, 0.05f}, PrimitiveMesh::Cube, 0.20f, 1u,
                 0.36f, 0.22f, 0.12f},
            };
            for (const auto& wp : wParts) {
                const EntityId limb = world.CreateEntity(wp.name);
                auto& lTr = world.Emplace<TransformComponent>(limb);
                lTr.SetUniformScale(wp.scale);
                auto& lMr = world.Emplace<MeshRendererComponent>(limb);
                lMr.meshId = static_cast<uint32_t>(wp.prim);
                lMr.materialSlot = wp.mat;
                lMr.color[0] = wp.r;
                lMr.color[1] = wp.g;
                lMr.color[2] = wp.b;
                auto& ba = world.Emplace<BoneAttachmentComponent>(limb);
                ba.boneName = wp.bone;
                ba.localOffset = wp.localOff;
                world.SetParent(limb, warden);
            }
        }

        // 12 Circling Harbor Seagulls (3D Reynolds Boids + flapping wings + 3D spatial calls)
        for (int g = 0; g < 12; ++g) {
            const float ang = static_cast<float>(g) * (6.2831853f / 12.0f);
            const float ringR = 13.5f + static_cast<float>(g % 3) * 3.8f;
            const float gx = -6.0f + std::cos(ang) * ringR;
            const float gz = -5.0f + std::sin(ang) * ringR;
            const float gy = 8.2f + static_cast<float>(g % 4) * 1.35f;

            const std::string gName = "Seagull_" + std::to_string(g);
            const EntityId gull = world.CreateEntity(gName);
            auto& gTr = world.Emplace<TransformComponent>(gull);
            gTr.SetPosition({gx, gy, gz});
            gTr.SetUniformScale(0.28f);
            auto& gMr = world.Emplace<MeshRendererComponent>(gull);
            gMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
            gMr.materialSlot = 0u;
            gMr.color[0] = 0.98f;
            gMr.color[1] = 0.98f;
            gMr.color[2] = 0.96f;

            auto& boid = world.Emplace<BoidAgentComponent>(gull);
            boid.enabled = true;
            boid.flockId = 0u;
            boid.minSpeed = 4.6f;
            boid.maxSpeed = 8.2f;
            boid.neighborRadius = 7.0f;
            boid.separationRadius = 2.2f;
            boid.homeCenter = {-6.0f, 9.5f, -5.0f};
            boid.homeRadius = 23.0f;
            boid.minAltitude = 4.8f;
            boid.maxAltitude = 16.5f;
            boid.velocity = {-std::sin(ang) * 6.0f, 0.25f * std::sin(ang * 2.0f),
                             std::cos(ang) * 6.0f};
            boid.wingPhase = ang * 1.7f;

            // Flapping left & right gull wings (animated by BoidsSystem)
            const EntityId wingL = world.CreateEntity(gName + "_WingL");
            auto& wlTr = world.Emplace<TransformComponent>(wingL);
            wlTr.SetPosition({-0.88f, 0.05f, 0.0f});
            wlTr.SetUniformScale(0.95f);
            auto& wlMr = world.Emplace<MeshRendererComponent>(wingL);
            wlMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
            wlMr.materialSlot = 0u;
            wlMr.color[0] = 0.94f;
            wlMr.color[1] = 0.95f;
            wlMr.color[2] = 0.98f;
            world.SetParent(wingL, gull);

            const EntityId wingR = world.CreateEntity(gName + "_WingR");
            auto& wrTr = world.Emplace<TransformComponent>(wingR);
            wrTr.SetPosition({0.88f, 0.05f, 0.0f});
            wrTr.SetUniformScale(0.95f);
            auto& wrMr = world.Emplace<MeshRendererComponent>(wingR);
            wrMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Plane);
            wrMr.materialSlot = 0u;
            wrMr.color[0] = 0.94f;
            wrMr.color[1] = 0.95f;
            wrMr.color[2] = 0.98f;
            world.SetParent(wingR, gull);

            // Lead seagulls carry spatial 3D coastal gull cries (AudioEngine::SyncWorld)
            if (g == 0 || g == 6) {
                auto& gAud = world.Emplace<AudioSourceComponent>(gull);
                gAud.clipName = "SeagullCall";
                gAud.bus = static_cast<uint8_t>(audio::AudioBus::Ambient);
                gAud.volume = 0.36f;
                gAud.pitch = (g == 0) ? 1.0f : 1.12f;
                gAud.looping = true;
                gAud.playOnStart = true;
                gAud.spatialize = true;
                gAud.minDistance = 6.0f;
                gAud.maxDistance = 42.0f;
            }
        }

        // 7. E17: Two Harbor Flagpoles with Wind-Driven XPBD Flags (total 256 XPBD nodes across sail + 3 flags)
        //    + Rigid-Body Chained Mooring Buoy (Spring) & BallSocket Swinging Pier Lantern
        {
            struct FlagSpec {
                const char* poleName;
                const char* flagName;
                Vec3 poleBase;
                float r, g, b;
            };
            static const FlagSpec kFlags[2] = {
                {"HarborFlagpole_West", "HarborFlag_West", {-6.8f, 1.45f, 4.4f}, 0.18f, 0.62f, 0.94f},
                {"HarborFlagpole_East", "HarborFlag_East", {6.4f, 1.45f, 4.4f}, 0.96f, 0.74f, 0.20f},
            };
            for (const auto& fs : kFlags) {
                const EntityId pole = world.CreateEntity(fs.poleName);
                auto& pTr = world.Emplace<TransformComponent>(pole);
                pTr.SetPosition({fs.poleBase.x, fs.poleBase.y + 1.8f, fs.poleBase.z});
                pTr.SetScale({0.10f, 3.6f, 0.10f});
                auto& pMr = world.Emplace<MeshRendererComponent>(pole);
                pMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cylinder);
                pMr.materialSlot = 2u;
                pMr.color[0] = 0.78f;
                pMr.color[1] = 0.74f;
                pMr.color[2] = 0.66f;

                const EntityId flag = world.CreateEntity(fs.flagName);
                auto& fTr = world.Emplace<TransformComponent>(flag);
                fTr.SetPosition({fs.poleBase.x + 0.78f, fs.poleBase.y + 3.05f, fs.poleBase.z});
                auto& fCl = world.Emplace<ClothComponent>(flag);
                fCl.gridWidth = 7u;
                fCl.gridHeight = 6u;
                fCl.sizeWidth = 1.45f;
                fCl.sizeHeight = 0.85f;
                fCl.stretchCompliance = 0.00025f;
                fCl.bendCompliance = 0.045f;
                fCl.windLiftDrag = 1.30f;
                fCl.damping = 0.014f;
                fCl.gravityScale = 0.65f;
                fCl.pinMask = 0x2u;  // Left edge pinned to flagpole
                fCl.substeps = 4u;
                fCl.materialSlot = 0u;
                fCl.color[0] = fs.r;
                fCl.color[1] = fs.g;
                fCl.color[2] = fs.b;
                fCl.color[3] = 1.0f;
            }

            // Chained Mooring Buoy tethered by JointType::Spring to harbor seafloor anchor
            const EntityId buoy = world.CreateEntity("MooringBuoy_Spring");
            auto& mbTr = world.Emplace<TransformComponent>(buoy);
            mbTr.SetPosition({-5.8f, 0.25f, 9.5f});
            mbTr.SetUniformScale(0.55f);
            auto& mbMr = world.Emplace<MeshRendererComponent>(buoy);
            mbMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
            mbMr.materialSlot = 2u;
            mbMr.color[0] = 0.96f;
            mbMr.color[1] = 0.42f;
            mbMr.color[2] = 0.14f;
            auto& mbRb = world.Emplace<RigidBodyComponent>(buoy);
            mbRb.motionType = BodyMotionType::Dynamic;
            mbRb.mass = 45.0f;
            mbRb.linearDamping = 0.35f;
            mbRb.angularDamping = 0.45f;
            auto& mbCol = world.Emplace<ColliderComponent>(buoy);
            mbCol.shape = ColliderShape::Sphere;
            mbCol.radius = 0.55f;
            auto& mbBu = world.Emplace<BuoyancyComponent>(buoy);
            mbBu.waterDensity = 1025.0f;
            mbBu.volumeScale = 1.35f;
            auto& mbJt = world.Emplace<JointComponent>(buoy);
            mbJt.type = JointType::Spring;
            mbJt.localAnchorA = {0.0f, -0.45f, 0.0f};
            mbJt.localAnchorB = {-5.8f, -2.4f, 9.5f};  // World-space seafloor mooring anchor
            mbJt.restLength = 2.1f;
            mbJt.stiffness = 180.0f;
            mbJt.damping = 18.0f;

            // Swinging Pier Lantern hung by JointType::BallSocket from overhead crane pivot
            const EntityId swingLantern = world.CreateEntity("SwingingPierLantern");
            auto& sltTr = world.Emplace<TransformComponent>(swingLantern);
            sltTr.SetPosition({4.4f, 3.1f, 4.1f});
            sltTr.SetUniformScale(0.32f);
            auto& sltMr = world.Emplace<MeshRendererComponent>(swingLantern);
            sltMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
            sltMr.materialSlot = 2u;
            sltMr.color[0] = 1.0f;
            sltMr.color[1] = 0.86f;
            sltMr.color[2] = 0.44f;
            auto& sltLt = world.Emplace<LightComponent>(swingLantern);
            sltLt.kind = LightComponent::Kind::Point;
            sltLt.color[0] = 1.0f;
            sltLt.color[1] = 0.78f;
            sltLt.color[2] = 0.38f;
            sltLt.intensity = 9.0f;
            sltLt.range = 12.0f;
            auto& sltRb = world.Emplace<RigidBodyComponent>(swingLantern);
            sltRb.motionType = BodyMotionType::Dynamic;
            sltRb.mass = 8.0f;
            sltRb.linearDamping = 0.08f;
            sltRb.angularDamping = 0.12f;
            sltRb.linearVelocity = {1.2f, 0.0f, 0.4f};
            auto& sltCol = world.Emplace<ColliderComponent>(swingLantern);
            sltCol.shape = ColliderShape::Sphere;
            sltCol.radius = 0.32f;
            auto& sltJt = world.Emplace<JointComponent>(swingLantern);
            sltJt.type = JointType::BallSocket;
            sltJt.localAnchorA = {0.0f, 1.15f, 0.0f};
            sltJt.localAnchorB = {4.4f, 4.25f, 4.1f};
            sltJt.compliance = 0.0002f;
        }
    }

    void RebindNamedHandles(World& world) {
        atmosphereEntity_ = kInvalidEntity;
        oceanEntity_ = kInvalidEntity;
        terrainEntity_ = kInvalidEntity;
        orreryRoot_ = kInvalidEntity;
        playerEntity_ = kInvalidEntity;
        boatEntity_ = kInvalidEntity;
        weatherRainEntity_ = kInvalidEntity;
        armRoots_.clear();
        spawnedProps_.clear();

        world.ForEach<TagComponent>([&](EntityId eid, const TagComponent& tag) {
            if (tag.name == "SkyAtmosphere") {
                atmosphereEntity_ = eid;
            } else if (tag.name == "PacificOcean") {
                oceanEntity_ = eid;
            } else if (tag.name == "HarborArchipelago") {
                terrainEntity_ = eid;
            } else if (tag.name == "OrreryRoot") {
                orreryRoot_ = eid;
            } else if (tag.name == "PlayerCharacter") {
                playerEntity_ = eid;
            } else if (tag.name == "BuoyantBoat") {
                boatEntity_ = eid;
            } else if (tag.name == "HarborWarden") {
                wardenEntity_ = eid;
            } else if (tag.name == "HarborWeatherRain") {
                weatherRainEntity_ = eid;
            } else if (tag.name.rfind("OrbitalArm_", 0) == 0) {
                armRoots_.push_back(eid);
            } else if (tag.name.rfind("DynamicProp_", 0) == 0 ||
                       tag.name.rfind("DroppedCrate_", 0) == 0) {
                spawnedProps_.push_back(eid);
            }
        });
    }

    void SpawnPhysicsCrate(World& world) {
        const uint32_t idx = ++spawnCounter_;
        const float jitterX = std::sin(static_cast<float>(idx) * 1.7f) * 1.4f;
        const float jitterZ = 6.2f + std::cos(static_cast<float>(idx) * 1.3f) * 2.2f;
        const EntityId e = world.CreateEntity("DroppedCrate_" + std::to_string(idx));
        auto& tr = world.Emplace<TransformComponent>(e);
        tr.SetPosition({jitterX, 3.85f, jitterZ});
        tr.SetUniformScale(0.62f);

        auto& mr = world.Emplace<MeshRendererComponent>(e);
        mr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
        mr.materialSlot = idx % 4u;
        mr.color[0] = 0.88f;
        mr.color[1] = 0.60f + 0.25f * std::sin(static_cast<float>(idx));
        mr.color[2] = 0.32f;

        auto& rb = world.Emplace<RigidBodyComponent>(e);
        rb.motionType = BodyMotionType::Dynamic;
        rb.mass = 175.0f;
        rb.restitution = 0.14f;
        rb.friction = 0.62f;

        auto& col = world.Emplace<ColliderComponent>(e);
        col.shape = ColliderShape::Box;
        col.halfExtents = {0.57735f, 0.57735f, 0.57735f};

        auto& bu = world.Emplace<BuoyancyComponent>(e);
        bu.waterDensity = 1025.0f;
        bu.volumeScale = 1.05f;

        spawnedProps_.push_back(e);
        (void)GetAudio().PlayOneShot3D("CrateThud", {jitterX, 3.85f, jitterZ}, 0.72f, 1.0f,
                                       audio::AudioBus::Sfx);
        const float dustRgb[3] = {1.0f, 0.84f, 0.56f};
        GetParticles().SpawnBurst({jitterX, 3.85f, jitterZ}, 64u, dustRgb, 2.4f, 0.14f, false,
                                  0.65f, 0.85f, true);
        GetEvents().Publish(DemoSpawnedEvent{e, idx});
    }

    void SpawnDynamicProp(World& world) {
        const uint32_t idx = ++spawnCounter_;
        const float angle = static_cast<float>(idx) * 0.85f;
        const float ringRadius = 3.85f + 0.55f * static_cast<float>(idx % 3u);
        const EntityId e = world.CreateEntity("DynamicProp_" + std::to_string(idx));
        auto& tr = world.Emplace<TransformComponent>(e);
        tr.SetPosition({std::cos(angle) * ringRadius, 1.45f, std::sin(angle) * ringRadius});
        tr.SetUniformScale(0.42f + 0.08f * static_cast<float>(idx % 3u));

        auto& mr = world.Emplace<MeshRendererComponent>(e);
        mr.meshId = idx % 3u;  // Cube / Sphere / Cylinder
        mr.materialSlot = idx % 4u;
        mr.color[0] = 0.55f + 0.45f * std::sin(angle * 1.1f);
        mr.color[1] = 0.55f + 0.45f * std::sin(angle * 1.7f + 2.0f);
        mr.color[2] = 0.55f + 0.45f * std::sin(angle * 2.3f + 4.0f);
        spawnedProps_.push_back(e);

        GetEvents().Publish(DemoSpawnedEvent{e, idx});
    }

    void SpawnStreamedGltfProp(World& world, const std::string& customPath = {}) {
        static const char* kBuiltinModels[4] = {
            "assets://assets/models/animated_robot_showcase.glb",
            "assets://assets/models/pbr_showcase.glb",
            "assets://assets/models/gltf_materials_showcase.glb",
            "assets://assets/models/gi_clearcoat_glass_showcase.glb",
        };
        const uint32_t idx = ++spawnCounter_;
        const std::string chosen =
            customPath.empty() ? std::string(kBuiltinModels[idx % 4u]) : customPath;
        const float angle = static_cast<float>(idx) * 0.95f;
        const float ringRadius = 3.65f + 0.45f * static_cast<float>(idx % 3u);

        const EntityId e = world.CreateEntity("DynamicProp_GLTF_" + std::to_string(idx));
        auto& tr = world.Emplace<TransformComponent>(e);
        tr.SetPosition({std::cos(angle) * ringRadius, 1.55f, std::sin(angle) * ringRadius});
        tr.SetUniformScale(0.75f);

        auto& mr = world.Emplace<MeshRendererComponent>(e);
        mr.meshAssetPath = chosen;
        mr.placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
        mr.materialSlot = idx % 4u;
        mr.color[0] = 0.85f + 0.15f * std::sin(angle);
        mr.color[1] = 0.85f + 0.15f * std::cos(angle);
        mr.color[2] = 0.95f;
        spawnedProps_.push_back(e);

        GetEvents().Publish(DemoSpawnedEvent{e, idx});
    }

    void DespawnLastProp(World& world) {
        if (spawnedProps_.empty()) {
            GetDebugUi().ShowToast("NO SPAWNED PROPS TO REMOVE", 1.8f, true);
            return;
        }
        const EntityId e = spawnedProps_.back();
        spawnedProps_.pop_back();
        world.DestroyEntity(e);
        GetDebugUi().ShowToast("DESPAWNED LAST PROP (SLOT RECYCLED)", 1.8f, false);
    }

    void RegisterArchipelagoPartitionCells() {
        auto& wp = GetWorldPartition();
        wp.ClearCells(nullptr);
        streaming::WorldPartitionConfig cfg{};
        cfg.cellSize = 64.0f;
        cfg.loadRadius = 60.0f;
        cfg.unloadRadius = 82.0f;
        cfg.hlodRadius = 260.0f;
        cfg.frameBudgetMs = 1.5f;
        cfg.maxActivationsPerFrame = 2u;
        cfg.maxDeactivationsPerFrame = 2u;
        wp.Configure(cfg);

        struct OutpostSpec {
            int32_t cx;
            int32_t cz;
            const char* name;
            float color[3];
        };
        static const OutpostSpec kOutposts[4] = {
            {1, 0, "EastSignalReef", {0.92f, 0.76f, 0.42f}},
            {-1, 0, "WestBeaconShoal", {0.62f, 0.84f, 0.94f}},
            {0, 1, "NorthHarborOutpost", {0.94f, 0.62f, 0.42f}},
            {0, -1, "SouthChannelWatch", {0.72f, 0.90f, 0.64f}},
        };
        for (const auto& op : kOutposts) {
            streaming::WorldPartitionCellDesc d{};
            d.cellX = op.cx;
            d.cellZ = op.cz;
            d.cellName = op.name;
            d.centerOffset = {0.0f, -0.35f, 0.0f};
            d.prefabVfsPath = "assets://assets/prefabs/archipelago_outpost.prefab.json";
            d.enableHlodProxy = true;
            d.hlodPrimitiveMeshId = static_cast<uint32_t>(PrimitiveMesh::Cylinder);
            d.hlodScale = {1.15f, 4.2f, 1.15f};
            d.hlodColor[0] = op.color[0];
            d.hlodColor[1] = op.color[1];
            d.hlodColor[2] = op.color[2];
            d.hlodColor[3] = 1.0f;
            wp.RegisterCell(d);
        }
    }

    void InitHarborQuestAndScript(World& world) {
        auto& qs = GetQuests();
        qs.ClearAll();
        gameplay::QuestDef q{};
        q.id = "lighthouse_commission";
        q.titleZh = "守望者的灯塔委托";
        q.titleEn = "Warden's Lighthouse Commission";
        q.descriptionZh = "收集日落港海域的 3 枚海上导航信标，再回到码头向老海伦复命。";
        q.descriptionEn = "Gather 3 Sea Beacons around Sunset Harbor, then report back to Old Helen.";
        q.rewardTextZh = "港口庆典灯笼与星尘烟火";
        q.rewardTextEn = "Harbor Celebration Lantern & Fireworks";

        gameplay::QuestStage st0{};
        st0.id = "gather_beacons";
        st0.summaryZh = "驾船或涉水收集 3 枚海上导航信标";
        st0.summaryEn = "Collect 3 glowing Sea Beacons";
        st0.objectives.push_back(
            {"collect_beacons", "收集海上信标", "Collect Sea Beacons", 0, 3});
        q.stages.push_back(std::move(st0));

        gameplay::QuestStage st1{};
        st1.id = "return_warden";
        st1.summaryZh = "返回码头向港口守望者复命";
        st1.summaryEn = "Return to the Harbor Warden";
        st1.objectives.push_back(
            {"report_warden", "与守望者对话交付委托", "Talk to Warden to complete", 0, 1});
        q.stages.push_back(std::move(st1));
        qs.RegisterQuest(std::move(q));

        std::string err;
        (void)GetDialogue().LoadTreeFromVfs(
            GetVfs(), "assets://assets/dialogues/harbor_keeper.dialogue.json", &err);
        if (GetXtScript().LoadFromVfs(GetVfs(), "harbor_keeper",
                                      "assets://assets/scripts/harbor_keeper.xts", &err, true)) {
            (void)GetXtScript().CallHook("harbor_keeper", "onInit", world, wardenEntity_, 0.0f);
        }
    }

    void OpenWardenDialogue(World& world) {
        if (GetXtScript().HasFunction("harbor_keeper", "onTalk")) {
            (void)GetXtScript().CallHook("harbor_keeper", "onTalk", world, wardenEntity_, 0.0f);
        } else {
            (void)GetDialogue().StartDialogue("harbor_keeper", "intro", &GetQuests());
        }
    }

    void InvokeDialogueScriptAction(const gameplay::DialogueActionEvent& ev) {
        if (ev.scriptModule.empty() || ev.scriptFn.empty()) return;
        const std::vector<script::XtValue> args = {
            script::XtValue::Number(
                wardenEntity_.IsValid() ? static_cast<double>(wardenEntity_.Pack()) : 0.0),
            script::XtValue::String(ev.arg),
        };
        (void)GetXtScript().CallFunction(ev.scriptModule, ev.scriptFn, args);
    }

    void SaveGameToSlot(const World& world, uint32_t slotIndex, bool silentAuto) {
        static const char* kWeatherNames[4] = {"SUNSET", "STORM", "DAWN", "NOON"};
        streaming::SaveSlotMetadata meta{};
        meta.slotIndex = slotIndex;
        meta.isAutoSave = (slotIndex == streaming::SaveGameManager::kAutoSaveSlot);
        meta.displayName = meta.isAutoSave ? "AutoSave" : ("Slot " + std::to_string(slotIndex));
        meta.weatherPreset = weatherPreset % 4u;
        meta.weatherName = kWeatherNames[meta.weatherPreset];
        meta.collectedBeacons = lastCollectedBeacons_;
        meta.totalBeacons = 5u;
        meta.playTimeSeconds = simTime_;
        meta.sailingBoat = sailingBoat;
        if (const auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
            meta.playerPosition = pTr->worldMatrix.ExtractTranslation();
        }

        char gpBuf[256];
        std::snprintf(gpBuf, sizeof(gpBuf),
                      "{\"weatherPreset\":%u,\"sailingBoat\":%d,\"playerControlCam\":%d,"
                      "\"orbitCamera\":%d,\"simTime\":%.3f,\"spawnedLanterns\":%u,"
                      "\"collectedBeacons\":%u}",
                      weatherPreset % 4u, sailingBoat ? 1 : 0, playerControlCam ? 1 : 0,
                      orbitCamera ? 1 : 0, simTime_, spawnedLanternCount_, lastCollectedBeacons_);
        const std::string gpCombined =
            std::string(gpBuf) + "\n" + GetQuests().SerializeStateJson();

        std::string err;
        if (GetSaveGame().SaveSlot(GetVfs(), slotIndex, world, meta, gpCombined,
                                   &GetWorldPartition(), &err)) {
            if (!silentAuto) {
                (void)TriggerHaptic(HapticPattern::LightTap);
                char msg[96];
                std::snprintf(msg, sizeof(msg),
                              slotIndex == 0u ? "AUTO-SAVED (SLOT 0)" : "SAVED SLOT %u (CRC32 OK)",
                              slotIndex);
                GetDebugUi().ShowToast(msg, 2.0f, false);
            }
        } else {
            GetDebugUi().ShowToast("SAVE FAILED: " + err, 2.6f, true);
        }
    }

    void LoadGameFromSlot(World& world, uint32_t slotIndex) {
        streaming::SaveSlotMetadata meta{};
        std::string gpJson;
        std::string err;
        if (!GetSaveGame().LoadSlot(GetVfs(), slotIndex, world, &meta, &gpJson, &err)) {
            GetDebugUi().ShowToast("LOAD FAILED: " + err, 2.6f, true);
            return;
        }
        weatherPreset = meta.weatherPreset % 4u;
        sailingBoat = meta.sailingBoat;
        simTime_ = meta.playTimeSeconds;
        lastCollectedBeacons_ = meta.collectedBeacons;
        if (!gpJson.empty()) {
            const size_t nl = gpJson.find('\n');
            const std::string line0 = (nl == std::string::npos) ? gpJson : gpJson.substr(0u, nl);
            uint32_t wIdx = weatherPreset;
            int sb = sailingBoat ? 1 : 0;
            int pcc = playerControlCam ? 1 : 0;
            int oc = orbitCamera ? 1 : 0;
            float st = simTime_;
            uint32_t lanterns = spawnedLanternCount_;
            uint32_t beacons = lastCollectedBeacons_;
            if (std::sscanf(line0.c_str(),
                            "{\"weatherPreset\":%u,\"sailingBoat\":%d,\"playerControlCam\":%d,"
                            "\"orbitCamera\":%d,\"simTime\":%f,\"spawnedLanterns\":%u,"
                            "\"collectedBeacons\":%u}",
                            &wIdx, &sb, &pcc, &oc, &st, &lanterns, &beacons) >= 4) {
                weatherPreset = wIdx % 4u;
                sailingBoat = (sb != 0);
                playerControlCam = (pcc != 0);
                orbitCamera = (oc != 0);
                simTime_ = st;
                spawnedLanternCount_ = lanterns;
                lastCollectedBeacons_ = beacons;
            }
            if (nl != std::string::npos && nl + 1u < gpJson.size()) {
                (void)GetQuests().DeserializeStateJson(gpJson.substr(nl + 1u));
            }
        }
        hasChaseCam_ = false;
        hasPlayerCam_ = false;
        RestoreLoadedWorld();
        ApplyWeatherPreset(world, weatherPreset);
        pauseMenuOpen_ = false;
        (void)TriggerHaptic(HapticPattern::LightTap);
        char msg[96];
        std::snprintf(msg, sizeof(msg), "LOADED SLOT %u (CRC32 VERIFIED)", slotIndex);
        GetDebugUi().ShowToast(msg, 2.2f, false);
    }

    void SaveSceneToVfs(const World& world) {
        const std::string json = world.SerializeSceneJson();
        if (GetVfs().WriteText("user://e1_scene.json", json)) {
            GetDebugUi().ShowToast("SAVED user://e1_scene.json", 2.4f, false);
            std::cout << "[EngineDemo] Saved scene to " << GetVfs().ResolvePath("user://e1_scene.json")
                      << " (" << json.size() << " bytes)\n";
        } else {
            GetDebugUi().ShowToast("FAILED TO SAVE SCENE", 2.4f, true);
        }
    }

    void LoadSceneFromVfs(World& world) {
        std::string json;
        if (!GetVfs().ReadText("user://e1_scene.json", json)) {
            GetDebugUi().ShowToast("NO user://e1_scene.json FOUND", 2.4f, true);
            return;
        }
        std::string err;
        if (world.DeserializeSceneJson(json, &err)) {
            RebindNamedHandles(world);
            GetDebugUi().ShowToast("RELOADED user://e1_scene.json", 2.4f, false);
        } else {
            GetDebugUi().ShowToast("SCENE PARSE ERROR: " + err, 3.0f, true);
        }
    }

    EntityId atmosphereEntity_ = kInvalidEntity;
    EntityId oceanEntity_ = kInvalidEntity;
    EntityId terrainEntity_ = kInvalidEntity;
    EntityId orreryRoot_ = kInvalidEntity;
    EntityId playerEntity_ = kInvalidEntity;
    EntityId boatEntity_ = kInvalidEntity;
    EntityId wardenEntity_ = kInvalidEntity;
    EntityId weatherRainEntity_ = kInvalidEntity;
    assets::AssetHandle<assets::EnvironmentAsset> envHandle_{};
    std::vector<EntityId> armRoots_;
    std::vector<EntityId> spawnedProps_;
    float simTime_ = 0.0f;
    float orbitAngle_ = 0.25f;
    float playerCamYaw_ = 0.0f;
    float playerCamPitchOff_ = 0.0f;
    float boatSplashTimer_ = 0.0f;
    Vec3 chaseCamPos_{};
    bool hasChaseCam_ = false;
    Vec3 playerCamTarget_{};
    Vec3 playerCamEye_{};
    bool hasPlayerCam_ = false;
    float playerCamZoomDist_ = 5.6f;
    uint32_t spawnCounter_ = 0u;
    bool chineseUi_ = true;
    bool pauseMenuOpen_ = false;
    bool protoSyncToggle_ = false;
    uint32_t spawnedLanternCount_ = 0u;
    uint32_t lastCollectedBeacons_ = 0u;
    uint32_t selectedSaveSlot_ = 1u;
    bool lanternFestivalActive_ = false;
    std::vector<EntityId> festivalLanterns_;
};

}  // namespace xtengine_demo
