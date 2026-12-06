#include "engine/editor/gizmo_3d.h"

#include <algorithm>
#include <cmath>

namespace engine::editor {

namespace {

constexpr float kPi = 3.14159265358979323846f;
// Solid white texel UV inside DebugHudPass 128x64 font atlas (slot 96)
constexpr float kSolidU = 4.0f / 128.0f;
constexpr float kSolidV = 52.0f / 64.0f;

struct Rgba {
    float r, g, b, a;
};

void PushThickLine(std::vector<renderer::passes::HudVertex>& verts, float x0, float y0, float x1,
                   float y1, float thickness, const Rgba& c) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.5f) return;
    const float nx = (-dy / len) * (thickness * 0.5f);
    const float ny = (dx / len) * (thickness * 0.5f);

    const renderer::passes::HudVertex v0{x0 + nx, y0 + ny, kSolidU, kSolidV, c.r, c.g, c.b, c.a};
    const renderer::passes::HudVertex v1{x1 + nx, y1 + ny, kSolidU, kSolidV, c.r, c.g, c.b, c.a};
    const renderer::passes::HudVertex v2{x1 - nx, y1 - ny, kSolidU, kSolidV, c.r, c.g, c.b, c.a};
    const renderer::passes::HudVertex v3{x0 - nx, y0 - ny, kSolidU, kSolidV, c.r, c.g, c.b, c.a};

    verts.push_back(v0);
    verts.push_back(v1);
    verts.push_back(v2);
    verts.push_back(v0);
    verts.push_back(v2);
    verts.push_back(v3);
}

