#include "engine/audio/audio_mixer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::audio {

namespace {
constexpr float kPi = 3.14159265359f;
constexpr float kTwoPi = 6.28318530718f;
constexpr float kSpeedOfSound = 343.0f;
}  // namespace

SpatialEvalResult EvaluateSpatial3D(const ListenerState& listener,
                                    const VoiceSpatialParams& src) noexcept {
    SpatialEvalResult out{};
    if (!src.spatialize) {
        out.distance = 0.0f;
        out.attenuation = 1.0f;
        out.pan = 0.0f;
        out.gainLeft = 1.0f;
        out.gainRight = 1.0f;
        out.dopplerRatio = 1.0f;
        out.lpfCutoffHz = 20000.0f;
        return out;
    }

    const Vec3 delta = src.position - listener.position;
    const float dist = Length(delta);
    out.distance = dist;

    const float minD = std::max(src.minDistance, 0.05f);
    const float maxD = std::max(src.maxDistance, minD + 0.05f);
    const float rolloff = std::max(src.rolloff, 0.0f);
    const float clampedD = std::clamp(dist, minD, maxD);

    // Inverse Distance Clamped attenuation
    const float denom = minD + rolloff * (clampedD - minD);
    out.attenuation = (denom > 1e-5f) ? (minD / denom) : 1.0f;

    // Equal-power stereo panning using listener right axis
    const Vec3 toSrc = (dist > 1e-4f) ? (delta / dist) : listener.forward;
    const float pan = std::clamp(Dot(toSrc, listener.right), -1.0f, 1.0f);
    out.pan = pan;
    const float angle = (pan + 1.0f) * (0.25f * kPi);
    out.gainLeft = std::cos(angle) * out.attenuation;
    out.gainRight = std::sin(angle) * out.attenuation;

    // Air absorption distance low-pass cutoff (octave-spaced: 20 kHz near -> 1.2 kHz far)
    const float distNorm = std::clamp((dist - minD) / std::max(maxD - minD, 1.0f), 0.0f, 1.0f);
    out.lpfCutoffHz = 20000.0f * std::pow(1200.0f / 20000.0f, distNorm);

    // Physical Doppler shift along source-listener radial axis
    const float dScale = std::clamp(src.dopplerScale, 0.0f, 3.0f);
    if (dScale > 1e-4f && dist > 1e-4f) {
        const float vListener = Dot(listener.velocity, toSrc);
        const float vSource = Dot(src.velocity, toSrc);
        const float num = std::max(kSpeedOfSound + dScale * vListener, 34.3f);
        const float den = std::max(kSpeedOfSound + dScale * vSource, 34.3f);
        out.dopplerRatio = std::clamp(num / den, 0.5f, 2.0f);
    } else {
        out.dopplerRatio = 1.0f;
    }

    return out;
}

void AudioMixer::Reset(uint32_t outputSampleRate) noexcept {
    outputSampleRate_ = std::max<uint32_t>(8000u, outputSampleRate);
    cmdQueue_.Clear();
    for (auto& c : clips_) c = ClipSlot{};
    for (auto& v : voices_) v = Voice{};
    listener_ = ListenerState{};
    busVolumes_ = {1.0f, 1.0f, 1.0f, 1.0f};
    busMuted_ = {false, false, false, false};
    activeVoiceCount_.store(0u, std::memory_order_relaxed);
    totalRenderedFrames_.store(0u, std::memory_order_relaxed);
    droppedCommands_.store(0u, std::memory_order_relaxed);
    rmsLeft_.store(0.0f, std::memory_order_relaxed);
    rmsRight_.store(0.0f, std::memory_order_relaxed);
}

void AudioMixer::SetOutputSampleRate(uint32_t sampleRate) noexcept {
    outputSampleRate_ = std::max<uint32_t>(8000u, sampleRate);
}

