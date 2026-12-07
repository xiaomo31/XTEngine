#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/audio/audio_mixer.h"
#include "engine/audio/backends/audio_backend.h"
#include "engine/audio/wav_codec.h"
#include "engine/core/math.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"

namespace engine::audio {

struct AudioEngineConfig {
    uint32_t sampleRate = 48000u;
    AudioBackendPreference backend = AudioBackendPreference::Auto;
    bool registerBuiltinSoundBank = true;
};

struct AudioStats {
    std::string backendName = "None";
    bool hardwareOutput = false;
    bool running = false;
    uint32_t sampleRate = 48000u;
    uint32_t registeredClips = 0u;
    uint32_t activeVoices = 0u;
    uint64_t totalRenderedFrames = 0u;
    uint64_t droppedCommands = 0u;
    float rmsLeft = 0.0f;
    float rmsRight = 0.0f;
    float masterVolume = 1.0f;
    bool masterMuted = false;
};

// E6: 3D Spatial Audio Engine orchestrating lock-free AudioMixer, cross-platform backends
// (AAudio / ALSA / Null), WAV decoding, procedural soundbank & ECS source/listener sync.
class AudioEngine {
public:
    static constexpr uint32_t kInvalidClip = 0xFFFFFFFFu;

    AudioEngine() = default;
    ~AudioEngine() { Shutdown(); }

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool Initialize(const AudioEngineConfig& config = {});
    void Shutdown();

    bool IsInitialized() const noexcept { return initialized_; }

    // Clip management (immutable PCM storage owned until Shutdown for lock-free audio thread safety)
    uint32_t RegisterClip(AudioClipData clip);
    uint32_t LoadWavFromVfs(const Vfs& vfs, std::string_view vfsPath,
                            std::string_view clipName = {}, std::string* outErr = nullptr);
    uint32_t FindClipId(std::string_view name) const noexcept;
    std::vector<std::string> GetRegisteredClipNames() const;

    // Bus mixer controls
    void SetBusVolume(AudioBus bus, float volume);
    float GetBusVolume(AudioBus bus) const noexcept;
    void SetBusMuted(AudioBus bus, bool muted);
    bool IsBusMuted(AudioBus bus) const noexcept;
    bool ToggleMasterMute();

    // Direct playback API
    uint32_t PlayVoice(uint32_t clipId, float volume = 1.0f, float pitch = 1.0f,
                       bool looping = false, AudioBus bus = AudioBus::Sfx,
                       const VoiceSpatialParams* spatial = nullptr);
    uint32_t PlayOneShot3D(std::string_view clipName, const Vec3& worldPos, float volume = 0.85f,
                           float pitch = 1.0f, AudioBus bus = AudioBus::Sfx,
                           const Vec3& velocity = {}, float minDist = 1.5f, float maxDist = 36.0f);
    void UpdateVoiceSpatial(uint32_t voiceId, const VoiceSpatialParams& spatial);
    void UpdateVoiceGainPitch(uint32_t voiceId, float volume, float pitch);
    void StopVoice(uint32_t voiceId);
    void StopAllVoices();

    void SetListener(const Vec3& pos, const Vec3& vel, const Vec3& forward, const Vec3& up);

    // Syncs ECS AudioListenerComponent (or fallback camera) & AudioSourceComponent voices
    void SyncWorld(ecs::World& world, const Vec3& fallbackListenerPos,
                   const Vec3& fallbackListenerFwd, const Vec3& fallbackListenerUp,
                   float dtSeconds, bool simulationActive = true);

    // Clears entity-to-voice bindings (e.g. on PIE rollback or world reload)
    void ResetWorldBindings();

    // Deterministic offline rendering (NullAudioBackend — used in headless CI tests)
    bool RenderOffline(float* outStereo, uint32_t frameCount) noexcept;

    AudioStats GetStats() const;

private:
    struct EntityVoiceState {
        ecs::EntityId entity = ecs::kInvalidEntity;
        uint32_t voiceId = 0u;
        std::string clipName;
        Vec3 prevWorldPos{};
        bool hasPrevPos = false;
    };

    AudioEngineConfig config_{};
    AudioMixer mixer_{};
    std::unique_ptr<IAudioBackend> backend_;
    bool initialized_ = false;

    std::vector<std::unique_ptr<AudioClipData>> ownedClips_;
    std::unordered_map<std::string, uint32_t> clipNameToId_;

    std::array<float, static_cast<size_t>(AudioBus::Count)> busVolumes_{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<bool, static_cast<size_t>(AudioBus::Count)> busMuted_{false, false, false, false};

    uint32_t nextVoiceId_ = 1u;
    std::unordered_map<uint64_t, EntityVoiceState> entityVoices_;
    Vec3 prevListenerPos_{};
    bool hasPrevListenerPos_ = false;
    ListenerState lastListener_{};
};

}  // namespace engine::audio
