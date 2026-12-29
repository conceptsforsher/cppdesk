// SPDX-License-Identifier: AGPL-3.0-only
// lan.cpp — translation of modern src/lan.rs and src/lan/discovery.rs (commit 8cf2266).
#include <rustdesk/lan.hpp>

#include <hbb_common/json.hpp>
#include <rustdesk/common.hpp>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/if_packet.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>

namespace rustdesk::lan {

namespace {

uint32_t ipv4_to_u32(const std::array<uint8_t, 4>& ip) {
    return (static_cast<uint32_t>(ip[0]) << 24) | (static_cast<uint32_t>(ip[1]) << 16) |
           (static_cast<uint32_t>(ip[2]) << 8) | static_cast<uint32_t>(ip[3]);
}

bool is_private_v4(const std::array<uint8_t, 4>& ip) {
    return ip[0] == 10 || (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
           (ip[0] == 192 && ip[1] == 168);
}

bool is_link_local_v4(const std::array<uint8_t, 4>& ip) {
    return ip[0] == 169 && ip[1] == 254;
}

bool is_loopback_v4(const std::array<uint8_t, 4>& ip) { return ip[0] == 127; }

bool is_cgnat_v4(const std::array<uint8_t, 4>& ip) {
    return ip[0] == 100 && ip[1] >= 64 && ip[1] <= 127;
}

std::filesystem::path lan_peers_path() {
    return hbb_common::Config::path("lan_peers.json");
}

std::string format_mac(const uint8_t* mac, size_t len) {
    if (len < 6) return {};
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (int i = 0; i < 6; ++i) {
        if (i > 0) oss << ':';
        oss << std::setw(2) << static_cast<int>(mac[i]);
    }
    return oss.str();
}

}  // namespace

uint16_t get_broadcast_port() {
    return static_cast<uint16_t>(hbb_common::kRendezvousPort + 3);
}

bool DiscoveryPeer::is_same_peer(const DiscoveryPeer& other) const {
    if (id != other.id) return false;
    for (const auto& [ip, mac] : ip_mac) {
        if (!mac.empty()) {
            for (const auto& [oip, omac] : other.ip_mac) {
                if (omac == mac) return true;
            }
        }
    }
    return false;
}

std::optional<std::array<uint8_t, 6>> parse_mac_addr(const std::string& mac) {
    std::array<uint8_t, 6> out{};
    size_t idx = 0;
    size_t pos = 0;
    while (pos < mac.size() && idx < 6) {
        if (idx > 0) {
            if (mac[pos] != ':' && mac[pos] != '-') return std::nullopt;
            ++pos;
        }
        if (pos + 2 > mac.size()) return std::nullopt;
        auto hex_val = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
        };
        const int hi = hex_val(mac[pos]);
        const int lo = hex_val(mac[pos + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out[idx++] = static_cast<uint8_t>((hi << 4) | lo);
        pos += 2;
    }
    if (idx != 6 || pos != mac.size()) return std::nullopt;
    return out;
}

std::array<uint8_t, 102> build_wol_magic_packet(const std::array<uint8_t, 6>& mac) {
    std::array<uint8_t, 102> pkt{};
    std::fill(pkt.begin(), pkt.begin() + 6, 0xFF);
    for (size_t i = 0; i < 16; ++i) {
        std::copy(mac.begin(), mac.end(), pkt.begin() + 6 + static_cast<std::ptrdiff_t>(i * 6));
    }
    return pkt;
}

std::vector<NetworkInterface> get_local_interfaces() {
    std::unordered_map<std::string, NetworkInterface> by_name;
    struct ifaddrs* ifaddr = nullptr;
    if (::getifaddrs(&ifaddr) != 0 || !ifaddr) return {};
    for (struct ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
        if (!ifa->ifa_name || !ifa->ifa_addr) continue;
        auto& entry = by_name[ifa->ifa_name];
        entry.name = ifa->ifa_name;
        if (ifa->ifa_addr->sa_family == AF_INET) {
            const auto* sa = reinterpret_cast<const sockaddr_in*>(ifa->ifa_addr);
            Ipv4InterfaceNet net;
            std::memcpy(net.addr.data(), &sa->sin_addr, 4);
            if (ifa->ifa_netmask && ifa->ifa_netmask->sa_family == AF_INET) {
                const auto* nm = reinterpret_cast<const sockaddr_in*>(ifa->ifa_netmask);
                std::memcpy(net.netmask.data(), &nm->sin_addr, 4);
            }
            entry.ipv4.push_back(net);
        }
#if defined(__linux__)
        else if (ifa->ifa_addr->sa_family == AF_PACKET) {
            const auto* sll = reinterpret_cast<const sockaddr_ll*>(ifa->ifa_addr);
            if (sll->sll_halen == 6) {
                entry.mac_addr = format_mac(sll->sll_addr, 6);
            }
        }
#endif
    }
    ::freeifaddrs(ifaddr);
    std::vector<NetworkInterface> out;
    out.reserve(by_name.size());
    for (auto& [_, iface] : by_name) out.push_back(std::move(iface));
    return out;
}

bool is_local_ping(const std::array<uint8_t, 4>& ip,
                   const std::function<std::vector<NetworkInterface>()>& interfaces_fn) {
    if (is_private_v4(ip) || is_link_local_v4(ip) || is_loopback_v4(ip) || is_cgnat_v4(ip)) {
        return true;
    }
    const uint32_t target = ipv4_to_u32(ip);
    for (const auto& iface : interfaces_fn()) {
        for (const auto& net : iface.ipv4) {
            const uint32_t mask = ipv4_to_u32(net.netmask);
            if (mask != 0 && (target & mask) == (ipv4_to_u32(net.addr) & mask)) {
                return true;
            }
        }
    }
    return false;
}

bool is_valid_untrusted_peer_id(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_';
    });
}

LanPeers LanPeers::load() {
    LanPeers out;
    try {
        std::ifstream f(lan_peers_path());
        if (!f) return out;
        std::ostringstream ss;
        ss << f.rdbuf();
        const auto val = hbb_common::json::parse(ss.str());
        const auto* arr = val.as_array();
        if (!arr) return out;
        for (const auto& item : *arr) {
            const auto* obj = item.as_object();
            if (!obj) continue;
            DiscoveryPeer p;
            for (const auto& m : *obj) {
                if (m.key == "id" && m.value.as_string()) p.id = *m.value.as_string();
                else if (m.key == "username" && m.value.as_string()) p.username = *m.value.as_string();
                else if (m.key == "hostname" && m.value.as_string()) p.hostname = *m.value.as_string();
                else if (m.key == "platform" && m.value.as_string()) p.platform = *m.value.as_string();
                else if (m.key == "online" && m.value.as_bool()) p.online = *m.value.as_bool();
                else if (m.key == "ip_mac" && m.value.as_object()) {
                    for (const auto& kv : *m.value.as_object()) {
                        if (kv.value.as_string()) p.ip_mac[kv.key] = *kv.value.as_string();
                    }
                }
            }
            if (!p.id.empty()) out.peers.push_back(std::move(p));
        }
    } catch (...) {
    }
    return out;
}

void LanPeers::store(const std::vector<DiscoveryPeer>& peers) {
    hbb_common::json::Array arr;
    arr.reserve(peers.size());
    for (const auto& p : peers) {
        hbb_common::json::Object ip_mac_obj;
        for (const auto& [ip, mac] : p.ip_mac) ip_mac_obj.push_back({ip, mac});
        arr.emplace_back(hbb_common::json::Object{
            {"id", p.id},
            {"ip_mac", std::move(ip_mac_obj)},
            {"username", p.username},
            {"hostname", p.hostname},
            {"platform", p.platform},
            {"online", p.online},
        });
    }
    const auto path = lan_peers_path();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::trunc);
    if (f) f << hbb_common::json::dump(hbb_common::json::Value(std::move(arr)));
}

