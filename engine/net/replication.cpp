#include "engine/net/replication.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "engine/core/pak_format.h"
#include "engine/core/reflect.h"
#include "engine/ecs/components.h"

namespace engine::net {

namespace {

enum class MsgType : uint8_t {
    JoinRequest = 1u,
    JoinAccept = 2u,
    Heartbeat = 3u,
    Disconnect = 4u,
    ClientInput = 5u,
    WorldSnapshot = 6u,
    EntityDespawn = 7u,
};

struct NetWriter {
    std::vector<uint8_t> buf;

    void WriteU8(uint8_t v) { buf.push_back(v); }
    void WriteU16(uint16_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    }
    void WriteU32(uint32_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
    }
    void WriteF32(float f) {
        uint32_t bits = 0u;
        std::memcpy(&bits, &f, sizeof(bits));
        WriteU32(bits);
    }
    void WriteF64(double d) {
        uint64_t bits = 0ull;
        std::memcpy(&bits, &d, sizeof(bits));
        WriteU32(static_cast<uint32_t>(bits & 0xFFFFFFFFull));
        WriteU32(static_cast<uint32_t>((bits >> 32u) & 0xFFFFFFFFull));
    }
    void WriteVec3(const Vec3& v) {
        WriteF32(v.x);
        WriteF32(v.y);
        WriteF32(v.z);
    }
    void WriteQuat(const Quat& q) {
        WriteF32(q.x);
        WriteF32(q.y);
        WriteF32(q.z);
        WriteF32(q.w);
    }
    void WriteString(std::string_view s) {
        const uint16_t n = static_cast<uint16_t>(std::min<size_t>(s.size(), 255u));
        WriteU8(static_cast<uint8_t>(n));
        buf.insert(buf.end(), s.begin(), s.begin() + n);
    }
    void WriteBytes(const uint8_t* data, size_t len) {
        if (len > 0u && data) buf.insert(buf.end(), data, data + len);
    }
};

struct NetReader {
    const uint8_t* cur = nullptr;
    const uint8_t* end = nullptr;

    size_t Remaining() const noexcept { return (cur <= end) ? static_cast<size_t>(end - cur) : 0u; }

    bool ReadU8(uint8_t& out) noexcept {
        if (Remaining() < 1u) return false;
        out = *cur++;
        return true;
    }
    bool ReadU16(uint16_t& out) noexcept {
        if (Remaining() < 2u) return false;
        out = static_cast<uint16_t>(cur[0]) | (static_cast<uint16_t>(cur[1]) << 8u);
        cur += 2u;
        return true;
    }
    bool ReadU32(uint32_t& out) noexcept {
        if (Remaining() < 4u) return false;
        out = static_cast<uint32_t>(cur[0]) | (static_cast<uint32_t>(cur[1]) << 8u) |
              (static_cast<uint32_t>(cur[2]) << 16u) | (static_cast<uint32_t>(cur[3]) << 24u);
        cur += 4u;
        return true;
    }
    bool ReadF32(float& out) noexcept {
        uint32_t bits = 0u;
        if (!ReadU32(bits)) return false;
        std::memcpy(&out, &bits, sizeof(out));
        return std::isfinite(out);
    }
    bool ReadF64(double& out) noexcept {
        uint32_t lo = 0u, hi = 0u;
        if (!ReadU32(lo) || !ReadU32(hi)) return false;
        const uint64_t bits = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32u);
        std::memcpy(&out, &bits, sizeof(out));
        return std::isfinite(out);
    }
    bool ReadVec3(Vec3& out) noexcept {
        return ReadF32(out.x) && ReadF32(out.y) && ReadF32(out.z);
    }
    bool ReadQuat(Quat& out) noexcept {
        return ReadF32(out.x) && ReadF32(out.y) && ReadF32(out.z) && ReadF32(out.w);
    }
    bool ReadString(std::string& out) {
        uint8_t n = 0u;
        if (!ReadU8(n) || Remaining() < n) return false;
        out.assign(reinterpret_cast<const char*>(cur), n);
        cur += n;
        return true;
    }
};

constexpr float kPosEps = 1e-3f;
constexpr float kRotEps = 1e-3f;
constexpr float kScaleEps = 1e-3f;

bool Vec3Different(const Vec3& a, const Vec3& b, float eps) noexcept {
    return std::fabs(a.x - b.x) > eps || std::fabs(a.y - b.y) > eps || std::fabs(a.z - b.z) > eps;
}

bool QuatDifferent(const Quat& a, const Quat& b, float eps) noexcept {
    const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    return (1.0f - std::fabs(dot)) > eps;
}

std::vector<uint8_t> SerializeSingleField(const void* compPtr, const reflect::FieldInfo& field) {
    NetWriter w;
    switch (field.type) {
        case reflect::FieldType::Bool: {
            bool v = false;
            reflect::ReflectionRegistry::GetFieldBool(compPtr, field, v);
            w.WriteU8(v ? 1u : 0u);
            break;
        }
        case reflect::FieldType::Int32:
        case reflect::FieldType::UInt32:
        case reflect::FieldType::UInt8:
        case reflect::FieldType::EnumU8:
        case reflect::FieldType::EnumU32: {
            int32_t v = 0;
            reflect::ReflectionRegistry::GetFieldInt(compPtr, field, v);
            w.WriteU32(static_cast<uint32_t>(v));
            break;
        }
        case reflect::FieldType::Float: {
            float v = 0.0f;
            reflect::ReflectionRegistry::GetFieldFloat(compPtr, field, v);
            w.WriteF32(v);
            break;
        }
        case reflect::FieldType::Vec3:
        case reflect::FieldType::Color3: {
            Vec3 v{};
            reflect::ReflectionRegistry::GetFieldVec3(compPtr, field, v);
            w.WriteVec3(v);
            break;
        }
        case reflect::FieldType::Color4: {
            float c[4]{};
            std::memcpy(c, static_cast<const uint8_t*>(compPtr) + field.offset, sizeof(c));
            for (float f : c) w.WriteF32(f);
            break;
        }
        case reflect::FieldType::Quat: {
            Quat q{};
            std::memcpy(&q, static_cast<const uint8_t*>(compPtr) + field.offset, sizeof(Quat));
            w.WriteQuat(q);
            break;
        }
        case reflect::FieldType::String: {
            std::string s;
            reflect::ReflectionRegistry::GetFieldString(compPtr, field, s);
            w.WriteString(s);
            break;
        }
    }
    return w.buf;
}

bool DeserializeSingleField(void* compPtr, const reflect::FieldInfo& field, NetReader& r) {
    switch (field.type) {
        case reflect::FieldType::Bool: {
            uint8_t v = 0u;
            if (!r.ReadU8(v)) return false;
            reflect::ReflectionRegistry::SetFieldBool(compPtr, field, v != 0u);
            return true;
        }
        case reflect::FieldType::Int32:
        case reflect::FieldType::UInt32:
        case reflect::FieldType::UInt8:
        case reflect::FieldType::EnumU8:
        case reflect::FieldType::EnumU32: {
            uint32_t v = 0u;
            if (!r.ReadU32(v)) return false;
            reflect::ReflectionRegistry::SetFieldInt(compPtr, field, static_cast<int32_t>(v));
            return true;
        }
        case reflect::FieldType::Float: {
            float v = 0.0f;
            if (!r.ReadF32(v)) return false;
            reflect::ReflectionRegistry::SetFieldFloat(compPtr, field, v);
            return true;
        }
        case reflect::FieldType::Vec3:
        case reflect::FieldType::Color3: {
            Vec3 v{};
            if (!r.ReadVec3(v)) return false;
            reflect::ReflectionRegistry::SetFieldVec3(compPtr, field, v);
            return true;
        }
        case reflect::FieldType::Color4: {
            float c[4]{};
            for (float& f : c) {
                if (!r.ReadF32(f)) return false;
            }
            std::memcpy(static_cast<uint8_t*>(compPtr) + field.offset, c, sizeof(c));
            return true;
        }
        case reflect::FieldType::Quat: {
            Quat q{};
            if (!r.ReadQuat(q)) return false;
            std::memcpy(static_cast<uint8_t*>(compPtr) + field.offset, &q, sizeof(Quat));
            return true;
        }
        case reflect::FieldType::String: {
            std::string s;
            if (!r.ReadString(s)) return false;
            reflect::ReflectionRegistry::SetFieldString(compPtr, field, s);
            return true;
        }
    }
    return false;
}

}  // namespace

