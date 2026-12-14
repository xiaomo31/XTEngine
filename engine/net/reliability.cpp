#include "engine/net/reliability.h"

#include <algorithm>
#include <cstring>

namespace engine::net {

namespace {

inline void PutU16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

inline void PutU32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

inline uint16_t GetU16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u);
}

inline uint32_t GetU32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

}  // namespace

bool EncodePacketHeader(const PacketHeader& hdr, uint8_t* outBuf, size_t maxSize) noexcept {
    if (!outBuf || maxSize < PacketHeader::kWireSize) return false;
    PutU16(outBuf + 0, hdr.magic);
    outBuf[2] = hdr.version;
    outBuf[3] = static_cast<uint8_t>(hdr.channel);
    PutU16(outBuf + 4, hdr.seq);
    PutU16(outBuf + 6, hdr.ack);
    PutU32(outBuf + 8, hdr.ackBits);
    PutU16(outBuf + 12, hdr.payloadBytes);
    return true;
}

bool DecodePacketHeader(const uint8_t* buf, size_t size, PacketHeader& outHdr) noexcept {
    if (!buf || size < PacketHeader::kWireSize) return false;
    outHdr.magic = GetU16(buf + 0);
    outHdr.version = buf[2];
    if (outHdr.magic != PacketHeader::kMagic || outHdr.version != PacketHeader::kVersion) {
        return false;
    }
    const uint8_t ch = buf[3];
    if (ch > static_cast<uint8_t>(NetChannel::Control)) return false;
    outHdr.channel = static_cast<NetChannel>(ch);
    outHdr.seq = GetU16(buf + 4);
    outHdr.ack = GetU16(buf + 6);
    outHdr.ackBits = GetU32(buf + 8);
    outHdr.payloadBytes = GetU16(buf + 12);
    if (PacketHeader::kWireSize + static_cast<size_t>(outHdr.payloadBytes) > size) {
        return false;
    }
    return true;
}

PeerConnection::PeerConnection(const NetEndpoint& remote, double nowSec) noexcept {
    Reset(remote, nowSec);
}

void PeerConnection::Reset(const NetEndpoint& remote, double nowSec) noexcept {
    remote_ = remote;
    localSeq_ = 1u;
    hasRemoteSeq_ = false;
    remoteSeq_ = 0u;
    remoteAckBits_ = 0u;
    nextReliableId_ = 1u;
    hasRemoteRelId_ = false;
    remoteRelId_ = 0u;
    remoteRelBits_ = 0ull;
    lastRecvTimeSec_ = nowSec;
    lastSendTimeSec_ = nowSec;
    telemetry_ = {};
    for (auto& s : sentRing_) s = {};
    pendingReliable_.clear();
}

void PeerConnection::TrackSentSeq(uint16_t seq, double nowSec) {
    SentRecord& rec = sentRing_[seq % kSentRingSize];
    rec.seq = seq;
    rec.sentTimeSec = nowSec;
    rec.active = true;
}

uint16_t PeerConnection::SendWirePacket(INetTransport& transport, NetChannel ch,
                                        const uint8_t* payload, size_t size, double nowSec) {
    if (PacketHeader::kWireSize + size > kMaxPacketBytes) return 0u;

    const uint16_t seq = localSeq_++;
    if (localSeq_ == 0u) localSeq_ = 1u;  // reserve 0 as invalid sentinel

    PacketHeader hdr{};
    hdr.channel = ch;
    hdr.seq = seq;
    hdr.ack = hasRemoteSeq_ ? remoteSeq_ : 0u;
    hdr.ackBits = hasRemoteSeq_ ? remoteAckBits_ : 0u;
    hdr.payloadBytes = static_cast<uint16_t>(size);

    wireScratch_.resize(PacketHeader::kWireSize + size);
    EncodePacketHeader(hdr, wireScratch_.data(), wireScratch_.size());
    if (size > 0u && payload) {
        std::memcpy(wireScratch_.data() + PacketHeader::kWireSize, payload, size);
    }

    const int sent = transport.SendTo(remote_, wireScratch_.data(), wireScratch_.size());
    if (sent <= 0) return 0u;

    TrackSentSeq(seq, nowSec);
    lastSendTimeSec_ = nowSec;
    ++telemetry_.packetsSent;
    telemetry_.bytesSent += static_cast<uint64_t>(sent);
    return seq;
}