namespace discovery {

bool valid_peer(const hbb::PeerDiscovery& peer) {
    return is_valid_untrusted_peer_id(peer.id()) && peer.hostname().size() <= kMaxNameBytes &&
           peer.username().size() <= kMaxNameBytes && peer.platform().size() <= kMaxPlatformBytes &&
           peer.mac().size() <= kMaxMacBytes;
}

bool incremental_saves(const std::vector<DiscoveryPeer>& peers) {
    if (peers.size() > kMaxPeers) return false;
    return std::all_of(peers.begin(), peers.end(),
                       [](const DiscoveryPeer& p) { return p.ip_mac.size() <= kMaxAddresses; });
}

std::optional<DiscoveryPeer> merge(DiscoveryPeer peer,
                                   std::optional<DiscoveryPeer> previous,
                                   size_t saved_count) {
    std::unordered_map<std::string, std::string> addresses;
    if (previous.has_value() && previous->online) {
        addresses = std::move(previous->ip_mac);
    } else if (!previous.has_value() && saved_count >= kMaxPeers) {
        return std::nullopt;
    }

    for (const auto& [ip, mac] : peer.ip_mac) {
        if (mac.empty()) continue;
        auto it = addresses.find(ip);
        if (it != addresses.end() && it->second == mac) continue;
        const auto parsed = parse_mac_addr(mac);
        if (!parsed.has_value()) continue;
        for (auto old_it = addresses.begin(); old_it != addresses.end();) {
            if (parse_mac_addr(old_it->second) == parsed) {
                old_it = addresses.erase(old_it);
            } else {
                ++old_it;
            }
        }
        if (addresses.find(ip) == addresses.end() && addresses.size() >= kMaxAddresses) {
            continue;
        }
        addresses[ip] = mac;
    }
    peer.ip_mac = std::move(addresses);
    return peer;
}

Scan::Scan(Clock::time_point deadline,
           hbb_common::mpsc::UnboundedSender<DiscoveryPeer> tx,
           std::unordered_map<std::string, std::string> local_macs)
    : deadline_(deadline), tx_(std::move(tx)), local_macs_(std::move(local_macs)) {}

bool Scan::is_open() const {
    return Clock::now() < deadline_ && !tx_.is_closed();
}

bool Scan::record_datagram(const std::optional<std::string>& source_ip) {
    std::lock_guard<std::mutex> lk(budget_mu_);
    if (received_ >= kMaxDatagrams) return false;
    ++received_;
    if (source_ip.has_value()) {
        auto& cnt = per_source_[*source_ip];
        if (cnt >= kMaxPerSource) return false;
        ++cnt;
    }
    return true;
}

void Scan::submit(DiscoveryPeer peer) { (void)tx_.send(std::move(peer)); }

}  // namespace discovery

