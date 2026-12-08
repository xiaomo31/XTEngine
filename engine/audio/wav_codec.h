#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace engine::audio {

// Decoded floating-point PCM buffer normalized to [-1.0, +1.0], interleaved channels (1 or 2)
struct AudioClipData {
    std::string name;
    uint32_t sampleRate = 48000u;
    uint32_t channels = 1u;   // 1 = mono, 2 = stereo
    uint32_t frameCount = 0u;
    std::vector<float> samples;  // size == frameCount * channels

    bool IsValid() const noexcept {
        return sampleRate > 0u && (channels == 1u || channels == 2u) && frameCount > 0u &&
               samples.size() >= static_cast<size_t>(frameCount) * channels;
    }

    float DurationSeconds() const noexcept {
        return (sampleRate > 0u) ? (static_cast<float>(frameCount) / static_cast<float>(sampleRate))
                                 : 0.0f;
    }
};

// Zero-dependency RIFF/WAVE decoder (8/16/24/32-bit PCM & 32-bit IEEE float, mono/stereo)
bool DecodeWav(std::span<const uint8_t> bytes, AudioClipData& outClip,
               std::string* outError = nullptr);

// Zero-dependency RIFF/WAVE 16-bit PCM encoder (useful for VFS round-trip & asset baking)
std::vector<uint8_t> EncodeWavPcm16(const AudioClipData& clip);

// Built-in zero-bloat procedural marine/harbor soundbank synthesizer
namespace synth {
AudioClipData MakeSineTone(const std::string& name, float freqHz, float durationSec,
                           uint32_t sampleRate = 48000u, float amplitude = 0.7f);
AudioClipData MakeOceanSurfLoop(float durationSec = 4.0f, uint32_t sampleRate = 48000u);
AudioClipData MakeBuoyBellChime(float durationSec = 2.6f, uint32_t sampleRate = 48000u);
AudioClipData MakeWoodFootstep(uint32_t sampleRate = 48000u);
AudioClipData MakeWaterSplash(uint32_t sampleRate = 48000u);
AudioClipData MakeCrateThud(uint32_t sampleRate = 48000u);
AudioClipData MakeOrreryAmbientHum(float durationSec = 3.0f, uint32_t sampleRate = 48000u);
AudioClipData MakeSeagullCallLoop(float durationSec = 5.4f, uint32_t sampleRate = 48000u);
}  // namespace synth

}  // namespace engine::audio
