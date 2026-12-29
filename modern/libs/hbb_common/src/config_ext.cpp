// SPDX-License-Identifier: AGPL-3.0-only
// config_ext.cpp — implementation of extended modern config.rs functionality.
#include <hbb_common/config_ext.hpp>

#include <hbb_common/json.hpp>
#include <hbb_common/password_security.hpp>
#include <hbb_common/toml.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

namespace hbb_common {

namespace {

std::mutex g_ext_mutex;
PolicyOverrides g_policy;

std::string read_file_str(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file_str_atomic(const std::filesystem::path& p, const std::string& content) {
    std::error_code ec;
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    const auto tmp = std::filesystem::path(p.string() + ".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
    }
    std::filesystem::rename(tmp, p, ec);
    if (ec) {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (out) {
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
        }
        std::filesystem::remove(tmp, ec);
    }
}

std::string env_str(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

bool env_flag(const char* name) {
    const std::string v = env_str(name);
    return v == "1" || v == "true" || v == "TRUE" || v == "Y" || v == "y";
}

std::string config_suffix_file(const std::string& suffix) {
    return std::string(kAppName) + "_" + suffix + ".toml";
}

const toml::Value* find_key(const toml::Table& t, const std::string& k) {
    auto it = t.find(k);
    return it == t.end() ? nullptr : &it->second;
}

std::string get_str(const toml::Table& t, const std::string& k) {
    if (const auto* v = find_key(t, k)) {
        if (const auto* s = std::get_if<std::string>(&v->data)) return *s;
    }
    return {};
}

std::vector<std::string> get_str_vec(const toml::Table& t, const std::string& k) {
    std::vector<std::string> out;
    if (const auto* v = find_key(t, k)) {
        if (const auto* arr = std::get_if<toml::Value::Array>(&v->data)) {
            for (const auto& item : *arr) {
                if (const auto* s = std::get_if<std::string>(&item.data)) out.push_back(*s);
            }
        }
    }
    return out;
}

std::unordered_map<std::string, std::string> get_str_map(const toml::Document& doc,
                                                         const std::string& table_name) {
    std::unordered_map<std::string, std::string> out;
    auto it = doc.tables.find(table_name);
    if (it != doc.tables.end()) {
        for (const auto& [mk, mv] : it->second) {
            if (const auto* s = std::get_if<std::string>(&mv.data)) out[mk] = *s;
        }
    }
    return out;
}

toml::Table to_toml_str_map(const std::unordered_map<std::string, std::string>& m) {
    toml::Table t;
    for (const auto& [k, v] : m) {
        t[k] = toml::Value(v);
    }
    return t;
}

toml::Value::Array to_toml_str_vec(const std::vector<std::string>& v) {
    toml::Value::Array a;
    a.reserve(v.size());
    for (const auto& s : v) a.emplace_back(s);
    return a;
}

const json::Value* json_field(const json::Object& obj, const std::string& key) {
    for (const auto& m : obj) {
        if (m.key == key) return &m.value;
    }
    return nullptr;
}

std::string json_str(const json::Object& obj, const std::string& key) {
    if (const auto* v = json_field(obj, key)) {
        if (const auto* s = v->as_string()) return *s;
    }
    return {};
}

bool json_bool(const json::Object& obj, const std::string& key) {
    if (const auto* v = json_field(obj, key)) {
        if (const auto* b = v->as_bool()) return *b;
    }
    return false;
}

int64_t json_i64(const json::Object& obj, const std::string& key) {
    if (const auto* v = json_field(obj, key)) {
        if (const auto n = v->as_i64()) return *n;
    }
    return 0;
}

}  // namespace

// --- LocalConfig -------------------------------------------------------------

std::filesystem::path LocalConfig::file() {
    return Config::path(config_suffix_file("local"));
}

LocalConfig LocalConfig::load() {
    LocalConfig cfg;
    const std::string raw = read_file_str(file());
    if (raw.empty()) return cfg;
    try {
        const toml::Document doc = toml::parse(raw);
        const toml::Table& t = doc.root;
        if (const auto* sz = find_key(t, "size")) {
            if (const auto* arr = std::get_if<toml::Value::Array>(&sz->data)) {
                for (size_t i = 0; i < 4 && i < arr->size(); ++i) {
                    if (const auto* n = std::get_if<int64_t>(&(*arr)[i].data)) {
                        cfg.size[i] = static_cast<int32_t>(*n);
                    }
                }
            }
        }
        cfg.fav = get_str_vec(t, "fav");
        cfg.remote_id = get_str(t, "remote_id");
        cfg.kb_layout_type = get_str(t, "kb_layout_type");
        cfg.options = get_str_map(doc, "options");
        cfg.ui_flutter = get_str_map(doc, "ui_flutter");
    } catch (...) {
    }
    return cfg;
}

void LocalConfig::store() const {
    toml::Document doc;
    toml::Value::Array sz;
    for (int32_t v : size) sz.emplace_back(static_cast<int64_t>(v));
    doc.root["size"] = toml::Value(std::move(sz));
    doc.root["fav"] = toml::Value(to_toml_str_vec(fav));
    doc.root["remote_id"] = toml::Value(remote_id);
    doc.root["kb_layout_type"] = toml::Value(kb_layout_type);
    doc.tables["options"] = to_toml_str_map(options);
    doc.tables["ui_flutter"] = to_toml_str_map(ui_flutter);
    write_file_str_atomic(file(), toml::emit(doc));
}

std::string LocalConfig::get_kb_layout_type() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return load().kb_layout_type;
}

void LocalConfig::set_kb_layout_type(const std::string& kb_layout_type) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto cfg = load();
    cfg.kb_layout_type = kb_layout_type;
    cfg.store();
}

Size LocalConfig::get_size() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return load().size;
}

