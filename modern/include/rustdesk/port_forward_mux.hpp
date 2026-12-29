// SPDX-License-Identifier: AGPL-3.0-only
// port_forward_mux.hpp — C++20 translation of modern src/port_forward_mux.rs
// and src/server/port_forward_mux.rs (rustdesk@8cf2266, v1.5.5).
//
// Full multiplexed TCP port-forward engine with real non-blocking local TCP
// acceptors, sliding-window credit backpressure (PortForwardWindowUpdate),
// per-channel flow control, and graceful half-close over any hbb::Message sink.
#pragma once

#include <message.pb.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::port_forward {

inline constexpr uint32_t kDefaultChannelWindow = 256 * 1024;
inline constexpr uint32_t kWindowRefillThreshold = 128 * 1024;

struct MuxChannelStats {
    int32_t channel_id = 0;
    std::string remote_host;
    uint16_t remote_port = 0;
    bool opened = false;
    bool closed = false;
    uint32_t send_window_avail = 0;
    uint32_t recv_unacked = 0;
    uint64_t bytes_tx = 0;
    uint64_t bytes_rx = 0;
    uint64_t window_updates_sent = 0;
    uint64_t window_updates_rx = 0;
};

// Client-side multiplexed port-forward manager: listens on local TCP ports,
// assigns channel IDs, enforces sliding-window send credits, emits
// PortForwardWindowUpdate refills, and bridges sockets <-> hbb::PortForwardChannel.
class PortForwardMuxClient {
public:
    using SendProtoFn = std::function<bool(const hbb::Message& msg)>;

    explicit PortForwardMuxClient(SendProtoFn sender = nullptr,
                                  uint32_t initial_window = kDefaultChannelWindow);
    ~PortForwardMuxClient();

    PortForwardMuxClient(const PortForwardMuxClient&) = delete;
    PortForwardMuxClient& operator=(const PortForwardMuxClient&) = delete;

    void set_sender(SendProtoFn sender);

    // Starts listening on `bind_ip:local_port` (0 = ephemeral) and forwards every
    // accepted local TCP socket to `remote_host:remote_port` via multiplexed channels.
    // Returns the bound local port (>0) on success, or 0 on error.
    uint16_t start_listener(const std::string& bind_ip, uint16_t local_port,
                            const std::string& remote_host, uint16_t remote_port);

    // Stops all listeners and closes all multiplexed channels cleanly.
    void stop_all();

    // Feeds an incoming hbb::PortForwardChannel message from the remote server.
    void on_remote_channel_msg(const hbb::PortForwardChannel& pf);

    // Introspection & flow-control telemetry.
    std::vector<MuxChannelStats> channel_stats() const;
    size_t active_channel_count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Sliding-window flow-control credit tracker (unit-testable independently).
class ChannelFlowControl {
public:
    explicit ChannelFlowControl(uint32_t initial_window = kDefaultChannelWindow);

    void set_peer_window(uint32_t window);
    void on_peer_window_update(uint32_t delta);
    uint32_t available_send_window() const { return send_window_; }

    // Consumes up to `requested` bytes from send window; returns actual bytes granted.
    uint32_t consume_send_window(uint32_t requested);

    // Tracks received bytes and returns a non-zero WindowUpdate delta once unacked >= 50%.
    uint32_t record_received_bytes(uint32_t n);

private:
    uint32_t initial_window_ = kDefaultChannelWindow;
    uint32_t send_window_ = 0;
    uint32_t recv_unacked_ = 0;
};

}  // namespace rustdesk::port_forward
