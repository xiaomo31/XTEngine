#include "engine/audio/backends/audio_backend.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <thread>

#if defined(__unix__) && !defined(__ANDROID__)
#include <dlfcn.h>
#endif

namespace engine::audio {

namespace {

#if defined(__unix__) && !defined(__ANDROID__)

// Minimal ALSA libasound.so.2 C ABI loaded via dlopen (zero compile-time dev package needed)
struct snd_pcm_t;
constexpr int kSndPcmStreamPlayback = 0;
constexpr int kSndPcmFormatFloatLe = 14;
constexpr int kSndPcmAccessRwInterleaved = 3;

using FnPcmOpen = int (*)(snd_pcm_t**, const char*, int, int);
using FnPcmClose = int (*)(snd_pcm_t*);
using FnPcmSetParams = int (*)(snd_pcm_t*, int, int, unsigned int, unsigned int, int, unsigned int);
using FnPcmPrepare = int (*)(snd_pcm_t*);
using FnPcmDrop = int (*)(snd_pcm_t*);
using FnPcmWriteI = long (*)(snd_pcm_t*, const void*, unsigned long);
using FnPcmRecover = int (*)(snd_pcm_t*, int, int);

class AlsaAudioBackend final : public IAudioBackend {
public:
    ~AlsaAudioBackend() override { Shutdown(); }

    bool Initialize(AudioMixer* mixer, uint32_t requestedSampleRate) override {
        Shutdown();
        if (!mixer) return false;
        mixer_ = mixer;

        libHandle_ = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!libHandle_) return false;

        auto loadSym = [&](auto& fnPtr, const char* sym) -> bool {
            fnPtr = reinterpret_cast<std::remove_reference_t<decltype(fnPtr)>>(
                dlsym(libHandle_, sym));
            return fnPtr != nullptr;
        };
        if (!loadSym(fnOpen_, "snd_pcm_open") || !loadSym(fnClose_, "snd_pcm_close") ||
            !loadSym(fnSetParams_, "snd_pcm_set_params") ||
            !loadSym(fnPrepare_, "snd_pcm_prepare") || !loadSym(fnDrop_, "snd_pcm_drop") ||
            !loadSym(fnWriteI_, "snd_pcm_writei") || !loadSym(fnRecover_, "snd_pcm_recover")) {
            Shutdown();
            return false;
        }

        if (fnOpen_(&pcm_, "default", kSndPcmStreamPlayback, 0) < 0 || !pcm_) {
            Shutdown();
            return false;
        }
        // 40ms latency target
        if (fnSetParams_(pcm_, kSndPcmFormatFloatLe, kSndPcmAccessRwInterleaved, 2u,
                         requestedSampleRate, 1, 40000u) < 0) {
            Shutdown();
            return false;
        }
        sampleRate_ = requestedSampleRate;
        mixer_->SetOutputSampleRate(sampleRate_);
        return true;
    }

    bool Start() override {
        if (!pcm_ || !mixer_) return false;
        if (running_.load(std::memory_order_acquire)) return true;
        (void)fnPrepare_(pcm_);
        running_.store(true, std::memory_order_release);
        thread_ = std::thread([this]() { ThreadMain(); });
        return true;
    }

    void Stop() override {
        if (running_.exchange(false, std::memory_order_acq_rel)) {
            if (pcm_ && fnDrop_) (void)fnDrop_(pcm_);
            if (thread_.joinable()) thread_.join();
        }
    }

    void Shutdown() override {
        Stop();
        if (pcm_ && fnClose_) {
            (void)fnClose_(pcm_);
            pcm_ = nullptr;
        }
        if (libHandle_) {
            dlclose(libHandle_);
            libHandle_ = nullptr;
        }
        mixer_ = nullptr;
    }

    const char* GetName() const noexcept override { return "ALSA"; }
    uint32_t GetSampleRate() const noexcept override { return sampleRate_; }
    bool IsHardwareOutput() const noexcept override { return true; }
    bool IsRunning() const noexcept override { return running_.load(std::memory_order_acquire); }

private:
    void ThreadMain() {
        constexpr uint32_t kPeriodFrames = 512u;
        std::array<float, kPeriodFrames * 2u> buf{};
        while (running_.load(std::memory_order_acquire)) {
            mixer_->RenderFrames(buf.data(), kPeriodFrames);
            long written = fnWriteI_(pcm_, buf.data(), kPeriodFrames);
            if (written < 0) {
                (void)fnRecover_(pcm_, static_cast<int>(written), 1);
            }
        }
    }

    void* libHandle_ = nullptr;
    snd_pcm_t* pcm_ = nullptr;
    AudioMixer* mixer_ = nullptr;
    uint32_t sampleRate_ = 48000u;
    std::atomic<bool> running_{false};
    std::thread thread_;

    FnPcmOpen fnOpen_ = nullptr;
    FnPcmClose fnClose_ = nullptr;
    FnPcmSetParams fnSetParams_ = nullptr;
    FnPcmPrepare fnPrepare_ = nullptr;
    FnPcmDrop fnDrop_ = nullptr;
    FnPcmWriteI fnWriteI_ = nullptr;
    FnPcmRecover fnRecover_ = nullptr;
};

#endif

}  // namespace

std::unique_ptr<IAudioBackend> CreateAlsaAudioBackend() {
#if defined(__unix__) && !defined(__ANDROID__)
    return std::make_unique<AlsaAudioBackend>();
#else
    return nullptr;
#endif
}

}  // namespace engine::audio