void start_listening(std::atomic<bool>& stop_flag, uint16_t port) {
    const uint16_t listen_port = port ? port : get_broadcast_port();
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    timeval tv{0, 200'000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(listen_port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return;
    }

    char buf[2048];
    while (!stop_flag.load(std::memory_order_relaxed)) {
        sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        const ssize_t n = ::recvfrom(fd, buf, sizeof(buf), 0,
                                     reinterpret_cast<sockaddr*>(&from), &from_len);
        if (n <= 0) continue;
        hbb::RendezvousMessage msg_in;
        if (!msg_in.ParseFromArray(buf, static_cast<int>(n))) continue;
        if (!msg_in.has_peer_discovery()) continue;
        const auto& p = msg_in.peer_discovery();
        if (p.cmd() != "ping") continue;
        if (!hbb_common::option2bool("enable-lan-discovery",
                                     hbb_common::Config2::get_option("enable-lan-discovery"))) {
            continue;
        }
        std::array<uint8_t, 4> src_ip{};
        std::memcpy(src_ip.data(), &from.sin_addr, 4);
        if (!is_local_ping(src_ip, get_local_interfaces)) continue;
        const std::string my_id = hbb_common::Config::get_id();
        if (p.id() == my_id) continue;

        hbb::RendezvousMessage msg_out;
        auto* peer = msg_out.mutable_peer_discovery();
        peer->set_cmd("pong");
        peer->set_id(my_id);
        std::string host = rustdesk::whoami_hostname();
        if (host == "localhost") host = "unknown";
        peer->set_hostname(host);
        peer->set_username(rustdesk::username());
#if defined(__linux__)
        peer->set_platform("Linux");
#elif defined(_WIN32)
        peer->set_platform("Windows");
#elif defined(__APPLE__)
        peer->set_platform("Mac OS");
#endif
        const auto ifaces = get_local_interfaces();
        for (const auto& iface : ifaces) {
            if (iface.mac_addr && !iface.ipv4.empty()) {
                peer->set_mac(*iface.mac_addr);
                break;
            }
        }
        const std::string encoded = msg_out.SerializeAsString();
        ::sendto(fd, encoded.data(), encoded.size(), 0,
                 reinterpret_cast<const sockaddr*>(&from), from_len);
    }
    ::close(fd);
}

