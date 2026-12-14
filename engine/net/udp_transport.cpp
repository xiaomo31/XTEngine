#include "engine/net/transport.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace engine::net {

bool NetEndpoint::ParseIpv4(std::string_view ipStr, uint32_t& outHostOrder) noexcept {
    uint32_t octets[4]{};
    int part = 0;
    uint32_t val = 0u;
    bool hasDigit = false;
    for (size_t i = 0; i <= ipStr.size(); ++i) {
        const char c = (i < ipStr.size()) ? ipStr[i] : '.';
        if (c >= '0' && c <= '9') {
            val = val * 10u + static_cast<uint32_t>(c - '0');
            if (val > 255u) return false;
            hasDigit = true;
        } else if (c == '.') {
            if (!hasDigit || part >= 4) return false;
            octets[part++] = val;
            val = 0u;
            hasDigit = false;
        } else {
            return false;
        }
    }
    if (part != 4) return false;
    outHostOrder = (octets[0] << 24u) | (octets[1] << 16u) | (octets[2] << 8u) | octets[3];
    return true;
}

NetEndpoint NetEndpoint::Parse(std::string_view ipStr, uint16_t port) noexcept {
    uint32_t ip = 0x7F000001u;
    if (!ParseIpv4(ipStr, ip)) {
        ip = 0x7F000001u;
    }
    return {ip, port};
}

std::string NetEndpoint::ToString() const {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u:%u", (ipv4HostOrder >> 24u) & 0xFFu,
                  (ipv4HostOrder >> 16u) & 0xFFu, (ipv4HostOrder >> 8u) & 0xFFu,
                  ipv4HostOrder & 0xFFu, static_cast<unsigned>(port));
    return buf;
}

PosixUdpTransport::~PosixUdpTransport() { Close(); }

bool PosixUdpTransport::Bind(uint16_t port) {
    Close();
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;

    const int reuse = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        ::close(fd);
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return false;
    }

    sockaddr_in boundAddr{};
    socklen_t addrLen = sizeof(boundAddr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&boundAddr), &addrLen) == 0) {
        localEndpoint_.ipv4HostOrder = ntohl(boundAddr.sin_addr.s_addr);
        if (localEndpoint_.ipv4HostOrder == 0u) {
            localEndpoint_.ipv4HostOrder = 0x7F000001u;
        }
        localEndpoint_.port = ntohs(boundAddr.sin_port);
    } else {
        localEndpoint_ = NetEndpoint::Loopback(port);
    }

    socketFd_ = fd;
    return true;
}

void PosixUdpTransport::Close() {
    if (socketFd_ >= 0) {
        ::close(socketFd_);
        socketFd_ = -1;
    }
    localEndpoint_ = {};
}

int PosixUdpTransport::SendTo(const NetEndpoint& dst, const void* data, size_t size) {
    if (socketFd_ < 0 || !data || size == 0u || !dst.IsValid()) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(dst.ipv4HostOrder);
    addr.sin_port = htons(dst.port);
    const ssize_t sent = ::sendto(socketFd_, data, size, 0,
                                  reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    if (sent < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
    return static_cast<int>(sent);
}

int PosixUdpTransport::RecvFrom(NetEndpoint& outSrc, void* outBuf, size_t maxSize) {
    if (socketFd_ < 0 || !outBuf || maxSize == 0u) return -1;
    sockaddr_in from{};
    socklen_t fromLen = sizeof(from);
    const ssize_t recvd = ::recvfrom(socketFd_, outBuf, maxSize, 0,
                                     reinterpret_cast<sockaddr*>(&from), &fromLen);
    if (recvd < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
    outSrc.ipv4HostOrder = ntohl(from.sin_addr.s_addr);
    outSrc.port = ntohs(from.sin_port);
    return static_cast<int>(recvd);
}

}  // namespace engine::net
