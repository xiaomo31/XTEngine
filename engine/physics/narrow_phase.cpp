#include "engine/physics/narrow_phase.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace engine::physics {

namespace {

inline float GetAxisComp(const Vec3& v, int i) noexcept {
    return (i == 0) ? v.x : ((i == 1) ? v.y : v.z);
}

inline void SetAxisComp(Vec3& v, int i, float val) noexcept {
    if (i == 0) v.x = val;
    else if (i == 1) v.y = val;
    else v.z = val;
}

inline Vec3 WorldToLocalBox(const WorldShape& box, const Vec3& p) noexcept {
    const Vec3 d = p - box.center;
    return {
        Dot(d, box.rotMat.Column(0)),
        Dot(d, box.rotMat.Column(1)),
        Dot(d, box.rotMat.Column(2)),
    };
}

inline Vec3 LocalToWorldBox(const WorldShape& box, const Vec3& lp) noexcept {
    return box.center + box.rotMat.MultiplyVec(lp);
}

inline Vec3 ClosestPointOnObb(const WorldShape& box, const Vec3& p) noexcept {
    const Vec3 lp = WorldToLocalBox(box, p);
    const Vec3 clamped{
        std::clamp(lp.x, -box.halfExtents.x, box.halfExtents.x),
        std::clamp(lp.y, -box.halfExtents.y, box.halfExtents.y),
        std::clamp(lp.z, -box.halfExtents.z, box.halfExtents.z),
    };
    return LocalToWorldBox(box, clamped);
}

inline void GetCapsuleSegment(const WorldShape& cap, Vec3& outA, Vec3& outB) noexcept {
    const Vec3 axis = cap.rotMat.Column(1);
    outA = cap.center - axis * cap.halfHeight;
    outB = cap.center + axis * cap.halfHeight;
}

inline Vec3 ClosestPointOnSegment(const Vec3& p, const Vec3& a, const Vec3& b) noexcept {
    const Vec3 ab = b - a;
    const float lenSq = LengthSq(ab);
    if (lenSq < 1e-10f) return a;
    const float t = std::clamp(Dot(p - a, ab) / lenSq, 0.0f, 1.0f);
    return a + ab * t;
}

bool CollideSphereSphere(const WorldShape& a, const WorldShape& b, ContactManifold& out) noexcept {
    const Vec3 d = b.center - a.center;
    const float distSq = LengthSq(d);
    const float sumR = a.radius + b.radius;
    if (distSq >= sumR * sumR) return false;

    const float dist = std::sqrt(distSq);
    const Vec3 n = (dist > 1e-6f) ? (d / dist) : Vec3{0.0f, 1.0f, 0.0f};
    const float pen = sumR - dist;
    const Vec3 pt = a.center + n * (a.radius - 0.5f * pen);
    out.Add(pt, n, pen);
    return out.count > 0u;
}

bool CollideSphereBox(const WorldShape& sph, const WorldShape& box, ContactManifold& out) noexcept {
    const Vec3 lp = WorldToLocalBox(box, sph.center);
    const Vec3 clamped{
        std::clamp(lp.x, -box.halfExtents.x, box.halfExtents.x),
        std::clamp(lp.y, -box.halfExtents.y, box.halfExtents.y),
        std::clamp(lp.z, -box.halfExtents.z, box.halfExtents.z),
    };
    const Vec3 delta = clamped - lp;  // from sphere center toward box
    const float distSq = LengthSq(delta);
    if (distSq >= sph.radius * sph.radius) return false;

    if (distSq > 1e-10f) {
        const float dist = std::sqrt(distSq);
        const Vec3 localN = delta / dist;  // points from sphere -> box
        const Vec3 worldN = box.rotMat.MultiplyVec(localN);
        const Vec3 worldClosest = LocalToWorldBox(box, clamped);
        out.Add(worldClosest, worldN, sph.radius - dist);
    } else {
        // Sphere center is inside box: push out along shallowest box face
        const float dx = box.halfExtents.x - std::fabs(lp.x);
        const float dy = box.halfExtents.y - std::fabs(lp.y);
        const float dz = box.halfExtents.z - std::fabs(lp.z);
        Vec3 localN{0.0f, -1.0f, 0.0f};
        float faceDist = dy;
        if (dx <= dy && dx <= dz) {
            faceDist = dx;
            localN = {(lp.x >= 0.0f) ? -1.0f : 1.0f, 0.0f, 0.0f};
        } else if (dy <= dz) {
            faceDist = dy;
            localN = {0.0f, (lp.y >= 0.0f) ? -1.0f : 1.0f, 0.0f};
        } else {
            faceDist = dz;
            localN = {0.0f, 0.0f, (lp.z >= 0.0f) ? -1.0f : 1.0f};
        }
        const Vec3 worldN = box.rotMat.MultiplyVec(localN);
        out.Add(sph.center + worldN * faceDist, worldN, sph.radius + faceDist);
    }
    return out.count > 0u;
}

bool CollideSphereCapsule(const WorldShape& sph, const WorldShape& cap,
                          ContactManifold& out) noexcept {
    Vec3 ca, cb;
    GetCapsuleSegment(cap, ca, cb);
    const Vec3 closest = ClosestPointOnSegment(sph.center, ca, cb);
    const Vec3 d = closest - sph.center;
    const float distSq = LengthSq(d);
    const float sumR = sph.radius + cap.radius;
    if (distSq >= sumR * sumR) return false;

    const float dist = std::sqrt(distSq);
    const Vec3 n = (dist > 1e-6f) ? (d / dist) : Vec3{0.0f, 1.0f, 0.0f};
    const float pen = sumR - dist;
    out.Add(sph.center + n * (sph.radius - 0.5f * pen), n, pen);
    return out.count > 0u;
}

bool CollideCapsuleCapsule(const WorldShape& a, const WorldShape& b, ContactManifold& out) noexcept {
    Vec3 a0, a1, b0, b1;
    GetCapsuleSegment(a, a0, a1);
    GetCapsuleSegment(b, b0, b1);
    Vec3 cA, cB;
    ClosestPointsOnSegments(a0, a1, b0, b1, cA, cB);

    const Vec3 d = cB - cA;
    const float distSq = LengthSq(d);
    const float sumR = a.radius + b.radius;
    if (distSq >= sumR * sumR) return false;

    const float dist = std::sqrt(distSq);
    const Vec3 n = (dist > 1e-6f) ? (d / dist) : Vec3{0.0f, 1.0f, 0.0f};
    const float pen = sumR - dist;
    out.Add(cA + n * (a.radius - 0.5f * pen), n, pen);
    return out.count > 0u;
}

bool CollideCapsuleBox(const WorldShape& cap, const WorldShape& box, ContactManifold& out) noexcept {
    Vec3 segA, segB;
    GetCapsuleSegment(cap, segA, segB);

    // Sample candidate points along segment & refine closest point to OBB via ternary search
    float bestT = 0.5f;
    float bestDistSq = std::numeric_limits<float>::max();
    constexpr int kSamples = 5;
    for (int i = 0; i <= kSamples; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSamples);
        const Vec3 p = Lerp(segA, segB, t);
        const Vec3 q = ClosestPointOnObb(box, p);
        const float d2 = LengthSq(q - p);
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            bestT = t;
        }
    }
    float lo = std::max(0.0f, bestT - 1.0f / static_cast<float>(kSamples));
    float hi = std::min(1.0f, bestT + 1.0f / static_cast<float>(kSamples));
    for (int iter = 0; iter < 8; ++iter) {
        const float m1 = lo + (hi - lo) * 0.3333333f;
        const float m2 = hi - (hi - lo) * 0.3333333f;
        const Vec3 p1 = Lerp(segA, segB, m1);
        const Vec3 p2 = Lerp(segA, segB, m2);
        const float d1 = LengthSq(ClosestPointOnObb(box, p1) - p1);
        const float d2 = LengthSq(ClosestPointOnObb(box, p2) - p2);
        if (d1 < d2) hi = m2;
        else lo = m1;
    }

    const Vec3 pClosest = Lerp(segA, segB, 0.5f * (lo + hi));
    WorldShape proxySphere{};
    proxySphere.type = ecs::ColliderShape::Sphere;
    proxySphere.center = pClosest;
    proxySphere.radius = cap.radius;
    return CollideSphereBox(proxySphere, box, out);
}

