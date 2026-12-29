// SPDX-License-Identifier: AGPL-3.0-only
// websocket.cpp — RFC 6455 WebSocket transport over TCP/TLS and HTTP CONNECT proxy.
#include <hbb_common/websocket.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/config_keys.hpp>
#include <hbb_common/crypto.hpp>
#include <hbb_common/proxy.hpp>
#include <hbb_common/socket_client.hpp>
#include <hbb_common/tcp.hpp>
#include <hbb_common/tls.hpp>
#include <hbb_common/tls_verifier.hpp>
#include <hbb_common/transport_ext.hpp>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace hbb_common {
namespace {

using SteadyClock = std::chrono::steady_clock;

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trim_ascii(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    return s.substr(b, e - b);
}

bool contains_token_ci(const std::string& header_val, const std::string& token) {
    const std::string low = to_lower_ascii(header_val);
    const std::string tok = to_lower_ascii(token);
    size_t pos = 0;
    while ((pos = low.find(tok, pos)) != std::string::npos) {
        const bool left_ok = (pos == 0) || low[pos - 1] == ',' || low[pos - 1] == ' ' ||
                             low[pos - 1] == '\t';
        const size_t end = pos + tok.size();
        const bool right_ok = (end == low.size()) || low[end] == ',' || low[end] == ' ' ||
                              low[end] == '\t';
        if (left_ok && right_ok) return true;
        pos = end;
    }
    return false;
}

bool parse_port_str(const std::string& s, uint16_t& out) {
    if (s.empty() || s.size() > 5) return false;
    uint32_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint32_t>(c - '0');
    }
    if (v == 0 || v > 65535) return false;
    out = static_cast<uint16_t>(v);
    return true;
}

bool is_ip_literal(const std::string& host) {
    in_addr v4{};
    in6_addr v6{};
    return ::inet_pton(AF_INET, host.c_str(), &v4) == 1 ||
           ::inet_pton(AF_INET6, host.c_str(), &v6) == 1;
}

ResolvedAddr sockaddr_to_resolved(const sockaddr* sa) {
    ResolvedAddr out;
    if (sa->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(sa);
        char buf[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf));
        out.family = AF_INET;
        out.ip = buf;
        out.port = ntohs(sin->sin_port);
    } else if (sa->sa_family == AF_INET6) {
        const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(sa);
        char buf[INET6_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf));
        out.family = AF_INET6;
        out.ip = buf;
        out.port = ntohs(sin6->sin6_port);
    }
    return out;
}

void set_socket_cloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFD, 0);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
}

void set_tcp_nodelay(int fd) {
    int one = 1;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

std::string format_authority(const std::string& host, uint16_t port) {
    const bool v6 = host.find(':') != std::string::npos;
    if (v6) {
        return "[" + host + "]:" + std::to_string(port);
    }
    return host + ":" + std::to_string(port);
}

int poll_fd_deadline(int fd, short events, std::optional<uint64_t> timeout_ms) {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = events;
    int poll_timeout = -1;
    if (timeout_ms.has_value()) {
        poll_timeout = (*timeout_ms > static_cast<uint64_t>(INT_MAX))
                           ? INT_MAX
                           : static_cast<int>(*timeout_ms);
    }
    while (true) {
        const int rc = ::poll(&pfd, 1, poll_timeout);
        if (rc < 0 && errno == EINTR) {
            if (timeout_ms.has_value() && *timeout_ms == 0) return 0;
            continue;
        }
        return rc;
    }
}

int poll_fd_until(int fd, short events, SteadyClock::time_point deadline) {
    while (true) {
        const auto now = SteadyClock::now();
        if (now >= deadline) return 0;
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int ms = rem > INT_MAX ? INT_MAX : static_cast<int>(std::max<int64_t>(0, rem));
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = events;
        const int rc = ::poll(&pfd, 1, ms);
        if (rc < 0 && errno == EINTR) continue;
        return rc;
    }
}

// Connects to one of host's addresses with optional local bind and overall timeout.
int connect_tcp_raw(const std::string& host, uint16_t port,
                    const std::optional<ResolvedAddr>& local_addr, uint64_t timeout_ms) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    const std::string port_str = std::to_string(port);
    addrinfo* res = nullptr;
    const int gai = ::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res);
    if (gai != 0 || res == nullptr) {
        throw std::runtime_error(std::string("getaddrinfo failed for ") + host + ":" + port_str +
                                 ": " + ::gai_strerror(gai));
    }

    const bool has_deadline = timeout_ms > 0;
    const auto deadline = SteadyClock::now() + std::chrono::milliseconds(timeout_ms);
    int result_fd = -1;
    std::string last_err = "connect failed";

    for (addrinfo* rp = res; rp != nullptr; rp = rp->ai_next) {
        const int fd = ::socket(rp->ai_family, rp->ai_socktype | SOCK_CLOEXEC, rp->ai_protocol);
        if (fd < 0) {
            last_err = std::string("socket: ") + std::strerror(errno);
            continue;
        }
        set_tcp_nodelay(fd);

        if (local_addr.has_value() && local_addr->family == rp->ai_family) {
            int brc = -1;
            if (rp->ai_family == AF_INET) {
                sockaddr_in la{};
                la.sin_family = AF_INET;
                la.sin_port = htons(local_addr->port);
                ::inet_pton(AF_INET, local_addr->ip.c_str(), &la.sin_addr);
                brc = ::bind(fd, reinterpret_cast<sockaddr*>(&la), sizeof(la));
            } else if (rp->ai_family == AF_INET6) {
                sockaddr_in6 la{};
                la.sin6_family = AF_INET6;
                la.sin6_port = htons(local_addr->port);
                ::inet_pton(AF_INET6, local_addr->ip.c_str(), &la.sin6_addr);
                brc = ::bind(fd, reinterpret_cast<sockaddr*>(&la), sizeof(la));
            }
            if (brc < 0) {
                last_err = std::string("bind: ") + std::strerror(errno);
                ::close(fd);
                continue;
            }
        }

        if (!has_deadline) {
            int crc = 0;
            do {
                crc = ::connect(fd, rp->ai_addr, rp->ai_addrlen);
            } while (crc < 0 && errno == EINTR);
            if (crc == 0) {
                result_fd = fd;
                break;
            }
            last_err = std::string("connect: ") + std::strerror(errno);
            ::close(fd);
            continue;
        }

        // Non-blocking connect bounded by deadline.
        const int flags = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int crc = ::connect(fd, rp->ai_addr, rp->ai_addrlen);
        bool ok = false;
        if (crc == 0) {
            ok = true;
        } else if (errno == EINPROGRESS) {
            const int prc = poll_fd_until(fd, POLLOUT, deadline);
            if (prc > 0) {
                int so_err = 0;
                socklen_t len = sizeof(so_err);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
                    ok = true;
                } else {
                    last_err = std::string("connect error: ") + std::strerror(so_err);
                }
            } else if (prc == 0) {
                last_err = "connect timed out";
            } else {
                last_err = std::string("poll: ") + std::strerror(errno);
            }
        } else {
            last_err = std::string("connect: ") + std::strerror(errno);
        }
        ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
        if (ok) {
            result_fd = fd;
            break;
        }
        ::close(fd);
    }

    ::freeaddrinfo(res);
    if (result_fd < 0) {
        throw std::runtime_error("Failed to connect to " + host + ":" + port_str + ": " + last_err);
    }
    return result_fd;
}

void write_all_fd(int fd, const uint8_t* data, size_t len, SteadyClock::time_point deadline) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (poll_fd_until(fd, POLLOUT, deadline) <= 0) {
                throw std::system_error(std::make_error_code(std::errc::timed_out),
                                        "socket write timed out");
            }
            continue;
        }
        throw std::runtime_error(std::string("socket write failed: ") + std::strerror(errno));
    }
}

// Reads HTTP response header one byte at a time so no bytes past \r\n\r\n are
// consumed (critical before TLS ClientHello / WS frames follow on the tunnel).
std::string read_http_header_bytewise_fd(int fd, size_t max_len, SteadyClock::time_point deadline) {
    std::string out;
    out.reserve(256);
    while (out.size() < max_len) {
        const int prc = poll_fd_until(fd, POLLIN, deadline);
        if (prc <= 0) {
            throw std::system_error(std::make_error_code(std::errc::timed_out),
                                    "timed out reading HTTP header");
        }
        char ch = 0;
        const ssize_t n = ::recv(fd, &ch, 1, 0);
        if (n == 0) {
            throw std::runtime_error("connection closed while reading HTTP header");
        }
        if (n < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error(std::string("recv failed: ") + std::strerror(errno));
        }
        out.push_back(ch);
        if (out.size() >= 4 && out.compare(out.size() - 4, 4, "\r\n\r\n") == 0) {
            return out;
        }
    }
    throw std::runtime_error("HTTP header exceeded maximum size");
}

