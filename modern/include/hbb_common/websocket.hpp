// SPDX-License-Identifier: AGPL-3.0-only
// websocket.hpp — translation of modern libs/hbb_common/src/websocket.rs (8cf2266).
//
// Provides RFC 6455 WebSocket framing over raw TCP (ws://) and OpenSSL TLS
// (wss://), optional HTTP CONNECT proxy tunneling before the WebSocket/TLS
// upgrade, secretbox stream encryption parity, and endpoint normalization
// helpers.
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/lib.hpp>

#include <openssl/ssl.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hbb_common {

struct KxTranscript;

// Upstream tungstenite defaults: set_max_packet_length clamps to these so
// passing SIZE_MAX restores the default bounds.
inline constexpr size_t kWsDefaultMaxMessageSize = 64ULL << 20;
inline constexpr size_t kWsDefaultMaxFrameSize = 16ULL << 20;

// RFC 6455 default negotiation GUID.
inline constexpr char kWsAcceptGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

// RFC 6455 frame opcodes (low 4 bits of byte 0).
inline constexpr uint8_t kWsOpContinuation = 0x0;
inline constexpr uint8_t kWsOpText = 0x1;
inline constexpr uint8_t kWsOpBinary = 0x2;
inline constexpr uint8_t kWsOpClose = 0x8;
inline constexpr uint8_t kWsOpPing = 0x9;
inline constexpr uint8_t kWsOpPong = 0xA;

// Parsed ws:// or wss:// URL.
struct ParsedWsUrl {
    bool secure = false;         // true for wss://, false for ws://
    std::string host;            // host without IPv6 brackets (e.g. "::1")
    uint16_t port = 80;          // explicit or scheme default (80 / 443)
    std::string path_and_query;  // starts with '/', defaults to "/"
    std::string host_header;     // authority for HTTP Host header

    bool operator==(const ParsedWsUrl&) const = default;
};

// Parsed RFC 6455 frame header.
struct WsFrameHeader {
    bool fin = false;
    uint8_t opcode = 0;
    bool masked = false;
    std::array<uint8_t, 4> mask_key{};
    uint64_t payload_len = 0;
};

// --- Endpoint helpers --------------------------------------------------------

// True when the endpoint starts with "ws://" or "wss://".
bool is_ws_endpoint(const std::string& endpoint);

// True when the endpoint starts with "wss://".
bool is_wss_endpoint(const std::string& endpoint);

// Normalizes a WebSocket URL: ensures a ws:// or wss:// scheme, fills in the
// default port (80/443) and default path ("/"), and preserves query strings.
std::string normalize_ws_url(const std::string& url);

// Parses and validates a ws:// or wss:// URL. Throws std::invalid_argument on
// malformed input.
ParsedWsUrl parse_ws_url(const std::string& url);

// Converts a plain endpoint (host:port) to a ws:// or wss:// endpoint when the
// allow-websocket option is enabled, mirroring upstream check_ws().
std::string check_ws(const std::string& endpoint);

// Computes the RFC 6455 Sec-WebSocket-Accept header value:
// Base64(SHA-1(client_key + kWsAcceptGuid)).
std::string compute_ws_accept_key(const std::string& client_key);

// --- Low-level RFC 6455 framing helpers -------------------------------------

// Builds a complete RFC 6455 frame, applying a 4-byte random mask when
// `mask` is true.
std::vector<uint8_t> build_ws_frame(bool fin, uint8_t opcode, const uint8_t* payload,
                                    size_t payload_len, bool mask);

// Builds a frame with an explicit mask key (exposed for deterministic tests).
std::vector<uint8_t> build_ws_frame_with_mask(bool fin, uint8_t opcode,
                                              const uint8_t* payload, size_t payload_len,
                                              bool mask, const std::array<uint8_t, 4>& mask_key);

// Attempts to parse a frame header and payload from `buf` starting at `pos`.
// Returns false when more bytes are needed. Throws std::runtime_error
// (std::errc::message_size -> "Message too long") on oversized headers/frames.
bool try_parse_ws_frame(const uint8_t* buf, size_t len, size_t pos, size_t max_frame_size,
                        size_t max_message_size, bool expect_client_mask, WsFrameHeader& header,
                        size_t& header_len);

// Applies RFC 6455 unmasking to `data` in place or copies masked data.
void ws_apply_mask(uint8_t* data, size_t len, const std::array<uint8_t, 4>& mask_key);

// Shared RFC 6455 message reassembly and control-frame state machine.
struct WsMessage {
    uint8_t opcode = kWsOpBinary;
    std::vector<uint8_t> payload;
};