void ApplyPlayerInputStep(Vec3& inOutPos, Quat& inOutRot, const PlayerInputCmd& cmd) noexcept {
    const float dt = std::clamp(cmd.dt, 0.0f, 0.1f);
    const float fwd = std::clamp(cmd.moveForward, -1.0f, 1.0f);
    const float rgt = std::clamp(cmd.moveRight, -1.0f, 1.0f);
    const float speed = ((cmd.flags & 1u) != 0u) ? 7.5f : 4.5f;

    const float sy = std::sin(cmd.yawRad);
    const float cy = std::cos(cmd.yawRad);
    Vec3 dir{sy * fwd + cy * rgt, 0.0f, -cy * fwd + sy * rgt};
    const float lenSq = dir.x * dir.x + dir.z * dir.z;
    if (lenSq > 1.0f) {
        const float inv = 1.0f / std::sqrt(lenSq);
        dir.x *= inv;
        dir.z *= inv;
    }
    inOutPos.x += dir.x * speed * dt;
    inOutPos.z += dir.z * speed * dt;
    inOutRot = Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, cmd.yawRad);
}

NetSession::~NetSession() { Stop(nullptr); }

bool NetSession::StartHost(std::unique_ptr<INetTransport> transport, uint16_t listenPort,
                           const NetSessionConfig& cfg) {
    Stop(nullptr);
    if (!transport || !transport->Bind(listenPort)) return false;

    reflect::ReflectionRegistry::Instance().RegisterBuiltinComponents();
    transport_ = std::move(transport);
    config_ = cfg;
    role_ = NetRole::Host;
    nowSec_ = 0.0;
    snapshotAccumSec_ = 0.0;
    heartbeatAccumSec_ = 0.0;
    nextPeerId_ = 1u;
    nextNetId_ = 1u;
    hostSnapshotSeq_ = 1u;
    localPeerId_ = 0u;
    localPlayerNetId_ = 0u;
    hostPeers_.clear();
    endpointToPeerId_.clear();
    netIdToEntity_.clear();
    trackedHostNetIds_.clear();
    snapshotsSent_ = 0u;
    snapshotsReceived_ = 0u;
    despawnsProcessed_ = 0u;
    bwWindowSec_ = 0.0;
    bwPrevTxBytes_ = 0u;
    bwPrevRxBytes_ = 0u;
    txBytesPerSec_ = 0.0f;
    rxBytesPerSec_ = 0.0f;
    recvScratch_.resize(2048u);
    return true;
}

bool NetSession::StartClient(std::unique_ptr<INetTransport> transport,
                             const NetEndpoint& hostEndpoint, uint16_t localPort,
                             const NetSessionConfig& cfg) {
    Stop(nullptr);
    if (!transport || !hostEndpoint.IsValid() || !transport->Bind(localPort)) return false;

    reflect::ReflectionRegistry::Instance().RegisterBuiltinComponents();
    transport_ = std::move(transport);
    config_ = cfg;
    role_ = NetRole::Client;
    hostEndpoint_ = hostEndpoint;
    nowSec_ = 0.0;
    snapshotAccumSec_ = 0.0;
    heartbeatAccumSec_ = 0.0;
    clientConn_.Reset(hostEndpoint, nowSec_);
    clientConnected_ = false;
    joinSent_ = false;
    lastJoinRetrySec_ = -10.0;
    localPeerId_ = 0u;
    localPlayerNetId_ = 0u;
    lastClientSnapshotSeq_ = 0u;
    hasServerClock_ = false;
    estServerTimeSec_ = 0.0;
    nextInputSeq_ = 1u;
    pendingInputs_.clear();
    recentSentInputs_.clear();
    netIdToEntity_.clear();
    interpTracks_.clear();
    snapshotsSent_ = 0u;
    snapshotsReceived_ = 0u;
    despawnsProcessed_ = 0u;
    predictionReconciles_ = 0u;
    lastPredictionErrorMeters_ = 0.0f;
    bwWindowSec_ = 0.0;
    bwPrevTxBytes_ = 0u;
    bwPrevRxBytes_ = 0u;
    txBytesPerSec_ = 0.0f;
    rxBytesPerSec_ = 0.0f;
    recvScratch_.resize(2048u);
    return true;
}

void NetSession::Stop(ecs::World* world) {
    if (role_ == NetRole::Client && transport_ && transport_->IsOpen() && clientConnected_) {
        NetWriter w;
        w.WriteU8(static_cast<uint8_t>(MsgType::Disconnect));
        w.WriteU32(localPeerId_);
        // Send twice for immediate best-effort delivery before closing socket
        clientConn_.SendUnreliable(*transport_, w.buf.data(), w.buf.size(), nowSec_);
        clientConn_.SendReliable(*transport_, w.buf.data(), w.buf.size(), nowSec_,
                                 NetChannel::Control);
    }
    if (role_ == NetRole::Host && world) {
        for (auto& [pid, peer] : hostPeers_) {
            (void)pid;
            if (peer.avatarEntity.IsValid() && world->IsAlive(peer.avatarEntity)) {
                world->DestroyEntity(peer.avatarEntity);
            }
        }
    } else if (role_ == NetRole::Client && world) {
        for (auto& [nid, ent] : netIdToEntity_) {
            (void)nid;
            if (ent.IsValid() && world->IsAlive(ent)) {
                world->DestroyEntity(ent);
            }
        }
    }
    if (transport_) {
        transport_->Close();
        transport_.reset();
    }
    role_ = NetRole::Offline;
    clientConnected_ = false;
    joinSent_ = false;
    hostPeers_.clear();
    endpointToPeerId_.clear();
    netIdToEntity_.clear();
    trackedHostNetIds_.clear();
    pendingInputs_.clear();
    recentSentInputs_.clear();
    interpTracks_.clear();
}

