#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine/core/math.h"
#include "engine/renderer/assets/gltf_loader.h"
#include "engine/renderer/scene/fps_camera.h"

namespace engine::animation {

// Compact TRS transform for a single bone in parent-local space
struct JointTransform {
    Vec3 translation{0.0f, 0.0f, 0.0f};
    Quat rotation = Quat::Identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};

    static JointTransform Identity() noexcept { return JointTransform{}; }

    Mat4 ToMat4() const noexcept { return Mat4::FromTRS(translation, rotation, scale); }

    static JointTransform Blend(const JointTransform& a, const JointTransform& b,
                                float t) noexcept {
        const float w = std::clamp(t, 0.0f, 1.0f);
        return {
            Lerp(a.translation, b.translation, w),
            Quat::Slerp(a.rotation, b.rotation, w),
            Lerp(a.scale, b.scale, w),
        };
    }
};

// Standard bone index layout for XTEngine's built-in 15-bone articulated humanoid rig
enum HumanoidBone : uint32_t {
    kBonePelvis = 0u,
    kBoneSpine = 1u,
    kBoneChest = 2u,
    kBoneNeck = 3u,
    kBoneHead = 4u,
    kBoneUpperArmL = 5u,
    kBoneForeArmL = 6u,
    kBoneUpperArmR = 7u,
    kBoneForeArmR = 8u,
    kBoneThighL = 9u,
    kBoneShinL = 10u,
    kBoneFootL = 11u,
    kBoneThighR = 12u,
    kBoneShinR = 13u,
    kBoneFootR = 14u,
    kHumanoidBoneCount = 15u,
};

struct SkeletonBone {
    std::string name;
    int32_t parentIndex = -1;
    std::vector<uint32_t> children;
    JointTransform bindLocal{};
    bool hasBindMatrix = false;
    Mat4 bindMatrix = Mat4::Identity();
};

struct SkinBinding {
    std::string name;
    std::vector<uint32_t> jointBoneIndices;
    std::vector<Mat4> inverseBindMatrices;
};

struct LocalPose;

// Per-bone blend weight mask [0..1] for layered animation overlays (e.g. upper-body wave/aim)
struct BoneMask {
    std::vector<float> weights;

    void Resize(uint32_t boneCount, float defaultWeight = 0.0f) {
        weights.assign(boneCount, std::clamp(defaultWeight, 0.0f, 1.0f));
    }
    void SetBone(uint32_t boneIdx, float w) {
        if (boneIdx < weights.size()) weights[boneIdx] = std::clamp(w, 0.0f, 1.0f);
    }
    float GetWeight(uint32_t boneIdx) const noexcept {
        return (boneIdx < weights.size()) ? weights[boneIdx] : 0.0f;
    }
};

// E5: Hierarchical skeleton supporting both glTF 2.0 skinned rigs (M13 GPU Compute Skinning)
// and procedural articulated ECS humanoid rigs.
class Skeleton {
public:
    Skeleton() = default;

    void Clear();

    // Imports exact node hierarchy, bind transforms, and skin IBMs from a loaded glTF 2.0 asset
    void BuildFromGltfAsset(const renderer::assets::LoadedSceneAsset& asset);

    // Builds XTEngine's built-in 15-bone bipedal humanoid skeleton (standing height ~1.68m, feet at y=-0.78m)
    void BuildHumanoidBiped();

    uint32_t GetBoneCount() const noexcept { return static_cast<uint32_t>(bones_.size()); }
    uint32_t GetTotalPaletteCount() const noexcept { return totalPaletteCount_; }
    const std::vector<SkeletonBone>& GetBones() const noexcept { return bones_; }
    const std::vector<uint32_t>& GetRootBones() const noexcept { return rootBones_; }
    const std::vector<SkinBinding>& GetSkins() const noexcept { return skins_; }

    int32_t FindBone(std::string_view name) const noexcept;

    // Fills BoneMask with `weight` for rootBone and all its descendants
    void FillSubtreeMask(BoneMask& mask, uint32_t rootBone, float weight) const;

