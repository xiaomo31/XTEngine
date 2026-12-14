#include "engine/editor/editor_context.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "engine/assets/prefab.h"
#include "engine/core/reflect.h"
#include <limits>

namespace engine::editor {

namespace {

const char* kGltfPresets[5] = {
    "(NONE / PRIMITIVE)",
    "assets://assets/models/animated_robot_showcase.glb",
    "assets://assets/models/pbr_showcase.glb",
    "assets://assets/models/gltf_materials_showcase.glb",
    "assets://assets/models/gi_clearcoat_glass_showcase.glb",
};

const char* kGltfShortNames[5] = {
    "PRIMITIVE",
    "ROBOT.GLB",
    "PBR.GLB",
    "MATS.GLB",
    "GLASS.GLB",
};

const char* PrimitiveName(uint32_t meshId) noexcept {
    switch (meshId % 4u) {
        case 0u: return "CUBE";
        case 1u: return "SPHERE";
        case 2u: return "CYLINDER";
        case 3u: return "PLANE";
    }
    return "CUBE";
}

}  // namespace

void EditorContext::SelectEntity(ecs::EntityId entity, PickMethod source) {
    selectedEntity_ = entity;
    lastPickMethod_ = entity.IsValid() ? source : PickMethod::None;
    gizmo_.CancelDrag();
}

ecs::EntityId EditorContext::FindEntityByName(const ecs::World& world,
                                              const std::string& name) const {
    if (name.empty()) return ecs::kInvalidEntity;
    ecs::EntityId found = ecs::kInvalidEntity;
    for (ecs::EntityId e : world.GetAliveEntities()) {
        if (const auto* tag = world.TryGet<ecs::TagComponent>(e)) {
            if (tag->name == name) {
                found = e;
                break;
            }
        }
    }
    return found;
}

bool EditorContext::EnterPie(ecs::World& world, renderer::ui::DebugUiContext* ui) {
    if (mode_ == EditorMode::Play) return false;
    gizmo_.CancelDrag();
    pieEditSnapshotJson_ = world.SerializeSceneJson();
    selectedNameBeforePie_.clear();
    if (const auto* tag = world.TryGet<ecs::TagComponent>(selectedEntity_)) {
        selectedNameBeforePie_ = tag->name;
    }
    mode_ = EditorMode::Play;
    if (ui) ui->ShowToast("ENTERED PLAY-IN-EDITOR (PIE)", 2.0f, false);
    return true;
}

bool EditorContext::ExitPie(ecs::World& world, ecs::RenderSceneBridge& bridge,
                            renderer::SceneRenderer& renderer, assets::AssetManager* assetMgr,
                            renderer::ui::DebugUiContext* ui) {
    if (mode_ != EditorMode::Play) return false;
    gizmo_.CancelDrag();
    bridge.Reset(&renderer, assetMgr);

    std::string err;
    const bool ok = world.DeserializeSceneJson(pieEditSnapshotJson_, &err);
    (void)world.UpdateTransformHierarchy();
    world.SnapshotPreviousTransforms();
    mode_ = EditorMode::Edit;
    selectedEntity_ = FindEntityByName(world, selectedNameBeforePie_);
    if (onWorldRestored_) {
        onWorldRestored_(world);
    }
    if (ui) {
        if (ok) {
            ui->ShowToast("STOPPED PIE (EDIT WORLD RESTORED)", 2.2f, false);
        } else {
            ui->ShowToast("PIE RESTORE ERR: " + err, 3.0f, true);
        }
    }
    return ok;
}

bool EditorContext::TogglePie(ecs::World& world, ecs::RenderSceneBridge& bridge,
                              renderer::SceneRenderer& renderer, assets::AssetManager* assetMgr,
                              renderer::ui::DebugUiContext* ui) {
    if (mode_ == EditorMode::Edit) {
        return EnterPie(world, ui);
    }
    return ExitPie(world, bridge, renderer, assetMgr, ui);
}

ecs::EntityId EditorContext::PickEntityByRay(const ecs::World& world,
                                             const renderer::scene::FpsCamera& camera, float normX,
                                             float normY, float aspect) noexcept {
    constexpr uint32_t kRefW = 1000u;
    const uint32_t kRefH =
        std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(1000.0f / std::max(aspect, 0.1f))));
    Vec3 rayOrig{}, rayDir{};
    Gizmo3D::ScreenToWorldRay(normX * static_cast<float>(kRefW), normY * static_cast<float>(kRefH),
                              kRefW, kRefH, camera, rayOrig, rayDir);

    ecs::EntityId best = ecs::kInvalidEntity;
    float bestT = std::numeric_limits<float>::max();

    for (ecs::EntityId e : world.GetAliveEntities()) {
        const auto* tr = world.TryGet<ecs::TransformComponent>(e);
        const auto* mr = world.TryGet<ecs::MeshRendererComponent>(e);
        if (!tr || !mr || !mr->visible) continue;

        const Vec3 center = tr->worldMatrix.ExtractTranslation();
        const float radius =
            std::max(0.05f, mr->localBoundingRadius * std::max(tr->worldMatrix.ExtractMaxScale(), 1e-3f));

        // Ray-sphere intersection: |o + t*d - c|^2 = r^2
        const Vec3 oc = rayOrig - center;
        const float b = oc.x * rayDir.x + oc.y * rayDir.y + oc.z * rayDir.z;
        const float c = (oc.x * oc.x + oc.y * oc.y + oc.z * oc.z) - radius * radius;
        const float disc = b * b - c;
        if (disc < 0.0f) continue;

        const float sqrtD = std::sqrt(disc);
        float t = -b - sqrtD;
        if (t < camera.GetNearZ()) {
            t = -b + sqrtD;
        }
        if (t >= camera.GetNearZ() && t < bestT) {
            bestT = t;
            best = e;
        }
    }
    return best;
}

bool EditorContext::PollPickResults(ecs::World& world, const ecs::RenderSceneBridge& bridge,
                                    renderer::SceneRenderer& renderer,
                                    renderer::ui::DebugUiContext* ui) {
    renderer::PixelPickResult res{};
    if (!renderer.ConsumePixelPickResult(res)) return false;

    if (res.hit) {
        const ecs::EntityId hitEntity = bridge.FindEntityBySlot(res.instanceSlot);
        if (hitEntity.IsValid() && world.IsAlive(hitEntity)) {
            selectedEntity_ = hitEntity;
            lastPickMethod_ = PickMethod::VisBufferGpu;
            lastPickPrimitiveId_ = res.primitiveId;
            if (ui) {
                const auto* tag = world.TryGet<ecs::TagComponent>(hitEntity);
                char buf[96];
                std::snprintf(buf, sizeof(buf), "PICKED: %s (VISBUF PRIM #%u)",
                              tag ? tag->name.c_str() : "Entity", res.primitiveId);
                ui->ShowToast(buf, 1.8f, false);
            }
            return true;
        }
    }

    selectedEntity_ = ecs::kInvalidEntity;
    lastPickMethod_ = PickMethod::VisBufferGpu;
    lastPickPrimitiveId_ = 0u;
    return true;
}

void EditorContext::TriggerViewportPick(ecs::World& world, renderer::SceneRenderer& renderer,
                                        float mouseX, float mouseY, uint32_t fbW, uint32_t fbH,
                                        renderer::ui::DebugUiContext* ui,
                                        const physics::PhysicsWorld* physicsWorld) {
    if (fbW == 0u || fbH == 0u) return;
    const float normX = std::clamp(mouseX / static_cast<float>(fbW), 0.0f, 1.0f);
    const float normY = std::clamp(mouseY / static_cast<float>(fbH), 0.0f, 1.0f);

    if (renderer.IsVisBufferActive() &&
        renderer.RequestPixelPick(normX, normY, nextPickSeq_++)) {
        return;
    }

    // Q-03: Fallback when Forward+ is active — Physics BVH Raycast first, then analytical sphere raycast
    const float aspect = static_cast<float>(fbW) / static_cast<float>(fbH);
    ecs::EntityId hit = ecs::kInvalidEntity;
    if (physicsWorld) {
        Vec3 rayOrigin{}, rayDir{};
        Gizmo3D::ScreenToWorldRay(mouseX, mouseY, fbW, fbH, renderer.GetCamera(), rayOrigin,
                                  rayDir);
        const auto phit = physicsWorld->Raycast(rayOrigin, rayDir, 260.0f);
        if (phit.hit && world.IsAlive(phit.entity)) {
            hit = phit.entity;
        }
    }
    if (!hit.IsValid()) {
        hit = PickEntityByRay(world, renderer.GetCamera(), normX, normY, aspect);
    }
    SelectEntity(hit, PickMethod::CpuRaycast);
    if (ui && hit.IsValid()) {
        const auto* tag = world.TryGet<ecs::TagComponent>(hit);
        ui->ShowToast(std::string("PICKED (RAY): ") + (tag ? tag->name : "Entity"), 1.6f, false);
    }
}