std::vector<DiscoveryPeer> discover(std::chrono::milliseconds duration, uint16_t port) {
    const uint16_t bcast_port = port ? port : get_broadcast_port();
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return {};
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    timeval tv{0, 50'000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) != 0) {
        ::close(fd);
        return {};
    }

    hbb::RendezvousMessage ping;
    ping.mutable_peer_discovery()->set_cmd("ping");
    const std::string ping_bytes = ping.SerializeAsString();

    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(bcast_port);
    dest.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    ::sendto(fd, ping_bytes.data(), ping_bytes.size(), 0,
             reinterpret_cast<const sockaddr*>(&dest), sizeof(dest));

    auto peers = LanPeers::load().peers;
    for (auto& p : peers) p.online = false;

    const auto deadline = std::chrono::steady_clock::now() + duration;
    char buf[2048];
    while (std::chrono::steady_clock::now() < deadline) {
        sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        const ssize_t n = ::recvfrom(fd, buf, sizeof(buf), 0,
                                     reinterpret_cast<sockaddr*>(&from), &from_len);
        if (n <= 0) continue;
        hbb::RendezvousMessage msg_in;
        if (!msg_in.ParseFromArray(buf, static_cast<int>(n))) continue;
        if (!msg_in.has_peer_discovery()) continue;
        const auto& pd = msg_in.peer_discovery();
        if (pd.cmd() != "pong" || !discovery::valid_peer(pd)) continue;

        char ip_str[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &from.sin_addr, ip_str, sizeof(ip_str));
        DiscoveryPeer found;
        found.id = pd.id();
        found.ip_mac[ip_str] = pd.mac();
        found.username = pd.username();
        found.hostname = pd.hostname();
        found.platform = pd.platform();
        found.online = true;

        std::optional<DiscoveryPeer> prev;
        auto it = std::find_if(peers.begin(), peers.end(),
                               [&](const DiscoveryPeer& p) { return p.is_same_peer(found) || p.id == found.id; });
        if (it != peers.end()) {
            prev = std::move(*it);
            peers.erase(it);
        }
        if (auto merged = discovery::merge(std::move(found), std::move(prev), peers.size())) {
            peers.insert(peers.begin(), std::move(*merged));
        }
    }
    ::close(fd);
    LanPeers::store(peers);
    return peers;
}

bool send_wol(const std::string& peer_id) {
    bool sent_any = false;
    const auto ifaces = get_local_interfaces();
    for (const auto& peer : LanPeers::load().peers) {
        if (peer.id != peer_id) continue;
        for (const auto& [_, mac_str] : peer.ip_mac) {
            const auto mac = parse_mac_addr(mac_str);
            if (!mac.has_value()) continue;
            const auto packet = build_wol_magic_packet(*mac);
            for (const auto& iface : ifaces) {
                for (const auto& net : iface.ipv4) {
                    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
                    if (fd < 0) continue;
                    int one = 1;
                    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
                    sockaddr_in src{};
                    src.sin_family = AF_INET;
                    std::memcpy(&src.sin_addr, net.addr.data(), 4);
                    if (::bind(fd, reinterpret_cast<sockaddr*>(&src), sizeof(src)) == 0) {
                        sockaddr_in bcast{};
                        bcast.sin_family = AF_INET;
                        bcast.sin_port = htons(9);
                        bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
                        if (::sendto(fd, packet.data(), packet.size(), 0,
                                     reinterpret_cast<const sockaddr*>(&bcast), sizeof(bcast)) ==
                            static_cast<ssize_t>(packet.size())) {
                            sent_any = true;
                        }
                    }
                    ::close(fd);
                }
            }
        }
        break;
    }
    return sent_any;
}

}  // namespace rustdesk::lan
