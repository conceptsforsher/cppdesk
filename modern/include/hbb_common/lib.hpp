// SPDX-License-Identifier: AGPL-3.0-only
// lib.hpp — translation of modern libs/hbb_common/src/lib.rs (8cf2266).
//
// Async mapping: `tokio::time::sleep` becomes a blocking std::thread sleep;
// every caller already owns a thread in this port (the poll()/thread model is
// documented in the 2021 tree and continues here).
//
// Error mapping: `anyhow::Result<T>` becomes "return T or throw", exactly as in
// the 2021 port. `ResultType<T>` is kept as an alias so ported signatures stay
// recognizable.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace hbb_common {

// `pub type SessionID = uuid::Uuid` (16 bytes).
using SessionID = std::array<uint8_t, 16>;

// `anyhow::Result<T>` -> T or throw.
template <class T>
using ResultType = T;

// `allow_err!` parity (log::debug! is silent until the logging step).
#define HBB_ALLOW_ERR(expr) \
    do {                    \
        try {               \
            (void)(expr);   \
        } catch (...) {     \
        }                   \
    } while (0)

// `tokio::time::sleep(Duration::from_secs_f32(sec))` parity (blocking here).
void sleep(float sec);

// `std::net::SocketAddr` parity for the resolved first address used by
// listener/socket creation (family kept so bind() picks the right one).
struct ResolvedAddr {
    int family = 0;  // AF_INET / AF_INET6
    std::string ip;
    uint16_t port = 0;
};

// `host.to_socket_addrs()` first result; throws on resolution failure.
ResolvedAddr to_socket_addr(const std::string& host);
std::string to_string(const ResolvedAddr& addr);
// socket2 `new_socket` parity: create + optional reuse + bind; throws.
int new_socket(const ResolvedAddr& addr, bool tcp, bool reuse);

// Socket address with 16 raw address bytes (IPv4 uses the first four).
struct SocketAddr {
    bool is_v6 = false;
    std::array<uint8_t, 16> ip{};
    uint16_t port = 0;

    bool operator==(const SocketAddr&) const = default;
};

// `SocketAddr` Display parity: "1.2.3.4:21116" / "[::1]:21116".
std::string to_string(const SocketAddr& addr);
// `str::parse::<SocketAddr>()`: numeric v4 or bracketed v6, no DNS.
std::optional<SocketAddr> parse_socket_addr(const std::string& s);

// `try_into_v4(addr)` parity: IPv4-mapped/compatible IPv6 becomes IPv4 unless
// the address is loopback.
SocketAddr try_into_v4(const SocketAddr& addr);

// AddrMangle parity (NAT mapping obfuscation; IPv4 and IPv6 forms).
class AddrMangle {
public:
    static std::vector<uint8_t> encode(const SocketAddr& addr);
    // Undecodable lengths fall back to the any-listen address, like upstream.
    static SocketAddr decode(const std::vector<uint8_t>& bytes);
};

// `get_version_from_url` parity (same byte-wise logic as the 2021 port).
std::string get_version_from_url(const std::string& url);

// `get_version_number` parity, including the "-N" patch suffix:
// "1.1.10" -> 1001100, "1.1.10-1" -> 1001101, "1.2.3" -> 1002030.
int64_t get_version_number(const std::string& v);

// `^[a-zA-Z][\w-]{5,15}$`.
bool is_valid_custom_id(const std::string& id);

// Regex predicates from lib.rs (same patterns; std::regex ECMAScript).
bool is_ipv4_str(const std::string& id);
bool is_ipv6_str(const std::string& id);
bool is_ip_str(const std::string& id);
bool is_domain_port_str(const std::string& id);

// Milliseconds since the UNIX epoch.
int64_t get_time();

// xorshift on nanoseconds, modulo 32768 (`time_based_rand` parity).
uint32_t time_based_rand();

// Metadata timestamps (Rust returns UNIX_EPOCH on error).
std::chrono::system_clock::time_point get_modified_time(const std::filesystem::path& path);
std::chrono::system_clock::time_point get_created_time(const std::filesystem::path& path);
std::chrono::system_clock::time_point get_exe_time();

// `machine_uid::get()` slice of `get_uuid()`: the machine id bytes, empty when
// unavailable. The Config key-pair fallback arrives with config.cpp.
std::string get_uuid();

// `init_log` parity. Logging infrastructure is not ported yet; the call is a
// no-op that keeps startup code identical.
void init_log(bool is_async = false, const std::string& name = "");

}  // namespace hbb_common
