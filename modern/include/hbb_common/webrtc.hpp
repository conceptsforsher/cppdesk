// SPDX-License-Identifier: AGPL-3.0-only
// webrtc.hpp — C++20 translation of modern libs/hbb_common/src/webrtc.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Implements real RFC 5389 STUN Binding probe/codec, ICE candidate & SDP
// signaling codec, OpenSSL DTLS 1.2 over UDP with RFC 7983 STUN/DTLS
// demultiplexing, SHA-256 certificate fingerprint identity binding, ordered
// reliable DataChannel framing (ARQ + 60 KiB fragmentation), RxProbe live byte
// progress tracking, and global session cache with HandoffState lifecycle.
#pragma once

#include <hbb_common/bytes_codec.hpp>
#include <hbb_common/config.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/mpsc.hpp>
#include <hbb_common/rx_probe.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hbb_common {

// Fragmentation & ceiling constants matching upstream libs/hbb_common/src/webrtc.rs.
inline constexpr size_t kWebRtcMaxFragmentPayload = 60'000;
inline constexpr size_t kWebRtcRecvBufSize = 64 * 1024;
inline constexpr uint8_t kWebRtcFragMore = 1;
inline constexpr uint8_t kWebRtcFragEnd = 0;
inline constexpr size_t kWebRtcMaxRecvMessage = BytesCodec::kDefaultMaxFrameLength;

// Upstream DEFAULT_ICE_SERVERS (4 independent STUN providers).
inline constexpr const char* kDefaultIceServers[] = {
    "stun:stun.cloudflare.com:3478",
    "stun:stun.l.google.com:19302",
    "stun:stun.antisip.com:3478",
    "stun:stun.nextcloud.com:443",
};
inline constexpr size_t kDefaultIceServersCount = 4;

// --- STUN (RFC 5389) ---------------------------------------------------------

inline constexpr uint32_t kStunMagicCookie = 0x2112A442u;
inline constexpr uint16_t kStunBindingRequest = 0x0001u;
inline constexpr uint16_t kStunBindingResponse = 0x0101u;
inline constexpr uint16_t kStunAttrMappedAddress = 0x0001u;
inline constexpr uint16_t kStunAttrXorMappedAddress = 0x0020u;

struct StunBindingResult {
    std::array<uint8_t, 12> tx_id{};
    ResolvedAddr mapped_addr{};
};

// Encodes a 20-byte RFC 5389 STUN Binding Request with the given 12-byte transaction ID.
std::vector<uint8_t> stun_encode_binding_request(const std::array<uint8_t, 12>& tx_id);

// Encodes an RFC 5389 STUN Binding Response containing XOR-MAPPED-ADDRESS.
std::vector<uint8_t> stun_encode_binding_response(const std::array<uint8_t, 12>& tx_id,
                                                  const ResolvedAddr& mapped);

// Parses an RFC 5389 STUN Binding Response and extracts XOR-MAPPED-ADDRESS / MAPPED-ADDRESS.
std::optional<StunBindingResult> stun_parse_binding_response(const uint8_t* data, size_t len);

// True if packet byte 0 falls into the RFC 7983 STUN range [0, 3] and has the STUN magic cookie.
bool is_stun_packet(const uint8_t* data, size_t len);

// True if packet byte 0 falls into the RFC 7983 DTLS range [20, 63].
bool is_dtls_packet(const uint8_t* data, size_t len);

// --- ICE & SDP Signaling -----------------------------------------------------

enum class IceTransportPolicy {
    All,
    Relay,
};

enum class IceCandidateType {
    Host,
    Srflx,
    Prflx,
    Relay,
};

struct IceServerConfig {
    std::vector<std::string> urls;
    std::string username;
    std::string credential;
    bool is_turn = false;
};

struct IceCandidate {
    std::string foundation = "1";
    uint32_t component = 1;
    std::string protocol = "udp";
    uint32_t priority = 2113937151u;
    std::string ip;
    uint16_t port = 0;
    IceCandidateType type = IceCandidateType::Host;
    std::string related_addr;
    uint16_t related_port = 0;

    std::string to_sdp_line() const;
    static std::optional<IceCandidate> from_sdp_line(const std::string& line);
    std::string to_json() const;
    static std::optional<IceCandidate> from_json(const std::string& json);
};

struct WebRtcSdp {
    std::string type;  // "offer" or "answer"
    std::string ice_ufrag;
    std::string ice_pwd;
    std::string fingerprint_sha256;  // "XX:XX:..." uppercase hex
    std::string setup = "actpass";   // "actpass", "active", "passive"
    bool trickle_complete = false;
    std::vector<IceCandidate> candidates;