std::string read_http_header_bytewise_ssl(SSL* ssl, size_t max_len, SteadyClock::time_point deadline) {
    std::string out;
    out.reserve(256);
    while (out.size() < max_len) {
        char ch = 0;
        const int n = SSL_read(ssl, &ch, 1);
        if (n > 0) {
            out.push_back(ch);
            if (out.size() >= 4 && out.compare(out.size() - 4, 4, "\r\n\r\n") == 0) {
                return out;
            }
            continue;
        }
        const int err = SSL_get_error(ssl, n);
        short events = 0;
        if (err == SSL_ERROR_WANT_READ) {
            events = POLLIN;
        } else if (err == SSL_ERROR_WANT_WRITE) {
            events = POLLOUT;
        } else {
            throw std::runtime_error("TLS read failed while reading HTTP header");
        }
        const int fd = SSL_get_fd(ssl);
        if (fd < 0 || poll_fd_until(fd, events, deadline) <= 0) {
            throw std::system_error(std::make_error_code(std::errc::timed_out),
                                    "timed out reading HTTP header over TLS");
        }
    }
    throw std::runtime_error("HTTP header exceeded maximum size");
}

// Drives SSL_connect / SSL_accept until complete or deadline/failure.
void ssl_do_handshake(SSL* ssl, bool is_client, SteadyClock::time_point deadline) {
    auto& fn = is_client ? SSL_connect : SSL_accept;
    while (true) {
        ERR_clear_error();
        const int rc = fn(ssl);
        if (rc == 1) return;
        const int err = SSL_get_error(ssl, rc);
        short events = 0;
        if (err == SSL_ERROR_WANT_READ) {
            events = POLLIN;
        } else if (err == SSL_ERROR_WANT_WRITE) {
            events = POLLOUT;
        } else {
            unsigned long e = ERR_get_error();
            char buf[256] = {};
            if (e != 0) {
                ERR_error_string_n(e, buf, sizeof(buf));
            }
            throw std::runtime_error(std::string("TLS handshake failed: ") +
                                     (buf[0] ? buf : ("SSL error " + std::to_string(err))));
        }
        const int fd = SSL_get_fd(ssl);
        if (fd < 0 || poll_fd_until(fd, events, deadline) <= 0) {
            throw std::system_error(std::make_error_code(std::errc::timed_out),
                                    "TLS handshake timed out");
        }
    }
}

// Sets up a TLS client on an already-connected TCP fd. Returns owned SSL*.
// Caller must keep `cfg` alive until after ssl_do_handshake().
SSL* create_tls_client(int fd, const std::string& host, const tls_verifier::ClientConfig& cfg,
                       SteadyClock::time_point deadline) {
    SSL* ssl = SSL_new(cfg.get());
    if (ssl == nullptr) {
        throw std::runtime_error("SSL_new failed");
    }
    if (SSL_set_fd(ssl, fd) != 1) {
        SSL_free(ssl);
        throw std::runtime_error("SSL_set_fd failed");
    }
    if (!is_ip_literal(host)) {
        (void)SSL_set_tlsext_host_name(ssl, host.c_str());
    }
    if (cfg.verifies_peer()) {
        // Enable OpenSSL's hostname verification against the peer certificate.
        X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
        if (param != nullptr) {
            (void)X509_VERIFY_PARAM_set1_host(param, host.c_str(), host.size());
        }
    }
    SSL_set_connect_state(ssl);
    try {
        ssl_do_handshake(ssl, /*is_client=*/true, deadline);
    } catch (...) {
        SSL_free(ssl);
        throw;
    }
    return ssl;
}

// Performs an HTTP CONNECT tunnel handshake. If `proxy_scheme.kind == Https`,
// first establishes TLS to the proxy server itself.
// Returns {tunnel_fd, outer_ssl} where outer_ssl is non-null only for HTTPS proxy.
struct ProxyTunnel {
    int fd = -1;
    SSL* outer_ssl = nullptr;
};

ProxyTunnel connect_http_connect_proxy(const ProxyScheme& scheme, const std::string& target_host,
                                       uint16_t target_port,
                                       const std::optional<ResolvedAddr>& local_addr,
                                       uint64_t timeout_ms) {
    const std::string proxy_domain = scheme.get_domain();
    const std::string hp = scheme.get_host_and_port();
    const size_t colon = hp.rfind(':');
    if (colon == std::string::npos) {
        throw std::runtime_error("invalid proxy host:port: " + hp);
    }
    uint16_t proxy_port = 0;
    if (!parse_port_str(hp.substr(colon + 1), proxy_port)) {
        throw std::runtime_error("invalid proxy port: " + hp);
    }

    const uint64_t budget = timeout_ms > 0 ? timeout_ms : 30'000;
    const auto deadline = SteadyClock::now() + std::chrono::milliseconds(budget);

    int fd = connect_tcp_raw(proxy_domain, proxy_port, local_addr, budget);
    SSL* outer_ssl = nullptr;

    try {
        if (scheme.kind == ProxyKind::Https) {
            tls_verifier::ClientConfig cfg = tls_verifier::ClientConfig::danger();
            outer_ssl = create_tls_client(fd, proxy_domain, cfg, deadline);
        }

        const std::string target = format_authority(target_host, target_port);
        std::string req = "CONNECT " + target + " HTTP/1.1\r\n";
        req += "Host: " + target + "\r\n";
        if (scheme.auth.has_value()) {
            req += scheme.auth->get_proxy_authorization();
        }
        req += "\r\n";

        const auto* bytes = reinterpret_cast<const uint8_t*>(req.data());
        if (outer_ssl != nullptr) {
            size_t off = 0;
            while (off < req.size()) {
                const int n = SSL_write(outer_ssl, bytes + off,
                                        static_cast<int>(req.size() - off));
                if (n > 0) {
                    off += static_cast<size_t>(n);
                    continue;
                }
                const int err = SSL_get_error(outer_ssl, n);
                short ev = err == SSL_ERROR_WANT_READ   ? POLLIN
                           : err == SSL_ERROR_WANT_WRITE ? POLLOUT
                                                         : 0;
                if (ev == 0 || poll_fd_until(fd, ev, deadline) <= 0) {
                    throw std::runtime_error("failed writing CONNECT request to HTTPS proxy");
                }
            }
        } else {
            write_all_fd(fd, bytes, req.size(), deadline);
        }

        const std::string resp = (outer_ssl != nullptr)
                                     ? read_http_header_bytewise_ssl(outer_ssl, 8192, deadline)
                                     : read_http_header_bytewise_fd(fd, 8192, deadline);

        const size_t eol = resp.find("\r\n");
        const std::string status_line = eol == std::string::npos ? resp : resp.substr(0, eol);
        // Expect "HTTP/1.x 200 ..." (or "HTTP/2 200").
        const size_t sp1 = status_line.find(' ');
        const size_t sp2 = sp1 == std::string::npos ? std::string::npos
                                                    : status_line.find(' ', sp1 + 1);
        const std::string code = sp1 == std::string::npos
                                     ? ""
                                     : status_line.substr(sp1 + 1, sp2 == std::string::npos
                                                                     ? std::string::npos
                                                                     : sp2 - sp1 - 1);
        if (code != "200") {
            throw std::runtime_error("HTTP CONNECT proxy rejected request: " + status_line);
        }
    } catch (...) {
        if (outer_ssl != nullptr) SSL_free(outer_ssl);
        ::close(fd);
        throw;
    }

    return ProxyTunnel{fd, outer_ssl};
}

// Parses HTTP response headers ("Name: Value") from a header block.
struct HttpHeaders {
    int status_code = 0;
    std::vector<std::pair<std::string, std::string>> entries;

    std::optional<std::string> get(const std::string& name) const {
        const std::string low = to_lower_ascii(name);
        for (const auto& [k, v] : entries) {
            if (low == k) return v;
        }
        return std::nullopt;
    }
};