void LocalConfig::set_size(int32_t x, int32_t y, int32_t w, int32_t h) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto cfg = load();
    cfg.size = {x, y, w, h};
    cfg.store();
}

std::string LocalConfig::get_remote_id() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return load().remote_id;
}

void LocalConfig::set_remote_id(const std::string& remote_id) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto cfg = load();
    cfg.remote_id = remote_id;
    cfg.store();
}

std::vector<std::string> LocalConfig::get_fav() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return load().fav;
}

void LocalConfig::set_fav(const std::vector<std::string>& fav) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto cfg = load();
    cfg.fav = fav;
    cfg.store();
}

std::string LocalConfig::get_option(const std::string& k) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto cfg = load();
    auto it = cfg.options.find(k);
    return it == cfg.options.end() ? std::string() : it->second;
}

std::string LocalConfig::get_option_from_file(const std::string& k) {
    return get_option(k);
}

bool LocalConfig::get_bool_option(const std::string& k) {
    return option2bool(k, get_option(k));
}

void LocalConfig::set_option(const std::string& k, const std::string& v) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto cfg = load();
    if (v.empty()) {
        cfg.options.erase(k);
    } else {
        cfg.options[k] = v;
    }
    cfg.store();
}

std::string LocalConfig::get_flutter_option(const std::string& k) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto cfg = load();
    auto it = cfg.ui_flutter.find(k);
    return it == cfg.ui_flutter.end() ? std::string() : it->second;
}

void LocalConfig::set_flutter_option(const std::string& k, const std::string& v) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto cfg = load();
    if (v.empty()) {
        cfg.ui_flutter.erase(k);
    } else {
        cfg.ui_flutter[k] = v;
    }
    cfg.store();
}

// --- DiscoveryPeer & LanPeers ------------------------------------------------

bool DiscoveryPeer::is_same_peer(const DiscoveryPeer& other) const {
    return id == other.id && mac == other.mac;
}

std::filesystem::path LanPeers::file() {
    return Config::path(config_suffix_file("lan_peers"));
}

