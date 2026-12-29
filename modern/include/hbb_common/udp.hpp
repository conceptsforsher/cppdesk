// SPDX-License-Identifier: AGPL-3.0-only
// udp.hpp — translation of modern libs/hbb_common/src/udp.rs (direct mode).
//
// Ported: nonblocking-safe bind with SO_REUSEADDR/SO_REUSEPORT, receive buffer,
// IPv6 dual-stack, raw datagram send/recv and local_addr.
// Deferred: SOCKS5 UDP framing (`FramedSocket::ProxySocks`), which depends on
// the proxy milestone; direct mode keeps the same socket semantics.
#pragma once

#include <hbb_common/lib.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hbb_common {

class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& other) noexcept;
    UdpSocket& operator=(UdpSocket&& other) noexcept;

    static UdpSocket bind(const SocketAddr& addr, bool reuse = false, size_t buf_size = 0);
    static UdpSocket bind_host(const std::string& host_port, bool reuse = false,
                               size_t buf_size = 0);

    // Throws std::system_error on failure (Rust returns io::Error).
    void send_to(const uint8_t* data, size_t len, const SocketAddr& addr) const;
    void send_to(const std::vector<uint8_t>& data, const SocketAddr& addr) const {
        send_to(data.data(), data.size(), addr);
    }

    // Waits up to timeout_ms (<0 = forever); nullopt on timeout.
    std::optional<std::vector<uint8_t>> recv_from(SocketAddr& from, int timeout_ms = -1) const;

    std::optional<SocketAddr> local_addr() const;
    int fd() const { return fd_; }

private:
    explicit UdpSocket(int fd) : fd_(fd) {}
    int fd_ = -1;
};

}  // namespace hbb_common
