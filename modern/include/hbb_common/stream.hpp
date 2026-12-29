// SPDX-License-Identifier: AGPL-3.0-only
// stream.hpp — C++20 translation of modern libs/hbb_common/src/stream.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Unified transport wrapper over TcpFramedStream, WsFramedStream, and
// WebRTCStream supporting Kx v0/v1 negotiated split keys, DTLS fingerprint
// identity binding, RxProbe byte progress, ICE disconnect tracking, and RAII
// WebRTC teardown on destruction.
#pragma once

#include <hbb_common/tcp.hpp>
#include <hbb_common/transport_ext.hpp>
#include <hbb_common/webrtc.hpp>
#include <hbb_common/websocket.hpp>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace hbb_common {

class Stream {
public:
    explicit Stream(TcpFramedStream tcp) : inner_(std::move(tcp)) {}
    explicit Stream(WsFramedStream ws) : inner_(std::move(ws)) {}
    explicit Stream(WebRTCStream rtc) : inner_(std::move(rtc)) {}

    ~Stream() { close_webrtc(); }

    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;
    Stream(Stream&& other) noexcept : inner_(std::move(other.inner_)) {
        other.moved_out_ = true;
    }
    Stream& operator=(Stream&& other) noexcept {
        if (this != &other) {
            close_webrtc();
            inner_ = std::move(other.inner_);
            moved_out_ = other.moved_out_;
            other.moved_out_ = true;
        }
        return *this;
    }

    static Stream from(TcpFramedStream tcp) { return Stream(std::move(tcp)); }
    static Stream from_ws(WsFramedStream ws) { return Stream(std::move(ws)); }
    static Stream from_webrtc(WebRTCStream rtc) { return Stream(std::move(rtc)); }

    void set_send_timeout(uint64_t ms) {
        std::visit(
            [ms](auto& s) {
                using T = std::decay_t<decltype(s)>;
                if constexpr (std::is_same_v<T, TcpFramedStream>) {
                    s.set_timeout_ms(static_cast<int>(ms));
                } else {
                    s.set_send_timeout(ms);
                }
            },
            inner_);
    }

    void set_raw() {
        std::visit([](auto& s) { s.set_raw(); }, inner_);
    }

    void set_max_packet_length(size_t n) {
        std::visit([n](auto& s) { s.set_max_packet_length(n); }, inner_);
    }

    void set_key(const std::vector<uint8_t>& key) {
        std::visit([&key](auto& s) { s.set_key(key); }, inner_);
    }

    // Negotiated key exchange (v0 shared key, v1 directional BLAKE2b transcript split).
    // Refuses unknown versions and refuses v1 on WebRTC (upstream stream.rs parity).
    void set_negotiated_key(const std::vector<uint8_t>& key, bool is_initiator,
                            const KxTranscript& t) {
        if (t.picked == 0) {
            set_key(key);
            return;
        }
        if (t.picked == 1) {
            if (std::holds_alternative<WebRTCStream>(inner_)) {
                throw std::runtime_error("key exchange version 1 does not apply to WebRTC");
            }
            if (auto* tcp = std::get_if<TcpFramedStream>(&inner_)) {
                tcp->set_key_split(key, is_initiator, t);
                return;
            }
            if (auto* ws = std::get_if<WsFramedStream>(&inner_)) {
                ws->set_key_split(key, is_initiator, t);
                return;
            }
        }
        throw std::runtime_error("unsupported key exchange version " + std::to_string(t.picked));
    }

    bool send_bytes(const std::vector<uint8_t>& bytes) {
        return std::visit([&bytes](auto& s) { return s.send_bytes(bytes); }, inner_);
    }

    bool send_raw(const std::vector<uint8_t>& bytes) {
        return std::visit([&bytes](auto& s) { return s.send_raw(bytes); }, inner_);
    }

    template <class Msg>
    bool send(const Msg& msg) {
        return std::visit([&msg](auto& s) { return s.send(msg); }, inner_);
    }

    std::optional<std::vector<uint8_t>> next() {
        return std::visit([](auto& s) { return s.next(); }, inner_);
    }

    std::optional<std::vector<uint8_t>> next_timeout(uint64_t ms) {
        return std::visit([ms](auto& s) { return s.next_timeout(ms); }, inner_);
    }

    std::optional<std::vector<uint8_t>> try_next() {
        return std::visit([](auto& s) { return s.try_next(); }, inner_);
    }

    bool is_secured() const {
        return std::visit([](const auto& s) { return s.is_secured(); }, inner_);
    }

    bool peer_closed() const {
        return std::visit([](const auto& s) { return s.peer_closed(); }, inner_);
    }

    std::optional<ResolvedAddr> local_addr() const {
        return std::visit([](const auto& s) { return s.local_addr(); }, inner_);
    }

    std::optional<ResolvedAddr> peer_addr() const {
        return std::visit([](const auto& s) { return s.peer_addr(); }, inner_);
    }

    bool is_tcp() const { return std::holds_alternative<TcpFramedStream>(inner_); }
    bool is_websocket() const { return std::holds_alternative<WsFramedStream>(inner_); }
    bool is_webrtc() const { return std::holds_alternative<WebRTCStream>(inner_); }

    bool webrtc_disconnected() const {
        if (const auto* rtc = std::get_if<WebRTCStream>(&inner_)) {
            return rtc->is_disconnected();
        }
        return false;
    }

    std::optional<uint64_t> rx_progress() const {
        if (const auto* rtc = std::get_if<WebRTCStream>(&inner_)) {
            return rtc->rx_progress();
        }
        return std::nullopt;
    }

    std::optional<bool> webrtc_relayed() const {
        if (const auto* rtc = std::get_if<WebRTCStream>(&inner_)) {
            return rtc->is_relayed();
        }
        return std::nullopt;
    }

    std::optional<bool> webrtc_remote_ipv6() const {
        if (const auto* rtc = std::get_if<WebRTCStream>(&inner_)) {
            return rtc->is_remote_ipv6();
        }
        return std::nullopt;
    }

    std::optional<std::string> dtls_fingerprint(bool local) const {
        if (const auto* rtc = std::get_if<WebRTCStream>(&inner_)) {
            return local ? rtc->local_dtls_fingerprint() : rtc->remote_dtls_fingerprint();
        }
        return std::nullopt;
    }

    void close_webrtc() {
        if (moved_out_) return;
        if (auto* rtc = std::get_if<WebRTCStream>(&inner_)) {
            rtc->close_detached();
        }
    }

private:
    std::variant<TcpFramedStream, WsFramedStream, WebRTCStream> inner_;
    bool moved_out_ = false;
};

}  // namespace hbb_common
