// SPDX-License-Identifier: AGPL-3.0-only
// config.cpp — implementation of the M03 config subset (see config.hpp).
#include <hbb_common/config.hpp>

#include <sodium.h>

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <stdexcept>
#include <system_error>

namespace hbb_common {
namespace {

std::mutex g_config_mu;
Config g_config;
bool g_config_loaded = false;

std::mutex g_config2_mu;
Config2 g_config2;
bool g_config2_loaded = false;

std::mutex g_peer_mu;

std::mutex g_online_mu;
std::unordered_map<std::string, int64_t> g_online;

const char kNumChars[] = "0123456789";
const char kChars[] = "23456789abcdefghijkmnpqrstuvwxyz";

std::string getenv_str(const char* name) {
    const char* v = std::getenv(name);
    return v == nullptr ? "" : v;
}

void ensure_parent(const std::filesystem::path& p) {
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
}

std::optional<std::string> read_text(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return std::nullopt;
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return s;
}

void write_text_atomic(const std::filesystem::path& p, const std::string& text) {
    ensure_parent(p);
    const auto tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw std::runtime_error("cannot write " + tmp);
        f << text;
        f.flush();
        if (!f) throw std::runtime_error("write failed " + tmp);
    }
    std::error_code ec;
    std::filesystem::rename(tmp, p, ec);
    if (ec) {
        std::filesystem::remove(p, ec);
        std::filesystem::rename(tmp, p, ec);
        if (ec) throw std::runtime_error("rename failed " + p.string());
    }
}

std::filesystem::path with_toml_extension(std::filesystem::path p) {
    if (p.has_extension()) {
        p.replace_extension(p.extension().string() + ".toml");
    } else {
        p.replace_extension("toml");
    }
    return p;
}

std::string to_string_or(const toml::Table& t, const char* key, const std::string& def = "") {
    const auto it = t.find(key);
    if (it == t.end() || !it->second.is_string()) return def;
    return std::get<std::string>(it->second.data);
}

int64_t to_int_or(const toml::Table& t, const char* key, int64_t def = 0) {
    const auto it = t.find(key);
    if (it == t.end() || !it->second.is_int()) return def;
    return std::get<int64_t>(it->second.data);
}

bool to_bool_or(const toml::Table& t, const char* key, bool def = false) {
    const auto it = t.find(key);
    if (it == t.end() || !it->second.is_bool()) return def;
    return std::get<bool>(it->second.data);
}

std::vector<uint8_t> to_bytes(const toml::Value& v) {
    std::vector<uint8_t> out;
    if (!v.is_array()) return out;
    for (const auto& x : std::get<toml::Value::Array>(v.data)) {
        if (x.is_int()) out.push_back(static_cast<uint8_t>(std::get<int64_t>(x.data)));
    }
    return out;
}

toml::Value bytes_to_toml(const std::vector<uint8_t>& v) {
    toml::Value::Array a;
    for (const auto b : v) a.emplace_back(static_cast<int64_t>(b));
    return toml::Value(std::move(a));
}

toml::Value size_to_toml(const Size& s) {
    toml::Value::Array a;
    for (const auto x : s) a.emplace_back(static_cast<int64_t>(x));
    return toml::Value(std::move(a));
}

Size to_size(const toml::Value& v) {
    Size s = {0, 0, 0, 0};
    if (!v.is_array()) return s;
    const auto& a = std::get<toml::Value::Array>(v.data);
    for (size_t i = 0; i < a.size() && i < 4; ++i) {
        if (a[i].is_int()) s[i] = static_cast<int32_t>(std::get<int64_t>(a[i].data));
    }
    return s;
}

toml::Value string_map_to_toml(const std::unordered_map<std::string, std::string>& m) {
    toml::Value::Array a;
    for (const auto& [k, v] : m) {
        toml::Value::Array kv;
        kv.emplace_back(k);
        kv.emplace_back(v);
        a.emplace_back(std::move(kv));
    }
    return toml::Value(std::move(a));
}

void toml_to_string_map(const toml::Value& v, std::unordered_map<std::string, std::string>& m) {
    if (!v.is_array()) return;
    for (const auto& e : std::get<toml::Value::Array>(v.data)) {
        if (!e.is_array()) continue;
        const auto& kv = std::get<toml::Value::Array>(e.data);
        if (kv.size() < 2 || !kv[0].is_string() || !kv[1].is_string()) continue;
        m[std::get<std::string>(kv[0].data)] = std::get<std::string>(kv[1].data);
    }
}

void ensure_config_loaded() {
    if (g_config_loaded) return;
    g_config = Config::load();
    g_config_loaded = true;
}

void ensure_config2_loaded() {
    if (g_config2_loaded) return;
    g_config2 = Config2::load();
    g_config2_loaded = true;
}

std::vector<uint8_t> mac_bytes() {
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator("/sys/class/net", ec)) {
        const auto addr = e.path() / "address";
        auto text = read_text(addr);
        if (!text) continue;
        unsigned b[6] = {};
        if (std::sscanf(text->c_str(), "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4],
                        &b[5]) != 6) {
            continue;
        }
        std::vector<uint8_t> out;
        bool nonzero = false;
        for (const auto x : b) {
            out.push_back(static_cast<uint8_t>(x));
            nonzero = nonzero || x != 0;
        }
        if (nonzero) return out;
    }
    return {};
}

