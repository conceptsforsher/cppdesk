// SPDX-License-Identifier: AGPL-3.0-only
// port_forward.hpp — C++20 translation of modern src/port_forward.rs and
// src/port_forward_mux.rs (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::port_forward {

// Multiplexed port-forward binary frame opcodes (src/port_forward_mux.rs).
inline constexpr uint8_t kMuxMagic0 = 'R';
inline constexpr uint8_t kMuxMagic1 = 'M';
inline constexpr uint8_t kMuxVersion = 1;
inline constexpr uint32_t kMuxDefaultWindow = 256 * 1024;
inline constexpr size_t kMuxMaxPayload = 64 * 1024;

enum class MuxOp : uint8_t {
    Open = 1,
    OpenAck = 2,
    Data = 3,
    WindowUpdate = 4,
    Close = 5,
    Ping = 6,
    Pong = 7,
};

struct MuxFrame {
    MuxOp op = MuxOp::Data;
    uint32_t stream_id = 0;
    uint32_t param = 0;  // window delta, error code, or ping nonce
    std::vector<uint8_t> payload;

    std::vector<uint8_t> encode() const;
    static std::optional<MuxFrame> decode(const uint8_t* data, size_t len, size_t& consumed);
    bool operator==(const MuxFrame&) const = default;
};

struct PortForwardRule {
    uint16_t local_port = 0;
    std::string remote_host;
    uint16_t remote_port = 0;
    bool is_rdp = false;

    std::string to_string() const;
    static std::optional<PortForwardRule> parse(const std::string& spec);
    bool operator==(const PortForwardRule&) const = default;
};

struct MuxStats {
    uint64_t streams_opened = 0;
    uint64_t streams_closed = 0;
    uint64_t active_streams = 0;
    uint64_t bytes_tx = 0;
    uint64_t bytes_rx = 0;
};

// Multiplexer coordinating multiple virtual TCP streams over a single transport
// callback pair (frame_sink -> remote peer; feed_frame <- remote peer).
class PortForwardMux {
public:
    using FrameSink = std::function<bool(const std::vector<uint8_t>& encoded_frame)>;
    using OpenHandler =
        std::function<bool(uint32_t stream_id, const std::string& target_host, uint16_t port)>;
    using DataHandler = std::function<void(uint32_t stream_id, const std::vector<uint8_t>& data)>;
    using CloseHandler = std::function<void(uint32_t stream_id)>;

    explicit PortForwardMux(FrameSink sink, bool is_client = true);
    ~PortForwardMux();

    PortForwardMux(const PortForwardMux&) = delete;
    PortForwardMux& operator=(const PortForwardMux&) = delete;

    void set_open_handler(OpenHandler handler);
    void set_data_handler(DataHandler handler);
    void set_close_handler(CloseHandler handler);

    // Client-side: allocates a stream ID and sends MuxOp::Open(target_host:port).
    uint32_t open_stream(const std::string& target_host, uint16_t target_port);

    // Sends data on an open stream, automatically splitting into kMuxMaxPayload chunks
    // and honoring the peer's flow-control window.
    bool send_data(uint32_t stream_id, const uint8_t* data, size_t len);
    bool send_data(uint32_t stream_id, const std::vector<uint8_t>& data) {
        return send_data(stream_id, data.data(), data.size());
    }

    // Sends window credit replenishment to the peer.
    bool send_window_update(uint32_t stream_id, uint32_t delta);

    // Closes a virtual stream and notifies the peer.
    bool close_stream(uint32_t stream_id);

    // Sends a keepalive ping.
    bool send_ping(uint32_t nonce);

    // Feeds raw bytes received from the underlying session transport.
    // Parses all complete frames and dispatches Open/Data/Close/WindowUpdate/Ping/Pong.
    size_t feed_bytes(const uint8_t* data, size_t len);
    size_t feed_bytes(const std::vector<uint8_t>& data) {
        return feed_bytes(data.data(), data.size());
    }

    bool is_stream_open(uint32_t stream_id) const;
    uint32_t stream_send_window(uint32_t stream_id) const;
    MuxStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Local TCP port-forward listener that bridges real OS TCP clients to a remote
// target (either directly to a TCP host:port or through a PortForwardMux!).
class TcpPortForwarder {
public:
    TcpPortForwarder();
    ~TcpPortForwarder();

    TcpPortForwarder(const TcpPortForwarder&) = delete;
    TcpPortForwarder& operator=(const TcpPortForwarder&) = delete;

    // Binds a local TCP listener on `bind_ip:local_port` (port 0 picks ephemeral)
    // and forwards every accepted client TCP connection over `mux` to `remote_host:remote_port`.
    bool start_via_mux(const std::string& bind_ip, uint16_t local_port,
                       const std::string& remote_host, uint16_t remote_port,
                       PortForwardMux& mux);

    // Binds a local TCP listener and bridges directly to `remote_host:remote_port`.
    bool start_direct(const std::string& bind_ip, uint16_t local_port,
                      const std::string& remote_host, uint16_t remote_port);

    void stop();
    bool is_running() const;
    uint16_t bound_port() const;
    uint64_t total_connections() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Server-side helper: bridges an incoming MuxOp::Open to a real local TCP socket
// connected to `target_host:target_port`, forwarding data bidirectionally via `mux`.
class MuxTcpTargetBridge {
public:
    explicit MuxTcpTargetBridge(PortForwardMux& mux);
    ~MuxTcpTargetBridge();

    MuxTcpTargetBridge(const MuxTcpTargetBridge&) = delete;
    MuxTcpTargetBridge& operator=(const MuxTcpTargetBridge&) = delete;

    // Installs Open/Data/Close handlers on `mux` to dial real TCP targets.
    void attach();
    void stop_all();
    size_t active_targets() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk::port_forward