HttpHeaders parse_http_response(const std::string& head) {
    HttpHeaders h;
    size_t pos = 0;
    bool first = true;
    while (pos < head.size()) {
        size_t eol = head.find("\r\n", pos);
        if (eol == std::string::npos) eol = head.size();
        const std::string line = head.substr(pos, eol - pos);
        pos = eol + 2;
        if (line.empty()) break;
        if (first) {
            first = false;
            const size_t sp1 = line.find(' ');
            if (sp1 == std::string::npos) {
                throw std::runtime_error("malformed HTTP response status line: " + line);
            }
            const size_t sp2 = line.find(' ', sp1 + 1);
            const std::string code = line.substr(
                sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
            h.status_code = std::atoi(code.c_str());
            continue;
        }
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        h.entries.emplace_back(to_lower_ascii(trim_ascii(line.substr(0, colon))),
                               trim_ascii(line.substr(colon + 1)));
    }
    return h;
}

std::string random_ws_key() {
    unsigned char nonce[16] = {};
    if (RAND_bytes(nonce, sizeof(nonce)) != 1) {
        throw std::runtime_error("RAND_bytes failed");
    }
    unsigned char b64[64] = {};
    const int n = EVP_EncodeBlock(b64, nonce, sizeof(nonce));
    if (n < 0) {
        throw std::runtime_error("EVP_EncodeBlock failed");
    }
    return std::string(reinterpret_cast<const char*>(b64), static_cast<size_t>(n));
}

}  // namespace

// --- Endpoint helpers --------------------------------------------------------

bool is_ws_endpoint(const std::string& endpoint) {
    return endpoint.rfind("ws://", 0) == 0 || endpoint.rfind("wss://", 0) == 0;
}

bool is_wss_endpoint(const std::string& endpoint) {
    return endpoint.rfind("wss://", 0) == 0;
}

std::string normalize_ws_url(const std::string& url) {
    const std::string trimmed = trim_ascii(url);
    if (trimmed.empty()) {
        throw std::invalid_argument("empty WebSocket URL");
    }
    std::string with_scheme;
    if (trimmed.rfind("ws://", 0) == 0 || trimmed.rfind("wss://", 0) == 0) {
        with_scheme = trimmed;
    } else if (trimmed.rfind("http://", 0) == 0) {
        with_scheme = "ws://" + trimmed.substr(7);
    } else if (trimmed.rfind("https://", 0) == 0) {
        with_scheme = "wss://" + trimmed.substr(8);
    } else {
        with_scheme = "ws://" + trimmed;
    }
    const ParsedWsUrl parsed = parse_ws_url(with_scheme);
    const std::string scheme = parsed.secure ? "wss" : "ws";
    return scheme + "://" + format_authority(parsed.host, parsed.port) + parsed.path_and_query;
}

ParsedWsUrl parse_ws_url(const std::string& url) {
    const std::string s = trim_ascii(url);
    ParsedWsUrl out;

    size_t scheme_end = 0;
    if (s.rfind("wss://", 0) == 0) {
        out.secure = true;
        scheme_end = 6;
    } else if (s.rfind("ws://", 0) == 0) {
        out.secure = false;
        scheme_end = 5;
    } else if (s.rfind("http://", 0) == 0) {
        out.secure = false;
        scheme_end = 7;
    } else if (s.rfind("https://", 0) == 0) {
        out.secure = true;
        scheme_end = 8;
    } else {
        throw std::invalid_argument("Invalid WebSocket URL scheme: " + s);
    }

    if (scheme_end >= s.size()) {
        throw std::invalid_argument("Invalid WebSocket URL: missing host");
    }
    const size_t path_start = s.find_first_of("/?#", scheme_end);
    std::string authority =
        path_start == std::string::npos ? s.substr(scheme_end) : s.substr(scheme_end, path_start - scheme_end);
    if (authority.empty()) {
        throw std::invalid_argument("Invalid WebSocket URL: no host");
    }

    // Strip userinfo if present ("user:pass@host").
    const size_t at = authority.rfind('@');
    if (at != std::string::npos) {
        authority = authority.substr(at + 1);
    }
    if (authority.empty()) {
        throw std::invalid_argument("Invalid WebSocket URL: no host");
    }

    const uint16_t default_port = out.secure ? 443 : 80;
    bool has_explicit_port = false;

    if (authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string::npos) {
            throw std::invalid_argument("Invalid WebSocket URL: unclosed IPv6 bracket");
        }
        out.host = authority.substr(1, close - 1);
        if (out.host.empty()) {
            throw std::invalid_argument("Invalid WebSocket URL: empty IPv6 host");
        }
        const std::string rest = authority.substr(close + 1);
        if (!rest.empty()) {
            if (rest.front() != ':') {
                throw std::invalid_argument("Invalid WebSocket URL authority: " + authority);
            }
            has_explicit_port = true;
            if (!parse_port_str(rest.substr(1), out.port)) {
                throw std::invalid_argument("Invalid WebSocket port: " + rest.substr(1));
            }
        } else {
            out.port = default_port;
        }
    } else {
        const size_t colon = authority.rfind(':');
        if (colon != std::string::npos && authority.find(':') == colon) {
            out.host = authority.substr(0, colon);
            if (out.host.empty()) {
                throw std::invalid_argument("Invalid WebSocket URL: empty host");
            }
            has_explicit_port = true;
            if (!parse_port_str(authority.substr(colon + 1), out.port)) {
                throw std::invalid_argument("Invalid WebSocket port: " + authority.substr(colon + 1));
            }
        } else {
            out.host = authority;
            out.port = default_port;
        }
    }

    if (path_start == std::string::npos) {
        out.path_and_query = "/";
    } else if (s[path_start] == '/') {
        out.path_and_query = s.substr(path_start);
    } else if (s[path_start] == '?') {
        out.path_and_query = "/" + s.substr(path_start);
    } else {
        // '#' fragment is not sent in HTTP request target.
        out.path_and_query = "/";
    }
    // Strip fragment from path_and_query.
    const size_t hash = out.path_and_query.find('#');
    if (hash != std::string::npos) {
        out.path_and_query.resize(hash);
    }

    if (out.host.find(':') != std::string::npos) {
        out.host_header = "[" + out.host + "]";
    } else {
        out.host_header = out.host;
    }
    if (has_explicit_port && out.port != default_port) {
        out.host_header += ":" + std::to_string(out.port);
    }
    return out;
}

std::string check_ws(const std::string& endpoint) {
    const bool allow_ws =
        Config2::get_bool_option(config::keys::OPTION_ALLOW_WEBSOCKET);
    if (!allow_ws || endpoint.empty() || is_ws_endpoint(endpoint)) {
        return endpoint;
    }

    const auto hp = split_host_port(endpoint);
    if (!hp.has_value()) {
        return endpoint;
    }
    const std::string endpoint_host = hp->first;
    const int32_t endpoint_port = hp->second;

    const std::string custom_rendezvous =
        Config2::get_option("custom-rendezvous-server");
    const std::string relay_server =
        Config2::get_option(config::keys::OPTION_RELAY_SERVER);

    auto port_or_default = [](const std::string& s, int32_t def) -> int32_t {
        const auto p = split_host_port(s);
        return p.has_value() ? p->second : def;
    };

    const int32_t rendezvous_port = port_or_default(custom_rendezvous, kRendezvousPort);
    const int32_t relay_port = port_or_default(relay_server, kRelayPort);

    bool relay = false;
    int32_t dst_port = 0;
    if (endpoint_port == rendezvous_port) {
        // rendezvous
        relay = false;
        dst_port = endpoint_port + 2;
    } else if (endpoint_port == rendezvous_port - 1) {
        // online
        relay = false;
        dst_port = endpoint_port + 3;
    } else if (endpoint_port == relay_port || endpoint_port == rendezvous_port + 1) {
        // relay
        relay = true;
        dst_port = endpoint_port + 2;
    } else {
        // fallback relay
        relay = true;
        dst_port = endpoint_port + 2;
    }

    std::string address;
    bool is_domain = false;
    if (is_ip_str(endpoint)) {
        address = endpoint_host + ":" + std::to_string(dst_port);
        is_domain = false;
    } else {
        const std::string domain_path = relay ? "/ws/relay" : "/ws/id";
        std::string port_suffix;
        const std::string ws_port_opt =
            Config2::get_option(config::keys::OPTION_WEBSOCKET_PORT);
        if (!ws_port_opt.empty()) {
            // Only apply websocket-port to servers configured on this client,
            // never to the public fallback rendezvous server.
            const std::string prod_rdv = kRendezvousServersCount > 0 ? kRendezvousServers[0] : "";
            const std::array<std::string, 4> own_servers = {
                "",
                custom_rendezvous,
                prod_rdv,
                relay_server,
            };
            bool is_own = false;
            for (const auto& server : own_servers) {
                if (server.empty()) continue;
                std::string h = server;
                if (const auto shp = split_host_port(server); shp.has_value()) {
                    h = shp->first;
                }
                if (to_lower_ascii(h) == to_lower_ascii(endpoint_host)) {
                    is_own = true;
                    break;
                }
            }
            if (is_own) {
                uint16_t p = 0;
                if (parse_port_str(ws_port_opt, p)) {
                    port_suffix = ":" + std::to_string(p);
                }
            }
        }
        address = endpoint_host + port_suffix + domain_path;
        is_domain = true;
    }

    std::string protocol = "ws";
    if (is_domain) {
        const std::string api_server = Config2::get_option("api-server");
        if (api_server.rfind("https", 0) == 0) {
            protocol = "wss";
        }
    }
    return protocol + "://" + address;
}

