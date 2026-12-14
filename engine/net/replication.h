#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"
#include "engine/net/reliability.h"
#include "engine/net/transport.h"

namespace engine::net {

enum class NetRole : uint8_t {
    Offline = 0u,
    Host = 1u,
    Client = 2u,
};

struct PlayerInputCmd {
    uint32_t inputSeq = 0u;
    float moveForward = 0.0f;  // [-1..1]
    float moveRight = 0.0f;    // [-1..1]
    float yawRad = 0.0f;
    float dt = 1.0f / 60.0f;
    uint8_t flags = 0u;        // bit0=sprint, bit1=jump, bit2=interact
};

// Shared deterministic movement step executed identically by Client (prediction/replay) and Host (authority)
void ApplyPlayerInputStep(Vec3& inOutPos, Quat& inOutRot, const PlayerInputCmd& cmd) noexcept;

struct NetSessionConfig {
    uint32_t maxClients = 4u;                  // 2..4 LAN players (Host + up to 4 clients)
    float snapshotRateHz = 20.0f;              // Authoritative delta snapshot broadcast frequency
    float heartbeatIntervalSec = 0.40f;        // Keepalive interval
    float peerTimeoutSec = 3.0f;               // Abrupt disconnect detection timeout
    float remoteInterpolationDelaySec = 0.10f; // 100ms remote interpolation buffer (Q-20)
    float predictionSnapThreshold = 2.5f;      // Hard snap threshold (meters) if error exceeds this
    float predictionSmoothRate = 0.35f;        // Exponential error convergence factor per snapshot
    bool enableFastLzCompression = true;       // Optional FastLz compression on large delta packets
    std::string localPlayerName = "Sailor";
};

struct NetSessionStats {
    NetRole role = NetRole::Offline;
    bool connected = false;
    uint32_t localPeerId = 0u;
    uint32_t localPlayerNetId = 0u;
    uint32_t connectedPeerCount = 0u;
    uint32_t replicatedEntityCount = 0u;
    float avgRttMs = 0.0f;
    float txBytesPerSec = 0.0f;
    float rxBytesPerSec = 0.0f;
    uint64_t snapshotsSent = 0u;
    uint64_t snapshotsReceived = 0u;
    uint64_t despawnsProcessed = 0u;
    uint64_t predictionReconciles = 0u;
    float lastPredictionErrorMeters = 0.0f;
};

// Zero-dependency Authoritative Host / Client LAN ECS Replication Manager (E18 / ENG-C-20):
//   - Reflection-driven bitmask delta compression via ReflectionRegistry
//   - Reliable Spawn/Despawn & Heartbeat/Timeout zero-ghost entity lifecycle
//   - Client-side input prediction + authoritative reconciliation
//   - 100ms smooth interpolation buffer for non-owning remote entities
class NetSession {
public:
    NetSession() = default;
    ~NetSession();

    NetSession(const NetSession&) = delete;
    NetSession& operator=(const NetSession&) = delete;

    // Start as Authoritative Host using an owned transport (PosixUdpTransport or LoopbackTransport)
    bool StartHost(std::unique_ptr<INetTransport> transport, uint16_t listenPort,
                   const NetSessionConfig& cfg = {});
    // Start as Client connecting to hostEndpoint
    bool StartClient(std::unique_ptr<INetTransport> transport, const NetEndpoint& hostEndpoint,
                     uint16_t localPort = 0u, const NetSessionConfig& cfg = {});
    // Gracefully disconnect (sends MsgDisconnect if Client) and clean up session state
    void Stop(ecs::World* world = nullptr);

    // Registers an existing World entity for network replication on Host (assigns stable netId)
    uint32_t RegisterReplicatedEntity(ecs::World& world, ecs::EntityId e, uint32_t ownerPeerId = 0u,
                                      std::string_view archetypeTag = "prop");

    // Client submits local movement input (predicts immediately & transmits with 2-frame redundancy)
    void SubmitLocalInput(ecs::World& world, const PlayerInputCmd& cmd);

    // Advances networking, pumps UDP packets, broadcasts Host delta snapshots, interpolates remote peers
    void Update(ecs::World& world, double dtSeconds);

    NetRole GetRole() const noexcept { return role_; }
    bool IsActive() const noexcept { return role_ != NetRole::Offline; }
    bool IsConnected() const noexcept {
        return role_ == NetRole::Host || (role_ == NetRole::Client && clientConnected_);
    }
    uint32_t GetLocalPeerId() const noexcept { return localPeerId_; }
    uint32_t GetLocalPlayerNetId() const noexcept { return localPlayerNetId_; }
    ecs::EntityId FindEntityByNetId(uint32_t netId) const noexcept;
    NetEndpoint GetLocalEndpoint() const noexcept {
        return transport_ ? transport_->LocalEndpoint() : NetEndpoint{};
    }
    NetSessionStats GetStats() const noexcept;

    // Optional callback invoked when Host spawns a new remote client avatar (for custom visuals)
    using AvatarSpawnCallback =
        std::function<void(ecs::World&, ecs::EntityId, uint32_t peerId, std::string_view name)>;
    void SetAvatarSpawnCallback(AvatarSpawnCallback cb) { onAvatarSpawn_ = std::move(cb); }

private:
    struct EntityBaseline {
        bool valid = false;
        Vec3 pos{0.0f, 0.0f, 0.0f};
        Quat rot{0.0f, 0.0f, 0.0f, 1.0f};
        Vec3 scale{1.0f, 1.0f, 1.0f};
        // Serialized reflected field blobs for delta comparison (indexed by component bit 1..3)
        std::vector<std::vector<uint8_t>> lightFields;
        std::vector<std::vector<uint8_t>> scriptFields;
        std::vector<std::vector<uint8_t>> meshFields;
    };

