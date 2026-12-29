// SPDX-License-Identifier: AGPL-3.0-only
// ui_interface.hpp — C++20 translation of modern src/ui_interface.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Main-window UI controller / ViewModel: local ID & password/2FA management,
// peer stores (Recent, Favorites, LAN, Address Book, Device Groups), online
// probing, custom server config import/export, proxy settings, localization
// across all 54 locales, and update checker integration.
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/config_ext.hpp>
#include <rustdesk/auth_2fa.hpp>
#include <rustdesk/custom_server.hpp>
#include <rustdesk/lan.hpp>
#include <rustdesk/server/connection.hpp>
#include <rustdesk/updater.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::ui {

struct PeerCard {
    std::string id;
    std::string username;
    std::string hostname;
    std::string platform;
    std::string alias;
    std::vector<std::string> tags;
    std::string hash;
    std::string ip;
    std::string mac;
    bool online = false;
    bool is_favorite = false;
    bool is_lan = false;
    bool force_always_relay = false;
    std::string note;
};

struct ServerEndpointConfig {
    std::string id_server;
    std::string relay_server;
    std::string api_server;
    std::string key;
};

struct MainUiState {
    std::string my_id;
    std::string temporary_password;
    bool has_permanent_password = false;
    bool has_2fa = false;
    server::ApproveMode approve_mode = server::ApproveMode::Both;
    bool service_running = false;
    bool rendezvous_online = false;
    std::string current_lang;
    std::string version;
    std::string build_date;
};

class UiInterface {
public:
    UiInterface();
    ~UiInterface();

    // Application metadata & localization (all 54 upstream locales).
    static std::string app_name();
    static std::string app_version();
    static std::string build_date();
    static std::string translate(const std::string& text);
    static std::string translate_with_lang(const std::string& lang, const std::string& text);
    static std::string get_lang();
    static void set_lang(const std::string& lang);
    static std::vector<std::pair<std::string, std::string>> available_languages();

    // Identity, passwords, 2FA, and approval mode.
    std::string get_id() const;
    bool set_id(const std::string& new_id);
    std::string get_temporary_password() const;
    std::string regenerate_temporary_password(size_t len = 8);
    bool has_permanent_password() const;
    bool set_permanent_password(const std::string& plain);
    void clear_permanent_password();

    server::ApproveMode get_approve_mode() const;
    void set_approve_mode(server::ApproveMode mode);

    bool is_2fa_enabled() const;
    std::string start_2fa_setup();
    bool confirm_2fa_setup(const std::string& totp_code);
    void disable_2fa();

    // Options & network / custom server / proxy settings.
    std::string get_option(const std::string& key) const;
    void set_option(const std::string& key, const std::string& value);
    std::string get_local_option(const std::string& key) const;
    void set_local_option(const std::string& key, const std::string& value);

    ServerEndpointConfig get_server_config() const;
    void set_server_config(const ServerEndpointConfig& cfg);
    std::string export_server_config_encoded() const;
    bool import_server_config_encoded(const std::string& encoded);

    hbb_common::Socks5Server get_socks_proxy() const;
    void set_socks_proxy(const hbb_common::Socks5Server& proxy);

    // Peer lists (Recent, Favorites, LAN, Address Book, Device Groups).
    std::vector<PeerCard> load_recent_peers() const;
    std::vector<PeerCard> load_favorite_peers() const;
    std::vector<PeerCard> load_lan_peers() const;
    std::vector<PeerCard> load_address_book_peers() const;
    std::vector<PeerCard> load_group_peers() const;

    void upsert_recent_peer(const PeerCard& peer);
    void remove_recent_peer(const std::string& id);
    bool is_favorite(const std::string& id) const;
    void set_favorite(const std::string& id, bool fav);
    void set_peer_alias(const std::string& id, const std::string& alias);
    void set_peer_tags(const std::string& id, const std::vector<std::string>& tags);

    // Search & tag filtering across any peer list.
    static std::vector<PeerCard> filter_peers(const std::vector<PeerCard>& peers,
                                              const std::string& query,
                                              const std::vector<std::string>& required_tags = {});

    // Online state check via UDP RendezvousMediator.
    std::unordered_map<std::string, bool> probe_peers_online(
        const std::vector<std::string>& peer_ids, uint64_t timeout_ms = 2000) const;

    // Wake-on-LAN helper.
    bool send_wol(const std::string& mac_addr) const;

    // Snapshot for UI rendering.
    MainUiState snapshot(bool service_running = false, bool rendezvous_online = false) const;

private:
    mutable std::string cached_temp_password_;
};

}  // namespace rustdesk::ui