// Clips polygon against half-space Dot(n, p) <= d using Sutherland-Hodgman
int ClipPolygonAgainstPlane(const Vec3* inVerts, int inCount, const Vec3& planeN, float planeD,
                            Vec3* outVerts) noexcept {
    if (inCount <= 0) return 0;
    int outCount = 0;
    Vec3 prev = inVerts[inCount - 1];
    float prevDist = Dot(planeN, prev) - planeD;

    for (int i = 0; i < inCount; ++i) {
        const Vec3 curr = inVerts[i];
        const float currDist = Dot(planeN, curr) - planeD;
        const bool prevIn = (prevDist <= 1e-5f);
        const bool currIn = (currDist <= 1e-5f);

        if (prevIn != currIn) {
            const float denom = prevDist - currDist;
            const float t = (std::fabs(denom) > 1e-8f) ? (prevDist / denom) : 0.0f;
            if (outCount < 8) {
                outVerts[outCount++] = Lerp(prev, curr, std::clamp(t, 0.0f, 1.0f));
            }
        }
        if (currIn && outCount < 8) {
            outVerts[outCount++] = curr;
        }
        prev = curr;
        prevDist = currDist;
    }
    return outCount;
}

void BuildBoxFaceQuad(const WorldShape& box, int faceAxis, float sign, Vec3 outQuad[4]) noexcept {
    const int uAxis = (faceAxis + 1) % 3;
    const int vAxis = (faceAxis + 2) % 3;
    const Vec3 n = box.rotMat.Column(faceAxis) * (sign * GetAxisComp(box.halfExtents, faceAxis));
    const Vec3 u = box.rotMat.Column(uAxis) * GetAxisComp(box.halfExtents, uAxis);
    const Vec3 v = box.rotMat.Column(vAxis) * GetAxisComp(box.halfExtents, vAxis);
    const Vec3 fc = box.center + n;
    outQuad[0] = fc - u - v;
    outQuad[1] = fc + u - v;
    outQuad[2] = fc + u + v;
    outQuad[3] = fc - u + v;
}

Vec3 GetSupportEdgeVertex(const WorldShape& box, const Vec3& dir, int edgeAxis, float signEnd) noexcept {
    Vec3 lp{};
    for (int i = 0; i < 3; ++i) {
        if (i == edgeAxis) {
            SetAxisComp(lp, i, signEnd * GetAxisComp(box.halfExtents, i));
        } else {
            const float proj = Dot(dir, box.rotMat.Column(i));
            SetAxisComp(lp, i, (proj >= 0.0f ? 1.0f : -1.0f) * GetAxisComp(box.halfExtents, i));
        }
    }
    return LocalToWorldBox(box, lp);
}

