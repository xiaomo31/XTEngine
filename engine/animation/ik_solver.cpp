#include "engine/animation/ik_solver.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace engine::animation {

namespace {
constexpr float kPi = 3.14159265359f;
}  // namespace

Quat QuatFromToRotation(const Vec3& fromRaw, const Vec3& toRaw) noexcept {
    const Vec3 from = Normalize(fromRaw, {0.0f, 1.0f, 0.0f});
    const Vec3 to = Normalize(toRaw, {0.0f, 1.0f, 0.0f});
    const float dp = std::clamp(Dot(from, to), -1.0f, 1.0f);
    if (dp > 0.999999f) {
        return Quat::Identity();
    }
    if (dp < -0.999999f) {
        Vec3 ortho = Cross({1.0f, 0.0f, 0.0f}, from);
        if (LengthSq(ortho) < 1e-6f) ortho = Cross({0.0f, 1.0f, 0.0f}, from);
        return Quat::FromAxisAngle(Normalize(ortho), kPi);
    }
    const Vec3 c = Cross(from, to);
    const float w = 1.0f + dp;
    return Quat::Normalize({c.x, c.y, c.z, w});
}

Quat ExtractRotationFromMat4(const Mat4& m) noexcept {
    const Vec3 c0{m.m[0], m.m[1], m.m[2]};
    const Vec3 c1{m.m[4], m.m[5], m.m[6]};
    const Vec3 c2{m.m[8], m.m[9], m.m[10]};
    const float sx = std::max(Length(c0), 1e-5f);
    const float sy = std::max(Length(c1), 1e-5f);
    const float sz = std::max(Length(c2), 1e-5f);
    const Vec3 r0 = c0 / sx;
    const Vec3 r1 = c1 / sy;
    const Vec3 r2 = c2 / sz;

    const float trace = r0.x + r1.y + r2.z;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        return Quat::Normalize(
            {(r1.z - r2.y) / s, (r2.x - r0.z) / s, (r0.y - r1.x) / s, 0.25f * s});
    }
    if (r0.x > r1.y && r0.x > r2.z) {
        const float s = std::sqrt(1.0f + r0.x - r1.y - r2.z) * 2.0f;
        return Quat::Normalize(
            {0.25f * s, (r1.x + r0.y) / s, (r2.x + r0.z) / s, (r1.z - r2.y) / s});
    }
    if (r1.y > r2.z) {
        const float s = std::sqrt(1.0f + r1.y - r0.x - r2.z) * 2.0f;
        return Quat::Normalize(
            {(r1.x + r0.y) / s, 0.25f * s, (r2.y + r1.z) / s, (r2.x - r0.z) / s});
    }
    const float s = std::sqrt(1.0f + r2.z - r0.x - r1.y) * 2.0f;
    return Quat::Normalize(
        {(r2.x + r0.z) / s, (r2.y + r1.z) / s, 0.25f * s, (r0.y - r1.x) / s});
}