class WsFrameCodec {
public:
    // Client segments MUST be masked; server segments MUST NOT be masked.
    void set_expect_mask(bool expect_mask) { expect_mask_ = expect_mask; }

    void set_max_packet_length(size_t n);

    // Feeds received bytes into the codec and extracts all complete messages,
    // automatically queuing Pong responses for Ping frames and returning a
    // Close event when a Close frame arrives.
    void feed(const uint8_t* data, size_t len, std::vector<WsMessage>& out_frames,
              std::vector<std::vector<uint8_t>>& out_control_replies, bool& out_closed);

    // Checks whether the next frame header can already be decoded from `buf`
    // without waiting for payload bytes. Used to reject oversized frames on
    // header arrival before buffering payloads.
    void validate_available_headers() const;

    // Serializes a data frame (Binary/Text) with client masking if enabled.
    std::vector<uint8_t> encode_frame(uint8_t opcode, const std::vector<uint8_t>& payload) const;

    // Serializes a control frame (Ping/Pong/Close).
    std::vector<uint8_t> encode_control(uint8_t opcode, const std::vector<uint8_t>& payload) const;

    bool closed() const { return closed_; }

private:
    bool expect_mask_ = false;
    size_t max_message_size_ = kWsDefaultMaxMessageSize;
    size_t max_frame_size_ = kWsDefaultMaxFrameSize;
    std::vector<uint8_t> rbuf_;
    size_t rpos_ = 0;

    bool in_fragment_ = false;
    uint8_t fragment_opcode_ = 0;
    std::vector<uint8_t> fragment_buf_;
    bool closed_ = false;
    bool failed_ = false;
};

// --- WebSocket stream --------------------------------------------------------

class WsFramedStream {
public:
    static constexpr uint64_t kDefaultTimeoutMs = 18'000;

    // Connects to a ws:// or wss:// URL, optionially tunneling through an
    // HTTP/HTTPS CONNECT proxy (or Config2::get_socks() when proxy is nullopt),
    // then performs the WebSocket client upgrade handshake.
    static WsFramedStream connect(const std::string& url, uint64_t timeout_ms,
                                  bool danger_accept_invalid_certs = false,
                                  std::optional<Socks5Server> proxy = std::nullopt);

    // Wraps an already-connected TCP fd (takes ownership unless ssl already
    // owns a BIO on it; we always own `fd` and `ssl` once passed in) and
    // performs the WebSocket server upgrade handshake.
    // - If `ssl == nullptr`: performs plain WS server handshake.
    // - If `ssl != nullptr`: `ssl` is a configured SSL* in accept state (or
    //   nullptr to let caller use accept_ssl_ctx); takes ownership and drives
    //   SSL_accept() before the HTTP 101 response.
    static WsFramedStream accept_from_fd(int fd, SSL* ssl = nullptr,
                                         uint64_t timeout_ms = kDefaultTimeoutMs);

    ~WsFramedStream();

    WsFramedStream(const WsFramedStream&) = delete;
    WsFramedStream& operator=(const WsFramedStream&) = delete;
    WsFramedStream(WsFramedStream&& other) noexcept;
    WsFramedStream& operator=(WsFramedStream&& other) noexcept;

    // Disables secretbox encryption (parity with set_raw()).
    void set_raw();

    // Sets maximum frame/message size (clamped to upstream tungstenite limits).
    void set_max_packet_length(size_t n);

    // Sets send timeout in milliseconds (0 = blocking).
    void set_send_timeout(uint64_t ms) { send_timeout_ms_ = ms; }

    // Installs a 32-byte secretbox key for payload encryption/decryption.
    void set_key(const std::vector<uint8_t>& key);

    // Installs a 32-byte secretbox key (same contract as set_key).
    void set_key(const std::array<uint8_t, 32>& key);

    // Installs Kx v1 directional split keys derived from the handshake transcript.
    void set_key_split(const std::vector<uint8_t>& key, bool is_initiator,
                       const KxTranscript& transcript);

    // True when secretbox encryption is active.
    bool is_secured() const { return encrypt_key_.has_value(); }

    // Sends a protobuf message serialized via SerializeAsString().
    template <typename Msg>
    bool send(const Msg& msg) {
        const std::string bytes = msg.SerializeAsString();
        return send_raw(std::vector<uint8_t>(bytes.begin(), bytes.end()));
    }

    // Sends raw bytes, encrypting with secretbox first when secured.
    bool send_raw(const std::vector<uint8_t>& msg);