    std::string to_sdp_string() const;
    static std::optional<WebRtcSdp> parse_sdp_string(const std::string& type,
                                                     const std::string& sdp);
};

// Parses a custom ICE server URL (stun:/turn:/turns: with optional user:pass@ and ?transport=).
std::optional<IceServerConfig> parse_ice_server_url(const std::string& raw_url);

// Returns true when `endpoint` starts with "webrtc://" (or JSON SDP envelope).
bool is_webrtc_endpoint(const std::string& endpoint);

// Encodes/decodes a WebRTC endpoint signaling blob ("webrtc://<base64-json-sdp>").
std::string encode_webrtc_endpoint(const WebRtcSdp& sdp);
std::optional<WebRtcSdp> decode_webrtc_endpoint(const std::string& endpoint);

// --- WebRTCStream ------------------------------------------------------------

enum class WebRtcRole {
    Offerer,
    Answerer,
};

struct WebRtcOptions {
    WebRtcRole role = WebRtcRole::Offerer;
    std::string session_key;
    IceTransportPolicy ice_policy = IceTransportPolicy::All;
    std::string bind_ip = "0.0.0.0";
    uint16_t bind_port = 0;
    uint64_t connect_timeout_ms = 10'000;
    bool gather_stun = false;  // Set true for WAN; false avoids external DNS/UDP in local tests
};

class WebRTCStream {
public:
    static bool has_turn_server();
    static std::vector<std::string> default_stun_servers();
    static bool endpoint_declares_all_ice(const std::string& endpoint);

    // Creates (or retrieves cached) WebRTCStream for `opts.session_key`.
    // Generates an ephemeral ECDSA P-256 DTLS certificate + SHA-256 fingerprint,
    // binds a UDP socket, builds the local offer/answer SDP, and starts the
    // background ICE/DTLS/ARQ pump thread.
    static WebRTCStream create(const WebRtcOptions& opts);

    // Copyable shared handle (mirrors upstream `impl Clone for WebRTCStream`).
    WebRTCStream(const WebRTCStream&) = default;
    WebRTCStream& operator=(const WebRTCStream&) = default;
    WebRTCStream(WebRTCStream&&) noexcept = default;
    WebRTCStream& operator=(WebRTCStream&&) noexcept = default;
    ~WebRTCStream() = default;

    // Signaling & endpoint inspection.
    std::string local_endpoint() const;
    std::string get_local_endpoint() const;
    void set_remote_endpoint(const std::string& endpoint);
    void add_remote_ice_candidate(const std::string& candidate_json);
    std::optional<mpsc::UnboundedReceiver<std::string>> take_local_ice_rx();

    // DTLS SHA-256 fingerprints ("XX:XX:..." uppercase colon-delimited).
    std::optional<std::string> local_dtls_fingerprint() const;
    std::optional<std::string> remote_dtls_fingerprint() const;

    // Connection state & metrics.
    bool wait_connected(uint64_t timeout_ms);
    bool is_connected() const;
    bool is_disconnected() const;
    bool peer_closed() const;
    std::optional<bool> is_relayed() const;
    std::optional<bool> is_remote_ipv6() const;
    uint64_t rx_progress() const;
    std::string session_key() const;
    std::optional<ResolvedAddr> local_addr() const;
    std::optional<ResolvedAddr> peer_addr() const;

    // Stream interface parity with TcpFramedStream / WsFramedStream.
    void set_raw();
    void set_max_packet_length(size_t n);
    void set_send_timeout(uint64_t ms);
    void set_key(const std::vector<uint8_t>& key);
    bool is_secured() const;

    template <typename Msg>
    bool send(const Msg& msg) {
        const std::string bytes = msg.SerializeAsString();
        return send_raw(std::vector<uint8_t>(bytes.begin(), bytes.end()));
    }

    bool send_raw(const std::vector<uint8_t>& msg);
    bool send_bytes(const std::vector<uint8_t>& bytes);

    std::optional<std::vector<uint8_t>> next();
    std::optional<std::vector<uint8_t>> next_timeout(uint64_t timeout_ms);
    std::optional<std::vector<uint8_t>> try_next();

    // Lifecycle & session cache management.
    void close();
    void close_detached();

    static size_t active_session_count();
    static void clear_closed_sessions();

private:
    struct State;
    explicit WebRTCStream(std::shared_ptr<State> state) : state_(std::move(state)) {}

    std::shared_ptr<State> state_;
};

}  // namespace hbb_common
