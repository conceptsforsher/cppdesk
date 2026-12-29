// SPDX-License-Identifier: AGPL-3.0-only
// proxy.hpp — translation of modern libs/hbb_common/src/proxy.rs (parsing).
//
// Ported: Auth (Basic), ProxyScheme (http/https/socks5), URL -> scheme parsing
// with default ports, domain/host:port helpers. Deferred: HTTP CONNECT tunnel
// handshake and TLS wrapping, which arrive with the transport integration.
#pragma once

#include <hbb_common/lib.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace hbb_common {

struct Auth {
    std::string user_name;
    std::string password;

    std::string get_basic_authorization() const;
    std::string get_proxy_authorization() const;
    bool operator==(const Auth&) const = default;
};

enum class ProxyKind { Http, Https, Socks5 };

struct ProxyScheme {
    ProxyKind kind = ProxyKind::Http;
    std::string host;      // http/https authority or socks host
    SocketAddr addr{};     // socks5 resolved address
    std::optional<Auth> auth;
    bool remote_dns = false;

    static ProxyScheme http(const std::string& host);
    static ProxyScheme https(const std::string& host);
    static ProxyScheme socks5(const SocketAddr& addr);

    // "socks5://host:port", "http://user:pass@host:port", or a bare
    // "host:port" (treated as socks5). Throws std::runtime_error.
    static ProxyScheme parse(const std::string& url);

    std::string get_domain() const;
    std::string get_host_and_port() const;  // default 80/443/1080

    bool operator==(const ProxyScheme&) const = default;
};

}  // namespace hbb_common
