#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine::net {

// Pure C++20 network endpoint (zero OS/POSIX headers in public engine/net headers - ENG-C-01)
struct NetEndpoint {
    uint32_t ipv4HostOrder = 0x7F000001u;  // 127.0.0.1
    uint16_t port = 0u;

    bool IsValid() const noexcept { return port != 0u; }
    bool operator==(const NetEndpoint& o) const noexcept {
        return ipv4HostOrder == o.ipv4HostOrder && port == o.port;
    }
    bool operator!=(const NetEndpoint& o) const noexcept { return !(*this == o); }

    static NetEndpoint Loopback(uint16_t p) noexcept { return {0x7F000001u, p}; }
    static NetEndpoint Any(uint16_t p) noexcept { return {0u, p}; }
    static bool ParseIpv4(std::string_view ipStr, uint32_t& outHostOrder) noexcept;
    static NetEndpoint Parse(std::string_view ipStr, uint16_t port) noexcept;
    std::string ToString() const;
};

struct NetEndpointHash {
    size_t operator()(const NetEndpoint& e) const noexcept {
        return (static_cast<size_t>(e.ipv4HostOrder) << 16u) ^ static_cast<size_t>(e.port);
    }
};

class INetTransport {
public:
    virtual ~INetTransport() = default;

    virtual bool Bind(uint16_t port) = 0;
    virtual void Close() = 0;
    virtual bool IsOpen() const noexcept = 0;
    virtual NetEndpoint LocalEndpoint() const noexcept = 0;

    // Non-blocking send/recv. Returns bytes transferred (>0), 0 if nothing ready, or <0 on error.
    virtual int SendTo(const NetEndpoint& dst, const void* data, size_t size) = 0;
    virtual int RecvFrom(NetEndpoint& outSrc, void* outBuf, size_t maxSize) = 0;
};

// Zero-dependency non-blocking IPv4 POSIX UDP socket transport (OS headers isolated in udp_transport.cpp)
class PosixUdpTransport final : public INetTransport {
public:
    PosixUdpTransport() = default;
    ~PosixUdpTransport() override;

    PosixUdpTransport(const PosixUdpTransport&) = delete;
    PosixUdpTransport& operator=(const PosixUdpTransport&) = delete;

    bool Bind(uint16_t port) override;
    void Close() override;
    bool IsOpen() const noexcept override { return socketFd_ >= 0; }
    NetEndpoint LocalEndpoint() const noexcept override { return localEndpoint_; }

    int SendTo(const NetEndpoint& dst, const void* data, size_t size) override;
    int RecvFrom(NetEndpoint& outSrc, void* outBuf, size_t maxSize) override;

private:
    int socketFd_ = -1;
    NetEndpoint localEndpoint_{};
};

// Deterministic fault-injection parameters for CI & headless LAN stress testing (ENG-C-20)
struct NetFaultConfig {
    float packetLossRate = 0.0f;  // [0..1] probability of dropping a packet
    float minLatencyMs = 0.0f;    // Base one-way latency in milliseconds
    float jitterMs = 0.0f;        // Uniform random additional delay [0..jitterMs]
    float duplicateRate = 0.0f;   // [0..1] probability of duplicating a delivered packet
    uint32_t seed = 20260418u;
};

class LoopbackTransport;

// Deterministic in-memory virtual LAN switch shared by 2..8 LoopbackTransport instances
class LoopbackNetwork {
public:
    explicit LoopbackNetwork(const NetFaultConfig& cfg = {}) noexcept;

    void SetFaultConfig(const NetFaultConfig& cfg) noexcept;
    const NetFaultConfig& GetFaultConfig() const noexcept { return fault_; }

    // Advance virtual simulation clock and deliver packets whose delivery time has arrived
    void AdvanceTime(double dtSeconds);
    double NowSeconds() const noexcept { return nowSec_; }

    uint64_t TotalSentPackets() const noexcept { return totalSent_; }
    uint64_t TotalDroppedPackets() const noexcept { return totalDropped_; }
    uint64_t TotalDeliveredPackets() const noexcept { return totalDelivered_; }
    uint64_t TotalDuplicatedPackets() const noexcept { return totalDuplicated_; }

    // Internal hooks used by LoopbackTransport
    bool RegisterEndpoint(const NetEndpoint& ep, LoopbackTransport* owner);
    void UnregisterEndpoint(const NetEndpoint& ep, LoopbackTransport* owner);
    int EnqueuePacket(const NetEndpoint& src, const NetEndpoint& dst, const void* data,
                      size_t size);

private:
    struct InFlightPacket {
        NetEndpoint src{};
        NetEndpoint dst{};
        double deliverTimeSec = 0.0;
        std::vector<uint8_t> bytes;
    };

    float NextRand01() noexcept;

    NetFaultConfig fault_{};
    uint32_t rngState_ = 20260418u;
    double nowSec_ = 0.0;
    uint16_t nextEphemeralPort_ = 40000u;
    std::unordered_map<NetEndpoint, LoopbackTransport*, NetEndpointHash> endpoints_;
    std::vector<InFlightPacket> inFlight_;

    uint64_t totalSent_ = 0u;
    uint64_t totalDropped_ = 0u;
    uint64_t totalDelivered_ = 0u;
    uint64_t totalDuplicated_ = 0u;
};

class LoopbackTransport final : public INetTransport {
public:
    explicit LoopbackTransport(LoopbackNetwork& net) noexcept : net_(&net) {}
    ~LoopbackTransport() override;

    bool Bind(uint16_t port) override;
    void Close() override;
    bool IsOpen() const noexcept override { return bound_; }
    NetEndpoint LocalEndpoint() const noexcept override { return localEndpoint_; }

    int SendTo(const NetEndpoint& dst, const void* data, size_t size) override;
    int RecvFrom(NetEndpoint& outSrc, void* outBuf, size_t maxSize) override;

    // Called by LoopbackNetwork upon packet arrival
    void PushIncoming(const NetEndpoint& src, std::vector<uint8_t>&& bytes);

private:
    struct DeliveredPacket {
        NetEndpoint src{};
        std::vector<uint8_t> bytes;
    };

    LoopbackNetwork* net_ = nullptr;
    bool bound_ = false;
    NetEndpoint localEndpoint_{};
    std::vector<DeliveredPacket> inbox_;
    size_t inboxReadIdx_ = 0u;
};

}  // namespace engine::net