TwoBoneIkResult SolveTwoBoneIk(const Skeleton& skel, LocalPose& ioPose,
                               const TwoBoneIkRequest& req) {
    TwoBoneIkResult res{};
    const uint32_t boneCount = skel.GetBoneCount();
    const float w = std::clamp(req.weight, 0.0f, 1.0f);
    if (w <= 1e-5f || req.rootBone >= boneCount || req.midBone >= boneCount ||
        req.tipBone >= boneCount || ioPose.joints.size() < boneCount) {
        return res;
    }

    std::vector<Mat4> globals;
    skel.ComputeGlobalMatrices(ioPose, globals);

    const Vec3 pRoot = globals[req.rootBone].ExtractTranslation();
    const Vec3 pMid = globals[req.midBone].ExtractTranslation();
    const Vec3 pTip = globals[req.tipBone].ExtractTranslation();

    const float len1 = Length(pMid - pRoot);
    const float len2 = Length(pTip - pMid);
    if (len1 < 1e-4f || len2 < 1e-4f) return res;

    const Vec3 toTarget = req.targetModelSpace - pRoot;
    const float rawDist = Length(toTarget);
    const Vec3 dirT = (rawDist > 1e-6f) ? (toTarget / rawDist) : Normalize(pTip - pRoot);

    const float minReach = std::fabs(len1 - len2) + 1e-4f;
    const float maxReach = (len1 + len2) * std::clamp(req.maxReachRatio, 0.5f, 0.9999f);
    const float d = std::clamp(rawDist, minReach, maxReach);

    // Exact Law of Cosines for root interior angle alpha
    const float cosAlpha =
        std::clamp((len1 * len1 + d * d - len2 * len2) / std::max(2.0f * len1 * d, 1e-6f), -1.0f,
                   1.0f);
    const float sinAlpha = std::sqrt(std::max(0.0f, 1.0f - cosAlpha * cosAlpha));

    // Bend plane orthogonal to target axis oriented toward pole vector
    Vec3 poleVec = req.poleModelSpace - pRoot;
    Vec3 bendDir = poleVec - dirT * Dot(poleVec, dirT);
    if (LengthSq(bendDir) < 1e-8f) {
        const Vec3 curMidVec = pMid - pRoot;
        bendDir = curMidVec - dirT * Dot(curMidVec, dirT);
    }
    if (LengthSq(bendDir) < 1e-8f) {
        bendDir = Cross(dirT, (std::fabs(dirT.x) < 0.9f) ? Vec3{1.0f, 0.0f, 0.0f}
                                                         : Vec3{0.0f, 1.0f, 0.0f});
    }
    bendDir = Normalize(bendDir);

    // Closed-form exact model-space positions for mid & tip joints
    const Vec3 pMidDesired = pRoot + (dirT * cosAlpha + bendDir * sinAlpha) * len1;
    const Vec3 pTipDesired = pRoot + dirT * d;

    const auto& bones = skel.GetBones();

    // 1. Align upper limb (rootBone -> midBone) to pMidDesired
    {
        const Vec3 curUpperDir = Normalize(pMid - pRoot);
        const Vec3 wantUpperDir = Normalize(pMidDesired - pRoot);
        const Quat qDelta = QuatFromToRotation(curUpperDir, wantUpperDir);

        const int32_t rootParent = bones[req.rootBone].parentIndex;
        const Quat qParent = (rootParent >= 0) ? ExtractRotationFromMat4(globals[rootParent])
                                               : Quat::Identity();
        const Quat qRootGlobal = ExtractRotationFromMat4(globals[req.rootBone]);
        const Quat qRootNewGlobal = Quat::Normalize(Quat::Multiply(qDelta, qRootGlobal));
        const Quat qRootNewLocal =
            Quat::Normalize(Quat::Multiply(Quat::Conjugate(qParent), qRootNewGlobal));
        ioPose.joints[req.rootBone].rotation =
            Quat::Slerp(ioPose.joints[req.rootBone].rotation, qRootNewLocal, w);
    }

    // 2. Re-evaluate hierarchy, then align lower limb (midBone -> tipBone) to pTipDesired
    skel.ComputeGlobalMatrices(ioPose, globals);
    {
        const Vec3 pMidCur = globals[req.midBone].ExtractTranslation();
        const Vec3 pTipCur = globals[req.tipBone].ExtractTranslation();
        const Vec3 curLowerDir = Normalize(pTipCur - pMidCur);
        const Vec3 wantLowerDir = Normalize(pTipDesired - pMidCur);
        const Quat qDelta = QuatFromToRotation(curLowerDir, wantLowerDir);

        const int32_t midParent = bones[req.midBone].parentIndex;
        const Quat qParent = (midParent >= 0) ? ExtractRotationFromMat4(globals[midParent])
                                              : Quat::Identity();
        const Quat qMidGlobal = ExtractRotationFromMat4(globals[req.midBone]);
        const Quat qMidNewGlobal = Quat::Normalize(Quat::Multiply(qDelta, qMidGlobal));
        const Quat qMidNewLocal =
            Quat::Normalize(Quat::Multiply(Quat::Conjugate(qParent), qMidNewGlobal));
        ioPose.joints[req.midBone].rotation =
            Quat::Slerp(ioPose.joints[req.midBone].rotation, qMidNewLocal, w);
    }

    // 3. Measure final tip position and accuracy residual
    skel.ComputeGlobalMatrices(ioPose, globals);
    res.solved = true;
    res.finalTipModelSpace = globals[req.tipBone].ExtractTranslation();
    res.residualError = Length(res.finalTipModelSpace - req.targetModelSpace);
    return res;
}

