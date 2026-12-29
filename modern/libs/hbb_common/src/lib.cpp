// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/lib.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <regex>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace hbb_common {
namespace {

bool is_loopback_v6(const std::array<uint8_t, 16>& ip) {
    for (size_t i = 0; i < 15; ++i) {
        if (ip[i] != 0) return false;
    }
    return ip[15] == 1;
}

std::chrono::system_clock::time_point from_stat_timespec(const struct timespec& ts) {
    const auto dur = std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec);
    return std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(dur));
}

// Rust's `parse::<i64>()` / `parse::<u16>()` reject trailing junk; std::stoll
// does not, so check the whole token.
std::optional<int64_t> parse_i64_strict(const std::string& s) {
    if (s.empty()) return std::nullopt;
    size_t i = 0;
    if (s[0] == '-' || s[0] == '+') ++i;
    if (i == s.size()) return std::nullopt;
    for (size_t j = i; j < s.size(); ++j) {
        if (!std::isdigit(static_cast<unsigned char>(s[j]))) return std::nullopt;
    }
    try {
        return static_cast<int64_t>(std::stoll(s));
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<uint16_t> parse_port_strict(const std::string& s) {
    const auto v = parse_i64_strict(s);
    if (!v || *v < 0 || *v > 65535) return std::nullopt;
    return static_cast<uint16_t>(*v);
}

}  // namespace

void sleep(float sec) {
    if (sec <= 0.0f) return;
    std::this_thread::sleep_for(std::chrono::duration<float>(sec));
}

std::string to_string(const SocketAddr& addr) {
    char buf[INET6_ADDRSTRLEN] = {};
    if (addr.is_v6) {
        inet_ntop(AF_INET6, addr.ip.data(), buf, sizeof buf);
        return std::string("[") + buf + "]:" + std::to_string(addr.port);
    }
    inet_ntop(AF_INET, addr.ip.data(), buf, sizeof buf);
    return std::string(buf) + ":" + std::to_string(addr.port);
}

std::optional<SocketAddr> parse_socket_addr(const std::string& s) {
    SocketAddr out;
    if (!s.empty() && s.front() == '[') {
        const size_t close = s.find(']');
        if (close == std::string::npos || close + 1 >= s.size() || s[close + 1] != ':') {
            return std::nullopt;
        }
        const std::string host = s.substr(1, close - 1);
        if (inet_pton(AF_INET6, host.c_str(), out.ip.data()) != 1) return std::nullopt;
        out.is_v6 = true;
        const auto port = parse_port_strict(s.substr(close + 2));
        if (!port) return std::nullopt;
        out.port = *port;
        return out;
    }
    const size_t colon = s.rfind(':');
    if (colon == std::string::npos) return std::nullopt;
    const std::string host = s.substr(0, colon);
    if (inet_pton(AF_INET, host.c_str(), out.ip.data()) != 1) return std::nullopt;
    const auto port = parse_port_strict(s.substr(colon + 1));
    if (!port) return std::nullopt;
    out.port = *port;
    return out;
}

SocketAddr try_into_v4(const SocketAddr& addr) {
    if (!addr.is_v6 || is_loopback_v6(addr.ip)) return addr;
    // Ipv6Addr::to_ipv4(): ::a.b.c.d and ::ffff:a.b.c.d.
    for (size_t i = 0; i < 10; ++i) {
        if (addr.ip[i] != 0) return addr;
    }
    const bool compatible = addr.ip[10] == 0 && addr.ip[11] == 0;
    const bool mapped = addr.ip[10] == 0xFF && addr.ip[11] == 0xFF;
    if (!compatible && !mapped) return addr;
    SocketAddr v4;
    std::copy(addr.ip.begin() + 12, addr.ip.end(), v4.ip.begin());
    v4.port = addr.port;
    return v4;
}

std::vector<uint8_t> AddrMangle::encode(const SocketAddr& input) {
    const SocketAddr addr = try_into_v4(input);
    if (!addr.is_v6) {
        const uint32_t ip = static_cast<uint32_t>(addr.ip[0]) |
                            (static_cast<uint32_t>(addr.ip[1]) << 8) |
                            (static_cast<uint32_t>(addr.ip[2]) << 16) |
                            (static_cast<uint32_t>(addr.ip[3]) << 24);
        const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count();
        const uint32_t tm = static_cast<uint32_t>(micros);
        const unsigned __int128 v =
            (static_cast<unsigned __int128>(static_cast<uint32_t>(ip + tm)) << 49) |
            (static_cast<unsigned __int128>(tm) << 17) |
            static_cast<unsigned __int128>(static_cast<uint32_t>(addr.port) + (tm & 0xFFFF));
        uint8_t bytes[16] = {};
        for (int i = 0; i < 16; ++i) {
            bytes[i] = static_cast<uint8_t>(v >> (8 * i));
        }
        size_t n_padding = 0;
        for (int i = 15; i >= 0; --i) {
            if (bytes[i] == 0) {
                ++n_padding;
            } else {
                break;
            }
        }
        return std::vector<uint8_t>(bytes, bytes + (16 - n_padding));
    }
    std::vector<uint8_t> out(addr.ip.begin(), addr.ip.end());
    out.push_back(static_cast<uint8_t>(addr.port & 0xFF));
    out.push_back(static_cast<uint8_t>(addr.port >> 8));
    return out;
}

SocketAddr AddrMangle::decode(const std::vector<uint8_t>& bytes) {
    if (bytes.size() > 16) {
        if (bytes.size() != 18) {
            // Config::get_any_listen_addr(false) parity: zero address until the
            // config module lands (documented in MODERN.md).
            return SocketAddr{};
        }
        SocketAddr v6;
        v6.is_v6 = true;
        std::copy(bytes.begin(), bytes.begin() + 16, v6.ip.begin());
        v6.port = static_cast<uint16_t>(bytes[16] | (bytes[17] << 8));
        return v6;
    }
    std::array<uint8_t, 16> padded{};
    std::copy(bytes.begin(), bytes.end(), padded.begin());
    unsigned __int128 number = 0;
    for (int i = 0; i < 16; ++i) {
        number |= static_cast<unsigned __int128>(padded[i]) << (8 * i);
    }
    const uint32_t tm = static_cast<uint32_t>((number >> 17) & 0xFFFFFFFFu);
    const uint32_t ip = static_cast<uint32_t>((number >> 49) - tm);
    const uint16_t port =
        static_cast<uint16_t>(((number & 0xFFFFFF) - (tm & 0xFFFF)) & 0xFFFF);
    SocketAddr v4;
    v4.ip[0] = static_cast<uint8_t>(ip & 0xFF);
    v4.ip[1] = static_cast<uint8_t>((ip >> 8) & 0xFF);
    v4.ip[2] = static_cast<uint8_t>((ip >> 16) & 0xFF);
    v4.ip[3] = static_cast<uint8_t>((ip >> 24) & 0xFF);
    v4.port = port;
    return v4;
}

std::string get_version_from_url(const std::string& url) {
    const size_t n = url.size();
    const size_t dash = url.rfind('-');
    if (dash == std::string::npos) return "";
    const size_t dot = url.rfind('.');
    if (dot == std::string::npos) return "";
    const size_t a = n - 1 - dash;  // distance from the end, like the Rust code
    const size_t b = n - 1 - dot;
    if (a > b) {
        const std::string tail = url.substr(dot + 1);
        bool numeric = !tail.empty();
        for (const char c : tail) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                numeric = false;
                break;
            }
        }
        if (numeric) return url.substr(dash + 1);
        return url.substr(dash + 1, dot - dash - 1);
    }
    return url.substr(dash + 1);
}

