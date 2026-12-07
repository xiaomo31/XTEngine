#include "engine/audio/backends/audio_backend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#if defined(__unix__) || defined(__ANDROID__)
#include <dlfcn.h>
#endif

namespace engine::audio {

namespace {

#if defined(__unix__) || defined(__ANDROID__)

// Stable Android AAudio C ABI (API 26+) loaded dynamically via dlopen("libaaudio.so")
struct AAudioStreamBuilder;
struct AAudioStream;

constexpr int32_t kAAudioOk = 0;
constexpr int32_t kAAudioDirectionOutput = 0;
constexpr int32_t kAAudioFormatPcmI16 = 1;
constexpr int32_t kAAudioFormatPcmFloat = 2;
constexpr int32_t kAAudioSharingModeShared = 1;
constexpr int32_t kAAudioPerformanceModeNone = 10;
constexpr int32_t kAAudioPerformanceModeLowLatency = 12;
constexpr int32_t kAAudioUsageMedia = 1;
constexpr int32_t kAAudioContentTypeMusic = 2;
constexpr int32_t kAAudioCallbackContinue = 0;

using AAudioDataCallbackFn = int32_t (*)(AAudioStream*, void*, void*, int32_t);
using FnCreateBuilder = int32_t (*)(AAudioStreamBuilder**);
using FnDeleteBuilder = int32_t (*)(AAudioStreamBuilder*);
using FnBuilderSetInt = void (*)(AAudioStreamBuilder*, int32_t);
using FnBuilderSetDataCb = void (*)(AAudioStreamBuilder*, AAudioDataCallbackFn, void*);
using FnBuilderOpen = int32_t (*)(AAudioStreamBuilder*, AAudioStream**);
using FnStreamOp = int32_t (*)(AAudioStream*);
using FnStreamGetInt = int32_t (*)(AAudioStream*);

class AAudioBackend final : public IAudioBackend {
public:
    ~AAudioBackend() override { Shutdown(); }