bool CollideBoxBox(const WorldShape& a, const WorldShape& b, ContactManifold& out) noexcept {
    const Vec3 d = b.center - a.center;

    // Rotation matrix R[i][j] = Dot(Ai, Bj) and absR with epsilon for parallel edges
    float R[3][3]{};
    float absR[3][3]{};
    for (int i = 0; i < 3; ++i) {
        const Vec3 ai = a.rotMat.Column(i);
        for (int j = 0; j < 3; ++j) {
            R[i][j] = Dot(ai, b.rotMat.Column(j));
            absR[i][j] = std::fabs(R[i][j]) + 1e-5f;
        }
    }

    const float ea[3] = {a.halfExtents.x, a.halfExtents.y, a.halfExtents.z};
    const float eb[3] = {b.halfExtents.x, b.halfExtents.y, b.halfExtents.z};
    const float tA[3] = {Dot(d, a.rotMat.Column(0)), Dot(d, a.rotMat.Column(1)),
                         Dot(d, a.rotMat.Column(2))};

    float minPen = std::numeric_limits<float>::max();
    int bestAxis = -1;  // 0..2: A faces, 3..5: B faces, 6..14: Ai x Bj edges
    Vec3 bestNormal{0.0f, 1.0f, 0.0f};

    // 1. Face axes of A (0..2)
    for (int i = 0; i < 3; ++i) {
        const float rA = ea[i];
        const float rB = eb[0] * absR[i][0] + eb[1] * absR[i][1] + eb[2] * absR[i][2];
        const float pen = (rA + rB) - std::fabs(tA[i]);
        if (pen <= 0.0f) return false;
        if (pen < minPen) {
            minPen = pen;
            bestAxis = i;
            bestNormal = (tA[i] >= 0.0f) ? a.rotMat.Column(i) : -a.rotMat.Column(i);
        }
    }

    // 2. Face axes of B (3..5)
    for (int j = 0; j < 3; ++j) {
        const float tB = Dot(d, b.rotMat.Column(j));
        const float rA = ea[0] * absR[0][j] + ea[1] * absR[1][j] + ea[2] * absR[2][j];
        const float rB = eb[j];
        const float pen = (rA + rB) - std::fabs(tB);
        if (pen <= 0.0f) return false;
        if (pen < minPen * 0.995f) {
            minPen = pen;
            bestAxis = 3 + j;
            bestNormal = (tB >= 0.0f) ? b.rotMat.Column(j) : -b.rotMat.Column(j);
        }
    }

    // 3. Edge-Edge cross axes Ai x Bj (6..14), biased slightly to prefer face contacts for stacking
    const float faceMinPen = minPen;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const Vec3 crossAxis = Cross(a.rotMat.Column(i), b.rotMat.Column(j));
            const float lenSq = LengthSq(crossAxis);
            if (lenSq < 1e-6f) continue;
            const float invLen = 1.0f / std::sqrt(lenSq);
            const Vec3 axis = crossAxis * invLen;

            const float projD = Dot(d, axis);
            const float rA = ea[0] * std::fabs(Dot(a.rotMat.Column(0), axis)) +
                             ea[1] * std::fabs(Dot(a.rotMat.Column(1), axis)) +
                             ea[2] * std::fabs(Dot(a.rotMat.Column(2), axis));
            const float rB = eb[0] * std::fabs(Dot(b.rotMat.Column(0), axis)) +
                             eb[1] * std::fabs(Dot(b.rotMat.Column(1), axis)) +
                             eb[2] * std::fabs(Dot(b.rotMat.Column(2), axis));
            const float pen = (rA + rB) - std::fabs(projD);
            if (pen <= 0.0f) return false;
            if (pen < faceMinPen * 0.92f - 0.002f && pen < minPen) {
                minPen = pen;
                bestAxis = 6 + i * 3 + j;
                bestNormal = (projD >= 0.0f) ? axis : -axis;
            }
        }
    }

    if (bestAxis < 0) return false;

    // Edge-edge contact
    if (bestAxis >= 6) {
        const int edgeA = (bestAxis - 6) / 3;
        const int edgeB = (bestAxis - 6) % 3;
        const Vec3 a0 = GetSupportEdgeVertex(a, bestNormal, edgeA, -1.0f);
        const Vec3 a1 = GetSupportEdgeVertex(a, bestNormal, edgeA, 1.0f);
        const Vec3 b0 = GetSupportEdgeVertex(b, -bestNormal, edgeB, -1.0f);
        const Vec3 b1 = GetSupportEdgeVertex(b, -bestNormal, edgeB, 1.0f);
        Vec3 cA, cB;
        ClosestPointsOnSegments(a0, a1, b0, b1, cA, cB);
        out.Add((cA + cB) * 0.5f, bestNormal, minPen);
        return out.count > 0u;
    }

    // Face-face contact with Sutherland-Hodgman 4-point clipping
    const bool refIsA = (bestAxis < 3);
    const WorldShape& refBox = refIsA ? a : b;
    const WorldShape& incBox = refIsA ? b : a;
    const int refAxisIdx = refIsA ? bestAxis : (bestAxis - 3);
    // refNormal points outward from refBox toward incBox
    const Vec3 refNormal = refIsA ? bestNormal : -bestNormal;
    const float refSign = (Dot(refNormal, refBox.rotMat.Column(refAxisIdx)) >= 0.0f) ? 1.0f : -1.0f;

    // Pick the incident face most anti-parallel to refNormal
    int incAxisIdx = 0;
    float incSign = 1.0f;
    float minDot = std::numeric_limits<float>::max();
    for (int k = 0; k < 3; ++k) {
        const float dp = Dot(incBox.rotMat.Column(k), refNormal);
        if (dp < minDot) {
            minDot = dp;
            incAxisIdx = k;
            incSign = 1.0f;
        }
        if (-dp < minDot) {
            minDot = -dp;
            incAxisIdx = k;
            incSign = -1.0f;
        }
    }

    Vec3 polyA[8]{};
    Vec3 polyB[8]{};
    BuildBoxFaceQuad(incBox, incAxisIdx, incSign, polyA);
    int polyCount = 4;

    const int uAxis = (refAxisIdx + 1) % 3;
    const int vAxis = (refAxisIdx + 2) % 3;
    const Vec3 refU = refBox.rotMat.Column(uAxis);
    const Vec3 refV = refBox.rotMat.Column(vAxis);
    const float extU = GetAxisComp(refBox.halfExtents, uAxis);
    const float extV = GetAxisComp(refBox.halfExtents, vAxis);
    const Vec3 refFaceCenter =
        refBox.center +
        refBox.rotMat.Column(refAxisIdx) * (refSign * GetAxisComp(refBox.halfExtents, refAxisIdx));

    // Clip against the 4 side planes of the reference face
    polyCount =
        ClipPolygonAgainstPlane(polyA, polyCount, refU, Dot(refU, refFaceCenter) + extU, polyB);
    polyCount =
        ClipPolygonAgainstPlane(polyB, polyCount, -refU, Dot(-refU, refFaceCenter) + extU, polyA);
    polyCount =
        ClipPolygonAgainstPlane(polyA, polyCount, refV, Dot(refV, refFaceCenter) + extV, polyB);
    polyCount =
        ClipPolygonAgainstPlane(polyB, polyCount, -refV, Dot(-refV, refFaceCenter) + extV, polyA);

    const float refPlaneD = Dot(refNormal, refFaceCenter);
    struct Cand {
        Vec3 pt;
        float depth;
    };
    Cand cands[8]{};
    int candCount = 0;
    for (int i = 0; i < polyCount; ++i) {
        const float depth = refPlaneD - Dot(refNormal, polyA[i]);
        if (depth > 0.0f) {
            cands[candCount++] = {polyA[i] + refNormal * (0.5f * depth), depth};
        }
    }

    if (candCount == 0) {
        // Fallback single contact at reference face center projected
        out.Add(refFaceCenter, bestNormal, minPen);
        return out.count > 0u;
    }

    // If > 4 candidates, select 4 well-spread points (deepest + farthest + largest triangle + 4th)
    if (candCount <= 4) {
        for (int i = 0; i < candCount; ++i) {
            out.Add(cands[i].pt, bestNormal, cands[i].depth);
        }
    } else {
        int idx0 = 0;
        for (int i = 1; i < candCount; ++i) {
            if (cands[i].depth > cands[idx0].depth) idx0 = i;
        }
        int idx1 = 0;
        float maxD1 = -1.0f;
        for (int i = 0; i < candCount; ++i) {
            const float distSq = LengthSq(cands[i].pt - cands[idx0].pt);
            if (distSq > maxD1) {
                maxD1 = distSq;
                idx1 = i;
            }
        }
        int idx2 = 0;
        float maxArea = -1.0f;
        const Vec3 e01 = cands[idx1].pt - cands[idx0].pt;
        for (int i = 0; i < candCount; ++i) {
            const float a2 = LengthSq(Cross(e01, cands[i].pt - cands[idx0].pt));
            if (a2 > maxArea) {
                maxArea = a2;
                idx2 = i;
            }
        }
        int idx3 = 0;
        float maxScore = -1.0f;
        for (int i = 0; i < candCount; ++i) {
            if (i == idx0 || i == idx1 || i == idx2) continue;
            const float s = LengthSq(cands[i].pt - cands[idx0].pt) +
                            LengthSq(cands[i].pt - cands[idx1].pt) +
                            LengthSq(cands[i].pt - cands[idx2].pt);
            if (s > maxScore) {
                maxScore = s;
                idx3 = i;
            }
        }
        const int chosen[4] = {idx0, idx1, idx2, idx3};
        for (int c = 0; c < 4; ++c) {
            out.Add(cands[chosen[c]].pt, bestNormal, cands[chosen[c]].depth);
        }
    }
    return out.count > 0u;
}

