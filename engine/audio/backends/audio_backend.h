#pragma once

#include <cstdint>
#include <memory>

#include "engine/audio/audio_mixer.h"

namespace engine::audio {

enum class AudioBackendPreference : uint8_t {
    Auto = 0u,       // Probe AAudio (Android) / ALSA (Linux), fallback to Null
    ForceNull = 1u,  // Deterministic offline Null backend (CI & headless tests)
};

// Abstract cross-platform audio output backend (Q-05 / ENG-C-01 Rule 4)
class IAudioBackend {
public:
    virtual ~IAudioBackend() = default;

    virtual bool Initialize(AudioMixer* mixer, uint32_t requestedSampleRate) = 0;
    virtual bool Start() = 0;
    virtual void Stop() = 0;
    virtual void Shutdown() = 0;

    virtual const char* GetName() const noexcept = 0;
    virtual uint32_t GetSampleRate() const noexcept = 0;
    virtual bool IsHardwareOutput() const noexcept = 0;
    virtual bool IsRunning() const noexcept = 0;

    // Deterministic offline pump (supported on NullAudioBackend for CI verification)
    virtual bool RenderOffline(float* outStereo, uint32_t frameCount) noexcept {
        (void)outStereo;
        (void)frameCount;
        return false;
    }
};

std::unique_ptr<IAudioBackend> CreateNullAudioBackend();
std::unique_ptr<IAudioBackend> CreateAAudioBackend();
std::unique_ptr<IAudioBackend> CreateAlsaAudioBackend();

}  // namespace engine::audio