std::string compute_ws_accept_key(const std::string& client_key) {
    const std::string input = client_key + kWsAcceptGuid;
    unsigned char digest[SHA_DIGEST_LENGTH] = {};
    unsigned int digest_len = 0;
    if (EVP_Digest(input.data(), input.size(), digest, &digest_len, EVP_sha1(), nullptr) != 1 ||
        digest_len != SHA_DIGEST_LENGTH) {
        throw std::runtime_error("SHA-1 digest failed");
    }
    unsigned char b64[64] = {};
    const int n = EVP_EncodeBlock(b64, digest, static_cast<int>(digest_len));
    if (n < 0) {
        throw std::runtime_error("Base64 encoding failed");
    }
    return std::string(reinterpret_cast<const char*>(b64), static_cast<size_t>(n));
}

// --- Low-level RFC 6455 framing helpers -------------------------------------

void ws_apply_mask(uint8_t* data, size_t len, const std::array<uint8_t, 4>& mask_key) {
    for (size_t i = 0; i < len; ++i) {
        data[i] ^= mask_key[i & 3];
    }
}

std::vector<uint8_t> build_ws_frame_with_mask(bool fin, uint8_t opcode, const uint8_t* payload,
                                              size_t payload_len, bool mask,
                                              const std::array<uint8_t, 4>& mask_key) {
    std::vector<uint8_t> frame;
    frame.reserve(14 + payload_len);
    frame.push_back(static_cast<uint8_t>((fin ? 0x80 : 0x00) | (opcode & 0x0F)));

    const uint8_t mask_bit = mask ? 0x80 : 0x00;
    if (payload_len < 126) {
        frame.push_back(static_cast<uint8_t>(mask_bit | payload_len));
    } else if (payload_len <= 0xFFFF) {
        frame.push_back(static_cast<uint8_t>(mask_bit | 126));
        frame.push_back(static_cast<uint8_t>((payload_len >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(payload_len & 0xFF));
    } else {
        frame.push_back(static_cast<uint8_t>(mask_bit | 127));
        const uint64_t len64 = static_cast<uint64_t>(payload_len);
        for (int shift = 56; shift >= 0; shift -= 8) {
            frame.push_back(static_cast<uint8_t>((len64 >> shift) & 0xFF));
        }
    }

    if (mask) {
        frame.insert(frame.end(), mask_key.begin(), mask_key.end());
    }

    if (payload_len > 0) {
        if (payload == nullptr) {
            throw std::invalid_argument("null payload with non-zero length");
        }
        const size_t start = frame.size();
        frame.resize(start + payload_len);
        if (mask) {
            for (size_t i = 0; i < payload_len; ++i) {
                frame[start + i] = static_cast<uint8_t>(payload[i] ^ mask_key[i & 3]);
            }
        } else {
            std::memcpy(frame.data() + start, payload, payload_len);
        }
    }
    return frame;
}

std::vector<uint8_t> build_ws_frame(bool fin, uint8_t opcode, const uint8_t* payload,
                                    size_t payload_len, bool mask) {
    std::array<uint8_t, 4> mask_key{};
    if (mask) {
        if (RAND_bytes(mask_key.data(), static_cast<int>(mask_key.size())) != 1) {
            throw std::runtime_error("RAND_bytes failed");
        }
    }
    return build_ws_frame_with_mask(fin, opcode, payload, payload_len, mask, mask_key);
}

bool try_parse_ws_frame(const uint8_t* buf, size_t len, size_t pos, size_t max_frame_size,
                        size_t max_message_size, bool expect_client_mask, WsFrameHeader& header,
                        size_t& header_len) {
    if (len - pos < 2) return false;

    const uint8_t b0 = buf[pos];
    const uint8_t b1 = buf[pos + 1];

    header.fin = (b0 & 0x80) != 0;
    header.opcode = static_cast<uint8_t>(b0 & 0x0F);
    header.masked = (b1 & 0x80) != 0;
    const uint8_t len7 = static_cast<uint8_t>(b1 & 0x7F);

    const bool is_control = (header.opcode & 0x08) != 0;
    if (is_control) {
        if (!header.fin || len7 > 125) {
            throw std::runtime_error("Protocol error: invalid control frame");
        }
    }

    if (header.masked != expect_client_mask) {
        throw std::runtime_error(header.masked
                                     ? "Protocol error: unexpected masked server frame"
                                     : "Protocol error: client frame must be masked");
    }

    size_t off = 2;
    uint64_t payload_len = 0;
    if (len7 == 126) {
        if (len - pos < 4) return false;
        payload_len = (static_cast<uint64_t>(buf[pos + 2]) << 8) |
                      static_cast<uint64_t>(buf[pos + 3]);
        off = 4;
    } else if (len7 == 127) {
        if (len - pos < 10) return false;
        payload_len = 0;
        for (int i = 0; i < 8; ++i) {
            payload_len = (payload_len << 8) | static_cast<uint64_t>(buf[pos + 2 + i]);
        }
        if ((payload_len & (1ULL << 63)) != 0) {
            throw std::runtime_error("Protocol error: 64-bit length MSB set");
        }
        off = 10;
    } else {
        payload_len = len7;
    }

    // Enforce bounds on the header alone before buffering any payload.
    if (payload_len > static_cast<uint64_t>(max_frame_size) ||
        payload_len > static_cast<uint64_t>(max_message_size)) {
        throw std::system_error(std::make_error_code(std::errc::message_size),
                                "Message too long");
    }

    if (header.masked) {
        if (len - pos < off + 4) return false;
        for (size_t i = 0; i < 4; ++i) {
            header.mask_key[i] = buf[pos + off + i];
        }
        off += 4;
    }

    header.payload_len = payload_len;
    header_len = off;
    return true;
}

// --- WsFrameCodec ------------------------------------------------------------

void WsFrameCodec::set_max_packet_length(size_t n) {
    max_message_size_ = n < kWsDefaultMaxMessageSize ? n : kWsDefaultMaxMessageSize;
    max_frame_size_ = n < kWsDefaultMaxFrameSize ? n : kWsDefaultMaxFrameSize;
}

void WsFrameCodec::validate_available_headers() const {
    size_t pos = rpos_;
    while (pos < rbuf_.size()) {
        WsFrameHeader hdr{};
        size_t hdr_len = 0;
        if (!try_parse_ws_frame(rbuf_.data(), rbuf_.size(), pos, max_frame_size_,
                                max_message_size_, expect_mask_, hdr, hdr_len)) {
            break;
        }
        const uint64_t total = static_cast<uint64_t>(hdr_len) + hdr.payload_len;
        if (hdr.payload_len > static_cast<uint64_t>(max_frame_size_) ||
            hdr.payload_len > static_cast<uint64_t>(max_message_size_)) {
            throw std::system_error(std::make_error_code(std::errc::message_size),
                                    "Message too long");
        }
        pos += total;
    }
}

void WsFrameCodec::feed(const uint8_t* data, size_t len, std::vector<WsMessage>& out_frames,
                        std::vector<std::vector<uint8_t>>& out_control_replies, bool& out_closed) {
    if (failed_) {
        throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                "WebSocket codec in failed state");
    }
    // Compact when most of the buffer has been consumed.
    if (rpos_ > 65536 && rpos_ * 2 >= rbuf_.size()) {
        rbuf_.erase(rbuf_.begin(), rbuf_.begin() + static_cast<std::ptrdiff_t>(rpos_));
        rpos_ = 0;
    }
    if (len > 0) {
        rbuf_.insert(rbuf_.end(), data, data + len);
    }

    while (rpos_ < rbuf_.size() && !closed_) {
        WsFrameHeader hdr{};
        size_t hdr_len = 0;
        if (!try_parse_ws_frame(rbuf_.data(), rbuf_.size(), rpos_, max_frame_size_,
                                max_message_size_, expect_mask_, hdr, hdr_len)) {
            break;
        }
        if (hdr.payload_len > static_cast<uint64_t>(max_frame_size_) ||
            hdr.payload_len > static_cast<uint64_t>(max_message_size_)) {
            throw std::system_error(std::make_error_code(std::errc::message_size),
                                    "Message too long");
        }
        const uint64_t total64 = static_cast<uint64_t>(hdr_len) + hdr.payload_len;
        if (total64 > rbuf_.size() - rpos_) {
            break;
        }
        const size_t total = static_cast<size_t>(total64);
        std::vector<uint8_t> payload(rbuf_.begin() + static_cast<std::ptrdiff_t>(rpos_ + hdr_len),
                                     rbuf_.begin() + static_cast<std::ptrdiff_t>(rpos_ + total));
        rpos_ += total;

        if (hdr.masked) {
            ws_apply_mask(payload.data(), payload.size(), hdr.mask_key);
        }

        const bool is_control = (hdr.opcode & 0x08) != 0;
        if (is_control) {
            switch (hdr.opcode) {
                case kWsOpPing: {
                    if (payload.size() > 125) {
                        throw std::runtime_error("Protocol error: ping payload too large");
                    }
                    out_control_replies.push_back(encode_control(kWsOpPong, payload));
                    break;
                }
                case kWsOpPong:
                    break;
                case kWsOpClose:
                    out_control_replies.push_back(encode_control(kWsOpClose, payload));
                    closed_ = true;
                    out_closed = true;
                    return;
                default:
                    throw std::runtime_error("Protocol error: unknown control opcode " +
                                             std::to_string(hdr.opcode));
            }
            continue;
        }

        // Data frame: Text (0x1), Binary (0x2), or Continuation (0x0).
        if (hdr.opcode == kWsOpContinuation) {
            if (!in_fragment_) {
                throw std::runtime_error(
                    "Protocol error: unexpected continuation frame");
            }
            if (fragment_buf_.size() + payload.size() > max_message_size_) {
                throw std::system_error(std::make_error_code(std::errc::message_size),
                                        "Message too long");
            }
            fragment_buf_.insert(fragment_buf_.end(), payload.begin(), payload.end());
            if (hdr.fin) {
                out_frames.push_back(WsMessage{fragment_opcode_, std::move(fragment_buf_)});
                fragment_buf_.clear();
                in_fragment_ = false;
                fragment_opcode_ = 0;
                return;
            }
        } else if (hdr.opcode == kWsOpText || hdr.opcode == kWsOpBinary) {
            if (in_fragment_) {
                throw std::runtime_error(
                    "Protocol error: new data frame started before previous finalized");
            }
            if (hdr.fin) {
                out_frames.push_back(WsMessage{hdr.opcode, std::move(payload)});
                return;
            } else {
                in_fragment_ = true;
                fragment_opcode_ = hdr.opcode;
                fragment_buf_ = std::move(payload);
            }
        } else {
            throw std::runtime_error("Protocol error: unknown data opcode " +
                                     std::to_string(hdr.opcode));
        }
    }
}

std::vector<uint8_t> WsFrameCodec::encode_frame(uint8_t opcode,
                                                const std::vector<uint8_t>& payload) const {
    return build_ws_frame(/*fin=*/true, opcode, payload.data(), payload.size(), !expect_mask_);
}

std::vector<uint8_t> WsFrameCodec::encode_control(uint8_t opcode,
                                                  const std::vector<uint8_t>& payload) const {
    if (payload.size() > 125) {
        throw std::invalid_argument("Control frame payload exceeds 125 bytes");
    }
    return build_ws_frame(/*fin=*/true, opcode, payload.data(), payload.size(), !expect_mask_);
}

// --- WsFramedStream ----------------------------------------------------------

WsFramedStream::WsFramedStream(int fd, SSL* ssl, bool is_client,
                               std::optional<ResolvedAddr> local_addr)
    : fd_(fd), ssl_(ssl), is_client_(is_client), local_addr_(std::move(local_addr)) {
    codec_.set_expect_mask(!is_client_);
}

WsFramedStream::~WsFramedStream() {
    close_socket_only();
}

WsFramedStream::WsFramedStream(WsFramedStream&& other) noexcept
    : fd_(other.fd_),
      ssl_(other.ssl_),
      is_client_(other.is_client_),
      local_addr_(std::move(other.local_addr_)),
      encrypt_key_(std::move(other.encrypt_key_)),
      decrypt_key_(std::move(other.decrypt_key_)),
      encrypt_out_seq_(other.encrypt_out_seq_),
      encrypt_in_seq_(other.encrypt_in_seq_),
      send_timeout_ms_(other.send_timeout_ms_),
      codec_(std::move(other.codec_)),
      pending_control_replies_(std::move(other.pending_control_replies_)),
      ready_frames_(std::move(other.ready_frames_)),
      ready_index_(other.ready_index_),
      peer_closed_(other.peer_closed_) {
    other.fd_ = -1;
    other.ssl_ = nullptr;
}

WsFramedStream& WsFramedStream::operator=(WsFramedStream&& other) noexcept {
    if (this != &other) {
        close_socket_only();
        fd_ = other.fd_;
        ssl_ = other.ssl_;
        is_client_ = other.is_client_;
        local_addr_ = std::move(other.local_addr_);
        encrypt_key_ = std::move(other.encrypt_key_);
        decrypt_key_ = std::move(other.decrypt_key_);
        encrypt_out_seq_ = other.encrypt_out_seq_;
        encrypt_in_seq_ = other.encrypt_in_seq_;
        send_timeout_ms_ = other.send_timeout_ms_;
        codec_ = std::move(other.codec_);
        pending_control_replies_ = std::move(other.pending_control_replies_);
        ready_frames_ = std::move(other.ready_frames_);
        ready_index_ = other.ready_index_;
        peer_closed_ = other.peer_closed_;
        other.fd_ = -1;
        other.ssl_ = nullptr;
    }
    return *this;
}

void WsFramedStream::close_socket_only() {
    if (ssl_ != nullptr) {
        SSL_free(ssl_);
        ssl_ = nullptr;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

void WsFramedStream::close() {
    if (fd_ >= 0 && !peer_closed_) {
        try {
            const std::vector<uint8_t> payload = {0x03, 0xE8};  // 1000 Normal Closure
            const auto frame = codec_.encode_control(kWsOpClose, payload);
            (void)raw_write_all(frame.data(), frame.size(), 2000);
        } catch (...) {
        }
    }
    peer_closed_ = true;
    close_socket_only();
}

void WsFramedStream::set_raw() {
    encrypt_key_.reset();
    decrypt_key_.reset();
    encrypt_out_seq_ = 0;
    encrypt_in_seq_ = 0;
}

void WsFramedStream::set_max_packet_length(size_t n) {
    codec_.set_max_packet_length(n);
}

void WsFramedStream::set_key(const std::vector<uint8_t>& key) {
    if (key.size() != crypto::kSecretBoxKeyBytes) {
        throw std::invalid_argument("secretbox key must be 32 bytes");
    }
    encrypt_key_ = key;
    decrypt_key_ = key;
    encrypt_out_seq_ = 0;
    encrypt_in_seq_ = 0;
}

void WsFramedStream::set_key(const std::array<uint8_t, 32>& key) {
    encrypt_key_ = std::vector<uint8_t>(key.begin(), key.end());
    decrypt_key_ = encrypt_key_;
    encrypt_out_seq_ = 0;
    encrypt_in_seq_ = 0;
}

void WsFramedStream::set_key_split(const std::vector<uint8_t>& key, bool is_initiator,
                                   const KxTranscript& transcript) {
    const auto split = StreamEncrypt::new_split(key, is_initiator, transcript);
    encrypt_key_ = std::vector<uint8_t>(split.send_key.begin(), split.send_key.end());
    decrypt_key_ = std::vector<uint8_t>(split.recv_key->begin(), split.recv_key->end());
    encrypt_out_seq_ = 0;
    encrypt_in_seq_ = 0;
}

std::optional<ResolvedAddr> WsFramedStream::local_addr() const {
    if (local_addr_.has_value()) return local_addr_;
    if (fd_ < 0) return std::nullopt;
    sockaddr_storage ss{};
    socklen_t len = sizeof(ss);
    if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&ss), &len) != 0) {
        return std::nullopt;
    }
    return sockaddr_to_resolved(reinterpret_cast<const sockaddr*>(&ss));
}