std::random_device& rd() {
    static std::random_device r;
    return r;
}

}  // namespace

// --- Config ------------------------------------------------------------------

toml::Table Config_to_toml(const Config& c) {
    toml::Table t;
    t["id"] = toml::Value(c.id);
    t["password"] = toml::Value(c.password);
    t["salt"] = toml::Value(c.salt);
    toml::Value::Array kp;
    kp.emplace_back(bytes_to_toml(c.key_pair.first));
    kp.emplace_back(bytes_to_toml(c.key_pair.second));
    t["key_pair"] = toml::Value(std::move(kp));
    t["key_confirmed"] = toml::Value(c.key_confirmed);
    toml::Value::Array kc;
    for (const auto& [k, v] : c.keys_confirmed) {
        toml::Value::Array kv;
        kv.emplace_back(k);
        kv.emplace_back(v);
        kc.emplace_back(std::move(kv));
    }
    t["keys_confirmed"] = toml::Value(std::move(kc));
    return t;
}

Config Config_from_toml(const toml::Table& t) {
    Config c;
    c.id = to_string_or(t, "id");
    c.password = to_string_or(t, "password");
    c.salt = to_string_or(t, "salt");
    const auto kp = t.find("key_pair");
    if (kp != t.end() && kp->second.is_array()) {
        const auto& a = std::get<toml::Value::Array>(kp->second.data);
        if (a.size() >= 2) {
            c.key_pair.first = to_bytes(a[0]);
            c.key_pair.second = to_bytes(a[1]);
        }
    }
    c.key_confirmed = to_bool_or(t, "key_confirmed");
    const auto kc = t.find("keys_confirmed");
    if (kc != t.end() && kc->second.is_array()) {
        for (const auto& e : std::get<toml::Value::Array>(kc->second.data)) {
            if (!e.is_array()) continue;
            const auto& kv = std::get<toml::Value::Array>(e.data);
            if (kv.size() >= 2 && kv[0].is_string() && kv[1].is_bool()) {
                c.keys_confirmed[std::get<std::string>(kv[0].data)] =
                    std::get<bool>(kv[1].data);
            }
        }
    }
    return c;
}

Config Config::load() {
    const auto text = read_text(file());
    if (!text) return Config{};
    try {
        const auto doc = toml::parse(*text);
        return Config_from_toml(doc.root);
    } catch (const std::exception&) {
        return Config{};
    }
}

void Config::store() const {
    toml::Document doc;
    doc.root = Config_to_toml(*this);
    write_text_atomic(file(), toml::emit(doc));
}

std::filesystem::path Config::get_home() {
    const auto h = getenv_str("HOME");
    if (!h.empty()) return h;
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec) return cwd;
    return std::filesystem::temp_directory_path();
}

