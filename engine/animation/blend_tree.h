#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/animation/pose.h"

namespace engine::animation {

struct Blend1DSample {
    float threshold = 0.0f;
    uint32_t clipIndex = 0u;
    float speedScale = 1.0f;
};

// Phase-synchronized 1D Blend Tree (e.g. speed -> Idle / Walk / Run smooth interpolation)
class BlendTree1D {
public:
    std::string paramName = "speed";
    std::vector<Blend1DSample> samples;

    void AddSample(float threshold, uint32_t clipIndex, float speedScale = 1.0f);

    // Evaluates 1D blended pose at normalized phase [0..1) and returns effective blended duration
    float Evaluate(const Skeleton& skel, const std::vector<AnimationClip>& clips, float paramVal,
                   float normalizedPhase, LocalPose& outPose, uint32_t* outDominantClip = nullptr,
                   float* outBlendAlpha = nullptr) const;
};

struct Blend2DSample {
    float x = 0.0f;
    float y = 0.0f;
    uint32_t clipIndex = 0u;
    float speedScale = 1.0f;
};

// 2D Freeform Blend Tree (e.g. strafeX x forwardY) with smooth C1 normalized weights
class BlendTree2D {
public:
    std::string paramXName = "strafe";
    std::string paramYName = "speed";
    std::vector<Blend2DSample> samples;

    void AddSample(float x, float y, uint32_t clipIndex, float speedScale = 1.0f);

    // Computes normalized sample weights (sum == 1.0, exact 1.0 at sample coordinates)
    void ComputeWeights(float px, float py, std::vector<float>& outWeights) const;

    // Evaluates 2D blended pose at normalized phase [0..1) and returns effective cycle duration
    float Evaluate(const Skeleton& skel, const std::vector<AnimationClip>& clips, float px,
                   float py, float normalizedPhase, LocalPose& outPose,
                   uint32_t* outDominantClip = nullptr) const;
};

enum class AnimStateKind : uint8_t {
    Clip = 0u,
    Blend1D = 1u,
    Blend2D = 2u,
};

struct AnimState {
    std::string name;
    AnimStateKind kind = AnimStateKind::Clip;
    uint32_t clipIndex = 0u;
    float playbackSpeed = 1.0f;
    bool looping = true;
    BlendTree1D blend1D{};
    BlendTree2D blend2D{};
};

class AnimationStateMachine;

struct AnimTransition {
    static constexpr int32_t kAnyState = -1;
    int32_t fromState = kAnyState;
    uint32_t toState = 0u;
    float crossFadeDuration = 0.20f;
    bool hasExitTime = false;
    float exitTimeNormalized = 0.90f;
    std::function<bool(const AnimationStateMachine&)> condition;
};

// Masked overlay animation layer (e.g. upper-body wave / hit-react blended strictly onto BoneMask)
struct AnimOverlayLayer {
    std::string name;
    uint32_t clipIndex = 0u;
    BoneMask mask{};
    float weight = 0.0f;
    float targetWeight = 0.0f;
    float fadeSpeed = 5.0f;
    float timeSec = 0.0f;
    float playbackSpeed = 1.0f;
    bool looping = true;
    bool active = false;
};

// E5: Complete Animation State Machine supporting Clip, BlendTree1D, BlendTree2D,
// smooth Cross-Fade transitions, layered BoneMask overlays & deterministic event callbacks.
class AnimationStateMachine {
public:
    AnimationStateMachine() = default;

    void Clear();

    uint32_t AddClip(AnimationClip clip);
    const std::vector<AnimationClip>& GetClips() const noexcept { return clips_; }

    uint32_t AddClipState(std::string name, uint32_t clipIndex, float speed = 1.0f,
                          bool looping = true);
    uint32_t AddBlend1DState(std::string name, BlendTree1D tree, float speed = 1.0f);
    uint32_t AddBlend2DState(std::string name, BlendTree2D tree, float speed = 1.0f);

    void AddTransition(int32_t fromState, uint32_t toState, float crossFadeDuration,
                       std::function<bool(const AnimationStateMachine&)> condition,
                       bool hasExitTime = false, float exitTimeNormalized = 0.90f);

    uint32_t AddOverlayLayer(std::string name, uint32_t clipIndex, BoneMask mask,
                             bool looping = true, float fadeSpeed = 6.0f);
    void SetOverlayLayerTargetWeight(uint32_t layerIdx, float targetWeight);
    void TriggerOverlayOneShot(uint32_t layerIdx, float peakWeight = 1.0f);

    // Parameter store
    void SetFloat(std::string_view name, float value);
    void SetBool(std::string_view name, bool value);
    void SetTrigger(std::string_view name);
    float GetFloat(std::string_view name, float fallback = 0.0f) const noexcept;
    bool GetBool(std::string_view name, bool fallback = false) const noexcept;
    bool HasTrigger(std::string_view name) const noexcept;
    void ConsumeTrigger(std::string_view name);

    void SetInitialState(uint32_t stateIdx);
    void ForceTransition(uint32_t toState, float crossFadeDuration = 0.18f);

    // Advances FSM timers, resolves transitions, blends base + cross-fade + masked overlays,
    // and collects triggered animation events into GetLastTriggeredEvents().
    void Update(const Skeleton& skel, float dtSeconds, LocalPose& outPose);

    uint32_t GetCurrentStateIndex() const noexcept { return currState_; }
    uint32_t GetPreviousStateIndex() const noexcept { return prevState_; }
    const std::string& GetCurrentStateName() const noexcept;
    bool IsTransitioning() const noexcept { return inTransition_; }
    float GetTransitionAlpha() const noexcept { return lastTransitionAlpha_; }
    float GetNormalizedStateTime() const noexcept { return currNormTime_; }
    const std::vector<TriggeredAnimEvent>& GetLastTriggeredEvents() const noexcept {
        return lastEvents_;
    }
    const std::vector<AnimOverlayLayer>& GetOverlayLayers() const noexcept { return layers_; }

private:
    float EvaluateState(const Skeleton& skel, uint32_t stateIdx, float normTime,
                        LocalPose& outPose, uint32_t* outDominantClip = nullptr) const;
    float AdvanceStatePhase(const Skeleton& skel, uint32_t stateIdx, float dtSeconds,
                            float& ioNormTime, bool collectEvents);

    std::vector<AnimationClip> clips_;
    std::vector<AnimState> states_;
    std::vector<AnimTransition> transitions_;
    std::vector<AnimOverlayLayer> layers_;

    std::unordered_map<std::string, float> floatParams_;
    std::unordered_map<std::string, bool> boolParams_;
    std::unordered_map<std::string, bool> triggers_;

    uint32_t currState_ = 0u;
    uint32_t prevState_ = 0u;
    float currNormTime_ = 0.0f;
    float prevNormTime_ = 0.0f;
    bool inTransition_ = false;
    float transitionElapsed_ = 0.0f;
    float transitionDuration_ = 0.2f;
    float lastTransitionAlpha_ = 1.0f;

    LocalPose scratchPrevPose_{};
    LocalPose scratchCurrPose_{};
    LocalPose scratchLayerPose_{};
    std::vector<TriggeredAnimEvent> lastEvents_;
};

}  // namespace engine::animation
