#include "engine/animation/animation_system.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace engine::animation {

void AnimationSystem::Reset() {
    runtimes_.clear();
    stats_ = {};
}

EntityAnimatorRuntime& AnimationSystem::GetOrCreateRuntime(ecs::EntityId entity) {
    const uint64_t key = entity.Pack();
    auto it = runtimes_.find(key);
    if (it != runtimes_.end()) return it->second;

    EntityAnimatorRuntime rt{};
    rt.entity = entity;
    rt.skeleton.BuildHumanoidBiped();
    rt.handles = SetupHumanoidLocomotionFsm(rt.skeleton, rt.fsm);
    rt.localPose.SetFromBindPose(rt.skeleton);
    rt.skeleton.ComputeGlobalMatrices(rt.localPose, rt.globalMatrices);
    auto [inserted, ok] = runtimes_.emplace(key, std::move(rt));
    return inserted->second;
}

const EntityAnimatorRuntime* AnimationSystem::FindRuntime(ecs::EntityId entity) const noexcept {
    auto it = runtimes_.find(entity.Pack());
    return (it != runtimes_.end()) ? &it->second : nullptr;
}

EntityAnimatorRuntime* AnimationSystem::FindRuntime(ecs::EntityId entity) noexcept {
    auto it = runtimes_.find(entity.Pack());
    return (it != runtimes_.end()) ? &it->second : nullptr;
}