LanPeers LanPeers::load() {
    LanPeers out;
    const std::string raw = read_file_str(file());
    if (raw.empty()) return out;
    try {
        const auto val = json::parse(raw);
        if (const auto* arr = val.as_array()) {
            for (const auto& item : *arr) {
                if (const auto* obj = item.as_object()) {
                    DiscoveryPeer p;
                    p.id = json_str(*obj, "id");
                    p.mac = json_str(*obj, "mac");
                    p.ip = json_str(*obj, "ip");
                    p.username = json_str(*obj, "username");
                    p.hostname = json_str(*obj, "hostname");
                    p.platform = json_str(*obj, "platform");
                    out.peers.push_back(std::move(p));
                }
            }
        }
    } catch (...) {
    }
    return out;
}

void LanPeers::store(const std::vector<DiscoveryPeer>& peers) {
    json::Array arr;
    for (const auto& p : peers) {
        arr.emplace_back(json::Object{
            {"id", p.id},
            {"mac", p.mac},
            {"ip", p.ip},
            {"username", p.username},
            {"hostname", p.hostname},
            {"platform", p.platform},
        });
    }
    write_file_str_atomic(file(), json::dump(json::Value(std::move(arr))));
}

std::optional<uint64_t> LanPeers::modify_time() {
    std::error_code ec;
    const auto f = file();
    if (!std::filesystem::exists(f, ec)) return std::nullopt;
    const auto ftime = std::filesystem::last_write_time(f, ec);
    if (ec) return std::nullopt;
    const auto sctp = std::chrono::time_point_cast<std::chrono::seconds>(
        ftime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
    return static_cast<uint64_t>(sctp.time_since_epoch().count());
}

// --- UserDefaultConfig -------------------------------------------------------

std::filesystem::path UserDefaultConfig::file() {
    return Config::path(config_suffix_file("default"));
}

UserDefaultConfig UserDefaultConfig::load() {
    UserDefaultConfig cfg;
    const std::string raw = read_file_str(file());
    if (raw.empty()) return cfg;
    try {
        const toml::Document doc = toml::parse(raw);
        cfg.options = get_str_map(doc, "options");
    } catch (...) {
    }
    return cfg;
}

void UserDefaultConfig::store() const {
    toml::Document doc;
    doc.tables["options"] = to_toml_str_map(options);
    write_file_str_atomic(file(), toml::emit(doc));
}

std::string UserDefaultConfig::get(const std::string& key) const {
    auto it = options.find(key);
    return it == options.end() ? std::string() : it->second;
}

void UserDefaultConfig::set(const std::string& key, const std::string& value) {
    if (value.empty()) {
        options.erase(key);
    } else {
        options[key] = value;
    }
    store();
}

// --- Address Book Cache (Ab) -------------------------------------------------

std::filesystem::path Ab::file() {
    return Config::path(config_suffix_file("ab"));
}

void Ab::store(const std::string& raw_json) {
    write_file_str_atomic(file(), raw_json);
}

Ab Ab::load() {
    Ab ab;
    ab.raw_json = read_file_str(file());
    if (ab.raw_json.empty()) return ab;
    try {
        const auto root = json::parse(ab.raw_json);
        auto parse_entry = [](const json::Object& obj) -> AbEntry {
            AbEntry e;
            e.guid = json_str(obj, "guid");
            e.name = json_str(obj, "name");
            e.rule = static_cast<int32_t>(json_i64(obj, "rule"));
            if (const auto* tags = json_field(obj, "tags")) {
                if (const auto* ta = tags->as_array()) {
                    for (const auto& t : *ta) {
                        if (const auto* s = t.as_string()) e.tags.push_back(*s);
                    }
                }
            }
            if (const auto* peers = json_field(obj, "peers")) {
                if (const auto* pa = peers->as_array()) {
                    for (const auto& pv : *pa) {
                        if (const auto* po = pv.as_object()) {
                            AbPeer p;
                            p.id = json_str(*po, "id");
                            p.username = json_str(*po, "username");
                            p.hostname = json_str(*po, "hostname");
                            p.platform = json_str(*po, "platform");
                            p.alias = json_str(*po, "alias");
                            p.hash = json_str(*po, "hash");
                            p.note = json_str(*po, "note");
                            p.force_always_relay = json_bool(*po, "forceAlwaysRelay");
                            p.rdp_port = json_str(*po, "rdpPort");
                            p.rdp_username = json_str(*po, "rdpUsername");
                            p.online = json_bool(*po, "online");
                            if (const auto* ptags = json_field(*po, "tags")) {
                                if (const auto* pta = ptags->as_array()) {
                                    for (const auto& t : *pta) {
                                        if (const auto* s = t.as_string()) p.tags.push_back(*s);
                                    }
                                }
                            }
                            e.peers.push_back(std::move(p));
                        }
                    }
                }
            }
            return e;
        };
        if (const auto* arr = root.as_array()) {
            for (const auto& item : *arr) {
                if (const auto* obj = item.as_object()) ab.entries.push_back(parse_entry(*obj));
            }
        } else if (const auto* obj = root.as_object()) {
            ab.entries.push_back(parse_entry(*obj));
        }
    } catch (...) {
    }
    return ab;
}

void Ab::remove() {
    std::error_code ec;
    std::filesystem::remove(file(), ec);
}

// --- Device Group Cache (Group) ----------------------------------------------

std::filesystem::path Group::file() {
    return Config::path(config_suffix_file("group"));
}

void Group::store(const std::string& raw_json) {
    write_file_str_atomic(file(), raw_json);
}

Group Group::load() {
    Group g;
    g.raw_json = read_file_str(file());
    if (g.raw_json.empty()) return g;
    try {
        const auto root = json::parse(g.raw_json);
        if (const auto* obj = root.as_object()) {
            if (const auto* peers = json_field(*obj, "peers")) {
                if (const auto* pa = peers->as_array()) {
                    for (const auto& pv : *pa) {
                        if (const auto* po = pv.as_object()) {
                            GroupPeer p;
                            p.id = json_str(*po, "id");
                            p.username = json_str(*po, "username");
                            p.hostname = json_str(*po, "hostname");
                            p.platform = json_str(*po, "platform");
                            p.alias = json_str(*po, "alias");
                            p.user_name = json_str(*po, "user_name");
                            p.device_group_name = json_str(*po, "device_group_name");
                            g.peers.push_back(std::move(p));
                        }
                    }
                }
            }
            if (const auto* users = json_field(*obj, "users")) {
                if (const auto* ua = users->as_array()) {
                    for (const auto& uv : *ua) {
                        if (const auto* uo = uv.as_object()) {
                            g.users.push_back(GroupUser{json_str(*uo, "name")});
                        }
                    }
                }
            }
            if (const auto* dgs = json_field(*obj, "device_groups")) {
                if (const auto* da = dgs->as_array()) {
                    for (const auto& dv : *da) {
                        if (const auto* do_obj = dv.as_object()) {
                            g.device_groups.push_back(DeviceGroup{json_str(*do_obj, "name")});
                        }
                    }
                }
            }
        }
    } catch (...) {
    }
    return g;
}

void Group::remove() {
    std::error_code ec;
    std::filesystem::remove(file(), ec);
}

// --- Status ------------------------------------------------------------------

std::filesystem::path Status::file() {
    return Config::path(config_suffix_file("status"));
}

std::unordered_map<std::string, std::string> Status::get_all() {
    std::unordered_map<std::string, std::string> out;
    const std::string raw = read_file_str(file());
    if (raw.empty()) return out;
    try {
        const toml::Document doc = toml::parse(raw);
        for (const auto& [k, v] : doc.root) {
            if (const auto* s = std::get_if<std::string>(&v.data)) out[k] = *s;
        }
    } catch (...) {
    }
    return out;
}

std::string Status::get(const std::string& k) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    const auto all = get_all();
    auto it = all.find(k);
    return it == all.end() ? std::string() : it->second;
}