bool EditorContext::Undo(ecs::World& world, renderer::ui::DebugUiContext* ui) {
    if (mode_ == EditorMode::Play) return false;
    const std::string label = undoStack_.GetUndoLabel();
    if (!undoStack_.Undo(world)) return false;
    if (selectedEntity_.IsValid() && !world.IsAlive(selectedEntity_)) {
        selectedEntity_ = ecs::kInvalidEntity;
    }
    if (onWorldRestored_) onWorldRestored_(world);
    if (ui) ui->ShowToast("UNDO: " + label, 1.6f, false);
    return true;
}

bool EditorContext::Redo(ecs::World& world, renderer::ui::DebugUiContext* ui) {
    if (mode_ == EditorMode::Play) return false;
    const std::string label = undoStack_.GetRedoLabel();
    if (!undoStack_.Redo(world)) return false;
    if (selectedEntity_.IsValid() && !world.IsAlive(selectedEntity_)) {
        selectedEntity_ = ecs::kInvalidEntity;
    }
    if (onWorldRestored_) onWorldRestored_(world);
    if (ui) ui->ShowToast("REDO: " + label, 1.6f, false);
    return true;
}

bool EditorContext::DeleteSelected(ecs::World& world, renderer::ui::DebugUiContext* ui) {
    if (mode_ == EditorMode::Play || !selectedEntity_.IsValid() || !world.IsAlive(selectedEntity_)) {
        return false;
    }
    const std::string beforeJson = world.SerializeSceneJson();
    std::string victimName = "Entity";
    if (const auto* tag = world.TryGet<ecs::TagComponent>(selectedEntity_)) {
        victimName = tag->name;
    }
    world.DestroyEntity(selectedEntity_);
    (void)world.UpdateTransformHierarchy();
    const std::string afterJson = world.SerializeSceneJson();
    undoStack_.PushExecuted(std::make_unique<WorldSnapshotCommand>(
        beforeJson, afterJson, "Delete " + victimName));
    selectedEntity_ = ecs::kInvalidEntity;
    gizmo_.CancelDrag();
    if (ui) ui->ShowToast("DELETED: " + victimName, 1.8f, false);
    return true;
}

ecs::EntityId EditorContext::DuplicateSelected(ecs::World& world,
                                               renderer::ui::DebugUiContext* ui) {
    if (mode_ == EditorMode::Play || !selectedEntity_.IsValid() || !world.IsAlive(selectedEntity_)) {
        return ecs::kInvalidEntity;
    }
    const std::string beforeJson = world.SerializeSceneJson();
    const auto* srcTag = world.TryGet<ecs::TagComponent>(selectedEntity_);
    const std::string newName =
        (srcTag ? srcTag->name : std::string("Entity")) + "_Copy" + std::to_string(++createCounter_);

    const ecs::EntityId dup = world.CreateEntity(newName);
    if (const auto* tr = world.TryGet<ecs::TransformComponent>(selectedEntity_)) {
        auto& dTr = world.Emplace<ecs::TransformComponent>(dup);
        dTr.position = tr->position + Vec3{1.15f, 0.0f, 0.0f};
        dTr.rotation = tr->rotation;
        dTr.scale = tr->scale;
        dTr.MarkDirty();
    }
    if (const auto* mr = world.TryGet<ecs::MeshRendererComponent>(selectedEntity_)) {
        auto& dMr = world.Emplace<ecs::MeshRendererComponent>(dup, *mr);
        dMr.dirty = true;
    }
    if (const auto* lt = world.TryGet<ecs::LightComponent>(selectedEntity_)) {
        world.Emplace<ecs::LightComponent>(dup, *lt);
    }
    const ecs::EntityId parent = world.GetParent(selectedEntity_);
    if (parent.IsValid()) {
        (void)world.SetParent(dup, parent);
    }
    (void)world.UpdateTransformHierarchy();
    const std::string afterJson = world.SerializeSceneJson();
    undoStack_.PushExecuted(std::make_unique<WorldSnapshotCommand>(
        beforeJson, afterJson, "Duplicate " + newName));
    SelectEntity(dup, PickMethod::HierarchyPanel);
    if (ui) ui->ShowToast("DUPLICATED: " + newName, 1.8f, false);
    return dup;
}

ecs::EntityId EditorContext::CreatePrimitiveEntity(ecs::World& world, ecs::PrimitiveMesh primitive,
                                                   ecs::EntityId parent,
                                                   renderer::ui::DebugUiContext* ui) {
    const std::string beforeJson = (mode_ == EditorMode::Edit) ? world.SerializeSceneJson() : "";
    const uint32_t idNum = ++createCounter_;
    const std::string name =
        std::string("Editor_") + PrimitiveName(static_cast<uint32_t>(primitive)) + "_" +
        std::to_string(idNum);
    const ecs::EntityId e = world.CreateEntity(name);
    const float ang = static_cast<float>(idNum) * 0.9f;
    auto& tr = world.Emplace<ecs::TransformComponent>(e);
    tr.SetPosition({std::cos(ang) * 2.1f, 1.65f, std::sin(ang) * 2.1f});
    tr.SetUniformScale(0.68f);

    auto& mr = world.Emplace<ecs::MeshRendererComponent>(e);
    mr.meshId = static_cast<uint32_t>(primitive);
    mr.materialSlot = idNum % 4u;
    mr.color[0] = 0.55f + 0.40f * std::sin(ang * 1.3f);
    mr.color[1] = 0.55f + 0.40f * std::cos(ang * 1.7f);
    mr.color[2] = 0.88f;

    if (parent.IsValid() && world.IsAlive(parent)) {
        (void)world.SetParent(e, parent);
    }
    (void)world.UpdateTransformHierarchy();
    if (mode_ == EditorMode::Edit) {
        undoStack_.PushExecuted(std::make_unique<WorldSnapshotCommand>(
            beforeJson, world.SerializeSceneJson(), "Create " + name));
    }
    SelectEntity(e, PickMethod::HierarchyPanel);
    if (ui) ui->ShowToast("CREATED: " + name, 1.8f, false);
    return e;
}

ecs::EntityId EditorContext::CreateStreamedGltfEntity(ecs::World& world, const std::string& vfsPath,
                                                      renderer::ui::DebugUiContext* ui) {
    const std::string beforeJson = (mode_ == EditorMode::Edit) ? world.SerializeSceneJson() : "";
    const uint32_t idNum = ++createCounter_;
    const std::string name = "Editor_GLTF_" + std::to_string(idNum);
    const ecs::EntityId e = world.CreateEntity(name);
    const float ang = static_cast<float>(idNum) * 1.05f;
    auto& tr = world.Emplace<ecs::TransformComponent>(e);
    tr.SetPosition({std::cos(ang) * 2.4f, 1.55f, std::sin(ang) * 2.4f});
    tr.SetUniformScale(0.85f);

    auto& mr = world.Emplace<ecs::MeshRendererComponent>(e);
    mr.meshAssetPath = vfsPath;
    mr.placeholderMeshId = static_cast<uint32_t>(ecs::PrimitiveMesh::Cube);
    mr.materialSlot = idNum % 4u;
    mr.color[0] = 0.92f;
    mr.color[1] = 0.88f;
    mr.color[2] = 0.82f;

    (void)world.UpdateTransformHierarchy();
    if (mode_ == EditorMode::Edit) {
        undoStack_.PushExecuted(std::make_unique<WorldSnapshotCommand>(
            beforeJson, world.SerializeSceneJson(), "Stream " + name));
    }
    SelectEntity(e, PickMethod::HierarchyPanel);
    if (ui) ui->ShowToast("STREAMED: " + name, 1.8f, false);
    return e;
}

void EditorContext::FocusCameraOnSelected(const ecs::World& world,
                                          renderer::SceneRenderer& renderer) const {
    if (!selectedEntity_.IsValid() || !world.IsAlive(selectedEntity_)) return;
    const auto* tr = world.TryGet<ecs::TransformComponent>(selectedEntity_);
    if (!tr) return;
    const Vec3 target = tr->worldMatrix.ExtractTranslation();
    const float dist = std::clamp(tr->worldMatrix.ExtractMaxScale() * 4.5f, 3.2f, 12.0f);
    const Vec3 eye = target + Vec3{dist * 0.55f, dist * 0.45f, dist * 0.85f};
    const Vec3 d = target - eye;
    const float horiz = std::sqrt(d.x * d.x + d.z * d.z);
    renderer.GetCamera().SetPosition(eye.x, eye.y, eye.z);
    renderer.GetCamera().SetAngles(std::atan2(d.x, -d.z),
                                   std::atan2(d.y, std::max(horiz, 1e-4f)));
}

void EditorContext::CollectHierarchyTree(
    const ecs::World& world, ecs::EntityId node, uint32_t depth,
    std::vector<std::pair<ecs::EntityId, uint32_t>>& outList) const {
    if (!world.IsAlive(node)) return;
    outList.push_back({node, depth});
    for (ecs::EntityId ch : world.GetChildren(node)) {
        CollectHierarchyTree(world, ch, depth + 1u, outList);
    }
}

