#include "engine/physics/cloth_solver.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace engine::physics {

namespace {

Vec3 TransformPointMat4(const Mat4& m, const Vec3& p) noexcept {
    return {
        m.m[0] * p.x + m.m[4] * p.y + m.m[8] * p.z + m.m[12],
        m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13],
        m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14],
    };
}

Vec3 ClosestPointOnSegment(const Vec3& p, const Vec3& a, const Vec3& b) noexcept {
    const Vec3 ab = b - a;
    const float lenSq = LengthSq(ab);
    if (lenSq < 1e-8f) return a;
    const float t = std::clamp(Dot(p - a, ab) / lenSq, 0.0f, 1.0f);
    return a + ab * t;
}

bool IsPinnedNode(uint32_t r, uint32_t c, uint32_t w, uint32_t h, uint32_t pinMask) noexcept {
    if ((pinMask & 0x1u) != 0u && r == 0u) return true;                                // Top edge
    if ((pinMask & 0x2u) != 0u && c == 0u) return true;                                // Left edge (mast)
    if ((pinMask & 0x4u) != 0u && r == 0u && (c == 0u || c + 1u == w)) return true;   // Top corners
    if ((pinMask & 0x8u) != 0u && r + 1u == h) return true;                            // Bottom edge
    if ((pinMask & 0x10u) != 0u && r + 1u == h && (c == 0u || c + 1u == w)) return true;  // Bottom corners
    return false;
}

}  // namespace

