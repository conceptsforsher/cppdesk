// SPDX-License-Identifier: AGPL-3.0-only
// rendezvous_mediator.cpp — C++20 implementation of modern src/rendezvous_mediator.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/rendezvous_mediator.hpp>

#include <hbb_common/tcp.hpp>

#include <sodium.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

namespace rustdesk::rendezvous {

namespace {

void ensure_sodium() {
    static const bool ok = []() { return sodium_init() >= 0; }();
    (void)ok;
}

}  // namespace

// --- AddrMangle (IPv4/IPv6 + port compact XOR-mangled wire encoding) ---------

std::vector<uint8_t> mangle_addr(const hbb_common::ResolvedAddr& addr) {
    const uint64_t now_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    const uint32_t tm = static_cast<uint32_t>(now_ms & 0xFFFFFFFFu);

    if (addr.family == AF_INET6 || addr.ip.find(':') != std::string::npos) {
        in6_addr a6{};
        if (::inet_pton(AF_INET6, addr.ip.c_str(), &a6) != 1) return {};
        // IPv6 wire format: 16 bytes IPv6 + 2 bytes port (LE)
        std::vector<uint8_t> out(18);
        std::memcpy(out.data(), a6.s6_addr, 16);
        out[16] = static_cast<uint8_t>(addr.port & 0xFF);
        out[17] = static_cast<uint8_t>((addr.port >> 8) & 0xFF);
        return out;
    }

    in_addr a4{};
    if (::inet_pton(AF_INET, addr.ip.c_str(), &a4) != 1) return {};
    const uint32_t ip_u32 = ntohl(a4.s_addr);
    const uint64_t ip_plus_tm = static_cast<uint64_t>(ip_u32) + static_cast<uint64_t>(tm);
    const uint32_t ip_mangled = static_cast<uint32_t>(ip_plus_tm & 0xFFFFFFFFu);
    const uint16_t port_mangled = static_cast<uint16_t>(addr.port + static_cast<uint16_t>(tm & 0xFFFFu));

    // Compact 10-byte IPv4 AddrMangle: 4B mangled IP (LE) + 2B mangled port (LE) + 4B tm (LE)
    std::vector<uint8_t> out(10);
    auto put32 = [](uint8_t* p, uint32_t v) {
        p[0] = static_cast<uint8_t>(v & 0xFF);
        p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };
    put32(out.data() + 0, ip_mangled);
    out[4] = static_cast<uint8_t>(port_mangled & 0xFF);
    out[5] = static_cast<uint8_t>((port_mangled >> 8) & 0xFF);
    put32(out.data() + 6, tm);
    return out;
}

std::optional<hbb_common::ResolvedAddr> unmangle_addr(const std::string& bytes) {
    return unmangle_addr(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

std::optional<hbb_common::ResolvedAddr> unmangle_addr(const uint8_t* data, size_t len) {
    if (!data) return std::nullopt;
    if (len == 18) {
        char buf[INET6_ADDRSTRLEN]{};
        if (!::inet_ntop(AF_INET6, data, buf, sizeof(buf))) return std::nullopt;
        hbb_common::ResolvedAddr out;
        out.family = AF_INET6;
        out.ip = buf;
        out.port = static_cast<uint16_t>(data[16] | (static_cast<uint16_t>(data[17]) << 8));
        return out;
    }
    if (len == 10) {
        auto get32 = [](const uint8_t* p) -> uint32_t {
            return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
        };
        const uint32_t ip_mangled = get32(data + 0);
        const uint16_t port_mangled =
            static_cast<uint16_t>(data[4] | (static_cast<uint16_t>(data[5]) << 8));
        const uint32_t tm = get32(data + 6);
        const uint32_t ip_u32 = ip_mangled - tm;
        const uint16_t port = static_cast<uint16_t>(port_mangled - static_cast<uint16_t>(tm & 0xFFFFu));
        in_addr a4{};
        a4.s_addr = htonl(ip_u32);
        char buf[INET_ADDRSTRLEN]{};
        if (!::inet_ntop(AF_INET, &a4, buf, sizeof(buf))) return std::nullopt;
        hbb_common::ResolvedAddr out;
        out.family = AF_INET;
        out.ip = buf;
        out.port = port;
        return out;
    }
    return std::nullopt;
}

// --- Signed IdPk & KxParams (Ed25519 crypto_sign) ----------------------------

std::vector<uint8_t> sign_id_pk(const hbb::IdPk& id_pk, const std::vector<uint8_t>& ed25519_sk) {
    ensure_sodium();
    if (ed25519_sk.size() != crypto_sign_SECRETKEYBYTES) return {};
    const std::string raw = id_pk.SerializeAsString();
    std::vector<uint8_t> signed_msg(raw.size() + crypto_sign_BYTES);
    unsigned long long smlen = 0;
    if (crypto_sign(signed_msg.data(), &smlen, reinterpret_cast<const uint8_t*>(raw.data()),
                    raw.size(), ed25519_sk.data()) != 0) {
        return {};
    }
    signed_msg.resize(static_cast<size_t>(smlen));
    return signed_msg;
}

std::optional<hbb::IdPk> verify_and_parse_id_pk(const std::vector<uint8_t>& signed_blob,
                                                const std::vector<uint8_t>& ed25519_pk) {
    ensure_sodium();
    if (ed25519_pk.size() != crypto_sign_PUBLICKEYBYTES ||
        signed_blob.size() < crypto_sign_BYTES) {
        return std::nullopt;
    }
    std::vector<uint8_t> plain(signed_blob.size());
    unsigned long long mlen = 0;
    if (crypto_sign_open(plain.data(), &mlen, signed_blob.data(), signed_blob.size(),
                         ed25519_pk.data()) != 0) {
        return std::nullopt;
    }
    hbb::IdPk id_pk;
    if (!id_pk.ParseFromArray(plain.data(), static_cast<int>(mlen))) {
        return std::nullopt;
    }
    return id_pk;
}

std::vector<uint8_t> sign_kx_params(const hbb::KxParams& params,
                                    const std::vector<uint8_t>& ed25519_sk) {
    ensure_sodium();
    if (ed25519_sk.size() != crypto_sign_SECRETKEYBYTES) return {};
    const std::string pb = params.SerializeAsString();
    const size_t dom_len = std::strlen(hbb_common::kKxParamsDomain);
    std::vector<uint8_t> msg(dom_len + pb.size());
    std::memcpy(msg.data(), hbb_common::kKxParamsDomain, dom_len);
    std::memcpy(msg.data() + dom_len, pb.data(), pb.size());

    std::vector<uint8_t> signed_msg(msg.size() + crypto_sign_BYTES);
    unsigned long long smlen = 0;
    if (crypto_sign(signed_msg.data(), &smlen, msg.data(), msg.size(), ed25519_sk.data()) != 0) {
        return {};
    }
    signed_msg.resize(static_cast<size_t>(smlen));
    return signed_msg;
}

std::optional<hbb::KxParams> verify_and_parse_kx_params(const std::vector<uint8_t>& signed_blob,
                                                        const std::vector<uint8_t>& ed25519_pk) {
    ensure_sodium();
    if (ed25519_pk.size() != crypto_sign_PUBLICKEYBYTES ||
        signed_blob.size() < crypto_sign_BYTES) {
        return std::nullopt;
    }
    std::vector<uint8_t> plain(signed_blob.size());
    unsigned long long mlen = 0;
    if (crypto_sign_open(plain.data(), &mlen, signed_blob.data(), signed_blob.size(),
                         ed25519_pk.data()) != 0) {
        return std::nullopt;
    }
    const size_t dom_len = std::strlen(hbb_common::kKxParamsDomain);
    if (mlen < dom_len || std::memcmp(plain.data(), hbb_common::kKxParamsDomain, dom_len) != 0) {
        return std::nullopt;
    }
    hbb::KxParams out;
    if (!out.ParseFromArray(plain.data() + dom_len, static_cast<int>(mlen - dom_len))) {
        return std::nullopt;
    }
    return out;
}

// --- OnlineResponse Bitfield -------------------------------------------------

std::vector<bool> decode_online_states(const std::string& states_bytes, size_t peer_count) {
    std::vector<bool> out(peer_count, false);
    for (size_t i = 0; i < peer_count; ++i) {
        const size_t byte_idx = i / 8;
        const size_t bit_idx = 7 - (i % 8);
        if (byte_idx < states_bytes.size()) {
            const uint8_t b = static_cast<uint8_t>(states_bytes[byte_idx]);
            out[i] = ((b >> bit_idx) & 1u) != 0;
        }
    }
    return out;
}

std::string encode_online_states(const std::vector<bool>& states) {
    const size_t nbytes = (states.size() + 7) / 8;
    std::string out(nbytes, '\0');
    for (size_t i = 0; i < states.size(); ++i) {
        if (states[i]) {
            const size_t byte_idx = i / 8;
            const size_t bit_idx = 7 - (i % 8);
            out[byte_idx] = static_cast<char>(static_cast<uint8_t>(out[byte_idx]) | (1u << bit_idx));
        }
    }
    return out;
}

// --- ControlPermissions ------------------------------------------------------

bool has_control_permission(const hbb::ControlPermissions& perms,
                            hbb::ControlPermissions::Permission bit) {
    return (perms.permissions() & (1ULL << static_cast<int>(bit))) != 0;
}

void set_control_permission(hbb::ControlPermissions& perms,
                            hbb::ControlPermissions::Permission bit, bool enabled) {
    const uint64_t mask = 1ULL << static_cast<int>(bit);
    if (enabled) {
        perms.set_permissions(perms.permissions() | mask);
    } else {
        perms.set_permissions(perms.permissions() & ~mask);
    }
}

hbb::ControlPermissions all_control_permissions() {
    hbb::ControlPermissions p;
    p.set_permissions((1ULL << 14) - 1ULL);
    return p;
}

// --- RendezvousMediator ------------------------------------------------------

struct RendezvousMediator::Impl {
    MediatorConfig cfg;
    mutable std::mutex mu;
    MediatorStats stats{};
    RelayRequestHandler on_relay;
    PunchHoleHandler on_punch_hole;
    FetchLocalAddrHandler on_fetch_local;
    IceCandidateHandler on_ice;

    std::optional<hbb_common::UdpSocket> sock;
    hbb_common::SocketAddr server_addr{};
    std::atomic<bool> running{false};
    std::thread loop_thread;

    explicit Impl(MediatorConfig c) : cfg(std::move(c)) {}

    bool send_msg(const hbb::RendezvousMessage& msg) {
        if (!sock.has_value()) return false;
        try {
            const std::string raw = msg.SerializeAsString();
            sock->send_to(reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), server_addr);
            return true;
        } catch (...) {
            return false;
        }
    }
};

RendezvousMediator::RendezvousMediator(MediatorConfig cfg)
    : impl_(std::make_unique<Impl>(std::move(cfg))) {}

RendezvousMediator::~RendezvousMediator() { stop(); }

void RendezvousMediator::set_relay_handler(RelayRequestHandler cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->on_relay = std::move(cb);
}

void RendezvousMediator::set_punch_hole_handler(PunchHoleHandler cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->on_punch_hole = std::move(cb);
}

void RendezvousMediator::set_fetch_local_addr_handler(FetchLocalAddrHandler cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->on_fetch_local = std::move(cb);
}

void RendezvousMediator::set_ice_candidate_handler(IceCandidateHandler cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->on_ice = std::move(cb);
}

std::optional<hbb::RendezvousMessage> RendezvousMediator::handle_message(
    const hbb::RendezvousMessage& msg) {
    switch (msg.union_case()) {
        case hbb::RendezvousMessage::kRegisterPeerResponse: {
            if (msg.register_peer_response().request_pk()) {
                hbb::RendezvousMessage out;
                auto* rpk = out.mutable_register_pk();
                rpk->set_id(impl_->cfg.id);
                rpk->set_uuid(impl_->cfg.uuid);
                rpk->set_pk(impl_->cfg.ed25519_pk.data(), impl_->cfg.ed25519_pk.size());
                rpk->set_no_register_device(impl_->cfg.no_register_device);
                std::lock_guard<std::mutex> lk(impl_->mu);
                ++impl_->stats.register_pk_sent;
                return out;
            }
            return std::nullopt;
        }
        case hbb::RendezvousMessage::kRegisterPkResponse: {
            const auto r = msg.register_pk_response().result();
            if (r == hbb::RegisterPkResponse::OK) {
                std::lock_guard<std::mutex> lk(impl_->mu);
                impl_->stats.key_confirmed = true;
            }
            return std::nullopt;
        }
        case hbb::RendezvousMessage::kPunchHole: {
            PunchHoleHandler cb;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                ++impl_->stats.punch_holes_handled;
                if (!msg.punch_hole().webrtc_sdp_offer().empty()) {
                    ++impl_->stats.webrtc_offers_handled;
                }
                cb = impl_->on_punch_hole;
            }
            if (cb) {
                if (auto sent = cb(msg.punch_hole())) {
                    hbb::RendezvousMessage out;
                    *out.mutable_punch_hole_sent() = std::move(*sent);
                    return out;
                }
            }
            return std::nullopt;
        }
        case hbb::RendezvousMessage::kFetchLocalAddr: {
            FetchLocalAddrHandler cb;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                ++impl_->stats.local_addr_handled;
                cb = impl_->on_fetch_local;
            }
            if (cb) {
                if (auto la = cb(msg.fetch_local_addr())) {
                    hbb::RendezvousMessage out;
                    *out.mutable_local_addr() = std::move(*la);
                    return out;
                }
            }
            return std::nullopt;
        }
        case hbb::RendezvousMessage::kRequestRelay: {
            RelayRequestHandler cb;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                ++impl_->stats.relays_handled;
                cb = impl_->on_relay;
            }
            if (cb) cb(msg.request_relay());
            return std::nullopt;
        }
        case hbb::RendezvousMessage::kIceCandidate: {
            IceCandidateHandler cb;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                cb = impl_->on_ice;
            }
            if (cb) cb(msg.ice_candidate());
            return std::nullopt;
        }
        default:
            return std::nullopt;
    }
}

