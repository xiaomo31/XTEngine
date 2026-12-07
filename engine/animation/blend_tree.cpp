#include "engine/animation/blend_tree.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::animation {

namespace {

inline float SmoothStep01(float x) noexcept {
    const float t = std::clamp(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

}  // namespace

void BlendTree1D::AddSample(float threshold, uint32_t clipIndex, float speedScale) {
    samples.push_back({threshold, clipIndex, speedScale});
    std::sort(samples.begin(), samples.end(),
              [](const Blend1DSample& a, const Blend1DSample& b) {
                  return a.threshold < b.threshold;
              });
}

float BlendTree1D::Evaluate(const Skeleton& skel, const std::vector<AnimationClip>& clips,
                            float paramVal, float normalizedPhase, LocalPose& outPose,
                            uint32_t* outDominantClip, float* outBlendAlpha) const {
    if (samples.empty() || clips.empty()) {
        outPose.SetFromBindPose(skel);
        if (outDominantClip) *outDominantClip = 0u;
        if (outBlendAlpha) *outBlendAlpha = 0.0f;
        return 1.0f;
    }

    auto safeClip = [&](uint32_t idx) -> const AnimationClip& {
        return clips[std::min<uint32_t>(idx, static_cast<uint32_t>(clips.size()) - 1u)];
    };

    if (samples.size() == 1u || paramVal <= samples.front().threshold) {
        const auto& s = samples.front();
        const auto& c = safeClip(s.clipIndex);
        c.SamplePose(skel, normalizedPhase * c.duration, outPose);
        if (outDominantClip) *outDominantClip = s.clipIndex;
        if (outBlendAlpha) *outBlendAlpha = 0.0f;
        return std::max(c.duration / std::max(s.speedScale, 0.05f), 0.05f);
    }
    if (paramVal >= samples.back().threshold) {
        const auto& s = samples.back();
        const auto& c = safeClip(s.clipIndex);
        c.SamplePose(skel, normalizedPhase * c.duration, outPose);
        if (outDominantClip) *outDominantClip = s.clipIndex;
        if (outBlendAlpha) *outBlendAlpha = 1.0f;
        return std::max(c.duration / std::max(s.speedScale, 0.05f), 0.05f);
    }

    size_t hi = 1u;
    while (hi < samples.size() && samples[hi].threshold < paramVal) ++hi;
    const size_t lo = hi - 1u;

    const auto& s0 = samples[lo];
    const auto& s1 = samples[hi];
    const float span = std::max(s1.threshold - s0.threshold, 1e-5f);
    const float alpha = std::clamp((paramVal - s0.threshold) / span, 0.0f, 1.0f);

    const auto& c0 = safeClip(s0.clipIndex);
    const auto& c1 = safeClip(s1.clipIndex);

    LocalPose p0, p1;
    c0.SamplePose(skel, normalizedPhase * c0.duration, p0);
    c1.SamplePose(skel, normalizedPhase * c1.duration, p1);
    LocalPose::Blend(p0, p1, alpha, outPose);

    if (outDominantClip) *outDominantClip = (alpha < 0.5f) ? s0.clipIndex : s1.clipIndex;
    if (outBlendAlpha) *outBlendAlpha = alpha;

    const float d0 = c0.duration / std::max(s0.speedScale, 0.05f);
    const float d1 = c1.duration / std::max(s1.speedScale, 0.05f);
    return std::max(Lerp(d0, d1, alpha), 0.05f);
}

void BlendTree2D::AddSample(float x, float y, uint32_t clipIndex, float speedScale) {
    samples.push_back({x, y, clipIndex, speedScale});
}

void BlendTree2D::ComputeWeights(float px, float py, std::vector<float>& outWeights) const {
    const size_t n = samples.size();
    outWeights.assign(n, 0.0f);
    if (n == 0u) return;
    if (n == 1u) {
        outWeights[0] = 1.0f;
        return;
    }

    // Exact snap if query lands right on a sample point
    for (size_t i = 0; i < n; ++i) {
        const float dx = px - samples[i].x;
        const float dy = py - samples[i].y;
        if (dx * dx + dy * dy < 1e-8f) {
            outWeights[i] = 1.0f;
            return;
        }
    }

    // Johansen Gradient-Band 2D interpolation (smooth C1, exact at sample points, bounded [0..1])
    float weightSum = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        float w = 1.0f;
        for (size_t j = 0; j < n; ++j) {
            if (i == j) continue;
            const float ix = px - samples[i].x;
            const float iy = py - samples[i].y;
            const float ijX = samples[j].x - samples[i].x;
            const float ijY = samples[j].y - samples[i].y;
            const float denom = ijX * ijX + ijY * ijY;
            if (denom < 1e-8f) continue;
            const float proj = (ix * ijX + iy * ijY) / denom;
            w = std::min(w, 1.0f - proj);
        }
        w = std::max(w, 0.0f);
        outWeights[i] = w;
        weightSum += w;
    }

    // Fallback to inverse-distance squared if query lies outside the convex hull
    if (weightSum < 1e-5f) {
        weightSum = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float dx = px - samples[i].x;
            const float dy = py - samples[i].y;
            const float w = 1.0f / std::max(dx * dx + dy * dy, 1e-5f);
            outWeights[i] = w;
            weightSum += w;
        }
    }