uint32_t NetSession::RegisterReplicatedEntity(ecs::World& world, ecs::EntityId e,
                                              uint32_t ownerPeerId, std::string_view archetypeTag) {
    if (!world.IsAlive(e)) return 0u;
    auto* ni = world.TryGet<ecs::NetworkIdentityComponent>(e);
    if (!ni) {
        ni = &world.Emplace<ecs::NetworkIdentityComponent>(e);
    }
    if (ni->netId == 0u) {
        ni->netId = nextNetId_++;
        if (nextNetId_ == 0u) nextNetId_ = 1u;
    } else if (ni->netId >= nextNetId_) {
        nextNetId_ = ni->netId + 1u;
    }
    ni->ownerPeerId = ownerPeerId;
    if (!archetypeTag.empty()) {
        ni->archetypeTag = std::string(archetypeTag);
    }
    netIdToEntity_[ni->netId] = e;
    return ni->netId;
}

ecs::EntityId NetSession::FindEntityByNetId(uint32_t netId) const noexcept {
    auto it = netIdToEntity_.find(netId);
    return (it != netIdToEntity_.end()) ? it->second : ecs::kInvalidEntity;
}

void NetSession::CaptureReflectedFields(const ecs::World& world, ecs::EntityId e,
                                        std::string_view compName,
                                        std::vector<std::vector<uint8_t>>& outFields) {
    outFields.clear();
    const auto* info = reflect::ReflectionRegistry::Instance().FindComponent(compName);
    if (!info || !info->tryGetConstOnEntity) return;
    const void* compPtr = info->tryGetConstOnEntity(world, e);
    if (!compPtr) return;
    const size_t n = std::min<size_t>(info->fields.size(), 32u);
    outFields.resize(n);
    for (size_t i = 0u; i < n; ++i) {
        if (!info->fields[i].IsSerializable()) continue;
        outFields[i] = SerializeSingleField(compPtr, info->fields[i]);
    }
}

uint32_t NetSession::ComputeDirtyFieldMask(const std::vector<std::vector<uint8_t>>& prev,
                                           const std::vector<std::vector<uint8_t>>& curr) {
    if (curr.empty()) return 0u;
    uint32_t mask = 0u;
    const size_t n = std::min<size_t>(curr.size(), 32u);
    for (size_t i = 0u; i < n; ++i) {
        if (curr[i].empty()) continue;
        if (i >= prev.size() || prev[i] != curr[i]) {
            mask |= (1u << static_cast<uint32_t>(i));
        }
    }
    return mask;
}

void NetSession::ApplyReflectedFields(ecs::World& world, ecs::EntityId e, std::string_view compName,
                                      uint32_t dirtyMask, const uint8_t*& cursor,
                                      const uint8_t* end, bool& ok) {
    if (dirtyMask == 0u) return;
    const auto* info = reflect::ReflectionRegistry::Instance().FindComponent(compName);
    if (!info || !info->tryGetOnEntity || !info->emplaceDefaultOnEntity) {
        ok = false;
        return;
    }
    void* compPtr = info->tryGetOnEntity(world, e);
    if (!compPtr) {
        compPtr = info->emplaceDefaultOnEntity(world, e);
    }
    NetReader r{cursor, end};
    const size_t n = std::min<size_t>(info->fields.size(), 32u);
    bool touched = false;
    for (size_t i = 0u; i < n; ++i) {
        if ((dirtyMask & (1u << static_cast<uint32_t>(i))) == 0u) continue;
        if (!DeserializeSingleField(compPtr, info->fields[i], r)) {
            ok = false;
            return;
        }
        touched = true;
    }
    if (touched && info->onPostEdit) {
        info->onPostEdit(compPtr);
    }
    cursor = r.cur;
}

NetSession::EntityBaseline NetSession::CaptureBaseline(const ecs::World& world, ecs::EntityId e) {
    EntityBaseline b{};
    b.valid = true;
    if (const auto* tr = world.TryGet<ecs::TransformComponent>(e)) {
        b.pos = tr->position;
        b.rot = tr->rotation;
        b.scale = tr->scale;
    }
    const auto* ni = world.TryGet<ecs::NetworkIdentityComponent>(e);
    if (!ni || ni->replicateReflected) {
        CaptureReflectedFields(world, e, "LightComponent", b.lightFields);
        CaptureReflectedFields(world, e, "ScriptBehaviorComponent", b.scriptFields);
        CaptureReflectedFields(world, e, "MeshRendererComponent", b.meshFields);
    }
    return b;
}

ecs::EntityId NetSession::SpawnRemoteEntity(ecs::World& world, uint32_t netId, uint32_t ownerPeerId,
                                            uint32_t rateHz, bool interpRemote,
                                            std::string_view name, std::string_view archetypeTag) {
    ecs::EntityId e = world.CreateEntity(name.empty() ? "NetEntity" : name);
    auto& ni = world.Emplace<ecs::NetworkIdentityComponent>(e);
    ni.netId = netId;
    ni.ownerPeerId = ownerPeerId;
    ni.replicateRateHz = std::clamp(rateHz, 1u, 60u);
    ni.interpolateRemote = interpRemote;
    ni.archetypeTag = std::string(archetypeTag);

    if (archetypeTag == "player") {
        auto& mr = world.Emplace<ecs::MeshRendererComponent>(e);
        mr.meshId = 2u;  // Cylinder/avatar capsule primitive
        mr.materialSlot = 1u;
        mr.color[0] = (ownerPeerId % 3u == 1u) ? 0.25f : ((ownerPeerId % 3u == 2u) ? 0.95f : 0.35f);
        mr.color[1] = (ownerPeerId % 3u == 1u) ? 0.85f : ((ownerPeerId % 3u == 2u) ? 0.45f : 0.90f);
        mr.color[2] = (ownerPeerId % 3u == 1u) ? 0.95f : ((ownerPeerId % 3u == 2u) ? 0.25f : 0.45f);
        mr.color[3] = 1.0f;
    }
    netIdToEntity_[netId] = e;
    return e;
}