    struct PendingSnapshotCommit {
        uint16_t transportSeq = 0u;
        std::unordered_map<uint32_t, EntityBaseline> sentStates;
    };

    struct HostPeer {
        uint32_t peerId = 0u;
        std::string playerName;
        ecs::EntityId avatarEntity = ecs::kInvalidEntity;
        uint32_t avatarNetId = 0u;
        uint32_t lastProcessedInputSeq = 0u;
        PeerConnection conn;
        std::unordered_map<uint32_t, EntityBaseline> confirmedBaselines;
        std::deque<PendingSnapshotCommit> inFlightSnapshots;
    };

    struct InterpSample {
        double serverTimeSec = 0.0;
        Vec3 pos{0.0f, 0.0f, 0.0f};
        Quat rot{0.0f, 0.0f, 0.0f, 1.0f};
        Vec3 scale{1.0f, 1.0f, 1.0f};
    };

    struct RemoteInterpTrack {
        std::deque<InterpSample> samples;
    };

    // Host helpers
    void UpdateHost(ecs::World& world, double dtSeconds);
    void HandleHostMessage(ecs::World& world, const NetEndpoint& src, const uint8_t* raw,
                           size_t size);
    void BroadcastHostSnapshots(ecs::World& world);
    void SendSnapshotToPeer(ecs::World& world, HostPeer& peer);
    void BroadcastDespawn(uint32_t netId);
    void RemoveHostPeer(ecs::World& world, uint32_t peerId);

    // Client helpers
    void UpdateClient(ecs::World& world, double dtSeconds);
    void HandleClientMessage(ecs::World& world, const uint8_t* raw, size_t size);
    void ApplyWorldSnapshot(ecs::World& world, const uint8_t* data, size_t size);
    void ApplyRemoteInterpolation(ecs::World& world);

    // Reflection field capture / delta encode / decode
    static EntityBaseline CaptureBaseline(const ecs::World& world, ecs::EntityId e);
    static void CaptureReflectedFields(const ecs::World& world, ecs::EntityId e,
                                       std::string_view compName,
                                       std::vector<std::vector<uint8_t>>& outFields);
    static uint32_t ComputeDirtyFieldMask(const std::vector<std::vector<uint8_t>>& prev,
                                          const std::vector<std::vector<uint8_t>>& curr);
    static void ApplyReflectedFields(ecs::World& world, ecs::EntityId e, std::string_view compName,
                                     uint32_t dirtyMask, const uint8_t*& cursor,
                                     const uint8_t* end, bool& ok);
    ecs::EntityId SpawnRemoteEntity(ecs::World& world, uint32_t netId, uint32_t ownerPeerId,
                                    uint32_t rateHz, bool interpRemote, std::string_view name,
                                    std::string_view archetypeTag);
    void UpdateBandwidthWindow(double dtSeconds);

    NetRole role_ = NetRole::Offline;
    NetSessionConfig config_{};
    std::unique_ptr<INetTransport> transport_;
    double nowSec_ = 0.0;
    double snapshotAccumSec_ = 0.0;
    double heartbeatAccumSec_ = 0.0;

    // Host state
    uint32_t nextPeerId_ = 1u;
    uint32_t nextNetId_ = 1u;
    uint32_t hostSnapshotSeq_ = 1u;
    std::unordered_map<uint32_t, HostPeer> hostPeers_;
    std::unordered_map<NetEndpoint, uint32_t, NetEndpointHash> endpointToPeerId_;
    std::unordered_map<uint32_t, ecs::EntityId> netIdToEntity_;
    std::vector<uint32_t> trackedHostNetIds_;

    // Client state
    NetEndpoint hostEndpoint_{};
    PeerConnection clientConn_{};
    bool clientConnected_ = false;
    bool joinSent_ = false;
    double lastJoinRetrySec_ = -10.0;
    uint32_t localPeerId_ = 0u;
    uint32_t localPlayerNetId_ = 0u;
    uint32_t lastClientSnapshotSeq_ = 0u;
    bool hasServerClock_ = false;
    double estServerTimeSec_ = 0.0;
    uint32_t nextInputSeq_ = 1u;
    std::deque<PlayerInputCmd> pendingInputs_;
    std::deque<PlayerInputCmd> recentSentInputs_;
    std::unordered_map<uint32_t, RemoteInterpTrack> interpTracks_;

    // Telemetry & bandwidth window
    double bwWindowSec_ = 0.0;
    uint64_t bwPrevTxBytes_ = 0u;
    uint64_t bwPrevRxBytes_ = 0u;
    float txBytesPerSec_ = 0.0f;
    float rxBytesPerSec_ = 0.0f;
    uint64_t snapshotsSent_ = 0u;
    uint64_t snapshotsReceived_ = 0u;
    uint64_t despawnsProcessed_ = 0u;
    uint64_t predictionReconciles_ = 0u;
    float lastPredictionErrorMeters_ = 0.0f;

    AvatarSpawnCallback onAvatarSpawn_;
    std::vector<uint8_t> recvScratch_;
    std::vector<uint16_t> ackScratch_;
};

}  // namespace engine::net
