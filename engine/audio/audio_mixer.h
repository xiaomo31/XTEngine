#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "engine/audio/spsc_queue.h"
#include "engine/core/math.h"

namespace engine::audio {

enum class AudioBus : uint8_t {
    Master = 0u,
    Ambient = 1u,
    Sfx = 2u,
    Voice = 3u,
    Count = 4u,
};

struct ListenerState {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
};

struct SpatialEvalResult {
    float distance = 0.0f;
    float attenuation = 1.0f;
    float pan = 0.0f;          // [-1 left .. +1 right]
    float gainLeft = 0.7071f;  // Equal-power L gain * attenuation
    float gainRight = 0.7071f; // Equal-power R gain * attenuation
    float dopplerRatio = 1.0f; // Pitch multiplier [0.5 .. 2.0]
    float lpfCutoffHz = 20000.0f;
};

struct VoiceSpatialParams {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    float minDistance = 1.5f;
    float maxDistance = 42.0f;
    float rolloff = 1.0f;
    float dopplerScale = 1.0f;
    bool spatialize = true;
};

// Pure analytical 3D spatializer (Inverse Distance Clamped + Equal-Power Pan + Air LPF + Doppler)
SpatialEvalResult EvaluateSpatial3D(const ListenerState& listener,
                                    const VoiceSpatialParams& src) noexcept;

enum class AudioCommandKind : uint8_t {
    RegisterClip = 0u,
    PlayVoice = 1u,
    StopVoice = 2u,
    StopAll = 3u,
    UpdateVoiceSpatial = 4u,
    UpdateVoiceGainPitch = 5u,
    SetListener = 6u,
    SetBusVolume = 7u,
    SetBusMute = 8u,
};

// Fixed-size POD command passed over LockFreeSpscQueue (zero heap allocation!)
struct AudioCommand {
    AudioCommandKind kind = AudioCommandKind::StopAll;
    uint32_t handleId = 0u;  // Voice ID or Clip ID
    uint32_t clipId = 0u;
    AudioBus bus = AudioBus::Sfx;
    bool flag = false;  // looping / spatialize / mute
    bool flag2 = false; // spatialize for PlayVoice
    float f0 = 0.0f;    // volume / minDistance / busVol
    float f1 = 1.0f;    // pitch / maxDistance
    float f2 = 1.0f;    // rolloff
    float f3 = 1.0f;    // dopplerScale
    Vec3 v0{};          // position / listener pos
    Vec3 v1{};          // velocity / listener vel
    Vec3 v2{};          // listener forward
    Vec3 v3{};          // listener up
    // Clip registration payload (immutable PCM pointer owned by AudioEngine until shutdown)
    const float* clipSamples = nullptr;
    uint32_t clipSampleRate = 48000u;
    uint32_t clipChannels = 1u;
    uint32_t clipFrameCount = 0u;
};

struct MixerTelemetry {
    uint32_t activeVoices = 0u;
    uint64_t totalRenderedFrames = 0u;
    uint64_t droppedCommands = 0u;
    float rmsLeft = 0.0f;
    float rmsRight = 0.0f;
};

// ENG-C-09: Real-time safe, lock-free, allocation-free 3D Spatial Audio Mixer.
// Main thread calls EnqueueCommand(); audio callback thread calls RenderFrames().
class AudioMixer {
public:
    static constexpr uint32_t kMaxClips = 64u;
    static constexpr uint32_t kMaxVoices = 64u;
    static constexpr size_t kCommandQueueCapacity = 1024u;

    AudioMixer() = default;

    void Reset(uint32_t outputSampleRate = 48000u) noexcept;
    void SetOutputSampleRate(uint32_t sampleRate) noexcept;
    uint32_t GetOutputSampleRate() const noexcept { return outputSampleRate_; }

    // Wait-free push from main/game thread
    bool EnqueueCommand(const AudioCommand& cmd) noexcept;

    // REAL-TIME AUDIO CALLBACK ENTRYPOINT (ENG-C-09):
    // Strictly ZERO locks, ZERO heap allocations, ZERO file I/O!
    // Renders interleaved stereo float samples [-1..+1] into outStereo (2 * frameCount floats).
    void RenderFrames(float* outStereo, uint32_t frameCount) noexcept;

    MixerTelemetry GetTelemetry() const noexcept;

private:
    struct ClipSlot {
        const float* samples = nullptr;
        uint32_t sampleRate = 48000u;
        uint32_t channels = 1u;
        uint32_t frameCount = 0u;
        bool valid = false;
    };

    struct Voice {
        bool active = false;
        uint32_t voiceId = 0u;
        uint32_t clipId = 0u;
        AudioBus bus = AudioBus::Sfx;
        bool looping = false;
        double playhead = 0.0;  // Fractional frame cursor in source clip
        float volume = 1.0f;
        float pitch = 1.0f;
        VoiceSpatialParams spatial{};
        // Per-voice smooth gain/LPF state to prevent clicks/zipper noise
        float smoothedGainL = 0.0f;
        float smoothedGainR = 0.0f;
        float lpfStateL = 0.0f;
        float lpfStateR = 0.0f;
        bool gainsInitialized = false;
    };

    void ProcessCommands() noexcept;
    Voice* FindVoiceById(uint32_t voiceId) noexcept;
    Voice* AllocateVoiceSlot(uint32_t voiceId) noexcept;

    uint32_t outputSampleRate_ = 48000u;
    LockFreeSpscQueue<AudioCommand, kCommandQueueCapacity> cmdQueue_{};

    std::array<ClipSlot, kMaxClips> clips_{};
    std::array<Voice, kMaxVoices> voices_{};
    ListenerState listener_{};

    std::array<float, static_cast<size_t>(AudioBus::Count)> busVolumes_{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<bool, static_cast<size_t>(AudioBus::Count)> busMuted_{false, false, false, false};

    std::atomic<uint32_t> activeVoiceCount_{0u};
    std::atomic<uint64_t> totalRenderedFrames_{0u};
    std::atomic<uint64_t> droppedCommands_{0u};
    std::atomic<float> rmsLeft_{0.0f};
    std::atomic<float> rmsRight_{0.0f};
};

}  // namespace engine::audio