void AnimationSystem::Update(ecs::World& world, float dtSeconds,
                             const physics::PhysicsWorld* physWorld, EventBus* eventBus) {
    const auto t0 = std::chrono::steady_clock::now();

    // Garbage-collect runtimes for destroyed or detached entities
    for (auto it = runtimes_.begin(); it != runtimes_.end();) {
        const ecs::EntityId eid = it->second.entity;
        if (!world.IsAlive(eid) || !world.Has<ecs::AnimatorComponent>(eid)) {
            it = runtimes_.erase(it);
        } else {
            ++it;
        }
    }

    auto* animPool = world.TryGetPool<ecs::AnimatorComponent>();
    if (!animPool) {
        stats_.activeAnimators = 0u;
        stats_.ikSolvedFeet = 0u;
        stats_.lastUpdateMs = 0.0f;
        return;
    }

    uint32_t activeCount = 0u;
    uint32_t solvedFeet = 0u;

    for (ecs::EntityId eid : animPool->Entities()) {
        if (!world.IsAlive(eid)) continue;
        auto* tr = world.TryGet<ecs::TransformComponent>(eid);
        auto* anim = world.TryGet<ecs::AnimatorComponent>(eid);
        if (!tr || !anim || !anim->enabled) continue;

        ++activeCount;
        EntityAnimatorRuntime& rt = GetOrCreateRuntime(eid);

        // 1. Sync locomotion parameters from CharacterControllerComponent when enabled
        bool grounded = true;
        bool swimming = false;
        if (const auto* kcc = world.TryGet<ecs::CharacterControllerComponent>(eid)) {
            grounded = kcc->isGrounded;
            swimming = kcc->isSwimming;
            if (anim->driveFromKcc) {
                const float horizSpeed =
                    std::sqrt(kcc->velocity.x * kcc->velocity.x + kcc->velocity.z * kcc->velocity.z);
                const float blendRate = (dtSeconds > 0.0f) ? std::min(1.0f, dtSeconds * 10.0f) : 1.0f;
                anim->speedParam = Lerp(anim->speedParam, horizSpeed, blendRate);
            }
        }

        rt.fsm.SetFloat("speed", std::max(0.0f, anim->speedParam));
        rt.fsm.SetFloat("strafe", anim->strafeParam);
        rt.fsm.SetBool("grounded", grounded);
        rt.fsm.SetBool("swimming", swimming);
        rt.fsm.SetOverlayLayerTargetWeight(rt.handles.layerUpperWave, anim->upperBodyWaveWeight);

        // 2. Step FSM + 1D/2D Blend Trees + Cross-Fade + Masked Upper-Body Overlays
        const float scaledDt = std::max(dtSeconds, 0.0f) * std::max(anim->playbackSpeed, 0.0f);
        rt.fsm.Update(rt.skeleton, scaledDt, rt.localPose);

        anim->activeStateName = rt.fsm.GetCurrentStateName();
        anim->isTransitioning = rt.fsm.IsTransitioning();

        for (const auto& ev : rt.fsm.GetLastTriggeredEvents()) {
            ++anim->totalEventsFired;
            anim->lastEventName = ev.eventName;
            ++stats_.totalEventsDispatched;
            if (eventBus) {
                eventBus->Publish(AnimationEventNotification{eid, ev});
            }
        }

        // 3. Post-Process IK: Physics Raycast 2-Bone Foot Placement IK
        const Vec3 worldPos = tr->worldMatrix.ExtractTranslation();
        const Quat worldRot = ExtractRotationFromMat4(tr->worldMatrix);
        rt.lastFootIk = {};
        if (anim->enableFootIk && physWorld && anim->footIkWeight > 0.001f && grounded &&
            !swimming) {
            FootPlacementConfig fCfg{};
            fCfg.weight = std::clamp(anim->footIkWeight, 0.0f, 1.0f);
            rt.lastFootIk = SolveFootPlacementIk(rt.skeleton, rt.localPose, worldPos, worldRot,
                                                 *physWorld, fCfg);
            if (rt.lastFootIk.leftGrounded) ++solvedFeet;
            if (rt.lastFootIk.rightGrounded) ++solvedFeet;
        }
        anim->leftFootIkOffsetY = rt.lastFootIk.leftOffsetY;
        anim->rightFootIkOffsetY = rt.lastFootIk.rightOffsetY;
        anim->pelvisIkDropY = rt.lastFootIk.pelvisDropY;

        // 4. Post-Process IK: Head + Neck LookAt IK toward anim->lookAtTarget
        if (anim->enableLookAtIk && anim->lookAtWeight > 0.001f) {
            const Quat invRot = Quat::Conjugate(Quat::Normalize(worldRot));
            const Vec3 localTarget = Quat::RotateVec(invRot, anim->lookAtTarget - worldPos);
            (void)SolveLookAtIk(rt.skeleton, rt.localPose,
                                {kBoneNeck, localTarget, {0.0f, 0.0f, 1.0f}, 35.0f, 20.0f,
                                 anim->lookAtWeight * 0.40f});
            (void)SolveLookAtIk(rt.skeleton, rt.localPose,
                                {kBoneHead, localTarget, {0.0f, 0.0f, 1.0f}, 68.0f, 38.0f,
                                 anim->lookAtWeight});
        }

        // 5. Evaluate final hierarchical global matrices for all 15 bones
        rt.skeleton.ComputeGlobalMatrices(rt.localPose, rt.globalMatrices);

        // 6. Sync direct ECS children carrying BoneAttachmentComponent to evaluated bone poses
        const auto children = world.GetChildren(eid);
        for (ecs::EntityId ch : children) {
            const auto* ba = world.TryGet<ecs::BoneAttachmentComponent>(ch);
            auto* chTr = world.TryGet<ecs::TransformComponent>(ch);
            if (!ba || !chTr) continue;
            const int32_t boneIdx = rt.skeleton.FindBone(ba->boneName);
            if (boneIdx < 0 || static_cast<size_t>(boneIdx) >= rt.globalMatrices.size()) continue;

            const Mat4& bm = rt.globalMatrices[static_cast<size_t>(boneIdx)];
            const Vec3 bPos = bm.ExtractTranslation();
            const Quat bRot = ExtractRotationFromMat4(bm);
            chTr->SetPosition(bPos + Quat::RotateVec(bRot, ba->localOffset));
            chTr->SetRotation(bRot);
        }
    }

    if (activeCount > 0u) {
        (void)world.UpdateTransformHierarchy();
    }

    const auto t1 = std::chrono::steady_clock::now();
    stats_.activeAnimators = activeCount;
    stats_.ikSolvedFeet = solvedFeet;
    stats_.lastUpdateMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
}

}  // namespace engine::animation
