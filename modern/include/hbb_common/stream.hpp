// stream.hpp — translation of modern libs/hbb_common/src/stream.rs.
//
// Ported wrapper: the Tcp transport. WebSocket/WebRTC variants arrive with
// their transports; every method that has meaning only for them returns the
// upstream non-WebRTC default (None/false/no-op).
#pragma once

#include <hbb_common/tcp.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace hbb_common {

class Stream {
public:
    explicit Stream(TcpFramedStream tcp) : tcp_(std::move(tcp)) {}

    static Stream from(TcpFramedStream tcp) { return Stream(std::move(tcp)); }

    void set_send_timeout(uint64_t ms) { tcp_.set_timeout_ms(static_cast<int>(ms)); }
    void set_raw() { tcp_.set_raw(); }
    void set_max_packet_length(size_t n) { tcp_.set_max_packet_length(n); }
    void set_key(const std::vector<uint8_t>& key) { tcp_.set_key(key); }

    bool send_bytes(const std::vector<uint8_t>& bytes) { return tcp_.send_bytes(bytes); }
    bool send_raw(const std::vector<uint8_t>& bytes) { return tcp_.send_raw(bytes); }

    template <class Msg>
    bool send(const Msg& msg) {
        return tcp_.send(msg);
    }

    std::optional<std::vector<uint8_t>> next() { return tcp_.next(); }
    std::optional<std::vector<uint8_t>> next_timeout(uint64_t ms) {
        return tcp_.next_timeout(ms);
    }
    std::optional<std::vector<uint8_t>> try_next() { return tcp_.try_next(); }

    bool is_secured() const { return tcp_.is_secured(); }
    bool peer_closed() const { return tcp_.peer_closed(); }
    std::optional<ResolvedAddr> local_addr() const { return tcp_.local_addr(); }
    std::optional<ResolvedAddr> peer_addr() const { return tcp_.peer_addr(); }

    // Transports not present in this port.
    bool is_webrtc() const { return false; }
    bool webrtc_disconnected() const { return false; }
    std::optional<uint64_t> rx_progress() const { return std::nullopt; }
    std::optional<bool> webrtc_relayed() const { return std::nullopt; }
    std::optional<bool> webrtc_remote_ipv6() const { return std::nullopt; }
    std::optional<std::string> dtls_fingerprint(bool local) const {
        (void)local;
        return std::nullopt;
    }
    void close_webrtc() {}

private:
    TcpFramedStream tcp_;
};

}  // namespace hbb_common
