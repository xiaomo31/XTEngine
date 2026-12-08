#include "engine/audio/wav_codec.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::audio {

namespace {

constexpr float kTwoPi = 6.28318530718f;

inline uint16_t ReadU16LE(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u);
}

inline uint32_t ReadU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

inline void WriteU16LE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

inline void WriteU32LE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

inline float NextPseudoWhite(uint32_t& state) noexcept {
    state = state * 1664525u + 1013904223u;
    const float u = static_cast<float>((state >> 8u) & 0x00FFFFFFu) / 16777215.0f;
    return u * 2.0f - 1.0f;
}

}  // namespace

bool DecodeWav(std::span<const uint8_t> bytes, AudioClipData& outClip, std::string* outError) {
    auto fail = [&](const char* msg) {
        if (outError) *outError = msg;
        return false;
    };

    outClip = {};
    if (bytes.size() < 44u) return fail("WAV data shorter than 44 bytes");
    if (std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        return fail("Missing RIFF/WAVE header");
    }

    bool foundFmt = false;
    bool foundData = false;
    uint16_t audioFormat = 0u;
    uint16_t numChannels = 0u;
    uint32_t sampleRate = 0u;
    uint16_t bitsPerSample = 0u;
    const uint8_t* dataPtr = nullptr;
    uint32_t dataSize = 0u;

    size_t offset = 12u;
    while (offset + 8u <= bytes.size()) {
        const uint8_t* hdr = bytes.data() + offset;
        const uint32_t chunkSize = ReadU32LE(hdr + 4);
        offset += 8u;
        if (offset + chunkSize > bytes.size()) {
            // Handle slightly truncated last data chunk safely
            if (std::memcmp(hdr, "data", 4) == 0 && offset < bytes.size()) {
                dataPtr = bytes.data() + offset;
                dataSize = static_cast<uint32_t>(bytes.size() - offset);
                foundData = true;
            }
            break;
        }
        if (std::memcmp(hdr, "fmt ", 4) == 0 && chunkSize >= 16u) {
            const uint8_t* f = bytes.data() + offset;
            audioFormat = ReadU16LE(f + 0);
            numChannels = ReadU16LE(f + 2);
            sampleRate = ReadU32LE(f + 4);
            bitsPerSample = ReadU16LE(f + 14);
            // WAVE_FORMAT_EXTENSIBLE (0xFFFE) subformat check
            if (audioFormat == 0xFFFEu && chunkSize >= 40u) {
                audioFormat = ReadU16LE(f + 24);
            }
            foundFmt = true;
        } else if (std::memcmp(hdr, "data", 4) == 0) {
            dataPtr = bytes.data() + offset;
            dataSize = chunkSize;
            foundData = true;
        }
        offset += chunkSize + (chunkSize & 1u);
    }

    if (!foundFmt || !foundData || !dataPtr) return fail("Missing WAV fmt or data chunk");
    if (numChannels == 0u || numChannels > 8u || sampleRate == 0u) {
        return fail("Unsupported WAV channel count or sample rate");
    }
    if (audioFormat != 1u && audioFormat != 3u) {
        return fail("Only uncompressed PCM (1) and IEEE Float (3) WAV formats are supported");
    }
    if (bitsPerSample != 8u && bitsPerSample != 16u && bitsPerSample != 24u &&
        bitsPerSample != 32u) {
        return fail("Unsupported WAV bit depth");
    }

    const uint32_t bytesPerSample = bitsPerSample / 8u;
    const uint32_t frameStride = bytesPerSample * numChannels;
    if (frameStride == 0u) return fail("Invalid WAV frame stride");
    const uint32_t frameCount = dataSize / frameStride;
    if (frameCount == 0u) return fail("Empty WAV sample payload");

    const uint32_t outCh = (numChannels == 1u) ? 1u : 2u;
    outClip.sampleRate = sampleRate;
    outClip.channels = outCh;
    outClip.frameCount = frameCount;
    outClip.samples.resize(static_cast<size_t>(frameCount) * outCh);

    auto readSample = [&](const uint8_t* p) -> float {
        if (audioFormat == 3u && bitsPerSample == 32u) {
            float v = 0.0f;
            std::memcpy(&v, p, sizeof(float));
            return std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
        }
        if (bitsPerSample == 8u) {
            return (static_cast<float>(p[0]) - 128.0f) / 128.0f;
        }
        if (bitsPerSample == 16u) {
            const int16_t s = static_cast<int16_t>(ReadU16LE(p));
            return static_cast<float>(s) / 32768.0f;
        }
        if (bitsPerSample == 24u) {
            int32_t s = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8) |
                        (static_cast<int32_t>(p[2]) << 16);
            if ((s & 0x00800000) != 0) s |= ~0x00FFFFFF;
            return static_cast<float>(s) / 8388608.0f;
        }
        const int32_t s = static_cast<int32_t>(ReadU32LE(p));
        return static_cast<float>(static_cast<double>(s) / 2147483648.0);
    };

    for (uint32_t f = 0u; f < frameCount; ++f) {
        const uint8_t* fp = dataPtr + static_cast<size_t>(f) * frameStride;
        if (outCh == 1u) {
            outClip.samples[f] = readSample(fp);
        } else {
            outClip.samples[static_cast<size_t>(f) * 2u + 0u] = readSample(fp);
            outClip.samples[static_cast<size_t>(f) * 2u + 1u] = readSample(fp + bytesPerSample);
        }
    }
    return true;
}