void ClothSolver::RebuildClothTopology(ClothInstance& inst, const ecs::ClothComponent& comp,
                                       const Mat4& worldMat) {
    const uint32_t w = std::clamp(comp.gridWidth, 2u, 32u);
    const uint32_t h = std::clamp(comp.gridHeight, 2u, 32u);
    const float sw = std::max(0.15f, comp.sizeWidth);
    const float sh = std::max(0.15f, comp.sizeHeight);
    const uint32_t n = w * h;

    inst.gridW = w;
    inst.gridH = h;
    inst.sizeW = sw;
    inst.sizeH = sh;
    inst.pinMask = comp.pinMask;

    inst.restLocalPos.resize(n);
    inst.worldPos.resize(n);
    inst.prevWorldPos.resize(n);
    inst.vel.assign(n, Vec3{0.0f, 0.0f, 0.0f});
    inst.invMass.resize(n);
    inst.nodeNormals.assign(n, Vec3{0.0f, 0.0f, 1.0f});
    inst.aeroForces.assign(n, Vec3{0.0f, 0.0f, 0.0f});
    inst.localPosScratch.resize(n);

    for (uint32_t r = 0u; r < h; ++r) {
        const float v = static_cast<float>(r) / static_cast<float>(h - 1u);
        const float ly = (0.5f - v) * sh;  // row 0 = top (+sh/2), row h-1 = bottom (-sh/2)
        for (uint32_t c = 0u; c < w; ++c) {
            const float u = static_cast<float>(c) / static_cast<float>(w - 1u);
            const float lx = (u - 0.5f) * sw;
            const uint32_t idx = r * w + c;
            inst.restLocalPos[idx] = {lx, ly, 0.0f};
            inst.worldPos[idx] = TransformPointMat4(worldMat, inst.restLocalPos[idx]);
            inst.prevWorldPos[idx] = inst.worldPos[idx];
            inst.invMass[idx] = IsPinnedNode(r, c, w, h, comp.pinMask) ? 0.0f : 1.0f;
        }
    }

    // Ensure at least top-left corner is pinned if pinMask == 0 so cloth doesn't fall forever unless desired?
    // Actually allow pinMask == 0 for free-falling cloth tests; caller sets pinMask explicitly.
    inst.constraints.clear();
    auto addEdge = [&](uint32_t a, uint32_t b, float compliance) {
        if (inst.invMass[a] == 0.0f && inst.invMass[b] == 0.0f) return;
        const float rest = Length(inst.worldPos[b] - inst.worldPos[a]);
        if (rest > 1e-5f) {
            inst.constraints.push_back({static_cast<uint16_t>(a), static_cast<uint16_t>(b), rest,
                                        std::max(0.0f, compliance)});
        }
    };

    const float stretchC = std::max(0.0f, comp.stretchCompliance);
    const float bendC = std::max(0.0f, comp.bendCompliance);
    const float shearC = std::max(stretchC, bendC * 0.35f);

    // 1. Structural horizontal & vertical stretch constraints
    for (uint32_t r = 0u; r < h; ++r) {
        for (uint32_t c = 0u; c < w; ++c) {
            const uint32_t i = r * w + c;
            if (c + 1u < w) addEdge(i, i + 1u, stretchC);
            if (r + 1u < h) addEdge(i, i + w, stretchC);
        }
    }
    // 2. Shear diagonal constraints
    for (uint32_t r = 0u; r + 1u < h; ++r) {
        for (uint32_t c = 0u; c + 1u < w; ++c) {
            const uint32_t i = r * w + c;
            addEdge(i, i + w + 1u, shearC);
            addEdge(i + 1u, i + w, shearC);
        }
    }
    // 3. Cross-cell 2-hop bending constraints
    for (uint32_t r = 0u; r < h; ++r) {
        for (uint32_t c = 0u; c < w; ++c) {
            const uint32_t i = r * w + c;
            if (c + 2u < w) addEdge(i, i + 2u, bendC);
            if (r + 2u < h) addEdge(i, i + 2u * w, bendC);
        }
    }
    inst.lambdas.assign(inst.constraints.size(), 0.0f);

    // Build two-sided triangle index buffer (front face: 0..n-1, back face: n..2n-1 with opposite winding)
    const uint32_t quads = (w - 1u) * (h - 1u);
    inst.vertices.resize(static_cast<size_t>(n) * 2u);
    inst.indices.clear();
    inst.indices.reserve(static_cast<size_t>(quads) * 12u);
    for (uint32_t r = 0u; r + 1u < h; ++r) {
        for (uint32_t c = 0u; c + 1u < w; ++c) {
            const uint32_t i00 = r * w + c;
            const uint32_t i10 = i00 + 1u;
            const uint32_t i01 = i00 + w;
            const uint32_t i11 = i01 + 1u;
            // Front face
            inst.indices.push_back(i00);
            inst.indices.push_back(i01);
            inst.indices.push_back(i10);
            inst.indices.push_back(i10);
            inst.indices.push_back(i01);
            inst.indices.push_back(i11);
            // Back face (offset by +n, reversed winding so backface-culled pipelines render both sides cleanly!)
            inst.indices.push_back(n + i00);
            inst.indices.push_back(n + i10);
            inst.indices.push_back(n + i01);
            inst.indices.push_back(n + i10);
            inst.indices.push_back(n + i11);
            inst.indices.push_back(n + i01);
        }
    }

    inst.gpuMeshNeedsRegister = true;
    inst.verticesDirty = true;
}

