#pragma once

#include <cstdint>

#include "engine/animation/blend_tree.h"
#include "engine/animation/pose.h"

namespace engine::animation {

struct HumanoidFsmHandles {
    uint32_t clipIdle = 0u;
    uint32_t clipWalk = 1u;
    uint32_t clipRun = 2u;
    uint32_t clipJump = 3u;
    uint32_t clipSwim = 4u;
    uint32_t clipWave = 5u;

    uint32_t stateLocomotion = 0u;
    uint32_t stateJump = 1u;
    uint32_t stateSwim = 2u;

    uint32_t layerUpperWave = 0u;
};

// Procedural 15-bone humanoid clips (with FootstepL/FootstepR/WaveApex animation events)
AnimationClip MakeHumanoidIdleClip();
AnimationClip MakeHumanoidWalkClip();
AnimationClip MakeHumanoidRunClip();
AnimationClip MakeHumanoidJumpClip();
AnimationClip MakeHumanoidSwimClip();
AnimationClip MakeHumanoidWaveClip();

// Builds a complete Idle/Walk/Run 1D BlendTree + Jump/Swim FSM + Upper-Body Masked Wave layer
HumanoidFsmHandles SetupHumanoidLocomotionFsm(const Skeleton& skel, AnimationStateMachine& outFsm);

}  // namespace engine::animation