std::vector<uint8_t> EncodeWavPcm16(const AudioClipData& clip) {
    std::vector<uint8_t> out;
    if (!clip.IsValid()) return out;

    const uint32_t numSamples = clip.frameCount * clip.channels;
    const uint32_t dataBytes = numSamples * 2u;
    const uint32_t riffSize = 36u + dataBytes;
    out.reserve(44u + dataBytes);

    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    WriteU32LE(out, riffSize);
    out.insert(out.end(), {'W', 'A', 'V', 'E'});

    out.insert(out.end(), {'f', 'm', 't', ' '});
    WriteU32LE(out, 16u);
    WriteU16LE(out, 1u);  // PCM
    WriteU16LE(out, static_cast<uint16_t>(clip.channels));
    WriteU32LE(out, clip.sampleRate);
    WriteU32LE(out, clip.sampleRate * clip.channels * 2u);
    WriteU16LE(out, static_cast<uint16_t>(clip.channels * 2u));
    WriteU16LE(out, 16u);

    out.insert(out.end(), {'d', 'a', 't', 'a'});
    WriteU32LE(out, dataBytes);
    for (uint32_t i = 0u; i < numSamples; ++i) {
        const float clamped = std::clamp(clip.samples[i], -1.0f, 1.0f);
        const int32_t q = static_cast<int32_t>(std::lround(clamped * 32767.0f));
        const int16_t s = static_cast<int16_t>(std::clamp(q, -32768, 32767));
        WriteU16LE(out, static_cast<uint16_t>(s));
    }
    return out;
}

namespace synth {

AudioClipData MakeSineTone(const std::string& name, float freqHz, float durationSec,
                           uint32_t sampleRate, float amplitude) {
    AudioClipData c{};
    c.name = name;
    c.sampleRate = sampleRate;
    c.channels = 1u;
    c.frameCount = std::max<uint32_t>(1u, static_cast<uint32_t>(durationSec * sampleRate));
    c.samples.resize(c.frameCount);
    for (uint32_t i = 0u; i < c.frameCount; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sampleRate);
        c.samples[i] = amplitude * std::sin(kTwoPi * freqHz * t);
    }
    return c;
}

AudioClipData MakeOceanSurfLoop(float durationSec, uint32_t sampleRate) {
    AudioClipData c{};
    c.name = "OceanSurf";
    c.sampleRate = sampleRate;
    c.channels = 2u;
    c.frameCount = std::max<uint32_t>(256u, static_cast<uint32_t>(durationSec * sampleRate));
    c.samples.resize(static_cast<size_t>(c.frameCount) * 2u);

    // Dual-channel pink/brown filtered surf noise modulated by seamless periodic swell envelopes
    uint32_t rngL = 0x13579BDFu;
    uint32_t rngR = 0x2468ACE1u;
    float bL0 = 0.0f, bL1 = 0.0f, bL2 = 0.0f;
    float bR0 = 0.0f, bR1 = 0.0f, bR2 = 0.0f;
    float lpL = 0.0f, lpR = 0.0f;

    const float invN = 1.0f / static_cast<float>(c.frameCount);
    for (uint32_t i = 0u; i < c.frameCount; ++i) {
        const float u = static_cast<float>(i) * invN;
        const float swellL = 0.55f + 0.35f * std::sin(kTwoPi * u) +
                             0.15f * std::sin(kTwoPi * 2.0f * u + 0.7f);
        const float swellR = 0.55f + 0.35f * std::sin(kTwoPi * u + 0.45f) +
                             0.15f * std::sin(kTwoPi * 2.0f * u + 1.5f);

        const float wL = NextPseudoWhite(rngL);
        const float wR = NextPseudoWhite(rngR);
        bL0 = 0.996f * bL0 + wL * 0.045f;
        bL1 = 0.975f * bL1 + wL * 0.085f;
        bL2 = 0.850f * bL2 + wL * 0.120f;
        bR0 = 0.996f * bR0 + wR * 0.045f;
        bR1 = 0.975f * bR1 + wR * 0.085f;
        bR2 = 0.850f * bR2 + wR * 0.120f;

        const float rawL = (bL0 * 1.4f + bL1 * 0.9f + bL2 * 0.45f) * swellL;
        const float rawR = (bR0 * 1.4f + bR1 * 0.9f + bR2 * 0.45f) * swellR;
        const float cutL = 0.08f + 0.16f * swellL;
        const float cutR = 0.08f + 0.16f * swellR;
        lpL += cutL * (rawL - lpL);
        lpR += cutR * (rawR - lpR);

        c.samples[static_cast<size_t>(i) * 2u + 0u] = std::clamp(lpL * 1.90f, -0.88f, 0.88f);
        c.samples[static_cast<size_t>(i) * 2u + 1u] = std::clamp(lpR * 1.90f, -0.88f, 0.88f);
    }

    // Cross-fade last 128ms into start for clickless seamless loop
    const uint32_t xfade = std::min<uint32_t>(c.frameCount / 8u, sampleRate / 8u);
    for (uint32_t i = 0u; i < xfade; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(xfade);
        const uint32_t tailIdx = c.frameCount - xfade + i;
        for (uint32_t ch = 0u; ch < 2u; ++ch) {
            const float a = c.samples[static_cast<size_t>(i) * 2u + ch];
            const float b = c.samples[static_cast<size_t>(tailIdx) * 2u + ch];
            c.samples[static_cast<size_t>(i) * 2u + ch] = a * t + b * (1.0f - t);
        }
    }
    return c;
}

