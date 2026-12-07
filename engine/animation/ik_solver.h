#pragma once

#include <cstdint>

#include "engine/animation/pose.h"
#include "engine/core/math.h"
#include "engine/physics/physics_world.h"

namespace engine::animation {

struct TwoBoneIkRequest {
    uint32_t rootBone = 0u;
    uint32_t midBone = 0u;
    uint32_t tipBone = 0u;
    Vec3 targetModelSpace{};
    Vec3 poleModelSpace{0.0f, 0.0f, 1.0f};  // Knee/elbow preferred bend direction point
    float weight = 1.0f;
    float maxReachRatio = 0.9995f;
};

struct TwoBoneIkResult {
    bool solved = false;
    float residualError = 0.0f;  // |finalTip - target| in skeleton model space
    Vec3 finalTipModelSpace{};
};

struct LookAtIkRequest {
    uint32_t boneIndex = 0u;
    Vec3 targetModelSpace{};
    Vec3 localForwardAxis{0.0f, 0.0f, 1.0f};
    float maxYawDeg = 70.0f;
    float maxPitchDeg = 42.0f;
    float weight = 1.0f;
};

struct FootPlacementConfig {
    uint32_t pelvisBone = kBonePelvis;
    uint32_t thighL = kBoneThighL;
    uint32_t shinL = kBoneShinL;
    uint32_t footL = kBoneFootL;
    uint32_t thighR = kBoneThighR;
    uint32_t shinR = kBoneShinR;
    uint32_t footR = kBoneFootR;
    float footSoleOffset = 0.04f;    // Ankle height above sole contact point
    float rayProbeUp = 0.65f;        // Raycast start height above animated foot
    float rayProbeDown = 0.75f;      // Raycast max probe depth below animated foot
    float maxStepDelta = 0.48f;      // Max foot vertical IK lift/drop clamp
    float weight = 1.0f;
    uint32_t groundLayerMask = 0xFFFFFFFFu;
};

struct FootPlacementResult {
    bool leftGrounded = false;
    bool rightGrounded = false;
    float leftOffsetY = 0.0f;
    float rightOffsetY = 0.0f;
    float pelvisDropY = 0.0f;
    Vec3 leftFootNormal{0.0f, 1.0f, 0.0f};
    Vec3 rightFootNormal{0.0f, 1.0f, 0.0f};
};

// Shortest-arc unit quaternion rotating unit vector `from` onto unit vector `to`
Quat QuatFromToRotation(const Vec3& from, const Vec3& to) noexcept;

// Extracts orthonormal rotation quaternion from a column-major 4x4 transform matrix
Quat ExtractRotationFromMat4(const Mat4& m) noexcept;

// E5: Analytical Law-of-Cosines 2-Bone IK solver with pole-vector plane control
TwoBoneIkResult SolveTwoBoneIk(const Skeleton& skel, LocalPose& ioPose,
                               const TwoBoneIkRequest& req);

// E5: Anatomically clamped Head / Aim LookAt IK solver
bool SolveLookAtIk(const Skeleton& skel, LocalPose& ioPose, const LookAtIkRequest& req);

// E5: Physics Raycast-driven bipedal Foot Placement IK (pelvis drop + dual 2-Bone leg IK + ankle tilt)
FootPlacementResult SolveFootPlacementIk(const Skeleton& skel, LocalPose& ioPose,
                                         const Vec3& entityWorldPos, const Quat& entityWorldRot,
                                         const physics::PhysicsWorld& physWorld,
                                         const FootPlacementConfig& cfg);

}  // namespace engine::animation
