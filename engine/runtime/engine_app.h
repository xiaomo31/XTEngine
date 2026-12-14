#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/ai/ai_system.h"
#include "engine/animation/animation_system.h"
#include "engine/assets/asset_manager.h"
#include "engine/audio/audio_engine.h"
#include "engine/core/event_bus.h"
#include "engine/core/fixed_clock.h"
#include "engine/core/job_system.h"
#include "engine/core/vfs.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/editor/editor_context.h"
#include "engine/gameplay/dialogue_system.h"
#include "engine/gameplay/quest_system.h"
#include "engine/net/replication.h"
#include "engine/physics/cloth_solver.h"
#include "engine/physics/physics_world.h"
#include "engine/runtime/mobile_polish.h"
#include "engine/script/hot_reload_manager.h"
#include "engine/script/xtscript_vm.h"
#include "engine/streaming/save_game.h"
#include "engine/streaming/world_partition.h"
#include "engine/terrain/terrain_system.h"
#include "engine/ui/flex_ui.h"
#include "engine/ui/ttf_sdf_font.h"
#include "engine/vfx/particle_system.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/renderer/ui/debug_ui.h"
#include "engine/rhi/core/rhi.h"
#include "engine/rhi/platform/platform.h"

namespace engine::runtime {

struct EngineAppConfig {
    std::string title = "XTEngine";
    uint32_t width = 1280u;
    uint32_t height = 720u;
    uint32_t headlessMaxFrames = 12u;
    uint32_t maxFrames = 0u;  // 0 = unlimited in real window mode
    double fixedDeltaSeconds = 1.0 / 60.0;
    uint32_t jobWorkerThreads = 0u;  // 0 = auto
    uint32_t dynamicEntityCapacity = 256u;
    bool forceHeadless = false;
    bool showUiByDefault = true;
    bool enableEditor = true;
    bool startInPlayMode = false;
    bool enablePhysics = true;
    bool enableOceanBuoyancyReadback = true;
    bool enableAudio = true;
    bool syncEcsPrimaryCamera = false;
    float assetUploadBudgetMs = 2.0f;
    bool enableAssetHotReload = true;
    std::string gameplayModulePath;
    bool enableGameplayHotReload = true;
    std::string assetsMountRoot = ".";
    std::string gameContentRoot;  // Optional per-game content root mounted at game://
    std::string userMountRoot = "build";
    // E13: Android 原生实机精品化（Vulkan PipelineCache 持久化、DRS 闭环自适应稳帧与刷新率步调）
    bool enablePipelineCache = true;
    std::string pipelineCacheVfsPath = "user://vk_pipeline_cache.bin";
    bool enableDynamicResolution = false;
    float drsMinScale = 0.70f;
    uint32_t targetRefreshHz = 60u;
    // E15: .xtpak 零散文件挂载与大世界 World Partition 流式分区
    bool enableWorldPartition = true;
    std::string autoMountPakPath;
    std::vector<uint8_t> autoMountPakBytes;
    std::string autoMountPakLabel = "apk://game.xtpak";
};

// E1: XTEngine application runtime orchestrating FixedClock, JobSystem, EventBus, VFS,
// Sparse-Set World, RenderSceneBridge, SceneRenderer, DebugUiContext, and WindowHost.
// Strictly follows ENG-C-01 (zero native graphics/window types, zero WaitIdle).
class EngineApp {
public:
    EngineApp() = default;
    virtual ~EngineApp();

    EngineApp(const EngineApp&) = delete;
    EngineApp& operator=(const EngineApp&) = delete;

    // Runs full Initialize -> Main Loop -> Shutdown lifecycle; returns process exit code (0 = ok)
    int Run(const EngineAppConfig& config);

    void RequestQuit() noexcept { quitRequested_ = true; }
    bool IsRealWindow() const noexcept { return hasRealWindow_; }
    bool IsAndroidNativeWindow() const noexcept {
        return host_ && host_->GetBackend() == rhi::platform::WindowBackend::NativeAndroid;
    }
    rhi::Extent2D GetFramebufferExtent() const noexcept {
        return host_ ? host_->GetFramebufferSize() : rhi::Extent2D{config_.width, config_.height};
    }
    void TriggerJump() noexcept { gameplayInput_.jumpPressed = true; }
    bool IsUiVisible() const noexcept { return uiVisible_; }
    void SetUiVisible(bool visible) noexcept;
    void SetFreeCameraKeyboardEnabled(bool enabled) noexcept { freeCamKeyboardEnabled_ = enabled; }
    bool IsFreeCameraKeyboardEnabled() const noexcept { return freeCamKeyboardEnabled_; }

