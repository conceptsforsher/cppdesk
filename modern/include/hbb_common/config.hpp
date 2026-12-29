// SPDX-License-Identifier: AGPL-3.0-only
// config.hpp — translation of modern libs/hbb_common/src/config.rs (subset).
//
// Ported in M03: Config/Config2/PeerConfig shapes used by the transport and
// session layers, TOML persistence, paths (home/config/log/ipc/icons), option
// accessors, ID generation, Ed25519 key pair (libsodium), peer store.
//
// Deferred (documented in MODERN.md): permanent-password encryption storage,
// trusted-device v2 blobs, UserDefaultConfig/Status/LocalConfig, settings
// dictionaries, HTTP proxy advanced settings. Those depend on
// password_security.rs (next milestone) and are absent from this header.
#pragma once

#include <hbb_common/lib.hpp>
#include <hbb_common/toml.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hbb_common {

inline constexpr char kAppName[] = "RustDesk";
inline constexpr uint64_t kRendezvousTimeoutMs = 12'000;
inline constexpr uint64_t kConnectTimeoutMs = 18'000;
inline constexpr uint64_t kReadTimeoutMs = 18'000;
inline constexpr int64_t kRegIntervalMs = 15'000;
inline constexpr int32_t kCompressLevel = 3;
inline constexpr int32_t kSerial = 3;

inline constexpr const char* kRendezvousServers[] = {"rs-ny.rustdesk.com"};
inline constexpr size_t kRendezvousServersCount = 1;
inline constexpr char kRsPubKey[] =
    "OeVuKk5nlHiXp+APNn0Y3pC1Iwpwn44JGqrQCsWqmBw=";

inline constexpr int32_t kRendezvousPort = 21116;
inline constexpr int32_t kRelayPort = 21117;
inline constexpr int32_t kWsRendezvousPort = 21118;
inline constexpr int32_t kWsRelayPort = 21119;

using Size = std::array<int32_t, 4>;
using KeyPair = std::pair<std::vector<uint8_t>, std::vector<uint8_t>>;  // sk, pk

enum class NetworkType { Direct, ProxySocks };

struct Config {
    std::string id;
    std::string password;
    std::string salt;
    KeyPair key_pair;
    bool key_confirmed = false;
    std::unordered_map<std::string, bool> keys_confirmed;

    static Config load();
    void store() const;

    static std::filesystem::path file();
    static std::filesystem::path path(const std::filesystem::path& p);
    static std::filesystem::path get_home();
    static std::filesystem::path log_path();
    static std::string ipc_path(const std::string& postfix);
    static std::filesystem::path icon_path();
    static SocketAddr get_any_listen_addr(bool is_ipv4);

    static std::string get_id();
    static void set_id(const std::string& id);
    static void update_id();
    static std::string get_auto_id();
    static std::string get_auto_password(size_t length);
    static std::string get_auto_numeric_password(size_t length);

    static bool get_key_confirmed();
    static void set_key_confirmed(bool v);
    static KeyPair get_key_pair();
    static KeyPair get_existing_key_pair();
    static void set_key_pair(const KeyPair& pair);

    static std::string get_password();
    static void set_password(const std::string& v);
    static std::string get_salt();
    static void set_salt(const std::string& v);
};

struct Socks5Server {
    std::string proxy;
    std::string username;
    std::string password;
    bool operator==(const Socks5Server&) const = default;
};

struct Config2 {
    std::string rendezvous_server;
    int32_t nat_type = 0;
    int32_t serial = kSerial;
    std::string unlock_pin;
    std::optional<Socks5Server> socks;
    std::unordered_map<std::string, std::string> options;

    static Config2 load();
    void store() const;
    static std::filesystem::path file();

    static Config2 get();
    static void set(const Config2& cfg);

    static int32_t get_nat_type();
    static void set_nat_type(int32_t v);
    static int32_t get_serial();
    static void set_serial(int32_t v);
    static std::string get_unlock_pin();
    static void set_unlock_pin(const std::string& v);

    static std::unordered_map<std::string, std::string> get_options();
    static void set_options(const std::unordered_map<std::string, std::string>& v);
    static std::string get_option(const std::string& k);
    static void set_option(const std::string& k, const std::string& v);
    static bool get_bool_option(const std::string& k);

    static std::optional<Socks5Server> get_socks();
    static void set_socks(const std::optional<Socks5Server>& v);
    static bool is_proxy();
    static NetworkType get_network_type();
};

// `option2bool` parity (enable-* defaults on, allow-* defaults off).
bool option2bool(const std::string& option, const std::string& value);

struct Resolution {
    int32_t w = 0;
    int32_t h = 0;
    bool operator==(const Resolution&) const = default;
};

struct PeerInfoSerde {
    std::string username;
    std::string hostname;
    std::string platform;
    bool operator==(const PeerInfoSerde&) const = default;
};

struct TransferSerde {
    std::vector<std::string> write_jobs;
    std::vector<std::string> read_jobs;
    bool operator==(const TransferSerde&) const = default;
};

struct PeerConfig {
    std::vector<uint8_t> password;
    Size size = {0, 0, 0, 0};
    Size size_ft = {0, 0, 0, 0};
    Size size_pf = {0, 0, 0, 0};
    std::string view_style = "original";
    std::string scroll_style;
    int32_t edge_scroll_edge_thickness = 0;
    std::string image_quality = "balanced";
    std::vector<int32_t> custom_image_quality;
    bool show_remote_cursor = false;
    bool lock_after_session_end = false;
    bool terminal_persistent = false;
    bool privacy_mode = false;
    bool allow_swap_key = false;
    std::vector<std::tuple<int32_t, std::string, int32_t>> port_forwards;
    int32_t direct_failures = 0;
    bool disable_audio = false;
    bool disable_clipboard = false;
    bool enable_file_copy_paste = false;
    bool show_quality_monitor = false;
    bool follow_remote_cursor = false;
    bool follow_remote_window = false;
    std::string keyboard_mode;
    bool view_only = false;
    bool show_my_cursor = false;
    bool sync_init_clipboard = false;
    std::string reverse_mouse_wheel;
    std::string displays_as_individual_windows;
    std::string use_all_my_displays_for_the_remote_session;
    int32_t trackpad_speed = 0;
    std::unordered_map<std::string, Resolution> custom_resolutions;
    std::unordered_map<std::string, std::string> options;
    std::unordered_map<std::string, std::string> ui_flutter;
    PeerInfoSerde info;
    TransferSerde transfer;

    static PeerConfig load(const std::string& id);
    void store(const std::string& id) const;
    static void remove(const std::string& id);
    static std::filesystem::path path(const std::string& id);
    static std::vector<std::tuple<std::string, std::chrono::system_clock::time_point, PeerConfig>>
    peers();

    bool operator==(const PeerConfig&) const = default;
};

// ONLINE map helpers (peer latency), used by the UI later.
int64_t get_online_state();
void update_latency(const std::string& host, int64_t latency);
void reset_online();

// Internal TOML conversions, exposed for tests.
toml::Table Config_to_toml(const Config& c);
Config Config_from_toml(const toml::Table& t);
toml::Table Config2_to_toml(const Config2& c);
Config2 Config2_from_toml(const toml::Table& t);
toml::Table PeerConfig_to_toml(const PeerConfig& c);
PeerConfig PeerConfig_from_toml(const toml::Table& t);

}  // namespace hbb_common