std::filesystem::path Config::path(const std::filesystem::path& p) {
    std::filesystem::path base;
    const auto xdg = getenv_str("XDG_CONFIG_HOME");
    if (!xdg.empty()) {
        base = xdg;
    } else {
        base = get_home() / ".config";
    }
    auto out = base / kAppName;
    if (!p.empty()) out /= p;
    return out;
}

std::filesystem::path Config::file() {
    return with_toml_extension(path(kAppName));
}

std::filesystem::path Config::log_path() {
    auto p = get_home() / ".local" / "share" / "logs" / kAppName;
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return p;
}

std::string Config::ipc_path(const std::string& postfix) {
    const bool service = postfix == "_service" || postfix.rfind("_uinput_", 0) == 0;
    std::filesystem::path dir =
        service ? std::filesystem::path("/tmp") / (std::string(kAppName) + "-service")
                : std::filesystem::path("/tmp") /
                      (std::string(kAppName) + "-" + std::to_string(::geteuid()));
    dir /= "ipc" + postfix;
    return dir.string();
}

std::filesystem::path Config::icon_path() {
    auto p = path("icons");
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    if (ec) return std::filesystem::temp_directory_path();
    return p;
}

SocketAddr Config::get_any_listen_addr(bool is_ipv4) {
    SocketAddr a;
    a.is_v6 = !is_ipv4;
    a.port = 0;
    return a;
}

std::string Config::get_auto_id() {
    const auto mac = mac_bytes();
    if (mac.size() >= 6) {
        uint32_t id = 0;
        for (size_t i = 2; i < 6; ++i) id = (id << 8) | mac[i];
        id &= 0x1FFFFFFF;
        return std::to_string(id);
    }
    std::uniform_int_distribution<uint32_t> dist(100000000, 999999999);
    return std::to_string(dist(rd()));
}

std::string Config::get_auto_password(size_t length) {
    std::string out;
    out.reserve(length);
    const size_t n = sizeof(kChars) - 1;
    for (size_t i = 0; i < length; ++i) out.push_back(kChars[rd()() % n]);
    return out;
}

std::string Config::get_auto_numeric_password(size_t length) {
    std::string out;
    out.reserve(length);
    const size_t n = sizeof(kNumChars) - 1;
    for (size_t i = 0; i < length; ++i) out.push_back(kNumChars[rd()() % n]);
    return out;
}

std::string Config::get_id() {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    if (g_config.id.empty()) {
        g_config.id = get_auto_id();
        g_config.store();
    }
    return g_config.id;
}

void Config::set_id(const std::string& id) {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    g_config.id = id;
    g_config.store();
}

void Config::update_id() {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    g_config.id = get_auto_id();
    g_config.store();
}

bool Config::get_key_confirmed() {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    return g_config.key_confirmed;
}

void Config::set_key_confirmed(bool v) {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    g_config.key_confirmed = v;
    g_config.store();
}

KeyPair Config::get_key_pair() {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    if (g_config.key_pair.first.empty() || g_config.key_pair.second.empty()) {
        if (sodium_init() < 0) throw std::runtime_error("sodium_init failed");
        std::vector<uint8_t> pk(crypto_sign_PUBLICKEYBYTES);
        std::vector<uint8_t> sk(crypto_sign_SECRETKEYBYTES);
        crypto_sign_keypair(pk.data(), sk.data());
        g_config.key_pair = {std::move(sk), std::move(pk)};
        g_config.store();
    }
    return g_config.key_pair;
}

KeyPair Config::get_existing_key_pair() {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    return g_config.key_pair;
}

void Config::set_key_pair(const KeyPair& pair) {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    g_config.key_pair = pair;
    g_config.store();
}

std::string Config::get_password() {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    return g_config.password;
}

void Config::set_password(const std::string& v) {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    g_config.password = v;
    g_config.store();
}

std::string Config::get_salt() {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    return g_config.salt;
}

void Config::set_salt(const std::string& v) {
    std::lock_guard<std::mutex> l(g_config_mu);
    ensure_config_loaded();
    g_config.salt = v;
    g_config.store();
}

// --- Config2 -----------------------------------------------------------------