int64_t get_version_number(const std::string& v) {
    const size_t dash = v.find('-');
    const std::string main = dash == std::string::npos ? v : v.substr(0, dash);
    int64_t n = 0;
    int64_t last = 0;
    size_t start = 0;
    while (true) {
        const size_t pos = main.find('.', start);
        const std::string part = pos == std::string::npos ? main.substr(start)
                                                           : main.substr(start, pos - start);
        const auto parsed = parse_i64_strict(part);
        last = parsed ? *parsed : 0;
        n = n * 1000 + last;
        if (pos == std::string::npos) break;
        start = pos + 1;
    }
    n -= last;
    n += last * 10;
    if (dash != std::string::npos) {
        const size_t dash2 = v.find('-', dash + 1);
        const std::string patch = v.substr(dash + 1, dash2 == std::string::npos
                                                        ? std::string::npos
                                                        : dash2 - dash - 1);
        const auto parsed = parse_i64_strict(patch);
        if (parsed) n += *parsed;
    }
    return n;
}

bool is_valid_custom_id(const std::string& id) {
    static const std::regex re(R"(^[a-zA-Z][\w-]{5,15}$)");
    return std::regex_match(id, re);
}

bool is_ipv4_str(const std::string& id) {
    static const std::regex re(
        R"(^(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\.(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\.(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\.(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)(:\d+)?$)");
    return std::regex_match(id, re);
}

bool is_ipv6_str(const std::string& id) {
    static const std::regex re(
        R"(^((([a-fA-F0-9]{1,4}:{1,2})+[a-fA-F0-9]{1,4})|(\[([a-fA-F0-9]{1,4}:{1,2})+[a-fA-F0-9]{1,4}\]:\d+))$)");
    return std::regex_match(id, re);
}

bool is_ip_str(const std::string& id) { return is_ipv4_str(id) || is_ipv6_str(id); }

bool is_domain_port_str(const std::string& id) {
    static const std::regex re(
        R"(^([a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?\.)+[a-z][a-z-]{0,61}[a-z]:\d{1,5}$)",
        std::regex::icase);
    return std::regex_match(id, re);
}

