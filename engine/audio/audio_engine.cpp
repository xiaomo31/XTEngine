#include "engine/audio/audio_engine.h"

#include <algorithm>
#include <cmath>

namespace engine::audio {

bool AudioEngine::Initialize(const AudioEngineConfig& config) {
    Shutdown();
    config_ = config;
    const uint32_t reqRate = std::max<uint32_t>(8000u, config_.sampleRate);
    mixer_.Reset(reqRate);
    busVolumes_ = {0.85f, 0.72f, 0.90f, 1.0f};
    busMuted_ = {false, false, false, false};

    // Select backend with graceful hardware -> NullAudio fallback (Q-05 / ENG-C-01 Rule 4)
    if (config_.backend == AudioBackendPreference::Auto) {
        if (auto aa = CreateAAudioBackend()) {
            if (aa->Initialize(&mixer_, reqRate) && aa->Start()) {
                backend_ = std::move(aa);
            }
        }
        if (!backend_) {
            if (auto alsa = CreateAlsaAudioBackend()) {
                if (alsa->Initialize(&mixer_, reqRate) && alsa->Start()) {
                    backend_ = std::move(alsa);
                }
            }
        }
    }

    if (!backend_) {
        auto nullBe = CreateNullAudioBackend();
        if (!nullBe || !nullBe->Initialize(&mixer_, reqRate) || !nullBe->Start()) {
            return false;
        }
        backend_ = std::move(nullBe);
    }

    initialized_ = true;

    // Push initial bus gains
    for (uint8_t b = 0u; b < static_cast<uint8_t>(AudioBus::Count); ++b) {
        SetBusVolume(static_cast<AudioBus>(b), busVolumes_[b]);
        SetBusMuted(static_cast<AudioBus>(b), busMuted_[b]);
    }

    // Populate built-in zero-bloat procedural harbor/marine soundbank
    if (config_.registerBuiltinSoundBank) {
        const uint32_t sr = backend_->GetSampleRate();
        (void)RegisterClip(synth::MakeOceanSurfLoop(4.0f, sr));
        (void)RegisterClip(synth::MakeBuoyBellChime(2.8f, sr));
        (void)RegisterClip(synth::MakeWoodFootstep(sr));
        (void)RegisterClip(synth::MakeWaterSplash(sr));
        (void)RegisterClip(synth::MakeCrateThud(sr));
        (void)RegisterClip(synth::MakeOrreryAmbientHum(3.0f, sr));
        (void)RegisterClip(synth::MakeSeagullCallLoop(5.4f, sr));
    }

    return true;
}

void AudioEngine::Shutdown() {
    if (backend_) {
        StopAllVoices();
        backend_->Shutdown();
        backend_.reset();
    }
    entityVoices_.clear();
    clipNameToId_.clear();
    ownedClips_.clear();
    hasPrevListenerPos_ = false;
    initialized_ = false;
}

uint32_t AudioEngine::RegisterClip(AudioClipData clip) {
    if (!initialized_ || !clip.IsValid()) return kInvalidClip;
    if (ownedClips_.size() >= AudioMixer::kMaxClips) return kInvalidClip;

    const uint32_t id = static_cast<uint32_t>(ownedClips_.size());
    if (clip.name.empty()) {
        clip.name = "Clip_" + std::to_string(id);
    }
    auto owned = std::make_unique<AudioClipData>(std::move(clip));
    const AudioClipData* ptr = owned.get();
    clipNameToId_[ptr->name] = id;
    ownedClips_.push_back(std::move(owned));

    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::RegisterClip;
    cmd.handleId = id;
    cmd.clipSamples = ptr->samples.data();
    cmd.clipSampleRate = ptr->sampleRate;
    cmd.clipChannels = ptr->channels;
    cmd.clipFrameCount = ptr->frameCount;
    (void)mixer_.EnqueueCommand(cmd);
    return id;
}

uint32_t AudioEngine::LoadWavFromVfs(const Vfs& vfs, std::string_view vfsPath,
                                     std::string_view clipName, std::string* outErr) {
    std::vector<uint8_t> raw;
    if (!vfs.ReadBinary(vfsPath, raw)) {
        if (outErr) *outErr = "VFS failed to read WAV file";
        return kInvalidClip;
    }
    AudioClipData decoded;
    if (!DecodeWav(raw, decoded, outErr)) {
        return kInvalidClip;
    }
    decoded.name = clipName.empty() ? std::string(vfsPath) : std::string(clipName);
    return RegisterClip(std::move(decoded));
}

uint32_t AudioEngine::FindClipId(std::string_view name) const noexcept {
    auto it = clipNameToId_.find(std::string(name));
    return (it != clipNameToId_.end()) ? it->second : kInvalidClip;
}

std::vector<std::string> AudioEngine::GetRegisteredClipNames() const {
    std::vector<std::string> out;
    out.reserve(ownedClips_.size());
    for (const auto& c : ownedClips_) {
        if (c) out.push_back(c->name);
    }
    return out;
}

void AudioEngine::SetBusVolume(AudioBus bus, float volume) {
    const size_t bi = static_cast<size_t>(bus);
    if (bi >= static_cast<size_t>(AudioBus::Count)) return;
    busVolumes_[bi] = std::clamp(volume, 0.0f, 2.0f);
    if (!initialized_) return;
    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::SetBusVolume;
    cmd.bus = bus;
    cmd.f0 = busVolumes_[bi];
    (void)mixer_.EnqueueCommand(cmd);
}

float AudioEngine::GetBusVolume(AudioBus bus) const noexcept {
    const size_t bi = static_cast<size_t>(bus);
    return (bi < static_cast<size_t>(AudioBus::Count)) ? busVolumes_[bi] : 1.0f;
}

void AudioEngine::SetBusMuted(AudioBus bus, bool muted) {
    const size_t bi = static_cast<size_t>(bus);
    if (bi >= static_cast<size_t>(AudioBus::Count)) return;
    busMuted_[bi] = muted;
    if (!initialized_) return;
    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::SetBusMute;
    cmd.bus = bus;
    cmd.flag = muted;
    (void)mixer_.EnqueueCommand(cmd);
}

bool AudioEngine::IsBusMuted(AudioBus bus) const noexcept {
    const size_t bi = static_cast<size_t>(bus);
    return (bi < static_cast<size_t>(AudioBus::Count)) ? busMuted_[bi] : false;
}

bool AudioEngine::ToggleMasterMute() {
    const bool next = !IsBusMuted(AudioBus::Master);
    SetBusMuted(AudioBus::Master, next);
    return next;
}

uint32_t AudioEngine::PlayVoice(uint32_t clipId, float volume, float pitch, bool looping,
                                AudioBus bus, const VoiceSpatialParams* spatial) {
    if (!initialized_ || clipId >= ownedClips_.size()) return 0u;
    const uint32_t vid = nextVoiceId_++;
    if (nextVoiceId_ == 0u) nextVoiceId_ = 1u;

    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::PlayVoice;
    cmd.handleId = vid;
    cmd.clipId = clipId;
    cmd.bus = bus;
    cmd.flag = looping;
    cmd.f0 = volume;
    cmd.f1 = pitch;
    if (spatial) {
        cmd.flag2 = spatial->spatialize;
        cmd.v0 = spatial->position;
        cmd.v1 = spatial->velocity;
        cmd.v2 = {spatial->minDistance, spatial->maxDistance, spatial->rolloff};
        cmd.f3 = spatial->dopplerScale;
    } else {
        cmd.flag2 = false;
        cmd.v2 = {1.5f, 40.0f, 1.0f};
        cmd.f3 = 0.0f;
    }
    (void)mixer_.EnqueueCommand(cmd);
    return vid;
}

uint32_t AudioEngine::PlayOneShot3D(std::string_view clipName, const Vec3& worldPos, float volume,
                                    float pitch, AudioBus bus, const Vec3& velocity, float minDist,
                                    float maxDist) {
    const uint32_t cid = FindClipId(clipName);
    if (cid == kInvalidClip) return 0u;
    VoiceSpatialParams sp{};
    sp.position = worldPos;
    sp.velocity = velocity;
    sp.minDistance = minDist;
    sp.maxDistance = maxDist;
    sp.rolloff = 1.0f;
    sp.dopplerScale = 1.0f;
    sp.spatialize = true;
    return PlayVoice(cid, volume, pitch, false, bus, &sp);
}

void AudioEngine::UpdateVoiceSpatial(uint32_t voiceId, const VoiceSpatialParams& spatial) {
    if (!initialized_ || voiceId == 0u) return;
    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::UpdateVoiceSpatial;
    cmd.handleId = voiceId;
    cmd.v0 = spatial.position;
    cmd.v1 = spatial.velocity;
    cmd.f0 = spatial.minDistance;
    cmd.f1 = spatial.maxDistance;
    cmd.f2 = spatial.rolloff;
    cmd.f3 = spatial.dopplerScale;
    cmd.flag = spatial.spatialize;
    (void)mixer_.EnqueueCommand(cmd);
}

void AudioEngine::UpdateVoiceGainPitch(uint32_t voiceId, float volume, float pitch) {
    if (!initialized_ || voiceId == 0u) return;
    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::UpdateVoiceGainPitch;
    cmd.handleId = voiceId;
    cmd.f0 = volume;
    cmd.f1 = pitch;
    (void)mixer_.EnqueueCommand(cmd);
}

void AudioEngine::StopVoice(uint32_t voiceId) {
    if (!initialized_ || voiceId == 0u) return;
    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::StopVoice;
    cmd.handleId = voiceId;
    (void)mixer_.EnqueueCommand(cmd);
}

void AudioEngine::StopAllVoices() {
    if (!initialized_) return;
    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::StopAll;
    (void)mixer_.EnqueueCommand(cmd);
}

void AudioEngine::SetListener(const Vec3& pos, const Vec3& vel, const Vec3& forward,
                              const Vec3& up) {
    if (!initialized_) return;
    lastListener_.position = pos;
    lastListener_.velocity = vel;
    lastListener_.forward = Normalize(forward, {0.0f, 0.0f, -1.0f});
    lastListener_.up = Normalize(up, {0.0f, 1.0f, 0.0f});
    lastListener_.right =
        Normalize(Cross(lastListener_.forward, lastListener_.up), {1.0f, 0.0f, 0.0f});

    AudioCommand cmd{};
    cmd.kind = AudioCommandKind::SetListener;
    cmd.v0 = pos;
    cmd.v1 = vel;
    cmd.v2 = lastListener_.forward;
    cmd.v3 = lastListener_.up;
    (void)mixer_.EnqueueCommand(cmd);
}

void AudioEngine::ResetWorldBindings() {
    StopAllVoices();
    entityVoices_.clear();
    hasPrevListenerPos_ = false;
}

void AudioEngine::SyncWorld(ecs::World& world, const Vec3& fallbackListenerPos,
                            const Vec3& fallbackListenerFwd, const Vec3& fallbackListenerUp,
                            float dtSeconds, bool simulationActive) {
    if (!initialized_) return;

    // 1. Resolve active AudioListener (ECS AudioListenerComponent or fallback camera)
    Vec3 lPos = fallbackListenerPos;
    Vec3 lFwd = fallbackListenerFwd;
    Vec3 lUp = fallbackListenerUp;
    world.ForEach<ecs::TransformComponent, ecs::AudioListenerComponent>(
        [&](ecs::EntityId, const ecs::TransformComponent& tr,
            const ecs::AudioListenerComponent& al) {
            if (!al.active) return;
            lPos = tr.worldMatrix.ExtractTranslation();
            lFwd = Normalize({-tr.worldMatrix.m[8], -tr.worldMatrix.m[9], -tr.worldMatrix.m[10]},
                             {0.0f, 0.0f, -1.0f});
            lUp = Normalize({tr.worldMatrix.m[4], tr.worldMatrix.m[5], tr.worldMatrix.m[6]},
                            {0.0f, 1.0f, 0.0f});
        });

    Vec3 lVel{};
    if (hasPrevListenerPos_ && dtSeconds > 1e-4f) {
        lVel = (lPos - prevListenerPos_) / dtSeconds;
        // Clamp teleport spikes to avoid Doppler glitches
        if (LengthSq(lVel) > 2500.0f) lVel = {};
    }
    prevListenerPos_ = lPos;
    hasPrevListenerPos_ = true;
    SetListener(lPos, lVel, lFwd, lUp);

    // 2. Clean up voices for destroyed or detached entities
    for (auto it = entityVoices_.begin(); it != entityVoices_.end();) {
        const ecs::EntityId eid = it->second.entity;
        if (!world.IsAlive(eid) || !world.Has<ecs::AudioSourceComponent>(eid)) {
            if (it->second.voiceId != 0u) StopVoice(it->second.voiceId);
            it = entityVoices_.erase(it);
        } else {
            ++it;
        }
    }

    // 3. Upsert & spatially update all ECS AudioSourceComponent entities
    // (TransformComponent is optional so non-spatial ambient entities like PacificOcean always play!)
    world.ForEach<ecs::AudioSourceComponent>(
        [&](ecs::EntityId eid, ecs::AudioSourceComponent& src) {
            const uint64_t key = eid.Pack();
            const auto* tr = world.TryGet<ecs::TransformComponent>(eid);
            const Vec3 pos = tr ? tr->worldMatrix.ExtractTranslation() : Vec3{};

            auto& st = entityVoices_[key];
            st.entity = eid;

            Vec3 vel{};
            if (const auto* rb = world.TryGet<ecs::RigidBodyComponent>(eid)) {
                vel = rb->linearVelocity;
            } else if (st.hasPrevPos && dtSeconds > 1e-4f) {
                vel = (pos - st.prevWorldPos) / dtSeconds;
                if (LengthSq(vel) > 2500.0f) vel = {};
            }
            st.prevWorldPos = pos;
            st.hasPrevPos = true;

            const bool shouldPlay = simulationActive && src.playOnStart && !src.muted;
            const uint32_t clipId = FindClipId(src.clipName);

            VoiceSpatialParams sp{};
            sp.position = pos;
            sp.velocity = vel;
            sp.minDistance = src.minDistance;
            sp.maxDistance = src.maxDistance;
            sp.rolloff = src.rolloff;
            sp.dopplerScale = src.dopplerScale;
            sp.spatialize = src.spatialize;

            const SpatialEvalResult eval = EvaluateSpatial3D(lastListener_, sp);
            src.lastDistance = eval.distance;
            src.lastPan = eval.pan;

            if (!shouldPlay || clipId == kInvalidClip) {
                if (st.voiceId != 0u) {
                    StopVoice(st.voiceId);
                    st.voiceId = 0u;
                }
                src.isPlaying = false;
                src.activeVoiceId = 0u;
                return;
            }

            if (st.voiceId == 0u || st.clipName != src.clipName) {
                if (st.voiceId != 0u) StopVoice(st.voiceId);
                const AudioBus bus =
                    static_cast<AudioBus>(std::min<uint8_t>(src.bus, 3u));
                st.voiceId = PlayVoice(clipId, src.volume, src.pitch, src.looping, bus, &sp);
                st.clipName = src.clipName;
            } else {
                UpdateVoiceSpatial(st.voiceId, sp);
                UpdateVoiceGainPitch(st.voiceId, src.volume, src.pitch);
            }
            src.isPlaying = (st.voiceId != 0u);
            src.activeVoiceId = st.voiceId;
        });
}

bool AudioEngine::RenderOffline(float* outStereo, uint32_t frameCount) noexcept {
    if (!initialized_ || !backend_) return false;
    return backend_->RenderOffline(outStereo, frameCount);
}

AudioStats AudioEngine::GetStats() const {
    AudioStats st{};
    if (backend_) {
        st.backendName = backend_->GetName();
        st.hardwareOutput = backend_->IsHardwareOutput();
        st.running = backend_->IsRunning();
        st.sampleRate = backend_->GetSampleRate();
    }
    const MixerTelemetry mt = mixer_.GetTelemetry();
    st.registeredClips = static_cast<uint32_t>(ownedClips_.size());
    st.activeVoices = mt.activeVoices;
    st.totalRenderedFrames = mt.totalRenderedFrames;
    st.droppedCommands = mt.droppedCommands;
    st.rmsLeft = mt.rmsLeft;
    st.rmsRight = mt.rmsRight;
    st.masterVolume = busVolumes_[static_cast<size_t>(AudioBus::Master)];
    st.masterMuted = busMuted_[static_cast<size_t>(AudioBus::Master)];
    return st;
}

}  // namespace engine::audio