toml::Table Config2_to_toml(const Config2& c) {
    toml::Table t;
    t["rendezvous_server"] = toml::Value(c.rendezvous_server);
    t["nat_type"] = toml::Value(static_cast<int64_t>(c.nat_type));
    t["serial"] = toml::Value(static_cast<int64_t>(c.serial));
    t["unlock_pin"] = toml::Value(c.unlock_pin);
    if (c.socks) {
        toml::Value::Array s;
        s.emplace_back(c.socks->proxy);
        s.emplace_back(c.socks->username);
        s.emplace_back(c.socks->password);
        t["socks"] = toml::Value(std::move(s));
    }
    t["options"] = string_map_to_toml(c.options);
    return t;
}

Config2 Config2_from_toml(const toml::Table& t) {
    Config2 c;
    c.rendezvous_server = to_string_or(t, "rendezvous_server");
    c.nat_type = static_cast<int32_t>(to_int_or(t, "nat_type"));
    c.serial = static_cast<int32_t>(to_int_or(t, "serial", kSerial));
    c.unlock_pin = to_string_or(t, "unlock_pin");
    const auto s = t.find("socks");
    if (s != t.end() && s->second.is_array()) {
        const auto& a = std::get<toml::Value::Array>(s->second.data);
        if (a.size() >= 3 && a[0].is_string() && a[1].is_string() && a[2].is_string()) {
            c.socks = Socks5Server{std::get<std::string>(a[0].data),
                                   std::get<std::string>(a[1].data),
                                   std::get<std::string>(a[2].data)};
        }
    }
    const auto o = t.find("options");
    if (o != t.end()) toml_to_string_map(o->second, c.options);
    return c;
}

Config2 Config2::load() {
    const auto text = read_text(file());
    if (!text) return Config2{};
    try {
        return Config2_from_toml(toml::parse(*text).root);
    } catch (const std::exception&) {
        return Config2{};
    }
}

void Config2::store() const {
    toml::Document doc;
    doc.root = Config2_to_toml(*this);
    write_text_atomic(file(), toml::emit(doc));
}

std::filesystem::path Config2::file() {
    return with_toml_extension(Config::path(std::string(kAppName) + "2"));
}

Config2 Config2::get() {
    std::lock_guard<std::mutex> l(g_config2_mu);
    ensure_config2_loaded();
    return g_config2;
}

void Config2::set(const Config2& cfg) {
    std::lock_guard<std::mutex> l(g_config2_mu);
    g_config2 = cfg;
    g_config2_loaded = true;
    g_config2.store();
}

int32_t Config2::get_nat_type() { return get().nat_type; }
void Config2::set_nat_type(int32_t v) {
    auto c = get();
    c.nat_type = v;
    set(c);
}
int32_t Config2::get_serial() { return get().serial; }
void Config2::set_serial(int32_t v) {
    auto c = get();
    c.serial = v;
    set(c);
}
std::string Config2::get_unlock_pin() { return get().unlock_pin; }
void Config2::set_unlock_pin(const std::string& v) {
    auto c = get();
    c.unlock_pin = v;
    set(c);
}

std::unordered_map<std::string, std::string> Config2::get_options() { return get().options; }
void Config2::set_options(const std::unordered_map<std::string, std::string>& v) {
    auto c = get();
    c.options = v;
    set(c);
}

std::string Config2::get_option(const std::string& k) {
    const auto c = get();
    const auto it = c.options.find(k);
    return it == c.options.end() ? "" : it->second;
}

void Config2::set_option(const std::string& k, const std::string& v) {
    auto c = get();
    if (v.empty()) {
        c.options.erase(k);
    } else {
        c.options[k] = v;
    }
    set(c);
}

bool Config2::get_bool_option(const std::string& k) { return option2bool(k, get_option(k)); }

std::optional<Socks5Server> Config2::get_socks() { return get().socks; }
void Config2::set_socks(const std::optional<Socks5Server>& v) {
    auto c = get();
    c.socks = v;
    set(c);
}
bool Config2::is_proxy() { return get().socks.has_value(); }
NetworkType Config2::get_network_type() {
    return is_proxy() ? NetworkType::ProxySocks : NetworkType::Direct;
}