std::optional<ResolvedAddr> WsFramedStream::peer_addr() const {
    if (fd_ < 0) return std::nullopt;
    sockaddr_storage ss{};
    socklen_t len = sizeof(ss);
    if (::getpeername(fd_, reinterpret_cast<sockaddr*>(&ss), &len) != 0) {
        return std::nullopt;
    }
    return sockaddr_to_resolved(reinterpret_cast<const sockaddr*>(&ss));
}

bool WsFramedStream::wait_fd(short events, std::optional<uint64_t> timeout_ms) {
    if (fd_ < 0) return false;
    const int rc = poll_fd_deadline(fd_, events, timeout_ms);
    return rc > 0;
}

int WsFramedStream::raw_read(uint8_t* dst, size_t max_len, std::optional<uint64_t> timeout_ms,
                             bool nonblocking) {
    if (fd_ < 0) return 0;
    if (ssl_ != nullptr) {
        while (true) {
            ERR_clear_error();
            const int n = SSL_read(ssl_, dst, static_cast<int>(std::min<size_t>(max_len, INT_MAX)));
            if (n > 0) return n;
            const int err = SSL_get_error(ssl_, n);
            if (err == SSL_ERROR_ZERO_RETURN) {
                return 0;  // clean TLS shutdown
            }
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                const short ev = (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT;
                if (nonblocking) {
                    if (!wait_fd(ev, 0)) return -2;  // would block
                    continue;
                }
                if (!wait_fd(ev, timeout_ms)) return -2;
                continue;
            }
            if ((err == SSL_ERROR_SYSCALL) && (errno == EINTR || errno == EAGAIN)) {
                if (errno == EAGAIN) return -2;
                continue;
            }
            throw std::runtime_error("TLS read failed");
        }
    }

    while (true) {
        if (!nonblocking && timeout_ms.has_value()) {
            if (!wait_fd(POLLIN, timeout_ms)) return -2;
        }
        const ssize_t n = ::recv(fd_, dst, max_len, nonblocking ? MSG_DONTWAIT : 0);
        if (n >= 0) return static_cast<int>(n);
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return -2;
        throw std::runtime_error(std::string("socket read failed: ") + std::strerror(errno));
    }
}

