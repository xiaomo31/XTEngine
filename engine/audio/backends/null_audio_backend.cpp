#include "engine/audio/backends/audio_backend.h"

#include <algorithm>

namespace engine::audio {

namespace {

// Deterministic, zero-hardware Null audio backend for headless CI & sample-exact DSP verification
class NullAudioBackend final : public IAudioBackend {
public:
    bool Initialize(AudioMixer* mixer, uint32_t requestedSampleRate) override {
        if (!mixer) return false;
        mixer_ = mixer;
        sampleRate_ = std::max<uint32_t>(8000u, requestedSampleRate);
        mixer_->SetOutputSampleRate(sampleRate_);
        initialized_ = true;
        return true;
    }

    bool Start() override {
        if (!initialized_) return false;
        running_ = true;
        return true;
    }

    void Stop() override { running_ = false; }

    void Shutdown() override {
        running_ = false;
        initialized_ = false;
        mixer_ = nullptr;
    }

    const char* GetName() const noexcept override { return "NullAudio"; }
    uint32_t GetSampleRate() const noexcept override { return sampleRate_; }
    bool IsHardwareOutput() const noexcept override { return false; }
    bool IsRunning() const noexcept override { return running_; }

    bool RenderOffline(float* outStereo, uint32_t frameCount) noexcept override {
        if (!initialized_ || !mixer_ || !outStereo || frameCount == 0u) return false;
        mixer_->RenderFrames(outStereo, frameCount);
        return true;
    }

private:
    AudioMixer* mixer_ = nullptr;
    uint32_t sampleRate_ = 48000u;
    bool initialized_ = false;
    bool running_ = false;
};

}  // namespace

std::unique_ptr<IAudioBackend> CreateNullAudioBackend() {
    return std::make_unique<NullAudioBackend>();
}

}  // namespace engine::audio