void EditorContext::BuildHierarchyPanel(ecs::World& world, ecs::RenderSceneBridge& bridge,
                                        renderer::SceneRenderer& renderer,
                                        assets::AssetManager& assets, const Vfs& vfs,
                                        renderer::ui::DebugUiContext& ui,
                                        const ecs::BridgeSyncStats& bridgeStats,
                                        const physics::PhysicsWorld* physicsWorld,
                                        audio::AudioEngine* audioEngine,
                                        script::HotReloadManager* scriptMgr,
                                        const ai::AiSystem* aiSystem) {
    const char* title = (mode_ == EditorMode::Play) ? "EDITOR [PLAYING PIE]" : "XTENGINE E6 EDITOR";
    if (ui.BeginPanel("e3_hierarchy", title, 12.0f, 266.0f, 318.0f, 444.0f)) {
        const auto aStats = assets.GetStats();
        char line[128];
        std::snprintf(line, sizeof(line), "MODE:%s ENT:%u SLOT:%u/%u",
                      mode_ == EditorMode::Play ? "PLAY" : "EDIT", world.GetAliveEntityCount(),
                      bridgeStats.activeMeshInstances, bridgeStats.poolCapacity);
        ui.Label(line, mode_ == EditorMode::Play ? renderer::ui::UiColor{0.34f, 0.96f, 0.56f, 1.0f}
                                                 : renderer::ui::UiColor{0.55f, 0.95f, 0.88f, 1.0f});

        std::snprintf(line, sizeof(line), "ASSETS:%u/%u | UNDO:%zu REDO:%zu", aStats.readyCount,
                      aStats.totalRegistered, undoStack_.GetUndoCount(), undoStack_.GetRedoCount());
        ui.Label(line, {0.80f, 0.88f, 0.96f, 1.0f});

        if (physicsWorld) {
            const auto pStats = physicsWorld->GetStats();
            std::snprintf(line, sizeof(line), "PHYS:%uB %uC %.2fms WAV#%llu",
                          pStats.totalBodies, pStats.activeContacts, pStats.lastStepMs,
                          static_cast<unsigned long long>(pStats.oceanFieldGeneration));
            ui.Label(line, {0.72f, 0.92f, 0.98f, 1.0f});
        }
        if (audioEngine && audioEngine->IsInitialized()) {
            const auto au = audioEngine->GetStats();
            std::snprintf(line, sizeof(line), "AUD:%s %uV L:%.2f R:%.2f%s",
                          au.backendName.c_str(), au.activeVoices, au.rmsLeft, au.rmsRight,
                          au.masterMuted ? " [MUTE]" : "");
            ui.Label(line, au.masterMuted ? renderer::ui::UiColor{0.92f, 0.55f, 0.45f, 1.0f}
                                          : renderer::ui::UiColor{0.62f, 0.96f, 0.72f, 1.0f});
        }
        if (scriptMgr) {
            const auto sc = scriptMgr->GetStats(&world);
            if (sc.loaded) {
                std::snprintf(line, sizeof(line), "SO:%s v%u R:%u (%.1fms) %uE",
                              sc.moduleName.c_str(), sc.moduleVersion, sc.reloadCount,
                              static_cast<double>(sc.lastReloadMs), sc.activeScriptEntities);
                ui.Label(line, {0.95f, 0.78f, 0.44f, 1.0f});
            } else {
                ui.Label("SO:NO MODULE LOADED", {0.72f, 0.74f, 0.78f, 1.0f});
            }
        }
        if (aiSystem) {
            const auto aiSt = aiSystem->GetStats();
            std::snprintf(line, sizeof(line), "AI:NAV %uC | NPC:%u BOID:%u (%.2fms)",
                          aiSt.nav.walkableCells, aiSt.activeNavAgents, aiSt.boids.activeBoids,
                          static_cast<double>(aiSt.lastUpdateMs));
            ui.Label(line, {0.58f, 0.96f, 0.82f, 1.0f});
            ui.Checkbox("chk_nav_wire", "SHOW NAV-MESH OVERLAY (E11)", &showNavMeshOverlay_);
        }

        // PIE Play / Stop + Undo/Redo controls
        const int pieAct = ui.ButtonRow2(
            "btn_pie", mode_ == EditorMode::Play ? "STOP PIE" : "PLAY (PIE)",
            mode_ == EditorMode::Play, "btn_save_e3", "SAVE JSON", false);
        if (pieAct == 1) {
            (void)TogglePie(world, bridge, renderer, &assets, &ui);
        } else if (pieAct == 2) {
            const std::string json = world.SerializeSceneJson();
            if (vfs.WriteText("user://e3_editor_scene.json", json)) {
                ui.ShowToast("SAVED user://e3_editor_scene.json", 2.0f, false);
            }
        }

        if (mode_ == EditorMode::Edit) {
            const int urAct = ui.ButtonRow2("btn_undo", "UNDO (Z)", undoStack_.CanUndo(),
                                            "btn_redo", "REDO (X)", undoStack_.CanRedo());
            if (urAct == 1) (void)Undo(world, &ui);
            if (urAct == 2) (void)Redo(world, &ui);

            const int addAct = ui.ButtonRow2("btn_add_cube", "+ CUBE", false,
                                             "btn_add_glb", "+ STREAM GLB", false);
            if (addAct == 1) {
                (void)CreatePrimitiveEntity(world, ecs::PrimitiveMesh::Cube, ecs::kInvalidEntity,
                                            &ui);
            } else if (addAct == 2) {
                (void)CreateStreamedGltfEntity(
                    world, kGltfPresets[1u + (createCounter_ % 4u)], &ui);
            }

            const int modAct = ui.ButtonRow2("btn_dup", "DUPLICATE", false,
                                             "btn_del", "DELETE", false);
            if (modAct == 1) (void)DuplicateSelected(world, &ui);
            if (modAct == 2) (void)DeleteSelected(world, &ui);
        }

        ui.Separator();

        if (ui.Section("sec_tree", "SCENE HIERARCHY", true)) {
            std::vector<std::pair<ecs::EntityId, uint32_t>> tree;
            for (ecs::EntityId e : world.GetAliveEntities()) {
                if (!world.GetParent(e).IsValid()) {
                    CollectHierarchyTree(world, e, 0u, tree);
                }
            }
            for (size_t i = 0; i < tree.size(); ++i) {
                const ecs::EntityId e = tree[i].first;
                const uint32_t depth = std::min<uint32_t>(tree[i].second, 4u);
                const auto* tag = world.TryGet<ecs::TagComponent>(e);
                const auto* mr = world.TryGet<ecs::MeshRendererComponent>(e);
                const bool hasLight = world.Has<ecs::LightComponent>(e);
                const bool hasBuoy = world.Has<ecs::BuoyancyComponent>(e);
                const bool hasKcc = world.Has<ecs::CharacterControllerComponent>(e);
                const bool hasRb = world.Has<ecs::RigidBodyComponent>(e);
                const bool isEnv =
                    world.Has<ecs::AtmosphereComponent>(e) || world.Has<ecs::OceanComponent>(e);

                const char* badge =
                    isEnv ? "[E]"
                          : (hasKcc ? "[K]"
                                    : (hasBuoy ? "[B]"
                                               : (hasRb ? "[P]"
                                                        : (mr ? (mr->meshAssetPath.empty() ? "[M]"
                                                                                           : "[G]")
                                                              : (hasLight ? "[L]" : "[N]")))));
                std::string label(depth * 2u, ' ');
                if (depth > 0u) label += "- ";
                label += badge;
                label += " ";
                label += tag ? tag->name : "Entity";

                char bid[48];
                std::snprintf(bid, sizeof(bid), "hier_%u_%u", e.index, e.generation);
                if (ui.Button(bid, label.c_str(), e == selectedEntity_)) {
                    SelectEntity(e, PickMethod::HierarchyPanel);
                }
            }
        }
    }
    ui.EndPanel();
}

