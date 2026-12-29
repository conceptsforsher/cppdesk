// SPDX-License-Identifier: AGPL-3.0-only
// config_ext.hpp — extended modern libs/hbb_common/src/config.rs structures and
// helpers (LocalConfig, LanPeers, UserDefaultConfig, Ab, Group, Status,
// permanent password & trusted device v2 persistence, policy gates, server resolution).
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/config_keys.hpp>
#include <hbb_common/permanent_password.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hbb_common {

// --- LocalConfig (RustDesk_local.toml) ---------------------------------------
struct LocalConfig {
    Size size = {0, 0, 0, 0};
    std::vector<std::string> fav;
    std::string remote_id;
    std::string kb_layout_type;
    std::unordered_map<std::string, std::string> options;
    std::unordered_map<std::string, std::string> ui_flutter;

    static std::filesystem::path file();
    static LocalConfig load();
    void store() const;

    static std::string get_kb_layout_type();
    static void set_kb_layout_type(const std::string& kb_layout_type);
    static Size get_size();
    static void set_size(int32_t x, int32_t y, int32_t w, int32_t h);
    static std::string get_remote_id();
    static void set_remote_id(const std::string& remote_id);
    static std::vector<std::string> get_fav();
    static void set_fav(const std::vector<std::string>& fav);

    static std::string get_option(const std::string& k);
    static std::string get_option_from_file(const std::string& k);
    static bool get_bool_option(const std::string& k);
    static void set_option(const std::string& k, const std::string& v);
    static std::string get_flutter_option(const std::string& k);
    static void set_flutter_option(const std::string& k, const std::string& v);

    bool operator==(const LocalConfig&) const = default;
};

// --- DiscoveryPeer & LanPeers (RustDesk_lan_peers.toml) ----------------------
struct DiscoveryPeer {
    std::string id;
    std::string mac;
    std::string ip;
    std::string username;
    std::string hostname;
    std::string platform;

    bool is_same_peer(const DiscoveryPeer& other) const;
    bool operator==(const DiscoveryPeer&) const = default;
};

struct LanPeers {
    std::vector<DiscoveryPeer> peers;

    static std::filesystem::path file();
    static LanPeers load();
    static void store(const std::vector<DiscoveryPeer>& peers);
    static std::optional<uint64_t> modify_time();
};

// --- UserDefaultConfig (RustDesk_default.toml) -------------------------------
struct UserDefaultConfig {
    std::unordered_map<std::string, std::string> options;

    static std::filesystem::path file();
    static UserDefaultConfig load();
    void store() const;

    std::string get(const std::string& key) const;
    void set(const std::string& key, const std::string& value);
    bool operator==(const UserDefaultConfig&) const = default;
};

// --- Address Book Cache (Ab) -------------------------------------------------
struct AbPeer {
    std::string id;
    std::string username;
    std::string hostname;
    std::string platform;
    std::string alias;
    std::vector<std::string> tags;
    std::string hash;
    std::string note;
    bool force_always_relay = false;
    std::string rdp_port;
    std::string rdp_username;
    bool online = false;
    bool operator==(const AbPeer&) const = default;
};

struct AbEntry {
    std::string guid;
    std::string name;
    int32_t rule = 0;  // 0 = personal/full, 1 = ro, 2 = rw, 3 = full
    std::vector<AbPeer> peers;
    std::vector<std::string> tags;
    std::unordered_map<std::string, uint32_t> tag_colors;

    bool personal() const { return guid.empty(); }
    bool operator==(const AbEntry&) const = default;
};

struct Ab {
    std::string raw_json;
    std::vector<AbEntry> entries;

    static std::filesystem::path file();
    static void store(const std::string& json);
    static Ab load();
    static void remove();
};

// --- Device Group Cache (Group) ----------------------------------------------
struct GroupPeer {
    std::string id;
    std::string username;
    std::string hostname;
    std::string platform;
    std::string alias;
    std::string user_name;
    std::string device_group_name;
    bool operator==(const GroupPeer&) const = default;
};