bool option2bool(const std::string& option, const std::string& value) {
    if (option.rfind("enable-", 0) == 0) return value != "N";
    if (option.rfind("allow-", 0) == 0 || option == "stop-service" ||
        option == "direct-server" || option == "force-always-relay") {
        return value == "Y";
    }
    return value != "N";
}

// --- PeerConfig --------------------------------------------------------------

toml::Table PeerConfig_to_toml(const PeerConfig& c) {
    toml::Table t;
    t["password"] = bytes_to_toml(c.password);
    t["size"] = size_to_toml(c.size);
    t["size_ft"] = size_to_toml(c.size_ft);
    t["size_pf"] = size_to_toml(c.size_pf);
    t["view_style"] = toml::Value(c.view_style);
    t["scroll_style"] = toml::Value(c.scroll_style);
    t["edge_scroll_edge_thickness"] = toml::Value(static_cast<int64_t>(c.edge_scroll_edge_thickness));
    t["image_quality"] = toml::Value(c.image_quality);
    toml::Value::Array ciq;
    for (const auto x : c.custom_image_quality) ciq.emplace_back(static_cast<int64_t>(x));
    t["custom_image_quality"] = toml::Value(std::move(ciq));
    t["show_remote_cursor"] = toml::Value(c.show_remote_cursor);
    t["lock_after_session_end"] = toml::Value(c.lock_after_session_end);
    t["terminal_persistent"] = toml::Value(c.terminal_persistent);
    t["privacy_mode"] = toml::Value(c.privacy_mode);
    t["allow_swap_key"] = toml::Value(c.allow_swap_key);
    toml::Value::Array pf;
    for (const auto& [lp, host, rp] : c.port_forwards) {
        toml::Value::Array e;
        e.emplace_back(static_cast<int64_t>(lp));
        e.emplace_back(host);
        e.emplace_back(static_cast<int64_t>(rp));
        pf.emplace_back(std::move(e));
    }
    t["port_forwards"] = toml::Value(std::move(pf));
    t["direct_failures"] = toml::Value(static_cast<int64_t>(c.direct_failures));
    t["disable_audio"] = toml::Value(c.disable_audio);
    t["disable_clipboard"] = toml::Value(c.disable_clipboard);
    t["enable_file_copy_paste"] = toml::Value(c.enable_file_copy_paste);
    t["show_quality_monitor"] = toml::Value(c.show_quality_monitor);
    t["follow_remote_cursor"] = toml::Value(c.follow_remote_cursor);
    t["follow_remote_window"] = toml::Value(c.follow_remote_window);
    t["keyboard_mode"] = toml::Value(c.keyboard_mode);
    t["view_only"] = toml::Value(c.view_only);
    t["show_my_cursor"] = toml::Value(c.show_my_cursor);
    t["sync_init_clipboard"] = toml::Value(c.sync_init_clipboard);
    t["reverse_mouse_wheel"] = toml::Value(c.reverse_mouse_wheel);
    t["displays_as_individual_windows"] = toml::Value(c.displays_as_individual_windows);
    t["use_all_my_displays_for_the_remote_session"] =
        toml::Value(c.use_all_my_displays_for_the_remote_session);
    t["trackpad-speed"] = toml::Value(static_cast<int64_t>(c.trackpad_speed));
    toml::Value::Array cr;
    for (const auto& [name, r] : c.custom_resolutions) {
        toml::Value::Array e;
        e.emplace_back(name);
        e.emplace_back(static_cast<int64_t>(r.w));
        e.emplace_back(static_cast<int64_t>(r.h));
        cr.emplace_back(std::move(e));
    }
    t["custom_resolutions"] = toml::Value(std::move(cr));
    t["options"] = string_map_to_toml(c.options);
    t["ui_flutter"] = string_map_to_toml(c.ui_flutter);
    toml::Value::Array info;
    info.emplace_back(c.info.username);
    info.emplace_back(c.info.hostname);
    info.emplace_back(c.info.platform);
    t["info"] = toml::Value(std::move(info));
    toml::Value::Array tr;
    toml::Value::Array wj;
    for (const auto& s : c.transfer.write_jobs) wj.emplace_back(s);
    toml::Value::Array rj;
    for (const auto& s : c.transfer.read_jobs) rj.emplace_back(s);
    tr.emplace_back(std::move(wj));
    tr.emplace_back(std::move(rj));
    t["transfer"] = toml::Value(std::move(tr));
    return t;
}