void EditorContext::BuildInspectorPanel(ecs::World& world, renderer::SceneRenderer& renderer,
                                        const Vfs& vfs, renderer::ui::DebugUiContext& ui,
                                        physics::PhysicsWorld* /*physicsWorld*/,
                                        audio::AudioEngine* audioEngine,
                                        script::HotReloadManager* scriptMgr) {
    if (ui.BeginPanel("e3_inspector", "INSPECTOR & GIZMO", 932.0f, 286.0f, 336.0f, 424.0f)) {
        // Gizmo mode bar
        const int gRow1 = ui.ButtonRow2("g_trans", "MOVE (1)",
                                        gizmo_.GetMode() == GizmoMode::Translate,
                                        "g_rot", "ROTATE (2)",
                                        gizmo_.GetMode() == GizmoMode::Rotate);
        if (gRow1 == 1) gizmo_.SetMode(GizmoMode::Translate);
        if (gRow1 == 2) gizmo_.SetMode(GizmoMode::Rotate);

        const int gRow2 = ui.ButtonRow2("g_scale", "SCALE (3)",
                                        gizmo_.GetMode() == GizmoMode::Scale,
                                        "g_focus", "FOCUS (F)", false);
        if (gRow2 == 1) gizmo_.SetMode(GizmoMode::Scale);
        if (gRow2 == 2) FocusCameraOnSelected(world, renderer);

        char pickBuf[96];
        std::snprintf(pickBuf, sizeof(pickBuf), "PICK:%s  GIZMO:%s",
                      PickMethodName(lastPickMethod_), GizmoModeName(gizmo_.GetMode()));
        ui.Label(pickBuf, {0.96f, 0.84f, 0.46f, 1.0f});
        ui.Separator();

        if (!selectedEntity_.IsValid() || !world.IsAlive(selectedEntity_)) {
            ui.Label("CLICK ANY 3D OBJECT OR", {0.72f, 0.80f, 0.88f, 1.0f});
            ui.Label("SELECT IN HIERARCHY TREE.", {0.72f, 0.80f, 0.88f, 1.0f});
            ui.EndPanel();
            return;
        }

        const auto* tag = world.TryGet<ecs::TagComponent>(selectedEntity_);
        char head[128];
        std::snprintf(head, sizeof(head), "ENTITY: %s (#%u)",
                      tag ? tag->name.c_str() : "Entity", selectedEntity_.index);
        ui.Label(head, {0.42f, 0.95f, 0.92f, 1.0f});

        // 1. Transform Component Inspector
        if (auto* tr = world.TryGet<ecs::TransformComponent>(selectedEntity_)) {
            if (ui.Section("ins_tr", "TRANSFORM", true)) {
                const TransformCommand::State before{tr->position, tr->rotation, tr->scale};
                bool changed = false;
                changed |= ui.SliderFloat("tr_px", "POS X", &tr->position.x, -12.0f, 12.0f, "%.2f");
                changed |= ui.SliderFloat("tr_py", "POS Y", &tr->position.y, -4.0f, 12.0f, "%.2f");
                changed |= ui.SliderFloat("tr_pz", "POS Z", &tr->position.z, -12.0f, 12.0f, "%.2f");
                float uniformScale = tr->scale.x;
                if (ui.SliderFloat("tr_sc", "SCALE", &uniformScale, 0.1f, 6.0f, "%.2f")) {
                    tr->scale = {uniformScale, uniformScale, uniformScale};
                    changed = true;
                }
                if (changed) {
                    tr->MarkDirty();
                    (void)world.UpdateTransformHierarchy();
                    if (mode_ == EditorMode::Edit) {
                        undoStack_.PushExecuted(std::make_unique<TransformCommand>(
                            selectedEntity_, before,
                            TransformCommand::State{tr->position, tr->rotation, tr->scale},
                            "Inspector Transform"));
                    }
                }
            }
        }

        // 2. MeshRenderer Component Inspector (auto-collapse when Physics/Buoyancy/KCC present so live physics controls stay above the fold)
        if (auto* mr = world.TryGet<ecs::MeshRendererComponent>(selectedEntity_)) {
            const bool hasPhysInspector =
                world.Has<ecs::RigidBodyComponent>(selectedEntity_) ||
                world.Has<ecs::BuoyancyComponent>(selectedEntity_) ||
                world.Has<ecs::CharacterControllerComponent>(selectedEntity_) ||
                world.Has<ecs::AnimatorComponent>(selectedEntity_) ||
                world.Has<ecs::AudioSourceComponent>(selectedEntity_);
            if (ui.Section("ins_mr", "MESH RENDERER", !hasPhysInspector)) {
                const ecs::MeshRendererComponent before = *mr;
                bool changed = false;

                int gltfIdx = 0;
                for (int k = 1; k < 5; ++k) {
                    if (mr->meshAssetPath == kGltfPresets[k]) {
                        gltfIdx = k;
                        break;
                    }
                }
                const int gltfStep =
                    ui.CycleSelector("mr_gltf", "ASSET", kGltfShortNames[gltfIdx]);
                if (gltfStep != 0) {
                    gltfIdx = (gltfIdx + gltfStep + 5) % 5;
                    mr->meshAssetPath = (gltfIdx == 0) ? std::string{} : std::string(kGltfPresets[gltfIdx]);
                    changed = true;
                }

                if (mr->meshAssetPath.empty()) {
                    const int primStep =
                        ui.CycleSelector("mr_prim", "PRIMITIVE", PrimitiveName(mr->meshId));
                    if (primStep != 0) {
                        mr->meshId = (mr->meshId + static_cast<uint32_t>(primStep + 4)) % 4u;
                        changed = true;
                    }
                }

                char matBuf[16];
                std::snprintf(matBuf, sizeof(matBuf), "SLOT %u", mr->materialSlot % 4u);
                const int matStep = ui.CycleSelector("mr_mat", "PBR MAT", matBuf);
                if (matStep != 0) {
                    mr->materialSlot = (mr->materialSlot + static_cast<uint32_t>(matStep + 4)) % 4u;
                    changed = true;
                }

                changed |= ui.Checkbox("mr_vis", "VISIBLE", &mr->visible);
                changed |= ui.SliderFloat("mr_r", "COLOR R", &mr->color[0], 0.0f, 1.0f, "%.2f");
                changed |= ui.SliderFloat("mr_g", "COLOR G", &mr->color[1], 0.0f, 1.0f, "%.2f");
                changed |= ui.SliderFloat("mr_b", "COLOR B", &mr->color[2], 0.0f, 1.0f, "%.2f");

                if (changed) {
                    mr->dirty = true;
                    if (mode_ == EditorMode::Edit) {
                        undoStack_.PushExecuted(std::make_unique<MeshRendererCommand>(
                            selectedEntity_, before, *mr, "Edit MeshRenderer"));
                    }
                }
            }
        }

        // 3. Light Component Inspector
        if (auto* lt = world.TryGet<ecs::LightComponent>(selectedEntity_)) {
            if (ui.Section("ins_lt", "LIGHT", true)) {
                const ecs::LightComponent before = *lt;
                bool changed = false;
                changed |= ui.Checkbox("lt_en", "ENABLED", &lt->enabled);
                changed |= ui.SliderFloat("lt_int", "INTENSITY", &lt->intensity, 0.0f, 40.0f, "%.1f");
                changed |= ui.SliderFloat("lt_rng", "RANGE", &lt->range, 1.0f, 32.0f, "%.1f");
                if (changed && mode_ == EditorMode::Edit) {
                    undoStack_.PushExecuted(std::make_unique<LightCommand>(
                        selectedEntity_, true, before, true, *lt, "Edit Light"));
                }
            }
        }

        // 4. Environment Components (Atmosphere / Ocean)
        if (auto* atmo = world.TryGet<ecs::AtmosphereComponent>(selectedEntity_)) {
            if (ui.Section("ins_atmo", "ATMOSPHERE & CLOUDS", true)) {
                bool ch = false;
                ch |= ui.SliderFloat("at_el", "SUN ELEV", &atmo->sunElevationDeg, -6.0f, 65.0f, "%.1f");
                ch |= ui.SliderFloat("at_az", "SUN AZIM", &atmo->sunAzimuthDeg, 0.0f, 360.0f, "%.0f");
                ch |= ui.SliderFloat("at_cov", "CLOUDS", &atmo->cloudCoverage, 0.1f, 0.9f, "%.2f");
                if (ch) atmo->dirty = true;
            }
        }
        if (auto* oc = world.TryGet<ecs::OceanComponent>(selectedEntity_)) {
            if (ui.Section("ins_oc", "FFT OCEAN", true)) {
                bool ch = false;
                ch |= ui.SliderFloat("oc_w", "WIND", &oc->windSpeed, 2.0f, 28.0f, "%.1f");
                ch |= ui.SliderFloat("oc_c", "CHOPPY", &oc->choppiness, 0.1f, 2.2f, "%.2f");
                ch |= ui.SliderFloat("oc_a", "AMP", &oc->waveAmplitude, 0.2f, 2.5f, "%.2f");
                if (ch) oc->dirty = true;
            }
        }

        // 5. E4 Physics / Buoyancy / KCC Component Inspectors
        if (auto* rb = world.TryGet<ecs::RigidBodyComponent>(selectedEntity_)) {
            if (ui.Section("ins_rb", "RIGID BODY", true)) {
                static const char* kMotionNames[3] = {"STATIC", "DYNAMIC", "KINEMATIC"};
                const int mStep = ui.CycleSelector(
                    "rb_mot", "MOTION",
                    kMotionNames[std::min<uint32_t>(static_cast<uint32_t>(rb->motionType), 2u)]);
                if (mStep != 0) {
                    const uint32_t next =
                        (static_cast<uint32_t>(rb->motionType) + static_cast<uint32_t>(mStep + 3)) %
                        3u;
                    rb->motionType = static_cast<ecs::BodyMotionType>(next);
                    rb->WakeUp();
                }
                if (rb->motionType == ecs::BodyMotionType::Dynamic) {
                    (void)ui.SliderFloat("rb_mass", "MASS KG", &rb->mass, 1.0f, 1500.0f, "%.0f");
                    (void)ui.SliderFloat("rb_rest", "BOUNCE", &rb->restitution, 0.0f, 0.9f, "%.2f");
                    (void)ui.SliderFloat("rb_fric", "FRICTION", &rb->friction, 0.0f, 1.5f, "%.2f");
                    char st[64];
                    std::snprintf(st, sizeof(st), "STATE:%s  V:%.2f M/S",
                                  rb->sleeping ? "SLEEP" : "AWAKE", Length(rb->linearVelocity));
                    ui.Label(st, rb->sleeping ? renderer::ui::UiColor{0.68f, 0.74f, 0.82f, 1.0f}
                                              : renderer::ui::UiColor{0.46f, 0.96f, 0.68f, 1.0f});
                    const int act =
                        ui.ButtonRow2("rb_hop", "IMPULSE UP", false, "rb_wake", "WAKE UP", false);
                    if (act == 1) rb->AddImpulse({0.0f, rb->mass * 4.5f, 0.0f});
                    if (act == 2) rb->WakeUp();
                }
            }
        }
        if (auto* bu = world.TryGet<ecs::BuoyancyComponent>(selectedEntity_)) {
            if (ui.Section("ins_bu", "OCEAN BUOYANCY", true)) {
                (void)ui.Checkbox("bu_en", "ENABLED", &bu->enabled);
                (void)ui.SliderFloat("bu_den", "DENSITY", &bu->waterDensity, 400.0f, 1800.0f,
                                     "%.0f");
                (void)ui.SliderFloat("bu_vol", "LIFT X", &bu->volumeScale, 0.25f, 2.5f, "%.2f");
                char bl[64];
                std::snprintf(bl, sizeof(bl), "SUBM:%.0f%%  WAVE Y:%.2fM",
                              bu->lastSubmersionRatio * 100.0f, bu->lastWaveHeight);
                ui.Label(bl, {0.42f, 0.90f, 1.0f, 1.0f});
            }
        }
        // 6. E5 Animation State Machine, BlendTree & Post-Process IK Inspector (placed above KCC so live FSM & Foot IK telemetry shine above the fold)
        if (auto* anim = world.TryGet<ecs::AnimatorComponent>(selectedEntity_)) {
            if (ui.Section("ins_anim", "ANIMATION FSM & IK", true)) {
                char al[96];
                std::snprintf(al, sizeof(al), "STATE:%s%s  SPD:%.2f",
                              anim->activeStateName.c_str(),
                              anim->isTransitioning ? " (XFADE)" : "", anim->speedParam);
                ui.Label(al, {0.52f, 0.96f, 0.82f, 1.0f});

                std::snprintf(al, sizeof(al), "FOOT IK L:%+.2f R:%+.2f EV:%u",
                              anim->leftFootIkOffsetY, anim->rightFootIkOffsetY,
                              anim->totalEventsFired);
                ui.Label(al, {0.80f, 0.90f, 1.0f, 1.0f});

                (void)ui.Checkbox("an_fik", "2-BONE FOOT IK", &anim->enableFootIk);
                (void)ui.Checkbox("an_lik", "HEAD LOOKAT IK", &anim->enableLookAtIk);
                (void)ui.SliderFloat("an_wav", "WAVE MASK", &anim->upperBodyWaveWeight, 0.0f, 1.0f,
                                     "%.2f");
                const int wAct = ui.ButtonRow2(
                    "an_bt_w", anim->upperBodyWaveWeight > 0.5f ? "STOP WAVE" : "WAVE MASK (R)",
                    anim->upperBodyWaveWeight > 0.5f, "an_bt_kcc",
                    anim->driveFromKcc ? "MANUAL SPD" : "KCC AUTO", !anim->driveFromKcc);
                if (wAct == 1) {
                    anim->upperBodyWaveWeight = (anim->upperBodyWaveWeight > 0.5f) ? 0.0f : 1.0f;
                } else if (wAct == 2) {
                    anim->driveFromKcc = !anim->driveFromKcc;
                }
                if (!anim->driveFromKcc) {
                    (void)ui.SliderFloat("an_spd", "BLEND SPD", &anim->speedParam, 0.0f, 7.5f,
                                         "%.2f");
                }
            }
        }
        if (auto* kcc = world.TryGet<ecs::CharacterControllerComponent>(selectedEntity_)) {
            const bool expandKcc = !world.Has<ecs::AnimatorComponent>(selectedEntity_);
            if (ui.Section("ins_kcc", "CHARACTER (KCC)", expandKcc)) {
                (void)ui.SliderFloat("kcc_spd", "SPEED", &kcc->moveSpeed, 1.5f, 10.0f, "%.1f");
                (void)ui.SliderFloat("kcc_jmp", "JUMP", &kcc->jumpSpeed, 2.0f, 12.0f, "%.1f");
                (void)ui.SliderFloat("kcc_stp", "STEP H", &kcc->stepHeight, 0.05f, 0.75f, "%.2f");
                char kl[64];
                std::snprintf(kl, sizeof(kl), "STATE: %s",
                              kcc->isSwimming ? "SWIMMING"
                                              : (kcc->isGrounded ? "GROUNDED" : "AIRBORNE"));
                ui.Label(kl, {0.96f, 0.86f, 0.42f, 1.0f});
            }
        }
        // 7. E6 3D Spatial Audio Source Inspector
        if (auto* as = world.TryGet<ecs::AudioSourceComponent>(selectedEntity_)) {
            if (ui.Section("ins_aud", "3D AUDIO SOURCE", true)) {
                static const char* kAudioClips[6] = {
                    "OceanSurf", "BuoyBell", "OrreryHum", "FootstepWood", "WaterSplash", "CrateThud",
                };
                int cIdx = 0;
                for (int k = 0; k < 6; ++k) {
                    if (as->clipName == kAudioClips[k]) {
                        cIdx = k;
                        break;
                    }
                }
                const int cStep = ui.CycleSelector("au_clip", "CLIP", kAudioClips[cIdx]);
                if (cStep != 0) {
                    cIdx = (cIdx + cStep + 6) % 6;
                    as->clipName = kAudioClips[cIdx];
                }
                (void)ui.SliderFloat("au_vol", "VOLUME", &as->volume, 0.0f, 1.5f, "%.2f");
                (void)ui.SliderFloat("au_pit", "PITCH", &as->pitch, 0.4f, 2.0f, "%.2f");
                (void)ui.Checkbox("au_sp", "3D SPATIAL", &as->spatialize);
                (void)ui.Checkbox("au_mut", "MUTE SOURCE", &as->muted);
                char sl[72];
                std::snprintf(sl, sizeof(sl), "DIST:%.1fM  PAN:%+.2f  %s", as->lastDistance,
                              as->lastPan, as->isPlaying ? "PLAYING" : "STOPPED");
                ui.Label(sl, {0.58f, 0.96f, 0.78f, 1.0f});
                if (audioEngine && audioEngine->IsInitialized()) {
                    const int act = ui.ButtonRow2(
                        "au_ping", "TEST 3D PING", false, "au_mmute",
                        audioEngine->IsBusMuted(audio::AudioBus::Master) ? "UNMUTE ALL"
                                                                         : "MUTE ALL (M)",
                        audioEngine->IsBusMuted(audio::AudioBus::Master));
                    if (act == 1) {
                        Vec3 pos{};
                        if (const auto* tr = world.TryGet<ecs::TransformComponent>(selectedEntity_)) {
                            pos = tr->worldMatrix.ExtractTranslation();
                        }
                        (void)audioEngine->PlayOneShot3D(as->clipName, pos, as->volume, as->pitch);
                    } else if (act == 2) {
                        (void)audioEngine->ToggleMasterMute();
                    }
                }
            }
        }

        // E7: Reflection-Driven ScriptBehavior Inspector & Automatic Reflected Field Browser
        auto& reg = reflect::ReflectionRegistry::Instance();
        if (const auto* sbInfo = reg.FindComponent("ScriptBehaviorComponent")) {
            if (void* sbPtr = sbInfo->tryGetOnEntity(world, selectedEntity_)) {
                if (ui.Section("ins_script", "SCRIPT BEHAVIOR (E7)", true)) {
                    const std::string beforeJson =
                        reflect::ReflectionRegistry::SerializeComponentJson(*sbInfo, sbPtr);
                    bool edited = false;

                    // Render all reflected fields automatically from ComponentTypeInfo metadata!
                    for (size_t fi = 0; fi < sbInfo->fields.size(); ++fi) {
                        const auto& f = sbInfo->fields[fi];
                        char wid[64];
                        std::snprintf(wid, sizeof(wid), "ref_sb_%zu", fi);
                        if (f.IsReadOnly()) {
                            const std::string valStr =
                                reflect::ReflectionRegistry::FormatFieldValue(sbPtr, f);
                            char rline[96];
                            std::snprintf(rline, sizeof(rline), "%s: %s", f.label.c_str(),
                                          valStr.c_str());
                            ui.Label(rline, {0.66f, 0.94f, 0.84f, 1.0f});
                        } else if (f.type == reflect::FieldType::Bool) {
                            bool b = false;
                            (void)reflect::ReflectionRegistry::GetFieldBool(sbPtr, f, b);
                            if (ui.Checkbox(wid, f.label.c_str(), &b)) {
                                (void)reflect::ReflectionRegistry::SetFieldBool(sbPtr, f, b);
                                edited = true;
                            }
                        } else if (f.type == reflect::FieldType::Float) {
                            float fv = 0.0f;
                            (void)reflect::ReflectionRegistry::GetFieldFloat(sbPtr, f, fv);
                            if (ui.SliderFloat(wid, f.label.c_str(), &fv, f.minVal, f.maxVal,
                                               "%.2f")) {
                                (void)reflect::ReflectionRegistry::SetFieldFloat(sbPtr, f, fv);
                                edited = true;
                            }
                        } else if (f.type == reflect::FieldType::String &&
                                   f.name == "scriptClass") {
                            static const char* kScripts[2] = {"HarborBeaconPulse",
                                                              "OrreryHarmonicDriver"};
                            std::string cur;
                            (void)reflect::ReflectionRegistry::GetFieldString(sbPtr, f, cur);
                            int sIdx = (cur == kScripts[1]) ? 1 : 0;
                            const int step = ui.CycleSelector(wid, f.label.c_str(), kScripts[sIdx]);
                            if (step != 0) {
                                sIdx = (sIdx + step + 2) % 2;
                                (void)reflect::ReflectionRegistry::SetFieldString(sbPtr, f,
                                                                                  kScripts[sIdx]);
                                edited = true;
                            }
                        }
                    }

                    if (edited) {
                        if (sbInfo->onPostEdit) sbInfo->onPostEdit(sbPtr);
                        if (mode_ == EditorMode::Edit) {
                            const std::string afterJson =
                                reflect::ReflectionRegistry::SerializeComponentJson(*sbInfo, sbPtr);
                            undoStack_.PushExecuted(std::make_unique<ReflectedComponentCommand>(
                                selectedEntity_, sbInfo->name, beforeJson, afterJson,
                                "Edit ScriptBehavior"));
                        }
                    }

                    if (scriptMgr) {
                        const auto sc = scriptMgr->GetStats(&world);
                        const int act = ui.ButtonRow2("sc_rel", "HOT-RELOAD .SO (H)", false,
                                                      "sc_rem", "REMOVE SCRIPT", false);
                        if (act == 1) {
                            (void)scriptMgr->ForceReload(world, audioEngine, &ui);
                        } else if (act == 2) {
                            world.Remove<ecs::ScriptBehaviorComponent>(selectedEntity_);
                            ui.ShowToast("REMOVED SCRIPT BEHAVIOR", 1.5f, false);
                        }
                        if (!sc.lastError.empty()) {
                            ui.Label(("ERR: " + sc.lastError).c_str(),
                                     {0.96f, 0.45f, 0.40f, 1.0f});
                        }
                    }
                }
            }
        }

        // E9: GPU Compute Particle Emitter live Inspector
        if (auto* pe = world.TryGet<ecs::ParticleEmitterComponent>(selectedEntity_)) {
            if (ui.Section("ins_particles", "GPU PARTICLES (E9)", true)) {
                ui.Checkbox("pe_act", "ACTIVE", &pe->active);
                ui.SliderFloat("pe_rate", "RATE/S", &pe->spawnRatePerSec, 0.0f, 3500.0f, "%.0f");
                ui.SliderFloat("pe_grav", "GRAVITY", &pe->gravityScale, -2.0f, 3.0f, "%.2f");
                ui.SliderFloat("pe_sprd", "SPREAD", &pe->velocitySpread, 0.0f, 8.0f, "%.2f");
                ui.SliderFloat("pe_sz0", "SIZE 0", &pe->sizeStart, 0.01f, 0.8f, "%.3f");
                ui.SliderFloat("pe_sz1", "SIZE 1", &pe->sizeEnd, 0.01f, 1.2f, "%.3f");
                ui.SliderFloat("pe_soft", "SOFT FADE", &pe->softDepthFade, 0.0f, 2.0f, "%.2f");
                ui.Checkbox("pe_add", "ADDITIVE BLOOM", &pe->additiveBlend);
                ui.Checkbox("pe_str", "VEL STRETCH", &pe->velocityStretch);
                ui.Checkbox("pe_bnc", "OCEAN BOUNCE", &pe->oceanBounce);
                const int pa = ui.ButtonRow2("pe_burst", "+ BURST 128", true, "pe_rem",
                                             "REMOVE VFX", false);
                if (pa == 1) {
                    pe->pendingBurstCount += 128u;
                    ui.ShowToast("QUEUED 128 GPU PARTICLES", 1.2f, false);
                } else if (pa == 2) {
                    world.Remove<ecs::ParticleEmitterComponent>(selectedEntity_);
                    ui.ShowToast("REMOVED PARTICLE EMITTER", 1.4f, false);
                }
            }
        }

        // E10: Island Terrain + GPU Wind-Swaying Foliage Live Inspector
        if (auto* tc = world.TryGet<ecs::TerrainComponent>(selectedEntity_)) {
            if (ui.Section("ins_terrain", "ISLAND TERRAIN (E10)", true)) {
                bool changed = false;
                changed |= ui.Checkbox("tr_en", "ENABLED", &tc->enabled);
                changed |=
                    ui.SliderFloat("tr_h", "HEIGHT SCALE", &tc->heightScale, 4.0f, 28.0f, "%.1fm");
                ui.SliderFloat("tr_fol", "FOLIAGE DENSITY", &tc->foliageDensity, 0.0f, 1.0f,
                               "%.2f");
                changed |= ui.Checkbox("tr_col", "HEIGHTFIELD COLLIDER", &tc->generateCollider);
                char seedBuf[48];
                std::snprintf(seedBuf, sizeof(seedBuf), "SEED #%u (%ux%u)", tc->seed,
                              tc->gridResolution, tc->gridResolution);
                ui.Label(seedBuf, {0.66f, 0.92f, 0.72f, 1.0f});
                const int ta = ui.ButtonRow2("tr_seed", "NEXT SEED", false, "tr_regen",
                                             "REGENERATE", true);
                if (ta == 1) {
                    tc->seed += 37u;
                    changed = true;
                    ui.ShowToast("NEW ISLAND ARCHIPELAGO SEED", 1.4f, false);
                } else if (ta == 2) {
                    changed = true;
                    ui.ShowToast("REBUILT ISLAND HEIGHTFIELD", 1.4f, false);
                }
                if (changed) tc->dirty = true;
            }
        }

        // E11: AI NavAgent & Behavior Tree Live Inspector
        if (auto* na = world.TryGet<ecs::NavAgentComponent>(selectedEntity_)) {
            if (ui.Section("ins_nav", "NAV AGENT & BT (E11)", true)) {
                ui.Checkbox("na_en", "ENABLED", &na->enabled);
                ui.Checkbox("na_pat", "PATROL BT", &na->patrolEnabled);
                ui.SliderFloat("na_spd", "MAX SPEED", &na->maxSpeed, 0.5f, 8.0f, "%.1f m/s");
                ui.SliderFloat("na_rvo", "RVO RADIUS", &na->avoidanceRadius, 0.2f, 2.5f, "%.2fm");
                char stBuf[96];
                std::snprintf(stBuf, sizeof(stBuf), "BT:%s | PATH:%s (%u WP)",
                              na->btStateName.c_str(), na->hasValidPath ? "OK" : "--",
                              na->pathWaypointCount);
                ui.Label(stBuf, {0.62f, 0.94f, 0.86f, 1.0f});
            }
        }

        // E11: 3D Boids Flock Live Inspector
        if (auto* bo = world.TryGet<ecs::BoidAgentComponent>(selectedEntity_)) {
            if (ui.Section("ins_boid", "3D BOIDS FLOCK (E11)", true)) {
                ui.Checkbox("bo_en", "ENABLED", &bo->enabled);
                ui.SliderFloat("bo_spd", "MAX SPEED", &bo->maxSpeed, 2.0f, 16.0f, "%.1f");
                ui.SliderFloat("bo_sep", "SEPARATION", &bo->separationWeight, 0.0f, 5.0f, "%.2f");
                ui.SliderFloat("bo_ali", "ALIGNMENT", &bo->alignmentWeight, 0.0f, 4.0f, "%.2f");
                ui.SliderFloat("bo_coh", "COHESION", &bo->cohesionWeight, 0.0f, 4.0f, "%.2f");
                ui.SliderFloat("bo_alt", "MIN ALTITUDE", &bo->minAltitude, 2.0f, 14.0f, "%.1fm");
            }
        }

        // E12: Hierarchical Prefab Workflow & Reflection-Driven Property Overrides (ENG-C-14)
        if (ui.Section("ins_prefab", "PREFAB ASSETS (E12)",
                       world.Has<ecs::PrefabInstanceComponent>(selectedEntity_))) {
            const int pfAct = ui.ButtonRow2("pf_save", "SAVE PREFAB", false, "pf_spawn",
                                            "+ SPAWN LANTERN", true);
            if (pfAct == 1) {
                std::string pName = "EntityPrefab";
                if (const auto* tag = world.TryGet<ecs::TagComponent>(selectedEntity_)) {
                    if (!tag->name.empty()) pName = tag->name;
                }
                const auto prefab =
                    assets::CaptureEntitySubtreeAsPrefab(world, selectedEntity_, pName, true);
                const std::string outPath = "user://prefabs/" + pName + ".prefab.json";
                std::string err;
                if (assets::SavePrefabToVfs(vfs, outPath, prefab, &err)) {
                    ui.ShowToast(("SAVED " + outPath).c_str(), 2.0f, false);
                } else {
                    ui.ShowToast(("PREFAB SAVE ERR: " + err).c_str(), 2.4f, true);
                }
            } else if (pfAct == 2) {
                assets::PrefabAsset lantern{};
                std::string err;
                const std::string lanternPath =
                    vfs.Exists("game://prefabs/harbor_lantern.prefab.json")
                        ? "game://prefabs/harbor_lantern.prefab.json"
                        : "assets://assets/prefabs/harbor_lantern.prefab.json";
                if (assets::LoadPrefabFromVfs(vfs, lanternPath, lantern, &err)) {
                    const auto& cam = renderer.GetCamera();
                    const auto cPos = cam.GetPosition();
                    const auto cFwd = cam.GetForwardDir();
                    const Vec3 spawnPos = {cPos.x + cFwd.x * 4.0f,
                                           std::max(0.45f, cPos.y + cFwd.y * 2.0f - 0.5f),
                                           cPos.z + cFwd.z * 4.0f};
                    const ecs::EntityId spawned =
                        assets::InstantiatePrefab(world, lantern, lanternPath, spawnPos);
                    if (spawned != ecs::kInvalidEntity) {
                        selectedEntity_ = spawned;
                        ui.ShowToast("SPAWNED HARBOR LANTERN PREFAB", 1.8f, false);
                    }
                } else {
                    ui.ShowToast(("PREFAB LOAD ERR: " + err).c_str(), 2.4f, true);
                }
            }

            if (auto* pf = world.TryGet<ecs::PrefabInstanceComponent>(selectedEntity_)) {
                char pfBuf[128];
                std::snprintf(pfBuf, sizeof(pfBuf), "SRC: %s [N#%u]",
                              pf->prefabVfsPath.c_str(), pf->prefabNodeIndex);
                ui.Label(pfBuf, {0.60f, 0.92f, 1.0f, 1.0f});
                std::string ovPreview = pf->overridesJson;
                if (ovPreview.size() > 44u) ovPreview = ovPreview.substr(0, 41u) + "...";
                ui.Label(("OVR: " + ovPreview).c_str(), {0.96f, 0.84f, 0.52f, 1.0f});
                const int ovAct = ui.ButtonRow2("pf_diff", "CAPTURE DIFF", false, "pf_sync",
                                                "SYNC PROTOTYPE", false);
                if (ovAct == 1 || ovAct == 2) {
                    assets::PrefabAsset proto{};
                    if (assets::LoadPrefabFromVfs(vfs, pf->prefabVfsPath, proto)) {
                        if (ovAct == 1) {
                            (void)assets::RefreshInstanceOverrides(world, selectedEntity_, proto);
                            ui.ShowToast("CAPTURED REFLECTION OVERRIDES", 1.6f, false);
                        } else {
                            const uint32_t n =
                                assets::SyncPrototypeToWorld(world, proto, pf->prefabVfsPath);
                            char msg[64];
                            std::snprintf(msg, sizeof(msg), "SYNCED %u PREFAB NODES", n);
                            ui.ShowToast(msg, 1.8f, false);
                        }
                    } else {
                        ui.ShowToast("PROTOTYPE VFS NOT FOUND", 2.0f, true);
                    }
                }
            }
        }

        // E14: Interactive Water Wake, Island Ecology Instancing & Projected Decals Inspector
        if (ui.Section("ins_e14", "WAKE / ECO / DECALS (E14)",
                       world.Has<ecs::WaterWakeSourceComponent>(selectedEntity_) ||
                           world.Has<ecs::DecalComponent>(selectedEntity_))) {
            const auto st = renderer.GetLastFrameStats();
            char e14Buf[128];
            std::snprintf(e14Buf, sizeof(e14Buf), "WAKE:%u  ECO:%u  DECALS:%u",
                          st.activeWakeSources, st.activeEcoProps, st.activeDecals);
            ui.Label(e14Buf, {0.42f, 0.94f, 0.88f, 1.0f});
            bool wakeOn = renderer.IsWaterWakeActive();
            if (ui.Checkbox("e14_wake", "WATER WAKE SIM", &wakeOn)) {
                (void)renderer.SetWaterWakeEnabled(wakeOn);
            }
            bool ecoOn = renderer.IsEcoPropsActive();
            if (ui.Checkbox("e14_eco", "ISLAND TREES/ROCKS", &ecoOn)) {
                (void)renderer.SetEcoPropsEnabled(ecoOn);
            }
            bool decOn = renderer.IsDecalsActive();
            if (ui.Checkbox("e14_dec", "PROJECTED DECALS", &decOn)) {
                (void)renderer.SetDecalsEnabled(decOn);
            }
            if (auto* wk = world.TryGet<ecs::WaterWakeSourceComponent>(selectedEntity_)) {
                ui.Checkbox("wk_act", "SOURCE ACTIVE", &wk->active);
                ui.SliderFloat("wk_rad", "WAKE RADIUS", &wk->radius, 0.2f, 6.0f, "%.2fm");
                ui.SliderFloat("wk_str", "WAKE STRENGTH", &wk->strength, 0.0f, 3.5f, "%.2f");
                ui.SliderFloat("wk_fm", "WAKE FOAM", &wk->foamIntensity, 0.0f, 2.0f, "%.2f");
            }
            if (auto* dc = world.TryGet<ecs::DecalComponent>(selectedEntity_)) {
                ui.Checkbox("dc_act", "DECAL ACTIVE", &dc->active);
                ui.SliderFloat("dc_op", "OPACITY", &dc->tintColor[3], 0.0f, 1.0f, "%.2f");
                ui.SliderFloat("dc_rg", "ROUGHNESS", &dc->roughnessOverride, 0.04f, 1.0f, "%.2f");
                ui.SliderFloat("dc_lt", "LIFETIME (0=PERM)", &dc->lifetimeSec, 0.0f, 60.0f, "%.1fs");
            }
        }

        // E7: Reflected Component Metadata Summary (auto-discovered via ReflectionRegistry)
        const auto reflectedComps = reg.GetEntityComponents(world, selectedEntity_);
        if (ui.Section("ins_refl", "REFLECTION METADATA", false)) {
            char summary[96];
            std::snprintf(summary, sizeof(summary), "COMPONENTS: %zu / %zu REGISTERED",
                          reflectedComps.size(), reg.GetComponents().size());
            ui.Label(summary, {0.58f, 0.88f, 0.98f, 1.0f});
            for (const auto* ci : reflectedComps) {
                char cl[96];
                std::snprintf(cl, sizeof(cl), "- %s (%zu FIELDS)", ci->displayName.c_str(),
                              ci->fields.size());
                ui.Label(cl, {0.78f, 0.84f, 0.90f, 1.0f});
            }
            if (!world.Has<ecs::ParticleEmitterComponent>(selectedEntity_)) {
                if (ui.Button("ref_add_ptcl", "+ ATTACH GPU PARTICLES (E9)", false)) {
                    world.Emplace<ecs::ParticleEmitterComponent>(selectedEntity_);
                    ui.ShowToast("ATTACHED GPU PARTICLE EMITTER", 1.6f, false);
                }
            }
            if (!world.Has<ecs::ScriptBehaviorComponent>(selectedEntity_)) {
                if (ui.Button("ref_add_script", "+ ATTACH SCRIPT BEHAVIOR", false)) {
                    world.Emplace<ecs::ScriptBehaviorComponent>(selectedEntity_);
                    ui.ShowToast("ATTACHED SCRIPT BEHAVIOR", 1.6f, false);
                }
            }
            if (scriptMgr && ui.Button("ref_reload_so", "HOT-RELOAD GAMEPLAY .SO (H)", false)) {
                (void)scriptMgr->ForceReload(world, audioEngine, &ui);
            }
        }
    }
    ui.EndPanel();
}