void ClothSolver::SimulateSingleCloth(ClothInstance& inst, const Vec3& gravity,
                                      const Vec3& baseWind, float simTime, float fixedDt) {
    const uint32_t w = inst.gridW;
    const uint32_t h = inst.gridH;
    const uint32_t n = w * h;
    if (n < 4u || fixedDt <= 0.0f) return;

    const uint32_t substeps = std::clamp(inst.substeps, 1u, 8u);
    const float subDt = fixedDt / static_cast<float>(substeps);
    const float invSubDt2 = 1.0f / std::max(subDt * subDt, 1e-10f);
    const float dampFactor = 1.0f - std::clamp(inst.damping, 0.0f, 0.25f);
    const Vec3 gAcc = gravity * inst.gravityScale;
    const float windScale = std::max(0.0f, inst.windLiftDrag);

    // Precompute pinned target world positions for this tick
    for (uint32_t s = 0u; s < substeps; ++s) {
        const float subTime = simTime + subDt * static_cast<float>(s);

        // 1. Compute deterministic aerodynamic lift & drag forces per quad
        std::fill(inst.aeroForces.begin(), inst.aeroForces.end(), Vec3{0.0f, 0.0f, 0.0f});
        if (windScale > 1e-4f) {
            for (uint32_t r = 0u; r + 1u < h; ++r) {
                for (uint32_t c = 0u; c + 1u < w; ++c) {
                    const uint32_t i00 = r * w + c;
                    const uint32_t i10 = i00 + 1u;
                    const uint32_t i01 = i00 + w;
                    const uint32_t i11 = i01 + 1u;

                    const Vec3& p00 = inst.worldPos[i00];
                    const Vec3& p10 = inst.worldPos[i10];
                    const Vec3& p01 = inst.worldPos[i01];
                    const Vec3& p11 = inst.worldPos[i11];

                    const Vec3 center = (p00 + p10 + p01 + p11) * 0.25f;
                    const Vec3 vAvg =
                        (inst.vel[i00] + inst.vel[i10] + inst.vel[i01] + inst.vel[i11]) * 0.25f;

                    // Deterministic multi-frequency sea-breeze gust ripples (zero rand!)
                    const float gust =
                        1.0f + 0.26f * std::sin(subTime * 3.1f + center.x * 0.65f + center.z * 0.45f) +
                        0.14f * std::cos(subTime * 5.7f + center.y * 0.9f - center.x * 0.5f);
                    const float flutter =
                        0.18f * std::sin(subTime * 6.3f + static_cast<float>(c) * 0.9f);
                    const Vec3 localWind{baseWind.x * gust, baseWind.y + flutter * Length(baseWind) * 0.12f,
                                         baseWind.z * gust};
                    const Vec3 vRel = localWind - vAvg;

                    const Vec3 e1 = p10 - p00;
                    const Vec3 e2 = p01 - p00;
                    const Vec3 crossN = Cross(e1, e2);
                    const float quadArea = Length(crossN);
                    if (quadArea > 1e-6f) {
                        const Vec3 nrm = crossN / quadArea;
                        const float vn = Dot(vRel, nrm);
                        // Normal pressure drag + mild tangential billow lift (clamped for extreme winds!)
                        Vec3 force = nrm * (vn * std::fabs(vn) * 0.16f * quadArea * windScale) +
                                     vRel * (0.045f * quadArea * windScale);
                        const float fSq = LengthSq(force);
                        constexpr float kMaxQuadForce = 28.0f;
                        if (fSq > kMaxQuadForce * kMaxQuadForce) {
                            force *= (kMaxQuadForce / std::sqrt(fSq));
                        }
                        const Vec3 nodeF = force * 0.25f;
                        inst.aeroForces[i00] += nodeF;
                        inst.aeroForces[i10] += nodeF;
                        inst.aeroForces[i01] += nodeF;
                        inst.aeroForces[i11] += nodeF;
                    }
                }
            }
        }

        // 2. Predict positions (semi-implicit symplectic Euler)
        for (uint32_t i = 0u; i < n; ++i) {
            if (inst.invMass[i] <= 0.0f) {
                const Vec3 target = TransformPointMat4(inst.worldMatrix, inst.restLocalPos[i]);
                inst.worldPos[i] = target;
                inst.prevWorldPos[i] = target;
                inst.vel[i] = {0.0f, 0.0f, 0.0f};
                continue;
            }
            Vec3 acc = gAcc + inst.aeroForces[i];
            const float aSq = LengthSq(acc);
            constexpr float kMaxAccel = 120.0f;
            if (aSq > kMaxAccel * kMaxAccel) {
                acc *= (kMaxAccel / std::sqrt(aSq));
            }
            inst.vel[i] = (inst.vel[i] + acc * subDt) * dampFactor;
            const float vSq = LengthSq(inst.vel[i]);
            constexpr float kMaxSpeed = 32.0f;
            if (vSq > kMaxSpeed * kMaxSpeed) {
                inst.vel[i] *= (kMaxSpeed / std::sqrt(vSq));
            }
            inst.prevWorldPos[i] = inst.worldPos[i];
            inst.worldPos[i] += inst.vel[i] * subDt;
        }

        // 3. XPBD Distance Constraint Projection (stretch + shear + bend)
        std::fill(inst.lambdas.begin(), inst.lambdas.end(), 0.0f);
        const size_t cCount = inst.constraints.size();
        for (size_t ci = 0u; ci < cCount; ++ci) {
            const auto& c = inst.constraints[ci];
            const float wA = inst.invMass[c.a];
            const float wB = inst.invMass[c.b];
            const float wSum = wA + wB;
            if (wSum <= 0.0f) continue;

            const Vec3 diff = inst.worldPos[c.b] - inst.worldPos[c.a];
            const float dist = Length(diff);
            if (dist < 1e-6f) continue;

            const float alphaTilde = c.compliance * invSubDt2;
            const float err = dist - c.restLen;
            const float dLambda = (-err - alphaTilde * inst.lambdas[ci]) / (wSum + alphaTilde);
            if (!std::isfinite(dLambda)) continue;

            inst.lambdas[ci] += dLambda;
            const Vec3 corr = (diff / dist) * dLambda;
            if (wA > 0.0f) inst.worldPos[c.a] -= corr * wA;
            if (wB > 0.0f) inst.worldPos[c.b] += corr * wB;
        }

        // 4. Capsule anti-penetration projection (keeps sail strictly outside mast/pole collider!)
        if (inst.enableCapsule && inst.capsuleWorldRadius > 1e-4f) {
            const float minR = inst.capsuleWorldRadius;
            const float minRSq = minR * minR;
            for (uint32_t i = 0u; i < n; ++i) {
                if (inst.invMass[i] <= 0.0f) continue;
                const Vec3 q =
                    ClosestPointOnSegment(inst.worldPos[i], inst.capsuleWorldA, inst.capsuleWorldB);
                const Vec3 sep = inst.worldPos[i] - q;
                const float dSq = LengthSq(sep);
                if (dSq < minRSq) {
                    const Vec3 nrm = (dSq > 1e-10f) ? (sep / std::sqrt(dSq)) : Vec3{0.0f, 0.0f, 1.0f};
                    inst.worldPos[i] = q + nrm * (minR + 0.002f);
                }
            }
        }

        // 5. Reconstruct substep velocities & clamp against numeric anomalies
        for (uint32_t i = 0u; i < n; ++i) {
            if (inst.invMass[i] <= 0.0f) continue;
            Vec3 v = (inst.worldPos[i] - inst.prevWorldPos[i]) / subDt;
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
                inst.worldPos[i] = TransformPointMat4(inst.worldMatrix, inst.restLocalPos[i]);
                v = {0.0f, 0.0f, 0.0f};
            }
            const float vSq = LengthSq(v);
            constexpr float kMaxPostSpeed = 35.0f;
            if (vSq > kMaxPostSpeed * kMaxPostSpeed) {
                v *= (kMaxPostSpeed / std::sqrt(vSq));
            }
            inst.vel[i] = v;
        }
    }

    // Track stability telemetry
    float maxSpd = 0.0f;
    bool finiteOk = true;
    for (uint32_t i = 0u; i < n; ++i) {
        const Vec3& p = inst.worldPos[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            finiteOk = false;
        }
        const float spd = Length(inst.vel[i]);
        if (spd > maxSpd) maxSpd = spd;
    }
    inst.maxNodeSpeed = maxSpd;
    inst.allFinite = finiteOk;

    RebuildTwoSidedVertices(inst);
    inst.verticesDirty = true;
}