AudioClipData MakeBuoyBellChime(float durationSec, uint32_t sampleRate) {
    AudioClipData c{};
    c.name = "BuoyBell";
    c.sampleRate = sampleRate;
    c.channels = 1u;
    c.frameCount = std::max<uint32_t>(256u, static_cast<uint32_t>(durationSec * sampleRate));
    c.samples.resize(c.frameCount);

    // Classic marine bell partials (base ~392 Hz G4)
    constexpr float kBase = 392.0f;
    constexpr float kRatios[5] = {1.0f, 2.0f, 2.756f, 4.07f, 5.404f};
    constexpr float kAmps[5] = {0.42f, 0.28f, 0.16f, 0.09f, 0.05f};
    constexpr float kDecays[5] = {1.35f, 2.1f, 3.2f, 4.6f, 6.2f};

    for (uint32_t i = 0u; i < c.frameCount; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sampleRate);
        const float attack = std::min(1.0f, t / 0.004f);
        float s = 0.0f;
        for (int p = 0; p < 5; ++p) {
            s += kAmps[p] * std::exp(-kDecays[p] * t) * std::sin(kTwoPi * kBase * kRatios[p] * t);
        }
        // Subtle silent tail fade so looping buoy rings rhythmically
        const float tailFade = std::clamp((durationSec - t) / 0.12f, 0.0f, 1.0f);
        c.samples[i] = std::clamp(s * attack * tailFade * 0.75f, -0.95f, 0.95f);
    }
    return c;
}

AudioClipData MakeWoodFootstep(uint32_t sampleRate) {
    AudioClipData c{};
    c.name = "FootstepWood";
    c.sampleRate = sampleRate;
    c.channels = 1u;
    c.frameCount = std::max<uint32_t>(64u, static_cast<uint32_t>(0.13f * sampleRate));
    c.samples.resize(c.frameCount);

    uint32_t rng = 0xCAFEBABEu;
    float lp = 0.0f;
    for (uint32_t i = 0u; i < c.frameCount; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sampleRate);
        const float thump = std::sin(kTwoPi * (145.0f - 55.0f * t) * t) * std::exp(-34.0f * t);
        const float knock = std::sin(kTwoPi * 410.0f * t) * std::exp(-52.0f * t) * 0.35f;
        const float grit = NextPseudoWhite(rng) * std::exp(-75.0f * t) * 0.45f;
        lp += 0.24f * (grit - lp);
        c.samples[i] = std::clamp((thump * 0.65f + knock + lp) * 0.85f, -0.95f, 0.95f);
    }
    return c;
}

AudioClipData MakeWaterSplash(uint32_t sampleRate) {
    AudioClipData c{};
    c.name = "WaterSplash";
    c.sampleRate = sampleRate;
    c.channels = 1u;
    c.frameCount = std::max<uint32_t>(128u, static_cast<uint32_t>(0.48f * sampleRate));
    c.samples.resize(c.frameCount);

    uint32_t rng = 0x51A54001u;
    float lp1 = 0.0f;
    float lp2 = 0.0f;
    for (uint32_t i = 0u; i < c.frameCount; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sampleRate);
        const float env = std::min(1.0f, t / 0.012f) * std::exp(-6.2f * t);
        const float w = NextPseudoWhite(rng);
        lp1 += 0.16f * (w - lp1);
        lp2 += 0.03f * (w - lp2);
        const float band = (lp1 - lp2) * 2.2f;
        const float plop = std::sin(kTwoPi * (110.0f + 220.0f * t) * t) * std::exp(-18.0f * t);
        c.samples[i] = std::clamp((band * env + plop * 0.40f) * 0.85f, -0.95f, 0.95f);
    }
    return c;
}