bool CollideShapeWithStaticMesh(const WorldShape& a, const WorldShape& mesh,
                                ContactManifold& out) noexcept {
    if (!mesh.triangles || mesh.triangles->empty()) return false;
    const Aabb aBox = ComputeWorldAabb(a);

    for (const auto& tri : *mesh.triangles) {
        const Aabb triBox{MinVec(MinVec(tri.a, tri.b), tri.c), MaxVec(MaxVec(tri.a, tri.b), tri.c)};
        if (!aBox.Overlaps(triBox)) continue;

        if (a.type == ecs::ColliderShape::Sphere) {
            const Vec3 q = ClosestPointOnTriangle(a.center, tri.a, tri.b, tri.c);
            const Vec3 d = q - a.center;  // A -> B
            const float d2 = LengthSq(d);
            if (d2 < a.radius * a.radius) {
                const float dist = std::sqrt(d2);
                const Vec3 n = (dist > 1e-6f) ? (d / dist) : -tri.normal;
                out.Add(q, n, a.radius - dist);
            }
        } else if (a.type == ecs::ColliderShape::Capsule) {
            Vec3 c0, c1;
            GetCapsuleSegment(a, c0, c1);
            // Sample segment points + triangle centroid projection
            float bestD2 = a.radius * a.radius;
            Vec3 bestP{};
            Vec3 bestQ{};
            bool hit = false;
            constexpr int kSteps = 4;
            for (int i = 0; i <= kSteps; ++i) {
                const Vec3 p = Lerp(c0, c1, static_cast<float>(i) / static_cast<float>(kSteps));
                const Vec3 q = ClosestPointOnTriangle(p, tri.a, tri.b, tri.c);
                const float d2 = LengthSq(q - p);
                if (d2 < bestD2) {
                    bestD2 = d2;
                    bestP = p;
                    bestQ = q;
                    hit = true;
                }
            }
            if (hit) {
                const float dist = std::sqrt(bestD2);
                const Vec3 n = (dist > 1e-6f) ? ((bestQ - bestP) / dist) : -tri.normal;
                out.Add(bestQ, n, a.radius - dist);
            }
        } else if (a.type == ecs::ColliderShape::Box) {
            // Test box corners + center against triangle plane (good for static ramp/floor meshes)
            const Vec3 triN = tri.normal;
            const float planeD = Dot(triN, tri.a);
            for (int corner = 0; corner < 8; ++corner) {
                const Vec3 lp{
                    ((corner & 1) ? 1.0f : -1.0f) * a.halfExtents.x,
                    ((corner & 2) ? 1.0f : -1.0f) * a.halfExtents.y,
                    ((corner & 4) ? 1.0f : -1.0f) * a.halfExtents.z,
                };
                const Vec3 wp = LocalToWorldBox(a, lp);
                const float signedDist = Dot(triN, wp) - planeD;
                if (signedDist < 0.0f && signedDist > -0.5f) {
                    const Vec3 proj = wp - triN * signedDist;
                    const Vec3 closest = ClosestPointOnTriangle(proj, tri.a, tri.b, tri.c);
                    if (LengthSq(closest - proj) < 1e-4f) {
                        // Normal from Box A -> Mesh B is -triN
                        out.Add(closest, -triN, -signedDist);
                    }
                }
            }
        }
    }
    return out.count > 0u;
}

