// SPDX-License-Identifier: AGPL-3.0-only
// ui_interface.cpp — C++20 implementation of modern src/ui_interface.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/ui_interface.hpp>

#include <cppdesk_modern/version.hpp>
#include <hbb_common/config_keys.hpp>
#include <hbb_common/json.hpp>
#include <hbb_common/lib.hpp>
#include <rustdesk/lang.hpp>
#include <rustdesk/rendezvous_mediator.hpp>

#include <openssl/evp.h>
#include <sodium.h>

#include <algorithm>
#include <cctype>
#include <set>

namespace rustdesk::ui {

namespace {

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string b64_encode(const std::string& input) {
    if (input.empty()) return {};
    std::string out(((input.size() + 2) / 3) * 4, '\0');
    const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                                  reinterpret_cast<const unsigned char*>(input.data()),
                                  static_cast<int>(input.size()));
    if (n < 0) return {};
    out.resize(static_cast<size_t>(n));
    return out;
}

std::optional<std::string> b64_decode(const std::string& input) {
    if (input.empty()) return std::string();
    std::string cleaned;
    cleaned.reserve(input.size());
    for (char c : input) {
        if (!std::isspace(static_cast<unsigned char>(c))) cleaned.push_back(c);
    }
    while (cleaned.size() % 4 != 0) cleaned.push_back('=');
    std::string out((cleaned.size() / 4) * 3, '\0');
    const int n = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                                  reinterpret_cast<const unsigned char*>(cleaned.data()),
                                  static_cast<int>(cleaned.size()));
    if (n < 0) return std::nullopt;
    size_t len = static_cast<size_t>(n);
    if (!cleaned.empty() && cleaned.back() == '=' && len > 0) --len;
    if (cleaned.size() >= 2 && cleaned[cleaned.size() - 2] == '=' && len > 0) --len;
    out.resize(len);
    return out;
}

}  // namespace

UiInterface::UiInterface() = default;
UiInterface::~UiInterface() = default;

std::string UiInterface::app_name() { return "CppDesk"; }
std::string UiInterface::app_version() { return cppdesk_modern::kVersion; }
std::string UiInterface::build_date() { return cppdesk_modern::kBuildDate; }

std::string UiInterface::translate(const std::string& text) {
    return rustdesk::lang::translate(text);
}

std::string UiInterface::translate_with_lang(const std::string& lang, const std::string& text) {
    return rustdesk::lang::translate_locale_with(text, lang, lang, false, app_name());
}

std::string UiInterface::get_lang() {
    return hbb_common::LocalConfig::get_option("lang");
}

void UiInterface::set_lang(const std::string& lang) {
    hbb_common::LocalConfig::set_option("lang", lang);
}

std::vector<std::pair<std::string, std::string>> UiInterface::available_languages() {
    std::vector<std::pair<std::string, std::string>> out;
    const auto all = rustdesk::lang::langs();
    out.reserve(all.size());
    for (const auto& info : all) {
        out.emplace_back(std::string(info.code), std::string(info.native_name));
    }
    return out;
}

std::string UiInterface::get_id() const {
    auto id = hbb_common::Config::get_id();
    if (id.empty()) {
        // Generate deterministic-length 9-digit RustDesk ID.
        if (sodium_init() >= 0) {
            uint32_t v = 0;
            randombytes_buf(&v, sizeof(v));
            id = std::to_string(100000000u + (v % 899999999u));
            hbb_common::Config::set_id(id);
        }
    }
    return id;
}

bool UiInterface::set_id(const std::string& new_id) {
    if (hbb_common::is_disable_change_id()) return false;
    if (new_id.empty()) return false;
    hbb_common::Config::set_id(new_id);
    return true;
}

std::string UiInterface::get_temporary_password() const {
    if (cached_temp_password_.empty()) {
        return const_cast<UiInterface*>(this)->regenerate_temporary_password(8);
    }
    return cached_temp_password_;
}

std::string UiInterface::regenerate_temporary_password(size_t len) {
    if (sodium_init() < 0) return {};
    static constexpr char kChars[] =
        "23456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    const size_t n = std::clamp<size_t>(len, 6, 32);
    std::vector<uint8_t> rnd(n);
    randombytes_buf(rnd.data(), rnd.size());
    std::string out(n, '0');
    for (size_t i = 0; i < n; ++i) {
        out[i] = kChars[rnd[i] % (sizeof(kChars) - 1)];
    }
    cached_temp_password_ = out;
    return out;
}