AudioClipData MakeCrateThud(uint32_t sampleRate) {
    AudioClipData c{};
    c.name = "CrateThud";
    c.sampleRate = sampleRate;
    c.channels = 1u;
    c.frameCount = std::max<uint32_t>(64u, static_cast<uint32_t>(0.19f * sampleRate));
    c.samples.resize(c.frameCount);

    uint32_t rng = 0xBEEF4242u;
    float lp = 0.0f;
    for (uint32_t i = 0u; i < c.frameCount; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sampleRate);
        const float body = std::sin(kTwoPi * (105.0f - 30.0f * t) * t) * std::exp(-24.0f * t);
        const float hollow = std::sin(kTwoPi * 265.0f * t) * std::exp(-38.0f * t) * 0.45f;
        const float n = NextPseudoWhite(rng) * std::exp(-60.0f * t) * 0.30f;
        lp += 0.18f * (n - lp);
        c.samples[i] = std::clamp((body * 0.70f + hollow + lp) * 0.85f, -0.95f, 0.95f);
    }
    return c;
}

AudioClipData MakeOrreryAmbientHum(float durationSec, uint32_t sampleRate) {
    AudioClipData c{};
    c.name = "OrreryHum";
    c.sampleRate = sampleRate;
    c.channels = 1u;
    c.frameCount = std::max<uint32_t>(256u, static_cast<uint32_t>(durationSec * sampleRate));
    c.samples.resize(c.frameCount);

    // Warm celestial major-9th harmonic drone tuned to integer cycles over durationSec
    const float f1 = std::round(130.81f * durationSec) / durationSec;  // C3
    const float f2 = std::round(196.00f * durationSec) / durationSec;  // G3
    const float f3 = std::round(293.66f * durationSec) / durationSec;  // D4
    const float f4 = std::round(329.63f * durationSec) / durationSec;  // E4
    const float lfoF = 1.0f / durationSec;

    for (uint32_t i = 0u; i < c.frameCount; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sampleRate);
        const float shimmer = 0.78f + 0.22f * std::sin(kTwoPi * lfoF * t);
        const float s = 0.34f * std::sin(kTwoPi * f1 * t) +
                        0.26f * std::sin(kTwoPi * f2 * t) +
                        0.16f * std::sin(kTwoPi * f3 * t) * shimmer +
                        0.10f * std::sin(kTwoPi * f4 * t) * (1.2f - shimmer * 0.4f);
        c.samples[i] = std::clamp(s * 0.55f, -0.85f, 0.85f);
    }
    return c;
}

AudioClipData MakeSeagullCallLoop(float durationSec, uint32_t sampleRate) {
    AudioClipData c{};
    c.name = "SeagullCall";
    c.sampleRate = sampleRate;
    c.channels = 1u;
    c.frameCount = std::max<uint32_t>(512u, static_cast<uint32_t>(durationSec * sampleRate));
    c.samples.assign(c.frameCount, 0.0f);

    // Two gentle coastal seagull cries separated by breezy coastal silence
    auto addCry = [&](float startSec, float lenSec, float startHz, float endHz, float gain) {
        const uint32_t sIdx = static_cast<uint32_t>(startSec * sampleRate);
        const uint32_t nFrames = static_cast<uint32_t>(lenSec * sampleRate);
        float phase = 0.0f;
        for (uint32_t k = 0u; k < nFrames && (sIdx + k) < c.frameCount; ++k) {
            const float u = static_cast<float>(k) / static_cast<float>(std::max(1u, nFrames));
            const float env = std::sin(3.14159265f * std::pow(u, 0.65f));
            const float freq =
                startHz + (endHz - startHz) * (u * u) + 38.0f * std::sin(kTwoPi * 16.0f * u);
            phase += kTwoPi * freq / static_cast<float>(sampleRate);
            const float tone = 0.68f * std::sin(phase) + 0.24f * std::sin(2.0f * phase) +
                               0.08f * std::sin(3.0f * phase);
            c.samples[sIdx + k] =
                std::clamp(c.samples[sIdx + k] + tone * env * gain, -0.85f, 0.85f);
        }
    };
    addCry(0.45f, 0.58f, 1820.0f, 1180.0f, 0.38f);
    addCry(1.22f, 0.44f, 1680.0f, 1080.0f, 0.28f);
    return c;
}

}  // namespace synth

}  // namespace engine::audio