void CollideShapeWithTerrainTriangle(const WorldShape& a, const Triangle& tri,
                                     ContactManifold& out) noexcept {
    if (a.type == ecs::ColliderShape::Sphere) {
        const Vec3 q = ClosestPointOnTriangle(a.center, tri.a, tri.b, tri.c);
        const Vec3 d = q - a.center;  // A -> B
        const float d2 = LengthSq(d);
        if (d2 < a.radius * a.radius) {
            const float dist = std::sqrt(d2);
            const float side = Dot(a.center - q, tri.normal);
            if (side < 0.0f) {
                out.Add(q, -tri.normal, a.radius + dist);
            } else {
                // Eliminate phantom internal-edge snags on continuous HeightField meshes:
                // prefer true face normal when edge vector tilts steeper than the triangle face.
                const Vec3 rawN = (dist > 1e-6f) ? (d / dist) : -tri.normal;
                if (tri.normal.y > (-rawN.y) + 0.02f) {
                    const float facePen = a.radius - side;
                    if (facePen > 0.0f) out.Add(q, -tri.normal, facePen);
                } else {
                    out.Add(q, rawN, a.radius - dist);
                }
            }
        }
    } else if (a.type == ecs::ColliderShape::Capsule) {
        Vec3 c0, c1;
        GetCapsuleSegment(a, c0, c1);
        float bestPen = 0.0f;
        Vec3 bestQ{};
        Vec3 bestN{};
        constexpr int kSteps = 4;
        for (int i = 0; i <= kSteps; ++i) {
            const Vec3 p = Lerp(c0, c1, static_cast<float>(i) / static_cast<float>(kSteps));
            const Vec3 q = ClosestPointOnTriangle(p, tri.a, tri.b, tri.c);
            const Vec3 d = q - p;
            const float d2 = LengthSq(d);
            if (d2 < a.radius * a.radius) {
                const float dist = std::sqrt(d2);
                const float side = Dot(p - q, tri.normal);
                float pen = 0.0f;
                Vec3 n = -tri.normal;
                if (side < 0.0f) {
                    pen = a.radius + dist;
                    n = -tri.normal;
                } else {
                    const Vec3 rawN = (dist > 1e-6f) ? (d / dist) : -tri.normal;
                    // Eliminate phantom internal-edge snags on HeightField triangle seams:
                    // if the edge contact normal is artificially steeper than the face normal,
                    // resolve along the true upward triangle face normal instead.
                    if (tri.normal.y > (-rawN.y) + 0.02f) {
                        pen = a.radius - side;
                        n = -tri.normal;
                    } else {
                        pen = a.radius - dist;
                        n = rawN;
                    }
                }
                if (pen > bestPen) {
                    bestPen = pen;
                    bestQ = q;
                    bestN = n;
                }
            }
        }
        if (bestPen > 0.0f) {
            out.Add(bestQ, bestN, bestPen);
        }
    } else if (a.type == ecs::ColliderShape::Box) {
        const Vec3 triN = tri.normal;
        const float planeD = Dot(triN, tri.a);
        const Vec3 hx = a.halfExtents;
        const Vec3 testPts[13] = {
            {-hx.x, -hx.y, -hx.z}, {hx.x, -hx.y, -hx.z}, {-hx.x, hx.y, -hx.z},
            {hx.x, hx.y, -hx.z},   {-hx.x, -hx.y, hx.z}, {hx.x, -hx.y, hx.z},
            {-hx.x, hx.y, hx.z},   {hx.x, hx.y, hx.z},   {0.0f, -hx.y, -hx.z},
            {0.0f, -hx.y, hx.z},   {-hx.x, -hx.y, 0.0f}, {hx.x, -hx.y, 0.0f},
            {0.0f, -hx.y, 0.0f},
        };
        for (const Vec3& lp : testPts) {
            const Vec3 wp = LocalToWorldBox(a, lp);
            const float signedDist = Dot(triN, wp) - planeD;
            if (signedDist < 0.0f && signedDist > -0.85f) {
                const Vec3 proj = wp - triN * signedDist;
                const Vec3 closest = ClosestPointOnTriangle(proj, tri.a, tri.b, tri.c);
                if (LengthSq(closest - proj) < 1e-4f) {
                    out.Add(closest, -triN, -signedDist);
                }
            }
        }
    }
}

bool CollideShapeWithHeightField(const WorldShape& a, const WorldShape& hfShape,
                                 ContactManifold& out) noexcept {
    if (!hfShape.heightField || !hfShape.heightField->IsValid()) return false;
    const auto& hf = *hfShape.heightField;
    const Aabb aBox = ComputeWorldAabb(a);
    const Aabb hfBox{{hf.GetMinX(), hf.minY - 0.5f, hf.GetMinZ()},
                     {hf.GetMaxX(), hf.maxY + 0.5f, hf.GetMaxZ()}};
    if (!aBox.Overlaps(hfBox)) return false;

    const float step = hf.GetCellSize();
    const float invStep = 1.0f / std::max(step, 1e-5f);
    const int32_t maxCell = static_cast<int32_t>(hf.resolution) - 2;
    const int32_t ix0 = std::clamp(
        static_cast<int32_t>(std::floor((aBox.min.x - hf.GetMinX()) * invStep)), 0, maxCell);
    const int32_t ix1 = std::clamp(
        static_cast<int32_t>(std::floor((aBox.max.x - hf.GetMinX()) * invStep)), 0, maxCell);
    const int32_t iz0 = std::clamp(
        static_cast<int32_t>(std::floor((aBox.min.z - hf.GetMinZ()) * invStep)), 0, maxCell);
    const int32_t iz1 = std::clamp(
        static_cast<int32_t>(std::floor((aBox.max.z - hf.GetMinZ()) * invStep)), 0, maxCell);

    for (int32_t iz = iz0; iz <= iz1; ++iz) {
        for (int32_t ix = ix0; ix <= ix1; ++ix) {
            Vec3 v0[3]{}, v1[3]{};
            Vec3 n0{}, n1{};
            hf.GetCellTriangleVerts(static_cast<uint32_t>(ix), static_cast<uint32_t>(iz), v0, n0,
                                    v1, n1);
            const Triangle t0{v0[0], v0[1], v0[2], n0};
            const Aabb b0{MinVec(MinVec(t0.a, t0.b), t0.c), MaxVec(MaxVec(t0.a, t0.b), t0.c)};
            if (aBox.Overlaps(b0)) {
                CollideShapeWithTerrainTriangle(a, t0, out);
            }
            const Triangle t1{v1[0], v1[1], v1[2], n1};
            const Aabb b1{MinVec(MinVec(t1.a, t1.b), t1.c), MaxVec(MaxVec(t1.a, t1.b), t1.c)};
            if (aBox.Overlaps(b1)) {
                CollideShapeWithTerrainTriangle(a, t1, out);
            }
        }
    }
    return out.count > 0u;
}

bool RayTriangleIntersect(const Vec3& origin, const Vec3& unitDir, const Triangle& tri,
                          float maxDist, float& outT, Vec3& outN) noexcept {
    const Vec3 e1 = tri.b - tri.a;
    const Vec3 e2 = tri.c - tri.a;
    const Vec3 h = Cross(unitDir, e2);
    const float det = Dot(e1, h);
    if (std::fabs(det) < 1e-7f) return false;
    const float invDet = 1.0f / det;
    const Vec3 sVec = origin - tri.a;
    const float u = invDet * Dot(sVec, h);
    if (u < 0.0f || u > 1.0f) return false;
    const Vec3 q = Cross(sVec, e1);
    const float v = invDet * Dot(unitDir, q);
    if (v < 0.0f || u + v > 1.0f) return false;
    const float t = invDet * Dot(e2, q);
    if (t >= 0.0f && t <= maxDist) {
        outT = t;
        outN = (Dot(tri.normal, unitDir) < 0.0f) ? tri.normal : -tri.normal;
        return true;
    }
    return false;
}