PeerConfig PeerConfig_from_toml(const toml::Table& t) {
    PeerConfig c;
    if (const auto it = t.find("password"); it != t.end()) c.password = to_bytes(it->second);
    if (const auto it = t.find("size"); it != t.end()) c.size = to_size(it->second);
    if (const auto it = t.find("size_ft"); it != t.end()) c.size_ft = to_size(it->second);
    if (const auto it = t.find("size_pf"); it != t.end()) c.size_pf = to_size(it->second);
    c.view_style = to_string_or(t, "view_style", "original");
    c.scroll_style = to_string_or(t, "scroll_style");
    c.edge_scroll_edge_thickness = static_cast<int32_t>(to_int_or(t, "edge_scroll_edge_thickness"));
    c.image_quality = to_string_or(t, "image_quality", "balanced");
    if (const auto it = t.find("custom_image_quality"); it != t.end() && it->second.is_array()) {
        for (const auto& v : std::get<toml::Value::Array>(it->second.data)) {
            if (v.is_int()) c.custom_image_quality.push_back(static_cast<int32_t>(std::get<int64_t>(v.data)));
        }
    }
    c.show_remote_cursor = to_bool_or(t, "show_remote_cursor");
    c.lock_after_session_end = to_bool_or(t, "lock_after_session_end");
    c.terminal_persistent = to_bool_or(t, "terminal_persistent");
    c.privacy_mode = to_bool_or(t, "privacy_mode");
    c.allow_swap_key = to_bool_or(t, "allow_swap_key");
    if (const auto it = t.find("port_forwards"); it != t.end() && it->second.is_array()) {
        for (const auto& e : std::get<toml::Value::Array>(it->second.data)) {
            if (!e.is_array()) continue;
            const auto& a = std::get<toml::Value::Array>(e.data);
            if (a.size() >= 3 && a[0].is_int() && a[1].is_string() && a[2].is_int()) {
                c.port_forwards.emplace_back(static_cast<int32_t>(std::get<int64_t>(a[0].data)),
                                             std::get<std::string>(a[1].data),
                                             static_cast<int32_t>(std::get<int64_t>(a[2].data)));
            }
        }
    }
    c.direct_failures = static_cast<int32_t>(to_int_or(t, "direct_failures"));
    c.disable_audio = to_bool_or(t, "disable_audio");
    c.disable_clipboard = to_bool_or(t, "disable_clipboard");
    c.enable_file_copy_paste = to_bool_or(t, "enable_file_copy_paste");
    c.show_quality_monitor = to_bool_or(t, "show_quality_monitor");
    c.follow_remote_cursor = to_bool_or(t, "follow_remote_cursor");
    c.follow_remote_window = to_bool_or(t, "follow_remote_window");
    c.keyboard_mode = to_string_or(t, "keyboard_mode");
    c.view_only = to_bool_or(t, "view_only");
    c.show_my_cursor = to_bool_or(t, "show_my_cursor");
    c.sync_init_clipboard = to_bool_or(t, "sync_init_clipboard");
    c.reverse_mouse_wheel = to_string_or(t, "reverse_mouse_wheel");
    c.displays_as_individual_windows = to_string_or(t, "displays_as_individual_windows");
    c.use_all_my_displays_for_the_remote_session =
        to_string_or(t, "use_all_my_displays_for_the_remote_session");
    c.trackpad_speed = static_cast<int32_t>(to_int_or(t, "trackpad-speed"));
    if (const auto it = t.find("custom_resolutions"); it != t.end() && it->second.is_array()) {
        for (const auto& e : std::get<toml::Value::Array>(it->second.data)) {
            if (!e.is_array()) continue;
            const auto& a = std::get<toml::Value::Array>(e.data);
            if (a.size() >= 3 && a[0].is_string() && a[1].is_int() && a[2].is_int()) {
                c.custom_resolutions[std::get<std::string>(a[0].data)] = Resolution{
                    static_cast<int32_t>(std::get<int64_t>(a[1].data)),
                    static_cast<int32_t>(std::get<int64_t>(a[2].data))};
            }
        }
    }
    if (const auto it = t.find("options"); it != t.end()) toml_to_string_map(it->second, c.options);
    if (const auto it = t.find("ui_flutter"); it != t.end()) toml_to_string_map(it->second, c.ui_flutter);
    if (const auto it = t.find("info"); it != t.end() && it->second.is_array()) {
        const auto& a = std::get<toml::Value::Array>(it->second.data);
        if (a.size() >= 3) {
            if (a[0].is_string()) c.info.username = std::get<std::string>(a[0].data);
            if (a[1].is_string()) c.info.hostname = std::get<std::string>(a[1].data);
            if (a[2].is_string()) c.info.platform = std::get<std::string>(a[2].data);
        }
    }
    if (const auto it = t.find("transfer"); it != t.end() && it->second.is_array()) {
        const auto& a = std::get<toml::Value::Array>(it->second.data);
        if (a.size() >= 2) {
            auto read_list = [](const toml::Value& v, std::vector<std::string>& out) {
                if (!v.is_array()) return;
                for (const auto& s : std::get<toml::Value::Array>(v.data)) {
                    if (s.is_string()) out.push_back(std::get<std::string>(s.data));
                }
            };
            read_list(a[0], c.transfer.write_jobs);
            read_list(a[1], c.transfer.read_jobs);
        }
    }
    return c;
}