void Status::set(const std::string& k, const std::string& v) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    auto all = get_all();
    if (v.empty()) {
        all.erase(k);
    } else {
        all[k] = v;
    }
    toml::Document doc;
    doc.root = to_toml_str_map(all);
    write_file_str_atomic(file(), toml::emit(doc));
}

// --- Policy Overrides & Mode Flags -------------------------------------------

void set_policy_overrides(const PolicyOverrides& overrides) {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    g_policy = overrides;
}

PolicyOverrides get_policy_overrides() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy;
}

void reset_policy_overrides() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    g_policy = PolicyOverrides{};
}

bool is_incoming_only() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.incoming_only || env_flag("RUSTDESK_INCOMING_ONLY");
}

bool is_outgoing_only() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.outgoing_only || env_flag("RUSTDESK_OUTGOING_ONLY");
}

bool is_disable_tcp_listen() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.disable_tcp_listen ||
           Config2::get_bool_option("disable-tcp-listen");
}

bool is_disable_settings() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.disable_settings;
}

bool is_disable_ab() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.disable_ab;
}

bool is_disable_account() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.disable_account;
}

bool is_disable_installation() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.disable_installation;
}

bool no_register_device() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.no_register_device;
}

bool is_disable_change_permanent_password() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.disable_change_permanent_password;
}