uint16_t PeerConnection::SendUnreliable(INetTransport& transport, const uint8_t* payload,
                                        size_t size, double nowSec) {
    return SendWirePacket(transport, NetChannel::Unreliable, payload, size, nowSec);
}

uint16_t PeerConnection::SendReliable(INetTransport& transport, const uint8_t* payload, size_t size,
                                      double nowSec, NetChannel ch) {
    if (size + 2u + PacketHeader::kWireSize > kMaxPacketBytes) return 0u;

    const uint16_t relId = nextReliableId_++;
    if (nextReliableId_ == 0u) nextReliableId_ = 1u;

    PendingReliable pr{};
    pr.reliableId = relId;
    pr.channel = (ch == NetChannel::Unreliable) ? NetChannel::Reliable : ch;
    pr.payload.resize(2u + size);
    PutU16(pr.payload.data(), relId);
    if (size > 0u && payload) {
        std::memcpy(pr.payload.data() + 2u, payload, size);
    }
    pr.firstSentSec = nowSec;
    const double rto = std::clamp(static_cast<double>(telemetry_.rttMs) * 0.0018, 0.06, 0.35);
    pr.nextRetrySec = nowSec + rto;
    pr.retries = 0u;

    const uint16_t seq =
        SendWirePacket(transport, pr.channel, pr.payload.data(), pr.payload.size(), nowSec);
    if (seq == 0u) return 0u;

    pr.seqList.push_back(seq);
    pendingReliable_.push_back(std::move(pr));
    return seq;
}

bool PeerConnection::AcceptReliableId(uint16_t relId) noexcept {
    if (!hasRemoteRelId_) {
        hasRemoteRelId_ = true;
        remoteRelId_ = relId;
        remoteRelBits_ = 0ull;
        return true;
    }
    if (relId == remoteRelId_) return false;
    if (SeqGreater(relId, remoteRelId_)) {
        const uint16_t diff = SeqDistance(relId, remoteRelId_);
        if (diff < 64u) {
            remoteRelBits_ = (remoteRelBits_ << diff) | (1ull << (diff - 1u));
        } else {
            remoteRelBits_ = 0ull;
        }
        remoteRelId_ = relId;
        return true;
    }
    const uint16_t diff = SeqDistance(remoteRelId_, relId);
    if (diff == 0u || diff > 64u) return false;
    const uint64_t mask = 1ull << (diff - 1u);
    if ((remoteRelBits_ & mask) != 0ull) return false;
    remoteRelBits_ |= mask;
    return true;
}