void FlipManifold(ContactManifold& m) noexcept {
    for (uint32_t i = 0u; i < m.count; ++i) {
        m.points[i].normal = -m.points[i].normal;
    }
}

}  // namespace

void ClosestPointsOnSegments(const Vec3& p1, const Vec3& q1, const Vec3& p2, const Vec3& q2,
                             Vec3& outC1, Vec3& outC2) noexcept {
    const Vec3 d1 = q1 - p1;
    const Vec3 d2 = q2 - p2;
    const Vec3 r = p1 - p2;
    const float a = Dot(d1, d1);
    const float e = Dot(d2, d2);
    const float f = Dot(d2, r);
    float s = 0.0f;
    float t = 0.0f;

    if (a <= 1e-10f && e <= 1e-10f) {
        outC1 = p1;
        outC2 = p2;
        return;
    }
    if (a <= 1e-10f) {
        t = std::clamp(f / e, 0.0f, 1.0f);
    } else {
        const float c = Dot(d1, r);
        if (e <= 1e-10f) {
            s = std::clamp(-c / a, 0.0f, 1.0f);
        } else {
            const float b = Dot(d1, d2);
            const float denom = a * e - b * b;
            s = (denom != 0.0f) ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f) {
                t = 0.0f;
                s = std::clamp(-c / a, 0.0f, 1.0f);
            } else if (t > 1.0f) {
                t = 1.0f;
                s = std::clamp((b - c) / a, 0.0f, 1.0f);
            }
        }
    }
    outC1 = p1 + d1 * s;
    outC2 = p2 + d2 * t;
}

Vec3 ClosestPointOnTriangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) noexcept {
    const Vec3 ab = b - a;
    const Vec3 ac = c - a;
    const Vec3 ap = p - a;
    const float d1 = Dot(ab, ap);
    const float d2 = Dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return a;

    const Vec3 bp = p - b;
    const float d3 = Dot(ab, bp);
    const float d4 = Dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return b;

    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        return a + ab * (d1 / (d1 - d3));
    }

    const Vec3 cp = p - c;
    const float d5 = Dot(ab, cp);
    const float d6 = Dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return c;

    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        return a + ac * (d2 / (d2 - d6));
    }

    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    }

    const float denom = 1.0f / (va + vb + vc);
    const float v = vb * denom;
    const float w = vc * denom;
    return a + ab * v + ac * w;
}

Aabb ComputeWorldAabb(const WorldShape& s) noexcept {
    switch (s.type) {
        case ecs::ColliderShape::Sphere: {
            const Vec3 r{s.radius, s.radius, s.radius};
            return {s.center - r, s.center + r};
        }
        case ecs::ColliderShape::Box: {
            const Vec3 ax = AbsVec(s.rotMat.Column(0)) * s.halfExtents.x;
            const Vec3 ay = AbsVec(s.rotMat.Column(1)) * s.halfExtents.y;
            const Vec3 az = AbsVec(s.rotMat.Column(2)) * s.halfExtents.z;
            const Vec3 ext = ax + ay + az;
            return {s.center - ext, s.center + ext};
        }
        case ecs::ColliderShape::Capsule: {
            Vec3 a, b;
            GetCapsuleSegment(s, a, b);
            const Vec3 r{s.radius, s.radius, s.radius};
            return {MinVec(a, b) - r, MaxVec(a, b) + r};
        }
        case ecs::ColliderShape::StaticMesh: {
            if (!s.triangles || s.triangles->empty()) {
                return {s.center, s.center};
            }
            Vec3 mn = (*s.triangles)[0].a;
            Vec3 mx = mn;
            for (const auto& t : *s.triangles) {
                mn = MinVec(mn, MinVec(MinVec(t.a, t.b), t.c));
                mx = MaxVec(mx, MaxVec(MaxVec(t.a, t.b), t.c));
            }
            return {mn, mx};
        }
        case ecs::ColliderShape::HeightField: {
            if (!s.heightField || !s.heightField->IsValid()) {
                return {s.center, s.center};
            }
            const auto& hf = *s.heightField;
            return {{hf.GetMinX(), hf.minY, hf.GetMinZ()},
                    {hf.GetMaxX(), hf.maxY, hf.GetMaxZ()}};
        }
    }
    return {s.center, s.center};
}

bool CollideShapes(const WorldShape& a, const WorldShape& b, ContactManifold& out) noexcept {
    out.count = 0u;
    if (a.type == ecs::ColliderShape::StaticMesh && b.type == ecs::ColliderShape::StaticMesh) {
        return false;
    }
    if ((a.type == ecs::ColliderShape::HeightField || a.type == ecs::ColliderShape::StaticMesh) &&
        (b.type == ecs::ColliderShape::HeightField || b.type == ecs::ColliderShape::StaticMesh)) {
        return false;
    }
    if (b.type == ecs::ColliderShape::HeightField) {
        return CollideShapeWithHeightField(a, b, out);
    }
    if (a.type == ecs::ColliderShape::HeightField) {
        const bool hit = CollideShapeWithHeightField(b, a, out);
        if (hit) FlipManifold(out);
        return hit;
    }
    if (b.type == ecs::ColliderShape::StaticMesh) {
        return CollideShapeWithStaticMesh(a, b, out);
    }
    if (a.type == ecs::ColliderShape::StaticMesh) {
        const bool hit = CollideShapeWithStaticMesh(b, a, out);
        if (hit) FlipManifold(out);
        return hit;
    }

    if (a.type == ecs::ColliderShape::Sphere && b.type == ecs::ColliderShape::Sphere) {
        return CollideSphereSphere(a, b, out);
    }
    if (a.type == ecs::ColliderShape::Sphere && b.type == ecs::ColliderShape::Box) {
        return CollideSphereBox(a, b, out);
    }
    if (a.type == ecs::ColliderShape::Box && b.type == ecs::ColliderShape::Sphere) {
        const bool hit = CollideSphereBox(b, a, out);
        if (hit) FlipManifold(out);
        return hit;
    }
    if (a.type == ecs::ColliderShape::Sphere && b.type == ecs::ColliderShape::Capsule) {
        return CollideSphereCapsule(a, b, out);
    }
    if (a.type == ecs::ColliderShape::Capsule && b.type == ecs::ColliderShape::Sphere) {
        const bool hit = CollideSphereCapsule(b, a, out);
        if (hit) FlipManifold(out);
        return hit;
    }
    if (a.type == ecs::ColliderShape::Capsule && b.type == ecs::ColliderShape::Capsule) {
        return CollideCapsuleCapsule(a, b, out);
    }
    if (a.type == ecs::ColliderShape::Capsule && b.type == ecs::ColliderShape::Box) {
        return CollideCapsuleBox(a, b, out);
    }
    if (a.type == ecs::ColliderShape::Box && b.type == ecs::ColliderShape::Capsule) {
        const bool hit = CollideCapsuleBox(b, a, out);
        if (hit) FlipManifold(out);
        return hit;
    }
    if (a.type == ecs::ColliderShape::Box && b.type == ecs::ColliderShape::Box) {
        return CollideBoxBox(a, b, out);
    }
    return false;
}

