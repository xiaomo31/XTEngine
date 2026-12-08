#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/ai/ai_system.h"
#include "engine/assets/asset_manager.h"
#include "engine/audio/audio_engine.h"
#include "engine/core/vfs.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/editor/gizmo_3d.h"
#include "engine/editor/undo_stack.h"
#include "engine/physics/physics_world.h"
#include "engine/script/hot_reload_manager.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/renderer/ui/debug_ui.h"

namespace engine::editor {

enum class EditorMode : uint8_t {
    Edit = 0,
    Play = 1,  // Play-In-Editor (PIE) sandbox
};

enum class PickMethod : uint8_t {
    None = 0,
    VisBufferGpu = 1,
    CpuRaycast = 2,
    HierarchyPanel = 3,
};

inline const char* PickMethodName(PickMethod m) noexcept {
    switch (m) {
        case PickMethod::None: return "NONE";
        case PickMethod::VisBufferGpu: return "VISBUF 1X1";
        case PickMethod::CpuRaycast: return "RAYCAST";
        case PickMethod::HierarchyPanel: return "HIERARCHY";
    }
    return "NONE";
}

// E3: Zero-dependency built-in 3D Scene Editor orchestrating:
//  - 1x1 Visibility Buffer pixel-exact GPU picking + CPU raycast fallback (ENG-C-07)
//  - 3D Transform Gizmo (Translate / Rotate / Scale)
//  - Hierarchy tree & live Inspector panels on DebugUiContext
//  - Reversible Undo/Redo command stack
//  - Play-In-Editor (PIE) lossless snapshot isolation (ENG-C-08)
class EditorContext {
public:
    EditorContext() = default;

    void SetEnabled(bool enabled) noexcept { enabled_ = enabled; }
    bool IsEnabled() const noexcept { return enabled_; }
    void SetHideEditorPanelsInPlayMode(bool hide) noexcept { hideEditorPanelsInPlayMode_ = hide; }
    bool GetHideEditorPanelsInPlayMode() const noexcept { return hideEditorPanelsInPlayMode_; }

    EditorMode GetMode() const noexcept { return mode_; }
    bool IsInPlayMode() const noexcept { return mode_ == EditorMode::Play; }

    void SelectEntity(ecs::EntityId entity, PickMethod source = PickMethod::HierarchyPanel);
    ecs::EntityId GetSelectedEntity() const noexcept { return selectedEntity_; }
    PickMethod GetLastPickMethod() const noexcept { return lastPickMethod_; }
    uint32_t GetLastPickPrimitiveId() const noexcept { return lastPickPrimitiveId_; }

    Gizmo3D& GetGizmo() noexcept { return gizmo_; }
    const Gizmo3D& GetGizmo() const noexcept { return gizmo_; }
    void SetShowNavMeshOverlay(bool show) noexcept { showNavMeshOverlay_ = show; }
    bool GetShowNavMeshOverlay() const noexcept { return showNavMeshOverlay_; }
    UndoStack& GetUndoStack() noexcept { return undoStack_; }
    const UndoStack& GetUndoStack() const noexcept { return undoStack_; }

    void SetWorldRestoredCallback(std::function<void(ecs::World&)> cb) {
        onWorldRestored_ = std::move(cb);
    }

    // Play-In-Editor (PIE) sandbox entry / lossless rollback exit (ENG-C-08)
    bool EnterPie(ecs::World& world, renderer::ui::DebugUiContext* ui = nullptr);
    bool ExitPie(ecs::World& world, ecs::RenderSceneBridge& bridge,
                 renderer::SceneRenderer& renderer, assets::AssetManager* assetMgr = nullptr,
                 renderer::ui::DebugUiContext* ui = nullptr);
    bool TogglePie(ecs::World& world, ecs::RenderSceneBridge& bridge,
                   renderer::SceneRenderer& renderer, assets::AssetManager* assetMgr = nullptr,
                   renderer::ui::DebugUiContext* ui = nullptr);

    // Analytical ray-sphere picking across visible MeshRenderer entities (fallback & ENG-C-07 parity check)
    static ecs::EntityId PickEntityByRay(const ecs::World& world,
                                         const renderer::scene::FpsCamera& camera, float normX,
                                         float normY, float aspect) noexcept;

    // Harvests completed 1x1 Visibility Buffer async GPU pick result if available
    bool PollPickResults(ecs::World& world, const ecs::RenderSceneBridge& bridge,
                         renderer::SceneRenderer& renderer,
                         renderer::ui::DebugUiContext* ui = nullptr);

    // Requests a 1x1 GPU VisBuffer pick (or Physics BVH / analytical raycast when VisBuffer is off)
    void TriggerViewportPick(ecs::World& world, renderer::SceneRenderer& renderer, float mouseX,
                             float mouseY, uint32_t fbW, uint32_t fbH,
                             renderer::ui::DebugUiContext* ui = nullptr,
                             const physics::PhysicsWorld* physicsWorld = nullptr);