void EditorContext::EmitNavMeshOverlay(
    const ai::AiSystem& aiSystem, const renderer::scene::FpsCamera& camera, uint32_t fbW,
    uint32_t fbH, std::vector<renderer::passes::HudVertex>& outOverlayVertices) const {
    if (fbW == 0u || fbH == 0u) return;
    const auto& nav = aiSystem.GetNavWorld();
    if (!nav.IsBaked()) return;

    const float aspect = static_cast<float>(fbW) / static_cast<float>(fbH);
    const auto vp = camera.GetViewProjMatrix(aspect);
    constexpr float kSolidU = 4.0f / 128.0f;
    constexpr float kSolidV = 52.0f / 64.0f;

    auto emitLine = [&](const Vec3& a, const Vec3& b, float thick, float r, float g, float bl,
                        float al) {
        float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
        if (!Gizmo3D::ProjectWorldToScreen(a, vp, fbW, fbH, x0, y0)) return;
        if (!Gizmo3D::ProjectWorldToScreen(b, vp, fbW, fbH, x1, y1)) return;
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1.0f || len > static_cast<float>(fbW) * 1.2f) return;
        const float nx = (-dy / len) * (thick * 0.5f);
        const float ny = (dx / len) * (thick * 0.5f);
        const renderer::passes::HudVertex v0{x0 + nx, y0 + ny, kSolidU, kSolidV, r, g, bl, al};
        const renderer::passes::HudVertex v1{x1 + nx, y1 + ny, kSolidU, kSolidV, r, g, bl, al};
        const renderer::passes::HudVertex v2{x1 - nx, y1 - ny, kSolidU, kSolidV, r, g, bl, al};
        const renderer::passes::HudVertex v3{x0 - nx, y0 - ny, kSolidU, kSolidV, r, g, bl, al};
        outOverlayVertices.push_back(v0);
        outOverlayVertices.push_back(v1);
        outOverlayVertices.push_back(v2);
        outOverlayVertices.push_back(v0);
        outOverlayVertices.push_back(v2);
        outOverlayVertices.push_back(v3);
    };

    // 1. Walkable NavMesh wireframe (subsampled every 2nd cell to keep vertex budget crisp & light)
    const uint32_t gw = nav.GetGridWidth();
    const uint32_t gh = nav.GetGridHeight();
    const auto& cells = nav.GetCells();
    for (uint32_t iz = 0u; iz < gh; iz += 2u) {
        for (uint32_t ix = 0u; ix < gw; ix += 2u) {
            const auto& c = cells[static_cast<size_t>(iz) * gw + ix];
            if (!c.walkable) continue;
            Vec3 p0 = nav.CellToWorld(static_cast<int32_t>(ix), static_cast<int32_t>(iz));
            p0.y += 0.08f;
            if (ix + 2u < gw && cells[static_cast<size_t>(iz) * gw + (ix + 2u)].walkable) {
                Vec3 pE = nav.CellToWorld(static_cast<int32_t>(ix + 2u), static_cast<int32_t>(iz));
                pE.y += 0.08f;
                if (std::fabs(pE.y - p0.y) <= 0.9f) {
                    emitLine(p0, pE, 1.5f, 0.16f, 0.88f, 0.72f, 0.42f);
                }
            }
            if (iz + 2u < gh && cells[static_cast<size_t>(iz + 2u) * gw + ix].walkable) {
                Vec3 pN = nav.CellToWorld(static_cast<int32_t>(ix), static_cast<int32_t>(iz + 2u));
                pN.y += 0.08f;
                if (std::fabs(pN.y - p0.y) <= 0.9f) {
                    emitLine(p0, pN, 1.5f, 0.16f, 0.88f, 0.72f, 0.42f);
                }
            }
        }
    }

    // 2. Active NPC A* + Funnel smoothed paths in bright gold
    for (const auto& ap : aiSystem.GetDebugPaths()) {
        for (size_t i = 0u; i + 1u < ap.waypoints.size(); ++i) {
            Vec3 a = ap.waypoints[i];
            Vec3 b = ap.waypoints[i + 1u];
            a.y += 0.25f;
            b.y += 0.25f;
            emitLine(a, b, 3.2f, 1.0f, 0.84f, 0.22f, 0.92f);
        }
    }
}