bool WsFramedStream::raw_write_all(const uint8_t* src, size_t len, uint64_t timeout_ms) {
    if (fd_ < 0) return false;
    const bool has_deadline = timeout_ms > 0;
    const auto deadline = SteadyClock::now() + std::chrono::milliseconds(timeout_ms);

    size_t sent = 0;
    while (sent < len) {
        if (ssl_ != nullptr) {
            ERR_clear_error();
            const int n = SSL_write(ssl_, src + sent,
                                    static_cast<int>(std::min<size_t>(len - sent, INT_MAX)));
            if (n > 0) {
                sent += static_cast<size_t>(n);
                continue;
            }
            const int err = SSL_get_error(ssl_, n);
            short ev = 0;
            if (err == SSL_ERROR_WANT_READ) {
                ev = POLLIN;
            } else if (err == SSL_ERROR_WANT_WRITE) {
                ev = POLLOUT;
            } else {
                peer_closed_ = true;
                return false;
            }
            if (has_deadline) {
                if (poll_fd_until(fd_, ev, deadline) <= 0) return false;
            } else {
                const int prc = poll_fd_deadline(fd_, ev, std::nullopt);
                if (prc <= 0) return false;
            }
            continue;
        }

        const ssize_t n = ::send(fd_, src + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (has_deadline) {
                if (poll_fd_until(fd_, POLLOUT, deadline) <= 0) return false;
            } else {
                const int prc = poll_fd_deadline(fd_, POLLOUT, std::nullopt);
                if (prc <= 0) return false;
            }
            continue;
        }
        peer_closed_ = true;
        return false;
    }
    return true;
}

void WsFramedStream::send_control_reply(const std::vector<uint8_t>& frame) {
    if (fd_ < 0) return;
    (void)raw_write_all(frame.data(), frame.size(), send_timeout_ms_);
}

bool WsFramedStream::send_bytes(const std::vector<uint8_t>& bytes) {
    if (fd_ < 0 || peer_closed_) return false;
    std::vector<uint8_t> frame = codec_.encode_frame(kWsOpBinary, bytes);
    return raw_write_all(frame.data(), frame.size(), send_timeout_ms_);
}

bool WsFramedStream::send_raw(const std::vector<uint8_t>& msg) {
    if (!encrypt_key_.has_value()) {
        return send_bytes(msg);
    }
    const crypto::Nonce24 nonce = crypto::seq_nonce(encrypt_out_seq_++);
    const std::vector<uint8_t> encrypted =
        crypto::secretbox_seal(msg.data(), msg.size(), nonce, *encrypt_key_);
    return send_bytes(encrypted);
}

std::optional<std::vector<uint8_t>> WsFramedStream::next() {
    return next_impl(std::nullopt, /*nonblocking=*/false);
}

std::optional<std::vector<uint8_t>> WsFramedStream::next_timeout(uint64_t timeout_ms) {
    return next_impl(timeout_ms, /*nonblocking=*/false);
}

std::optional<std::vector<uint8_t>> WsFramedStream::try_next() {
    return next_impl(0, /*nonblocking=*/true);
}

std::optional<std::vector<uint8_t>> WsFramedStream::next_impl(
    std::optional<uint64_t> timeout_ms, bool nonblocking) {
    auto drain_ready = [&]() -> std::optional<std::vector<uint8_t>> {
        while (ready_index_ < ready_frames_.size()) {
            WsMessage msg = std::move(ready_frames_[ready_index_++]);
            if (ready_index_ == ready_frames_.size()) {
                ready_frames_.clear();
                ready_index_ = 0;
            }
            if (msg.opcode == kWsOpClose) {
                peer_closed_ = true;
                return std::nullopt;
            }
            if (msg.opcode == kWsOpText && encrypt_key_.has_value()) {
                throw std::system_error(
                    std::make_error_code(std::errc::invalid_argument),
                    "WebSocket text frame received after encryption was enabled");
            }
            if (encrypt_key_.has_value()) {
                const auto& rk = decrypt_key_.has_value() ? *decrypt_key_ : *encrypt_key_;
                const crypto::Nonce24 nonce = crypto::seq_nonce(encrypt_in_seq_++);
                msg.payload =
                    crypto::secretbox_open(msg.payload.data(), msg.payload.size(), nonce, rk);
            }
            return msg.payload;
        }
        return std::nullopt;
    };

    if (auto ready = drain_ready(); ready.has_value()) {
        return ready;
    }
    {
        bool buffered_closed = false;
        codec_.feed(nullptr, 0, ready_frames_, pending_control_replies_, buffered_closed);
        for (const auto& reply : pending_control_replies_) {
            send_control_reply(reply);
        }
        pending_control_replies_.clear();
        if (auto ready = drain_ready(); ready.has_value()) {
            return ready;
        }
        if (buffered_closed || codec_.closed()) {
            peer_closed_ = true;
            return std::nullopt;
        }
    }
    if (peer_closed_ || fd_ < 0) {
        return std::nullopt;
    }

    const bool has_timeout = timeout_ms.has_value();
    const auto deadline = has_timeout
                              ? SteadyClock::now() + std::chrono::milliseconds(*timeout_ms)
                              : SteadyClock::time_point::max();

    std::array<uint8_t, 16384> buf{};
    while (true) {
        std::optional<uint64_t> read_timeout;
        if (has_timeout) {
            const auto now = SteadyClock::now();
            if (now >= deadline) return std::nullopt;
            const auto rem =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            read_timeout = static_cast<uint64_t>(rem == 0 ? 1 : rem);
        }

        bool closed_now = false;
        const int n = raw_read(buf.data(), buf.size(), read_timeout, nonblocking);
        if (n == 0) {
            peer_closed_ = true;
            return std::nullopt;
        }
        if (n == -2) {
            // Would block / timed out.
            return std::nullopt;
        }

        codec_.feed(buf.data(), static_cast<size_t>(n), ready_frames_, pending_control_replies_,
                    closed_now);
        for (const auto& reply : pending_control_replies_) {
            send_control_reply(reply);
        }
        pending_control_replies_.clear();

        if (auto ready = drain_ready(); ready.has_value()) {
            return ready;
        }
        if (closed_now || codec_.closed()) {
            peer_closed_ = true;
            return std::nullopt;
        }
    }
}

