#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "engine/renderer/assets/gltf_loader.h"
#include "engine/renderer/scene/fps_camera.h"

namespace renderer::scene {

// M13：glTF 2.0 场景图层级与骨骼关键帧动画求值器
// 支持 STEP / LINEAR (TRS + 四元数最短弧 SLERP) / CUBICSPLINE (Hermite 样条) 插值，
// 产出统一的骨骼矩阵调色板（前 N 槽 = 刚体节点世界矩阵，后续槽 = 蒙皮关节 Global * IBM）。
class GltfAnimator {
public:
    GltfAnimator() = default;

    void InitializeFromAsset(const assets::LoadedSceneAsset& asset);
    void Reset();

    bool IsActive() const noexcept { return active_; }
    bool IsPaused() const noexcept { return paused_; }
    void SetPaused(bool paused) noexcept { paused_ = paused; }
    float GetPlaybackSpeed() const noexcept { return playbackSpeed_; }
    void SetPlaybackSpeed(float speed) noexcept { playbackSpeed_ = speed; }
    float GetCurrentTime() const noexcept { return currentTime_; }
    float GetDuration() const noexcept { return duration_; }
    uint32_t GetBoneCount() const noexcept { return static_cast<uint32_t>(bonePalette_.size()); }
    uint32_t GetClipCount() const noexcept { return static_cast<uint32_t>(animations_.size()); }

    void SetActiveClip(uint32_t clipIndex) noexcept;
    void SetTime(float seconds) noexcept;
    void Advance(float dtSeconds) noexcept;

    // 按当前时间求值全部动画通道、遍历节点父子树并更新 bonePalette_
    void Evaluate() noexcept;

    std::span<const Mat4> GetBonePalette() const noexcept { return bonePalette_; }
    std::span<const Mat4> GetNodeGlobalMatrices() const noexcept { return globalMatrices_; }

private:
    struct NodePose {
        float translation[3] = {0.0f, 0.0f, 0.0f};
        float rotation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float scale[3] = {1.0f, 1.0f, 1.0f};
        bool hasMatrix = false;
        Mat4 matrix{};
    };

    void EvalNodeSubtree(uint32_t nodeIdx, const Mat4& parentMat) noexcept;

    bool active_ = false;
    bool paused_ = false;
    float playbackSpeed_ = 1.0f;
    float currentTime_ = 0.0f;
    float duration_ = 0.0f;
    uint32_t activeClipIndex_ = 0;

    std::vector<assets::LoadedNode> nodes_;
    std::vector<uint32_t> rootNodes_;
    std::vector<assets::LoadedSkin> skins_;
    std::vector<assets::LoadedAnimationClip> animations_;
    std::vector<NodePose> workingPoses_;
    std::vector<Mat4> globalMatrices_;
    std::vector<Mat4> bonePalette_;
};

}  // namespace renderer::scene