bool EditorContext::UpdateAndBuildOverlay(ecs::World& world, ecs::RenderSceneBridge& bridge,
                                          renderer::SceneRenderer& renderer,
                                          assets::AssetManager& assets, const Vfs& vfs,
                                          renderer::ui::DebugUiContext& ui,
                                          const renderer::ui::UiInputState& uiInput,
                                          const ecs::BridgeSyncStats& bridgeStats,
                                          std::vector<renderer::passes::HudVertex>& outOverlayVertices,
                                          physics::PhysicsWorld* physicsWorld,
                                          audio::AudioEngine* audioEngine,
                                          script::HotReloadManager* scriptMgr,
                                          const ai::AiSystem* aiSystem) {
    outOverlayVertices.clear();
    if (!enabled_) return false;

    // 1. Harvest completed async 1x1 Visibility Buffer GPU pick result
    (void)PollPickResults(world, bridge, renderer, &ui);

    if (selectedEntity_.IsValid() && !world.IsAlive(selectedEntity_)) {
        selectedEntity_ = ecs::kInvalidEntity;
    }

    // 2. Build Hierarchy & Inspector UI panels first so UI hit-testing takes priority over 3D viewport
    if (!(mode_ == EditorMode::Play && hideEditorPanelsInPlayMode_)) {
        BuildHierarchyPanel(world, bridge, renderer, assets, vfs, ui, bridgeStats, physicsWorld,
                            audioEngine, scriptMgr, aiSystem);
        BuildInspectorPanel(world, renderer, vfs, ui, physicsWorld, audioEngine, scriptMgr);
    }
    const bool uiCaptured = ui.WantsCaptureMouse();

    // 3. 3D Gizmo interaction (only in Edit mode and when mouse is not captured by UI panels)
    bool gizmoCaptured = false;
    if (mode_ == EditorMode::Edit && !uiCaptured && selectedEntity_.IsValid()) {
        GizmoPointerInput gIn{};
        gIn.mouseX = uiInput.mouseX;
        gIn.mouseY = uiInput.mouseY;
        gIn.mouseDown = uiInput.mouseDown;
        gIn.mousePressed = uiInput.mousePressed;
        gIn.mouseReleased = uiInput.mouseReleased;
        gIn.fbWidth = uiInput.fbWidth;
        gIn.fbHeight = uiInput.fbHeight;
        gizmoCaptured =
            gizmo_.UpdateInteraction(world, selectedEntity_, renderer.GetCamera(), gIn, undoStack_);
    } else if (mode_ == EditorMode::Play) {
        gizmo_.CancelDrag();
    }

    // 4. Viewport click-to-pick (short click < 7 px movement, outside UI & Gizmo)
    if (!uiCaptured && !gizmoCaptured) {
        if (uiInput.mousePressed) {
            viewportPressActive_ = true;
            viewportPressX_ = uiInput.mouseX;
            viewportPressY_ = uiInput.mouseY;
        }
        if (uiInput.mouseReleased && viewportPressActive_) {
            const float dx = uiInput.mouseX - viewportPressX_;
            const float dy = uiInput.mouseY - viewportPressY_;
            if (dx * dx + dy * dy <= 49.0f) {
                TriggerViewportPick(world, renderer, uiInput.mouseX, uiInput.mouseY,
                                    uiInput.fbWidth, uiInput.fbHeight, &ui, physicsWorld);
            }
            viewportPressActive_ = false;
        }
    } else if (!uiInput.mouseDown) {
        viewportPressActive_ = false;
    }

    // 5. Emit optional NavMesh + active A* path debug overlay and 3D Gizmo (single DrawCall!)
    if (showNavMeshOverlay_ && aiSystem) {
        EmitNavMeshOverlay(*aiSystem, renderer.GetCamera(), uiInput.fbWidth, uiInput.fbHeight,
                           outOverlayVertices);
    }
    if (mode_ == EditorMode::Edit && selectedEntity_.IsValid()) {
        gizmo_.EmitOverlayVertices(world, selectedEntity_, renderer.GetCamera(), uiInput.fbWidth,
                                   uiInput.fbHeight, outOverlayVertices);
    }

    return uiCaptured || gizmoCaptured;
}

