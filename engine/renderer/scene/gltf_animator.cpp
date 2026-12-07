#include "engine/renderer/scene/gltf_animator.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace renderer::scene {
namespace {

Mat4 MakeTrsMat4(const float t[3], const float q[4], const float s[3]) noexcept {
    float qx = q[0];
    float qy = q[1];
    float qz = q[2];
    float qw = q[3];
    const float qLen = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
    if (qLen > 1e-6f) {
        const float inv = 1.0f / qLen;
        qx *= inv;
        qy *= inv;
        qz *= inv;
        qw *= inv;
    } else {
        qx = qy = qz = 0.0f;
        qw = 1.0f;
    }

    const float xx = qx * qx;
    const float yy = qy * qy;
    const float zz = qz * qz;
    const float xy = qx * qy;
    const float xz = qx * qz;
    const float yz = qy * qz;
    const float wx = qw * qx;
    const float wy = qw * qy;
    const float wz = qw * qz;

    Mat4 r{};
    r.m[0] = (1.0f - 2.0f * (yy + zz)) * s[0];
    r.m[1] = (2.0f * (xy + wz)) * s[0];
    r.m[2] = (2.0f * (xz - wy)) * s[0];
    r.m[3] = 0.0f;

    r.m[4] = (2.0f * (xy - wz)) * s[1];
    r.m[5] = (1.0f - 2.0f * (xx + zz)) * s[1];
    r.m[6] = (2.0f * (yz + wx)) * s[1];
    r.m[7] = 0.0f;

    r.m[8] = (2.0f * (xz + wy)) * s[2];
    r.m[9] = (2.0f * (yz - wx)) * s[2];
    r.m[10] = (1.0f - 2.0f * (xx + yy)) * s[2];
    r.m[11] = 0.0f;

    r.m[12] = t[0];
    r.m[13] = t[1];
    r.m[14] = t[2];
    r.m[15] = 1.0f;
    return r;
}

void SlerpQuat(const float a[4], const float b[4], float t, float out[4]) noexcept {
    float bx = b[0], by = b[1], bz = b[2], bw = b[3];
    float cosTheta = a[0] * bx + a[1] * by + a[2] * bz + a[3] * bw;
    if (cosTheta < 0.0f) {
        cosTheta = -cosTheta;
        bx = -bx;
        by = -by;
        bz = -bz;
        bw = -bw;
    }
    if (cosTheta > 0.9995f) {
        out[0] = a[0] + (bx - a[0]) * t;
        out[1] = a[1] + (by - a[1]) * t;
        out[2] = a[2] + (bz - a[2]) * t;
        out[3] = a[3] + (bw - a[3]) * t;
    } else {
        const float theta = std::acos(std::clamp(cosTheta, -1.0f, 1.0f));
        const float sinTheta = std::sin(theta);
        const float w0 = std::sin((1.0f - t) * theta) / sinTheta;
        const float w1 = std::sin(t * theta) / sinTheta;
        out[0] = a[0] * w0 + bx * w1;
        out[1] = a[1] * w0 + by * w1;
        out[2] = a[2] * w0 + bz * w1;
        out[3] = a[3] * w0 + bw * w1;
    }
    const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
    if (len > 1e-6f) {
        const float inv = 1.0f / len;
        for (int k = 0; k < 4; ++k) out[k] *= inv;
    }
}

void SampleChannel(const assets::AnimationSampler& samp, float timeSec, uint32_t comps,
                   bool isQuat, float* outVals) noexcept {
    const size_t keyCount = samp.timestamps.size();
    if (keyCount == 0 || samp.values.empty()) return;

    const bool isCubic = (samp.interpolation == assets::AnimationInterpolation::CubicSpline);
    const size_t elemStride = isCubic ? (3u * comps) : comps;
    auto keyPtr = [&](size_t keyIdx, size_t subOffset = 0) -> const float* {
        const size_t idx = keyIdx * elemStride + subOffset;
        if (idx + comps > samp.values.size()) return nullptr;
        return samp.values.data() + idx;
    };

    if (keyCount == 1 || timeSec <= samp.timestamps.front()) {
        const float* p = keyPtr(0, isCubic ? comps : 0u);
        if (p) std::memcpy(outVals, p, comps * sizeof(float));
        return;
    }
    if (timeSec >= samp.timestamps.back()) {
        const float* p = keyPtr(keyCount - 1, isCubic ? comps : 0u);
        if (p) std::memcpy(outVals, p, comps * sizeof(float));
        return;
    }

    auto it = std::upper_bound(samp.timestamps.begin(), samp.timestamps.end(), timeSec);
    size_t k1 = static_cast<size_t>(it - samp.timestamps.begin());
    if (k1 == 0) k1 = 1;
    if (k1 >= keyCount) k1 = keyCount - 1;
    const size_t k0 = k1 - 1;

    const float t0 = samp.timestamps[k0];
    const float t1 = samp.timestamps[k1];
    const float dt = std::max(t1 - t0, 1e-6f);
    const float u = std::clamp((timeSec - t0) / dt, 0.0f, 1.0f);

    if (samp.interpolation == assets::AnimationInterpolation::Step) {
        const float* p0 = keyPtr(k0, 0);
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
        for (uint32_t c = 0; c < comps; ++c) {
            outVals[c] = h00 * v0[c] + h10 * b0[c] + h01 * v1[c] + h11 * a1[c];
        }
        if (isQuat) {
            const float len = std::sqrt(outVals[0] * outVals[0] + outVals[1] * outVals[1] +
                                        outVals[2] * outVals[2] + outVals[3] * outVals[3]);
            if (len > 1e-6f) {
                const float inv = 1.0f / len;
                for (uint32_t c = 0; c < 4u; ++c) outVals[c] *= inv;
            }
        }
        return;
    }

    // LINEAR
    const float* p0 = keyPtr(k0, 0);
    const float* p1 = keyPtr(k1, 0);
    if (!p0 || !p1) return;
    if (isQuat && comps == 4u) {
        SlerpQuat(p0, p1, u, outVals);
    } else {
        for (uint32_t c = 0; c < comps; ++c) {
            outVals[c] = p0[c] + (p1[c] - p0[c]) * u;
        }
    }
}

}  // namespace