    const float invSum = 1.0f / weightSum;
    for (float& w : outWeights) w *= invSum;
}

float BlendTree2D::Evaluate(const Skeleton& skel, const std::vector<AnimationClip>& clips,
                            float px, float py, float normalizedPhase, LocalPose& outPose,
                            uint32_t* outDominantClip) const {
    if (samples.empty() || clips.empty()) {
        outPose.SetFromBindPose(skel);
        if (outDominantClip) *outDominantClip = 0u;
        return 1.0f;
    }

    std::vector<float> weights;
    ComputeWeights(px, py, weights);

    size_t bestIdx = 0u;
    for (size_t i = 1; i < weights.size(); ++i) {
        if (weights[i] > weights[bestIdx]) bestIdx = i;
    }
    if (outDominantClip) *outDominantClip = samples[bestIdx].clipIndex;

    const uint32_t boneCount = skel.GetBoneCount();
    outPose.Resize(boneCount);

    std::vector<Vec3> accumPos(boneCount, {0.0f, 0.0f, 0.0f});
    std::vector<Vec3> accumScale(boneCount, {0.0f, 0.0f, 0.0f});
    std::vector<Quat> accumRot(boneCount, {0.0f, 0.0f, 0.0f, 0.0f});
    std::vector<Quat> refRot(boneCount, Quat::Identity());
    std::vector<bool> hasRef(boneCount, false);

    float blendedDuration = 0.0f;
    LocalPose samplePose;
    for (size_t i = 0; i < samples.size(); ++i) {
        const float w = weights[i];
        if (w <= 1e-5f) continue;
        const uint32_t cIdx =
            std::min<uint32_t>(samples[i].clipIndex, static_cast<uint32_t>(clips.size()) - 1u);
        const auto& clip = clips[cIdx];
        clip.SamplePose(skel, normalizedPhase * clip.duration, samplePose);
        blendedDuration += w * (clip.duration / std::max(samples[i].speedScale, 0.05f));

        for (uint32_t b = 0u; b < boneCount; ++b) {
            const auto& jt = samplePose.joints[b];
            accumPos[b] += jt.translation * w;
            accumScale[b] += jt.scale * w;
            Quat q = jt.rotation;
            if (!hasRef[b]) {
                refRot[b] = q;
                hasRef[b] = true;
            } else {
                const float dp = q.x * refRot[b].x + q.y * refRot[b].y + q.z * refRot[b].z +
                                 q.w * refRot[b].w;
                if (dp < 0.0f) {
                    q = {-q.x, -q.y, -q.z, -q.w};
                }
            }
            accumRot[b].x += q.x * w;
            accumRot[b].y += q.y * w;
            accumRot[b].z += q.z * w;
            accumRot[b].w += q.w * w;
        }
    }

    for (uint32_t b = 0u; b < boneCount; ++b) {
        outPose.joints[b] = {accumPos[b], Quat::Normalize(accumRot[b]), accumScale[b]};
    }
    return std::max(blendedDuration, 0.05f);
}

void AnimationStateMachine::Clear() {
    clips_.clear();
    states_.clear();
    transitions_.clear();
    layers_.clear();
    floatParams_.clear();
    boolParams_.clear();
    triggers_.clear();
    currState_ = 0u;
    prevState_ = 0u;
    currNormTime_ = 0.0f;
    prevNormTime_ = 0.0f;
    inTransition_ = false;
    transitionElapsed_ = 0.0f;
    transitionDuration_ = 0.2f;
    lastTransitionAlpha_ = 1.0f;
    lastEvents_.clear();
}

