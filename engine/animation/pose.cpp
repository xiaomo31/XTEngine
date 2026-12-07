#include "engine/animation/pose.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::animation {

namespace {

void SampleTrackValues(const AnimationTrack& track, float timeSec, uint32_t comps, bool isQuat,
                       float* outVals) noexcept {
    const size_t keyCount = track.timestamps.size();
    if (keyCount == 0u || track.values.empty()) return;

    const bool isCubic =
        (track.interpolation == renderer::assets::AnimationInterpolation::CubicSpline);
    const size_t elemStride = isCubic ? (3u * comps) : comps;
    auto keyPtr = [&](size_t keyIdx, size_t subOff = 0u) -> const float* {
        const size_t idx = keyIdx * elemStride + subOff;
        if (idx + comps > track.values.size()) return nullptr;
        return track.values.data() + idx;
    };

    if (keyCount == 1u || timeSec <= track.timestamps.front()) {
        const float* p = keyPtr(0u, isCubic ? comps : 0u);
        if (p) std::memcpy(outVals, p, comps * sizeof(float));
        return;
    }
    if (timeSec >= track.timestamps.back()) {
        const float* p = keyPtr(keyCount - 1u, isCubic ? comps : 0u);
        if (p) std::memcpy(outVals, p, comps * sizeof(float));
        return;
    }

    auto it = std::upper_bound(track.timestamps.begin(), track.timestamps.end(), timeSec);
    size_t k1 = static_cast<size_t>(it - track.timestamps.begin());
    if (k1 == 0u) k1 = 1u;
    if (k1 >= keyCount) k1 = keyCount - 1u;
    const size_t k0 = k1 - 1u;

    const float t0 = track.timestamps[k0];
    const float t1 = track.timestamps[k1];
    const float dt = std::max(t1 - t0, 1e-6f);
    const float u = std::clamp((timeSec - t0) / dt, 0.0f, 1.0f);

    if (track.interpolation == renderer::assets::AnimationInterpolation::Step) {
        const float* p0 = keyPtr(k0, 0u);
        if (p0) std::memcpy(outVals, p0, comps * sizeof(float));
        return;
    }

    if (isCubic) {
        const float* v0 = keyPtr(k0, comps);
        const float* b0 = keyPtr(k0, comps * 2u);
        const float* a1 = keyPtr(k1, 0u);
        const float* v1 = keyPtr(k1, comps);
        if (!v0 || !b0 || !a1 || !v1) return;
        const float u2 = u * u;
        const float u3 = u2 * u;
        const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
        const float h10 = (u3 - 2.0f * u2 + u) * dt;
        const float h01 = -2.0f * u3 + 3.0f * u2;
        const float h11 = (u3 - u2) * dt;
        for (uint32_t c = 0u; c < comps; ++c) {
            outVals[c] = h00 * v0[c] + h10 * b0[c] + h01 * v1[c] + h11 * a1[c];
        }
        if (isQuat && comps == 4u) {
            const Quat q = Quat::Normalize({outVals[0], outVals[1], outVals[2], outVals[3]});
            outVals[0] = q.x;
            outVals[1] = q.y;
            outVals[2] = q.z;
            outVals[3] = q.w;
        }
        return;
    }

    const float* p0 = keyPtr(k0, 0u);
    const float* p1 = keyPtr(k1, 0u);
    if (!p0 || !p1) return;
    if (isQuat && comps == 4u) {
        const Quat qa{p0[0], p0[1], p0[2], p0[3]};
        const Quat qb{p1[0], p1[1], p1[2], p1[3]};
        const Quat q = Quat::Slerp(qa, qb, u);
        outVals[0] = q.x;
        outVals[1] = q.y;
        outVals[2] = q.z;
        outVals[3] = q.w;
    } else {
        for (uint32_t c = 0u; c < comps; ++c) {
            outVals[c] = p0[c] + (p1[c] - p0[c]) * u;
        }
    }
}

}  // namespace

void Skeleton::Clear() {
    bones_.clear();
    rootBones_.clear();
    skins_.clear();
    totalPaletteCount_ = 1u;
}