void GltfAnimator::InitializeFromAsset(const assets::LoadedSceneAsset& asset) {
    Reset();
    if (!asset.HasAnimationsOrSkins() || asset.nodes.empty()) {
        return;
    }
    nodes_ = asset.nodes;
    rootNodes_ = asset.rootNodes;
    if (rootNodes_.empty()) {
        for (size_t i = 0; i < nodes_.size(); ++i) {
            if (nodes_[i].parentIndex < 0) rootNodes_.push_back(static_cast<uint32_t>(i));
        }
    }
    skins_ = asset.skins;
    animations_ = asset.animations;
    workingPoses_.resize(nodes_.size());
    globalMatrices_.resize(nodes_.size(), Mat4::Identity());

    uint32_t totalBones = static_cast<uint32_t>(nodes_.size());
    for (const auto& s : skins_) {
        totalBones += static_cast<uint32_t>(s.jointNodeIndices.size());
    }
    bonePalette_.assign(std::max<uint32_t>(1u, totalBones), Mat4::Identity());

    activeClipIndex_ = 0;
    duration_ = (!animations_.empty()) ? animations_[0].duration : 0.0f;
    currentTime_ = 0.0f;
    active_ = true;
    Evaluate();
}

void GltfAnimator::Reset() {
    active_ = false;
    paused_ = false;
    playbackSpeed_ = 1.0f;
    currentTime_ = 0.0f;
    duration_ = 0.0f;
    activeClipIndex_ = 0;
    nodes_.clear();
    rootNodes_.clear();
    skins_.clear();
    animations_.clear();
    workingPoses_.clear();
    globalMatrices_.clear();
    bonePalette_.clear();
}

void GltfAnimator::SetActiveClip(uint32_t clipIndex) noexcept {
    if (animations_.empty()) return;
    activeClipIndex_ = clipIndex % static_cast<uint32_t>(animations_.size());
    duration_ = animations_[activeClipIndex_].duration;
    currentTime_ = 0.0f;
    Evaluate();
}