bool RendezvousMediator::send_register_peer() {
    hbb::RendezvousMessage msg;
    auto* rp = msg.mutable_register_peer();
    rp->set_id(impl_->cfg.id);
    rp->set_serial(impl_->cfg.serial);
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        ++impl_->stats.register_peer_sent;
    }
    return impl_->send_msg(msg);
}

bool RendezvousMediator::send_register_pk() {
    hbb::RendezvousMessage msg;
    auto* rpk = msg.mutable_register_pk();
    rpk->set_id(impl_->cfg.id);
    rpk->set_uuid(impl_->cfg.uuid);
    rpk->set_pk(impl_->cfg.ed25519_pk.data(), impl_->cfg.ed25519_pk.size());
    rpk->set_no_register_device(impl_->cfg.no_register_device);
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        ++impl_->stats.register_pk_sent;
    }
    return impl_->send_msg(msg);
}

bool RendezvousMediator::start() {
    stop();
    try {
        const auto resolved = hbb_common::to_socket_addr(impl_->cfg.host);
        auto parsed = hbb_common::parse_socket_addr(
            (resolved.family == AF_INET6 ? "[" + resolved.ip + "]" : resolved.ip) + ":" +
            std::to_string(resolved.port));
        if (!parsed.has_value()) return false;
        impl_->server_addr = *parsed;
        const std::string bind_any = impl_->server_addr.is_v6 ? "[::]:0" : "0.0.0.0:0";
        impl_->sock = hbb_common::UdpSocket::bind_host(bind_any);
        impl_->running.store(true, std::memory_order_release);

        impl_->loop_thread = std::thread([this]() {
            send_register_peer();
            auto last_reg = std::chrono::steady_clock::now();
            while (impl_->running.load(std::memory_order_acquire)) {
                hbb_common::SocketAddr from{};
                auto pkt = impl_->sock->recv_from(from, 100);
                if (pkt.has_value()) {
                    hbb::RendezvousMessage in_msg;
                    if (in_msg.ParseFromArray(pkt->data(), static_cast<int>(pkt->size()))) {
                        if (auto reply = handle_message(in_msg)) {
                            impl_->send_msg(*reply);
                        }
                    }
                }
                const auto now = std::chrono::steady_clock::now();
                if (static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_reg)
                            .count()) >= impl_->cfg.reg_interval_ms) {
                    send_register_peer();
                    last_reg = now;
                }
            }
        });
        return true;
    } catch (...) {
        return false;
    }
}