struct GroupUser {
    std::string name;
    bool operator==(const GroupUser&) const = default;
};

struct DeviceGroup {
    std::string name;
    bool operator==(const DeviceGroup&) const = default;
};

struct Group {
    std::string raw_json;
    std::vector<GroupPeer> peers;
    std::vector<GroupUser> users;
    std::vector<DeviceGroup> device_groups;

    static std::filesystem::path file();
    static void store(const std::string& json);
    static Group load();
    static void remove();
};

// --- Status (RustDesk_status.toml) -------------------------------------------
struct Status {
    static std::filesystem::path file();
    static std::string get(const std::string& k);
    static void set(const std::string& k, const std::string& v);
    static std::unordered_map<std::string, std::string> get_all();
};

// --- Policy, Hardcoded / Env / Preset Settings -------------------------------
struct PolicyOverrides {
    bool incoming_only = false;
    bool outgoing_only = false;
    bool disable_tcp_listen = false;
    bool disable_settings = false;
    bool disable_ab = false;
    bool disable_account = false;
    bool disable_installation = false;
    bool no_register_device = false;
    bool disable_change_permanent_password = false;
    bool disable_change_id = false;
    bool disable_unlock_pin = false;
    std::string preset_password;
    std::string preset_salt;
    std::string custom_rendezvous_server;
    std::string custom_relay_server;
    std::string custom_api_server;
    std::string custom_key;
    std::unordered_map<std::string, std::string> preset_options;
};

// Allows tests and custom builds to apply preset/hardcoded policy overrides.
void set_policy_overrides(const PolicyOverrides& overrides);
PolicyOverrides get_policy_overrides();
void reset_policy_overrides();

bool is_incoming_only();
bool is_outgoing_only();
bool is_disable_tcp_listen();
bool is_disable_settings();
bool is_disable_ab();
bool is_disable_account();
bool is_disable_installation();
bool no_register_device();
bool is_disable_change_permanent_password();
bool is_disable_change_id();
bool is_disable_unlock_pin();
bool use_ws();
bool allow_insecure_tls_fallback();
bool is_service_ipc_postfix(const std::string& postfix);
std::string ipc_path_for_uid(uint32_t uid, const std::string& postfix);

// --- Server & Host Key Confirmation Helpers ----------------------------------
std::string get_rendezvous_server();
std::vector<std::string> get_rendezvous_servers();
bool get_host_key_confirmed(const std::string& host);
void set_host_key_confirmed(const std::string& host, bool v);

// --- Preserving-Keys Config Merge Helpers ------------------------------------
bool set_config2_preserving_keys(Config2 incoming, const std::vector<std::string>& preserved_keys);
void set_options_preserving_keys(std::unordered_map<std::string, std::string> incoming,
                                 const std::vector<std::string>& preserved_keys);

// --- Permanent Password Config Integration -----------------------------------
bool set_permanent_password(const std::string& password);
std::pair<std::string, std::string> get_local_permanent_password_storage_and_salt();
bool set_permanent_password_storage_for_sync(const std::string& storage, const std::string& salt);
bool has_permanent_password();
bool has_local_permanent_password();
bool is_using_preset_password();
std::pair<std::string, std::string> get_preset_password_storage_and_salt();
std::string get_effective_permanent_password_salt();

// --- Trusted Device v2 Config Storage ----------------------------------------
std::string get_trusted_devices_v2();
std::pair<std::string, std::string> get_trusted_device_stores();
bool has_trusted_devices_v2();
void set_trusted_devices_v2(const std::string& value);
std::string get_peer_trusted_device_v2(const std::string& peer_id);
void set_peer_trusted_device_v2(const std::string& peer_id, const std::string& token_blob);

// --- Batch Peer Queries ------------------------------------------------------
bool peer_exists(const std::string& id);
std::vector<std::pair<std::string, PeerConfig>> batch_peers(
    const std::vector<std::string>& ids, size_t max_count = 100);

}  // namespace hbb_common