void NetSession::SubmitLocalInput(ecs::World& world, const PlayerInputCmd& input) {
    if (role_ != NetRole::Client || !clientConnected_ || !transport_) return;

    PlayerInputCmd cmd = input;
    cmd.inputSeq = nextInputSeq_++;
    cmd.dt = std::clamp(cmd.dt, 1.0f / 240.0f, 0.1f);

    // 1. Immediate Client-Side Prediction on local owned avatar
    const ecs::EntityId localEnt = FindEntityByNetId(localPlayerNetId_);
    if (localEnt.IsValid() && world.IsAlive(localEnt)) {
        if (auto* tr = world.TryGet<ecs::TransformComponent>(localEnt)) {
            ApplyPlayerInputStep(tr->position, tr->rotation, cmd);
            tr->dirty = true;
        }
    }

    pendingInputs_.push_back(cmd);
    while (pendingInputs_.size() > 128u) pendingInputs_.pop_front();

    recentSentInputs_.push_back(cmd);
    while (recentSentInputs_.size() > 3u) recentSentInputs_.pop_front();

    // 2. Transmit current + up to 2 recent inputs (redundancy absorbs 15% UDP loss cleanly!)
    NetWriter w;
    w.WriteU8(static_cast<uint8_t>(MsgType::ClientInput));
    w.WriteU8(static_cast<uint8_t>(recentSentInputs_.size()));
    for (const auto& c : recentSentInputs_) {
        w.WriteU32(c.inputSeq);
        w.WriteF32(c.moveForward);
        w.WriteF32(c.moveRight);
        w.WriteF32(c.yawRad);
        w.WriteF32(c.dt);
        w.WriteU8(c.flags);
    }
    clientConn_.SendUnreliable(*transport_, w.buf.data(), w.buf.size(), nowSec_);
}

void NetSession::Update(ecs::World& world, double dtSeconds) {
    if (role_ == NetRole::Offline || !transport_) return;
    const double dt = std::clamp(dtSeconds, 0.0, 0.1);
    nowSec_ += dt;

    if (role_ == NetRole::Host) {
        UpdateHost(world, dt);
    } else if (role_ == NetRole::Client) {
        UpdateClient(world, dt);
    }
    UpdateBandwidthWindow(dt);
}

void NetSession::UpdateHost(ecs::World& world, double dtSeconds) {
    // 1. Auto-register any World entity with NetworkIdentityComponent
    std::vector<uint32_t> aliveNetIds;
    world.ForEach<ecs::NetworkIdentityComponent>(
        [&](ecs::EntityId e, ecs::NetworkIdentityComponent& ni) {
            if (ni.netId == 0u) {
                ni.netId = nextNetId_++;
                if (nextNetId_ == 0u) nextNetId_ = 1u;
            } else if (ni.netId >= nextNetId_) {
                nextNetId_ = ni.netId + 1u;
            }
            netIdToEntity_[ni.netId] = e;
            aliveNetIds.push_back(ni.netId);
        });

    // Detect destroyed replicated entities on Host and reliably broadcast Despawn
    for (uint32_t prevId : trackedHostNetIds_) {
        if (std::find(aliveNetIds.begin(), aliveNetIds.end(), prevId) == aliveNetIds.end()) {
            netIdToEntity_.erase(prevId);
            BroadcastDespawn(prevId);
        }
    }
    trackedHostNetIds_ = std::move(aliveNetIds);

    // 2. Drain all incoming UDP datagrams
    NetEndpoint src{};
    for (uint32_t iter = 0u; iter < 256u; ++iter) {
        const int n = transport_->RecvFrom(src, recvScratch_.data(), recvScratch_.size());
        if (n <= 0) break;
        HandleHostMessage(world, src, recvScratch_.data(), static_cast<size_t>(n));
    }

    // 3. Check peer timeouts & pump reliable retransmissions
    std::vector<uint32_t> timedOutPeers;
    for (auto& [pid, peer] : hostPeers_) {
        peer.conn.PumpRetransmits(*transport_, nowSec_);
        if (nowSec_ - peer.conn.LastRecvTimeSec() > static_cast<double>(config_.peerTimeoutSec)) {
            timedOutPeers.push_back(pid);
        }
    }
    for (uint32_t pid : timedOutPeers) {
        RemoveHostPeer(world, pid);
    }

    // 4. Broadcast reflection-driven delta snapshots at configured snapshotRateHz
    const double snapInterval = 1.0 / static_cast<double>(std::clamp(config_.snapshotRateHz, 1.0f, 60.0f));
    snapshotAccumSec_ += dtSeconds;
    if (snapshotAccumSec_ >= snapInterval) {
        snapshotAccumSec_ = std::fmod(snapshotAccumSec_, snapInterval);
        BroadcastHostSnapshots(world);
    }
}