// --- Client connection & handshakes -----------------------------------------

namespace {

bool is_tls_verification_failure(const std::string& msg) {
    return msg.find("certificate") != std::string::npos ||
           msg.find("verify") != std::string::npos || msg.find("self-signed") != std::string::npos ||
           msg.find("self signed") != std::string::npos;
}

}  // namespace

std::unique_ptr<WsFramedStream> WsFramedStream::connect_ex(
    const std::string& url, uint64_t timeout_ms, bool danger_accept_invalid_certs,
    const std::optional<Socks5Server>& proxy, bool allow_fallback_retry) {
    const ParsedWsUrl parsed = parse_ws_url(url);
    const std::string effective_url = (parsed.secure ? "wss://" : "ws://") + parsed.host_header +
                                      parsed.path_and_query;

    std::optional<Socks5Server> active_proxy = proxy;
    if (!active_proxy.has_value()) {
        active_proxy = Config2::get_socks();
    }

    const uint64_t budget = timeout_ms > 0 ? timeout_ms : kDefaultTimeoutMs;
    const auto deadline = SteadyClock::now() + std::chrono::milliseconds(budget);

    // Resolve cached TLS policy just like upstream tls.rs.
    const auto cached_danger = get_cached_tls_accept_invalid_cert(effective_url);
    bool effective_danger = danger_accept_invalid_certs;
    if (!parsed.secure) {
        effective_danger = false;
    } else if (cached_danger.has_value() && *cached_danger) {
        effective_danger = true;
    }

    try {
        int fd = -1;
        SSL* outer_ssl = nullptr;

        if (active_proxy.has_value() && !active_proxy->proxy.empty()) {
            const ProxyScheme scheme = ProxyScheme::parse(active_proxy->proxy);
            if (scheme.kind == ProxyKind::Socks5) {
                throw std::runtime_error(
                    "SOCKS5 proxy is not supported for WebSocket HTTP CONNECT tunnel");
            }
            ProxyTunnel tunnel =
                connect_http_connect_proxy(scheme, parsed.host, parsed.port, std::nullopt, budget);
            fd = tunnel.fd;
            outer_ssl = tunnel.outer_ssl;
        } else {
            fd = connect_tcp_raw(parsed.host, parsed.port, std::nullopt, budget);
        }

        std::optional<ResolvedAddr> laddr;
        sockaddr_storage ss{};
        socklen_t slen = sizeof(ss);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&ss), &slen) == 0) {
            laddr = sockaddr_to_resolved(reinterpret_cast<const sockaddr*>(&ss));
        }

        SSL* ssl = nullptr;
        tls_verifier::ClientConfig client_cfg =
            tls_verifier::ClientConfig::create(effective_danger);
        try {
            if (parsed.secure) {
                ssl = create_tls_client(fd, parsed.host, client_cfg, deadline);
            }

            auto stream = std::unique_ptr<WsFramedStream>(
                new WsFramedStream(fd, ssl, /*is_client=*/true, laddr));
            // Ownership of fd and ssl has transferred to `stream`.
            fd = -1;
            ssl = nullptr;
            stream->send_timeout_ms_ = budget;
            stream->perform_client_handshake(parsed, budget);

            // Any outer HTTPS proxy SSL was only used for the CONNECT tunnel itself;
            // after CONNECT succeeded the inner stream owns `fd` and its own `ssl`.
            if (outer_ssl != nullptr) {
                SSL_free(outer_ssl);
                outer_ssl = nullptr;
            }
            if (parsed.secure) {
                upsert_tls_cache(effective_url, TlsType::Rustls, effective_danger);
            }
            return stream;
        } catch (...) {
            if (ssl != nullptr) SSL_free(ssl);
            if (outer_ssl != nullptr) SSL_free(outer_ssl);
            if (fd >= 0) ::close(fd);
            throw;
        }
    } catch (const std::exception& e) {
        if (allow_fallback_retry && parsed.secure && !effective_danger &&
            Config2::get_bool_option(config::keys::OPTION_ALLOW_INSECURE_TLS_FALLBACK) &&
            is_tls_verification_failure(e.what())) {
            return connect_ex(url, timeout_ms, /*danger_accept_invalid_certs=*/true, proxy,
                              /*allow_fallback_retry=*/false);
        }
        throw std::runtime_error("WebSocket error while connecting to " + url + ": " + e.what());
    }
}

WsFramedStream WsFramedStream::connect(const std::string& url, uint64_t timeout_ms,
                                       bool danger_accept_invalid_certs,
                                       std::optional<Socks5Server> proxy) {
    auto ptr = connect_ex(url, timeout_ms, danger_accept_invalid_certs, proxy,
                          /*allow_fallback_retry=*/true);
    return std::move(*ptr);
}

void WsFramedStream::perform_client_handshake(const ParsedWsUrl& parsed, uint64_t timeout_ms) {
    const std::string ws_key = random_ws_key();
    const std::string expected_accept = compute_ws_accept_key(ws_key);

    std::string req = "GET " + parsed.path_and_query + " HTTP/1.1\r\n";
    req += "Host: " + parsed.host_header + "\r\n";
    req += "Upgrade: websocket\r\n";
    req += "Connection: Upgrade\r\n";
    req += "Sec-WebSocket-Key: " + ws_key + "\r\n";
    req += "Sec-WebSocket-Version: 13\r\n";
    req += "\r\n";

    if (!raw_write_all(reinterpret_cast<const uint8_t*>(req.data()), req.size(), timeout_ms)) {
        throw std::runtime_error("Failed to send WebSocket upgrade request");
    }

    const auto deadline = SteadyClock::now() + std::chrono::milliseconds(timeout_ms);
    std::string head;
    head.reserve(512);
    std::array<uint8_t, 1> ch{};
    while (head.size() < 16384) {
        const int n = raw_read(ch.data(), 1, timeout_ms, /*nonblocking=*/false);
        if (n == 0) {
            throw std::runtime_error("Connection closed during WebSocket handshake");
        }
        if (n < 0) {
            if (SteadyClock::now() >= deadline) {
                throw std::system_error(std::make_error_code(std::errc::timed_out),
                                        "WebSocket handshake timed out");
            }
            continue;
        }
        head.push_back(static_cast<char>(ch[0]));
        if (head.size() >= 4 && head.compare(head.size() - 4, 4, "\r\n\r\n") == 0) {
            break;
        }
    }
    if (head.size() < 4 || head.compare(head.size() - 4, 4, "\r\n\r\n") != 0) {
        throw std::runtime_error("WebSocket handshake response header too large");
    }

    const HttpHeaders hdr = parse_http_response(head);
    if (hdr.status_code != 101) {
        throw std::runtime_error("WebSocket handshake failed with HTTP status " +
                                 std::to_string(hdr.status_code));
    }
    const auto upgrade = hdr.get("upgrade");
    const auto connection = hdr.get("connection");
    const auto accept = hdr.get("sec-websocket-accept");
    if (!upgrade.has_value() || !contains_token_ci(*upgrade, "websocket")) {
        throw std::runtime_error("WebSocket handshake missing Upgrade: websocket");
    }
    if (!connection.has_value() || !contains_token_ci(*connection, "upgrade")) {
        throw std::runtime_error("WebSocket handshake missing Connection: Upgrade");
    }
    if (!accept.has_value() || trim_ascii(*accept) != expected_accept) {
        throw std::runtime_error("WebSocket handshake invalid Sec-WebSocket-Accept");
    }
}

