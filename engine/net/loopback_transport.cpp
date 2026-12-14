#include "engine/net/transport.h"

#include <algorithm>
#include <cstring>

namespace engine::net {

LoopbackNetwork::LoopbackNetwork(const NetFaultConfig& cfg) noexcept : fault_(cfg) {
    rngState_ = (cfg.seed != 0u) ? cfg.seed : 0x9E3779B9u;
}

void LoopbackNetwork::SetFaultConfig(const NetFaultConfig& cfg) noexcept {
    fault_ = cfg;
    if (cfg.seed != 0u) {
        rngState_ = cfg.seed;
    }
}

float LoopbackNetwork::NextRand01() noexcept {
    uint32_t x = rngState_;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    rngState_ = (x != 0u) ? x : 0xA511E9B3u;
    return static_cast<float>(rngState_ & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

bool LoopbackNetwork::RegisterEndpoint(const NetEndpoint& ep, LoopbackTransport* owner) {
    if (!owner) return false;
    NetEndpoint target = ep;
    if (target.port == 0u) {
        while (endpoints_.find(NetEndpoint::Loopback(nextEphemeralPort_)) != endpoints_.end()) {
            ++nextEphemeralPort_;
            if (nextEphemeralPort_ < 1024u) nextEphemeralPort_ = 40000u;
        }
        target = NetEndpoint::Loopback(nextEphemeralPort_++);
    }
    if (endpoints_.find(target) != endpoints_.end()) return false;
    endpoints_[target] = owner;
    return true;
}

void LoopbackNetwork::UnregisterEndpoint(const NetEndpoint& ep, LoopbackTransport* owner) {
    auto it = endpoints_.find(ep);
    if (it != endpoints_.end() && it->second == owner) {
        endpoints_.erase(it);
    }
}

int LoopbackNetwork::EnqueuePacket(const NetEndpoint& src, const NetEndpoint& dst, const void* data,
                                   size_t size) {
    if (!data || size == 0u || !dst.IsValid()) return -1;
    ++totalSent_;

    const float loss = std::clamp(fault_.packetLossRate, 0.0f, 1.0f);
    if (loss > 0.0f && NextRand01() < loss) {
        ++totalDropped_;
        return static_cast<int>(size);
    }

    auto scheduleCopy = [&](double extraDelayMs) {
        const double delayMs =
            std::max(0.0, static_cast<double>(fault_.minLatencyMs) +
                              static_cast<double>(std::max(0.0f, fault_.jitterMs)) *
                                  static_cast<double>(NextRand01()) +
                              extraDelayMs);
        InFlightPacket pkt{};
        pkt.src = src;
        pkt.dst = dst;
        pkt.deliverTimeSec = nowSec_ + delayMs * 0.001;
        pkt.bytes.resize(size);
        std::memcpy(pkt.bytes.data(), data, size);
        if (delayMs <= 0.0) {
            auto it = endpoints_.find(dst);
            if (it != endpoints_.end() && it->second) {
                it->second->PushIncoming(src, std::move(pkt.bytes));
                ++totalDelivered_;
            }
        } else {
            inFlight_.push_back(std::move(pkt));
        }
    };

    scheduleCopy(0.0);

    const float dup = std::clamp(fault_.duplicateRate, 0.0f, 1.0f);
    if (dup > 0.0f && NextRand01() < dup) {
        ++totalDuplicated_;
        scheduleCopy(4.0);
    }

    return static_cast<int>(size);
}

void LoopbackNetwork::AdvanceTime(double dtSeconds) {
    if (dtSeconds > 0.0) {
        nowSec_ += dtSeconds;
    }
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < inFlight_.size(); ++i) {
        if (inFlight_[i].deliverTimeSec <= nowSec_) {
            auto it = endpoints_.find(inFlight_[i].dst);
            if (it != endpoints_.end() && it->second) {
                it->second->PushIncoming(inFlight_[i].src, std::move(inFlight_[i].bytes));
                ++totalDelivered_;
            }
        } else {
            if (writeIdx != i) {
                inFlight_[writeIdx] = std::move(inFlight_[i]);
            }
            ++writeIdx;
        }
    }
    inFlight_.resize(writeIdx);
}

LoopbackTransport::~LoopbackTransport() { Close(); }

bool LoopbackTransport::Bind(uint16_t port) {
    Close();
    if (!net_) return false;
    uint16_t assignedPort = port;
    if (assignedPort == 0u) {
        for (uint16_t p = 41000u; p < 65000u; ++p) {
            NetEndpoint cand = NetEndpoint::Loopback(p);
            if (net_->RegisterEndpoint(cand, this)) {
                localEndpoint_ = cand;
                bound_ = true;
                return true;
            }
        }
        return false;
    }
    NetEndpoint ep = NetEndpoint::Loopback(assignedPort);
    if (!net_->RegisterEndpoint(ep, this)) return false;
    localEndpoint_ = ep;
    bound_ = true;
    return true;
}

void LoopbackTransport::Close() {
    if (bound_ && net_) {
        net_->UnregisterEndpoint(localEndpoint_, this);
    }
    bound_ = false;
    localEndpoint_ = {};
    inbox_.clear();
    inboxReadIdx_ = 0u;
}

int LoopbackTransport::SendTo(const NetEndpoint& dst, const void* data, size_t size) {
    if (!bound_ || !net_) return -1;
    return net_->EnqueuePacket(localEndpoint_, dst, data, size);
}

int LoopbackTransport::RecvFrom(NetEndpoint& outSrc, void* outBuf, size_t maxSize) {
    if (!bound_ || !outBuf || maxSize == 0u) return -1;
    if (inboxReadIdx_ >= inbox_.size()) {
        if (!inbox_.empty()) {
            inbox_.clear();
            inboxReadIdx_ = 0u;
        }
        return 0;
    }
    DeliveredPacket& pkt = inbox_[inboxReadIdx_++];
    const size_t n = std::min(maxSize, pkt.bytes.size());
    std::memcpy(outBuf, pkt.bytes.data(), n);
    outSrc = pkt.src;
    if (inboxReadIdx_ >= inbox_.size()) {
        inbox_.clear();
        inboxReadIdx_ = 0u;
    }
    return static_cast<int>(n);
}

void LoopbackTransport::PushIncoming(const NetEndpoint& src, std::vector<uint8_t>&& bytes) {
    if (!bound_) return;
    inbox_.push_back({src, std::move(bytes)});
}

}  // namespace engine::net
