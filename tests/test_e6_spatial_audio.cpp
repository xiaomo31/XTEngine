#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "engine/audio/audio_engine.h"
#include "engine/audio/audio_mixer.h"
#include "engine/audio/spsc_queue.h"
#include "engine/audio/wav_codec.h"
#include "engine/core/vfs.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"

using namespace engine;
using namespace engine::audio;
using namespace engine::ecs;

#define CHECK(cond, msg)                                                                     \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << " — " << (msg) << "\n"; \
            return false;                                                                    \
        }                                                                                    \
    } while (0)

namespace {

void MeasureStereoRms(const std::vector<float>& stereo, float& outL, float& outR) noexcept {
    const size_t frames = stereo.size() / 2u;
    if (frames == 0u) {
        outL = outR = 0.0f;
        return;
    }
    double sumL = 0.0;
    double sumR = 0.0;
    for (size_t i = 0; i < frames; ++i) {
        const double l = stereo[i * 2u];
        const double r = stereo[i * 2u + 1u];
        sumL += l * l;
        sumR += r * r;
    }
    outL = static_cast<float>(std::sqrt(sumL / static_cast<double>(frames)));
    outR = static_cast<float>(std::sqrt(sumR / static_cast<double>(frames)));
}

// Estimates fundamental frequency in Hz from positive-going zero crossings of channel 0
float EstimateFrequencyHz(const std::vector<float>& stereo, uint32_t sampleRate,
                          uint32_t skipFrames = 256u) noexcept {
    const size_t frames = stereo.size() / 2u;
    if (frames <= skipFrames + 16u) return 0.0f;
    size_t crossings = 0u;
    size_t firstCross = 0u;
    size_t lastCross = 0u;
    for (size_t i = skipFrames + 1u; i < frames; ++i) {
        const float prev = stereo[(i - 1u) * 2u];
        const float curr = stereo[i * 2u];
        if (prev <= 0.0f && curr > 0.0f) {
            if (crossings == 0u) firstCross = i;
            lastCross = i;
            ++crossings;
        }
    }
    if (crossings < 2u || lastCross <= firstCross) return 0.0f;
    const double cycles = static_cast<double>(crossings - 1u);
    const double secs = static_cast<double>(lastCross - firstCross) / static_cast<double>(sampleRate);
    return static_cast<float>(cycles / secs);
}

bool TestLockFreeSpscQueueConcurrency() {
    LockFreeSpscQueue<uint32_t, 256u> q;
    constexpr uint32_t kTotal = 40000u;

    std::thread producer([&]() {
        for (uint32_t i = 1u; i <= kTotal; ++i) {
            while (!q.Push(i)) {
                std::this_thread::yield();
            }
        }
    });

    uint32_t expected = 1u;
    uint32_t val = 0u;
    while (expected <= kTotal) {
        if (q.Pop(val)) {
            if (val != expected) {
                producer.join();
                CHECK(false, "LockFreeSpscQueue FIFO order corrupted");
            }
            ++expected;
        } else {
            std::this_thread::yield();
        }
    }
    producer.join();
    CHECK(q.SizeApprox() == 0u, "Queue should be empty after draining all items");

    std::cout << "[PASS] TestLockFreeSpscQueueConcurrency (40,000 wait-free SPSC items 100% FIFO exact)\n";
    return true;
}

bool TestWavCodecAndProceduralSoundBank() {
    // 1. Mono 16-bit WAV encode -> decode round-trip
    const AudioClipData sineOrig = synth::MakeSineTone("Test440", 440.0f, 0.25f, 44100u, 0.8f);
    const std::vector<uint8_t> wavBytes = EncodeWavPcm16(sineOrig);
    CHECK(wavBytes.size() > 44u, "WAV encode output too small");

    AudioClipData sineDec;
    std::string err;
    CHECK(DecodeWav(wavBytes, sineDec, &err), "WAV mono decode failed");
    CHECK(sineDec.sampleRate == 44100u && sineDec.channels == 1u &&
              sineDec.frameCount == sineOrig.frameCount,
          "WAV mono metadata mismatch");

    double maxErr = 0.0;
    for (size_t i = 0; i < sineOrig.samples.size(); ++i) {
        maxErr = std::max(maxErr, std::fabs(static_cast<double>(sineOrig.samples[i]) -
                                            static_cast<double>(sineDec.samples[i])));
    }
    CHECK(maxErr < 1e-4, "WAV PCM16 quantization round-trip error exceeded threshold");

    // 2. Stereo 48kHz OceanSurf WAV round-trip via VFS
    const AudioClipData surf = synth::MakeOceanSurfLoop(0.5f, 48000u);
    const std::vector<uint8_t> surfWav = EncodeWavPcm16(surf);
    Vfs vfs;
    vfs.Mount("user://", "build");
    CHECK(vfs.WriteBinary("user://e6_test_surf.wav", surfWav), "VFS write WAV failed");

    AudioEngine eng;
    CHECK(eng.Initialize({48000u, AudioBackendPreference::ForceNull, true}),
          "AudioEngine ForceNull init failed");
    const uint32_t loadedId = eng.LoadWavFromVfs(vfs, "user://e6_test_surf.wav", "LoadedSurf", &err);
    CHECK(loadedId != AudioEngine::kInvalidClip, "LoadWavFromVfs failed");
    CHECK(eng.FindClipId("LoadedSurf") == loadedId, "FindClipId mismatch");

    // 3. Invalid WAV rejection
    std::array<uint8_t, 16> garbage{};
    AudioClipData badClip;
    CHECK(!DecodeWav(garbage, badClip, &err), "Garbage bytes must be rejected by DecodeWav");

    // 4. Verify all 6 procedural harbor clips have finite non-zero energy
    const std::array<AudioClipData, 6> bank = {
        synth::MakeOceanSurfLoop(1.0f, 48000u), synth::MakeBuoyBellChime(1.0f, 48000u),
        synth::MakeWoodFootstep(48000u),        synth::MakeWaterSplash(48000u),
        synth::MakeCrateThud(48000u),           synth::MakeOrreryAmbientHum(1.0f, 48000u),
    };
    for (const auto& c : bank) {
        CHECK(c.IsValid(), "Procedural clip invalid");
        double e = 0.0;
        for (float s : c.samples) {
            CHECK(std::isfinite(s), "Procedural clip contains NaN/Inf");
            e += static_cast<double>(s) * s;
        }
        CHECK(e > 1e-3, "Procedural clip is unexpectedly silent");
    }

    eng.Shutdown();
    std::error_code ec;
    std::filesystem::remove(vfs.ResolvePath("user://e6_test_surf.wav"), ec);
    std::cout << "[PASS] TestWavCodecAndProceduralSoundBank (WAV PCM16 maxErr=" << maxErr
              << ", VFS load OK, 6 procedural harbor clips verified)\n";
    return true;
}

bool Test3DSpatialAttenuationPanningLpfAndDoppler() {
    constexpr uint32_t kRate = 48000u;
    AudioEngine eng;
    CHECK(eng.Initialize({kRate, AudioBackendPreference::ForceNull, false}),
          "AudioEngine ForceNull init failed");
    eng.SetBusVolume(AudioBus::Master, 1.0f);
    eng.SetBusVolume(AudioBus::Sfx, 1.0f);

    const uint32_t clip440 = eng.RegisterClip(synth::MakeSineTone("Sine440", 440.0f, 2.0f, kRate, 0.8f));
    const uint32_t clip300 = eng.RegisterClip(synth::MakeSineTone("Sine300", 300.0f, 2.0f, kRate, 0.8f));
    const uint32_t clip6000 = eng.RegisterClip(synth::MakeSineTone("Sine6000", 6000.0f, 2.0f, kRate, 0.8f));
    CHECK(clip440 != AudioEngine::kInvalidClip, "Failed to register 440Hz clip");

    // Listener at origin looking along -Z (right = +X, up = +Y)
    eng.SetListener({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});

    auto renderToneAt = [&](uint32_t clipId, const Vec3& pos, const Vec3& vel, float minD,
                            float maxD, uint32_t frames) -> std::vector<float> {
        eng.StopAllVoices();
        VoiceSpatialParams sp{};
        sp.position = pos;
        sp.velocity = vel;
        sp.minDistance = minD;
        sp.maxDistance = maxD;
        sp.rolloff = 1.0f;
        sp.dopplerScale = 1.0f;
        sp.spatialize = true;
        (void)eng.PlayVoice(clipId, 1.0f, 1.0f, true, AudioBus::Sfx, &sp);
        std::vector<float> buf(static_cast<size_t>(frames) * 2u, 0.0f);
        (void)eng.RenderOffline(buf.data(), frames);
        return buf;
    };

    // 1. Equal-Power Stereo Panning (Left vs Center vs Right)
    float lL = 0, lR = 0, cL = 0, cR = 0, rL = 0, rR = 0;
    MeasureStereoRms(renderToneAt(clip440, {-4.0f, 0.0f, 0.0f}, {}, 2.0f, 40.0f, 2048u), lL, lR);
    MeasureStereoRms(renderToneAt(clip440, {0.0f, 0.0f, -4.0f}, {}, 2.0f, 40.0f, 2048u), cL, cR);
    MeasureStereoRms(renderToneAt(clip440, {4.0f, 0.0f, 0.0f}, {}, 2.0f, 40.0f, 2048u), rL, rR);

    CHECK(lL > 0.20f && lR < 0.005f, "Hard-left 3D source should pan exclusively to Left channel");
    CHECK(rR > 0.20f && rL < 0.005f, "Hard-right 3D source should pan exclusively to Right channel");
    CHECK(std::fabs(cL - cR) < 0.005f && cL > 0.14f, "Center source must balance L == R");
    const float powerLeft = lL * lL + lR * lR;
    const float powerCenter = cL * cL + cR * cR;
    CHECK(std::fabs(powerLeft - powerCenter) / std::max(powerLeft, 1e-5f) < 0.05f,
          "Equal-power panning must preserve acoustic power (gL^2 + gR^2 == const)");

    // 2. Inverse Distance Clamped Attenuation
    float nL = 0, nR = 0, mL = 0, mR = 0, fL = 0, fR = 0;
    MeasureStereoRms(renderToneAt(clip440, {0.0f, 0.0f, -2.0f}, {}, 2.0f, 40.0f, 2048u), nL, nR);
    MeasureStereoRms(renderToneAt(clip440, {0.0f, 0.0f, -8.0f}, {}, 2.0f, 40.0f, 2048u), mL, mR);
    MeasureStereoRms(renderToneAt(clip440, {0.0f, 0.0f, -24.0f}, {}, 2.0f, 40.0f, 2048u), fL, fR);
    CHECK(nL > mL * 2.5f && mL > fL * 2.0f,
          "Inverse-distance attenuation must decrease monotonically with distance");

    // 3. Air-Absorption Distance Low-Pass Filter (6kHz damped strictly more than 300Hz at 36m)
    float loNear = 0, hiNear = 0, loFar = 0, hiFar = 0, tmp = 0;
    MeasureStereoRms(renderToneAt(clip300, {0.0f, 0.0f, -2.0f}, {}, 2.0f, 40.0f, 4096u), loNear, tmp);
    MeasureStereoRms(renderToneAt(clip6000, {0.0f, 0.0f, -2.0f}, {}, 2.0f, 40.0f, 4096u), hiNear, tmp);
    MeasureStereoRms(renderToneAt(clip300, {0.0f, 0.0f, -36.0f}, {}, 2.0f, 40.0f, 4096u), loFar, tmp);
    MeasureStereoRms(renderToneAt(clip6000, {0.0f, 0.0f, -36.0f}, {}, 2.0f, 40.0f, 4096u), hiFar, tmp);
    const float loRatio = loFar / std::max(loNear, 1e-6f);
    const float hiRatio = hiFar / std::max(hiNear, 1e-6f);
    CHECK(hiRatio < loRatio * 0.55f,
          "Distance air-absorption LPF must attenuate 6kHz significantly more than 300Hz at 36m");

    // 4. Physical Doppler Shift verified directly from rendered PCM zero-crossings
    const auto bufStatic = renderToneAt(clip440, {0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, 0.0f}, 2.0f, 40.0f, 8192u);
    const auto bufApproach = renderToneAt(clip440, {0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, 60.0f}, 2.0f, 40.0f, 8192u);
    const auto bufRecede = renderToneAt(clip440, {0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, -60.0f}, 2.0f, 40.0f, 8192u);

    const float fStatic = EstimateFrequencyHz(bufStatic, kRate);
    const float fApproach = EstimateFrequencyHz(bufApproach, kRate);
    const float fRecede = EstimateFrequencyHz(bufRecede, kRate);

    CHECK(std::fabs(fStatic - 440.0f) < 5.0f, "Stationary rendered frequency should be ~440 Hz");
    CHECK(fApproach > 515.0f && fApproach < 555.0f,
          "Approaching source (+60m/s) Doppler frequency should shift up to ~533 Hz");
    CHECK(fRecede > 355.0f && fRecede < 395.0f,
          "Receding source (-60m/s) Doppler frequency should shift down to ~374 Hz");

    eng.Shutdown();
    std::cout << "[PASS] Test3DSpatialAttenuationPanningLpfAndDoppler (pan L/C/R=" << lL << "/"
              << cL << "/" << rR << ", LPF hi/lo=" << (hiRatio / loRatio) << ", Doppler="
              << fRecede << "/" << fStatic << "/" << fApproach << " Hz)\n";
    return true;
}

bool TestMixerBusesAndEcsSyncJsonRoundTrip() {
    AudioEngine eng;
    CHECK(eng.Initialize({48000u, AudioBackendPreference::ForceNull, true}),
          "AudioEngine ForceNull init failed");

    World world;
    // Non-spatial ambient entity intentionally WITHOUT TransformComponent (regression check!)
    const EntityId sea = world.CreateEntity("OceanAudio");
    auto& seaSrc = world.Emplace<AudioSourceComponent>(sea);
    seaSrc.clipName = "OceanSurf";
    seaSrc.bus = static_cast<uint8_t>(AudioBus::Ambient);
    seaSrc.volume = 0.8f;
    seaSrc.spatialize = false;

    const EntityId bell = world.CreateEntity("HarborBell");
    world.Emplace<TransformComponent>(bell).SetPosition({5.0f, 0.0f, -2.0f});
    auto& bellSrc = world.Emplace<AudioSourceComponent>(bell);
    bellSrc.clipName = "BuoyBell";
    bellSrc.bus = static_cast<uint8_t>(AudioBus::Sfx);
    bellSrc.volume = 0.9f;
    bellSrc.spatialize = true;

    const EntityId listener = world.CreateEntity("MainListener");
    world.Emplace<TransformComponent>(listener).SetPosition({0.0f, 1.5f, 0.0f});
    world.Emplace<AudioListenerComponent>(listener).active = true;

    // ENG-C-10: Lossless .scene.json round-trip of AudioSourceComponent & AudioListenerComponent
    const std::string j1 = world.SerializeSceneJson();
    World wCopy;
    std::string err;
    CHECK(wCopy.DeserializeSceneJson(j1, &err), "Audio ECS JSON deserialize failed");
    const std::string j2 = wCopy.SerializeSceneJson();
    CHECK(j1 == j2, "E6 AudioSource/AudioListener .scene.json round-trip mismatch (ENG-C-10)");

    (void)world.UpdateTransformHierarchy();
    eng.SyncWorld(world, {0.0f, 1.5f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}, 1.0f / 60.0f,
                  true);

    std::vector<float> buf(4096u * 2u, 0.0f);
    CHECK(eng.RenderOffline(buf.data(), 4096u), "RenderOffline failed");
    const auto stBoth = eng.GetStats();
    CHECK(stBoth.activeVoices == 2u, "Expected 2 active ECS voices (OceanSurf + BuoyBell)");
    CHECK(stBoth.rmsRight > stBoth.rmsLeft, "Bell on +X should bias energy toward Right channel");

    // Mute Ambient bus -> SFX Bell remains audible
    eng.SetBusMuted(AudioBus::Ambient, true);
    std::vector<float> buf2048(2048u * 2u, 0.0f);
    CHECK(eng.RenderOffline(buf2048.data(), 2048u), "RenderOffline after ambient mute failed");
    float rmsL = 0.0f, rmsR = 0.0f;
    MeasureStereoRms(buf2048, rmsL, rmsR);
    CHECK(rmsR > 0.02f, "SFX bus should remain audible when only Ambient bus is muted");

    // Mute Master bus -> click-free 64-sample ramp then exact digital silence
    eng.SetBusMuted(AudioBus::Master, true);
    CHECK(eng.RenderOffline(buf2048.data(), 2048u), "RenderOffline during master mute ramp failed");
    CHECK(eng.RenderOffline(buf2048.data(), 2048u), "RenderOffline steady-state master mute failed");
    MeasureStereoRms(buf2048, rmsL, rmsR);
    CHECK(rmsL < 1e-6f && rmsR < 1e-6f, "Master mute must produce digital silence");

    // Destroy bell entity -> voice cleanly stopped on next SyncWorld
    eng.SetBusMuted(AudioBus::Master, false);
    world.DestroyEntity(bell);
    eng.SyncWorld(world, {0.0f, 1.5f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}, 1.0f / 60.0f,
                  true);
    CHECK(eng.RenderOffline(buf.data(), 1024u), "RenderOffline after entity destroy failed");
    CHECK(eng.GetStats().activeVoices == 1u, "Destroying AudioSource entity must stop its voice");
    CHECK(eng.GetStats().droppedCommands == 0u, "Zero SPSC commands should be dropped");

    eng.Shutdown();
    std::cout << "[PASS] TestMixerBusesAndEcsSyncJsonRoundTrip (2->1 ECS voice lifecycle, bus/master mute, JSON 100% lossless)\n";
    return true;
}

bool TestAutoHardwareBackendProbeLifecycle() {
    // Probes real OS backend (Android AAudio via dlopen or Linux ALSA) with muted output so CI stays silent,
    // verifying clean init -> start -> stop -> shutdown or graceful NullAudio fallback.
    AudioEngine eng;
    CHECK(eng.Initialize({48000u, AudioBackendPreference::Auto, false}),
          "AudioEngine Auto backend init must always succeed (hardware or Null fallback)");
    eng.SetBusMuted(AudioBus::Master, true);
    const auto st = eng.GetStats();
    CHECK(st.running && st.sampleRate >= 8000u, "Active backend must be running with valid rate");
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    eng.Shutdown();
    std::cout << "[PASS] TestAutoHardwareBackendProbeLifecycle (Backend=" << st.backendName
              << ", hardware=" << (st.hardwareOutput ? "YES" : "NO")
              << ", rate=" << st.sampleRate << "Hz, clean lifecycle)\n";
    return true;
}

}  // namespace

int main() {
    bool ok = true;
    ok &= TestLockFreeSpscQueueConcurrency();
    ok &= TestWavCodecAndProceduralSoundBank();
    ok &= Test3DSpatialAttenuationPanningLpfAndDoppler();
    ok &= TestMixerBusesAndEcsSyncJsonRoundTrip();
    ok &= TestAutoHardwareBackendProbeLifecycle();

    if (!ok) {
        std::cerr << "\n[E6 AUDIO TEST SUITE FAILED]\n";
        return 1;
    }
    std::cout << "\nALL E6 3D SPATIAL AUDIO ENGINE TESTS PASSED!\n";
    return 0;
}