    struct GameplayInput {
        float wasdForward = 0.0f;
        float wasdRight = 0.0f;
        float altForward = 0.0f;  // I/K or Up/Down arrows
        float altRight = 0.0f;    // L/J or Right/Left arrows
        float zoomDelta = 0.0f;   // Desktop mouse wheel OR Android two-finger pinch-to-zoom (E13)
        bool sprint = false;
        bool jumpDown = false;
        bool jumpPressed = false;
    };
    const GameplayInput& GetGameplayInput() const noexcept { return gameplayInput_; }
    bool ConsumeJumpPressed() noexcept {
        const bool p = gameplayInput_.jumpPressed;
        gameplayInput_.jumpPressed = false;
        return p;
    }

    engine::JobSystem& GetJobs() noexcept { return jobs_; }
    engine::EventBus& GetEvents() noexcept { return events_; }
    engine::Vfs& GetVfs() noexcept { return vfs_; }
    engine::FixedClock& GetClock() noexcept { return clock_; }
    assets::AssetManager& GetAssets() noexcept { return assets_; }
    ecs::World& GetWorld() noexcept { return world_; }
    ecs::RenderSceneBridge& GetBridge() noexcept { return bridge_; }
    editor::EditorContext& GetEditor() noexcept { return editor_; }
    physics::PhysicsWorld& GetPhysics() noexcept { return physics_; }
    const physics::PhysicsWorld& GetPhysics() const noexcept { return physics_; }
    physics::ClothSolver& GetCloth() noexcept { return cloth_; }
    const physics::ClothSolver& GetCloth() const noexcept { return cloth_; }
    animation::AnimationSystem& GetAnimation() noexcept { return animSystem_; }
    const animation::AnimationSystem& GetAnimation() const noexcept { return animSystem_; }
    audio::AudioEngine& GetAudio() noexcept { return audio_; }
    const audio::AudioEngine& GetAudio() const noexcept { return audio_; }
    script::HotReloadManager& GetScripts() noexcept { return scripts_; }
    const script::HotReloadManager& GetScripts() const noexcept { return scripts_; }
    script::XtScriptVm& GetXtScript() noexcept { return xtScript_; }
    const script::XtScriptVm& GetXtScript() const noexcept { return xtScript_; }
    gameplay::QuestSystem& GetQuests() noexcept { return quests_; }
    const gameplay::QuestSystem& GetQuests() const noexcept { return quests_; }
    gameplay::DialogueSystem& GetDialogue() noexcept { return dialogue_; }
    const gameplay::DialogueSystem& GetDialogue() const noexcept { return dialogue_; }
    vfx::ParticleSystem& GetParticles() noexcept { return particles_; }
    const vfx::ParticleSystem& GetParticles() const noexcept { return particles_; }
    terrain::TerrainSystem& GetTerrain() noexcept { return terrain_; }
    const terrain::TerrainSystem& GetTerrain() const noexcept { return terrain_; }
    ai::AiSystem& GetAi() noexcept { return ai_; }
    const ai::AiSystem& GetAi() const noexcept { return ai_; }
    ui::SdfFontAtlas& GetSdfFont() noexcept { return sdfFont_; }
    const ui::SdfFontAtlas& GetSdfFont() const noexcept { return sdfFont_; }
    streaming::WorldPartitionSystem& GetWorldPartition() noexcept { return worldPartition_; }
    const streaming::WorldPartitionSystem& GetWorldPartition() const noexcept {
        return worldPartition_;
    }
    streaming::SaveGameManager& GetSaveGame() noexcept { return saveGame_; }
    const streaming::SaveGameManager& GetSaveGame() const noexcept { return saveGame_; }
    net::NetSession& GetNetSession() noexcept { return netSession_; }
    const net::NetSession& GetNetSession() const noexcept { return netSession_; }
    // E15: Rebinds all runtime subsystems cleanly after World deserialization (zero WaitIdle)
    void RestoreLoadedWorld();
    const PipelineCacheReport& GetPipelineCacheReport() const noexcept {
        return pipelineCacheReport_;
    }
    FramePacer& GetFramePacer() noexcept { return framePacer_; }
    const FramePacer& GetFramePacer() const noexcept { return framePacer_; }
    HudCollapseStateMachine& GetHudCollapse() noexcept { return hudCollapse_; }
    const HudCollapseStateMachine& GetHudCollapse() const noexcept { return hudCollapse_; }
    void SetTargetRefreshHz(uint32_t hz) noexcept;
    void ToggleImmersiveHud() noexcept;
    renderer::SceneRenderer* GetRenderer() noexcept { return sceneRenderer_.get(); }
    renderer::ui::DebugUiContext& GetDebugUi() noexcept { return debugUi_; }
    const ecs::BridgeSyncStats& GetLastBridgeStats() const noexcept { return lastBridgeStats_; }
    uint64_t GetFrameIndex() const noexcept { return frameIndex_; }

protected:
    // Override hooks for concrete games / demos
    virtual void OnConfigureRenderer(renderer::SceneRendererConfig& cfg) { (void)cfg; }
    virtual void OnInit(ecs::World& world) { (void)world; }
    virtual void OnWorldRestored(ecs::World& world) { (void)world; }
    virtual void OnKeyDown(uint32_t keyCode) { (void)keyCode; }
    virtual void OnFilesDropped(const std::vector<std::string>& paths) { (void)paths; }
    virtual void OnFixedUpdate(ecs::World& world, float fixedDt) {
        (void)world;
        (void)fixedDt;
    }
    virtual void OnUpdate(ecs::World& world, float dtSeconds,
                          const renderer::scene::CameraInputState& camInput,
                          bool uiCapturesMouse) {
        (void)world;
        (void)dtSeconds;
        (void)camInput;
        (void)uiCapturesMouse;
    }
    virtual void OnBuildUi(ecs::World& world, renderer::ui::DebugUiContext& ui,
                           renderer::SceneRenderer& renderer,
                           const ecs::BridgeSyncStats& bridgeStats) {
        (void)world;
        (void)ui;
        (void)renderer;
        (void)bridgeStats;
    }
    virtual void OnBuildPlayHud(ecs::World& world, renderer::ui::DebugUiContext& ui,
                                renderer::SceneRenderer& renderer,
                                const ecs::BridgeSyncStats& bridgeStats) {
        (void)world;
        (void)ui;
        (void)renderer;
        (void)bridgeStats;
    }
    // E12: Flex elastic game UI + TrueType SDF bilingual Chinese/English vector text (single DrawCall)
    virtual bool OnBuildFlexUi(ecs::World& world, ui::SdfFontAtlas& font, float viewportW,
                               float viewportH, const ui::UiPointerState& pointer,
                               std::vector<renderer::passes::HudVertex>& outOverlayVerts) {
        (void)world;
        (void)font;
        (void)viewportW;
        (void)viewportH;
        (void)pointer;
        (void)outOverlayVerts;
        return false;
    }
    virtual void OnShutdown(ecs::World& world) { (void)world; }

private:
    void ShutdownAll();

