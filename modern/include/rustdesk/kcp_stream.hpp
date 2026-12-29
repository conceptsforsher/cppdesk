// SPDX-License-Identifier: AGPL-3.0-only
// kcp_stream.hpp — translation of modern src/kcp_stream.rs (commit 8cf2266).
//
// Full reliable ARQ KCP stream over a connected UDP socket with:
// - Standard 24-byte KCP segment header (conv/cmd/frg/wnd/ts/sn/una/len)
// - Connect/accept handshake, turbo and congestion-controlled (nc=0) profiles
// - Background UDP I/O pump with silent-peer tracking (peer_silent_for)
// - BytesCodec framing and close-tail-drain delivery guarantees.
#pragma once

#include <hbb_common/bytes_codec.hpp>
#include <hbb_common/lib.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace rustdesk {

struct KcpConfig {
    uint32_t conv = 1;
    uint32_t mtu = 1400;
    uint32_t snd_wnd = 256;
    uint32_t rcv_wnd = 256;
    bool nodelay = true;
    uint32_t interval_ms = 10;
    uint32_t fast_resend = 2;
    bool no_congestion_control = true;  // turbo profile (nc=1); false enables CC (nc=0)
};

class KcpStream {
public:
    ~KcpStream();
    KcpStream(const KcpStream&) = delete;
    KcpStream& operator=(const KcpStream&) = delete;
    KcpStream(KcpStream&&) noexcept;
    KcpStream& operator=(KcpStream&&) noexcept;

    // Establishes a KCP stream over an already-connected UDP fd (takes ownership of fd).
    static KcpStream connect(int connected_udp_fd,
                             std::chrono::milliseconds timeout,
                             KcpConfig cfg = {});
    static KcpStream accept(int connected_udp_fd,
                            std::chrono::milliseconds timeout,
                            const std::optional<std::vector<uint8_t>>& init_packet = std::nullopt,
                            KcpConfig cfg = {});

    // Framed BytesCodec send/recv matching hbb_common::Stream semantics.
    bool send_bytes(const std::vector<uint8_t>& payload);
    std::optional<std::vector<uint8_t>> next_timeout(uint64_t timeout_ms);
    bool peer_closed() const;

    // Duration since the last valid KCP packet arrived from the peer (nullopt if closed).
    std::optional<std::chrono::milliseconds> peer_silent_for() const;

    // Graceful close: drains all queued outbound data & FIN before stopping I/O pump.
    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit KcpStream(std::unique_ptr<Impl> impl);
};

}  // namespace rustdesk