void GltfAnimator::SetTime(float seconds) noexcept {
    if (!active_) return;
    if (duration_ > 1e-5f) {
        currentTime_ = std::fmod(seconds, duration_);
        if (currentTime_ < 0.0f) currentTime_ += duration_;
    } else {
        currentTime_ = 0.0f;
    }
    Evaluate();
}

void GltfAnimator::Advance(float dtSeconds) noexcept {
    if (!active_) return;
    if (!paused_ && duration_ > 1e-5f) {
        currentTime_ += dtSeconds * playbackSpeed_;
        currentTime_ = std::fmod(currentTime_, duration_);
        if (currentTime_ < 0.0f) currentTime_ += duration_;
    }
    Evaluate();
}

void GltfAnimator::EvalNodeSubtree(uint32_t nodeIdx, const Mat4& parentMat) noexcept {
    if (nodeIdx >= nodes_.size()) return;
    const NodePose& pose = workingPoses_[nodeIdx];
    const Mat4 localMat = pose.hasMatrix
                              ? pose.matrix
                              : MakeTrsMat4(pose.translation, pose.rotation, pose.scale);
    const Mat4 worldMat = Mat4::Multiply(parentMat, localMat);
    globalMatrices_[nodeIdx] = worldMat;
    for (uint32_t ch : nodes_[nodeIdx].children) {
        EvalNodeSubtree(ch, worldMat);
    }
}

void GltfAnimator::Evaluate() noexcept {
    if (!active_ || nodes_.empty()) return;

    // 1. 恢复静态绑定姿态
    for (size_t i = 0; i < nodes_.size(); ++i) {
        NodePose& p = workingPoses_[i];
        const auto& n = nodes_[i];
        std::memcpy(p.translation, n.translation, sizeof(p.translation));
        std::memcpy(p.rotation, n.rotation, sizeof(p.rotation));
        std::memcpy(p.scale, n.scale, sizeof(p.scale));
        p.hasMatrix = n.hasMatrix;
        std::memcpy(p.matrix.m, n.matrix, sizeof(p.matrix.m));
    }

    // 2. 应用当前动画剪辑的所有关键帧通道
    if (activeClipIndex_ < animations_.size()) {
        const auto& clip = animations_[activeClipIndex_];
        for (const auto& ch : clip.channels) {
            if (ch.targetNode >= workingPoses_.size() || ch.samplerIndex >= clip.samplers.size()) {
                continue;
            }
            const auto& samp = clip.samplers[ch.samplerIndex];
            NodePose& pose = workingPoses_[ch.targetNode];
            pose.hasMatrix = false;
            if (ch.path == assets::AnimationPath::Translation) {
                SampleChannel(samp, currentTime_, 3u, false, pose.translation);
            } else if (ch.path == assets::AnimationPath::Rotation) {
                SampleChannel(samp, currentTime_, 4u, true, pose.rotation);
            } else if (ch.path == assets::AnimationPath::Scale) {
                SampleChannel(samp, currentTime_, 3u, false, pose.scale);
            }
        }
    }

    // 3. 自顶向下计算全树全局矩阵
    const Mat4 id = Mat4::Identity();
    for (uint32_t rn : rootNodes_) {
        EvalNodeSubtree(rn, id);
    }

    // 4. 填充统一调色板：[0..N-1] 为刚体节点世界矩阵，后续为各 Skin 的 jointGlobal * IBM
    for (size_t i = 0; i < nodes_.size(); ++i) {
        bonePalette_[i] = globalMatrices_[i];
    }
    size_t cursor = nodes_.size();
    for (const auto& skin : skins_) {
        for (size_t j = 0; j < skin.jointNodeIndices.size(); ++j) {
            const uint32_t jNode = skin.jointNodeIndices[j];
            const Mat4& jGlobal = (jNode < globalMatrices_.size()) ? globalMatrices_[jNode] : id;
            Mat4 ibm = id;
            if (j < skin.inverseBindMatrices.size()) {
                std::memcpy(ibm.m, skin.inverseBindMatrices[j].data(), sizeof(ibm.m));
            }
            if (cursor < bonePalette_.size()) {
                bonePalette_[cursor++] = Mat4::Multiply(jGlobal, ibm);
            }
        }
    }
}

}  // namespace renderer::scene
