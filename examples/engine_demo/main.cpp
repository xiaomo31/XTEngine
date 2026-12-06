#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/runtime/engine_app.h"

namespace {

using namespace engine;
using namespace engine::ecs;
using namespace engine::runtime;

struct DemoSpawnedEvent {
    EntityId entity = kInvalidEntity;
    uint32_t totalSpawned = 0;
};

class XTEngineE1Demo final : public EngineApp {
public:
    bool orbitCamera = true;
    bool startOrbitRequested = false;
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
        cfg.enableCsmShadows = true;
        cfg.enableRayTracedShadows = true;
        cfg.enableClusteredLighting = true;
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

        // In Editor Edit mode, pre-select the streamed glTF robot so the 3D Transform Gizmo shines on launch
        if (GetEditor().IsEnabled()) {
            world.ForEach<TagComponent>([&](EntityId eid, const TagComponent& tag) {
                if (tag.name == "StreamedGltf_Robot") {
                    GetEditor().SelectEntity(eid, editor::PickMethod::HierarchyPanel);
                }
            });
            if (!startOrbitRequested) {
                orbitCamera = false;
            }
        }

        if (!dumpScenePath.empty()) {
            const std::string json = world.SerializeSceneJson();
            if (GetVfs().WriteText(dumpScenePath, json)) {
                std::cout << "[EngineDemo] Saved ECS scene JSON to " << dumpScenePath << "\n";
            }
        }

        if (auto* r = GetRenderer()) {
            r->GetCamera().SetPosition(6.8f, 5.1f, 8.6f);
            r->GetCamera().SetAngles(-0.66f, -0.32f);
        }
    }

    void OnWorldRestored(World& world) override { RebindNamedHandles(world); }

    void OnKeyDown(uint32_t keyCode) override {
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
        } else if (keyCode == 'O' || keyCode == 'o' || keyCode == 32u) {
            orbitCamera = !orbitCamera;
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

        // 2. Gently bob spawned user entities above the harbor deck
        for (size_t i = 0; i < spawnedProps_.size(); ++i) {
            if (auto* tr = world.TryGet<TransformComponent>(spawnedProps_[i])) {
                const float phase = simTime_ * 1.9f + static_cast<float>(i) * 0.9f;
                Vec3 p = tr->position;
                p.y = 1.45f + 0.28f * std::sin(phase);
                tr->SetPosition(p);
            }
        }
    }

    void OnUpdate(World&, float dtSeconds, const renderer::scene::CameraInputState& camInput,
                  bool uiCapturesMouse) override {
        if (!uiCapturesMouse && (camInput.moveForward != 0.0f || camInput.moveRight != 0.0f ||
                                 camInput.moveUp != 0.0f)) {
            orbitCamera = false;
        }
        if (orbitCamera) {
            orbitAngle_ += dtSeconds * 0.24f;
            if (auto* r = GetRenderer()) {
                constexpr float kRadius = 11.6f;
                const float cx = std::sin(orbitAngle_) * kRadius;
                const float cz = std::cos(orbitAngle_) * kRadius;
                const float cy = 5.25f + 0.30f * std::sin(orbitAngle_ * 0.7f);
                const float dx = -cx;
                const float dy = 1.65f - cy;
                const float dz = -cz;
                const float horiz = std::sqrt(dx * dx + dz * dz);
                const float yaw = std::atan2(dx, -dz);
                const float pitch = std::atan2(dy, std::max(horiz, 1e-4f));
                r->GetCamera().SetPosition(cx, cy, cz);
                r->GetCamera().SetAngles(yaw, pitch);
            }
        }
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
        auto& oc = world.Emplace<OceanComponent>(oceanEntity_);
        oc.enabled = true;
        oc.waterLevel = -0.35f;
        oc.windSpeed = 14.5f;
        oc.choppiness = 1.35f;
        oc.waveAmplitude = 1.15f;
        oc.turbidity = 1.0f;
        oc.dirty = true;

        // 2. Architectural Harbor Platform above FFT Ocean
        const EntityId harborRoot = world.CreateEntity("HarborRoot");
        auto& hrTr = world.Emplace<TransformComponent>(harborRoot);
        hrTr.SetPosition({0.0f, 0.35f, 0.0f});

        // Main tiled marble/stone deck slab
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
        world.SetParent(deck, harborRoot);

        // Stepped inner plinth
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
            world.SetParent(beacon, pillar);
        }