    // Sends pre-encoded bytes as a WebSocket Binary frame (no encryption).
    bool send_bytes(const std::vector<uint8_t>& bytes);

    // Receives the next binary/text message, decrypting when secured.
    // Returns nullopt on peer Close or closed stream; throws on protocol or
    // decryption errors.
    std::optional<std::vector<uint8_t>> next();

    // Receives the next message with an explicit timeout (ms); nullopt on
    // timeout or clean close.
    std::optional<std::vector<uint8_t>> next_timeout(uint64_t timeout_ms);

    // Non-blocking poll for the next message; nullopt if nothing is ready yet.
    std::optional<std::vector<uint8_t>> try_next();

    // True once peer closed or sent Close or socket failed.
    bool peer_closed() const { return peer_closed_; }

    // True when the underlying transport is TLS (wss://).
    bool is_secured_tls() const { return ssl_ != nullptr; }

    // Local and peer addresses of the underlying TCP socket.
    std::optional<ResolvedAddr> local_addr() const;
    std::optional<ResolvedAddr> peer_addr() const;

    // Raw underlying TCP descriptor (-1 after close).
    int fd() const { return fd_; }

    // Sends a Close frame and shuts down the socket. Idempotent.
    void close();

    // Exposed for unit tests to supply a pre-parsed handshake or inspect state.
    struct InternalAccess;

private:
    WsFramedStream(int fd, SSL* ssl, bool is_client, std::optional<ResolvedAddr> local_addr);

    static std::unique_ptr<WsFramedStream> connect_ex(const std::string& url, uint64_t timeout_ms,
                                                      bool danger_accept_invalid_certs,
                                                      const std::optional<Socks5Server>& proxy,
                                                      bool allow_fallback_retry);

    void perform_client_handshake(const ParsedWsUrl& parsed, uint64_t timeout_ms);
    void perform_server_handshake(uint64_t timeout_ms);

    std::optional<std::vector<uint8_t>> next_impl(std::optional<uint64_t> timeout_ms,
                                                  bool nonblocking);

    // Transport helpers.
    bool wait_fd(short events, std::optional<uint64_t> timeout_ms);
    int raw_read(uint8_t* dst, size_t max_len, std::optional<uint64_t> timeout_ms,
                 bool nonblocking);
    bool raw_write_all(const uint8_t* src, size_t len, uint64_t timeout_ms);
    void send_control_reply(const std::vector<uint8_t>& frame);
    void close_socket_only();

    int fd_ = -1;
    SSL* ssl_ = nullptr;          // owned
    bool is_client_ = true;

    std::optional<ResolvedAddr> local_addr_;
    std::optional<std::vector<uint8_t>> encrypt_key_;  // 32 bytes send key when active
    std::optional<std::vector<uint8_t>> decrypt_key_;  // 32 bytes recv key (Kx v1)
    uint64_t encrypt_out_seq_ = 0;
    uint64_t encrypt_in_seq_ = 0;
    uint64_t send_timeout_ms_ = kDefaultTimeoutMs;

    WsFrameCodec codec_;
    std::vector<std::vector<uint8_t>> pending_control_replies_;
    std::vector<WsMessage> ready_frames_;
    size_t ready_index_ = 0;
    bool peer_closed_ = false;

    friend class WsListener;
};

// --- WebSocket listener ------------------------------------------------------

class WsListener {
public:
    // Binds a TCP listening socket. If `server_ssl_ctx` is non-null, accepted
    // connections will perform a TLS server handshake before WS upgrade.
    static std::optional<WsListener> bind(const std::string& addr,
                                          SSL_CTX* server_ssl_ctx = nullptr);

    ~WsListener();

    WsListener(const WsListener&) = delete;
    WsListener& operator=(const WsListener&) = delete;
    WsListener(WsListener&& other) noexcept;
    WsListener& operator=(WsListener&& other) noexcept;

    // Accepts next connection and completes the WS (or WSS) upgrade.
    // timeout_ms == 0 means blocking.
    std::optional<WsFramedStream> accept(uint64_t timeout_ms = 0);

    // Alias making explicit that server_ssl_ctx_ is used when set.
    std::optional<WsFramedStream> accept_ssl(uint64_t timeout_ms = 0) {
        return accept(timeout_ms);
    }

    int fd() const { return fd_; }
    std::optional<ResolvedAddr> local_addr() const;

private:
    WsListener(int fd, SSL_CTX* server_ssl_ctx);
    int fd_ = -1;
    SSL_CTX* server_ssl_ctx_ = nullptr;
};

}  // namespace hbb_common
