#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/net/transport.h"

namespace engine::net {

enum class NetChannel : uint8_t {
    Unreliable = 0u,
    Reliable = 1u,
    Control = 2u,
};

struct PacketHeader {
    static constexpr uint16_t kMagic = 0x5458u;  // "XT"
    static constexpr uint8_t kVersion = 1u;
    static constexpr size_t kWireSize = 14u;

    uint16_t magic = kMagic;
    uint8_t version = kVersion;
    NetChannel channel = NetChannel::Unreliable;
    uint16_t seq = 0u;
    uint16_t ack = 0u;
    uint32_t ackBits = 0u;
    uint16_t payloadBytes = 0u;
};

// 16-bit wrap-safe sequence comparison (RFC 1982 serial number arithmetic)
inline bool SeqGreater(uint16_t s1, uint16_t s2) noexcept {
    return ((s1 > s2) && (static_cast<uint16_t>(s1 - s2) <= 32768u)) ||
           ((s1 < s2) && (static_cast<uint16_t>(s2 - s1) > 32768u));
}

inline uint16_t SeqDistance(uint16_t newer, uint16_t older) noexcept {
    return static_cast<uint16_t>(newer - older);
}

bool EncodePacketHeader(const PacketHeader& hdr, uint8_t* outBuf, size_t maxSize) noexcept;
bool DecodePacketHeader(const uint8_t* buf, size_t size, PacketHeader& outHdr) noexcept;

struct PeerTelemetry {
    float rttMs = 40.0f;
    uint64_t packetsSent = 0u;
    uint64_t packetsRecv = 0u;
    uint64_t packetsAcked = 0u;
    uint64_t packetsRetransmitted = 0u;
    uint64_t bytesSent = 0u;
    uint64_t bytesRecv = 0u;
};

// Per-peer dual-channel reliability layer:
//   - 16-bit transport sequence + 32-bit ACK bitmask on every packet
//   - Unreliable channel for high-frequency snapshots / inputs (still tracked for ACK callbacks!)
//   - Reliable channel with independent 16-bit reliableId deduplication & RTT-adaptive retransmit
class PeerConnection {
public:
    static constexpr size_t kMaxPacketBytes = 1380u;

    PeerConnection() = default;
    explicit PeerConnection(const NetEndpoint& remote, double nowSec = 0.0) noexcept;

    void Reset(const NetEndpoint& remote, double nowSec = 0.0) noexcept;

    const NetEndpoint& Endpoint() const noexcept { return remote_; }
    const PeerTelemetry& Telemetry() const noexcept { return telemetry_; }
    double LastRecvTimeSec() const noexcept { return lastRecvTimeSec_; }
    double LastSendTimeSec() const noexcept { return lastSendTimeSec_; }
    size_t PendingReliableCount() const noexcept { return pendingReliable_.size(); }

    // Sends an unreliable packet (returns assigned transport seq, or 0 on failure)
    uint16_t SendUnreliable(INetTransport& transport, const uint8_t* payload, size_t size,
                            double nowSec);

    // Sends a reliable packet (auto-retransmitted until ACKed; returns transport seq)
    uint16_t SendReliable(INetTransport& transport, const uint8_t* payload, size_t size,
                          double nowSec, NetChannel ch = NetChannel::Reliable);

    // Processes an incoming raw UDP datagram from this peer.
    // Populates outAckedSeqs with any newly ACKed local transport sequence numbers.
    // Sets outDeliverPayload=true if the payload is fresh (non-duplicate) and should be dispatched.
    bool ProcessIncoming(const uint8_t* data, size_t size, double nowSec, PacketHeader& outHdr,
                         const uint8_t*& outPayload, size_t& outPayloadSize,
                         bool& outDeliverPayload, std::vector<uint16_t>& outAckedSeqs);

    // Retransmits overdue reliable packets (fresh transport seq, original reliableId for dedup)
    uint32_t PumpRetransmits(INetTransport& transport, double nowSec);

private:
    struct SentRecord {
        uint16_t seq = 0u;
        double sentTimeSec = 0.0;
        bool active = false;
    };

    struct PendingReliable {
        uint16_t reliableId = 0u;
        NetChannel channel = NetChannel::Reliable;
        std::vector<uint16_t> seqList;
        std::vector<uint8_t> payload;
        double firstSentSec = 0.0;
        double nextRetrySec = 0.0;
        uint32_t retries = 0u;
    };

    uint16_t SendWirePacket(INetTransport& transport, NetChannel ch, const uint8_t* payload,
                            size_t size, double nowSec);
    void TrackSentSeq(uint16_t seq, double nowSec);
    bool AcceptReliableId(uint16_t relId) noexcept;

    NetEndpoint remote_{};
    uint16_t localSeq_ = 1u;
    bool hasRemoteSeq_ = false;
    uint16_t remoteSeq_ = 0u;
    uint32_t remoteAckBits_ = 0u;

    uint16_t nextReliableId_ = 1u;
    bool hasRemoteRelId_ = false;
    uint16_t remoteRelId_ = 0u;
    uint64_t remoteRelBits_ = 0ull;  // 64-entry dedup window for reliable IDs

    double lastRecvTimeSec_ = 0.0;
    double lastSendTimeSec_ = 0.0;
    PeerTelemetry telemetry_{};

    static constexpr size_t kSentRingSize = 128u;
    SentRecord sentRing_[kSentRingSize]{};
    std::vector<PendingReliable> pendingReliable_;
    std::vector<uint8_t> wireScratch_;
};

}  // namespace engine::net