bool UiInterface::has_permanent_password() const {
    return hbb_common::has_permanent_password();
}

bool UiInterface::set_permanent_password(const std::string& plain) {
    if (hbb_common::is_disable_change_permanent_password()) return false;
    return hbb_common::set_permanent_password(plain);
}

void UiInterface::clear_permanent_password() {
    if (hbb_common::is_disable_change_permanent_password()) return;
    (void)hbb_common::set_permanent_password("");
}

server::ApproveMode UiInterface::get_approve_mode() const {
    const std::string m = hbb_common::Config2::get_option(hbb_common::config::keys::OPTION_APPROVE_MODE);
    if (m == "password") return server::ApproveMode::PasswordOnly;
    if (m == "click") return server::ApproveMode::ClickOnly;
    return server::ApproveMode::Both;
}

void UiInterface::set_approve_mode(server::ApproveMode mode) {
    std::string v;
    if (mode == server::ApproveMode::PasswordOnly) v = "password";
    else if (mode == server::ApproveMode::ClickOnly) v = "click";
    hbb_common::Config2::set_option(hbb_common::config::keys::OPTION_APPROVE_MODE, v);
}

bool UiInterface::is_2fa_enabled() const {
    return auth_2fa::get_2fa().has_value();
}

std::string UiInterface::start_2fa_setup() {
    return auth_2fa::generate2fa(get_id());
}

bool UiInterface::confirm_2fa_setup(const std::string& totp_code) {
    return auth_2fa::verify2fa(totp_code);
}

void UiInterface::disable_2fa() {
    hbb_common::Config2::set_option("2fa", "");
}

std::string UiInterface::get_option(const std::string& key) const {
    return hbb_common::Config2::get_option(key);
}

void UiInterface::set_option(const std::string& key, const std::string& value) {
    hbb_common::Config2::set_option(key, value);
}

std::string UiInterface::get_local_option(const std::string& key) const {
    return hbb_common::LocalConfig::get_option(key);
}

void UiInterface::set_local_option(const std::string& key, const std::string& value) {
    hbb_common::LocalConfig::set_option(key, value);
}

ServerEndpointConfig UiInterface::get_server_config() const {
    ServerEndpointConfig cfg;
    cfg.id_server = get_option(hbb_common::config::keys::OPTION_CUSTOM_RENDEZVOUS_SERVER);
    cfg.relay_server = get_option(hbb_common::config::keys::OPTION_RELAY_SERVER);
    cfg.api_server = get_option(hbb_common::config::keys::OPTION_API_SERVER);
    cfg.key = get_option(hbb_common::config::keys::OPTION_KEY);
    return cfg;
}

void UiInterface::set_server_config(const ServerEndpointConfig& cfg) {
    set_option(hbb_common::config::keys::OPTION_CUSTOM_RENDEZVOUS_SERVER, cfg.id_server);
    set_option(hbb_common::config::keys::OPTION_RELAY_SERVER, cfg.relay_server);
    set_option(hbb_common::config::keys::OPTION_API_SERVER, cfg.api_server);
    set_option(hbb_common::config::keys::OPTION_KEY, cfg.key);
}

std::string UiInterface::export_server_config_encoded() const {
    const auto cfg = get_server_config();
    hbb_common::json::Object obj{
        {"host", cfg.id_server},
        {"relay", cfg.relay_server},
        {"api", cfg.api_server},
        {"key", cfg.key},
    };
    const std::string j = hbb_common::json::dump(hbb_common::json::Value(std::move(obj)));
    std::string b64 = b64_encode(j);
    std::reverse(b64.begin(), b64.end());
    return b64;
}