uint32_t AnimationStateMachine::AddClip(AnimationClip clip) {
    const uint32_t idx = static_cast<uint32_t>(clips_.size());
    clips_.push_back(std::move(clip));
    return idx;
}

uint32_t AnimationStateMachine::AddClipState(std::string name, uint32_t clipIndex, float speed,
                                             bool looping) {
    const uint32_t idx = static_cast<uint32_t>(states_.size());
    AnimState st{};
    st.name = std::move(name);
    st.kind = AnimStateKind::Clip;
    st.clipIndex = clipIndex;
    st.playbackSpeed = speed;
    st.looping = looping;
    states_.push_back(std::move(st));
    return idx;
}

uint32_t AnimationStateMachine::AddBlend1DState(std::string name, BlendTree1D tree, float speed) {
    const uint32_t idx = static_cast<uint32_t>(states_.size());
    AnimState st{};
    st.name = std::move(name);
    st.kind = AnimStateKind::Blend1D;
    st.playbackSpeed = speed;
    st.looping = true;
    st.blend1D = std::move(tree);
    states_.push_back(std::move(st));
    return idx;
}

uint32_t AnimationStateMachine::AddBlend2DState(std::string name, BlendTree2D tree, float speed) {
    const uint32_t idx = static_cast<uint32_t>(states_.size());
    AnimState st{};
    st.name = std::move(name);
    st.kind = AnimStateKind::Blend2D;
    st.playbackSpeed = speed;
    st.looping = true;
    st.blend2D = std::move(tree);
    states_.push_back(std::move(st));
    return idx;
}

void AnimationStateMachine::AddTransition(
    int32_t fromState, uint32_t toState, float crossFadeDuration,
    std::function<bool(const AnimationStateMachine&)> condition, bool hasExitTime,
    float exitTimeNormalized) {
    transitions_.push_back({fromState, toState, std::max(crossFadeDuration, 0.0f), hasExitTime,
                            std::clamp(exitTimeNormalized, 0.0f, 1.0f), std::move(condition)});
}

uint32_t AnimationStateMachine::AddOverlayLayer(std::string name, uint32_t clipIndex,
                                                BoneMask mask, bool looping, float fadeSpeed) {
    const uint32_t idx = static_cast<uint32_t>(layers_.size());
    AnimOverlayLayer layer{};
    layer.name = std::move(name);
    layer.clipIndex = clipIndex;
    layer.mask = std::move(mask);
    layer.looping = looping;
    layer.fadeSpeed = std::max(fadeSpeed, 0.5f);
    layers_.push_back(std::move(layer));
    return idx;
}

void AnimationStateMachine::SetOverlayLayerTargetWeight(uint32_t layerIdx, float targetWeight) {
    if (layerIdx >= layers_.size()) return;
    layers_[layerIdx].targetWeight = std::clamp(targetWeight, 0.0f, 1.0f);
    if (layers_[layerIdx].targetWeight > 0.001f) {
        layers_[layerIdx].active = true;
    }
}

void AnimationStateMachine::TriggerOverlayOneShot(uint32_t layerIdx, float peakWeight) {
    if (layerIdx >= layers_.size()) return;
    auto& l = layers_[layerIdx];
    l.looping = false;
    l.timeSec = 0.0f;
    l.targetWeight = std::clamp(peakWeight, 0.0f, 1.0f);
    l.active = true;
}

void AnimationStateMachine::SetFloat(std::string_view name, float value) {
    floatParams_[std::string(name)] = value;
}

void AnimationStateMachine::SetBool(std::string_view name, bool value) {
    boolParams_[std::string(name)] = value;
}

void AnimationStateMachine::SetTrigger(std::string_view name) {
    triggers_[std::string(name)] = true;
}

float AnimationStateMachine::GetFloat(std::string_view name, float fallback) const noexcept {
    auto it = floatParams_.find(std::string(name));
    return (it != floatParams_.end()) ? it->second : fallback;
}

bool AnimationStateMachine::GetBool(std::string_view name, bool fallback) const noexcept {
    auto it = boolParams_.find(std::string(name));
    return (it != boolParams_.end()) ? it->second : fallback;
}