int64_t get_time() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

uint32_t time_based_rand() {
    const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    uint64_t x = static_cast<uint64_t>(nanos);
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return static_cast<uint32_t>(x % 32768);
}

std::chrono::system_clock::time_point get_modified_time(const std::filesystem::path& path) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return std::chrono::system_clock::time_point{};
#if defined(__APPLE__)
    return from_stat_timespec(st.st_mtimespec);
#else
    return from_stat_timespec(st.st_mtim);
#endif
}

std::chrono::system_clock::time_point get_created_time(const std::filesystem::path& path) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return std::chrono::system_clock::time_point{};
#if defined(__APPLE__)
    return from_stat_timespec(st.st_birthtimespec);
#else
    return from_stat_timespec(st.st_ctim);
#endif
}

std::chrono::system_clock::time_point get_exe_time() {
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) return std::chrono::system_clock::time_point{};
    const auto m = get_modified_time(exe);
    const auto c = get_created_time(exe);
    return m > c ? m : c;
}

std::string get_uuid() {
    for (const char* path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
        std::ifstream f(path);
        if (!f) continue;
        std::string line;
        std::getline(f, line);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r' ||
                                 line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        if (!line.empty()) return line;
    }
    return "";
}

void init_log(bool is_async, const std::string& name) {
    (void)is_async;
    (void)name;
    // flexi_logger/env_logger are not ported yet (see MODERN.md).
}

ResolvedAddr to_socket_addr(const std::string& host) {
    const size_t colon = host.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= host.size()) {
        throw std::runtime_error("Failed to solve " + host);
    }
    const std::string node = host.substr(0, colon);
    const std::string service = host.substr(colon + 1);
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* list = nullptr;
    if (::getaddrinfo(node.c_str(), service.c_str(), &hints, &list) != 0 || list == nullptr) {
        if (list != nullptr) ::freeaddrinfo(list);
        throw std::runtime_error("Failed to solve " + host);
    }
    ResolvedAddr out;
    out.family = list->ai_family;
    char ip[INET6_ADDRSTRLEN] = {};
    if (list->ai_family == AF_INET) {
        const auto* sa = reinterpret_cast<const struct sockaddr_in*>(list->ai_addr);
        ::inet_ntop(AF_INET, &sa->sin_addr, ip, sizeof ip);
        out.port = ntohs(sa->sin_port);
    } else if (list->ai_family == AF_INET6) {
        const auto* sa = reinterpret_cast<const struct sockaddr_in6*>(list->ai_addr);
        ::inet_ntop(AF_INET6, &sa->sin6_addr, ip, sizeof ip);
        out.port = ntohs(sa->sin6_port);
    } else {
        ::freeaddrinfo(list);
        throw std::runtime_error("Failed to solve " + host);
    }
    ::freeaddrinfo(list);
    out.ip = ip;
    return out;
}

std::string to_string(const ResolvedAddr& addr) {
    if (addr.family == AF_INET6) {
        return "[" + addr.ip + "]:" + std::to_string(addr.port);
    }
    return addr.ip + ":" + std::to_string(addr.port);
}

int new_socket(const ResolvedAddr& addr, bool tcp, bool reuse) {
#if defined(SOCK_CLOEXEC)
    const int fd = ::socket(addr.family, (tcp ? SOCK_STREAM : SOCK_DGRAM) | SOCK_CLOEXEC, 0);
#else
    const int fd = ::socket(addr.family, tcp ? SOCK_STREAM : SOCK_DGRAM, 0);
    if (fd >= 0) ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "socket");
    auto fail = [fd](const char* what) {
        const int err = errno;
        ::close(fd);
        throw std::system_error(err, std::generic_category(), what);
    };
    if (reuse) {
        const int one = 1;
#if defined(SO_REUSEPORT)
        if (::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one) != 0) {
            fail("SO_REUSEPORT");
        }
#endif
        if (::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0) {
            fail("SO_REUSEADDR");
        }
    }
    if (addr.family == AF_INET) {
        struct sockaddr_in sa {};
        sa.sin_family = AF_INET;
        sa.sin_port = htons(addr.port);
        if (::inet_pton(AF_INET, addr.ip.c_str(), &sa.sin_addr) != 1) {
            fail("new_socket: bad IPv4 address");
        }
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof sa) != 0) {
            fail("bind");
        }
    } else {
        struct sockaddr_in6 sa {};
        sa.sin6_family = AF_INET6;
        sa.sin6_port = htons(addr.port);
        if (::inet_pton(AF_INET6, addr.ip.c_str(), &sa.sin6_addr) != 1) {
            fail("new_socket: bad IPv6 address");
        }
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof sa) != 0) {
            fail("bind");
        }
    }
    return fd;
}

}  // namespace hbb_common