void ClothSolver::RebuildTwoSidedVertices(ClothInstance& inst) {
    const uint32_t w = inst.gridW;
    const uint32_t h = inst.gridH;
    const uint32_t n = w * h;
    if (inst.vertices.size() != static_cast<size_t>(n) * 2u) return;

    // 1. Transform simulated world positions back into entity local space (zero per-tick heap alloc!)
    auto& localPos = inst.localPosScratch;
    localPos.resize(n);
    for (uint32_t i = 0u; i < n; ++i) {
        const Vec3 d = inst.worldPos[i] - inst.worldOrigin;
        localPos[i] = {
            Dot(d, inst.basisX) * inst.invScaleSq.x,
            Dot(d, inst.basisY) * inst.invScaleSq.y,
            Dot(d, inst.basisZ) * inst.invScaleSq.z,
        };
    }

    // 2. Smooth area-weighted vertex normal accumulation
    std::fill(inst.nodeNormals.begin(), inst.nodeNormals.end(), Vec3{0.0f, 0.0f, 0.0f});
    for (uint32_t r = 0u; r + 1u < h; ++r) {
        for (uint32_t c = 0u; c + 1u < w; ++c) {
            const uint32_t i00 = r * w + c;
            const uint32_t i10 = i00 + 1u;
            const uint32_t i01 = i00 + w;
            const uint32_t i11 = i01 + 1u;
            const Vec3 n1 = Cross(localPos[i01] - localPos[i00], localPos[i10] - localPos[i00]);
            const Vec3 n2 = Cross(localPos[i01] - localPos[i10], localPos[i11] - localPos[i10]);
            inst.nodeNormals[i00] += n1;
            inst.nodeNormals[i01] += n1 + n2;
            inst.nodeNormals[i10] += n1 + n2;
            inst.nodeNormals[i11] += n2;
        }
    }

    // 3. Emit front (0..n-1) & back (n..2n-1) SceneVertex stream with orthonormal tangents
    for (uint32_t r = 0u; r < h; ++r) {
        const float uvV = static_cast<float>(r) / static_cast<float>(h - 1u);
        for (uint32_t c = 0u; c < w; ++c) {
            const float uvU = static_cast<float>(c) / static_cast<float>(w - 1u);
            const uint32_t i = r * w + c;
            const Vec3 nrm = Normalize(inst.nodeNormals[i], {0.0f, 0.0f, 1.0f});
            const Vec3 ref = (std::fabs(nrm.x) < 0.9f) ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
            const Vec3 tan = Normalize(ref - nrm * Dot(ref, nrm), {1.0f, 0.0f, 0.0f});

            auto& vf = inst.vertices[i];
            vf.px = localPos[i].x;
            vf.py = localPos[i].y;
            vf.pz = localPos[i].z;
            vf.nx = nrm.x;
            vf.ny = nrm.y;
            vf.nz = nrm.z;
            vf.u = uvU;
            vf.v = uvV;
            vf.tx = tan.x;
            vf.ty = tan.y;
            vf.tz = tan.z;
            vf.tw = 1.0f;

            auto& vb = inst.vertices[n + i];
            vb = vf;
            vb.nx = -nrm.x;
            vb.ny = -nrm.y;
            vb.nz = -nrm.z;
            vb.tw = -1.0f;
        }
    }
}