bool AudioMixer::EnqueueCommand(const AudioCommand& cmd) noexcept {
    if (!cmdQueue_.Push(cmd)) {
        droppedCommands_.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    return true;
}

MixerTelemetry AudioMixer::GetTelemetry() const noexcept {
    MixerTelemetry t{};
    t.activeVoices = activeVoiceCount_.load(std::memory_order_relaxed);
    t.totalRenderedFrames = totalRenderedFrames_.load(std::memory_order_relaxed);
    t.droppedCommands = droppedCommands_.load(std::memory_order_relaxed);
    t.rmsLeft = rmsLeft_.load(std::memory_order_relaxed);
    t.rmsRight = rmsRight_.load(std::memory_order_relaxed);
    return t;
}

AudioMixer::Voice* AudioMixer::FindVoiceById(uint32_t voiceId) noexcept {
    if (voiceId == 0u) return nullptr;
    for (auto& v : voices_) {
        if (v.active && v.voiceId == voiceId) return &v;
    }
    return nullptr;
}

AudioMixer::Voice* AudioMixer::AllocateVoiceSlot(uint32_t voiceId) noexcept {
    if (Voice* existing = FindVoiceById(voiceId)) return existing;
    for (auto& v : voices_) {
        if (!v.active) return &v;
    }
    // Voice stealing fallback: steal oldest non-looping SFX voice, or slot 0
    for (auto& v : voices_) {
        if (!v.looping) return &v;
    }
    return &voices_[0];
}

void AudioMixer::ProcessCommands() noexcept {
    AudioCommand cmd{};
    while (cmdQueue_.Pop(cmd)) {
        switch (cmd.kind) {
            case AudioCommandKind::RegisterClip: {
                if (cmd.handleId < kMaxClips && cmd.clipSamples && cmd.clipFrameCount > 0u) {
                    ClipSlot& cs = clips_[cmd.handleId];
                    cs.samples = cmd.clipSamples;
                    cs.sampleRate = std::max<uint32_t>(8000u, cmd.clipSampleRate);
                    cs.channels = (cmd.clipChannels == 2u) ? 2u : 1u;
                    cs.frameCount = cmd.clipFrameCount;
                    cs.valid = true;
                }
                break;
            }
            case AudioCommandKind::PlayVoice: {
                if (cmd.clipId >= kMaxClips || !clips_[cmd.clipId].valid) break;
                Voice* v = AllocateVoiceSlot(cmd.handleId);
                if (!v) break;
                *v = Voice{};
                v->active = true;
                v->voiceId = cmd.handleId;
                v->clipId = cmd.clipId;
                v->bus = (static_cast<size_t>(cmd.bus) < static_cast<size_t>(AudioBus::Count))
                             ? cmd.bus
                             : AudioBus::Sfx;
                v->looping = cmd.flag;
                v->playhead = 0.0;
                v->volume = std::clamp(cmd.f0, 0.0f, 4.0f);
                v->pitch = std::clamp(cmd.f1, 0.1f, 4.0f);
                v->spatial.position = cmd.v0;
                v->spatial.velocity = cmd.v1;
                v->spatial.minDistance = std::max(cmd.v2.x, 0.05f);
                v->spatial.maxDistance = std::max(cmd.v2.y, v->spatial.minDistance + 0.05f);
                v->spatial.rolloff = std::max(cmd.v2.z, 0.0f);
                v->spatial.dopplerScale = std::clamp(cmd.f3, 0.0f, 3.0f);
                v->spatial.spatialize = cmd.flag2;
                v->gainsInitialized = false;
                break;
            }
            case AudioCommandKind::StopVoice: {
                if (Voice* v = FindVoiceById(cmd.handleId)) {
                    v->active = false;
                }
                break;
            }
            case AudioCommandKind::StopAll: {
                for (auto& v : voices_) v.active = false;
                break;
            }
            case AudioCommandKind::UpdateVoiceSpatial: {
                if (Voice* v = FindVoiceById(cmd.handleId)) {
                    v->spatial.position = cmd.v0;
                    v->spatial.velocity = cmd.v1;
                    v->spatial.minDistance = std::max(cmd.f0, 0.05f);
                    v->spatial.maxDistance = std::max(cmd.f1, v->spatial.minDistance + 0.05f);
                    v->spatial.rolloff = std::max(cmd.f2, 0.0f);
                    v->spatial.dopplerScale = std::clamp(cmd.f3, 0.0f, 3.0f);
                    v->spatial.spatialize = cmd.flag;
                }
                break;
            }
            case AudioCommandKind::UpdateVoiceGainPitch: {
                if (Voice* v = FindVoiceById(cmd.handleId)) {
                    v->volume = std::clamp(cmd.f0, 0.0f, 4.0f);
                    v->pitch = std::clamp(cmd.f1, 0.1f, 4.0f);
                }
                break;
            }
            case AudioCommandKind::SetListener: {
                listener_.position = cmd.v0;
                listener_.velocity = cmd.v1;
                listener_.forward = Normalize(cmd.v2, {0.0f, 0.0f, -1.0f});
                listener_.up = Normalize(cmd.v3, {0.0f, 1.0f, 0.0f});
                listener_.right =
                    Normalize(Cross(listener_.forward, listener_.up), {1.0f, 0.0f, 0.0f});
                listener_.up = Normalize(Cross(listener_.right, listener_.forward),
                                         {0.0f, 1.0f, 0.0f});
                break;
            }
            case AudioCommandKind::SetBusVolume: {
                const size_t bi = static_cast<size_t>(cmd.bus);
                if (bi < static_cast<size_t>(AudioBus::Count)) {
                    busVolumes_[bi] = std::clamp(cmd.f0, 0.0f, 2.0f);
                }
                break;
            }
            case AudioCommandKind::SetBusMute: {
                const size_t bi = static_cast<size_t>(cmd.bus);
                if (bi < static_cast<size_t>(AudioBus::Count)) {
                    busMuted_[bi] = cmd.flag;
                }
                break;
            }
        }
    }
}

void AudioMixer::RenderFrames(float* outStereo, uint32_t frameCount) noexcept {
    if (!outStereo || frameCount == 0u) return;

    // 1. Drain wait-free SPSC command queue
    ProcessCommands();

    // 2. Zero output stereo accumulation buffer
    std::memset(outStereo, 0, static_cast<size_t>(frameCount) * 2u * sizeof(float));

    const bool masterMuted = busMuted_[static_cast<size_t>(AudioBus::Master)];
    const float masterVol = masterMuted ? 0.0f : busVolumes_[static_cast<size_t>(AudioBus::Master)];
    const float invOutRate = 1.0f / static_cast<float>(outputSampleRate_);

    uint32_t activeCount = 0u;

    // 3. Mix all active voices with linear resampling, 3D spatialization, LPF & Doppler
    for (auto& v : voices_) {
        if (!v.active) continue;
        if (v.clipId >= kMaxClips || !clips_[v.clipId].valid) {
            v.active = false;
            continue;
        }
        const ClipSlot& clip = clips_[v.clipId];
        const size_t busIdx = static_cast<size_t>(v.bus);
        const float busGain =
            (busIdx < static_cast<size_t>(AudioBus::Count) && !busMuted_[busIdx])
                ? busVolumes_[busIdx]
                : 0.0f;

        const SpatialEvalResult sp = EvaluateSpatial3D(listener_, v.spatial);
        const float totalScale = v.volume * busGain * masterVol;
        const float targetGainL = sp.gainLeft * totalScale;
        const float targetGainR = sp.gainRight * totalScale;

        if (!v.gainsInitialized) {
            v.smoothedGainL = targetGainL;
            v.smoothedGainR = targetGainR;
            v.gainsInitialized = true;
        }

        const float lpfAlpha =
            std::clamp(1.0f - std::exp(-kTwoPi * sp.lpfCutoffHz * invOutRate), 0.02f, 1.0f);
        const double step =
            (static_cast<double>(clip.sampleRate) * static_cast<double>(invOutRate)) *
            static_cast<double>(v.pitch) * static_cast<double>(sp.dopplerRatio);

        const uint32_t rampFrames = std::min<uint32_t>(frameCount, 64u);
        const float gainDeltaL =
            (targetGainL - v.smoothedGainL) / static_cast<float>(rampFrames);
        const float gainDeltaR =
            (targetGainR - v.smoothedGainR) / static_cast<float>(rampFrames);
        const uint32_t maxIdx = clip.frameCount - 1u;

        for (uint32_t f = 0u; f < frameCount; ++f) {
            if (v.playhead >= static_cast<double>(clip.frameCount)) {
                if (v.looping) {
                    v.playhead = std::fmod(v.playhead, static_cast<double>(clip.frameCount));
                    if (v.playhead < 0.0) v.playhead += static_cast<double>(clip.frameCount);
                } else {
                    v.active = false;
                    break;
                }
            }

            const uint32_t i0 = std::min<uint32_t>(static_cast<uint32_t>(v.playhead), maxIdx);
            const uint32_t i1 = v.looping ? ((i0 + 1u) % clip.frameCount)
                                          : std::min<uint32_t>(i0 + 1u, maxIdx);
            const float frac = static_cast<float>(v.playhead - std::floor(v.playhead));

            float sL = 0.0f;
            float sR = 0.0f;
            if (clip.channels == 1u) {
                const float s = clip.samples[i0] + (clip.samples[i1] - clip.samples[i0]) * frac;
                sL = s;
                sR = s;
            } else {
                const size_t o0 = static_cast<size_t>(i0) * 2u;
                const size_t o1 = static_cast<size_t>(i1) * 2u;
                sL = clip.samples[o0] + (clip.samples[o1] - clip.samples[o0]) * frac;
                sR = clip.samples[o0 + 1u] + (clip.samples[o1 + 1u] - clip.samples[o0 + 1u]) * frac;
            }

            // One-pole distance air-absorption low-pass filter
            v.lpfStateL += lpfAlpha * (sL - v.lpfStateL);
            v.lpfStateR += lpfAlpha * (sR - v.lpfStateR);

            // Smooth linear gain ramp prevents zipper/pop artifacts without exponential tails
            if (f + 1u < rampFrames) {
                v.smoothedGainL += gainDeltaL;
                v.smoothedGainR += gainDeltaR;
            } else {
                v.smoothedGainL = targetGainL;
                v.smoothedGainR = targetGainR;
            }

            outStereo[static_cast<size_t>(f) * 2u + 0u] += v.lpfStateL * v.smoothedGainL;
            outStereo[static_cast<size_t>(f) * 2u + 1u] += v.lpfStateR * v.smoothedGainR;

            v.playhead += step;
        }

        if (v.active) ++activeCount;
    }

    // 4. Master soft-clipping limiter (tanh prevents harsh digital clipping) + RMS VU telemetry
    double sumSqL = 0.0;
    double sumSqR = 0.0;
    for (uint32_t f = 0u; f < frameCount; ++f) {
        float& l = outStereo[static_cast<size_t>(f) * 2u + 0u];
        float& r = outStereo[static_cast<size_t>(f) * 2u + 1u];
        if (std::fabs(l) > 0.92f) l = std::tanh(l);
        if (std::fabs(r) > 0.92f) r = std::tanh(r);
        sumSqL += static_cast<double>(l) * static_cast<double>(l);
        sumSqR += static_cast<double>(r) * static_cast<double>(r);
    }

    const float invF = 1.0f / static_cast<float>(frameCount);
    rmsLeft_.store(static_cast<float>(std::sqrt(sumSqL * invF)), std::memory_order_relaxed);
    rmsRight_.store(static_cast<float>(std::sqrt(sumSqR * invF)), std::memory_order_relaxed);
    activeVoiceCount_.store(activeCount, std::memory_order_relaxed);
    totalRenderedFrames_.fetch_add(frameCount, std::memory_order_relaxed);
}

}  // namespace engine::audio