bool SolveLookAtIk(const Skeleton& skel, LocalPose& ioPose, const LookAtIkRequest& req) {
    const uint32_t boneCount = skel.GetBoneCount();
    const float w = std::clamp(req.weight, 0.0f, 1.0f);
    if (w <= 1e-5f || req.boneIndex >= boneCount || ioPose.joints.size() < boneCount) {
        return false;
    }

    std::vector<Mat4> globals;
    skel.ComputeGlobalMatrices(ioPose, globals);

    const Vec3 bonePos = globals[req.boneIndex].ExtractTranslation();
    const Vec3 toTarget = req.targetModelSpace - bonePos;
    if (LengthSq(toTarget) < 1e-8f) return false;

    const auto& bones = skel.GetBones();
    const int32_t parentIdx = bones[req.boneIndex].parentIndex;
    const Quat qParent =
        (parentIdx >= 0) ? ExtractRotationFromMat4(globals[parentIdx]) : Quat::Identity();

    const Vec3 dirModel = Normalize(toTarget);
    const Vec3 dirLocal = Normalize(Quat::RotateVec(Quat::Conjugate(qParent), dirModel));
    const Vec3 fwd = Normalize(req.localForwardAxis, {0.0f, 0.0f, 1.0f});

    // Decompose into anatomical yaw (around +Y) and pitch relative to localForwardAxis
    const float baseYaw = std::atan2(fwd.x, fwd.z);
    const float rawYaw = std::atan2(dirLocal.x, dirLocal.z);
    float relYaw = rawYaw - baseYaw;
    while (relYaw > kPi) relYaw -= 2.0f * kPi;
    while (relYaw < -kPi) relYaw += 2.0f * kPi;

    const float maxYawRad = std::clamp(req.maxYawDeg, 0.0f, 175.0f) * (kPi / 180.0f);
    const float maxPitchRad = std::clamp(req.maxPitchDeg, 0.0f, 85.0f) * (kPi / 180.0f);
    const float horiz = std::sqrt(dirLocal.x * dirLocal.x + dirLocal.z * dirLocal.z);
    const float relPitch = std::clamp(std::atan2(dirLocal.y, std::max(horiz, 1e-5f)), -maxPitchRad,
                                      maxPitchRad);
    const float clampedYaw = baseYaw + std::clamp(relYaw, -maxYawRad, maxYawRad);

    const float cp = std::cos(relPitch);
    const Vec3 clampedDir{std::sin(clampedYaw) * cp, std::sin(relPitch), std::cos(clampedYaw) * cp};
    const Quat qTarget = QuatFromToRotation(fwd, clampedDir);

    ioPose.joints[req.boneIndex].rotation =
        Quat::Slerp(ioPose.joints[req.boneIndex].rotation, qTarget, w);
    return true;
}

