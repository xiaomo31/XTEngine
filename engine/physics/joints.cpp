#include "engine/physics/joints.h"

#include <algorithm>
#include <cmath>

namespace engine::physics {

namespace {

void BuildOrthonormalTangents(const Vec3& axis, Vec3& t1, Vec3& t2) noexcept {
    const Vec3 ref = (std::fabs(axis.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    t1 = Normalize(Cross(axis, ref), {1.0f, 0.0f, 0.0f});
    t2 = Normalize(Cross(axis, t1), {0.0f, 0.0f, 1.0f});
}

}  // namespace

void JointConstraintSolver::Reset() {
    activeJoints_.clear();
    warmCache_.clear();
    stats_ = {};
}

JointBodyView JointConstraintSolver::MakeWorldAnchorView() noexcept {
    JointBodyView v{};
    v.position = &worldZeroPos_;
    v.rotation = &worldIdentRot_;
    v.linearVelocity = &worldZeroVel_;
    v.angularVelocity = &worldZeroAng_;
    v.invInertiaWorld = &worldZeroInvI_;
    v.invMass = 0.0f;
    v.lockRotation = true;
    v.sleeping = &worldSleepFalse_;
    return v;
}

void JointConstraintSolver::ApplyLinearImpulse(JointBodyView& b, const Vec3& r,
                                               const Vec3& imp) noexcept {
    if (b.invMass <= 0.0f) return;
    *b.linearVelocity += imp * b.invMass;
    if (!b.lockRotation && b.invInertiaWorld) {
        *b.angularVelocity += b.invInertiaWorld->MultiplyVec(Cross(r, imp));
    }
}

void JointConstraintSolver::ApplyAngularImpulse(JointBodyView& b, const Vec3& angImp) noexcept {
    if (b.invMass <= 0.0f || b.lockRotation || !b.invInertiaWorld) return;
    *b.angularVelocity += b.invInertiaWorld->MultiplyVec(angImp);
}

float JointConstraintSolver::ComputeLinearEffMass(const JointBodyView& a, const Vec3& rA,
                                                  const JointBodyView& b, const Vec3& rB,
                                                  const Vec3& axis, float compliance,
                                                  float dt) noexcept {
    float angA = 0.0f;
    if (a.invMass > 0.0f && !a.lockRotation && a.invInertiaWorld) {
        const Vec3 raX = Cross(rA, axis);
        angA = Dot(axis, Cross(a.invInertiaWorld->MultiplyVec(raX), rA));
    }
    float angB = 0.0f;
    if (b.invMass > 0.0f && !b.lockRotation && b.invInertiaWorld) {
        const Vec3 rbX = Cross(rB, axis);
        angB = Dot(axis, Cross(b.invInertiaWorld->MultiplyVec(rbX), rB));
    }
    const float alpha = std::max(0.0f, compliance) / std::max(dt * dt, 1e-8f);
    const float denom = a.invMass + b.invMass + angA + angB + alpha;
    return (denom > 1e-8f) ? (1.0f / denom) : 0.0f;
}

void JointConstraintSolver::PrepareAndWarmStart(
    ecs::World& world, const std::unordered_map<uint64_t, uint32_t>& entityToBodyIdx,
    std::vector<JointBodyView>& bodyViews, float fixedDt,
    std::unordered_set<uint64_t>& outSkipCollisionPairs) {
    activeJoints_.clear();
    outSkipCollisionPairs.clear();
    stats_ = {};

    if (fixedDt <= 0.0f) return;

    JointBodyView worldAnchor = MakeWorldAnchorView();

    world.ForEach<ecs::JointComponent>([&](ecs::EntityId e, ecs::JointComponent& jc) {
        if (!jc.enabled) return;
        if (jc.broken) {
            ++stats_.brokenJoints;
            jc.lastAppliedForce = 0.0f;
            return;
        }

        auto itA = entityToBodyIdx.find(e.Pack());
        if (itA == entityToBodyIdx.end()) return;
        const uint32_t idxA = itA->second;

        // Resolve partner entity if connectedEntity is invalid but connectedEntityName is set
        if ((!jc.connectedEntity.IsValid() || !world.IsAlive(jc.connectedEntity)) &&
            !jc.connectedEntityName.empty()) {
            world.ForEach<ecs::TagComponent>([&](ecs::EntityId cand, const ecs::TagComponent& tag) {
                if (!jc.connectedEntity.IsValid() && tag.name == jc.connectedEntityName) {
                    jc.connectedEntity = cand;
                }
            });
        }

        uint32_t idxB = 0xFFFFFFFFu;
        if (jc.connectedEntity.IsValid() && world.IsAlive(jc.connectedEntity)) {
            auto itB = entityToBodyIdx.find(jc.connectedEntity.Pack());
            if (itB != entityToBodyIdx.end()) {
                idxB = itB->second;
            } else {
                return;  // Named partner exists but has no physics body yet
            }
        }
        if (idxB == idxA) return;

        JointBodyView& bA = bodyViews[idxA];
        JointBodyView& bB = (idxB != 0xFFFFFFFFu) ? bodyViews[idxB] : worldAnchor;
        if (bA.invMass <= 0.0f && bB.invMass <= 0.0f) return;

        // Wake jointed dynamic bodies if partner is awake
        if (bA.sleeping && *bA.sleeping && bB.sleeping && !*bB.sleeping && bB.invMass > 0.0f) {
            *bA.sleeping = false;
        }
        if (bB.sleeping && *bB.sleeping && bA.sleeping && !*bA.sleeping && bA.invMass > 0.0f) {
            *bB.sleeping = false;
        }

        if (!jc.collideConnected && idxB != 0xFFFFFFFFu) {
            outSkipCollisionPairs.insert(PackBodyPairKey(idxA, idxB));
        }

        ActiveJoint aj{};
        aj.ownerEntity = e;
        aj.component = &jc;
        aj.bodyIndexA = idxA;
        aj.bodyIndexB = idxB;
        aj.rA = Quat::RotateVec(*bA.rotation, jc.localAnchorA);
        aj.rB = (idxB != 0xFFFFFFFFu) ? Quat::RotateVec(*bB.rotation, jc.localAnchorB)
                                      : jc.localAnchorB;
        const Vec3 pA = *bA.position + aj.rA;
        const Vec3 pB = *bB.position + aj.rB;
        const Vec3 delta = pB - pA;
        aj.dist = Length(delta);
        aj.dir = (aj.dist > 1e-5f) ? (delta / aj.dist) : Vec3{0.0f, 1.0f, 0.0f};
        aj.worldAxisA = Normalize(Quat::RotateVec(*bA.rotation, jc.localAxisA), {0.0f, 1.0f, 0.0f});
        aj.worldAxisB = (idxB != 0xFFFFFFFFu)
                            ? Normalize(Quat::RotateVec(*bB.rotation, jc.localAxisB),
                                        {0.0f, 1.0f, 0.0f})
                            : Normalize(jc.localAxisB, {0.0f, 1.0f, 0.0f});
        aj.valid = true;

        if (jc.type == ecs::JointType::Spring) {
            const Vec3 vA = *bA.linearVelocity + Cross(*bA.angularVelocity, aj.rA);
            const Vec3 vB = *bB.linearVelocity + Cross(*bB.angularVelocity, aj.rB);
            const float vRel = Dot(vB - vA, aj.dir);
            const float restLen = std::max(0.0f, jc.restLength);
            const float k = std::max(0.0f, jc.stiffness);
            const float c = std::max(0.0f, jc.damping);
            const float stretch = aj.dist - restLen;
            const float rawForce = k * stretch + c * vRel;
            // Clamp spring impulse against explicit-step instability on extreme stretches
            const float maxForce = 5000.0f;
            const float clampedForce = std::clamp(rawForce, -maxForce, maxForce);
            aj.springAppliedForce = std::fabs(clampedForce);
            if (std::isfinite(clampedForce)) {
                if (jc.breakForce > 0.0f && aj.springAppliedForce > jc.breakForce) {
                    jc.broken = true;
                    jc.lastAppliedForce = aj.springAppliedForce;
                    warmCache_.erase(e.Pack());
                    ++stats_.brokenJoints;
                    return;
                }
                const Vec3 imp = aj.dir * (clampedForce * fixedDt);
                ApplyLinearImpulse(bA, aj.rA, imp);
                ApplyLinearImpulse(bB, aj.rB, imp * -1.0f);
                if (bA.sleeping && std::fabs(clampedForce) > 0.05f) *bA.sleeping = false;
                if (bB.sleeping && std::fabs(clampedForce) > 0.05f) *bB.sleeping = false;
            }
        } else {
            // Apply warm-starting impulses from previous fixed tick
            auto wcIt = warmCache_.find(e.Pack());
            if (wcIt != warmCache_.end()) {
                constexpr float kWarmFactor = 0.80f;
                const WarmCache& wc = wcIt->second;
                if (jc.type == ecs::JointType::Distance) {
                    aj.accumScalar = wc.accumScalar * kWarmFactor;
                    const Vec3 imp = aj.dir * aj.accumScalar;
                    ApplyLinearImpulse(bA, aj.rA, imp * -1.0f);
                    ApplyLinearImpulse(bB, aj.rB, imp);
                } else {
                    aj.accumPos = wc.accumPos * kWarmFactor;
                    ApplyLinearImpulse(bA, aj.rA, aj.accumPos * -1.0f);
                    ApplyLinearImpulse(bB, aj.rB, aj.accumPos);
                    if (jc.type == ecs::JointType::Hinge) {
                        aj.accumAng = wc.accumAng * kWarmFactor;
                        ApplyAngularImpulse(bA, aj.accumAng * -1.0f);
                        ApplyAngularImpulse(bB, aj.accumAng);
                    }
                }
            }
        }

        activeJoints_.push_back(aj);
        ++stats_.activeJoints;
    });
}

void JointConstraintSolver::SolveVelocityIteration(std::vector<JointBodyView>& bodyViews,
                                                   float fixedDt) {
    if (activeJoints_.empty() || fixedDt <= 0.0f) return;
    JointBodyView worldAnchor = MakeWorldAnchorView();

    for (auto& aj : activeJoints_) {
        if (!aj.valid || !aj.component || aj.component->type == ecs::JointType::Spring) continue;
        const ecs::JointComponent& jc = *aj.component;
        JointBodyView& bA = bodyViews[aj.bodyIndexA];
        JointBodyView& bB =
            (aj.bodyIndexB != 0xFFFFFFFFu) ? bodyViews[aj.bodyIndexB] : worldAnchor;

        if (jc.type == ecs::JointType::Distance) {
            const float kEff =
                ComputeLinearEffMass(bA, aj.rA, bB, aj.rB, aj.dir, jc.compliance, fixedDt);
            if (kEff <= 0.0f) continue;

            const Vec3 vA = *bA.linearVelocity + Cross(*bA.angularVelocity, aj.rA);
            const Vec3 vB = *bB.linearVelocity + Cross(*bB.angularVelocity, aj.rB);
            const float vn = Dot(vB - vA, aj.dir);
            const float err = aj.dist - std::max(0.0f, jc.restLength);
            const float bias = std::clamp((0.28f / fixedDt) * err, -12.0f, 12.0f);
            const float dLambda = -(vn + bias) * kEff;
            if (!std::isfinite(dLambda)) continue;

            aj.accumScalar += dLambda;
            const Vec3 imp = aj.dir * dLambda;
            ApplyLinearImpulse(bA, aj.rA, imp * -1.0f);
            ApplyLinearImpulse(bB, aj.rB, imp);
        } else {
            // BallSocket & Hinge: 3-DOF point-to-point positional lock along X, Y, Z
            const Vec3 errVec = (*bB.position + aj.rB) - (*bA.position + aj.rA);
            const Vec3 axes[3] = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
            for (int ax = 0; ax < 3; ++ax) {
                const Vec3& u = axes[ax];
                const float kEff =
                    ComputeLinearEffMass(bA, aj.rA, bB, aj.rB, u, jc.compliance, fixedDt);
                if (kEff <= 0.0f) continue;
                const Vec3 vA = *bA.linearVelocity + Cross(*bA.angularVelocity, aj.rA);
                const Vec3 vB = *bB.linearVelocity + Cross(*bB.angularVelocity, aj.rB);
                const float vn = Dot(vB - vA, u);
                const float bias = std::clamp((0.30f / fixedDt) * Dot(errVec, u), -12.0f, 12.0f);
                const float dLambda = -(vn + bias) * kEff;
                if (!std::isfinite(dLambda)) continue;

                const Vec3 imp = u * dLambda;
                aj.accumPos += imp;
                ApplyLinearImpulse(bA, aj.rA, imp * -1.0f);
                ApplyLinearImpulse(bB, aj.rB, imp);
            }

            // Hinge: additional 2-DOF angular lock perpendicular to hinge axis
            if (jc.type == ecs::JointType::Hinge) {
                Vec3 t1{}, t2{};
                BuildOrthonormalTangents(aj.worldAxisA, t1, t2);
                const Vec3 angErr = Cross(aj.worldAxisA, aj.worldAxisB);
                const Vec3 tangents[2] = {t1, t2};
                const float alpha = std::max(0.0f, jc.compliance) / std::max(fixedDt * fixedDt, 1e-8f);

                for (int ti = 0; ti < 2; ++ti) {
                    const Vec3& t = tangents[ti];
                    float invIA = 0.0f;
                    if (bA.invMass > 0.0f && !bA.lockRotation && bA.invInertiaWorld) {
                        invIA = Dot(t, bA.invInertiaWorld->MultiplyVec(t));
                    }
                    float invIB = 0.0f;
                    if (bB.invMass > 0.0f && !bB.lockRotation && bB.invInertiaWorld) {
                        invIB = Dot(t, bB.invInertiaWorld->MultiplyVec(t));
                    }
                    const float denom = invIA + invIB + alpha;
                    if (denom <= 1e-8f) continue;

                    const float wRel = Dot(*bB.angularVelocity - *bA.angularVelocity, t);
                    const float bias =
                        std::clamp((0.28f / fixedDt) * Dot(angErr, t), -10.0f, 10.0f);
                    const float dAng = -(wRel + bias) / denom;
                    if (!std::isfinite(dAng)) continue;

                    const Vec3 angImp = t * dAng;
                    aj.accumAng += angImp;
                    ApplyAngularImpulse(bA, angImp * -1.0f);
                    ApplyAngularImpulse(bB, angImp);
                }
            }
        }
    }
}

void JointConstraintSolver::FinalizeStep(float fixedDt) {
    if (fixedDt <= 0.0f) return;

    std::unordered_set<uint64_t> liveKeys;
    liveKeys.reserve(activeJoints_.size());

    for (auto& aj : activeJoints_) {
        if (!aj.valid || !aj.component) continue;
        ecs::JointComponent& jc = *aj.component;

        float forceMag = 0.0f;
        if (jc.type == ecs::JointType::Spring) {
            forceMag = aj.springAppliedForce;
        } else if (jc.type == ecs::JointType::Distance) {
            forceMag = std::fabs(aj.accumScalar) / fixedDt;
        } else {
            forceMag = Length(aj.accumPos) / fixedDt;
        }
        if (!std::isfinite(forceMag)) forceMag = 0.0f;
        jc.lastAppliedForce = forceMag;

        if (jc.breakForce > 0.0f && forceMag > jc.breakForce) {
            jc.broken = true;
            warmCache_.erase(aj.ownerEntity.Pack());
            if (stats_.activeJoints > 0u) --stats_.activeJoints;
            ++stats_.brokenJoints;
            continue;
        }

        const uint64_t key = aj.ownerEntity.Pack();
        liveKeys.insert(key);
        if (jc.type != ecs::JointType::Spring) {
            warmCache_[key] = {aj.accumScalar, aj.accumPos, aj.accumAng};
        }
    }

    // Reclaim warm-start entries for destroyed/removed joints cleanly
    for (auto it = warmCache_.begin(); it != warmCache_.end();) {
        if (liveKeys.find(it->first) == liveKeys.end()) {
            it = warmCache_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace engine::physics