    // Undo / Redo / Delete / Duplicate / Focus convenience actions
    bool Undo(ecs::World& world, renderer::ui::DebugUiContext* ui = nullptr);
    bool Redo(ecs::World& world, renderer::ui::DebugUiContext* ui = nullptr);
    bool DeleteSelected(ecs::World& world, renderer::ui::DebugUiContext* ui = nullptr);
    ecs::EntityId DuplicateSelected(ecs::World& world, renderer::ui::DebugUiContext* ui = nullptr);
    ecs::EntityId CreatePrimitiveEntity(ecs::World& world, ecs::PrimitiveMesh primitive,
                                        ecs::EntityId parent = ecs::kInvalidEntity,
                                        renderer::ui::DebugUiContext* ui = nullptr);
    ecs::EntityId CreateStreamedGltfEntity(ecs::World& world, const std::string& vfsPath,
                                           renderer::ui::DebugUiContext* ui = nullptr);
    void FocusCameraOnSelected(const ecs::World& world, renderer::SceneRenderer& renderer) const;

    // Processes Gizmo drag, viewport click-to-pick, and builds Hierarchy + Inspector panels.
    // Returns true if Editor UI or Gizmo captured mouse input (camera should not orbit/drag).
    bool UpdateAndBuildOverlay(ecs::World& world, ecs::RenderSceneBridge& bridge,
                               renderer::SceneRenderer& renderer, assets::AssetManager& assets,
                               const Vfs& vfs, renderer::ui::DebugUiContext& ui,
                               const renderer::ui::UiInputState& uiInput,
                               const ecs::BridgeSyncStats& bridgeStats,
                               std::vector<renderer::passes::HudVertex>& outOverlayVertices,
                               physics::PhysicsWorld* physicsWorld = nullptr,
                               audio::AudioEngine* audioEngine = nullptr,
                               script::HotReloadManager* scriptMgr = nullptr,
                               const ai::AiSystem* aiSystem = nullptr);

    // Keyboard shortcuts (returns true if consumed)
    bool HandleKeyDown(uint32_t keyCode, bool ctrlHeld, ecs::World& world,
                       ecs::RenderSceneBridge& bridge, renderer::SceneRenderer& renderer,
                       assets::AssetManager& assets, renderer::ui::DebugUiContext* ui = nullptr);

private:
    void BuildHierarchyPanel(ecs::World& world, ecs::RenderSceneBridge& bridge,
                             renderer::SceneRenderer& renderer, assets::AssetManager& assets,
                             const Vfs& vfs, renderer::ui::DebugUiContext& ui,
                             const ecs::BridgeSyncStats& bridgeStats,
                             const physics::PhysicsWorld* physicsWorld,
                             audio::AudioEngine* audioEngine,
                             script::HotReloadManager* scriptMgr,
                             const ai::AiSystem* aiSystem);
    void EmitNavMeshOverlay(const ai::AiSystem& aiSystem, const renderer::scene::FpsCamera& camera,
                            uint32_t fbW, uint32_t fbH,
                            std::vector<renderer::passes::HudVertex>& outOverlayVertices) const;
    void BuildInspectorPanel(ecs::World& world, renderer::SceneRenderer& renderer,
                             const Vfs& vfs, renderer::ui::DebugUiContext& ui,
                             physics::PhysicsWorld* physicsWorld,
                             audio::AudioEngine* audioEngine,
                             script::HotReloadManager* scriptMgr);
    void CollectHierarchyTree(const ecs::World& world, ecs::EntityId node, uint32_t depth,
                              std::vector<std::pair<ecs::EntityId, uint32_t>>& outList) const;
    ecs::EntityId FindEntityByName(const ecs::World& world, const std::string& name) const;

    bool enabled_ = true;
    bool hideEditorPanelsInPlayMode_ = false;
    bool showNavMeshOverlay_ = false;
    EditorMode mode_ = EditorMode::Edit;
    ecs::EntityId selectedEntity_ = ecs::kInvalidEntity;
    std::string selectedNameBeforePie_;
    std::string pieEditSnapshotJson_;

    Gizmo3D gizmo_{};
    UndoStack undoStack_{128u};
    PickMethod lastPickMethod_ = PickMethod::None;
    uint32_t lastPickPrimitiveId_ = 0u;
    uint64_t nextPickSeq_ = 1u;
    uint32_t createCounter_ = 0u;

    // Viewport click-vs-drag tracking (so camera drag doesn't accidentally re-pick)
    bool viewportPressActive_ = false;
    float viewportPressX_ = 0.0f;
    float viewportPressY_ = 0.0f;

    std::function<void(ecs::World&)> onWorldRestored_;
};

}  // namespace engine::editor