void PushTriangle(std::vector<renderer::passes::HudVertex>& verts, float x0, float y0, float x1,
                  float y1, float x2, float y2, const Rgba& c) {
    verts.push_back({x0, y0, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
    verts.push_back({x1, y1, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
    verts.push_back({x2, y2, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
}

void PushFilledSquare(std::vector<renderer::passes::HudVertex>& verts, float cx, float cy,
                      float halfSize, const Rgba& c) {
    const float x0 = cx - halfSize;
    const float y0 = cy - halfSize;
    const float x1 = cx + halfSize;
    const float y1 = cy + halfSize;
    verts.push_back({x0, y0, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
    verts.push_back({x1, y0, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
    verts.push_back({x1, y1, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
    verts.push_back({x0, y0, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
    verts.push_back({x1, y1, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
    verts.push_back({x0, y1, kSolidU, kSolidV, c.r, c.g, c.b, c.a});
}

Vec3 TransformPoint4(const renderer::scene::Mat4& m, const Vec3& p, float& outW) noexcept {
    const float x = m.m[0] * p.x + m.m[4] * p.y + m.m[8] * p.z + m.m[12];
    const float y = m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13];
    const float z = m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14];
    outW = m.m[3] * p.x + m.m[7] * p.y + m.m[11] * p.z + m.m[15];
    return {x, y, z};
}

}  // namespace

Vec3 Gizmo3D::AxisVector(GizmoAxis axis) noexcept {
    switch (axis) {
        case GizmoAxis::X: return {1.0f, 0.0f, 0.0f};
        case GizmoAxis::Y: return {0.0f, 1.0f, 0.0f};
        case GizmoAxis::Z: return {0.0f, 0.0f, 1.0f};
        case GizmoAxis::None: break;
    }
    return {0.0f, 0.0f, 0.0f};
}

float Gizmo3D::ComputeWorldGizmoLength(const Vec3& origin,
                                       const renderer::scene::FpsCamera& camera) noexcept {
    const auto cp = camera.GetPosition();
    const float dx = origin.x - cp.x;
    const float dy = origin.y - cp.y;
    const float dz = origin.z - cp.z;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    return std::clamp(dist * 0.17f, 0.55f, 4.0f);
}

bool Gizmo3D::ProjectWorldToScreen(const Vec3& worldPos, const renderer::scene::Mat4& viewProj,
                                   uint32_t fbW, uint32_t fbH, float& outPx,
                                   float& outPy) noexcept {
    if (fbW == 0u || fbH == 0u) return false;
    float w = 0.0f;
    const Vec3 clip = TransformPoint4(viewProj, worldPos, w);
    if (w <= 1e-4f) return false;
    const float invW = 1.0f / w;
    const float ndcX = clip.x * invW;
    const float ndcY = clip.y * invW;
    // Matches gpu_cull_hiz.comp: uv = (ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5)
    outPx = (ndcX * 0.5f + 0.5f) * static_cast<float>(fbW);
    outPy = (0.5f - ndcY * 0.5f) * static_cast<float>(fbH);
    return true;
}

void Gizmo3D::ScreenToWorldRay(float px, float py, uint32_t fbW, uint32_t fbH,
                               const renderer::scene::FpsCamera& camera, Vec3& outOrigin,
                               Vec3& outDir) noexcept {
    const float w = static_cast<float>(std::max<uint32_t>(1u, fbW));
    const float h = static_cast<float>(std::max<uint32_t>(1u, fbH));
    const float aspect = w / h;
    const renderer::scene::Mat4 invVp = camera.GetInvViewProjMatrix(aspect);

    const float ndcX = (px / w) * 2.0f - 1.0f;
    const float ndcY = 1.0f - (py / h) * 2.0f;

    float wNear = 1.0f, wFar = 1.0f;
    const Vec3 pNear = TransformPoint4(invVp, {ndcX, ndcY, 0.0f}, wNear);
    const Vec3 pFar = TransformPoint4(invVp, {ndcX, ndcY, 1.0f}, wFar);

    const float invWN = (std::fabs(wNear) > 1e-6f) ? (1.0f / wNear) : 1.0f;
    const float invWF = (std::fabs(wFar) > 1e-6f) ? (1.0f / wFar) : 1.0f;
    const Vec3 nearW = pNear * invWN;
    const Vec3 farW = pFar * invWF;

    const auto cp = camera.GetPosition();
    outOrigin = {cp.x, cp.y, cp.z};
    Vec3 d = farW - nearW;
    const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len > 1e-6f) {
        outDir = d * (1.0f / len);
    } else {
        const auto fwd = camera.GetForwardDir();
        outDir = {fwd.x, fwd.y, fwd.z};
    }
}

bool Gizmo3D::ComputeAxisHandleScreenPoint(const Vec3& origin, GizmoAxis axis,
                                           const renderer::scene::FpsCamera& camera, uint32_t fbW,
                                           uint32_t fbH, float& outOriginPx, float& outOriginPy,
                                           float& outTipPx, float& outTipPy,
                                           float& outWorldLen) noexcept {
    if (axis == GizmoAxis::None || fbW == 0u || fbH == 0u) return false;
    const float aspect = static_cast<float>(fbW) / static_cast<float>(fbH);
    const renderer::scene::Mat4 vp = camera.GetViewProjMatrix(aspect);
    outWorldLen = ComputeWorldGizmoLength(origin, camera);
    const Vec3 tipWorld = origin + AxisVector(axis) * outWorldLen;
    if (!ProjectWorldToScreen(origin, vp, fbW, fbH, outOriginPx, outOriginPy)) return false;
    if (!ProjectWorldToScreen(tipWorld, vp, fbW, fbH, outTipPx, outTipPy)) return false;
    return true;
}

float Gizmo3D::DistancePointToSegment(float px, float py, float ax, float ay, float bx,
                                      float by) noexcept {
    const float abx = bx - ax;
    const float aby = by - ay;
    const float apx = px - ax;
    const float apy = py - ay;
    const float abLen2 = abx * abx + aby * aby;
    float t = 0.0f;
    if (abLen2 > 1e-5f) {
        t = std::clamp((apx * abx + apy * aby) / abLen2, 0.0f, 1.0f);
    }
    const float cx = ax + abx * t;
    const float cy = ay + aby * t;
    const float dx = px - cx;
    const float dy = py - cy;
    return std::sqrt(dx * dx + dy * dy);
}

bool Gizmo3D::UpdateInteraction(ecs::World& world, ecs::EntityId selectedEntity,
                                const renderer::scene::FpsCamera& camera,
                                const GizmoPointerInput& input, UndoStack& undoStack) {
    if (!selectedEntity.IsValid() || !world.IsAlive(selectedEntity)) {
        CancelDrag();
        return false;
    }
    auto* tr = world.TryGet<ecs::TransformComponent>(selectedEntity);
    if (!tr) {
        CancelDrag();
        return false;
    }

    const Vec3 origin = tr->worldMatrix.ExtractTranslation();

    if (!dragging_) {
        // Hit-test X, Y, Z axes in screen space
        constexpr float kHitThresholdPx = 16.0f;
        GizmoAxis bestAxis = GizmoAxis::None;
        float bestDist = kHitThresholdPx;
        float bestDirX = 1.0f, bestDirY = 0.0f, bestPpu = 80.0f;

        const GizmoAxis axes[3] = {GizmoAxis::X, GizmoAxis::Y, GizmoAxis::Z};
        for (GizmoAxis a : axes) {
            float ox = 0.0f, oy = 0.0f, tx = 0.0f, ty = 0.0f, wLen = 1.0f;
            if (!ComputeAxisHandleScreenPoint(origin, a, camera, input.fbWidth, input.fbHeight, ox,
                                              oy, tx, ty, wLen)) {
                continue;
            }
            const float d = DistancePointToSegment(input.mouseX, input.mouseY, ox, oy, tx, ty);
            if (d < bestDist) {
                bestDist = d;
                bestAxis = a;
                const float sdx = tx - ox;
                const float sdy = ty - oy;
                const float sLen = std::sqrt(sdx * sdx + sdy * sdy);
                if (sLen > 1.0f) {
                    bestDirX = sdx / sLen;
                    bestDirY = sdy / sLen;
                    bestPpu = std::max(sLen / std::max(wLen, 0.05f), 8.0f);
                }
            }
        }
        hoveredAxis_ = bestAxis;

        if (input.mousePressed && hoveredAxis_ != GizmoAxis::None) {
            dragging_ = true;
            activeAxis_ = hoveredAxis_;
            dragEntity_ = selectedEntity;
            dragStartState_ = {tr->position, tr->rotation, tr->scale};
            dragOriginWorld_ = origin;
            dragStartMouseX_ = input.mouseX;
            dragStartMouseY_ = input.mouseY;
            dragAxisDirScreenX_ = bestDirX;
            dragAxisDirScreenY_ = bestDirY;
            dragPixelsPerUnit_ = bestPpu;

            // Account for parent scale so dragging in world units maps accurately to local space
            dragParentScale_ = 1.0f;
            const ecs::EntityId parent = world.GetParent(selectedEntity);
            if (parent.IsValid()) {
                if (const auto* pTr = world.TryGet<ecs::TransformComponent>(parent)) {
                    dragParentScale_ = std::max(pTr->worldMatrix.ExtractMaxScale(), 1e-3f);
                }
            }
            return true;
        }
        return hoveredAxis_ != GizmoAxis::None;
    }

    // Active drag
    if (dragEntity_ != selectedEntity) {
        CancelDrag();
        return false;
    }

    const float deltaMouseX = input.mouseX - dragStartMouseX_;
    const float deltaMouseY = input.mouseY - dragStartMouseY_;
    const float projectedPx = deltaMouseX * dragAxisDirScreenX_ + deltaMouseY * dragAxisDirScreenY_;
    const float worldDelta = projectedPx / std::max(dragPixelsPerUnit_, 8.0f);
    const Vec3 axisVec = AxisVector(activeAxis_);

    if (mode_ == GizmoMode::Translate) {
        const float localDelta = worldDelta / dragParentScale_;
        tr->SetPosition(dragStartState_.position + axisVec * localDelta);
        (void)world.UpdateTransformHierarchy();
    } else if (mode_ == GizmoMode::Scale) {
        const float factor = std::clamp(1.0f + worldDelta * 0.45f, 0.08f, 12.0f);
        tr->SetScale(dragStartState_.scale * factor);
        (void)world.UpdateTransformHierarchy();
    } else if (mode_ == GizmoMode::Rotate) {
        const float angleRad = (deltaMouseX - deltaMouseY) * 0.012f;
        const Quat dq = Quat::FromAxisAngle(axisVec, angleRad);
        // Combine delta rotation with start rotation
        const Quat& a = dq;
        const Quat& b = dragStartState_.rotation;
        const Quat combined{
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
        };
        tr->SetRotation(Quat::Normalize(combined));
        (void)world.UpdateTransformHierarchy();
    }

    if (input.mouseReleased || !input.mouseDown) {
        const TransformCommand::State endState{tr->position, tr->rotation, tr->scale};
        const bool moved =
            std::fabs(endState.position.x - dragStartState_.position.x) > 1e-4f ||
            std::fabs(endState.position.y - dragStartState_.position.y) > 1e-4f ||
            std::fabs(endState.position.z - dragStartState_.position.z) > 1e-4f ||
            std::fabs(endState.scale.x - dragStartState_.scale.x) > 1e-4f ||
            std::fabs(endState.rotation.x - dragStartState_.rotation.x) > 1e-4f ||
            std::fabs(endState.rotation.y - dragStartState_.rotation.y) > 1e-4f ||
            std::fabs(endState.rotation.z - dragStartState_.rotation.z) > 1e-4f;
        if (moved) {
            const char* label = (mode_ == GizmoMode::Translate)
                                    ? "Gizmo Translate"
                                    : (mode_ == GizmoMode::Rotate ? "Gizmo Rotate" : "Gizmo Scale");
            undoStack.PushExecuted(std::make_unique<TransformCommand>(
                selectedEntity, dragStartState_, endState, label));
        }
        dragging_ = false;
        activeAxis_ = GizmoAxis::None;
    }
    return true;
}

void Gizmo3D::EmitOverlayVertices(const ecs::World& world, ecs::EntityId selectedEntity,
                                  const renderer::scene::FpsCamera& camera, uint32_t fbW,
                                  uint32_t fbH,
                                  std::vector<renderer::passes::HudVertex>& outVertices) const {
    if (!selectedEntity.IsValid() || !world.IsAlive(selectedEntity) || fbW == 0u || fbH == 0u) {
        return;
    }
    const auto* tr = world.TryGet<ecs::TransformComponent>(selectedEntity);
    if (!tr) return;

    const float aspect = static_cast<float>(fbW) / static_cast<float>(fbH);
    const renderer::scene::Mat4 vp = camera.GetViewProjMatrix(aspect);
    const Vec3 origin = tr->worldMatrix.ExtractTranslation();

    float ox = 0.0f, oy = 0.0f;
    if (!ProjectWorldToScreen(origin, vp, fbW, fbH, ox, oy)) return;

    // 1. Subtle glowing amber corner selection reticle projected around entity bounding sphere
    float screenRad = 32.0f;
    if (const auto* mr = world.TryGet<ecs::MeshRendererComponent>(selectedEntity)) {
        const float worldRad =
            std::max(0.15f, mr->localBoundingRadius * tr->worldMatrix.ExtractMaxScale());
        const auto right = camera.GetRightDir();
        float rx = 0.0f, ry = 0.0f;
        if (ProjectWorldToScreen(origin + Vec3{right.x, right.y, right.z} * worldRad, vp, fbW, fbH,
                                 rx, ry)) {
            screenRad = std::clamp(std::sqrt((rx - ox) * (rx - ox) + (ry - oy) * (ry - oy)),
                                   18.0f, 180.0f);
        }
    }
    const float bLen = std::clamp(screenRad * 0.35f, 8.0f, 22.0f);
    constexpr Rgba kReticleCol{1.0f, 0.84f, 0.28f, 0.92f};
    const float lx = ox - screenRad, rx = ox + screenRad;
    const float ty = oy - screenRad, by = oy + screenRad;
    PushThickLine(outVertices, lx, ty, lx + bLen, ty, 2.5f, kReticleCol);
    PushThickLine(outVertices, lx, ty, lx, ty + bLen, 2.5f, kReticleCol);
    PushThickLine(outVertices, rx, ty, rx - bLen, ty, 2.5f, kReticleCol);
    PushThickLine(outVertices, rx, ty, rx, ty + bLen, 2.5f, kReticleCol);
    PushThickLine(outVertices, lx, by, lx + bLen, by, 2.5f, kReticleCol);
    PushThickLine(outVertices, lx, by, lx, by - bLen, 2.5f, kReticleCol);
    PushThickLine(outVertices, rx, by, rx - bLen, by, 2.5f, kReticleCol);
    PushThickLine(outVertices, rx, by, rx, by - bLen, 2.5f, kReticleCol);

    // 2. RGB World Axes (X = Red, Y = Green, Z = Blue) with highlight on hover/drag
    struct AxisStyle {
        GizmoAxis axis;
        Rgba baseColor;
        Rgba hiColor;
    };
    const AxisStyle styles[3] = {
        {GizmoAxis::X, {0.96f, 0.24f, 0.24f, 0.96f}, {1.0f, 0.92f, 0.35f, 1.0f}},
        {GizmoAxis::Y, {0.22f, 0.94f, 0.36f, 0.96f}, {1.0f, 0.92f, 0.35f, 1.0f}},
        {GizmoAxis::Z, {0.26f, 0.56f, 1.00f, 0.96f}, {1.0f, 0.92f, 0.35f, 1.0f}},
    };

    const float worldLen = ComputeWorldGizmoLength(origin, camera);

    // In Rotate mode, also render 3D projected orientation rings around X/Y/Z
    if (mode_ == GizmoMode::Rotate) {
        constexpr int kSegs = 28;
        const Vec3 uVecs[3] = {{0, 1, 0}, {1, 0, 0}, {1, 0, 0}};
        const Vec3 vVecs[3] = {{0, 0, 1}, {0, 0, 1}, {0, 1, 0}};
        for (int a = 0; a < 3; ++a) {
            const bool hi = (activeAxis_ == styles[a].axis || hoveredAxis_ == styles[a].axis);
            const Rgba col = hi ? styles[a].hiColor : styles[a].baseColor;
            const float ringR = worldLen * 0.85f;
            float prevPx = 0.0f, prevPy = 0.0f;
            bool prevOk = false;
            for (int s = 0; s <= kSegs; ++s) {
                const float ang = (static_cast<float>(s) / static_cast<float>(kSegs)) * 2.0f * kPi;
                const Vec3 p = origin + (uVecs[a] * std::cos(ang) + vVecs[a] * std::sin(ang)) * ringR;
                float px = 0.0f, py = 0.0f;
                const bool ok = ProjectWorldToScreen(p, vp, fbW, fbH, px, py);
                if (ok && prevOk) {
                    PushThickLine(outVertices, prevPx, prevPy, px, py, hi ? 4.0f : 2.5f, col);
                }
                prevPx = px;
                prevPy = py;
                prevOk = ok;
            }
        }
    }

    for (const auto& st : styles) {
        float ax0 = 0.0f, ay0 = 0.0f, tx = 0.0f, ty = 0.0f, wl = 1.0f;
        if (!ComputeAxisHandleScreenPoint(origin, st.axis, camera, fbW, fbH, ax0, ay0, tx, ty, wl)) {
            continue;
        }
        const bool hi = (activeAxis_ == st.axis || hoveredAxis_ == st.axis);
        const Rgba col = hi ? st.hiColor : st.baseColor;
        const float thick = hi ? 5.5f : 3.5f;

        // Dark outline backing for high contrast against bright sunset/marble
        PushThickLine(outVertices, ax0, ay0, tx, ty, thick + 2.5f, {0.02f, 0.03f, 0.05f, 0.72f});
        PushThickLine(outVertices, ax0, ay0, tx, ty, thick, col);

        const float dx = tx - ax0;
        const float dy = ty - ay0;
        const float sLen = std::sqrt(dx * dx + dy * dy);
        if (sLen > 4.0f) {
            const float ux = dx / sLen;
            const float uy = dy / sLen;
            const float px = -uy;
            const float py = ux;

            if (mode_ == GizmoMode::Scale) {
                PushFilledSquare(outVertices, tx, ty, hi ? 7.5f : 5.5f, col);
            } else {
                // Crisp arrowhead tip
                const float headLen = hi ? 15.0f : 12.0f;
                const float headHalfW = hi ? 7.0f : 5.5f;
                const float bx = tx - ux * headLen;
                const float by = ty - uy * headLen;
                PushTriangle(outVertices, tx + ux * 4.0f, ty + uy * 4.0f,
                             bx + px * headHalfW, by + py * headHalfW,
                             bx - px * headHalfW, by - py * headHalfW, col);
            }
        }
    }

    // Center white pivot cube
    PushFilledSquare(outVertices, ox, oy, 5.5f, {0.03f, 0.04f, 0.06f, 0.85f});
    PushFilledSquare(outVertices, ox, oy, 3.8f, {0.96f, 0.98f, 1.0f, 0.98f});
}

}  // namespace engine::editor