    // Evaluates hierarchical model-space global matrices from a LocalPose
    void ComputeGlobalMatrices(const LocalPose& pose, std::vector<Mat4>& outGlobals) const;

    // Converts model-space global matrices into the exact M13 GPU SkinningPass bone palette layout
    void BuildSkinPalette(const std::vector<Mat4>& globals,
                          std::vector<renderer::scene::Mat4>& outPalette) const;

private:
    void EvalSubtree(uint32_t boneIdx, const Mat4& parentMat, const LocalPose& pose,
                     std::vector<Mat4>& outGlobals) const;

    std::vector<SkeletonBone> bones_;
    std::vector<uint32_t> rootBones_;
    std::vector<SkinBinding> skins_;
    uint32_t totalPaletteCount_ = 1u;
};

// Compact per-bone local TRS pose buffer
struct LocalPose {
    std::vector<JointTransform> joints;

    void Resize(uint32_t count) { joints.resize(count, JointTransform::Identity()); }
    uint32_t Size() const noexcept { return static_cast<uint32_t>(joints.size()); }
    void SetFromBindPose(const Skeleton& skel);

    // Full-skeleton TRS + shortest-arc SLERP blend
    static void Blend(const LocalPose& a, const LocalPose& b, float weight, LocalPose& out);

    // Masked layered blend: per-bone alpha = clamp(mask.GetWeight(i) * layerWeight, 0, 1)
    static void BlendMasked(const LocalPose& base, const LocalPose& overlay, const BoneMask& mask,
                            float layerWeight, LocalPose& out);

    // Additive blend: out = base + weight * (additive - reference)
    static void BlendAdditive(const LocalPose& base, const LocalPose& additive,
                              const LocalPose& reference, float weight, LocalPose& out);
};

struct AnimEvent {
    float normalizedTime = 0.0f;  // [0..1)
    std::string name;
    int32_t payload = 0;
};

struct TriggeredAnimEvent {
    std::string clipName;
    std::string eventName;
    int32_t payload = 0;
    float normalizedTime = 0.0f;
};

enum class TrackPath : uint8_t {
    Translation = 0u,
    Rotation = 1u,
    Scale = 2u,
};

struct AnimationTrack {
    uint32_t boneIndex = 0u;
    TrackPath path = TrackPath::Rotation;
    renderer::assets::AnimationInterpolation interpolation =
        renderer::assets::AnimationInterpolation::Linear;
    std::vector<float> timestamps;
    // Packed floats matching glTF layout (Linear/Step: 3 or 4 per key; CubicSpline: 3x components)
    std::vector<float> values;
};

// Keyframe animation clip supporting STEP, LINEAR (SLERP), CUBICSPLINE and normalized event frames
class AnimationClip {
public:
    std::string name = "Clip";
    float duration = 1.0f;
    bool looping = true;
    std::vector<AnimationTrack> tracks;
    std::vector<AnimEvent> events;

    static AnimationClip FromGltfClip(const renderer::assets::LoadedAnimationClip& gltfClip);

    // Convenience builders for procedural keyframes
    void AddTranslationTrack(uint32_t boneIdx, std::vector<float> times,
                             std::vector<Vec3> positions);
    void AddRotationTrack(uint32_t boneIdx, std::vector<float> times, std::vector<Quat> rotations);
    void AddScaleTrack(uint32_t boneIdx, std::vector<float> times, std::vector<Vec3> scales);
    void AddEvent(float normalizedTime, std::string eventName, int32_t payload = 0);

    // Samples clip at timeSec onto outPose (initializes untouched bones from skeleton bind pose)
    void SamplePose(const Skeleton& skel, float timeSec, LocalPose& outPose) const;

    // Appends events crossed between prevNormTime and currNormTime (handles loop wrap-around!)
    void CollectTriggeredEvents(float prevNormTime, float currNormTime, bool wrapped,
                                std::vector<TriggeredAnimEvent>& outEvents) const;
};

}  // namespace engine::animation