bool is_disable_change_id() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.disable_change_id;
}

bool is_disable_unlock_pin() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return g_policy.disable_unlock_pin;
}

bool use_ws() {
    return Config2::get_bool_option(config::keys::OPTION_ALLOW_WEBSOCKET);
}

bool allow_insecure_tls_fallback() {
    return Config2::get_bool_option(config::keys::OPTION_ALLOW_INSECURE_TLS_FALLBACK);
}

bool is_service_ipc_postfix(const std::string& postfix) {
    return postfix.empty() || postfix == "_cm" || postfix == "_service" || postfix == "_portable";
}

std::string ipc_path_for_uid(uint32_t uid, const std::string& postfix) {
    return "/tmp/" + std::string(kAppName) + "_ipc_" + std::to_string(uid) + postfix;
}

// --- Server & Host Key Confirmation Helpers ----------------------------------

std::string get_rendezvous_server() {
    {
        std::lock_guard<std::mutex> lk(g_ext_mutex);
        if (!g_policy.custom_rendezvous_server.empty()) {
            return g_policy.custom_rendezvous_server;
        }
    }
    const std::string opt = Config2::get_option("custom-rendezvous-server");
    if (!opt.empty()) return opt;
    const auto cfg2 = Config2::get();
    if (!cfg2.rendezvous_server.empty()) return cfg2.rendezvous_server;
    return kRendezvousServers[0];
}

std::vector<std::string> get_rendezvous_servers() {
    std::vector<std::string> out;
    const std::string primary = get_rendezvous_server();
    if (!primary.empty()) out.push_back(primary);
    for (size_t i = 0; i < kRendezvousServersCount; ++i) {
        const std::string s(kRendezvousServers[i]);
        if (std::find(out.begin(), out.end(), s) == out.end()) {
            out.push_back(s);
        }
    }
    return out;
}

bool get_host_key_confirmed(const std::string& host) {
    const auto cfg = Config::load();
    auto it = cfg.keys_confirmed.find(host);
    if (it != cfg.keys_confirmed.end()) return it->second;
    return cfg.key_confirmed;
}

void set_host_key_confirmed(const std::string& host, bool v) {
    auto cfg = Config::load();
    cfg.keys_confirmed[host] = v;
    cfg.key_confirmed = v;
    cfg.store();
}

// --- Preserving-Keys Config Merge Helpers ------------------------------------

bool set_config2_preserving_keys(Config2 incoming, const std::vector<std::string>& preserved_keys) {
    const auto current = Config2::get();
    for (const auto& key : preserved_keys) {
        auto it = current.options.find(key);
        if (it != current.options.end()) {
            incoming.options[key] = it->second;
        } else {
            incoming.options.erase(key);
        }
    }
    Config2::set(incoming);
    return true;
}

void set_options_preserving_keys(std::unordered_map<std::string, std::string> incoming,
                                 const std::vector<std::string>& preserved_keys) {
    const auto current = Config2::get_options();
    for (const auto& key : preserved_keys) {
        auto it = current.find(key);
        if (it != current.end()) {
            incoming[key] = it->second;
        } else {
            incoming.erase(key);
        }
    }
    Config2::set_options(incoming);
}

// --- Permanent Password Config Integration -----------------------------------