void NetSession::HandleHostMessage(ecs::World& world, const NetEndpoint& src, const uint8_t* raw,
                                   size_t size) {
    auto epIt = endpointToPeerId_.find(src);
    if (epIt == endpointToPeerId_.end()) {
        // Expect JoinRequest from new peer
        PacketHeader hdr{};
        if (!DecodePacketHeader(raw, size, hdr)) return;
        if (hostPeers_.size() >= config_.maxClients) return;

        PeerConnection tempConn(src, nowSec_);
        const uint8_t* payload = nullptr;
        size_t payloadSize = 0u;
        bool deliver = false;
        if (!tempConn.ProcessIncoming(raw, size, nowSec_, hdr, payload, payloadSize, deliver,
                                      ackScratch_) ||
            !deliver || payloadSize < 1u) {
            return;
        }
        NetReader r{payload, payload + payloadSize};
        uint8_t msgType = 0u;
        if (!r.ReadU8(msgType) || msgType != static_cast<uint8_t>(MsgType::JoinRequest)) return;

        std::string playerName;
        std::string archetype;
        if (!r.ReadString(playerName) || !r.ReadString(archetype)) return;
        if (playerName.empty()) playerName = "Sailor";
        if (archetype.empty()) archetype = "player";

        const uint32_t peerId = nextPeerId_++;
        ecs::EntityId avatar = world.CreateEntity("Peer_" + std::to_string(peerId) + "_" + playerName);
        if (auto* tr = world.TryGet<ecs::TransformComponent>(avatar)) {
            tr->position = {-2.0f + static_cast<float>(peerId) * 2.2f, 0.85f, 3.0f};
            tr->dirty = true;
        }
        auto& mr = world.Emplace<ecs::MeshRendererComponent>(avatar);
        mr.meshId = 2u;
        mr.materialSlot = 1u;
        mr.color[0] = (peerId % 3u == 1u) ? 0.25f : ((peerId % 3u == 2u) ? 0.95f : 0.35f);
        mr.color[1] = (peerId % 3u == 1u) ? 0.85f : ((peerId % 3u == 2u) ? 0.45f : 0.90f);
        mr.color[2] = (peerId % 3u == 1u) ? 0.95f : ((peerId % 3u == 2u) ? 0.25f : 0.45f);
        mr.color[3] = 1.0f;
        const uint32_t avatarNetId = RegisterReplicatedEntity(world, avatar, peerId, archetype);
        trackedHostNetIds_.push_back(avatarNetId);
        if (onAvatarSpawn_) {
            onAvatarSpawn_(world, avatar, peerId, playerName);
        }

        HostPeer peer{};
        peer.peerId = peerId;
        peer.playerName = playerName;
        peer.avatarEntity = avatar;
        peer.avatarNetId = avatarNetId;
        peer.conn = std::move(tempConn);

        NetWriter acc;
        acc.WriteU8(static_cast<uint8_t>(MsgType::JoinAccept));
        acc.WriteU32(peerId);
        acc.WriteU32(avatarNetId);
        acc.WriteF64(nowSec_);
        peer.conn.SendReliable(*transport_, acc.buf.data(), acc.buf.size(), nowSec_,
                               NetChannel::Control);

        endpointToPeerId_[src] = peerId;
        hostPeers_.emplace(peerId, std::move(peer));
        return;
    }

    auto peerIt = hostPeers_.find(epIt->second);
    if (peerIt == hostPeers_.end()) return;
    HostPeer& peer = peerIt->second;

    PacketHeader hdr{};
    const uint8_t* payload = nullptr;
    size_t payloadSize = 0u;
    bool deliver = false;
    if (!peer.conn.ProcessIncoming(raw, size, nowSec_, hdr, payload, payloadSize, deliver,
                                   ackScratch_)) {
        return;
    }

    // Advance confirmed delta baselines for any ACKed snapshot packets!
    if (!ackScratch_.empty() && !peer.inFlightSnapshots.empty()) {
        for (uint16_t ackedSeq : ackScratch_) {
            for (auto it = peer.inFlightSnapshots.begin(); it != peer.inFlightSnapshots.end();) {
                if (it->transportSeq == ackedSeq) {
                    for (auto& [nid, st] : it->sentStates) {
                        peer.confirmedBaselines[nid] = std::move(st);
                    }
                    it = peer.inFlightSnapshots.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    if (!deliver || !payload || payloadSize < 1u) return;

    NetReader r{payload, payload + payloadSize};
    uint8_t msgType = 0u;
    if (!r.ReadU8(msgType)) return;

    if (msgType == static_cast<uint8_t>(MsgType::JoinRequest)) {
        // Re-send JoinAccept if client missed original
        NetWriter acc;
        acc.WriteU8(static_cast<uint8_t>(MsgType::JoinAccept));
        acc.WriteU32(peer.peerId);
        acc.WriteU32(peer.avatarNetId);
        acc.WriteF64(nowSec_);
        peer.conn.SendReliable(*transport_, acc.buf.data(), acc.buf.size(), nowSec_,
                               NetChannel::Control);
    } else if (msgType == static_cast<uint8_t>(MsgType::Disconnect)) {
        const uint32_t pid = peer.peerId;
        RemoveHostPeer(world, pid);
    } else if (msgType == static_cast<uint8_t>(MsgType::ClientInput)) {
        uint8_t count = 0u;
        if (!r.ReadU8(count)) return;
        for (uint8_t i = 0u; i < count; ++i) {
            PlayerInputCmd cmd{};
            if (!r.ReadU32(cmd.inputSeq) || !r.ReadF32(cmd.moveForward) ||
                !r.ReadF32(cmd.moveRight) || !r.ReadF32(cmd.yawRad) || !r.ReadF32(cmd.dt) ||
                !r.ReadU8(cmd.flags)) {
                break;
            }
            if (cmd.inputSeq > peer.lastProcessedInputSeq) {
                peer.lastProcessedInputSeq = cmd.inputSeq;
                if (peer.avatarEntity.IsValid() && world.IsAlive(peer.avatarEntity)) {
                    if (auto* tr = world.TryGet<ecs::TransformComponent>(peer.avatarEntity)) {
                        ApplyPlayerInputStep(tr->position, tr->rotation, cmd);
                        tr->dirty = true;
                    }
                }
            }
        }
    } else if (msgType == static_cast<uint8_t>(MsgType::Heartbeat)) {
        // Heartbeat already updated lastRecvTimeSec & processed ACKs above
    }
}

void NetSession::RemoveHostPeer(ecs::World& world, uint32_t peerId) {
    auto it = hostPeers_.find(peerId);
    if (it == hostPeers_.end()) return;
    const NetEndpoint ep = it->second.conn.Endpoint();
    const ecs::EntityId avatar = it->second.avatarEntity;
    const uint32_t avatarNetId = it->second.avatarNetId;

    hostPeers_.erase(it);
    endpointToPeerId_.erase(ep);

    if (avatar.IsValid() && world.IsAlive(avatar)) {
        world.DestroyEntity(avatar);
    }
    netIdToEntity_.erase(avatarNetId);
    trackedHostNetIds_.erase(
        std::remove(trackedHostNetIds_.begin(), trackedHostNetIds_.end(), avatarNetId),
        trackedHostNetIds_.end());
    BroadcastDespawn(avatarNetId);
}

void NetSession::BroadcastDespawn(uint32_t netId) {
    if (netId == 0u || !transport_) return;
    NetWriter w;
    w.WriteU8(static_cast<uint8_t>(MsgType::EntityDespawn));
    w.WriteU32(netId);
    for (auto& [pid, peer] : hostPeers_) {
        (void)pid;
        peer.confirmedBaselines.erase(netId);
        peer.conn.SendReliable(*transport_, w.buf.data(), w.buf.size(), nowSec_,
                               NetChannel::Reliable);
    }
    ++despawnsProcessed_;
}

void NetSession::BroadcastHostSnapshots(ecs::World& world) {
    if (hostPeers_.empty()) return;
    ++hostSnapshotSeq_;
    for (auto& [pid, peer] : hostPeers_) {
        (void)pid;
        SendSnapshotToPeer(world, peer);
    }
}

void NetSession::SendSnapshotToPeer(ecs::World& world, HostPeer& peer) {
    NetWriter body;
    body.WriteU32(hostSnapshotSeq_);
    body.WriteF64(nowSec_);
    body.WriteU32(peer.lastProcessedInputSeq);

    const size_t countPos = body.buf.size();
    body.WriteU16(0u);  // placeholder for entity record count

    PendingSnapshotCommit commit{};
    uint16_t entityCount = 0u;
    constexpr size_t kMaxRawSnapshotBytes = 1160u;

    world.ForEach<ecs::NetworkIdentityComponent>(
        [&](ecs::EntityId e, const ecs::NetworkIdentityComponent& ni) {
            if (ni.netId == 0u) return;
            if (body.buf.size() >= kMaxRawSnapshotBytes) return;

            const EntityBaseline curr = CaptureBaseline(world, e);
            auto baseIt = peer.confirmedBaselines.find(ni.netId);
            const bool isSpawn = (baseIt == peer.confirmedBaselines.end() || !baseIt->second.valid);

            uint8_t xformMask = 0u;
            if (ni.replicateTransform) {
                if (isSpawn || Vec3Different(baseIt->second.pos, curr.pos, kPosEps)) xformMask |= 1u;
                if (isSpawn || QuatDifferent(baseIt->second.rot, curr.rot, kRotEps)) xformMask |= 2u;
                if (isSpawn || Vec3Different(baseIt->second.scale, curr.scale, kScaleEps)) xformMask |= 4u;
            }

            const std::vector<std::vector<uint8_t>> emptyFields;
            const uint32_t lightMask = ni.replicateReflected
                                           ? ComputeDirtyFieldMask(
                                                 isSpawn ? emptyFields : baseIt->second.lightFields,
                                                 curr.lightFields)
                                           : 0u;
            const uint32_t scriptMask = ni.replicateReflected
                                            ? ComputeDirtyFieldMask(
                                                  isSpawn ? emptyFields : baseIt->second.scriptFields,
                                                  curr.scriptFields)
                                            : 0u;
            const uint32_t meshMask = ni.replicateReflected
                                          ? ComputeDirtyFieldMask(
                                                isSpawn ? emptyFields : baseIt->second.meshFields,
                                                curr.meshFields)
                                          : 0u;

            uint8_t compMask = 0u;
            if (xformMask != 0u) compMask |= (1u << 0u);
            if (lightMask != 0u) compMask |= (1u << 1u);
            if (scriptMask != 0u) compMask |= (1u << 2u);
            if (meshMask != 0u) compMask |= (1u << 3u);

            if (!isSpawn && compMask == 0u) return;  // Zero delta: omit completely to save bandwidth!

            NetWriter rec;
            rec.WriteU32(ni.netId);
            uint8_t recFlags = compMask | (isSpawn ? 0x80u : 0x00u);
            rec.WriteU8(recFlags);
            if (isSpawn) {
                rec.WriteU32(ni.ownerPeerId);
                rec.WriteU8(static_cast<uint8_t>(std::clamp(ni.replicateRateHz, 1u, 60u)));
                rec.WriteU8(ni.interpolateRemote ? 1u : 0u);
                const auto* tag = world.TryGet<ecs::TagComponent>(e);
                rec.WriteString(tag ? std::string_view(tag->name) : std::string_view("Entity"));
                rec.WriteString(ni.archetypeTag);
            }
            if ((compMask & (1u << 0u)) != 0u) {
                rec.WriteU8(xformMask);
                if ((xformMask & 1u) != 0u) rec.WriteVec3(curr.pos);
                if ((xformMask & 2u) != 0u) rec.WriteQuat(curr.rot);
                if ((xformMask & 4u) != 0u) rec.WriteVec3(curr.scale);
            }
            auto writeReflected = [&](uint32_t mask, const std::vector<std::vector<uint8_t>>& flds) {
                rec.WriteU32(mask);
                for (size_t i = 0u; i < flds.size() && i < 32u; ++i) {
                    if ((mask & (1u << static_cast<uint32_t>(i))) != 0u) {
                        rec.WriteBytes(flds[i].data(), flds[i].size());
                    }
                }
            };
            if ((compMask & (1u << 1u)) != 0u) writeReflected(lightMask, curr.lightFields);
            if ((compMask & (1u << 2u)) != 0u) writeReflected(scriptMask, curr.scriptFields);
            if ((compMask & (1u << 3u)) != 0u) writeReflected(meshMask, curr.meshFields);

            if (body.buf.size() + rec.buf.size() > kMaxRawSnapshotBytes && entityCount > 0u) {
                return;
            }
            body.WriteBytes(rec.buf.data(), rec.buf.size());
            commit.sentStates[ni.netId] = curr;
            ++entityCount;
        });

    // Patch entity count in little-endian
    body.buf[countPos + 0u] = static_cast<uint8_t>(entityCount & 0xFFu);
    body.buf[countPos + 1u] = static_cast<uint8_t>((entityCount >> 8u) & 0xFFu);

    NetWriter pkt;
    pkt.WriteU8(static_cast<uint8_t>(MsgType::WorldSnapshot));
    bool compressed = false;
    std::vector<uint8_t> compBuf;
    if (config_.enableFastLzCompression && body.buf.size() >= 128u) {
        if (pak_fmt::CompressFastLz(std::span<const uint8_t>(body.buf.data(), body.buf.size()),
                                    compBuf) &&
            compBuf.size() + 4u < body.buf.size()) {
            compressed = true;
        }
    }
    if (compressed) {
        pkt.WriteU8(1u);
        pkt.WriteU16(static_cast<uint16_t>(body.buf.size()));
        pkt.WriteBytes(compBuf.data(), compBuf.size());
    } else {
        pkt.WriteU8(0u);
        pkt.WriteBytes(body.buf.data(), body.buf.size());
    }

    const uint16_t seq = peer.conn.SendUnreliable(*transport_, pkt.buf.data(), pkt.buf.size(), nowSec_);
    if (seq != 0u) {
        ++snapshotsSent_;
        if (!commit.sentStates.empty()) {
            commit.transportSeq = seq;
            peer.inFlightSnapshots.push_back(std::move(commit));
            while (peer.inFlightSnapshots.size() > 32u) {
                peer.inFlightSnapshots.pop_front();
            }
        }
    }
}

void NetSession::UpdateClient(ecs::World& world, double dtSeconds) {
    if (hasServerClock_) {
        estServerTimeSec_ += dtSeconds;
    }

    // 1. Send / retry JoinRequest until Host accepts
    if (!clientConnected_ && (nowSec_ - lastJoinRetrySec_ >= 0.25)) {
        lastJoinRetrySec_ = nowSec_;
        NetWriter req;
        req.WriteU8(static_cast<uint8_t>(MsgType::JoinRequest));
        req.WriteString(config_.localPlayerName);
        req.WriteString("player");
        clientConn_.SendReliable(*transport_, req.buf.data(), req.buf.size(), nowSec_,
                                 NetChannel::Control);
        joinSent_ = true;
    }

    // 2. Drain incoming packets from Host
    NetEndpoint src{};
    for (uint32_t iter = 0u; iter < 256u; ++iter) {
        const int n = transport_->RecvFrom(src, recvScratch_.data(), recvScratch_.size());
        if (n <= 0) break;
        if (src == hostEndpoint_) {
            HandleClientMessage(world, recvScratch_.data(), static_cast<size_t>(n));
        }
    }

    clientConn_.PumpRetransmits(*transport_, nowSec_);

    // 3. Periodic / fast ACK keepalive so Host confirmedBaselines advance within 1 RTT even when idle
    heartbeatAccumSec_ += dtSeconds;
    const double ackInterval = std::min(static_cast<double>(config_.heartbeatIntervalSec), 0.10);
    if (clientConnected_ && heartbeatAccumSec_ >= ackInterval) {
        heartbeatAccumSec_ = 0.0;
        NetWriter hb;
        hb.WriteU8(static_cast<uint8_t>(MsgType::Heartbeat));
        hb.WriteF64(nowSec_);
        clientConn_.SendUnreliable(*transport_, hb.buf.data(), hb.buf.size(), nowSec_);
    }

    // 4. Advance 100ms interpolation buffer for remote entities
    ApplyRemoteInterpolation(world);
}

void NetSession::HandleClientMessage(ecs::World& world, const uint8_t* raw, size_t size) {
    PacketHeader hdr{};
    const uint8_t* payload = nullptr;
    size_t payloadSize = 0u;
    bool deliver = false;
    if (!clientConn_.ProcessIncoming(raw, size, nowSec_, hdr, payload, payloadSize, deliver,
                                     ackScratch_)) {
        return;
    }
    if (!deliver || !payload || payloadSize < 1u) return;

    NetReader r{payload, payload + payloadSize};
    uint8_t msgType = 0u;
    if (!r.ReadU8(msgType)) return;

    if (msgType == static_cast<uint8_t>(MsgType::JoinAccept)) {
        uint32_t peerId = 0u, playerNetId = 0u;
        double srvTime = 0.0;
        if (r.ReadU32(peerId) && r.ReadU32(playerNetId) && r.ReadF64(srvTime)) {
            localPeerId_ = peerId;
            localPlayerNetId_ = playerNetId;
            clientConnected_ = true;
            estServerTimeSec_ = srvTime;
            hasServerClock_ = true;
        }
    } else if (msgType == static_cast<uint8_t>(MsgType::EntityDespawn)) {
        uint32_t netId = 0u;
        if (r.ReadU32(netId)) {
            auto it = netIdToEntity_.find(netId);
            if (it != netIdToEntity_.end()) {
                if (it->second.IsValid() && world.IsAlive(it->second)) {
                    world.DestroyEntity(it->second);
                }
                netIdToEntity_.erase(it);
            }
            interpTracks_.erase(netId);
            ++despawnsProcessed_;
        }
    } else if (msgType == static_cast<uint8_t>(MsgType::WorldSnapshot)) {
        uint8_t isComp = 0u;
        if (!r.ReadU8(isComp)) return;
        if (isComp == 1u) {
            uint16_t rawLen = 0u;
            if (!r.ReadU16(rawLen)) return;
            std::vector<uint8_t> decomp;
            if (!pak_fmt::DecompressFastLz(std::span<const uint8_t>(r.cur, r.Remaining()), rawLen,
                                           decomp)) {
                return;
            }
            ApplyWorldSnapshot(world, decomp.data(), decomp.size());
        } else {
            ApplyWorldSnapshot(world, r.cur, r.Remaining());
        }
    }
}

void NetSession::ApplyWorldSnapshot(ecs::World& world, const uint8_t* data, size_t size) {
    NetReader r{data, data + size};
    uint32_t snapSeq = 0u;
    double srvTime = 0.0;
    uint32_t lastAckedInput = 0u;
    uint16_t entityCount = 0u;
    if (!r.ReadU32(snapSeq) || !r.ReadF64(srvTime) || !r.ReadU32(lastAckedInput) ||
        !r.ReadU16(entityCount)) {
        return;
    }
    if (snapSeq <= lastClientSnapshotSeq_) return;  // Ignore out-of-order stale snapshots
    lastClientSnapshotSeq_ = snapSeq;
    ++snapshotsReceived_;

    if (!hasServerClock_ || std::fabs(srvTime - estServerTimeSec_) > 0.25) {
        estServerTimeSec_ = srvTime;
        hasServerClock_ = true;
    } else {
        estServerTimeSec_ = estServerTimeSec_ * 0.8 + srvTime * 0.2;
    }

    for (uint16_t i = 0u; i < entityCount; ++i) {
        uint32_t netId = 0u;
        uint8_t recFlags = 0u;
        if (!r.ReadU32(netId) || !r.ReadU8(recFlags)) return;
        const bool isSpawn = (recFlags & 0x80u) != 0u;
        const uint8_t compMask = recFlags & 0x7Fu;

        ecs::EntityId e = FindEntityByNetId(netId);
        bool newlySpawned = false;
        if (isSpawn) {
            uint32_t ownerPeer = 0u;
            uint8_t rateHz = 20u, interp = 1u;
            std::string name, archetype;
            if (!r.ReadU32(ownerPeer) || !r.ReadU8(rateHz) || !r.ReadU8(interp) ||
                !r.ReadString(name) || !r.ReadString(archetype)) {
                return;
            }
            if (!e.IsValid() || !world.IsAlive(e)) {
                e = SpawnRemoteEntity(world, netId, ownerPeer, rateHz, interp != 0u, name,
                                      archetype);
                newlySpawned = true;
            }
        }
        if (!e.IsValid() || !world.IsAlive(e)) {
            // Skip remaining records cleanly if entity wasn't spawned yet (will resync next snapshot)
            return;
        }

        if ((compMask & (1u << 0u)) != 0u) {
            uint8_t xformMask = 0u;
            if (!r.ReadU8(xformMask)) return;
            auto* tr = world.TryGet<ecs::TransformComponent>(e);
            Vec3 newPos = tr ? tr->position : Vec3{0.0f, 0.0f, 0.0f};
            Quat newRot = tr ? tr->rotation : Quat{0.0f, 0.0f, 0.0f, 1.0f};
            Vec3 newScale = tr ? tr->scale : Vec3{1.0f, 1.0f, 1.0f};
            if ((xformMask & 1u) != 0u && !r.ReadVec3(newPos)) return;
            if ((xformMask & 2u) != 0u && !r.ReadQuat(newRot)) return;
            if ((xformMask & 4u) != 0u && !r.ReadVec3(newScale)) return;

            if (tr) {
                const auto* ni = world.TryGet<ecs::NetworkIdentityComponent>(e);
                const bool isLocalPlayer = (netId == localPlayerNetId_ && localPlayerNetId_ != 0u);
                if (isLocalPlayer) {
                    // Client-Side Prediction Reconciliation!
                    while (!pendingInputs_.empty() &&
                           pendingInputs_.front().inputSeq <= lastAckedInput) {
                        pendingInputs_.pop_front();
                    }
                    Vec3 reconciledPos = newPos;
                    Quat reconciledRot = newRot;
                    for (const auto& pending : pendingInputs_) {
                        ApplyPlayerInputStep(reconciledPos, reconciledRot, pending);
                    }
                    const Vec3 err = reconciledPos - tr->position;
                    const float errLen = std::sqrt(err.x * err.x + err.y * err.y + err.z * err.z);
                    lastPredictionErrorMeters_ = errLen;
                    ++predictionReconciles_;
                    if (newlySpawned || errLen > config_.predictionSnapThreshold) {
                        tr->position = reconciledPos;
                        tr->rotation = reconciledRot;
                    } else {
                        const float alpha = std::clamp(config_.predictionSmoothRate, 0.05f, 1.0f);
                        tr->position = tr->position + err * alpha;
                        tr->rotation = Quat::Slerp(tr->rotation, reconciledRot, alpha);
                    }
                    tr->scale = newScale;
                    tr->dirty = true;
                } else if (ni && ni->interpolateRemote && !newlySpawned) {
                    auto& track = interpTracks_[netId];
                    if (track.samples.empty() || srvTime > track.samples.back().serverTimeSec) {
                        track.samples.push_back({srvTime, newPos, newRot, newScale});
                        while (track.samples.size() > 16u) track.samples.pop_front();
                    }
                } else {
                    tr->position = newPos;
                    tr->rotation = newRot;
                    tr->scale = newScale;
                    tr->dirty = true;
                    if (ni && ni->interpolateRemote) {
                        auto& track = interpTracks_[netId];
                        track.samples.clear();
                        track.samples.push_back({srvTime, newPos, newRot, newScale});
                    }
                }
            }
        }

        bool ok = true;
        if ((compMask & (1u << 1u)) != 0u) {
            uint32_t mask = 0u;
            if (!r.ReadU32(mask)) return;
            ApplyReflectedFields(world, e, "LightComponent", mask, r.cur, r.end, ok);
            if (!ok) return;
        }
        if ((compMask & (1u << 2u)) != 0u) {
            uint32_t mask = 0u;
            if (!r.ReadU32(mask)) return;
            ApplyReflectedFields(world, e, "ScriptBehaviorComponent", mask, r.cur, r.end, ok);
            if (!ok) return;
        }
        if ((compMask & (1u << 3u)) != 0u) {
            uint32_t mask = 0u;
            if (!r.ReadU32(mask)) return;
            ApplyReflectedFields(world, e, "MeshRendererComponent", mask, r.cur, r.end, ok);
            if (!ok) return;
        }
    }
}

void NetSession::ApplyRemoteInterpolation(ecs::World& world) {
    if (!hasServerClock_) return;
    const double renderTime =
        estServerTimeSec_ - static_cast<double>(std::max(0.0f, config_.remoteInterpolationDelaySec));

    for (auto& [netId, track] : interpTracks_) {
        if (netId == localPlayerNetId_ || track.samples.empty()) continue;
        const ecs::EntityId e = FindEntityByNetId(netId);
        if (!e.IsValid() || !world.IsAlive(e)) continue;
        auto* tr = world.TryGet<ecs::TransformComponent>(e);
        if (!tr) continue;

        while (track.samples.size() >= 2u && track.samples[1].serverTimeSec <= renderTime) {
            track.samples.pop_front();
        }
        if (track.samples.size() == 1u || renderTime <= track.samples.front().serverTimeSec) {
            const auto& s = track.samples.front();
            tr->position = s.pos;
            tr->rotation = s.rot;
            tr->scale = s.scale;
        } else {
            const auto& s0 = track.samples[0];
            const auto& s1 = track.samples[1];
            const double span = std::max(1e-5, s1.serverTimeSec - s0.serverTimeSec);
            const float t = static_cast<float>(std::clamp((renderTime - s0.serverTimeSec) / span, 0.0, 1.0));
            tr->position = s0.pos + (s1.pos - s0.pos) * t;
            tr->rotation = Quat::Slerp(s0.rot, s1.rot, t);
            tr->scale = s0.scale + (s1.scale - s0.scale) * t;
        }
        tr->dirty = true;
    }
}

void NetSession::UpdateBandwidthWindow(double dtSeconds) {
    bwWindowSec_ += dtSeconds;
    if (bwWindowSec_ < 0.25) return;

    uint64_t totalTx = 0u;
    uint64_t totalRx = 0u;
    if (role_ == NetRole::Host) {
        for (const auto& [pid, peer] : hostPeers_) {
            (void)pid;
            totalTx += peer.conn.Telemetry().bytesSent;
            totalRx += peer.conn.Telemetry().bytesRecv;
        }
    } else if (role_ == NetRole::Client) {
        totalTx = clientConn_.Telemetry().bytesSent;
        totalRx = clientConn_.Telemetry().bytesRecv;
    }
    const double invDt = 1.0 / bwWindowSec_;
    txBytesPerSec_ = static_cast<float>(static_cast<double>(totalTx - bwPrevTxBytes_) * invDt);
    rxBytesPerSec_ = static_cast<float>(static_cast<double>(totalRx - bwPrevRxBytes_) * invDt);
    bwPrevTxBytes_ = totalTx;
    bwPrevRxBytes_ = totalRx;
    bwWindowSec_ = 0.0;
}

NetSessionStats NetSession::GetStats() const noexcept {
    NetSessionStats st{};
    st.role = role_;
    st.connected = IsConnected();
    st.localPeerId = localPeerId_;
    st.localPlayerNetId = localPlayerNetId_;
    st.replicatedEntityCount = static_cast<uint32_t>(netIdToEntity_.size());
    st.txBytesPerSec = txBytesPerSec_;
    st.rxBytesPerSec = rxBytesPerSec_;
    st.snapshotsSent = snapshotsSent_;
    st.snapshotsReceived = snapshotsReceived_;
    st.despawnsProcessed = despawnsProcessed_;
    st.predictionReconciles = predictionReconciles_;
    st.lastPredictionErrorMeters = lastPredictionErrorMeters_;

    if (role_ == NetRole::Host) {
        st.connectedPeerCount = static_cast<uint32_t>(hostPeers_.size());
        float sumRtt = 0.0f;
        for (const auto& [pid, peer] : hostPeers_) {
            (void)pid;
            sumRtt += peer.conn.Telemetry().rttMs;
        }
        st.avgRttMs = hostPeers_.empty() ? 0.0f : (sumRtt / static_cast<float>(hostPeers_.size()));
    } else if (role_ == NetRole::Client) {
        st.connectedPeerCount = clientConnected_ ? 1u : 0u;
        st.avgRttMs = clientConn_.Telemetry().rttMs;
    }
    return st;
}

}  // namespace engine::net
