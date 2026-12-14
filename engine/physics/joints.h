#pragma once

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"

namespace engine::physics {

// Lightweight reference to a PhysicsWorld body participating in a joint constraint
struct JointBodyView {
    Vec3* position = nullptr;
    Quat* rotation = nullptr;
    Vec3* linearVelocity = nullptr;
    Vec3* angularVelocity = nullptr;
    const Mat3* invInertiaWorld = nullptr;
    float invMass = 0.0f;
    bool lockRotation = false;
    bool* sleeping = nullptr;
};

struct JointSolverStats {
    uint32_t activeJoints = 0u;
    uint32_t brokenJoints = 0u;
};

// E17 (ENG-C-19): Sequential-Impulse + XPBD-compliance rigid-body joint constraint solver
// supporting Distance, BallSocket, Hinge, and Spring joints with warm-starting & breakForce fracture.
class JointConstraintSolver {
public:
    struct ActiveJoint {
        ecs::EntityId ownerEntity = ecs::kInvalidEntity;
        ecs::JointComponent* component = nullptr;
        uint32_t bodyIndexA = 0xFFFFFFFFu;
        uint32_t bodyIndexB = 0xFFFFFFFFu;  // 0xFFFFFFFFu => pinned to world space
        Vec3 rA{};
        Vec3 rB{};
        Vec3 worldAxisA{0.0f, 1.0f, 0.0f};
        Vec3 worldAxisB{0.0f, 1.0f, 0.0f};
        Vec3 dir{0.0f, 1.0f, 0.0f};
        float dist = 0.0f;
        float accumScalar = 0.0f;
        Vec3 accumPos{};
        Vec3 accumAng{};
        float springAppliedForce = 0.0f;
        bool valid = false;
    };

    void Reset();

    // Collects active joints, builds !collideConnected skip pairs, applies spring forces & warm-start
    void PrepareAndWarmStart(ecs::World& world,
                             const std::unordered_map<uint64_t, uint32_t>& entityToBodyIdx,
                             std::vector<JointBodyView>& bodyViews, float fixedDt,
                             std::unordered_set<uint64_t>& outSkipCollisionPairs);

    // Executes one Sequential Impulse iteration across all active joints
    void SolveVelocityIteration(std::vector<JointBodyView>& bodyViews, float fixedDt);

    // Evaluates breakForce fracture thresholds, stores warm-start cache & updates stats
    void FinalizeStep(float fixedDt);

    const JointSolverStats& GetStats() const noexcept { return stats_; }

    static uint64_t PackBodyPairKey(uint32_t a, uint32_t b) noexcept {
        const uint32_t lo = (a < b) ? a : b;
        const uint32_t hi = (a < b) ? b : a;
        return (static_cast<uint64_t>(lo) << 32u) | static_cast<uint64_t>(hi);
    }

private:
    struct WarmCache {
        float accumScalar = 0.0f;
        Vec3 accumPos{};
        Vec3 accumAng{};
    };

    static void ApplyLinearImpulse(JointBodyView& b, const Vec3& r, const Vec3& imp) noexcept;
    static void ApplyAngularImpulse(JointBodyView& b, const Vec3& angImp) noexcept;
    static float ComputeLinearEffMass(const JointBodyView& a, const Vec3& rA,
                                      const JointBodyView& b, const Vec3& rB,
                                      const Vec3& axis, float compliance, float dt) noexcept;

    std::vector<ActiveJoint> activeJoints_;
    std::unordered_map<uint64_t, WarmCache> warmCache_;
    JointSolverStats stats_{};

    // Static world-space anchor sentinel when bodyIndexB == 0xFFFFFFFFu
    Vec3 worldZeroPos_{0.0f, 0.0f, 0.0f};
    Quat worldIdentRot_ = Quat::Identity();
    Vec3 worldZeroVel_{0.0f, 0.0f, 0.0f};
    Vec3 worldZeroAng_{0.0f, 0.0f, 0.0f};
    Mat3 worldZeroInvI_ = Mat3::Zero();
    bool worldSleepFalse_ = false;
    JointBodyView MakeWorldAnchorView() noexcept;
};

}  // namespace engine::physics
