#include "engine/animation/procedural_humanoid.h"

#include <cmath>
#include <vector>

namespace engine::animation {

namespace {

constexpr float kTwoPi = 6.28318530718f;

Quat RotX(float rad) noexcept { return Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, rad); }
Quat RotZ(float rad) noexcept { return Quat::FromAxisAngle({0.0f, 0.0f, 1.0f}, rad); }

}  // namespace

AnimationClip MakeHumanoidIdleClip() {
    AnimationClip clip;
    clip.name = "Idle";
    clip.duration = 2.0f;
    clip.looping = true;

    constexpr int kN = 9;
    std::vector<float> times;
    std::vector<Vec3> pelvisPos;
    std::vector<Quat> chestRot, armL, armR, foreL, foreR;
    for (int i = 0; i < kN; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kN - 1);
        const float phase = u * kTwoPi;
        times.push_back(u * clip.duration);
        pelvisPos.push_back({0.0f, 0.04f + 0.015f * std::sin(phase), 0.0f});
        chestRot.push_back(RotX(0.03f * std::sin(phase)));
        armL.push_back(Quat::Multiply(RotZ(0.10f + 0.03f * std::sin(phase)), RotX(0.05f)));
        armR.push_back(Quat::Multiply(RotZ(-0.10f - 0.03f * std::sin(phase)), RotX(0.05f)));
        foreL.push_back(RotX(-0.18f));
        foreR.push_back(RotX(-0.18f));
    }
    clip.AddTranslationTrack(kBonePelvis, times, pelvisPos);
    clip.AddRotationTrack(kBoneChest, times, chestRot);
    clip.AddRotationTrack(kBoneUpperArmL, times, armL);
    clip.AddRotationTrack(kBoneUpperArmR, times, armR);
    clip.AddRotationTrack(kBoneForeArmL, times, foreL);
    clip.AddRotationTrack(kBoneForeArmR, times, foreR);
    return clip;
}

AnimationClip MakeHumanoidWalkClip() {
    AnimationClip clip;
    clip.name = "Walk";
    clip.duration = 0.88f;
    clip.looping = true;

    constexpr int kN = 13;
    std::vector<float> times;
    std::vector<Vec3> pelvisPos;
    std::vector<Quat> spineRot, thighL, shinL, thighR, shinR, armL, foreL, armR, foreR;

    for (int i = 0; i < kN; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kN - 1);
        const float ph = u * kTwoPi;
        times.push_back(u * clip.duration);

        const float bob = 0.035f * std::abs(std::sin(ph));
        pelvisPos.push_back({0.0f, 0.03f + bob, 0.0f});
        spineRot.push_back(
            Quat::Multiply(RotX(0.08f), Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, 0.09f * std::sin(ph))));

        const float swingL = 0.48f * std::sin(ph);
        const float swingR = -swingL;
        const float kneeL = std::max(0.0f, std::cos(ph)) * 0.58f + 0.08f;
        const float kneeR = std::max(0.0f, -std::cos(ph)) * 0.58f + 0.08f;

        // Note: negative X rotation swings leg forward (+Z), positive X bends knee backward (-Z)
        thighL.push_back(RotX(-swingL));
        shinL.push_back(RotX(kneeL));
        thighR.push_back(RotX(-swingR));
        shinR.push_back(RotX(kneeR));

        // Opposite arm swing for natural bipedal counter-rotation
        armL.push_back(Quat::Multiply(RotZ(0.08f), RotX(swingL * 0.85f)));
        foreL.push_back(RotX(-0.32f - 0.18f * std::max(0.0f, -swingL)));
        armR.push_back(Quat::Multiply(RotZ(-0.08f), RotX(swingR * 0.85f)));
        foreR.push_back(RotX(-0.32f - 0.18f * std::max(0.0f, -swingR)));
    }

    clip.AddTranslationTrack(kBonePelvis, times, pelvisPos);
    clip.AddRotationTrack(kBoneSpine, times, spineRot);
    clip.AddRotationTrack(kBoneThighL, times, thighL);
    clip.AddRotationTrack(kBoneShinL, times, shinL);
    clip.AddRotationTrack(kBoneThighR, times, thighR);
    clip.AddRotationTrack(kBoneShinR, times, shinR);
    clip.AddRotationTrack(kBoneUpperArmL, times, armL);
    clip.AddRotationTrack(kBoneForeArmL, times, foreL);
    clip.AddRotationTrack(kBoneUpperArmR, times, armR);
    clip.AddRotationTrack(kBoneForeArmR, times, foreR);

    clip.AddEvent(0.25f, "FootstepL", 1);
    clip.AddEvent(0.75f, "FootstepR", 2);
    return clip;
}