FootPlacementResult SolveFootPlacementIk(const Skeleton& skel, LocalPose& ioPose,
                                         const Vec3& entityWorldPos, const Quat& entityWorldRot,
                                         const physics::PhysicsWorld& physWorld,
                                         const FootPlacementConfig& cfg) {
    FootPlacementResult out{};
    const float w = std::clamp(cfg.weight, 0.0f, 1.0f);
    const uint32_t boneCount = skel.GetBoneCount();
    if (w <= 1e-5f || cfg.footL >= boneCount || cfg.footR >= boneCount ||
        cfg.pelvisBone >= boneCount || ioPose.joints.size() < boneCount) {
        return out;
    }

    std::vector<Mat4> globals;
    skel.ComputeGlobalMatrices(ioPose, globals);

    const Quat invEntityRot = Quat::Conjugate(Quat::Normalize(entityWorldRot));
    const Vec3 footLModel = globals[cfg.footL].ExtractTranslation();
    const Vec3 footRModel = globals[cfg.footR].ExtractTranslation();
    const Vec3 footLWorld = entityWorldPos + Quat::RotateVec(entityWorldRot, footLModel);
    const Vec3 footRWorld = entityWorldPos + Quat::RotateVec(entityWorldRot, footRModel);

    auto probeFoot = [&](const Vec3& footWorld, bool& outHit, float& outDeltaY,
                         Vec3& outNormal) {
        const Vec3 origin{footWorld.x, footWorld.y + cfg.rayProbeUp, footWorld.z};
        const float maxDist = cfg.rayProbeUp + cfg.rayProbeDown;
        const auto hit =
            physWorld.Raycast(origin, {0.0f, -1.0f, 0.0f}, maxDist, cfg.groundLayerMask);
        if (hit.hit && hit.normal.y > 0.45f) {
            outHit = true;
            const float desiredWorldY = hit.point.y + cfg.footSoleOffset;
            outDeltaY =
                std::clamp(desiredWorldY - footWorld.y, -cfg.maxStepDelta, cfg.maxStepDelta);
            outNormal = hit.normal;
        } else {
            outHit = false;
            outDeltaY = 0.0f;
            outNormal = {0.0f, 1.0f, 0.0f};
        }
    };

    float deltaL = 0.0f;
    float deltaR = 0.0f;
    probeFoot(footLWorld, out.leftGrounded, deltaL, out.leftFootNormal);
    probeFoot(footRWorld, out.rightGrounded, deltaR, out.rightFootNormal);
    out.leftOffsetY = deltaL;
    out.rightOffsetY = deltaR;

    if (!out.leftGrounded && !out.rightGrounded) return out;

    // Lower pelvis slightly when one foot is lower than nominal so the lower leg never hyperextends
    float pelvisDrop = 0.0f;
    if (out.leftGrounded && out.rightGrounded) {
        pelvisDrop = std::min(0.0f, std::min(deltaL, deltaR));
    } else if (out.leftGrounded) {
        pelvisDrop = std::min(0.0f, deltaL);
    } else if (out.rightGrounded) {
        pelvisDrop = std::min(0.0f, deltaR);
    }
    pelvisDrop = std::clamp(pelvisDrop, -cfg.maxStepDelta * 0.75f, 0.0f);
    out.pelvisDropY = pelvisDrop * w;
    ioPose.joints[cfg.pelvisBone].translation.y += out.pelvisDropY;

    // Solve left & right 2-Bone leg IK toward the exact raycast ground target
    if (out.leftGrounded) {
        const Vec3 targetWorldL{footLWorld.x, footLWorld.y + deltaL, footLWorld.z};
        const Vec3 targetModelL = Quat::RotateVec(invEntityRot, targetWorldL - entityWorldPos);
        const Vec3 kneePoleL{footLModel.x, footLModel.y + 0.40f, footLModel.z + 0.85f};
        (void)SolveTwoBoneIk(skel, ioPose,
                             {cfg.thighL, cfg.shinL, cfg.footL, targetModelL, kneePoleL, w, 0.998f});
        // Tilt foot ankle slightly to match ground slope normal
        const Vec3 localNormL = Normalize(Quat::RotateVec(invEntityRot, out.leftFootNormal));
        const Quat tiltL = QuatFromToRotation({0.0f, 1.0f, 0.0f}, localNormL);
        ioPose.joints[cfg.footL].rotation =
            Quat::Slerp(ioPose.joints[cfg.footL].rotation,
                        Quat::Normalize(Quat::Multiply(tiltL, ioPose.joints[cfg.footL].rotation)),
                        w * 0.8f);
    }

    if (out.rightGrounded) {
        const Vec3 targetWorldR{footRWorld.x, footRWorld.y + deltaR, footRWorld.z};
        const Vec3 targetModelR = Quat::RotateVec(invEntityRot, targetWorldR - entityWorldPos);
        const Vec3 kneePoleR{footRModel.x, footRModel.y + 0.40f, footRModel.z + 0.85f};
        (void)SolveTwoBoneIk(
            skel, ioPose, {cfg.thighR, cfg.shinR, cfg.footR, targetModelR, kneePoleR, w, 0.998f});
        const Vec3 localNormR = Normalize(Quat::RotateVec(invEntityRot, out.rightFootNormal));
        const Quat tiltR = QuatFromToRotation({0.0f, 1.0f, 0.0f}, localNormR);
        ioPose.joints[cfg.footR].rotation =
            Quat::Slerp(ioPose.joints[cfg.footR].rotation,
                        Quat::Normalize(Quat::Multiply(tiltR, ioPose.joints[cfg.footR].rotation)),
                        w * 0.8f);
    }

    return out;
}

}  // namespace engine::animation
