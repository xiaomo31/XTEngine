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

namespace sunset_harbor {

using namespace engine;
using namespace engine::ecs;
using namespace engine::runtime;

struct DemoSpawnedEvent {
    EntityId entity = kInvalidEntity;
    uint32_t totalSpawned = 0;
};

// Sunset Harbor — flagship XTEngine 3D open-world game project (games/sunset_harbor/)
// Strictly depends only on public engine/ APIs; mounts game-specific content via game://
class HarborGame final : public EngineApp {
public:
    bool orbitCamera = false;
    bool startOrbitRequested = false;
    bool playerControlCam = true;
    bool sailingBoat = false;
    uint32_t weatherPreset = 0u;
    std::string initialLoadScenePath;
    std::string dumpScenePath;

protected:
    // --- EngineApp Lifecycle Overrides ---
    void OnConfigureRenderer(renderer::SceneRendererConfig& cfg) override;
    void OnInit(World& world) override;
    void OnWorldRestored(World& world) override;
    void OnKeyDown(uint32_t keyCode) override;
    void OnFilesDropped(const std::vector<std::string>& paths) override;
    void OnFixedUpdate(World& world, float fixedDt) override;
    void OnUpdate(World& world, float dtSeconds, const renderer::scene::CameraInputState& camInput,
                  bool uiCapturesMouse) override;
    void OnBuildPlayHud(World& world, renderer::ui::DebugUiContext& ui,
                        renderer::SceneRenderer& renderer,
                        const ecs::BridgeSyncStats& bridgeStats) override;
    bool OnBuildFlexUi(World& world, ui::SdfFontAtlas& font, float viewportW, float viewportH,
                       const ui::UiPointerState& pointer,
                       std::vector<renderer::passes::HudVertex>& outOverlayVerts) override;
    void OnBuildUi(World& world, renderer::ui::DebugUiContext& ui,
                   renderer::SceneRenderer& renderer,
                   const ecs::BridgeSyncStats& bridgeStats) override;

    // --- World Construction, Weather, Prefabs, Quest/Script, Streaming, SaveGame & LAN ---
    void ApplyWeatherPreset(World& world, uint32_t idx);
    void ToggleBoardBoat(World& world);
    void ToggleLanternFestival(World& world);
    void ToggleLanHost(World& world);
    void SpawnHarborLanternPrefab(World& world);
    void SyncHarborLanternPrototype(World& world);
    void BuildDefaultShowcaseWorld(World& world);
    void RebindNamedHandles(World& world);
    void SpawnPhysicsCrate(World& world);
    void SpawnDynamicProp(World& world);
    void SpawnStreamedGltfProp(World& world, const std::string& customPath = {});
    void DespawnLastProp(World& world);
    void RegisterArchipelagoPartitionCells();
    void InitHarborQuestAndScript(World& world);
    void OpenWardenDialogue(World& world);
    void InvokeDialogueScriptAction(const gameplay::DialogueActionEvent& ev);
    void SaveGameToSlot(const World& world, uint32_t slotIndex, bool silentAuto);
    void LoadGameFromSlot(World& world, uint32_t slotIndex);
    void SaveSceneToVfs(const World& world);
    void LoadSceneFromVfs(World& world);

private:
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

}  // namespace sunset_harbor
