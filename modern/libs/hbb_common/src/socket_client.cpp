// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/socket_client.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/lib.hpp>

#include <cctype>
#include <stdexcept>

namespace hbb_common {
namespace {

bool parse_port(const std::string& s, int32_t& out) {
    if (s.empty() || s.size() > 5) return false;
    int32_t v = 0;
    for (const char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

// Split "host:port" / "[v6]:port" at the last colon when the prefix is v6.
bool split_port(const std::string& host, std::string& head, int32_t& port) {
    const size_t pos = host.rfind(':');
    if (pos == std::string::npos || pos + 1 >= host.size()) return false;
    if (!parse_port(host.substr(pos + 1), port) || port <= 0) return false;
    head = host.substr(0, pos);
    return true;
}

}  // namespace

std::string check_port(const std::string& host, int32_t port) {
    if (is_ipv6_str(host)) {
        if (!host.empty() && host.front() == '[') return host;
        return "[" + host + "]:" + std::to_string(port);
    }
    if (host.find(':') == std::string::npos) {
        return host + ":" + std::to_string(port);
    }
    return host;
}

std::string increase_port(const std::string& host, int32_t offset) {
    int32_t port = 0;
    if (is_ipv6_str(host)) {
        if (!host.empty() && host.front() == '[') {
            const size_t pos = host.find("]:");
            if (pos != std::string::npos) {
                const std::string p = host.substr(pos + 2);
                if (parse_port(p, port) && port > 0) {
                    return host.substr(0, pos + 2) + std::to_string(port + offset);
                }
            }
        }
    } else if (host.find(':') != std::string::npos) {
        // Only "host:port" (a single colon); bare IPv6 stays unchanged.
        size_t count = 0;
        for (const char c : host) count += c == ':';
        if (count == 1) {
            std::string head;
            if (split_port(host, head, port)) {
                return head + ":" + std::to_string(port + offset);
            }
        }
    }
    return host;
}

std::optional<std::pair<std::string, int32_t>> split_host_port(const std::string& host) {
    int32_t port = 0;
    if (is_ipv6_str(host)) {
        if (!host.empty() && host.front() == '[') {
            const size_t pos = host.find("]:");
            if (pos != std::string::npos) {
                const std::string p = host.substr(pos + 2);
                if (parse_port(p, port) && port > 0) {
                    return std::make_pair(host.substr(0, pos + 1), port);
                }
            }
        }
    } else if (host.find(':') != std::string::npos) {
        size_t count = 0;
        for (const char c : host) count += c == ':';
        if (count == 1) {
            std::string head;
            if (split_port(host, head, port)) {
                return std::make_pair(head, port);
            }
        }
    }
    return std::nullopt;
}

std::string test_if_valid_server(const std::string& host, bool test_with_proxy) {
    const std::string target = check_port(host, 0);
    if (test_with_proxy && Config2::get_network_type() == NetworkType::ProxySocks) {
        return test_if_valid_server_for_proxy_(target);
    }
    try {
        (void)to_socket_addr(target);
        return "";
    } catch (const std::exception& e) {
        return e.what();
    }
}

std::string test_if_valid_server_for_proxy_(const std::string& host) {
    // SOCKS accepts names; require a non-empty host and a 0..65535 port.
    const size_t pos = host.rfind(':');
    if (pos == std::string::npos || pos == 0 || pos + 1 >= host.size()) {
        return "Target parse error";
    }
    int32_t port = 0;
    if (!parse_port(host.substr(pos + 1), port) || port > 65535) {
        return "Target parse error";
    }
    return "";
}

std::string ipv4_to_ipv6(const std::string& addr, bool ipv4) {
    if (!ipv4 && is_ipv4_str(addr)) {
        const size_t colon = addr.find(':');
        const std::string ip = colon == std::string::npos ? addr : addr.substr(0, colon);
        const std::string rest = colon == std::string::npos ? "" : addr.substr(colon);
        return ip + ".nip.io" + rest;
    }
    return addr;
}

}  // namespace hbb_common