bool EditorContext::HandleKeyDown(uint32_t keyCode, bool /*ctrlHeld*/, ecs::World& world,
                                  ecs::RenderSceneBridge& bridge, renderer::SceneRenderer& renderer,
                                  assets::AssetManager& assets, renderer::ui::DebugUiContext* ui) {
    if (!enabled_) return false;
    if (keyCode == 'P' || keyCode == 'p') {
        (void)TogglePie(world, bridge, renderer, &assets, ui);
        return true;
    }
    if (keyCode == '1') {
        gizmo_.SetMode(GizmoMode::Translate);
        if (ui) ui->ShowToast("GIZMO: TRANSLATE", 1.2f, false);
        return true;
    }
    if (keyCode == '2') {
        gizmo_.SetMode(GizmoMode::Rotate);
        if (ui) ui->ShowToast("GIZMO: ROTATE", 1.2f, false);
        return true;
    }
    if (keyCode == '3') {
        gizmo_.SetMode(GizmoMode::Scale);
        if (ui) ui->ShowToast("GIZMO: SCALE", 1.2f, false);
        return true;
    }
    if (keyCode == 'Z' || keyCode == 'z') {
        return Undo(world, ui);
    }
    if (keyCode == 'X' || keyCode == 'x') {
        return Redo(world, ui);
    }
    if (keyCode == 'F' || keyCode == 'f') {
        FocusCameraOnSelected(world, renderer);
        return true;
    }
    // GLFW Backspace (259) or Delete (261)
    if (keyCode == 259u || keyCode == 261u) {
        return DeleteSelected(world, ui);
    }
    return false;
}

}  // namespace engine::editor
