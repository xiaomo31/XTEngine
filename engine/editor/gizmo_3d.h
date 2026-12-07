#pragma once

#include <cstdint>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/editor/undo_stack.h"
#include "engine/renderer/passes/debug_hud_pass.h"
#include "engine/renderer/scene/fps_camera.h"

namespace engine::editor {

enum class GizmoMode : uint8_t {
    Translate = 0,
    Rotate = 1,
    Scale = 2,
};

enum class GizmoAxis : uint8_t {
    None = 0,
    X = 1,
    Y = 2,
    Z = 3,
};

inline const char* GizmoModeName(GizmoMode m) noexcept {
    switch (m) {
        case GizmoMode::Translate: return "TRANSLATE";
        case GizmoMode::Rotate: return "ROTATE";
        case GizmoMode::Scale: return "SCALE";
    }
    return "TRANSLATE";
}

struct GizmoPointerInput {
    float mouseX = 0.0f;  // Framebuffer physical pixel X
    float mouseY = 0.0f;  // Framebuffer physical pixel Y
    bool mouseDown = false;
    bool mousePressed = false;
    bool mouseReleased = false;
    uint32_t fbWidth = 1280u;
    uint32_t fbHeight = 720u;
};

// E3: Zero-dependency screen-projected 3D Transform Gizmo (Translate / Rotate / Scale).
// Renders RGB world-axis handles, arrowheads, rotation rings & selection reticle directly into
// DebugHudPass HudVertex quads (zero extra GPU passes, zero native types).
class Gizmo3D {
public:
    Gizmo3D() = default;

    void SetMode(GizmoMode mode) noexcept { mode_ = mode; }
    GizmoMode GetMode() const noexcept { return mode_; }
    GizmoAxis GetHoveredAxis() const noexcept { return hoveredAxis_; }
    GizmoAxis GetActiveAxis() const noexcept { return activeAxis_; }
    bool IsDragging() const noexcept { return dragging_; }
    bool WantsCaptureMouse() const noexcept {
        return dragging_ || hoveredAxis_ != GizmoAxis::None;
    }

    // Projects a 3D world point to framebuffer pixel coordinates [0..fbW, 0..fbH].
    // Returns false if behind the camera near plane.
    static bool ProjectWorldToScreen(const Vec3& worldPos, const renderer::scene::Mat4& viewProj,
                                     uint32_t fbW, uint32_t fbH, float& outPx,
                                     float& outPy) noexcept;

    // Unprojects framebuffer pixel coordinates to a normalized world-space ray (origin + dir)
    static void ScreenToWorldRay(float px, float py, uint32_t fbW, uint32_t fbH,
                                 const renderer::scene::FpsCamera& camera, Vec3& outOrigin,
                                 Vec3& outDir) noexcept;

    // Computes axis handle screen-space endpoint (useful both for rendering and automated tests)
    static bool ComputeAxisHandleScreenPoint(const Vec3& origin, GizmoAxis axis,
                                             const renderer::scene::FpsCamera& camera, uint32_t fbW,
                                             uint32_t fbH, float& outOriginPx, float& outOriginPy,
                                             float& outTipPx, float& outTipPy,
                                             float& outWorldLen) noexcept;

    // Handles hover, drag start, live transform update, and UndoStack commit on release.
    // Returns true if Gizmo consumed pointer input this frame.
    bool UpdateInteraction(ecs::World& world, ecs::EntityId selectedEntity,
                           const renderer::scene::FpsCamera& camera, const GizmoPointerInput& input,
                           UndoStack& undoStack);

    // Appends 3D Gizmo handles and selection corner brackets to outVertices (pixel coordinates)
    void EmitOverlayVertices(const ecs::World& world, ecs::EntityId selectedEntity,
                             const renderer::scene::FpsCamera& camera, uint32_t fbW, uint32_t fbH,
                             std::vector<renderer::passes::HudVertex>& outVertices) const;

    void CancelDrag() noexcept {
        dragging_ = false;
        activeAxis_ = GizmoAxis::None;
        hoveredAxis_ = GizmoAxis::None;
    }

private:
    static float DistancePointToSegment(float px, float py, float ax, float ay, float bx,
                                        float by) noexcept;
    static Vec3 AxisVector(GizmoAxis axis) noexcept;
    static float ComputeWorldGizmoLength(const Vec3& origin,
                                         const renderer::scene::FpsCamera& camera) noexcept;

    GizmoMode mode_ = GizmoMode::Translate;
    GizmoAxis hoveredAxis_ = GizmoAxis::None;
    GizmoAxis activeAxis_ = GizmoAxis::None;
    bool dragging_ = false;
    ecs::EntityId dragEntity_{};
    TransformCommand::State dragStartState_{};
    Vec3 dragOriginWorld_{};
    float dragStartMouseX_ = 0.0f;
    float dragStartMouseY_ = 0.0f;
    float dragAxisDirScreenX_ = 1.0f;
    float dragAxisDirScreenY_ = 0.0f;
    float dragPixelsPerUnit_ = 80.0f;
    float dragParentScale_ = 1.0f;
};

}  // namespace engine::editor