AnimationClip MakeHumanoidRunClip() {
    AnimationClip clip;
    clip.name = "Run";
    clip.duration = 0.54f;
    clip.looping = true;

    constexpr int kN = 13;
    std::vector<float> times;
    std::vector<Vec3> pelvisPos;
    std::vector<Quat> spineRot, thighL, shinL, thighR, shinR, armL, foreL, armR, foreR;

    for (int i = 0; i < kN; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kN - 1);
        const float ph = u * kTwoPi;
        times.push_back(u * clip.duration);

        const float bob = 0.075f * std::abs(std::sin(ph));
        pelvisPos.push_back({0.0f, 0.01f + bob, 0.0f});
        spineRot.push_back(
            Quat::Multiply(RotX(0.22f), Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, 0.16f * std::sin(ph))));

        const float swingL = 0.92f * std::sin(ph);
        const float swingR = -swingL;
        const float kneeL = std::max(0.0f, std::cos(ph)) * 1.15f + 0.18f;
        const float kneeR = std::max(0.0f, -std::cos(ph)) * 1.15f + 0.18f;

        thighL.push_back(RotX(-swingL));
        shinL.push_back(RotX(kneeL));
        thighR.push_back(RotX(-swingR));
        shinR.push_back(RotX(kneeR));

        armL.push_back(Quat::Multiply(RotZ(0.14f), RotX(swingL * 1.05f)));
        foreL.push_back(RotX(-1.05f));
        armR.push_back(Quat::Multiply(RotZ(-0.14f), RotX(swingR * 1.05f)));
        foreR.push_back(RotX(-1.05f));
    }

    clip.AddTranslationTrack(kBonePelvis, times, pelvisPos);
    clip.AddRotationTrack(kBoneSpine, times, spineRot);
    clip.AddRotationTrack(kBoneThighL, times, thighL);
    clip.AddRotationTrack(kBoneShinL, times, shinL);
    clip.AddRotationTrack(kBoneThighR, times, thighR);
    clip.AddRotationTrack(kBoneShinR, times, shinR);
    clip.AddRotationTrack(kBoneUpperArmL, times, armL);
    clip.AddRotationTrack(kBoneForeArmL, times, foreL);
    clip.AddRotationTrack(kBoneUpperArmR, times, armR);
    clip.AddRotationTrack(kBoneForeArmR, times, foreR);

    clip.AddEvent(0.25f, "FootstepL", 1);
    clip.AddEvent(0.75f, "FootstepR", 2);
    return clip;
}

AnimationClip MakeHumanoidJumpClip() {
    AnimationClip clip;
    clip.name = "Jump";
    clip.duration = 0.70f;
    clip.looping = true;

    std::vector<float> times{0.0f, 0.35f, 0.70f};
    clip.AddTranslationTrack(kBonePelvis, times,
                             {{0.0f, 0.08f, 0.0f}, {0.0f, 0.12f, 0.0f}, {0.0f, 0.08f, 0.0f}});
    clip.AddRotationTrack(kBoneSpine, times, {RotX(0.14f), RotX(0.18f), RotX(0.14f)});
    clip.AddRotationTrack(kBoneThighL, times, {RotX(-0.62f), RotX(-0.78f), RotX(-0.62f)});
    clip.AddRotationTrack(kBoneShinL, times, {RotX(0.95f), RotX(1.10f), RotX(0.95f)});
    clip.AddRotationTrack(kBoneThighR, times, {RotX(-0.28f), RotX(-0.42f), RotX(-0.28f)});
    clip.AddRotationTrack(kBoneShinR, times, {RotX(0.55f), RotX(0.72f), RotX(0.55f)});
    clip.AddRotationTrack(kBoneUpperArmL, times,
                          {Quat::Multiply(RotZ(0.75f), RotX(-1.35f)),
                           Quat::Multiply(RotZ(0.85f), RotX(-1.55f)),
                           Quat::Multiply(RotZ(0.75f), RotX(-1.35f))});
    clip.AddRotationTrack(kBoneUpperArmR, times,
                          {Quat::Multiply(RotZ(-0.75f), RotX(-1.35f)),
                           Quat::Multiply(RotZ(-0.85f), RotX(-1.55f)),
                           Quat::Multiply(RotZ(-0.75f), RotX(-1.35f))});
    return clip;
}

AnimationClip MakeHumanoidSwimClip() {
    AnimationClip clip;
    clip.name = "Swim";
    clip.duration = 1.0f;
    clip.looping = true;

    constexpr int kN = 9;
    std::vector<float> times;
    std::vector<Quat> spineRot, armL, armR, thighL, thighR;
    for (int i = 0; i < kN; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kN - 1);
        const float ph = u * kTwoPi;
        times.push_back(u * clip.duration);
        spineRot.push_back(RotX(0.45f + 0.08f * std::sin(ph)));
        armL.push_back(Quat::Multiply(RotZ(0.65f + 0.35f * std::sin(ph)), RotX(-1.15f + 0.75f * std::cos(ph))));
        armR.push_back(Quat::Multiply(RotZ(-0.65f - 0.35f * std::sin(ph)), RotX(-1.15f - 0.75f * std::cos(ph))));
        thighL.push_back(RotX(0.25f + 0.38f * std::sin(ph * 2.0f)));
        thighR.push_back(RotX(0.25f - 0.38f * std::sin(ph * 2.0f)));
    }
    clip.AddRotationTrack(kBoneSpine, times, spineRot);
    clip.AddRotationTrack(kBoneUpperArmL, times, armL);
    clip.AddRotationTrack(kBoneUpperArmR, times, armR);
    clip.AddRotationTrack(kBoneThighL, times, thighL);
    clip.AddRotationTrack(kBoneThighR, times, thighR);
    clip.AddEvent(0.50f, "SwimStroke", 3);
    return clip;
}