void ClothSolver::Step(ecs::World& world, float fixedDt, JobSystem* jobs) {
    if (fixedDt <= 0.0f) return;
    const auto t0 = std::chrono::steady_clock::now();

    // Sample ocean windSpeed from active OceanComponent (or wind override for tests)
    Vec3 baseWind = windOverride_;
    if (!useWindOverride_) {
        float oceanWind = 12.0f;
        world.ForEach<ecs::OceanComponent>([&](ecs::EntityId, const ecs::OceanComponent& oc) {
            if (oc.enabled) oceanWind = oc.windSpeed;
        });
        const float windMag = std::clamp(oceanWind, 0.0f, 50.0f) * 0.55f;
        baseWind = {windMag * 0.84f, windMag * 0.06f, windMag * 0.54f};
    }

    // Collect live active cloths in deterministic order & refresh snapshots
    std::vector<ClothInstance*> activeList;
    std::unordered_map<uint64_t, bool> seenKeys;

    world.ForEach<ecs::ClothComponent>([&](ecs::EntityId e, ecs::ClothComponent& cc) {
        if (!cc.active) return;
        const auto* tr = world.TryGet<ecs::TransformComponent>(e);
        if (!tr) return;

        const uint64_t key = e.Pack();
        seenKeys[key] = true;
        auto& inst = cloths_[key];
        const bool needRebuild =
            (inst.entity != e) || cc.dirty ||
            inst.gridW != std::clamp(cc.gridWidth, 2u, 32u) ||
            inst.gridH != std::clamp(cc.gridHeight, 2u, 32u) ||
            std::fabs(inst.sizeW - std::max(0.15f, cc.sizeWidth)) > 1e-4f ||
            std::fabs(inst.sizeH - std::max(0.15f, cc.sizeHeight)) > 1e-4f ||
            inst.pinMask != cc.pinMask;

        inst.entity = e;
        inst.worldMatrix = tr->worldMatrix;
        inst.worldOrigin = tr->worldMatrix.ExtractTranslation();
        inst.basisX = {tr->worldMatrix.m[0], tr->worldMatrix.m[1], tr->worldMatrix.m[2]};
        inst.basisY = {tr->worldMatrix.m[4], tr->worldMatrix.m[5], tr->worldMatrix.m[6]};
        inst.basisZ = {tr->worldMatrix.m[8], tr->worldMatrix.m[9], tr->worldMatrix.m[10]};
        inst.invScaleSq = {
            1.0f / std::max(LengthSq(inst.basisX), 1e-6f),
            1.0f / std::max(LengthSq(inst.basisY), 1e-6f),
            1.0f / std::max(LengthSq(inst.basisZ), 1e-6f),
        };

        if (needRebuild) {
            RebuildClothTopology(inst, cc, inst.worldMatrix);
            cc.dirty = false;
        }

        inst.stretchCompliance = cc.stretchCompliance;
        inst.bendCompliance = cc.bendCompliance;
        inst.windLiftDrag = cc.windLiftDrag;
        inst.damping = cc.damping;
        inst.gravityScale = cc.gravityScale;
        inst.substeps = cc.substeps;
        inst.enableCapsule = cc.enableCapsuleCollider;
        if (cc.enableCapsuleCollider) {
            inst.capsuleWorldA = TransformPointMat4(inst.worldMatrix, cc.capsuleStart);
            inst.capsuleWorldB = TransformPointMat4(inst.worldMatrix, cc.capsuleEnd);
            const float avgScale =
                std::cbrt(std::max(1e-6f, Length(inst.basisX) * Length(inst.basisY) *
                                              Length(inst.basisZ)));
            inst.capsuleWorldRadius = std::max(0.01f, cc.capsuleRadius * avgScale);
        }

        activeList.push_back(&inst);
    });

    const float curSimTime = simTime_;
    simTime_ += fixedDt;

    // Parallel XPBD simulation across independent cloth grids (100% bit-exact deterministic!)
    if (activeList.size() >= 2u && jobs && jobs->IsInitialized()) {
        JobSystem::Counter clothCounter{};
        jobs->Dispatch(
            static_cast<uint32_t>(activeList.size()), 1u,
            [&](uint32_t begin, uint32_t end) {
                for (uint32_t i = begin; i < end; ++i) {
                    SimulateSingleCloth(*activeList[i], gravity_, baseWind, curSimTime, fixedDt);
                }
            },
            &clothCounter);
        jobs->Wait(clothCounter);
    } else {
        for (ClothInstance* inst : activeList) {
            SimulateSingleCloth(*inst, gravity_, baseWind, curSimTime, fixedDt);
        }
    }

    stats_ = {};
    stats_.activeCloths = static_cast<uint32_t>(activeList.size());
    stats_.allFinite = true;
    for (const ClothInstance* inst : activeList) {
        stats_.totalNodes += inst->gridW * inst->gridH;
        stats_.totalConstraints += static_cast<uint32_t>(inst->constraints.size());
        if (inst->maxNodeSpeed > stats_.maxNodeSpeed) stats_.maxNodeSpeed = inst->maxNodeSpeed;
        if (!inst->allFinite) stats_.allFinite = false;
    }
    stats_.lastStepMs =
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void ClothSolver::SyncToRenderer(ecs::World& world, renderer::SceneRenderer* renderer) {
    if (!renderer || !renderer->IsDynamicEntityPoolActive()) return;

    // 1. Clean up cloth instances whose ECS entity was destroyed or deactivated
    for (auto it = cloths_.begin(); it != cloths_.end();) {
        auto& inst = it->second;
        const bool alive = world.IsAlive(inst.entity);
        const auto* cc = alive ? world.TryGet<ecs::ClothComponent>(inst.entity) : nullptr;
        if (!alive || !cc || !cc->active) {
            if (inst.gpuMeshId != renderer::SceneRenderer::kInvalidDynamicMeshId &&
                inst.gpuMeshId >= 4u) {
                (void)renderer->UnregisterDynamicMesh(inst.gpuMeshId);
            }
            it = cloths_.erase(it);
        } else {
            ++it;
        }
    }

    // 2. Register new/rebuilt cloth dynamic meshes & stream deformed vertices zero-WaitIdle
    for (auto& [_, inst] : cloths_) {
        const auto* cc = world.TryGet<ecs::ClothComponent>(inst.entity);
        if (!cc || !cc->active || inst.vertices.empty() || inst.indices.empty()) continue;

        if (inst.gpuMeshNeedsRegister ||
            inst.gpuMeshId == renderer::SceneRenderer::kInvalidDynamicMeshId ||
            !renderer->IsDynamicMeshValid(inst.gpuMeshId)) {
            if (inst.gpuMeshId != renderer::SceneRenderer::kInvalidDynamicMeshId &&
                inst.gpuMeshId >= 4u) {
                (void)renderer->UnregisterDynamicMesh(inst.gpuMeshId);
                inst.gpuMeshId = renderer::SceneRenderer::kInvalidDynamicMeshId;
            }
            inst.gpuMeshId = renderer->RegisterDynamicMesh(inst.vertices, inst.indices, false);
            inst.gpuMeshNeedsRegister = false;
            inst.verticesDirty = false;
        } else if (inst.verticesDirty) {
            (void)renderer->UpdateDynamicMeshVertices(inst.gpuMeshId, inst.vertices, false);
            inst.verticesDirty = false;
        }

        if (inst.gpuMeshId != renderer::SceneRenderer::kInvalidDynamicMeshId) {
            auto* mr = world.TryGet<ecs::MeshRendererComponent>(inst.entity);
            if (!mr) {
                mr = &world.Emplace<ecs::MeshRendererComponent>(inst.entity);
            }
            mr->meshId = inst.gpuMeshId;
            mr->meshAssetPath.clear();
            mr->materialSlot = cc->materialSlot;
            mr->color[0] = cc->color[0];
            mr->color[1] = cc->color[1];
            mr->color[2] = cc->color[2];
            mr->color[3] = cc->color[3];
            mr->localBoundingRadius = std::max(inst.sizeW, inst.sizeH) * 1.15f;
            mr->visible = true;
            mr->dirty = true;
        }
    }
}

void ClothSolver::Reset(renderer::SceneRenderer* renderer) {
    if (renderer && renderer->IsDynamicEntityPoolActive()) {
        for (auto& [_, inst] : cloths_) {
            if (inst.gpuMeshId != renderer::SceneRenderer::kInvalidDynamicMeshId &&
                inst.gpuMeshId >= 4u) {
                (void)renderer->UnregisterDynamicMesh(inst.gpuMeshId);
            }
        }
    }
    cloths_.clear();
    simTime_ = 0.0f;
    stats_ = {};
}

bool ClothSolver::GetClothNodeWorldPositions(ecs::EntityId entity,
                                             std::vector<Vec3>& outPositions) const {
    auto it = cloths_.find(entity.Pack());
    if (it == cloths_.end()) return false;
    outPositions = it->second.worldPos;
    return true;
}

uint32_t ClothSolver::GetClothDynamicMeshId(ecs::EntityId entity) const noexcept {
    auto it = cloths_.find(entity.Pack());
    return (it != cloths_.end()) ? it->second.gpuMeshId
                                 : renderer::SceneRenderer::kInvalidDynamicMeshId;
}

}  // namespace engine::physics