void RendezvousMediator::stop() {
    impl_->running.store(false, std::memory_order_release);
    if (impl_->loop_thread.joinable()) impl_->loop_thread.join();
    impl_->sock.reset();
}

bool RendezvousMediator::is_running() const {
    return impl_->running.load(std::memory_order_acquire);
}

MediatorStats RendezvousMediator::stats() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->stats;
}

std::optional<hbb_common::ResolvedAddr> RendezvousMediator::local_udp_addr() const {
    if (!impl_->sock.has_value()) return std::nullopt;
    const auto sa = impl_->sock->local_addr();
    if (!sa.has_value()) return std::nullopt;
    hbb_common::ResolvedAddr ra{};
    ra.family = sa->is_v6 ? AF_INET6 : AF_INET;
    ra.port = sa->port;
    char buf[INET6_ADDRSTRLEN]{};
    if (::inet_ntop(ra.family, sa->ip.data(), buf, sizeof(buf))) ra.ip = buf;
    return ra;
}

std::vector<bool> RendezvousMediator::query_online_peers(const std::string& server_addr,
                                                         const std::string& my_id,
                                                         const std::vector<std::string>& peer_ids,
                                                         uint64_t timeout_ms) {
    try {
        const auto resolved = hbb_common::to_socket_addr(server_addr);
        auto dst = hbb_common::parse_socket_addr(
            (resolved.family == AF_INET6 ? "[" + resolved.ip + "]" : resolved.ip) + ":" +
            std::to_string(resolved.port));
        if (!dst.has_value()) return std::vector<bool>(peer_ids.size(), false);
        auto sock = hbb_common::UdpSocket::bind_host(dst->is_v6 ? "[::]:0" : "0.0.0.0:0");

        hbb::RendezvousMessage req;
        auto* oreq = req.mutable_online_request();
        oreq->set_id(my_id);
        for (const auto& pid : peer_ids) oreq->add_peers(pid);
        const std::string raw = req.SerializeAsString();
        sock.send_to(reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), *dst);

        hbb_common::SocketAddr from{};
        auto pkt = sock.recv_from(from, static_cast<int>(timeout_ms));
        if (!pkt.has_value()) return std::vector<bool>(peer_ids.size(), false);
        hbb::RendezvousMessage resp;
        if (!resp.ParseFromArray(pkt->data(), static_cast<int>(pkt->size())) ||
            !resp.has_online_response()) {
            return std::vector<bool>(peer_ids.size(), false);
        }
        return decode_online_states(resp.online_response().states(), peer_ids.size());
    } catch (...) {
        return std::vector<bool>(peer_ids.size(), false);
    }
}

std::optional<hbb::TestNatResponse> RendezvousMediator::test_nat_type(
    const std::string& server_addr, int32_t serial, uint64_t timeout_ms) {
    auto stream = hbb_common::TcpFramedStream::connect_host(server_addr, timeout_ms);
    if (!stream.has_value()) return std::nullopt;
    hbb::RendezvousMessage req;
    req.mutable_test_nat_request()->set_serial(serial);
    if (!stream->send(req)) return std::nullopt;
    auto raw = stream->next_timeout(timeout_ms);
    if (!raw.has_value()) return std::nullopt;
    hbb::RendezvousMessage resp;
    if (!resp.ParseFromArray(raw->data(), static_cast<int>(raw->size())) ||
        !resp.has_test_nat_response()) {
        return std::nullopt;
    }
    return resp.test_nat_response();
}

}  // namespace rustdesk::rendezvous