    bool Initialize(AudioMixer* mixer, uint32_t requestedSampleRate) override {
        Shutdown();
        if (!mixer) return false;
        mixer_ = mixer;

        libHandle_ = dlopen("libaaudio.so", RTLD_NOW | RTLD_LOCAL);
        if (!libHandle_) {
            libHandle_ = dlopen("/system/lib64/libaaudio.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (!libHandle_) return false;

        auto loadSym = [&](auto& fnPtr, const char* sym) -> bool {
            fnPtr = reinterpret_cast<std::remove_reference_t<decltype(fnPtr)>>(
                dlsym(libHandle_, sym));
            return fnPtr != nullptr;
        };

        if (!loadSym(fnCreateBuilder_, "AAudio_createStreamBuilder") ||
            !loadSym(fnDeleteBuilder_, "AAudioStreamBuilder_delete") ||
            !loadSym(fnSetDirection_, "AAudioStreamBuilder_setDirection") ||
            !loadSym(fnSetSharingMode_, "AAudioStreamBuilder_setSharingMode") ||
            !loadSym(fnSetPerfMode_, "AAudioStreamBuilder_setPerformanceMode") ||
            !loadSym(fnSetFormat_, "AAudioStreamBuilder_setFormat") ||
            !loadSym(fnSetChannelCount_, "AAudioStreamBuilder_setChannelCount") ||
            !loadSym(fnSetSampleRate_, "AAudioStreamBuilder_setSampleRate") ||
            !loadSym(fnSetDataCallback_, "AAudioStreamBuilder_setDataCallback") ||
            !loadSym(fnOpenStream_, "AAudioStreamBuilder_openStream") ||
            !loadSym(fnRequestStart_, "AAudioStream_requestStart") ||
            !loadSym(fnRequestStop_, "AAudioStream_requestStop") ||
            !loadSym(fnClose_, "AAudioStream_close") ||
            !loadSym(fnGetSampleRate_, "AAudioStream_getSampleRate") ||
            !loadSym(fnGetFormat_, "AAudioStream_getFormat")) {
            Shutdown();
            return false;
        }

        // Optional API 28+ media usage/content-type routing hints (routes cleanly to Android Media volume)
        (void)loadSym(fnSetUsage_, "AAudioStreamBuilder_setUsage");
        (void)loadSym(fnSetContentType_, "AAudioStreamBuilder_setContentType");

        AAudioStreamBuilder* builder = nullptr;
        if (fnCreateBuilder_(&builder) != kAAudioOk || !builder) {
            Shutdown();
            return false;
        }

        fnSetDirection_(builder, kAAudioDirectionOutput);
        fnSetSharingMode_(builder, kAAudioSharingModeShared);
        fnSetPerfMode_(builder, kAAudioPerformanceModeLowLatency);
        if (fnSetUsage_) fnSetUsage_(builder, kAAudioUsageMedia);
        if (fnSetContentType_) fnSetContentType_(builder, kAAudioContentTypeMusic);
        fnSetChannelCount_(builder, 2);
        fnSetSampleRate_(builder, static_cast<int32_t>(requestedSampleRate));
        fnSetFormat_(builder, kAAudioFormatPcmFloat);
        fnSetDataCallback_(builder, &AAudioBackend::OnDataCallback, this);

        int32_t res = fnOpenStream_(builder, &stream_);
        if (res != kAAudioOk || !stream_) {
            // Fallback to PCM_I16 if device rejects PCM_FLOAT
            fnSetFormat_(builder, kAAudioFormatPcmI16);
            res = fnOpenStream_(builder, &stream_);
        }
        if (res != kAAudioOk || !stream_) {
            // Fallback to normal performance mode if low-latency path is unavailable
            fnSetPerfMode_(builder, kAAudioPerformanceModeNone);
            fnSetFormat_(builder, kAAudioFormatPcmFloat);
            res = fnOpenStream_(builder, &stream_);
        }
        fnDeleteBuilder_(builder);
        if (res != kAAudioOk || !stream_) {
            Shutdown();
            return false;
        }

        const int32_t actualRate = fnGetSampleRate_(stream_);
        sampleRate_ = (actualRate >= 8000) ? static_cast<uint32_t>(actualRate) : requestedSampleRate;
        format_ = fnGetFormat_(stream_);
        mixer_->SetOutputSampleRate(sampleRate_);
        return true;
    }

    bool Start() override {
        if (!stream_ || !fnRequestStart_) return false;
        if (running_) return true;
        if (fnRequestStart_(stream_) != kAAudioOk) return false;
        running_ = true;
        return true;
    }

    void Stop() override {
        if (stream_ && running_ && fnRequestStop_) {
            (void)fnRequestStop_(stream_);
        }
        running_ = false;
    }

    void Shutdown() override {
        Stop();
        if (stream_ && fnClose_) {
            (void)fnClose_(stream_);
            stream_ = nullptr;
        }
        if (libHandle_) {
            dlclose(libHandle_);
            libHandle_ = nullptr;
        }
        mixer_ = nullptr;
    }

    const char* GetName() const noexcept override { return "AAudio"; }
    uint32_t GetSampleRate() const noexcept override { return sampleRate_; }
    bool IsHardwareOutput() const noexcept override { return true; }
    bool IsRunning() const noexcept override { return running_; }

private:
    // ENG-C-09: Real-time AAudio callback — ZERO mutexes, ZERO heap allocation, ZERO I/O
    static int32_t OnDataCallback(AAudioStream*, void* userData, void* audioData,
                                  int32_t numFrames) noexcept {
        auto* self = static_cast<AAudioBackend*>(userData);
        if (!self || !self->mixer_ || !audioData || numFrames <= 0) {
            return kAAudioCallbackContinue;
        }
        const uint32_t total = static_cast<uint32_t>(numFrames);
        if (self->format_ == kAAudioFormatPcmFloat) {
            self->mixer_->RenderFrames(static_cast<float*>(audioData), total);
        } else if (self->format_ == kAAudioFormatPcmI16) {
            auto* dst = static_cast<int16_t*>(audioData);
            uint32_t done = 0u;
            while (done < total) {
                const uint32_t chunk = std::min<uint32_t>(total - done, kI16ChunkFrames);
                self->mixer_->RenderFrames(self->i16Scratch_.data(), chunk);
                for (uint32_t i = 0u; i < chunk * 2u; ++i) {
                    const float clamped = std::clamp(self->i16Scratch_[i], -1.0f, 1.0f);
                    dst[(done * 2u) + i] = static_cast<int16_t>(clamped * 32767.0f);
                }
                done += chunk;
            }
        }
        return kAAudioCallbackContinue;
    }

    static constexpr uint32_t kI16ChunkFrames = 512u;

    void* libHandle_ = nullptr;
    AAudioStream* stream_ = nullptr;
    AudioMixer* mixer_ = nullptr;
    uint32_t sampleRate_ = 48000u;
    int32_t format_ = kAAudioFormatPcmFloat;
    bool running_ = false;
    std::array<float, kI16ChunkFrames * 2u> i16Scratch_{};

    FnCreateBuilder fnCreateBuilder_ = nullptr;
    FnDeleteBuilder fnDeleteBuilder_ = nullptr;
    FnBuilderSetInt fnSetDirection_ = nullptr;
    FnBuilderSetInt fnSetSharingMode_ = nullptr;
    FnBuilderSetInt fnSetPerfMode_ = nullptr;
    FnBuilderSetInt fnSetUsage_ = nullptr;
    FnBuilderSetInt fnSetContentType_ = nullptr;
    FnBuilderSetInt fnSetFormat_ = nullptr;
    FnBuilderSetInt fnSetChannelCount_ = nullptr;
    FnBuilderSetInt fnSetSampleRate_ = nullptr;
    FnBuilderSetDataCb fnSetDataCallback_ = nullptr;
    FnBuilderOpen fnOpenStream_ = nullptr;
    FnStreamOp fnRequestStart_ = nullptr;
    FnStreamOp fnRequestStop_ = nullptr;
    FnStreamOp fnClose_ = nullptr;
    FnStreamGetInt fnGetSampleRate_ = nullptr;
    FnStreamGetInt fnGetFormat_ = nullptr;
};

#endif

}  // namespace

std::unique_ptr<IAudioBackend> CreateAAudioBackend() {
#if defined(__unix__) || defined(__ANDROID__)
    return std::make_unique<AAudioBackend>();
#else
    return nullptr;
#endif
}

}  // namespace engine::audio