void Skeleton::BuildFromGltfAsset(const renderer::assets::LoadedSceneAsset& asset) {
    Clear();
    bones_.reserve(asset.nodes.size());
    for (const auto& n : asset.nodes) {
        SkeletonBone b{};
        b.name = n.name;
        b.parentIndex = n.parentIndex;
        b.children = n.children;
        b.bindLocal.translation = {n.translation[0], n.translation[1], n.translation[2]};
        b.bindLocal.rotation =
            Quat::Normalize({n.rotation[0], n.rotation[1], n.rotation[2], n.rotation[3]});
        b.bindLocal.scale = {n.scale[0], n.scale[1], n.scale[2]};
        b.hasBindMatrix = n.hasMatrix;
        std::memcpy(b.bindMatrix.m, n.matrix, sizeof(b.bindMatrix.m));
        bones_.push_back(std::move(b));
    }

    rootBones_ = asset.rootNodes;
    if (rootBones_.empty()) {
        for (size_t i = 0; i < bones_.size(); ++i) {
            if (bones_[i].parentIndex < 0) rootBones_.push_back(static_cast<uint32_t>(i));
        }
    }

    uint32_t total = static_cast<uint32_t>(bones_.size());
    skins_.reserve(asset.skins.size());
    for (const auto& s : asset.skins) {
        SkinBinding sb{};
        sb.name = s.name;
        sb.jointBoneIndices = s.jointNodeIndices;
        sb.inverseBindMatrices.resize(s.inverseBindMatrices.size(), Mat4::Identity());
        for (size_t j = 0; j < s.inverseBindMatrices.size(); ++j) {
            std::memcpy(sb.inverseBindMatrices[j].m, s.inverseBindMatrices[j].data(),
                        sizeof(Mat4::m));
        }
        total += static_cast<uint32_t>(sb.jointBoneIndices.size());
        skins_.push_back(std::move(sb));
    }
    totalPaletteCount_ = std::max<uint32_t>(1u, total);
}

void Skeleton::BuildHumanoidBiped() {
    Clear();
    bones_.resize(kHumanoidBoneCount);

    auto setup = [&](uint32_t idx, const char* name, int32_t parent, const Vec3& offset) {
        bones_[idx].name = name;
        bones_[idx].parentIndex = parent;
        bones_[idx].bindLocal = {offset, Quat::Identity(), {1.0f, 1.0f, 1.0f}};
        if (parent >= 0) {
            bones_[static_cast<size_t>(parent)].children.push_back(idx);
        }
    };

    // Coordinate origin matches KCC capsule center (feet rest at y = -0.78m, head top ~ +0.86m)
    setup(kBonePelvis, "Pelvis", -1, {0.0f, 0.04f, 0.0f});
    setup(kBoneSpine, "Spine", static_cast<int32_t>(kBonePelvis), {0.0f, 0.22f, 0.0f});
    setup(kBoneChest, "Chest", static_cast<int32_t>(kBoneSpine), {0.0f, 0.24f, 0.0f});
    setup(kBoneNeck, "Neck", static_cast<int32_t>(kBoneChest), {0.0f, 0.16f, 0.0f});
    setup(kBoneHead, "Head", static_cast<int32_t>(kBoneNeck), {0.0f, 0.14f, 0.0f});

    setup(kBoneUpperArmL, "UpperArmL", static_cast<int32_t>(kBoneChest), {-0.28f, 0.06f, 0.0f});
    setup(kBoneForeArmL, "ForeArmL", static_cast<int32_t>(kBoneUpperArmL), {0.0f, -0.30f, 0.0f});

    setup(kBoneUpperArmR, "UpperArmR", static_cast<int32_t>(kBoneChest), {0.28f, 0.06f, 0.0f});
    setup(kBoneForeArmR, "ForeArmR", static_cast<int32_t>(kBoneUpperArmR), {0.0f, -0.30f, 0.0f});

    // Legs: Pelvis(0.04) -> Thigh(-0.04 -> y=0.00) -> Shin(-0.39 -> y=-0.39) -> Foot(-0.39 -> y=-0.78)
    setup(kBoneThighL, "ThighL", static_cast<int32_t>(kBonePelvis), {-0.14f, -0.04f, 0.0f});
    setup(kBoneShinL, "ShinL", static_cast<int32_t>(kBoneThighL), {0.0f, -0.39f, 0.0f});
    setup(kBoneFootL, "FootL", static_cast<int32_t>(kBoneShinL), {0.0f, -0.39f, 0.0f});

    setup(kBoneThighR, "ThighR", static_cast<int32_t>(kBonePelvis), {0.14f, -0.04f, 0.0f});
    setup(kBoneShinR, "ShinR", static_cast<int32_t>(kBoneThighR), {0.0f, -0.39f, 0.0f});
    setup(kBoneFootR, "FootR", static_cast<int32_t>(kBoneShinR), {0.0f, -0.39f, 0.0f});

    rootBones_.push_back(kBonePelvis);
    totalPaletteCount_ = kHumanoidBoneCount;
}

