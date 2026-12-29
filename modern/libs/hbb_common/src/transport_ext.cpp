// SPDX-License-Identifier: AGPL-3.0-only
// transport_ext.cpp — Kx v1 split keys, SOCKS5 & HTTP CONNECT proxy tunneling,
// and high-level socket_client connection helpers.
#include <hbb_common/transport_ext.hpp>

#include <hbb_common/crypto.hpp>
#include <hbb_common/socket_client.hpp>

#include <sodium.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace hbb_common {

namespace {

constexpr uint8_t kKxSplitContext[8] = {'r', 'd', 'k', 'x', '-', 's', 'p', 'l'};
constexpr uint8_t kKxSplitInitiator = 1;
constexpr uint8_t kKxSplitResponder = 2;

void ensure_sodium() {
    static const bool ok = []() { return sodium_init() >= 0; }();
    (void)ok;
}

std::array<uint8_t, 32> derive_kx_subkey(const std::vector<uint8_t>& key, uint8_t direction,
                                         const KxTranscript& t) {
    ensure_sodium();
    if (key.size() != crypto_secretbox_KEYBYTES) {
        throw std::invalid_argument("derive_kx_subkey: secretbox key must be 32 bytes");
    }
    if (t.initiator_pk.size() != crypto_box_PUBLICKEYBYTES ||
        t.responder_pk.size() != crypto_box_PUBLICKEYBYTES) {
        throw std::invalid_argument(
            "key exchange transcript has a public key of the wrong length");
    }

    crypto_generichash_blake2b_state st{};
    if (crypto_generichash_blake2b_init(&st, key.data(), key.size(), crypto_secretbox_KEYBYTES) !=
        0) {
        throw std::runtime_error("key derivation failed");
    }
    auto update_le32 = [&](uint32_t v) {
        uint8_t le[4] = {
            static_cast<uint8_t>(v & 0xFF),
            static_cast<uint8_t>((v >> 8) & 0xFF),
            static_cast<uint8_t>((v >> 16) & 0xFF),
            static_cast<uint8_t>((v >> 24) & 0xFF),
        };
        crypto_generichash_blake2b_update(&st, le, 4);
    };

    crypto_generichash_blake2b_update(&st, kKxSplitContext, sizeof(kKxSplitContext));
    crypto_generichash_blake2b_update(&st, &direction, 1);
    update_le32(t.advertised);
    update_le32(t.picked);
    crypto_generichash_blake2b_update(&st, t.initiator_pk.data(), t.initiator_pk.size());
    crypto_generichash_blake2b_update(&st, t.responder_pk.data(), t.responder_pk.size());

    std::array<uint8_t, 32> out{};
    if (crypto_generichash_blake2b_final(&st, out.data(), out.size()) != 0) {
        throw std::runtime_error("key derivation failed");
    }
    return out;
}

bool send_all_timeout(int fd, const uint8_t* data, size_t len, uint64_t timeout_ms) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms ? timeout_ms : 15000);
    size_t sent = 0;
    while (sent < len) {
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline - std::chrono::steady_clock::now())
                             .count();
        if (rem <= 0) return false;
        pollfd pfd{fd, POLLOUT, 0};
        const int prc = ::poll(&pfd, 1, static_cast<int>(rem));
        if (prc <= 0) return false;
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recv_exact_timeout(int fd, uint8_t* dst, size_t len, uint64_t timeout_ms) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms ? timeout_ms : 15000);
    size_t got = 0;
    while (got < len) {
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline - std::chrono::steady_clock::now())
                             .count();
        if (rem <= 0) return false;
        pollfd pfd{fd, POLLIN, 0};
        const int prc = ::poll(&pfd, 1, static_cast<int>(rem));
        if (prc <= 0) return false;
        const ssize_t n = ::recv(fd, dst + got, len - got, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

// --- StreamEncrypt -----------------------------------------------------------

StreamEncrypt StreamEncrypt::from_key(const std::vector<uint8_t>& key) {
    if (key.size() != 32) {
        throw std::invalid_argument("StreamEncrypt::from_key: key must be 32 bytes");
    }
    StreamEncrypt enc;
    std::memcpy(enc.send_key.data(), key.data(), 32);
    return enc;
}

StreamEncrypt StreamEncrypt::new_split(const std::vector<uint8_t>& key, bool is_initiator,
                                       const KxTranscript& t) {
    const auto init_key = derive_kx_subkey(key, kKxSplitInitiator, t);
    const auto resp_key = derive_kx_subkey(key, kKxSplitResponder, t);
    StreamEncrypt enc;
    if (is_initiator) {
        enc.send_key = init_key;
        enc.recv_key = resp_key;
    } else {
        enc.send_key = resp_key;
        enc.recv_key = init_key;
    }
    return enc;
}

std::vector<uint8_t> StreamEncrypt::decode_box_key(const std::vector<uint8_t>& symmetric_data,
                                                   const std::vector<uint8_t>& their_pk_b,
                                                   const std::vector<uint8_t>& our_sk_b) {
    ensure_sodium();
    if (their_pk_b.size() != crypto_box_PUBLICKEYBYTES) {
        throw std::runtime_error("Handshake failed: invalid pk length");
    }
    if (our_sk_b.size() != crypto_box_SECRETKEYBYTES) {
        throw std::runtime_error("Handshake failed: invalid sk length");
    }
    if (symmetric_data.size() < crypto_box_MACBYTES) {
        throw std::runtime_error("Handshake failed: short box payload");
    }
    const uint8_t nonce[crypto_box_NONCEBYTES]{};
    std::vector<uint8_t> plain(symmetric_data.size() - crypto_box_MACBYTES);
    if (crypto_box_open_easy(plain.data(), symmetric_data.data(), symmetric_data.size(), nonce,
                             their_pk_b.data(), our_sk_b.data()) != 0) {
        throw std::runtime_error("Handshake failed: box decryption failure");
    }
    if (plain.size() != crypto_secretbox_KEYBYTES) {
        throw std::runtime_error("Handshake failed: invalid secret key length from peer");
    }
    return plain;
}

std::vector<uint8_t> StreamEncrypt::enc(const uint8_t* data, size_t len) {
    ++send_seq;
    const std::vector<uint8_t> k(send_key.begin(), send_key.end());
    return crypto::secretbox_seal(data, len, crypto::seq_nonce(send_seq), k);
}

void StreamEncrypt::dec(std::vector<uint8_t>& bytes) {
    if (bytes.size() <= 1) return;
    ++recv_seq;
    const auto& rk = recv_key.has_value() ? *recv_key : send_key;
    const std::vector<uint8_t> k(rk.begin(), rk.end());
    bytes = crypto::secretbox_open(bytes.data(), bytes.size(), crypto::seq_nonce(recv_seq), k);
}

// --- SOCKS5 & HTTP CONNECT Tunnel Handshakes ---------------------------------

void socks5_tcp_connect_handshake(int fd, const std::string& target_host, uint16_t target_port,
                                  const std::optional<Auth>& auth, uint64_t timeout_ms) {
    const bool use_auth = auth.has_value() && !auth->user_name.empty();
    std::vector<uint8_t> greeting;
    if (use_auth) {
        greeting = {0x05, 0x02, 0x00, 0x02};
    } else {
        greeting = {0x05, 0x01, 0x00};
    }
    if (!send_all_timeout(fd, greeting.data(), greeting.size(), timeout_ms)) {
        throw std::runtime_error("SOCKS5: failed to send greeting");
    }

    uint8_t method_resp[2]{};
    if (!recv_exact_timeout(fd, method_resp, 2, timeout_ms) || method_resp[0] != 0x05) {
        throw std::runtime_error("SOCKS5: invalid method selection response");
    }
    if (method_resp[1] == 0x02) {
        if (!use_auth || auth->user_name.size() > 255 || auth->password.size() > 255) {
            throw std::runtime_error("SOCKS5: server requires username/password auth");
        }
        std::vector<uint8_t> auth_req;
        auth_req.push_back(0x01);
        auth_req.push_back(static_cast<uint8_t>(auth->user_name.size()));
        auth_req.insert(auth_req.end(), auth->user_name.begin(), auth->user_name.end());
        auth_req.push_back(static_cast<uint8_t>(auth->password.size()));
        auth_req.insert(auth_req.end(), auth->password.begin(), auth->password.end());
        if (!send_all_timeout(fd, auth_req.data(), auth_req.size(), timeout_ms)) {
            throw std::runtime_error("SOCKS5: failed to send auth");
        }
        uint8_t auth_resp[2]{};
        if (!recv_exact_timeout(fd, auth_resp, 2, timeout_ms) || auth_resp[1] != 0x00) {
            throw std::runtime_error("SOCKS5: authentication failed");
        }
    } else if (method_resp[1] != 0x00) {
        throw std::runtime_error("SOCKS5: no acceptable auth method");
    }

    // Build CONNECT request (CMD = 0x01).
    std::vector<uint8_t> req = {0x05, 0x01, 0x00};
    in_addr a4{};
    in6_addr a6{};
    if (::inet_pton(AF_INET, target_host.c_str(), &a4) == 1) {
        req.push_back(0x01);
        const auto* b = reinterpret_cast<const uint8_t*>(&a4);
        req.insert(req.end(), b, b + 4);
    } else if (::inet_pton(AF_INET6, target_host.c_str(), &a6) == 1) {
        req.push_back(0x04);
        const auto* b = reinterpret_cast<const uint8_t*>(&a6);
        req.insert(req.end(), b, b + 16);
    } else {
        if (target_host.size() > 255) {
            throw std::runtime_error("SOCKS5: target domain too long");
        }
        req.push_back(0x03);
        req.push_back(static_cast<uint8_t>(target_host.size()));
        req.insert(req.end(), target_host.begin(), target_host.end());
    }
    req.push_back(static_cast<uint8_t>((target_port >> 8) & 0xFF));
    req.push_back(static_cast<uint8_t>(target_port & 0xFF));

    if (!send_all_timeout(fd, req.data(), req.size(), timeout_ms)) {
        throw std::runtime_error("SOCKS5: failed to send CONNECT request");
    }

    uint8_t rep_hdr[4]{};
    if (!recv_exact_timeout(fd, rep_hdr, 4, timeout_ms) || rep_hdr[0] != 0x05) {
        throw std::runtime_error("SOCKS5: invalid CONNECT response header");
    }
    if (rep_hdr[1] != 0x00) {
        throw std::runtime_error("SOCKS5: CONNECT failed with code " +
                                 std::to_string(rep_hdr[1]));
    }
    size_t addr_len = 0;
    if (rep_hdr[3] == 0x01) {
        addr_len = 4;
    } else if (rep_hdr[3] == 0x04) {
        addr_len = 16;
    } else if (rep_hdr[3] == 0x03) {
        uint8_t dlen = 0;
        if (!recv_exact_timeout(fd, &dlen, 1, timeout_ms)) {
            throw std::runtime_error("SOCKS5: truncated domain reply");
        }
        addr_len = dlen;
    } else {
        throw std::runtime_error("SOCKS5: unknown ATYP in reply");
    }
    std::vector<uint8_t> drain(addr_len + 2);
    if (!recv_exact_timeout(fd, drain.data(), drain.size(), timeout_ms)) {
        throw std::runtime_error("SOCKS5: truncated CONNECT reply body");
    }
}

void http_connect_tunnel_handshake(int fd, const std::string& target_host, uint16_t target_port,
                                   const std::optional<Auth>& auth, uint64_t timeout_ms) {
    const std::string authority =
        (target_host.find(':') != std::string::npos ? ("[" + target_host + "]") : target_host) +
        ":" + std::to_string(target_port);
    std::string req = "CONNECT " + authority + " HTTP/1.1\r\n";
    req += "Host: " + authority + "\r\n";
    req += "Proxy-Connection: Keep-Alive\r\n";
    if (auth.has_value() && !auth->user_name.empty()) {
        req += auth->get_proxy_authorization();
    }
    req += "\r\n";
    if (!send_all_timeout(fd, reinterpret_cast<const uint8_t*>(req.data()), req.size(),
                          timeout_ms)) {
        throw std::runtime_error("HTTP CONNECT: failed to send request");
    }

    std::string resp;
    resp.reserve(256);
    uint8_t ch = 0;
    while (resp.size() < 8192) {
        if (!recv_exact_timeout(fd, &ch, 1, timeout_ms)) {
            throw std::runtime_error("HTTP CONNECT: connection closed reading response");
        }
        resp.push_back(static_cast<char>(ch));
        if (resp.size() >= 4 && resp.compare(resp.size() - 4, 4, "\r\n\r\n") == 0) {
            break;
        }
    }
    const size_t eol = resp.find("\r\n");
    const std::string status_line = eol == std::string::npos ? resp : resp.substr(0, eol);
    if (status_line.find(" 200") == std::string::npos) {
        throw std::runtime_error("HTTP CONNECT rejected: " + status_line);
    }
}

std::vector<uint8_t> socks5_encode_udp_header(const ResolvedAddr& dst, const uint8_t* payload,
                                              size_t len) {
    std::vector<uint8_t> out = {0x00, 0x00, 0x00};  // RSV(2) + FRAG(1)
    if (dst.family == AF_INET6 || dst.ip.find(':') != std::string::npos) {
        in6_addr a6{};
        ::inet_pton(AF_INET6, dst.ip.c_str(), &a6);
        out.push_back(0x04);
        const auto* b = reinterpret_cast<const uint8_t*>(&a6);
        out.insert(out.end(), b, b + 16);
    } else {
        in_addr a4{};
        ::inet_pton(AF_INET, dst.ip.c_str(), &a4);
        out.push_back(0x01);
        const auto* b = reinterpret_cast<const uint8_t*>(&a4);
        out.insert(out.end(), b, b + 4);
    }
    out.push_back(static_cast<uint8_t>((dst.port >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(dst.port & 0xFF));
    if (payload && len > 0) {
        out.insert(out.end(), payload, payload + len);
    }
    return out;
}

std::optional<std::pair<ResolvedAddr, std::vector<uint8_t>>> socks5_decode_udp_packet(
    const uint8_t* data, size_t len) {
    if (!data || len < 10) return std::nullopt;
    if (data[0] != 0x00 || data[1] != 0x00 || data[2] != 0x00) return std::nullopt;
    const uint8_t atyp = data[3];
    ResolvedAddr addr{};
    size_t pos = 4;
    if (atyp == 0x01) {
        if (len < 10) return std::nullopt;
        char buf[INET_ADDRSTRLEN]{};
        if (!::inet_ntop(AF_INET, data + pos, buf, sizeof(buf))) return std::nullopt;
        addr.family = AF_INET;
        addr.ip = buf;
        pos += 4;
    } else if (atyp == 0x04) {
        if (len < 22) return std::nullopt;
        char buf[INET6_ADDRSTRLEN]{};
        if (!::inet_ntop(AF_INET6, data + pos, buf, sizeof(buf))) return std::nullopt;
        addr.family = AF_INET6;
        addr.ip = buf;
        pos += 16;
    } else if (atyp == 0x03) {
        const uint8_t dlen = data[pos++];
        if (pos + dlen + 2 > len) return std::nullopt;
        addr.family = AF_INET;
        addr.ip.assign(reinterpret_cast<const char*>(data + pos), dlen);
        pos += dlen;
    } else {
        return std::nullopt;
    }
    addr.port = static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) | data[pos + 1]);
    pos += 2;
    return std::make_pair(addr, std::vector<uint8_t>(data + pos, data + len));
}

TcpFramedStream connect_via_proxy(const Socks5Server& proxy_conf, const std::string& target_host,
                                  uint16_t target_port, uint64_t timeout_ms) {
    ProxyScheme scheme = ProxyScheme::parse(proxy_conf.proxy);
    std::optional<Auth> auth = scheme.auth;
    if (!auth.has_value() && !proxy_conf.username.empty()) {
        auth = Auth{proxy_conf.username, proxy_conf.password};
    }

    const std::string proxy_hp = scheme.get_host_and_port();
    auto stream = TcpFramedStream::connect_host(proxy_hp, timeout_ms);
    if (!stream.has_value()) {
        throw std::runtime_error("Failed to connect to proxy " + proxy_hp);
    }

    if (scheme.kind == ProxyKind::Socks5) {
        socks5_tcp_connect_handshake(stream->fd(), target_host, target_port, auth, timeout_ms);
    } else {
        http_connect_tunnel_handshake(stream->fd(), target_host, target_port, auth, timeout_ms);
    }
    return std::move(*stream);
}

// --- High-Level Socket Client Helpers ----------------------------------------

TcpFramedStream connect_tcp_target(const std::string& target_host_port, uint64_t timeout_ms,
                                   const std::optional<Socks5Server>& proxy_override) {
    std::optional<Socks5Server> proxy = proxy_override;
    if (!proxy.has_value()) {
        proxy = Config2::get_socks();
    }
    if (proxy.has_value() && !proxy->proxy.empty()) {
        const auto hp = split_host_port(target_host_port);
        if (!hp.has_value()) {
            throw std::invalid_argument("Invalid target host:port: " + target_host_port);
        }
        return connect_via_proxy(*proxy, hp->first, static_cast<uint16_t>(hp->second), timeout_ms);
    }
    auto stream = TcpFramedStream::connect_host(target_host_port, timeout_ms);
    if (!stream.has_value()) {
        throw std::runtime_error("Failed to connect to " + target_host_port);
    }
    return std::move(*stream);
}

TcpFramedStream connect_tcp_with_local(const std::string& target_host_port,
                                       const std::optional<ResolvedAddr>& local_addr,
                                       uint64_t timeout_ms) {
    if (!local_addr.has_value()) {
        return connect_tcp_target(target_host_port, timeout_ms);
    }
    const ResolvedAddr remote = to_socket_addr(target_host_port);
    auto stream = TcpFramedStream::connect(remote, *local_addr, timeout_ms);
    if (!stream.has_value()) {
        throw std::runtime_error("Failed to connect to " + target_host_port);
    }
    return std::move(*stream);
}

WsFramedStream connect_ws_target(const std::string& endpoint, uint64_t timeout_ms,
                                 bool danger_accept_invalid_certs,
                                 const std::optional<Socks5Server>& proxy_override) {
    const std::string url = is_ws_endpoint(endpoint) ? endpoint : normalize_ws_url(endpoint);
    return WsFramedStream::connect(url, timeout_ms, danger_accept_invalid_certs, proxy_override);
}

}  // namespace hbb_common
