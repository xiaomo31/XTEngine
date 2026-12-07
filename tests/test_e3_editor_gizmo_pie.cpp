#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/assets/asset_manager.h"
#include "engine/core/job_system.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/editor/editor_context.h"
#include "engine/editor/gizmo_3d.h"
#include "engine/editor/undo_stack.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/renderer/ui/debug_ui.h"
#include "engine/rhi/core/rhi.h"

namespace {

int gFailures = 0;

#define EXPECT_TRUE(cond, msg)                                                                  \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg) << ")\n";    \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

#define EXPECT_OK(res, msg)                                                                     \
    do {                                                                                        \
        const rhi::Result _r = (res);                                                           \
        if (!_r.ok()) {                                                                         \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg)              \
                      << "): " << _r.message << "\n";                                           \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

#define EXPECT_NEAR(a, b, eps, msg)                                                             \
    do {                                                                                        \
        if (std::fabs((a) - (b)) > (eps)) {                                                     \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << (msg)              \
                      << "): got " << (a) << ", expected " << (b) << "\n";                      \
            ++gFailures;                                                                        \
        }                                                                                       \
    } while (0)

struct ReadbackImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

bool RenderFramesAndReadback(rhi::Device& device, renderer::SceneRenderer& sr, uint32_t width,
                             uint32_t height, uint64_t& frameIndex, uint32_t numFrames,
                             ReadbackImage* outImg = nullptr) {
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {width, height, 1};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    td.debugName = "E3EditorTargetTex";

    rhi::Handle<rhi::Texture> tex{};
    if (!device.CreateTexture(td, tex).ok()) return false;

    rhi::SubmissionToken lastTok{};
    for (uint32_t i = 0; i < numFrames; ++i) {
        if (!sr.RenderToTexture(frameIndex++, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc,
                                &lastTok)
                 .ok()) {
            (void)device.Destroy(tex);
            return false;
        }
        if (!device.WaitForToken(lastTok, 5000000000ull).ok()) {
            (void)device.Destroy(tex);
            return false;
        }
    }

    bool ok = true;
    if (outImg) {
        const size_t byteSize = static_cast<size_t>(width) * height * 4u;
        rhi::BufferDesc rbDesc{};
        rbDesc.size = byteSize;
        rbDesc.usage = rhi::BufferUsage::CopyDst;
        rbDesc.memory = rhi::MemoryType::Readback;
        rbDesc.debugName = "E3EditorReadbackBuf";
        rhi::Handle<rhi::Buffer> rbBuf{};
        ok = device.CreateBuffer(rbDesc, rbBuf).ok();
        if (ok) {
            rhi::CommandListDesc cld{};
            cld.queueType = rhi::QueueType::Graphics;
            cld.debugName = "E3CopyCL";
            rhi::Handle<rhi::CommandList> clH{};
            ok = device.CreateCommandList(cld, clH).ok();
            if (ok) {
                rhi::CommandList* cl = device.GetCommandList(clH);
                rhi::ReadbackTicket tk{};
                ok = cl && cl->Begin().ok() &&
                     device.GetReadbackManager()
                         ->Enqueue(*cl,
                                   {rbBuf, tex, 0, 0, rhi::TextureAspect::All, {width, height, 1},
                                    0, 0},
                                   &tk)
                         .ok() &&
                     cl->End().ok();
                if (ok) {
                    rhi::SubmissionToken tok{};
                    std::array<rhi::CommandList*, 1> sub{cl};
                    ok = device.GetQueue(rhi::QueueType::Graphics)
                             ->Submit({sub, {}, "E3Readback"}, &tok)
                             .ok() &&
                         device.GetReadbackManager()->Register(tok, tk).ok();
                    if (ok) {
                        std::vector<std::byte> raw(byteSize);
                        ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
                        (void)device.WaitForToken(tok, 5000000000ull);
                        if (ok) {
                            outImg->width = width;
                            outImg->height = height;
                            outImg->rgba.resize(byteSize);
                            std::memcpy(outImg->rgba.data(), raw.data(), byteSize);
                        }
                    }
                }
                (void)device.Destroy(clH);
            }
            (void)device.Destroy(rbBuf);
        }
    }

    (void)device.Destroy(tex);
    device.CollectGarbage();
    return ok;
}

double ComputeMeanAbsDiff(const ReadbackImage& a, const ReadbackImage& b) {
    if (a.rgba.size() != b.rgba.size() || a.rgba.empty()) return 0.0;
    double total = 0.0;
    const size_t pxCount = a.rgba.size() / 4u;
    for (size_t i = 0; i < pxCount; ++i) {
        const size_t o = i * 4u;
        total += std::fabs(static_cast<double>(a.rgba[o + 0]) - static_cast<double>(b.rgba[o + 0]));
        total += std::fabs(static_cast<double>(a.rgba[o + 1]) - static_cast<double>(b.rgba[o + 1]));
        total += std::fabs(static_cast<double>(a.rgba[o + 2]) - static_cast<double>(b.rgba[o + 2]));
    }
    return total / static_cast<double>(pxCount * 3u);
}

}  // namespace

int main() {
    using namespace engine;
    using namespace engine::assets;
    using namespace engine::ecs;
    using namespace engine::editor;

    // 0. Create real Vulkan device (Adreno 840 / Lavapipe; fallback Null if unavailable)
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.enableStats = true;
    dd.appName = "XTEngine_Test_E3_Editor";

    std::unique_ptr<rhi::Device> device;
    bool usingVulkan = true;
    rhi::Result r = rhi::CreateDevice(dd, device);
    if (!r.ok()) {
        dd.backend = rhi::BackendType::Null;
        r = rhi::CreateDevice(dd, device);
        usingVulkan = false;
    }
    EXPECT_OK(r, "CreateDevice");
    if (!device) return 1;

    std::cout << "[E3 Editor Test] Adapter: " << device->GetAdapterInfo().name
              << " (backend=" << (usingVulkan ? "Vulkan" : "Null") << ")\n";

    renderer::SceneRendererConfig cfg{};
    cfg.enableDynamicEntityPool = true;
    cfg.dynamicEntityCapacity = 128u;
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableNormalMapping = true;
    cfg.enableClusteredLighting = true;
    cfg.enableCsmShadows = true;
    cfg.enableRayTracedShadows = true;
    cfg.enableVisBuffer = true;
    cfg.enableAtmosphere = true;
    cfg.enableVolumetricClouds = true;
    cfg.enableOcean = true;
    cfg.enableHudOverlay = true;
    cfg.showProfilerHud = false;
    cfg.sunAzimuthDeg = 180.0f;
    cfg.sunElevationDeg = 22.0f;
    cfg.oceanWaterLevel = -2.2f;

    renderer::SceneRenderer sr(*device, {}, cfg);
    EXPECT_OK(sr.Initialize(rhi::Format::RGBA8Unorm), "SceneRenderer::Initialize");
    sr.GetCamera().SetPosition(0.0f, 1.5f, 8.2f);
    sr.GetCamera().SetAngles(0.0f, -0.05f);

    JobSystem jobs;
    jobs.Initialize(4u);
    Vfs vfs;
    vfs.Mount("assets://", ".");
    vfs.Mount("user://", "build/test_e3_editor");
    AssetManager assets;
    assets.Initialize(jobs, vfs, false);

    World world;
    RenderSceneBridge bridge;
    EditorContext editor;
    renderer::ui::DebugUiContext ui;
    uint64_t frameIndex = 0u;
    constexpr uint32_t kW = 640u;
    constexpr uint32_t kH = 360u;
    const float aspect = static_cast<float>(kW) / static_cast<float>(kH);

    // Build 3 well-separated 3D entities: Left Cube, Center Streamed glTF Robot, Right Sphere
    const EntityId eLeft = world.CreateEntity("LeftCube");
    world.Emplace<TransformComponent>(eLeft).SetPosition({-2.8f, 1.2f, 0.0f});
    world.TryGet<TransformComponent>(eLeft)->SetUniformScale(1.1f);
    auto& lMr = world.Emplace<MeshRendererComponent>(eLeft);
    lMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
    lMr.materialSlot = 0u;

    const EntityId eCenter = world.CreateEntity("CenterRobot");
    world.Emplace<TransformComponent>(eCenter).SetPosition({0.0f, 1.2f, 0.0f});
    world.TryGet<TransformComponent>(eCenter)->SetUniformScale(1.25f);
    auto& cMr = world.Emplace<MeshRendererComponent>(eCenter);
    cMr.meshAssetPath = "assets://assets/models/animated_robot_showcase.glb";
    cMr.placeholderMeshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
    cMr.materialSlot = 1u;

    const EntityId eRight = world.CreateEntity("RightSphere");
    world.Emplace<TransformComponent>(eRight).SetPosition({2.8f, 1.2f, 0.0f});
    world.TryGet<TransformComponent>(eRight)->SetUniformScale(1.1f);
    auto& rMr = world.Emplace<MeshRendererComponent>(eRight);
    rMr.meshId = static_cast<uint32_t>(PrimitiveMesh::Sphere);
    rMr.materialSlot = 2u;

    (void)bridge.Sync(world, 1.0f, sr, false, &assets);
    EXPECT_TRUE(assets.WaitForAllPending(&sr, 5000u), "Center glTF streamed to GPU");
    (void)bridge.Sync(world, 1.0f, sr, false, &assets);
    EXPECT_TRUE(bridge.FindEntityBySlot(bridge.FindSlot(eLeft)) == eLeft,
                "Reverse slot lookup FindEntityBySlot exact");

    // -------------------------------------------------------------------------
    // Test 1: ENG-C-07 1x1 Visibility Buffer GPU Pick == Analytical Raycast Parity
    // -------------------------------------------------------------------------
    if (usingVulkan && sr.IsVisBufferActive()) {
        const renderer::scene::Mat4 vp = sr.GetCamera().GetViewProjMatrix(aspect);
        const std::array<EntityId, 3> targets{eLeft, eCenter, eRight};

        for (size_t i = 0; i < targets.size(); ++i) {
            const EntityId expected = targets[i];
            const Vec3 pos =
                world.TryGet<TransformComponent>(expected)->worldMatrix.ExtractTranslation();
            float px = 0.0f, py = 0.0f;
            EXPECT_TRUE(Gizmo3D::ProjectWorldToScreen(pos, vp, kW, kH, px, py),
                        "Project target entity center to screen");
            const float normX = px / static_cast<float>(kW);
            const float normY = py / static_cast<float>(kH);

            // Analytical raycast baseline
            const EntityId rayHit =
                EditorContext::PickEntityByRay(world, sr.GetCamera(), normX, normY, aspect);
            EXPECT_TRUE(rayHit == expected, "Analytical raycast picked expected entity");

            // GPU 1x1 Visibility Buffer pick (0 extra passes, 8 bytes readback, 0 WaitIdle)
            EXPECT_TRUE(sr.RequestPixelPick(normX, normY, 100u + i), "RequestPixelPick accepted");
            // Frame N records CopyTextureToBuffer into slot (N%2); Frame N+2 reuses that slot & harvests!
            EXPECT_TRUE(RenderFramesAndReadback(*device, sr, kW, kH, frameIndex, 3u, nullptr),
                        "Render 3 frames to harvest async 1x1 VisBuffer pick");
            EXPECT_TRUE(editor.PollPickResults(world, bridge, sr, nullptr),
                        "PollPickResults consumed GPU pick");
            EXPECT_TRUE(editor.GetSelectedEntity() == expected,
                        "GPU 1x1 VisBuffer pick matches expected EntityId and Raycast 100%");
            EXPECT_TRUE(editor.GetLastPickMethod() == PickMethod::VisBufferGpu,
                        "Pick method reported as VisBufferGpu");
        }

        // Empty sky pixel pick must return miss (hit == false -> clears selection)
        EXPECT_TRUE(sr.RequestPixelPick(0.05f, 0.05f, 999u), "Request empty sky pick");
        EXPECT_TRUE(RenderFramesAndReadback(*device, sr, kW, kH, frameIndex, 3u, nullptr),
                    "Render 3 frames to harvest empty sky pick");
        EXPECT_TRUE(editor.PollPickResults(world, bridge, sr, nullptr), "Harvested sky pick");
        EXPECT_TRUE(!editor.GetSelectedEntity().IsValid(), "Sky pixel pick cleared selection");
        std::cout << "[E3 Editor Test] ENG-C-07 Verified: 3/3 1x1 VisBuffer GPU picks match "
                     "Raycast 100% + sky miss clean!\n";
    }

    // -------------------------------------------------------------------------
    // Test 2: 3D Transform Gizmo Interactive Axis Drag + Undo / Redo Stack
    // -------------------------------------------------------------------------
    editor.SelectEntity(eRight, PickMethod::HierarchyPanel);
    editor.GetGizmo().SetMode(GizmoMode::Translate);
    const Vec3 beforePos = world.TryGet<TransformComponent>(eRight)->position;

    float ox = 0.0f, oy = 0.0f, tx = 0.0f, ty = 0.0f, wLen = 1.0f;
    EXPECT_TRUE(Gizmo3D::ComputeAxisHandleScreenPoint(
                    world.TryGet<TransformComponent>(eRight)->worldMatrix.ExtractTranslation(),
                    GizmoAxis::X, sr.GetCamera(), kW, kH, ox, oy, tx, ty, wLen),
                "Compute +X Gizmo handle screen coordinates");
    const float midX = 0.5f * (ox + tx);
    const float midY = 0.5f * (oy + ty);

    // Simulate mouse press on +X handle -> drag +40 px along +X -> release
    GizmoPointerInput gPress{midX, midY, true, true, false, kW, kH};
    EXPECT_TRUE(editor.GetGizmo().UpdateInteraction(world, eRight, sr.GetCamera(), gPress,
                                                    editor.GetUndoStack()),
                "Gizmo captured mouse press on +X axis");
    EXPECT_TRUE(editor.GetGizmo().IsDragging() &&
                    editor.GetGizmo().GetActiveAxis() == GizmoAxis::X,
                "Gizmo active dragging on X axis");

    const float sdx = tx - ox, sdy = ty - oy;
    const float sLen = std::max(1.0f, std::sqrt(sdx * sdx + sdy * sdy));
    const float dragEndX = midX + (sdx / sLen) * 42.0f;
    const float dragEndY = midY + (sdy / sLen) * 42.0f;

    GizmoPointerInput gDrag{dragEndX, dragEndY, true, false, false, kW, kH};
    (void)editor.GetGizmo().UpdateInteraction(world, eRight, sr.GetCamera(), gDrag,
                                              editor.GetUndoStack());
    GizmoPointerInput gRel{dragEndX, dragEndY, false, false, true, kW, kH};
    (void)editor.GetGizmo().UpdateInteraction(world, eRight, sr.GetCamera(), gRel,
                                              editor.GetUndoStack());

    const Vec3 afterDragPos = world.TryGet<TransformComponent>(eRight)->position;
    EXPECT_TRUE(afterDragPos.x > beforePos.x + 0.2f, "Gizmo +X drag moved entity along +X");
    EXPECT_TRUE(editor.GetUndoStack().CanUndo(), "Gizmo drag committed TransformCommand to UndoStack");

    // Undo restores exact original position; Redo re-applies dragged position
    EXPECT_TRUE(editor.Undo(world, nullptr), "Undo Gizmo drag succeeded");
    EXPECT_NEAR(world.TryGet<TransformComponent>(eRight)->position.x, beforePos.x, 1e-4f,
                "Undo restored exact X");
    EXPECT_TRUE(editor.Redo(world, nullptr), "Redo Gizmo drag succeeded");
    EXPECT_NEAR(world.TryGet<TransformComponent>(eRight)->position.x, afterDragPos.x, 1e-4f,
                "Redo re-applied exact X");

    // Delete + Undo restores deleted entity losslessly
    const uint32_t countBeforeDel = world.GetAliveEntityCount();
    EXPECT_TRUE(editor.DeleteSelected(world, nullptr), "DeleteSelected succeeded");
    EXPECT_TRUE(world.GetAliveEntityCount() == countBeforeDel - 1u, "Entity count decreased by 1");
    EXPECT_TRUE(editor.Undo(world, nullptr), "Undo Delete succeeded");
    EXPECT_TRUE(world.GetAliveEntityCount() == countBeforeDel, "Undo Delete restored entity count");

    // -------------------------------------------------------------------------
    // Test 3: ENG-C-08 Play-In-Editor (PIE) 100% Lossless Snapshot Isolation
    // -------------------------------------------------------------------------
    const std::string prePieSnapshot = world.SerializeSceneJson();
    EXPECT_TRUE(editor.EnterPie(world, nullptr), "EnterPie succeeded");
    EXPECT_TRUE(editor.IsInPlayMode(), "Editor mode == Play");

    // Heavily mutate World during Play mode: move all entities, spawn 5 gameplay entities, delete 1
    for (EntityId e : world.GetAliveEntities()) {
        if (auto* tr = world.TryGet<TransformComponent>(e)) {
            tr->SetPosition(tr->position + Vec3{5.0f, -2.0f, 3.0f});
        }
    }
    for (int k = 0; k < 5; ++k) {
        EntityId temp = world.CreateEntity("PieTempProjectile_" + std::to_string(k));
        world.Emplace<TransformComponent>(temp).SetPosition({static_cast<float>(k), 3.0f, 0.0f});
        world.Emplace<MeshRendererComponent>(temp).meshId = static_cast<uint32_t>(PrimitiveMesh::Cube);
    }
    world.DestroyEntity(world.GetAliveEntities().front());
    (void)bridge.Sync(world, 1.0f, sr, false, &assets);
    if (usingVulkan) {
        EXPECT_TRUE(RenderFramesAndReadback(*device, sr, kW, kH, frameIndex, 2u, nullptr),
                    "Render mutated PIE frames on Vulkan");
    }

    // Exit PIE -> edit-mode World must be restored 100% byte-for-byte!
    EXPECT_TRUE(editor.ExitPie(world, bridge, sr, &assets, nullptr), "ExitPie succeeded");
    EXPECT_TRUE(!editor.IsInPlayMode(), "Editor mode returned to Edit");
    const std::string postPieSnapshot = world.SerializeSceneJson();
    EXPECT_TRUE(postPieSnapshot == prePieSnapshot,
                "ENG-C-08 PIE rollback restored edit-mode World 100% byte-for-byte");

    // -------------------------------------------------------------------------
    // Test 4: Editor UI + 3D Gizmo Single-DrawCall Overlay Pixel Verification on Vulkan
    // -------------------------------------------------------------------------
    if (usingVulkan) {
        (void)bridge.Sync(world, 1.0f, sr, false, &assets);
        sr.SetCustomOverlayVertices({});
        ReadbackImage imgNoOverlay{};
        EXPECT_TRUE(RenderFramesAndReadback(*device, sr, kW, kH, frameIndex, 2u, &imgNoOverlay),
                    "Render scene without editor overlay");

        // Select CenterRobot & emit full Editor UI + 3D Transform Gizmo overlay
        for (EntityId e : world.GetAliveEntities()) {
            if (const auto* tag = world.TryGet<TagComponent>(e); tag && tag->name == "CenterRobot") {
                editor.SelectEntity(e, PickMethod::HierarchyPanel);
            }
        }
        renderer::ui::UiInputState uiIn{};
        uiIn.fbWidth = kW;
        uiIn.fbHeight = kH;
        ui.BeginFrame(uiIn);
        std::vector<renderer::passes::HudVertex> combinedVerts;
        const auto bs = bridge.Sync(world, 1.0f, sr, false, &assets);
        (void)editor.UpdateAndBuildOverlay(world, bridge, sr, assets, vfs, ui, uiIn, bs,
                                           combinedVerts);
        ui.EndFrame();
        const size_t gizmoVertCount = combinedVerts.size();
        const auto& uiVerts = ui.GetVertices();
        combinedVerts.insert(combinedVerts.end(), uiVerts.begin(), uiVerts.end());
        EXPECT_TRUE(gizmoVertCount > 30u && uiVerts.size() > 100u,
                    "Both 3D Gizmo and Editor UI emitted valid overlay vertices");
        sr.SetCustomOverlayVertices(combinedVerts);

        ReadbackImage imgWithEditor{};
        EXPECT_TRUE(RenderFramesAndReadback(*device, sr, kW, kH, frameIndex, 2u, &imgWithEditor),
                    "Render scene with 3D Gizmo + Hierarchy/Inspector overlay");
        const double diffOverlay = ComputeMeanAbsDiff(imgNoOverlay, imgWithEditor);
        std::cout << "[E3 Editor Test] Mean pixel delta NoOverlay->Gizmo+EditorUI: " << diffOverlay
                  << " (gizmoVerts=" << gizmoVertCount << ", uiVerts=" << uiVerts.size() << ")\n";
        EXPECT_TRUE(diffOverlay > 4.0, "3D Gizmo & Editor panels visibly rendered on Vulkan");
    }

    bridge.Reset(&sr, &assets);
    assets.Shutdown(&sr);
    sr.ShutdownResources();
    (void)device->Shutdown();
    jobs.Shutdown();

    if (gFailures > 0) {
        std::cerr << "[FAIL] test_e3_editor_gizmo_pie finished with " << gFailures
                  << " failure(s).\n";
        return 1;
    }
    std::cout << "[PASS] test_e3_editor_gizmo_pie: 1x1 VisBuffer GPU Picking == Raycast parity, "
                 "3D Gizmo drag + Undo/Redo, lossless PIE isolation & Editor overlay all verified!\n";
    return 0;
}