bool PeerConnection::ProcessIncoming(const uint8_t* data, size_t size, double nowSec,
                                     PacketHeader& outHdr, const uint8_t*& outPayload,
                                     size_t& outPayloadSize, bool& outDeliverPayload,
                                     std::vector<uint16_t>& outAckedSeqs) {
    outPayload = nullptr;
    outPayloadSize = 0u;
    outDeliverPayload = false;
    outAckedSeqs.clear();

    if (!DecodePacketHeader(data, size, outHdr)) return false;

    lastRecvTimeSec_ = nowSec;
    ++telemetry_.packetsRecv;
    telemetry_.bytesRecv += static_cast<uint64_t>(size);

    // 1. Update receive sequence & 32-bit ACK bitmask
    bool transportDup = false;
    if (!hasRemoteSeq_) {
        hasRemoteSeq_ = true;
        remoteSeq_ = outHdr.seq;
        remoteAckBits_ = 0u;
    } else if (outHdr.seq == remoteSeq_) {
        transportDup = true;
    } else if (SeqGreater(outHdr.seq, remoteSeq_)) {
        const uint16_t diff = SeqDistance(outHdr.seq, remoteSeq_);
        if (diff < 32u) {
            remoteAckBits_ = (remoteAckBits_ << diff) | (1u << (diff - 1u));
        } else {
            remoteAckBits_ = 0u;
        }
        remoteSeq_ = outHdr.seq;
    } else {
        const uint16_t diff = SeqDistance(remoteSeq_, outHdr.seq);
        if (diff >= 1u && diff <= 32u) {
            const uint32_t mask = 1u << (diff - 1u);
            if ((remoteAckBits_ & mask) != 0u) {
                transportDup = true;
            } else {
                remoteAckBits_ |= mask;
            }
        } else {
            transportDup = true;
        }
    }

    // 2. Process ACKs carried in remote's (ack, ackBits)
    auto markSeqAcked = [&](uint16_t ackedSeq) {
        if (ackedSeq == 0u) return;
        SentRecord& rec = sentRing_[ackedSeq % kSentRingSize];
        if (rec.active && rec.seq == ackedSeq) {
            rec.active = false;
            const float sampleMs =
                static_cast<float>(std::clamp((nowSec - rec.sentTimeSec) * 1000.0, 0.5, 2000.0));
            telemetry_.rttMs = telemetry_.rttMs * 0.875f + sampleMs * 0.125f;
            ++telemetry_.packetsAcked;
            outAckedSeqs.push_back(ackedSeq);
        }
    };

    if (outHdr.ack != 0u) {
        markSeqAcked(outHdr.ack);
        for (uint32_t bit = 0u; bit < 32u; ++bit) {
            if ((outHdr.ackBits & (1u << bit)) != 0u) {
                const uint16_t older = static_cast<uint16_t>(outHdr.ack - 1u - bit);
                markSeqAcked(older);
            }
        }
    }

    // 3. Retire any pending reliable packets whose sent seq was ACKed
    if (!outAckedSeqs.empty() && !pendingReliable_.empty()) {
        pendingReliable_.erase(
            std::remove_if(pendingReliable_.begin(), pendingReliable_.end(),
                           [&](const PendingReliable& pr) {
                               for (uint16_t s : pr.seqList) {
                                   for (uint16_t a : outAckedSeqs) {
                                       if (s == a) return true;
                                   }
                               }
                               return false;
                           }),
            pendingReliable_.end());
    }

    // 4. Deduplicate & unwrap payload
    const uint8_t* rawPayload = data + PacketHeader::kWireSize;
    const size_t rawSize = outHdr.payloadBytes;
    if (outHdr.channel == NetChannel::Reliable || outHdr.channel == NetChannel::Control) {
        if (rawSize < 2u) return false;
        const uint16_t relId = GetU16(rawPayload);
        outPayload = rawPayload + 2u;
        outPayloadSize = rawSize - 2u;
        outDeliverPayload = AcceptReliableId(relId);
    } else {
        outPayload = rawPayload;
        outPayloadSize = rawSize;
        outDeliverPayload = !transportDup;
    }

    return true;
}

uint32_t PeerConnection::PumpRetransmits(INetTransport& transport, double nowSec) {
    uint32_t resent = 0u;
    for (auto& pr : pendingReliable_) {
        if (nowSec < pr.nextRetrySec) continue;
        const uint16_t newSeq =
            SendWirePacket(transport, pr.channel, pr.payload.data(), pr.payload.size(), nowSec);
        if (newSeq != 0u) {
            pr.seqList.push_back(newSeq);
            if (pr.seqList.size() > 16u) {
                pr.seqList.erase(pr.seqList.begin());
            }
            ++pr.retries;
            const double backoff = std::min(0.50, 0.065 * static_cast<double>(1u << std::min(pr.retries, 3u)));
            const double rto = std::max(backoff, static_cast<double>(telemetry_.rttMs) * 0.0018);
            pr.nextRetrySec = nowSec + rto;
            ++telemetry_.packetsRetransmitted;
            ++resent;
        }
    }
    return resent;
}

}  // namespace engine::net