    EngineAppConfig config_{};
    engine::JobSystem jobs_;
    engine::EventBus events_;
    engine::Vfs vfs_;
    engine::FixedClock clock_{};
    assets::AssetManager assets_;
    ecs::World world_;
    ecs::RenderSceneBridge bridge_;
    ecs::BridgeSyncStats lastBridgeStats_{};
    editor::EditorContext editor_;
    physics::PhysicsWorld physics_;
    physics::ClothSolver cloth_;
    animation::AnimationSystem animSystem_;
    audio::AudioEngine audio_;
    script::HotReloadManager scripts_;
    script::XtScriptVm xtScript_;
    gameplay::QuestSystem quests_;
    gameplay::DialogueSystem dialogue_;
    vfx::ParticleSystem particles_;
    terrain::TerrainSystem terrain_;
    ai::AiSystem ai_;
    ui::SdfFontAtlas sdfFont_{};
    streaming::WorldPartitionSystem worldPartition_;
    streaming::SaveGameManager saveGame_;
    net::NetSession netSession_;
    FramePacer framePacer_{60u};
    PipelineCacheReport pipelineCacheReport_{};
    HudCollapseStateMachine hudCollapse_{};
    bool audioPausedByBackground_ = false;
    bool prePauseAudioMuted_ = false;
    uint64_t lastOceanFieldGen_ = 0u;
    GameplayInput gameplayInput_{};
    bool freeCamKeyboardEnabled_ = true;
    std::vector<renderer::passes::HudVertex> combinedOverlayVerts_;

    std::unique_ptr<rhi::platform::WindowHost> host_;
    std::unique_ptr<rhi::platform::DisplayManager> displayMgr_;
    std::unique_ptr<rhi::platform::InputController> inputCtrl_;
    std::unique_ptr<rhi::platform::TextAndClipboardService> textSvc_;
    std::unique_ptr<rhi::platform::PlatformPowerAndPresent> powerSvc_;

    std::unique_ptr<rhi::Device> device_;
    rhi::Handle<rhi::SwapChain> swapChain_{};
    std::unique_ptr<renderer::SceneRenderer> sceneRenderer_;
    renderer::ui::DebugUiContext debugUi_{};

    bool hasRealWindow_ = false;
    bool uiVisible_ = true;
    bool quitRequested_ = false;
    uint64_t frameIndex_ = 0u;
};

}  // namespace engine::runtime