int32_t Skeleton::FindBone(std::string_view name) const noexcept {
    for (size_t i = 0; i < bones_.size(); ++i) {
        if (bones_[i].name == name) return static_cast<int32_t>(i);
    }
    return -1;
}

void Skeleton::FillSubtreeMask(BoneMask& mask, uint32_t rootBone, float weight) const {
    if (mask.weights.size() < bones_.size()) {
        mask.weights.resize(bones_.size(), 0.0f);
    }
    if (rootBone >= bones_.size()) return;
    std::vector<uint32_t> stack{rootBone};
    while (!stack.empty()) {
        const uint32_t cur = stack.back();
        stack.pop_back();
        mask.SetBone(cur, weight);
        for (uint32_t ch : bones_[cur].children) {
            if (ch < bones_.size()) stack.push_back(ch);
        }
    }
}

void Skeleton::EvalSubtree(uint32_t boneIdx, const Mat4& parentMat, const LocalPose& pose,
                           std::vector<Mat4>& outGlobals) const {
    if (boneIdx >= bones_.size()) return;
    Mat4 localMat = Mat4::Identity();
    if (boneIdx < pose.joints.size()) {
        localMat = pose.joints[boneIdx].ToMat4();
    } else if (bones_[boneIdx].hasBindMatrix) {
        localMat = bones_[boneIdx].bindMatrix;
    } else {
        localMat = bones_[boneIdx].bindLocal.ToMat4();
    }
    const Mat4 worldMat = Mat4::Multiply(parentMat, localMat);
    outGlobals[boneIdx] = worldMat;
    for (uint32_t ch : bones_[boneIdx].children) {
        EvalSubtree(ch, worldMat, pose, outGlobals);
    }
}

void Skeleton::ComputeGlobalMatrices(const LocalPose& pose, std::vector<Mat4>& outGlobals) const {
    outGlobals.assign(bones_.size(), Mat4::Identity());
    const Mat4 id = Mat4::Identity();
    for (uint32_t root : rootBones_) {
        EvalSubtree(root, id, pose, outGlobals);
    }
}

void Skeleton::BuildSkinPalette(const std::vector<Mat4>& globals,
                                std::vector<renderer::scene::Mat4>& outPalette) const {
    outPalette.assign(std::max<uint32_t>(1u, totalPaletteCount_),
                      renderer::scene::Mat4::Identity());

    auto copyMat = [](const Mat4& src) -> renderer::scene::Mat4 {
        renderer::scene::Mat4 dst{};
        std::memcpy(dst.m, src.m, sizeof(dst.m));
        return dst;
    };

    const size_t nNodes = std::min(bones_.size(), globals.size());
    for (size_t i = 0; i < nNodes; ++i) {
        outPalette[i] = copyMat(globals[i]);
    }

    size_t cursor = bones_.size();
    const Mat4 id = Mat4::Identity();
    for (const auto& skin : skins_) {
        for (size_t j = 0; j < skin.jointBoneIndices.size(); ++j) {
            const uint32_t bIdx = skin.jointBoneIndices[j];
            const Mat4& jGlobal = (bIdx < globals.size()) ? globals[bIdx] : id;
            const Mat4& ibm =
                (j < skin.inverseBindMatrices.size()) ? skin.inverseBindMatrices[j] : id;
            if (cursor < outPalette.size()) {
                outPalette[cursor++] = copyMat(Mat4::Multiply(jGlobal, ibm));
            }
        }
    }
}