AnimationClip MakeHumanoidWaveClip() {
    AnimationClip clip;
    clip.name = "UpperBodyWave";
    clip.duration = 0.90f;
    clip.looping = true;

    constexpr int kN = 9;
    std::vector<float> times;
    std::vector<Quat> chestRot, armR, foreR;
    for (int i = 0; i < kN; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kN - 1);
        const float ph = u * kTwoPi;
        times.push_back(u * clip.duration);
        chestRot.push_back(RotZ(-0.08f + 0.06f * std::sin(ph)));
        // Raise right arm overhead and wave side-to-side
        armR.push_back(Quat::Multiply(RotZ(-2.45f + 0.35f * std::sin(ph)), RotX(-0.22f)));
        foreR.push_back(RotZ(-0.45f + 0.55f * std::sin(ph)));
    }
    clip.AddRotationTrack(kBoneChest, times, chestRot);
    clip.AddRotationTrack(kBoneUpperArmR, times, armR);
    clip.AddRotationTrack(kBoneForeArmR, times, foreR);
    clip.AddEvent(0.50f, "WaveApex", 4);
    return clip;
}

HumanoidFsmHandles SetupHumanoidLocomotionFsm(const Skeleton& skel,
                                              AnimationStateMachine& outFsm) {
    outFsm.Clear();
    HumanoidFsmHandles h{};
    h.clipIdle = outFsm.AddClip(MakeHumanoidIdleClip());
    h.clipWalk = outFsm.AddClip(MakeHumanoidWalkClip());
    h.clipRun = outFsm.AddClip(MakeHumanoidRunClip());
    h.clipJump = outFsm.AddClip(MakeHumanoidJumpClip());
    h.clipSwim = outFsm.AddClip(MakeHumanoidSwimClip());
    h.clipWave = outFsm.AddClip(MakeHumanoidWaveClip());

    BlendTree1D locoTree;
    locoTree.paramName = "speed";
    locoTree.AddSample(0.0f, h.clipIdle, 1.0f);
    locoTree.AddSample(3.2f, h.clipWalk, 1.0f);
    locoTree.AddSample(6.8f, h.clipRun, 1.15f);

    h.stateLocomotion = outFsm.AddBlend1DState("Locomotion", std::move(locoTree), 1.0f);
    h.stateJump = outFsm.AddClipState("Jump", h.clipJump, 1.0f, true);
    h.stateSwim = outFsm.AddClipState("Swim", h.clipSwim, 1.0f, true);

    outFsm.SetInitialState(h.stateLocomotion);
    outFsm.SetFloat("speed", 0.0f);
    outFsm.SetBool("grounded", true);
    outFsm.SetBool("swimming", false);

    // Smooth cross-fade state transitions
    outFsm.AddTransition(static_cast<int32_t>(h.stateLocomotion), h.stateJump, 0.14f,
                         [](const AnimationStateMachine& fsm) {
                             return !fsm.GetBool("grounded", true) &&
                                    !fsm.GetBool("swimming", false);
                         });
    outFsm.AddTransition(static_cast<int32_t>(h.stateJump), h.stateLocomotion, 0.16f,
                         [](const AnimationStateMachine& fsm) {
                             return fsm.GetBool("grounded", false) &&
                                    !fsm.GetBool("swimming", false);
                         });
    outFsm.AddTransition(AnimTransition::kAnyState, h.stateSwim, 0.22f,
                         [](const AnimationStateMachine& fsm) {
                             return fsm.GetBool("swimming", false);
                         });
    outFsm.AddTransition(static_cast<int32_t>(h.stateSwim), h.stateLocomotion, 0.22f,
                         [](const AnimationStateMachine& fsm) {
                             return !fsm.GetBool("swimming", false) &&
                                    fsm.GetBool("grounded", false);
                         });
    outFsm.AddTransition(static_cast<int32_t>(h.stateSwim), h.stateJump, 0.18f,
                         [](const AnimationStateMachine& fsm) {
                             return !fsm.GetBool("swimming", false) &&
                                    !fsm.GetBool("grounded", true);
                         });

    // Masked Upper-Body Wave overlay (strictly Chest + Arms, leaving legs & Foot IK untouched!)
    BoneMask upperMask;
    upperMask.Resize(skel.GetBoneCount(), 0.0f);
    skel.FillSubtreeMask(upperMask, kBoneChest, 1.0f);
    h.layerUpperWave = outFsm.AddOverlayLayer("UpperBodyWave", h.clipWave, std::move(upperMask),
                                              true, 5.5f);
    return h;
}

}  // namespace engine::animation