bool RaycastShape(const Vec3& origin, const Vec3& unitDir, float maxDist, const WorldShape& s,
                  float& outDist, Vec3& outNormal) noexcept {
    switch (s.type) {
        case ecs::ColliderShape::Sphere: {
            const Vec3 oc = origin - s.center;
            const float b = Dot(oc, unitDir);
            const float c = Dot(oc, oc) - s.radius * s.radius;
            const float disc = b * b - c;
            if (disc < 0.0f) return false;
            const float sqrtD = std::sqrt(disc);
            float t = -b - sqrtD;
            if (t < 0.0f) t = -b + sqrtD;
            if (t < 0.0f || t > maxDist) return false;
            outDist = t;
            outNormal = Normalize((origin + unitDir * t) - s.center);
            return true;
        }
        case ecs::ColliderShape::Box: {
            const Vec3 lo = WorldToLocalBox(s, origin);
            const Vec3 ld{
                Dot(unitDir, s.rotMat.Column(0)),
                Dot(unitDir, s.rotMat.Column(1)),
                Dot(unitDir, s.rotMat.Column(2)),
            };
            float tMin = 0.0f;
            float tMax = maxDist;
            int hitAxis = -1;
            float hitSign = 1.0f;
            const float oArr[3] = {lo.x, lo.y, lo.z};
            const float dArr[3] = {ld.x, ld.y, ld.z};
            const float hArr[3] = {s.halfExtents.x, s.halfExtents.y, s.halfExtents.z};
            for (int i = 0; i < 3; ++i) {
                if (std::fabs(dArr[i]) < 1e-8f) {
                    if (oArr[i] < -hArr[i] || oArr[i] > hArr[i]) return false;
                } else {
                    const float invD = 1.0f / dArr[i];
                    float t1 = (-hArr[i] - oArr[i]) * invD;
                    float t2 = (hArr[i] - oArr[i]) * invD;
                    float sign = -1.0f;
                    if (t1 > t2) {
                        std::swap(t1, t2);
                        sign = 1.0f;
                    }
                    if (t1 > tMin) {
                        tMin = t1;
                        hitAxis = i;
                        hitSign = sign;
                    }
                    tMax = std::min(tMax, t2);
                    if (tMin > tMax) return false;
                }
            }
            if (tMin < 0.0f || tMin > maxDist) return false;
            outDist = tMin;
            if (hitAxis >= 0) {
                outNormal = s.rotMat.Column(hitAxis) * hitSign;
            } else {
                outNormal = -unitDir;
            }
            return true;
        }
        case ecs::ColliderShape::Capsule: {
            // Ray vs capsule in capsule local space (aligned with local Y axis)
            const Vec3 lo = WorldToLocalBox(s, origin);
            const Vec3 ld{
                Dot(unitDir, s.rotMat.Column(0)),
                Dot(unitDir, s.rotMat.Column(1)),
                Dot(unitDir, s.rotMat.Column(2)),
            };
            float bestT = maxDist + 1.0f;
            Vec3 bestLocalN{0.0f, 1.0f, 0.0f};

            // 1. Infinite cylinder x^2 + z^2 = r^2 clipped to |y| <= halfHeight
            const float a = ld.x * ld.x + ld.z * ld.z;
            const float b = 2.0f * (lo.x * ld.x + lo.z * ld.z);
            const float c = lo.x * lo.x + lo.z * lo.z - s.radius * s.radius;
            if (a > 1e-8f) {
                const float disc = b * b - 4.0f * a * c;
                if (disc >= 0.0f) {
                    const float t = (-b - std::sqrt(disc)) / (2.0f * a);
                    if (t >= 0.0f && t < bestT) {
                        const Vec3 hp = lo + ld * t;
                        if (hp.y >= -s.halfHeight && hp.y <= s.halfHeight) {
                            bestT = t;
                            bestLocalN = Normalize({hp.x, 0.0f, hp.z});
                        }
                    }
                }
            }
            // 2. Top & bottom hemisphere caps
            const float capsY[2] = {-s.halfHeight, s.halfHeight};
            for (float cy : capsY) {
                const Vec3 oc = lo - Vec3{0.0f, cy, 0.0f};
                const float hb = Dot(oc, ld);
                const float hc = Dot(oc, oc) - s.radius * s.radius;
                const float disc = hb * hb - hc;
                if (disc >= 0.0f) {
                    const float t = -hb - std::sqrt(disc);
                    if (t >= 0.0f && t < bestT) {
                        bestT = t;
                        bestLocalN = Normalize((lo + ld * t) - Vec3{0.0f, cy, 0.0f});
                    }
                }
            }
            if (bestT > maxDist) return false;
            outDist = bestT;
            outNormal = s.rotMat.MultiplyVec(bestLocalN);
            return true;
        }
        case ecs::ColliderShape::StaticMesh: {
            if (!s.triangles) return false;
            float bestT = maxDist + 1.0f;
            Vec3 bestN{0.0f, 1.0f, 0.0f};
            for (const auto& tri : *s.triangles) {
                // Moller-Trumbore ray-triangle intersection
                const Vec3 e1 = tri.b - tri.a;
                const Vec3 e2 = tri.c - tri.a;
                const Vec3 h = Cross(unitDir, e2);
                const float det = Dot(e1, h);
                if (std::fabs(det) < 1e-7f) continue;
                const float invDet = 1.0f / det;
                const Vec3 sVec = origin - tri.a;
                const float u = invDet * Dot(sVec, h);
                if (u < 0.0f || u > 1.0f) continue;
                const Vec3 q = Cross(sVec, e1);
                const float v = invDet * Dot(unitDir, q);
                if (v < 0.0f || u + v > 1.0f) continue;
                const float t = invDet * Dot(e2, q);
                if (t >= 0.0f && t < bestT) {
                    bestT = t;
                    bestN = (Dot(tri.normal, unitDir) < 0.0f) ? tri.normal : -tri.normal;
                }
            }
            if (bestT > maxDist) return false;
            outDist = bestT;
            outNormal = bestN;
            return true;
        }
        case ecs::ColliderShape::HeightField: {
            if (!s.heightField || !s.heightField->IsValid()) return false;
            const auto& hf = *s.heightField;
            const Vec3 bMin{hf.GetMinX(), hf.minY - 0.1f, hf.GetMinZ()};
            const Vec3 bMax{hf.GetMaxX(), hf.maxY + 0.1f, hf.GetMaxZ()};

            // Slab ray-AABB intersection to clamp march interval [tEnter, tExit]
            float tEnter = 0.0f;
            float tExit = maxDist;
            const float oArr[3] = {origin.x, origin.y, origin.z};
            const float dArr[3] = {unitDir.x, unitDir.y, unitDir.z};
            const float mnArr[3] = {bMin.x, bMin.y, bMin.z};
            const float mxArr[3] = {bMax.x, bMax.y, bMax.z};
            for (int i = 0; i < 3; ++i) {
                if (std::fabs(dArr[i]) < 1e-8f) {
                    if (oArr[i] < mnArr[i] || oArr[i] > mxArr[i]) return false;
                } else {
                    const float invD = 1.0f / dArr[i];
                    float t1 = (mnArr[i] - oArr[i]) * invD;
                    float t2 = (mxArr[i] - oArr[i]) * invD;
                    if (t1 > t2) std::swap(t1, t2);
                    tEnter = std::max(tEnter, t1);
                    tExit = std::min(tExit, t2);
                    if (tEnter > tExit) return false;
                }
            }

            // 2D Amanatides-Woo DDA grid traversal over exact HeightField XZ cells
            const float step = hf.GetCellSize();
            const float invStep = 1.0f / std::max(step, 1e-5f);
            const int32_t maxCell = static_cast<int32_t>(hf.resolution) - 2;
            const Vec3 pStart = origin + unitDir * tEnter;
            const Vec3 pEnd = origin + unitDir * tExit;
            int32_t ix = std::clamp(
                static_cast<int32_t>(std::floor((pStart.x - hf.GetMinX()) * invStep)), 0, maxCell);
            int32_t iz = std::clamp(
                static_cast<int32_t>(std::floor((pStart.z - hf.GetMinZ()) * invStep)), 0, maxCell);
            const int32_t endIx = std::clamp(
                static_cast<int32_t>(std::floor((pEnd.x - hf.GetMinX()) * invStep)), 0, maxCell);
            const int32_t endIz = std::clamp(
                static_cast<int32_t>(std::floor((pEnd.z - hf.GetMinZ()) * invStep)), 0, maxCell);

            const int32_t stepX = (unitDir.x >= 0.0f) ? 1 : -1;
            const int32_t stepZ = (unitDir.z >= 0.0f) ? 1 : -1;
            const float nextBoundX =
                hf.GetMinX() + static_cast<float>(ix + (stepX > 0 ? 1 : 0)) * step;
            const float nextBoundZ =
                hf.GetMinZ() + static_cast<float>(iz + (stepZ > 0 ? 1 : 0)) * step;
            float tMaxX = (std::fabs(unitDir.x) > 1e-7f)
                              ? (tEnter + (nextBoundX - pStart.x) / unitDir.x)
                              : 1e30f;
            float tMaxZ = (std::fabs(unitDir.z) > 1e-7f)
                              ? (tEnter + (nextBoundZ - pStart.z) / unitDir.z)
                              : 1e30f;
            const float tDeltaX =
                (std::fabs(unitDir.x) > 1e-7f) ? std::fabs(step / unitDir.x) : 1e30f;
            const float tDeltaZ =
                (std::fabs(unitDir.z) > 1e-7f) ? std::fabs(step / unitDir.z) : 1e30f;

            float bestT = maxDist + 1.0f;
            Vec3 bestN{0.0f, 1.0f, 0.0f};
            const int32_t maxSteps = static_cast<int32_t>(hf.resolution) * 3;
            for (int32_t iter = 0; iter < maxSteps; ++iter) {
                Vec3 v0[3]{}, v1[3]{};
                Vec3 n0{}, n1{};
                hf.GetCellTriangleVerts(static_cast<uint32_t>(ix), static_cast<uint32_t>(iz), v0,
                                        n0, v1, n1);
                float hitT = 0.0f;
                Vec3 hitN{};
                if (RayTriangleIntersect(origin, unitDir, {v0[0], v0[1], v0[2], n0}, bestT, hitT,
                                         hitN)) {
                    bestT = hitT;
                    bestN = hitN;
                }
                if (RayTriangleIntersect(origin, unitDir, {v1[0], v1[1], v1[2], n1}, bestT, hitT,
                                         hitN)) {
                    bestT = hitT;
                    bestN = hitN;
                }
                if (bestT <= maxDist && bestT <= std::min(tMaxX, tMaxZ) + 1e-4f) {
                    outDist = bestT;
                    outNormal = bestN;
                    return true;
                }
                if (ix == endIx && iz == endIz) break;
                if (tMaxX < tMaxZ) {
                    if (tMaxX > tExit) break;
                    ix += stepX;
                    tMaxX += tDeltaX;
                } else {
                    if (tMaxZ > tExit) break;
                    iz += stepZ;
                    tMaxZ += tDeltaZ;
                }
                if (ix < 0 || ix > maxCell || iz < 0 || iz > maxCell) break;
            }
            if (bestT <= maxDist) {
                outDist = bestT;
                outNormal = bestN;
                return true;
            }
            return false;
        }
    }
    return false;
}

}  // namespace engine::physics