bool set_permanent_password(const std::string& password) {
    if (is_disable_change_permanent_password()) {
        return false;
    }
    if (password.empty()) {
        Config::set_password("");
        return true;
    }
    std::string salt = Config::get_salt();
    if (salt.empty()) {
        salt = Config::get_auto_password(kDefaultSaltLen);
        Config::set_salt(salt);
    }
    const auto h1 = compute_permanent_password_h1(password, salt);
    const auto enc = encode_permanent_password_encrypted_storage_from_h1(h1);
    if (!enc.has_value()) {
        return false;
    }
    Config::set_password(*enc);
    return true;
}

std::pair<std::string, std::string> get_local_permanent_password_storage_and_salt() {
    return {Config::get_password(), Config::get_salt()};
}

bool set_permanent_password_storage_for_sync(const std::string& storage, const std::string& salt) {
    if (storage.empty()) {
        Config::set_password("");
        if (!salt.empty()) Config::set_salt(salt);
        return true;
    }
    if (!local_permanent_password_storage_is_usable_for_auth(storage, salt)) {
        return false;
    }
    Config::set_salt(salt);
    Config::set_password(storage);
    return true;
}

std::pair<std::string, std::string> get_preset_password_storage_and_salt() {
    std::lock_guard<std::mutex> lk(g_ext_mutex);
    return {g_policy.preset_password, g_policy.preset_salt};
}

bool has_local_permanent_password() {
    const auto [storage, salt] = get_local_permanent_password_storage_and_salt();
    return local_permanent_password_storage_is_usable_for_auth(storage, salt);
}

bool is_using_preset_password() {
    if (has_local_permanent_password()) return false;
    const auto [pstorage, psalt] = get_preset_password_storage_and_salt();
    return preset_permanent_password_storage_is_usable_for_auth(pstorage, psalt);
}

bool has_permanent_password() {
    return has_local_permanent_password() || is_using_preset_password();
}

std::string get_effective_permanent_password_salt() {
    if (has_local_permanent_password()) {
        return Config::get_salt();
    }
    const auto [pstorage, psalt] = get_preset_password_storage_and_salt();
    if (preset_permanent_password_storage_is_usable_for_auth(pstorage, psalt)) {
        return psalt;
    }
    return Config::get_salt();
}

// --- Trusted Device v2 Config Storage ----------------------------------------

std::string get_trusted_devices_v2() {
    return Config2::get_option("trusted-devices-v2");
}

std::pair<std::string, std::string> get_trusted_device_stores() {
    return {Config2::get_option("trusted-devices"), Config2::get_option("trusted-devices-v2")};
}

bool has_trusted_devices_v2() {
    return !get_trusted_devices_v2().empty();
}

void set_trusted_devices_v2(const std::string& value) {
    Config2::set_option("trusted-devices-v2", value);
}

std::string get_peer_trusted_device_v2(const std::string& peer_id) {
    const auto pc = PeerConfig::load(peer_id);
    auto it = pc.options.find("trusted-device-v2");
    return it == pc.options.end() ? std::string() : it->second;
}

void set_peer_trusted_device_v2(const std::string& peer_id, const std::string& token_blob) {
    auto pc = PeerConfig::load(peer_id);
    if (token_blob.empty()) {
        pc.options.erase("trusted-device-v2");
    } else {
        pc.options["trusted-device-v2"] = token_blob;
    }
    pc.store(peer_id);
}

// --- Batch Peer Queries ------------------------------------------------------

bool peer_exists(const std::string& id) {
    std::error_code ec;
    return std::filesystem::exists(PeerConfig::path(id), ec);
}

std::vector<std::pair<std::string, PeerConfig>> batch_peers(const std::vector<std::string>& ids,
                                                            size_t max_count) {
    std::vector<std::pair<std::string, PeerConfig>> out;
    const size_t limit = std::min(ids.size(), max_count);
    out.reserve(limit);
    for (size_t i = 0; i < limit; ++i) {
        if (peer_exists(ids[i])) {
            out.emplace_back(ids[i], PeerConfig::load(ids[i]));
        }
    }
    return out;
}

}  // namespace hbb_common
