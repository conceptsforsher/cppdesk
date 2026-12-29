// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/proxy.hpp>

#include <arpa/inet.h>
#include <sodium.h>

#include <cstring>
#include <stdexcept>
#include <string>

namespace hbb_common {
namespace {

std::string base64(const std::string& in) {
    const size_t len = sodium_base64_encoded_len(in.size(), sodium_base64_VARIANT_ORIGINAL);
    std::string out(len, '\0');
    sodium_bin2base64(out.data(), out.size(),
                      reinterpret_cast<const unsigned char*>(in.data()), in.size(),
                      sodium_base64_VARIANT_ORIGINAL);
    const size_t nul = out.find('\0');
    if (nul != std::string::npos) out.resize(nul);
    return out;
}

int32_t parse_port(const std::string& s) {
    if (s.empty() || s.size() > 5) return -1;
    int32_t v = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return -1;
        v = v * 10 + (c - '0');
    }
    return v <= 65535 ? v : -1;
}

// Split "host[:port]" / "[v6][:port]"; host keeps brackets for IPv6.
void split_authority(const std::string& authority, std::string& host, int32_t& port) {
    port = -1;
    if (!authority.empty() && authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string::npos) {
            host = authority;
            return;
        }
        host = authority.substr(0, close + 1);
        if (close + 1 < authority.size() && authority[close + 1] == ':') {
            port = parse_port(authority.substr(close + 2));
        }
        return;
    }
    const size_t colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(':') == colon) {
        host = authority.substr(0, colon);
        port = parse_port(authority.substr(colon + 1));
        return;
    }
    host = authority;
}

std::string strip_brackets(const std::string& host) {
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
        return host.substr(1, host.size() - 2);
    }
    return host;
}

int32_t default_port(ProxyKind kind) {
    switch (kind) {
        case ProxyKind::Http: return 80;
        case ProxyKind::Https: return 443;
        case ProxyKind::Socks5: return 1080;
    }
    return 80;
}

SocketAddr to_socket(const ResolvedAddr& r) {
    SocketAddr a;
    a.is_v6 = r.family == AF_INET6;
    a.port = r.port;
    ::inet_pton(r.family, r.ip.c_str(), a.ip.data());
    return a;
}

}  // namespace

std::string Auth::get_basic_authorization() const {
    return base64(user_name + ":" + password);
}

std::string Auth::get_proxy_authorization() const {
    return "Proxy-Authorization: Basic " + get_basic_authorization() + "\r\n";
}

ProxyScheme ProxyScheme::http(const std::string& host) {
    ProxyScheme p;
    p.kind = ProxyKind::Http;
    p.host = host;
    return p;
}

ProxyScheme ProxyScheme::https(const std::string& host) {
    ProxyScheme p;
    p.kind = ProxyKind::Https;
    p.host = host;
    return p;
}

ProxyScheme ProxyScheme::socks5(const SocketAddr& addr) {
    ProxyScheme p;
    p.kind = ProxyKind::Socks5;
    p.addr = addr;
    return p;
}

ProxyScheme ProxyScheme::parse(const std::string& url) {
    std::string scheme;
    std::string rest;
    const size_t sep = url.find("://");
    if (sep == std::string::npos) {
        scheme = "socks5";
        rest = url;
    } else {
        scheme = url.substr(0, sep);
        rest = url.substr(sep + 3);
    }
    const size_t end = rest.find_first_of("/?");
    std::string authority = rest.substr(0, end);

    std::optional<Auth> auth;
    const size_t at = authority.rfind('@');
    if (at != std::string::npos) {
        const std::string userinfo = authority.substr(0, at);
        authority = authority.substr(at + 1);
        const size_t colon = userinfo.find(':');
        Auth a;
        if (colon == std::string::npos) {
            a.user_name = userinfo;
        } else {
            a.user_name = userinfo.substr(0, colon);
            a.password = userinfo.substr(colon + 1);
        }
        auth = std::move(a);
    }

    ProxyScheme out;
    out.auth = std::move(auth);
    if (scheme == "http" || scheme == "https") {
        out.kind = scheme == "http" ? ProxyKind::Http : ProxyKind::Https;
        out.host = authority;
        return out;
    }
    if (scheme != "socks5") {
        throw std::runtime_error("The url is error: " + scheme);
    }
    std::string host;
    int32_t port = -1;
    split_authority(authority, host, port);
    if (port < 0) port = default_port(ProxyKind::Socks5);
    out.kind = ProxyKind::Socks5;
    out.host = host;
    out.addr = to_socket(to_socket_addr(strip_brackets(host) + ":" + std::to_string(port)));
    return out;
}

std::string ProxyScheme::get_domain() const {
    if (kind == ProxyKind::Socks5) {
        char buf[INET6_ADDRSTRLEN] = {};
        inet_ntop(addr.is_v6 ? AF_INET6 : AF_INET, addr.ip.data(), buf, sizeof buf);
        return buf;
    }
    std::string host;
    int32_t port = -1;
    split_authority(this->host, host, port);
    return strip_brackets(host);
}

std::string ProxyScheme::get_host_and_port() const {
    if (kind == ProxyKind::Socks5) {
        char buf[INET6_ADDRSTRLEN] = {};
        inet_ntop(addr.is_v6 ? AF_INET6 : AF_INET, addr.ip.data(), buf, sizeof buf);
        return std::string(addr.is_v6 ? "[" : "") + buf + (addr.is_v6 ? "]" : "") + ":" +
               std::to_string(addr.port);
    }
    std::string host;
    int32_t port = -1;
    split_authority(this->host, host, port);
    if (port < 0) port = default_port(kind);
    return host + ":" + std::to_string(port);
}

}  // namespace hbb_common