void LocalPose::SetFromBindPose(const Skeleton& skel) {
    const auto& bones = skel.GetBones();
    joints.resize(bones.size());
    for (size_t i = 0; i < bones.size(); ++i) {
        joints[i] = bones[i].bindLocal;
    }
}

void LocalPose::Blend(const LocalPose& a, const LocalPose& b, float weight, LocalPose& out) {
    const float w = std::clamp(weight, 0.0f, 1.0f);
    const size_t n = std::min(a.joints.size(), b.joints.size());
    out.joints.resize(n);
    for (size_t i = 0; i < n; ++i) {
        out.joints[i] = JointTransform::Blend(a.joints[i], b.joints[i], w);
    }
}

void LocalPose::BlendMasked(const LocalPose& base, const LocalPose& overlay, const BoneMask& mask,
                            float layerWeight, LocalPose& out) {
    const float lw = std::clamp(layerWeight, 0.0f, 1.0f);
    const size_t n = std::min(base.joints.size(), overlay.joints.size());
    out.joints.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const float w = std::clamp(mask.GetWeight(static_cast<uint32_t>(i)) * lw, 0.0f, 1.0f);
        if (w <= 1e-5f) {
            out.joints[i] = base.joints[i];
        } else if (w >= 1.0f - 1e-5f) {
            out.joints[i] = overlay.joints[i];
        } else {
            out.joints[i] = JointTransform::Blend(base.joints[i], overlay.joints[i], w);
        }
    }
}

void LocalPose::BlendAdditive(const LocalPose& base, const LocalPose& additive,
                              const LocalPose& reference, float weight, LocalPose& out) {
    const float w = std::clamp(weight, 0.0f, 1.0f);
    const size_t n = std::min({base.joints.size(), additive.joints.size(), reference.joints.size()});
    out.joints.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const auto& bj = base.joints[i];
        const auto& aj = additive.joints[i];
        const auto& rj = reference.joints[i];
        const Vec3 dt = (aj.translation - rj.translation) * w;
        const Quat dq = Quat::Normalize(Quat::Multiply(aj.rotation, Quat::Conjugate(rj.rotation)));
        const Quat scaledDq = Quat::Slerp(Quat::Identity(), dq, w);
        const Vec3 ds = (aj.scale - rj.scale) * w;
        out.joints[i] = {
            bj.translation + dt,
            Quat::Normalize(Quat::Multiply(scaledDq, bj.rotation)),
            bj.scale + ds,
        };
    }
}

AnimationClip AnimationClip::FromGltfClip(const renderer::assets::LoadedAnimationClip& gltfClip) {
    AnimationClip clip{};
    clip.name = gltfClip.name.empty() ? "GltfClip" : gltfClip.name;
    clip.duration = std::max(gltfClip.duration, 1e-4f);
    clip.looping = true;
    clip.tracks.reserve(gltfClip.channels.size());
    for (const auto& ch : gltfClip.channels) {
        if (ch.samplerIndex >= gltfClip.samplers.size()) continue;
        const auto& samp = gltfClip.samplers[ch.samplerIndex];
        AnimationTrack tr{};
        tr.boneIndex = ch.targetNode;
        tr.interpolation = samp.interpolation;
        if (ch.path == renderer::assets::AnimationPath::Translation) {
            tr.path = TrackPath::Translation;
        } else if (ch.path == renderer::assets::AnimationPath::Rotation) {
            tr.path = TrackPath::Rotation;
        } else {
            tr.path = TrackPath::Scale;
        }
        tr.timestamps = samp.timestamps;
        tr.values = samp.values;
        clip.tracks.push_back(std::move(tr));
    }
    return clip;
}