bool AnimationStateMachine::HasTrigger(std::string_view name) const noexcept {
    auto it = triggers_.find(std::string(name));
    return (it != triggers_.end()) && it->second;
}

void AnimationStateMachine::ConsumeTrigger(std::string_view name) {
    auto it = triggers_.find(std::string(name));
    if (it != triggers_.end()) it->second = false;
}

void AnimationStateMachine::SetInitialState(uint32_t stateIdx) {
    if (states_.empty()) return;
    currState_ = std::min<uint32_t>(stateIdx, static_cast<uint32_t>(states_.size()) - 1u);
    prevState_ = currState_;
    currNormTime_ = 0.0f;
    prevNormTime_ = 0.0f;
    inTransition_ = false;
    transitionElapsed_ = 0.0f;
    lastTransitionAlpha_ = 1.0f;
}

void AnimationStateMachine::ForceTransition(uint32_t toState, float crossFadeDuration) {
    if (toState >= states_.size()) return;
    if (toState == currState_ && !inTransition_) return;
    prevState_ = currState_;
    prevNormTime_ = currNormTime_;
    currState_ = toState;
    currNormTime_ = 0.0f;
    transitionDuration_ = std::max(crossFadeDuration, 0.0f);
    transitionElapsed_ = 0.0f;
    inTransition_ = (transitionDuration_ > 1e-4f);
    lastTransitionAlpha_ = inTransition_ ? 0.0f : 1.0f;
}

const std::string& AnimationStateMachine::GetCurrentStateName() const noexcept {
    static const std::string kEmpty = "NONE";
    return (currState_ < states_.size()) ? states_[currState_].name : kEmpty;
}

float AnimationStateMachine::EvaluateState(const Skeleton& skel, uint32_t stateIdx, float normTime,
                                           LocalPose& outPose, uint32_t* outDominantClip) const {
    if (stateIdx >= states_.size() || clips_.empty()) {
        outPose.SetFromBindPose(skel);
        if (outDominantClip) *outDominantClip = 0u;
        return 1.0f;
    }

    const AnimState& st = states_[stateIdx];
    if (st.kind == AnimStateKind::Clip) {
        const uint32_t cIdx =
            std::min<uint32_t>(st.clipIndex, static_cast<uint32_t>(clips_.size()) - 1u);
        const auto& c = clips_[cIdx];
        c.SamplePose(skel, normTime * c.duration, outPose);
        if (outDominantClip) *outDominantClip = cIdx;
        return std::max(c.duration, 0.05f);
    }
    if (st.kind == AnimStateKind::Blend1D) {
        const float p = GetFloat(st.blend1D.paramName, 0.0f);
        return st.blend1D.Evaluate(skel, clips_, p, normTime, outPose, outDominantClip);
    }
    const float px = GetFloat(st.blend2D.paramXName, 0.0f);
    const float py = GetFloat(st.blend2D.paramYName, 0.0f);
    return st.blend2D.Evaluate(skel, clips_, px, py, normTime, outPose, outDominantClip);
}

float AnimationStateMachine::AdvanceStatePhase(const Skeleton& skel, uint32_t stateIdx,
                                               float dtSeconds, float& ioNormTime,
                                               bool collectEvents) {
    if (stateIdx >= states_.size() || clips_.empty()) return 1.0f;
    const AnimState& st = states_[stateIdx];

    // Query effective duration & dominant clip via scratch evaluation
    uint32_t domClip = 0u;
    LocalPose dummy;
    const float effDur = EvaluateState(skel, stateIdx, ioNormTime, dummy, &domClip);
    const float prevNorm = ioNormTime;
    const float deltaNorm = (dtSeconds * st.playbackSpeed) / std::max(effDur, 0.05f);

    bool wrapped = false;
    if (st.looping) {
        ioNormTime += deltaNorm;
        if (ioNormTime >= 1.0f) {
            ioNormTime = std::fmod(ioNormTime, 1.0f);
            wrapped = true;
        } else if (ioNormTime < 0.0f) {
            ioNormTime = 1.0f + std::fmod(ioNormTime, 1.0f);
            wrapped = true;
        }
    } else {
        ioNormTime = std::clamp(ioNormTime + deltaNorm, 0.0f, 1.0f);
    }

    if (collectEvents && domClip < clips_.size() && deltaNorm > 0.0f) {
        clips_[domClip].CollectTriggeredEvents(prevNorm, ioNormTime, wrapped, lastEvents_);
    }
    return effDur;
}

