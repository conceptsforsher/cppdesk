// SPDX-License-Identifier: AGPL-3.0-only
// transport_ext.hpp — Kx v1 split-key transcript derivation (tcp.rs),
// HTTP/HTTPS CONNECT & SOCKS5 TCP/UDP proxy tunneling (proxy.rs), and
// high-level socket_client transport constructors (socket_client.rs).
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/proxy.hpp>
#include <hbb_common/tcp.hpp>
#include <hbb_common/udp.hpp>
#include <hbb_common/websocket.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hbb_common {

// --- Kx v1 Split-Key Transcript Derivation (libs/hbb_common/src/tcp.rs) ------

inline constexpr uint32_t kKxVersionLatest = 1;
inline constexpr char kKxParamsDomain[] = "rdkx-params";

inline uint32_t kx_version_for(uint32_t advertised) {
    return advertised < kKxVersionLatest ? advertised : kKxVersionLatest;
}

struct KxTranscript {
    std::vector<uint8_t> initiator_pk;  // 32 bytes
    std::vector<uint8_t> responder_pk;  // 32 bytes
    uint32_t advertised = 0;
    uint32_t picked = 0;
};

// Wire-compatible stream cipher state (v0 single-key or v1 split directional subkeys).
struct StreamEncrypt {
    std::array<uint8_t, 32> send_key{};
    uint64_t send_seq = 0;
    uint64_t recv_seq = 0;
    std::optional<std::array<uint8_t, 32>> recv_key;

    static StreamEncrypt from_key(const std::vector<uint8_t>& key);
    static StreamEncrypt new_split(const std::vector<uint8_t>& key, bool is_initiator,
                                   const KxTranscript& t);

    // NaCl crypto_box_open with zero nonce (parity with Encrypt::decode in tcp.rs).
    static std::vector<uint8_t> decode_box_key(const std::vector<uint8_t>& symmetric_data,
                                               const std::vector<uint8_t>& their_pk_b,
                                               const std::vector<uint8_t>& our_sk_b);

    // Pre-increments send_seq (1, 2, ...) and seals with secretbox.
    std::vector<uint8_t> enc(const uint8_t* data, size_t len);
    std::vector<uint8_t> enc(const std::vector<uint8_t>& data) {
        return enc(data.data(), data.size());
    }

    // Skips payloads <= 1 byte (upstream parity); otherwise pre-increments
    // recv_seq and opens with recv_key (v1) or send_key (v0).
    void dec(std::vector<uint8_t>& bytes);
};

// --- Proxy Tunneling (HTTP/HTTPS CONNECT & SOCKS5 TCP/UDP) -------------------

// Establishes a framed TCP connection through a SOCKS5 or HTTP/HTTPS CONNECT proxy.
TcpFramedStream connect_via_proxy(const Socks5Server& proxy_conf, const std::string& target_host,
                                  uint16_t target_port, uint64_t timeout_ms);

// Performs RFC 1928 SOCKS5 TCP CONNECT handshake over an already-connected proxy fd.
void socks5_tcp_connect_handshake(int fd, const std::string& target_host, uint16_t target_port,
                                  const std::optional<Auth>& auth, uint64_t timeout_ms);

// Performs HTTP CONNECT tunnel handshake over an already-connected proxy fd.
void http_connect_tunnel_handshake(int fd, const std::string& target_host, uint16_t target_port,
                                   const std::optional<Auth>& auth, uint64_t timeout_ms);

// SOCKS5 UDP relay framing (RFC 1928 Section 7).
std::vector<uint8_t> socks5_encode_udp_header(const ResolvedAddr& dst, const uint8_t* payload,
                                              size_t len);
std::optional<std::pair<ResolvedAddr, std::vector<uint8_t>>> socks5_decode_udp_packet(
    const uint8_t* data, size_t len);

// --- High-Level Socket Client Helpers (socket_client.rs) ---------------------

// Connects TCP directly or through configured proxy (if any).
TcpFramedStream connect_tcp_target(const std::string& target_host_port, uint64_t timeout_ms,
                                   const std::optional<Socks5Server>& proxy_override = std::nullopt);

// Connects TCP with optional explicit local bind address (used for NAT hole punching).
TcpFramedStream connect_tcp_with_local(const std::string& target_host_port,
                                       const std::optional<ResolvedAddr>& local_addr,
                                       uint64_t timeout_ms);

// Connects WebSocket (ws:// or wss://) using system/configured proxy and TLS policy.
WsFramedStream connect_ws_target(const std::string& endpoint, uint64_t timeout_ms,
                                 bool danger_accept_invalid_certs = false,
                                 const std::optional<Socks5Server>& proxy_override = std::nullopt);

}  // namespace hbb_common