void AnimationClip::AddTranslationTrack(uint32_t boneIdx, std::vector<float> times,
                                        std::vector<Vec3> positions) {
    AnimationTrack tr{};
    tr.boneIndex = boneIdx;
    tr.path = TrackPath::Translation;
    tr.timestamps = std::move(times);
    tr.values.reserve(positions.size() * 3u);
    for (const auto& p : positions) {
        tr.values.push_back(p.x);
        tr.values.push_back(p.y);
        tr.values.push_back(p.z);
    }
    tracks.push_back(std::move(tr));
}

void AnimationClip::AddRotationTrack(uint32_t boneIdx, std::vector<float> times,
                                     std::vector<Quat> rotations) {
    AnimationTrack tr{};
    tr.boneIndex = boneIdx;
    tr.path = TrackPath::Rotation;
    tr.timestamps = std::move(times);
    tr.values.reserve(rotations.size() * 4u);
    for (const auto& q : rotations) {
        const Quat nq = Quat::Normalize(q);
        tr.values.push_back(nq.x);
        tr.values.push_back(nq.y);
        tr.values.push_back(nq.z);
        tr.values.push_back(nq.w);
    }
    tracks.push_back(std::move(tr));
}

void AnimationClip::AddScaleTrack(uint32_t boneIdx, std::vector<float> times,
                                  std::vector<Vec3> scales) {
    AnimationTrack tr{};
    tr.boneIndex = boneIdx;
    tr.path = TrackPath::Scale;
    tr.timestamps = std::move(times);
    tr.values.reserve(scales.size() * 3u);
    for (const auto& s : scales) {
        tr.values.push_back(s.x);
        tr.values.push_back(s.y);
        tr.values.push_back(s.z);
    }
    tracks.push_back(std::move(tr));
}

void AnimationClip::AddEvent(float normalizedTime, std::string eventName, int32_t payload) {
    events.push_back({std::clamp(normalizedTime, 0.0f, 0.9999f), std::move(eventName), payload});
}

void AnimationClip::SamplePose(const Skeleton& skel, float timeSec, LocalPose& outPose) const {
    outPose.SetFromBindPose(skel);
    float evalTime = timeSec;
    if (duration > 1e-5f) {
        if (looping) {
            evalTime = std::fmod(evalTime, duration);
            if (evalTime < 0.0f) evalTime += duration;
        } else {
            evalTime = std::clamp(evalTime, 0.0f, duration);
        }
    } else {
        evalTime = 0.0f;
    }

    for (const auto& tr : tracks) {
        if (tr.boneIndex >= outPose.joints.size()) continue;
        JointTransform& jt = outPose.joints[tr.boneIndex];
        if (tr.path == TrackPath::Translation) {
            float v[3] = {jt.translation.x, jt.translation.y, jt.translation.z};
            SampleTrackValues(tr, evalTime, 3u, false, v);
            jt.translation = {v[0], v[1], v[2]};
        } else if (tr.path == TrackPath::Rotation) {
            float v[4] = {jt.rotation.x, jt.rotation.y, jt.rotation.z, jt.rotation.w};
            SampleTrackValues(tr, evalTime, 4u, true, v);
            jt.rotation = Quat::Normalize({v[0], v[1], v[2], v[3]});
        } else if (tr.path == TrackPath::Scale) {
            float v[3] = {jt.scale.x, jt.scale.y, jt.scale.z};
            SampleTrackValues(tr, evalTime, 3u, false, v);
            jt.scale = {v[0], v[1], v[2]};
        }
    }
}

void AnimationClip::CollectTriggeredEvents(float prevNormTime, float currNormTime, bool wrapped,
                                           std::vector<TriggeredAnimEvent>& outEvents) const {
    for (const auto& ev : events) {
        const float t = ev.normalizedTime;
        bool fired = false;
        if (!wrapped) {
            fired = (t > prevNormTime && t <= currNormTime);
        } else {
            // Wrapped across 1.0 -> 0.0 boundary
            fired = (t > prevNormTime) || (t <= currNormTime);
        }
        if (fired) {
            outEvents.push_back({name, ev.name, ev.payload, t});
        }
    }
}

}  // namespace engine::animation