WsFramedStream WsFramedStream::accept_from_fd(int fd, SSL* ssl, uint64_t timeout_ms) {
    if (fd < 0) {
        throw std::invalid_argument("accept_from_fd: invalid fd");
    }
    set_tcp_nodelay(fd);
    std::optional<ResolvedAddr> laddr;
    sockaddr_storage ss{};
    socklen_t slen = sizeof(ss);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&ss), &slen) == 0) {
        laddr = sockaddr_to_resolved(reinterpret_cast<const sockaddr*>(&ss));
    }
    auto stream = std::unique_ptr<WsFramedStream>(
        new WsFramedStream(fd, ssl, /*is_client=*/false, laddr));
    stream->send_timeout_ms_ = timeout_ms > 0 ? timeout_ms : kDefaultTimeoutMs;
    try {
        stream->perform_server_handshake(timeout_ms);
    } catch (...) {
        // Ensure SSL and fd are cleaned up on handshake failure.
        stream->close_socket_only();
        throw;
    }
    return std::move(*stream);
}

void WsFramedStream::perform_server_handshake(uint64_t timeout_ms) {
    if (ssl_ != nullptr) {
        const uint64_t eff = timeout_ms > 0 ? timeout_ms : kDefaultTimeoutMs;
        const auto deadline = SteadyClock::now() + std::chrono::milliseconds(eff);
        SSL_set_accept_state(ssl_);
        ssl_do_handshake(ssl_, /*is_client=*/false, deadline);
    }

    const uint64_t eff = timeout_ms > 0 ? timeout_ms : kDefaultTimeoutMs;
    std::string head;
    head.reserve(512);
    std::array<uint8_t, 1> ch{};
    const auto deadline = SteadyClock::now() + std::chrono::milliseconds(eff);
    while (head.size() < 16384) {
        const int n = raw_read(ch.data(), 1, eff, /*nonblocking=*/false);
        if (n == 0) {
            throw std::runtime_error("Connection closed during WebSocket server handshake");
        }
        if (n < 0) {
            if (SteadyClock::now() >= deadline) {
                throw std::system_error(std::make_error_code(std::errc::timed_out),
                                        "WebSocket server handshake timed out");
            }
            continue;
        }
        head.push_back(static_cast<char>(ch[0]));
        if (head.size() >= 4 && head.compare(head.size() - 4, 4, "\r\n\r\n") == 0) {
            break;
        }
    }
    if (head.size() < 4 || head.compare(head.size() - 4, 4, "\r\n\r\n") != 0) {
        throw std::runtime_error("WebSocket client request header too large");
    }

    // Parse request line.
    const size_t eol = head.find("\r\n");
    const std::string req_line = eol == std::string::npos ? head : head.substr(0, eol);
    const bool starts_get = req_line.rfind("GET ", 0) == 0;
    const bool has_http11 = req_line.find(" HTTP/1.1") != std::string::npos ||
                            req_line.find(" HTTP/1.0") != std::string::npos;
    if (!starts_get || !has_http11) {
        const std::string bad = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
        (void)raw_write_all(reinterpret_cast<const uint8_t*>(bad.data()), bad.size(), eff);
        throw std::runtime_error("Invalid WebSocket upgrade request line: " + req_line);
    }

    const HttpHeaders hdr = parse_http_response("HTTP/1.1 101 Switching Protocols\r\n" +
                                                head.substr(eol == std::string::npos ? head.size() : eol + 2));
    const auto upgrade = hdr.get("upgrade");
    const auto connection = hdr.get("connection");
    const auto key = hdr.get("sec-websocket-key");
    const auto version = hdr.get("sec-websocket-version");

    if (!upgrade.has_value() || !contains_token_ci(*upgrade, "websocket") ||
        !connection.has_value() || !contains_token_ci(*connection, "upgrade") ||
        !key.has_value() || trim_ascii(*key).empty() || !version.has_value() ||
        trim_ascii(*version) != "13") {
        const std::string bad = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
        (void)raw_write_all(reinterpret_cast<const uint8_t*>(bad.data()), bad.size(), eff);
        throw std::runtime_error("Invalid WebSocket upgrade headers");
    }

    const std::string accept = compute_ws_accept_key(trim_ascii(*key));
    std::string resp = "HTTP/1.1 101 Switching Protocols\r\n";
    resp += "Upgrade: websocket\r\n";
    resp += "Connection: Upgrade\r\n";
    resp += "Sec-WebSocket-Accept: " + accept + "\r\n";
    resp += "\r\n";
    if (!raw_write_all(reinterpret_cast<const uint8_t*>(resp.data()), resp.size(), eff)) {
        throw std::runtime_error("Failed to send WebSocket 101 Switching Protocols");
    }
}

// --- WsListener --------------------------------------------------------------

WsListener::WsListener(int fd, SSL_CTX* server_ssl_ctx) : fd_(fd), server_ssl_ctx_(server_ssl_ctx) {
    if (server_ssl_ctx_ != nullptr) {
        SSL_CTX_up_ref(server_ssl_ctx_);
    }
}

WsListener::~WsListener() {
    if (server_ssl_ctx_ != nullptr) {
        SSL_CTX_free(server_ssl_ctx_);
        server_ssl_ctx_ = nullptr;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

WsListener::WsListener(WsListener&& other) noexcept
    : fd_(other.fd_), server_ssl_ctx_(other.server_ssl_ctx_) {
    other.fd_ = -1;
    other.server_ssl_ctx_ = nullptr;
}

WsListener& WsListener::operator=(WsListener&& other) noexcept {
    if (this != &other) {
        if (server_ssl_ctx_ != nullptr) SSL_CTX_free(server_ssl_ctx_);
        if (fd_ >= 0) ::close(fd_);
        fd_ = other.fd_;
        server_ssl_ctx_ = other.server_ssl_ctx_;
        other.fd_ = -1;
        other.server_ssl_ctx_ = nullptr;
    }
    return *this;
}

std::optional<WsListener> WsListener::bind(const std::string& addr, SSL_CTX* server_ssl_ctx) {
    ResolvedAddr resolved;
    try {
        resolved = to_socket_addr(addr);
    } catch (...) {
        return std::nullopt;
    }
    int fd = -1;
    try {
        fd = new_socket(resolved, /*tcp=*/true, /*reuse=*/true);
    } catch (...) {
        return std::nullopt;
    }
    if (::listen(fd, TcpFramedStream::kDefaultBacklog) != 0) {
        ::close(fd);
        return std::nullopt;
    }
    return WsListener(fd, server_ssl_ctx);
}

std::optional<ResolvedAddr> WsListener::local_addr() const {
    if (fd_ < 0) return std::nullopt;
    sockaddr_storage ss{};
    socklen_t len = sizeof(ss);
    if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&ss), &len) != 0) {
        return std::nullopt;
    }
    return sockaddr_to_resolved(reinterpret_cast<const sockaddr*>(&ss));
}

std::optional<WsFramedStream> WsListener::accept(uint64_t timeout_ms) {
    if (fd_ < 0) return std::nullopt;
    const std::optional<uint64_t> wait_ms =
        timeout_ms == 0 ? std::nullopt : std::optional<uint64_t>(timeout_ms);
    if (poll_fd_deadline(fd_, POLLIN, wait_ms) <= 0) {
        return std::nullopt;
    }
    int cfd = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
    if (cfd < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return std::nullopt;
        return std::nullopt;
    }
    set_tcp_nodelay(cfd);

    SSL* ssl = nullptr;
    if (server_ssl_ctx_ != nullptr) {
        ssl = SSL_new(server_ssl_ctx_);
        if (ssl == nullptr) {
            ::close(cfd);
            return std::nullopt;
        }
        if (SSL_set_fd(ssl, cfd) != 1) {
            SSL_free(ssl);
            ::close(cfd);
            return std::nullopt;
        }
    }
    try {
        const uint64_t hs_timeout =
            timeout_ms > 0 ? timeout_ms : WsFramedStream::kDefaultTimeoutMs;
        return WsFramedStream::accept_from_fd(cfd, ssl, hs_timeout);
    } catch (...) {
        if (ssl != nullptr) {
            // accept_from_fd may have already freed ssl on failure; only close cfd
            // if accept_from_fd failed before taking ownership. To avoid double-free,
            // SSL_set_fd + accept_from_fd takes ownership once inside accept_from_fd.
        }
        return std::nullopt;
    }
}

}  // namespace hbb_common