bool UiInterface::import_server_config_encoded(const std::string& encoded) {
    if (encoded.empty()) return false;
    // Try key=value / rustdesk-licensed-* format first.
    try {
        const auto cs = rustdesk::get_custom_server_from_string(encoded);
        if (!cs.host.empty() || !cs.relay.empty() || !cs.api.empty() || !cs.key.empty()) {
            set_server_config(ServerEndpointConfig{cs.host, cs.relay, cs.api, cs.key});
            return true;
        }
    } catch (...) {
    }
    // Try reversed-base64 JSON format (standard RustDesk clipboard server export).
    std::string rev = encoded;
    std::reverse(rev.begin(), rev.end());
    const auto dec = b64_decode(rev);
    if (!dec.has_value()) return false;
    try {
        const auto val = hbb_common::json::parse(*dec);
        const auto* obj = val.as_object();
        if (!obj) return false;
        ServerEndpointConfig cfg;
        for (const auto& m : *obj) {
            if (!m.value.as_string()) continue;
            if (m.key == "host") cfg.id_server = *m.value.as_string();
            else if (m.key == "relay") cfg.relay_server = *m.value.as_string();
            else if (m.key == "api") cfg.api_server = *m.value.as_string();
            else if (m.key == "key") cfg.key = *m.value.as_string();
        }
        set_server_config(cfg);
        return true;
    } catch (...) {
        return false;
    }
}

hbb_common::Socks5Server UiInterface::get_socks_proxy() const {
    return hbb_common::Config::get_socks().value_or(hbb_common::Socks5Server{});
}

void UiInterface::set_socks_proxy(const hbb_common::Socks5Server& proxy) {
    if (proxy.proxy.empty()) {
        hbb_common::Config::set_socks(std::nullopt);
    } else {
        hbb_common::Config::set_socks(proxy);
    }
}

std::vector<PeerCard> UiInterface::load_recent_peers() const {
    const auto favs = hbb_common::LocalConfig::get_fav();
    const std::set<std::string> fav_set(favs.begin(), favs.end());

    std::vector<PeerCard> out;
    const auto peers = hbb_common::PeerConfig::peers();
    out.reserve(peers.size());
    for (const auto& [id, pc] : peers) {
        PeerCard card;
        card.id = id;
        card.username = pc.info.username;
        card.hostname = pc.info.hostname;
        card.platform = pc.info.platform;
        card.alias = pc.options.count("alias") ? pc.options.at("alias") : "";
        card.is_favorite = (fav_set.count(id) > 0);
        out.push_back(std::move(card));
    }
    return out;
}

std::vector<PeerCard> UiInterface::load_favorite_peers() const {
    std::vector<PeerCard> out;
    for (auto& p : load_recent_peers()) {
        if (p.is_favorite) out.push_back(std::move(p));
    }
    return out;
}

std::vector<PeerCard> UiInterface::load_lan_peers() const {
    const auto lan = hbb_common::LanPeers::load();
    std::vector<PeerCard> out;
    out.reserve(lan.peers.size());
    for (const auto& p : lan.peers) {
        PeerCard card;
        card.id = p.id;
        card.mac = p.mac;
        card.ip = p.ip;
        card.username = p.username;
        card.hostname = p.hostname;
        card.platform = p.platform;
        card.is_lan = true;
        card.online = true;
        out.push_back(std::move(card));
    }
    return out;
}

std::vector<PeerCard> UiInterface::load_address_book_peers() const {
    const auto ab = hbb_common::Ab::load();
    std::vector<PeerCard> out;
    for (const auto& entry : ab.entries) {
        for (const auto& p : entry.peers) {
            PeerCard card;
            card.id = p.id;
            card.username = p.username;
            card.hostname = p.hostname;
            card.platform = p.platform;
            card.alias = p.alias;
            card.tags = p.tags;
            card.hash = p.hash;
            card.note = p.note;
            card.online = p.online;
            card.force_always_relay = p.force_always_relay;
            out.push_back(std::move(card));
        }
    }
    return out;
}

std::vector<PeerCard> UiInterface::load_group_peers() const {
    const auto grp = hbb_common::Group::load();
    std::vector<PeerCard> out;
    out.reserve(grp.peers.size());
    for (const auto& p : grp.peers) {
        PeerCard card;
        card.id = p.id;
        card.username = p.username;
        card.hostname = p.hostname;
        card.platform = p.platform;
        card.alias = p.alias;
        out.push_back(std::move(card));
    }
    return out;
}

void UiInterface::upsert_recent_peer(const PeerCard& peer) {
    if (peer.id.empty()) return;
    auto pc = hbb_common::PeerConfig::load(peer.id);
    if (!peer.username.empty()) pc.info.username = peer.username;
    if (!peer.hostname.empty()) pc.info.hostname = peer.hostname;
    if (!peer.platform.empty()) pc.info.platform = peer.platform;
    if (!peer.alias.empty()) pc.options["alias"] = peer.alias;
    pc.store(peer.id);
}