void AnimationStateMachine::Update(const Skeleton& skel, float dtSeconds, LocalPose& outPose) {
    lastEvents_.clear();
    if (states_.empty() || clips_.empty()) {
        outPose.SetFromBindPose(skel);
        return;
    }

    // 1. Evaluate outgoing transitions from current state (or AnyState)
    if (!inTransition_) {
        for (const auto& tr : transitions_) {
            if (tr.toState == currState_ || tr.toState >= states_.size()) continue;
            if (tr.fromState != AnimTransition::kAnyState &&
                static_cast<uint32_t>(tr.fromState) != currState_) {
                continue;
            }
            if (tr.hasExitTime && currNormTime_ < tr.exitTimeNormalized) continue;
            if (!tr.condition || tr.condition(*this)) {
                ForceTransition(tr.toState, tr.crossFadeDuration);
                break;
            }
        }
    }

    // 2. Advance active state(s) & Cross-Fade blend
    if (dtSeconds > 0.0f) {
        (void)AdvanceStatePhase(skel, currState_, dtSeconds, currNormTime_, true);
        if (inTransition_) {
            (void)AdvanceStatePhase(skel, prevState_, dtSeconds, prevNormTime_, false);
            transitionElapsed_ += dtSeconds;
            if (transitionElapsed_ >= transitionDuration_) {
                inTransition_ = false;
                lastTransitionAlpha_ = 1.0f;
            } else {
                lastTransitionAlpha_ =
                    SmoothStep01(transitionElapsed_ / std::max(transitionDuration_, 1e-4f));
            }
        }
    }

    // 3. Evaluate base locomotion / state pose
    (void)EvaluateState(skel, currState_, currNormTime_, scratchCurrPose_);
    if (inTransition_) {
        (void)EvaluateState(skel, prevState_, prevNormTime_, scratchPrevPose_);
        LocalPose::Blend(scratchPrevPose_, scratchCurrPose_, lastTransitionAlpha_, outPose);
    } else {
        outPose = scratchCurrPose_;
    }

    // 4. Advance and blend Masked Overlay Layers (e.g. upper-body wave / hit-react)
    for (auto& layer : layers_) {
        if (!layer.active && layer.weight <= 1e-4f) continue;

        const float stepW = layer.fadeSpeed * std::max(dtSeconds, 0.0f);
        if (layer.weight < layer.targetWeight) {
            layer.weight = std::min(layer.targetWeight, layer.weight + stepW);
        } else if (layer.weight > layer.targetWeight) {
            layer.weight = std::max(layer.targetWeight, layer.weight - stepW);
        }

        if (layer.weight <= 1e-4f && layer.targetWeight <= 1e-4f) {
            layer.active = false;
            continue;
        }

        if (layer.clipIndex < clips_.size()) {
            const auto& clip = clips_[layer.clipIndex];
            const float prevNorm =
                (clip.duration > 1e-5f) ? std::clamp(layer.timeSec / clip.duration, 0.0f, 1.0f)
                                        : 0.0f;
            layer.timeSec += dtSeconds * layer.playbackSpeed;
            bool wrapped = false;
            if (layer.looping && clip.duration > 1e-5f) {
                if (layer.timeSec >= clip.duration) {
                    layer.timeSec = std::fmod(layer.timeSec, clip.duration);
                    wrapped = true;
                }
            } else if (!layer.looping && layer.timeSec >= clip.duration) {
                layer.timeSec = clip.duration;
                layer.targetWeight = 0.0f;
            }
            const float currNorm =
                (clip.duration > 1e-5f) ? std::clamp(layer.timeSec / clip.duration, 0.0f, 1.0f)
                                        : 0.0f;
            if (dtSeconds > 0.0f) {
                clip.CollectTriggeredEvents(prevNorm, currNorm, wrapped, lastEvents_);
            }
            clip.SamplePose(skel, layer.timeSec, scratchLayerPose_);
            LocalPose blended;
            LocalPose::BlendMasked(outPose, scratchLayerPose_, layer.mask, layer.weight, blended);
            outPose = std::move(blended);
        }
    }

    // Clear one-shot triggers after transition evaluation
    for (auto& kv : triggers_) kv.second = false;
}

}  // namespace engine::animation
