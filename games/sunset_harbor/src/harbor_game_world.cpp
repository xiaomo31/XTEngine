#include "games/sunset_harbor/src/harbor_game.h"

namespace sunset_harbor {

void HarborGame::OnConfigureRenderer(renderer::SceneRendererConfig& cfg) {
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


void HarborGame::OnInit(World& world) {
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


void HarborGame::OnWorldRestored(World& world) {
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


void HarborGame::ApplyWeatherPreset(World& world, uint32_t idx) {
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


void HarborGame::ToggleLanternFestival(World& world) {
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


void HarborGame::ToggleLanHost(World& world) {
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


void HarborGame::SpawnHarborLanternPrefab(World& world) {
    const std::string prefabPath = "game://prefabs/harbor_lantern.prefab.json";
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


void HarborGame::SyncHarborLanternPrototype(World& world) {
    const std::string prefabPath = "game://prefabs/harbor_lantern.prefab.json";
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


void HarborGame::BuildDefaultShowcaseWorld(World& world) {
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


void HarborGame::RebindNamedHandles(World& world) {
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


void HarborGame::SpawnPhysicsCrate(World& world) {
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


void HarborGame::SpawnDynamicProp(World& world) {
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


void HarborGame::SpawnStreamedGltfProp(World& world, const std::string& customPath) {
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


void HarborGame::DespawnLastProp(World& world) {
    if (spawnedProps_.empty()) {
        GetDebugUi().ShowToast("NO SPAWNED PROPS TO REMOVE", 1.8f, true);
        return;
    }
    const EntityId e = spawnedProps_.back();
    spawnedProps_.pop_back();
    world.DestroyEntity(e);
    GetDebugUi().ShowToast("DESPAWNED LAST PROP (SLOT RECYCLED)", 1.8f, false);
}


void HarborGame::RegisterArchipelagoPartitionCells() {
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
        d.prefabVfsPath = "game://prefabs/archipelago_outpost.prefab.json";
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


void HarborGame::InitHarborQuestAndScript(World& world) {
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
        GetVfs(), "game://dialogues/harbor_keeper.dialogue.json", &err);
    if (GetXtScript().LoadFromVfs(GetVfs(), "harbor_keeper",
                                  "game://scripts/harbor_keeper.xts", &err, true)) {
        (void)GetXtScript().CallHook("harbor_keeper", "onInit", world, wardenEntity_, 0.0f);
    }
}


void HarborGame::OpenWardenDialogue(World& world) {
    if (GetXtScript().HasFunction("harbor_keeper", "onTalk")) {
        (void)GetXtScript().CallHook("harbor_keeper", "onTalk", world, wardenEntity_, 0.0f);
    } else {
        (void)GetDialogue().StartDialogue("harbor_keeper", "intro", &GetQuests());
    }
}


void HarborGame::InvokeDialogueScriptAction(const gameplay::DialogueActionEvent& ev) {
    if (ev.scriptModule.empty() || ev.scriptFn.empty()) return;
    const std::vector<script::XtValue> args = {
        script::XtValue::Number(
            wardenEntity_.IsValid() ? static_cast<double>(wardenEntity_.Pack()) : 0.0),
        script::XtValue::String(ev.arg),
    };
    (void)GetXtScript().CallFunction(ev.scriptModule, ev.scriptFn, args);
}


void HarborGame::SaveGameToSlot(const World& world, uint32_t slotIndex, bool silentAuto) {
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


void HarborGame::LoadGameFromSlot(World& world, uint32_t slotIndex) {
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


void HarborGame::SaveSceneToVfs(const World& world) {
    const std::string json = world.SerializeSceneJson();
    if (GetVfs().WriteText("user://e1_scene.json", json)) {
        GetDebugUi().ShowToast("SAVED user://e1_scene.json", 2.4f, false);
        std::cout << "[EngineDemo] Saved scene to " << GetVfs().ResolvePath("user://e1_scene.json")
                  << " (" << json.size() << " bytes)\n";
    } else {
        GetDebugUi().ShowToast("FAILED TO SAVE SCENE", 2.4f, true);
    }
}


void HarborGame::LoadSceneFromVfs(World& world) {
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


}  // namespace sunset_harbor