std::filesystem::path PeerConfig::path(const std::string& id) {
    std::string safe;
    safe.reserve(id.size());
    for (const char ch : id) {
        if (ch == '<' || ch == '>' || ch == ':' || ch == '/' || ch == '\\' || ch == '|' ||
            ch == '?' || ch == '*') {
            safe.push_back('_');
        } else {
            safe.push_back(ch);
        }
    }
    return with_toml_extension(Config::path(std::filesystem::path("peers") / safe));
}

PeerConfig PeerConfig::load(const std::string& id) {
    const auto text = read_text(path(id));
    if (!text) return PeerConfig{};
    try {
        return PeerConfig_from_toml(toml::parse(*text).root);
    } catch (const std::exception&) {
        return PeerConfig{};
    }
}

void PeerConfig::store(const std::string& id) const {
    std::lock_guard<std::mutex> l(g_peer_mu);
    toml::Document doc;
    doc.root = PeerConfig_to_toml(*this);
    write_text_atomic(path(id), toml::emit(doc));
}

void PeerConfig::remove(const std::string& id) {
    std::lock_guard<std::mutex> l(g_peer_mu);
    std::error_code ec;
    std::filesystem::remove(path(id), ec);
}

std::vector<std::tuple<std::string, std::chrono::system_clock::time_point, PeerConfig>>
PeerConfig::peers() {
    std::vector<std::tuple<std::string, std::chrono::system_clock::time_point, PeerConfig>> out;
    std::error_code ec;
    const auto dir = Config::path("peers");
    if (!std::filesystem::is_directory(dir, ec)) return out;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        auto name = e.path().filename().string();
        if (name.size() > 5 && name.substr(name.size() - 5) == ".toml") {
            name.resize(name.size() - 5);
        }
        auto cfg = PeerConfig::load(name);
        struct stat st {};
        std::chrono::system_clock::time_point tp{};
        if (::stat(e.path().c_str(), &st) == 0) {
            tp = std::chrono::system_clock::time_point(
                std::chrono::seconds(st.st_mtime));
        }
        out.emplace_back(name, tp, std::move(cfg));
    }
    return out;
}

// --- ONLINE ------------------------------------------------------------------

int64_t get_online_state() {
    std::lock_guard<std::mutex> l(g_online_mu);
    int64_t m = 0;
    for (const auto& [k, v] : g_online) {
        (void)k;
        m = std::max(m, v);
    }
    return m;
}

void update_latency(const std::string& host, int64_t latency) {
    std::lock_guard<std::mutex> l(g_online_mu);
    g_online[host] = latency;
}

void reset_online() {
    std::lock_guard<std::mutex> l(g_online_mu);
    g_online.clear();
}

}  // namespace hbb_common