        // 3. Multi-level animated hierarchical Orbital Orrery (Root -> Arm -> Satellites + Lights)
        orreryRoot_ = world.CreateEntity("OrreryRoot");
        auto& orTr = world.Emplace<TransformComponent>(orreryRoot_);
        orTr.SetPosition({0.0f, 2.55f, 0.0f});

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
    }

    void RebindNamedHandles(World& world) {
        atmosphereEntity_ = kInvalidEntity;
        oceanEntity_ = kInvalidEntity;
        orreryRoot_ = kInvalidEntity;
        armRoots_.clear();
        spawnedProps_.clear();

        world.ForEach<TagComponent>([&](EntityId eid, const TagComponent& tag) {
            if (tag.name == "SkyAtmosphere") {
                atmosphereEntity_ = eid;
            } else if (tag.name == "PacificOcean") {
                oceanEntity_ = eid;
            } else if (tag.name == "OrreryRoot") {
                orreryRoot_ = eid;
            } else if (tag.name.rfind("OrbitalArm_", 0) == 0) {
                armRoots_.push_back(eid);
            } else if (tag.name.rfind("DynamicProp_", 0) == 0) {
                spawnedProps_.push_back(eid);
            }
        });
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
    EntityId orreryRoot_ = kInvalidEntity;
    assets::AssetHandle<assets::EnvironmentAsset> envHandle_{};
    std::vector<EntityId> armRoots_;
    std::vector<EntityId> spawnedProps_;
    float simTime_ = 0.0f;
    float orbitAngle_ = 0.25f;
    uint32_t spawnCounter_ = 0u;
};

}  // namespace

int main(int argc, char** argv) {
    EngineAppConfig cfg{};
    cfg.title = "XTEngine E3 — Built-In 3D Scene Editor + VisBuf Picking + Gizmo + PIE";
    cfg.width = 1280u;
    cfg.height = 720u;
    cfg.headlessMaxFrames = 10u;
    cfg.dynamicEntityCapacity = 256u;
    cfg.enableEditor = true;
    cfg.startInPlayMode = false;

    XTEngineE1Demo demo;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--width" && i + 1 < argc) {
            cfg.width = static_cast<uint32_t>(std::max(128, std::atoi(argv[++i])));
        } else if (arg == "--height" && i + 1 < argc) {
            cfg.height = static_cast<uint32_t>(std::max(128, std::atoi(argv[++i])));
        } else if (arg == "--frames" && i + 1 < argc) {
            cfg.maxFrames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--no-ui") {
            cfg.showUiByDefault = false;
        } else if (arg == "--no-editor") {
            cfg.enableEditor = false;
        } else if (arg == "--play") {
            cfg.startInPlayMode = true;
            demo.orbitCamera = true;
            demo.startOrbitRequested = true;
        } else if (arg == "--no-orbit") {
            demo.orbitCamera = false;
        } else if (arg == "--load-scene" && i + 1 < argc) {
            demo.initialLoadScenePath = argv[++i];
        } else if (arg == "--save-scene" && i + 1 < argc) {
            demo.dumpScenePath = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: engine_demo [--width W] [--height H] [--frames N] [--play] "
                         "[--no-editor] [--no-ui] [--no-orbit] [--load-scene <path>] [--save-scene <path>]\n"
                         "Editor Controls: Click=1x1 VisBuf Pick, Drag RGB Axis=3D Gizmo, "
                         "1/2/3=Move/Rotate/Scale, P=Play/Stop PIE, Z/X=Undo/Redo, F=Focus, "
                         "Del=Delete, G=Stream glTF, O/Space=Orbit, Tab=Toggle UI, WASD/QE=Camera, Esc=Quit\n";
            return 0;
        }
    }

    return demo.Run(cfg);
}