void UiInterface::remove_recent_peer(const std::string& id) {
    hbb_common::PeerConfig::remove(id);
    set_favorite(id, false);
}

bool UiInterface::is_favorite(const std::string& id) const {
    const auto favs = hbb_common::LocalConfig::get_fav();
    return std::find(favs.begin(), favs.end(), id) != favs.end();
}

void UiInterface::set_favorite(const std::string& id, bool fav) {
    auto favs = hbb_common::LocalConfig::get_fav();
    auto it = std::find(favs.begin(), favs.end(), id);
    if (fav && it == favs.end()) {
        favs.push_back(id);
        hbb_common::LocalConfig::set_fav(favs);
    } else if (!fav && it != favs.end()) {
        favs.erase(it);
        hbb_common::LocalConfig::set_fav(favs);
    }
}

void UiInterface::set_peer_alias(const std::string& id, const std::string& alias) {
    auto pc = hbb_common::PeerConfig::load(id);
    if (alias.empty()) pc.options.erase("alias");
    else pc.options["alias"] = alias;
    pc.store(id);
}

void UiInterface::set_peer_tags(const std::string& id, const std::vector<std::string>& tags) {
    auto pc = hbb_common::PeerConfig::load(id);
    std::string joined;
    for (size_t i = 0; i < tags.size(); ++i) {
        if (i > 0) joined.push_back(',');
        joined += tags[i];
    }
    if (joined.empty()) pc.options.erase("tags");
    else pc.options["tags"] = joined;
    pc.store(id);
}

std::vector<PeerCard> UiInterface::filter_peers(const std::vector<PeerCard>& peers,
                                                const std::string& query,
                                                const std::vector<std::string>& required_tags) {
    const std::string q = to_lower_ascii(query);
    std::vector<PeerCard> out;
    for (const auto& p : peers) {
        if (!q.empty()) {
            const bool match =
                to_lower_ascii(p.id).find(q) != std::string::npos ||
                to_lower_ascii(p.alias).find(q) != std::string::npos ||
                to_lower_ascii(p.hostname).find(q) != std::string::npos ||
                to_lower_ascii(p.username).find(q) != std::string::npos ||
                to_lower_ascii(p.ip).find(q) != std::string::npos;
            if (!match) continue;
        }
        bool tags_ok = true;
        for (const auto& req : required_tags) {
            if (std::find(p.tags.begin(), p.tags.end(), req) == p.tags.end()) {
                tags_ok = false;
                break;
            }
        }
        if (tags_ok) out.push_back(p);
    }
    return out;
}

std::unordered_map<std::string, bool> UiInterface::probe_peers_online(
    const std::vector<std::string>& peer_ids, uint64_t timeout_ms) const {
    std::unordered_map<std::string, bool> out;
    if (peer_ids.empty()) return out;
    const std::string srv = hbb_common::get_rendezvous_server();
    if (srv.empty()) return out;
    const auto states = rendezvous::RendezvousMediator::query_online_peers(
        srv, get_id(), peer_ids, timeout_ms);
    for (size_t i = 0; i < peer_ids.size() && i < states.size(); ++i) {
        out[peer_ids[i]] = states[i];
    }
    return out;
}

bool UiInterface::send_wol(const std::string& mac_addr) const {
    const auto mac = lan::parse_mac_addr(mac_addr);
    if (!mac.has_value()) return false;
    const auto pkt = lan::build_wol_magic_packet(*mac);
    try {
        auto sock = hbb_common::UdpSocket::bind_host("0.0.0.0:0");
        const auto dst = hbb_common::parse_socket_addr("255.255.255.255:9");
        if (!dst.has_value()) return false;
        sock.send_to(pkt.data(), pkt.size(), *dst);
        return true;
    } catch (...) {
        return false;
    }
}

MainUiState UiInterface::snapshot(bool service_running, bool rendezvous_online) const {
    MainUiState st;
    st.my_id = get_id();
    st.temporary_password = get_temporary_password();
    st.has_permanent_password = has_permanent_password();
    st.has_2fa = is_2fa_enabled();
    st.approve_mode = get_approve_mode();
    st.service_running = service_running;
    st.rendezvous_online = rendezvous_online;
    st.current_lang = get_lang();
    st.version = app_version();
    st.build_date = build_date();
    return st;
}

}  // namespace rustdesk::ui
