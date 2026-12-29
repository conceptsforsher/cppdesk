// SPDX-License-Identifier: AGPL-3.0-only
// lan.hpp — translation of modern src/lan.rs and src/lan/discovery.rs (commit 8cf2266).
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/mpsc.hpp>
#include <rendezvous.pb.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::lan {

inline constexpr std::chrono::seconds kScanDuration{3};
inline constexpr size_t kMaxPeers = 1024;
inline constexpr size_t kMaxAddresses = 16;
inline constexpr size_t kMaxDatagrams = kMaxPeers * kMaxAddresses;
inline constexpr size_t kMaxPerSource = 16;
inline constexpr size_t kMaxNameBytes = 512;
inline constexpr size_t kMaxPlatformBytes = 64;
inline constexpr size_t kMaxMacBytes = 32;

uint16_t get_broadcast_port();

struct Ipv4InterfaceNet {
    std::array<uint8_t, 4> addr{};
    std::array<uint8_t, 4> netmask{};
};

struct NetworkInterface {
    std::string name;
    std::optional<std::string> mac_addr;
    std::vector<Ipv4InterfaceNet> ipv4;
};

struct DiscoveryPeer {
    std::string id;
    std::unordered_map<std::string, std::string> ip_mac;
    std::string username;
    std::string hostname;
    std::string platform;
    bool online = false;

    bool is_same_peer(const DiscoveryPeer& other) const;
    bool operator==(const DiscoveryPeer&) const = default;
};

struct LanPeers {
    std::vector<DiscoveryPeer> peers;

    static LanPeers load();
    static void store(const std::vector<DiscoveryPeer>& peers);
};

// Validates a colon/dash-separated 6-byte MAC address string.
std::optional<std::array<uint8_t, 6>> parse_mac_addr(const std::string& mac);

// Builds a standard 102-byte Wake-on-LAN Magic Packet (6x0xFF + 16xMAC).
std::array<uint8_t, 102> build_wol_magic_packet(const std::array<uint8_t, 6>& mac);

// Enumerates local IPv4 interfaces and their hardware MAC addresses (POSIX getifaddrs).
std::vector<NetworkInterface> get_local_interfaces();

// Returns true iff `ip` is RFC1918/link-local/loopback/CGNAT or shares a subnet with a local iface.
bool is_local_ping(const std::array<uint8_t, 4>& ip,
                   const std::function<std::vector<NetworkInterface>()>& interfaces_fn);

// Untrusted peer ID validation used by LAN discovery (alphanumeric / '-' / '_', 1..64 bytes).
bool is_valid_untrusted_peer_id(const std::string& id);

namespace discovery {

bool valid_peer(const hbb::PeerDiscovery& peer);
bool incremental_saves(const std::vector<DiscoveryPeer>& peers);
std::optional<DiscoveryPeer> merge(DiscoveryPeer peer,
                                   std::optional<DiscoveryPeer> previous,
                                   size_t saved_count);

class Scan {
public:
    using Clock = std::chrono::steady_clock;

    Scan(Clock::time_point deadline,
         hbb_common::mpsc::UnboundedSender<DiscoveryPeer> tx,
         std::unordered_map<std::string, std::string> local_macs);

    bool is_open() const;
    bool record_datagram(const std::optional<std::string>& source_ip);
    void submit(DiscoveryPeer peer);

    const std::unordered_map<std::string, std::string>& local_macs() const { return local_macs_; }

private:
    Clock::time_point deadline_;
    hbb_common::mpsc::UnboundedSender<DiscoveryPeer> tx_;
    std::unordered_map<std::string, std::string> local_macs_;
    mutable std::mutex budget_mu_;
    size_t received_ = 0;
    std::unordered_map<std::string, size_t> per_source_;
};

}  // namespace discovery

// Starts the LAN discovery responder loop (terminates when `stop_flag` becomes true).
void start_listening(std::atomic<bool>& stop_flag, uint16_t port = 0);

// Broadcasts a LAN discovery ping and updates LanPeers cache.
std::vector<DiscoveryPeer> discover(std::chrono::milliseconds duration = kScanDuration,
                                    uint16_t port = 0);

// Sends Wake-on-LAN magic packets to every recorded MAC address for `peer_id`.
bool send_wol(const std::string& peer_id);

}  // namespace rustdesk::lan
