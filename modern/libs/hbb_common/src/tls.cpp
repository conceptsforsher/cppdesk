// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/tls.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/config_keys.hpp>

#include <mutex>
#include <unordered_map>

namespace hbb_common {
namespace {

std::mutex g_tls_mu;
std::unordered_map<std::string, TlsType> g_tls_type;
std::unordered_map<std::string, bool> g_tls_danger;

bool allow_insecure_tls_fallback() {
    return Config2::get_bool_option(config::keys::OPTION_ALLOW_INSECURE_TLS_FALLBACK);
}

}  // namespace

bool is_plain(const std::string& url) {
    return url.rfind("ws://", 0) == 0 || url.rfind("http://", 0) == 0;
}

std::string get_domain_and_port_from_url(const std::string& url) {
    const size_t scheme = url.find("://");
    const size_t scheme_end = scheme == std::string::npos ? 0 : scheme + 3;
    const std::string rest = url.substr(scheme_end);
    const size_t at = rest.rfind('@');
    const std::string after_at = at == std::string::npos ? rest : rest.substr(at + 1);
    const size_t end = after_at.find_first_of("/?");
    return after_at.substr(0, end);
}

void upsert_tls_cache(const std::string& url, TlsType tls_type,
                      bool danger_accept_invalid_cert) {
    if (is_plain(url)) return;
    const std::string domain_port = get_domain_and_port_from_url(url);
    std::lock_guard<std::mutex> l(g_tls_mu);
    g_tls_type[domain_port] = tls_type;
    g_tls_danger[domain_port] = danger_accept_invalid_cert;
}

void reset_tls_cache() {
    std::lock_guard<std::mutex> l(g_tls_mu);
    g_tls_type.clear();
    g_tls_danger.clear();
}

std::optional<TlsType> get_cached_tls_type(const std::string& url) {
    if (is_plain(url)) return TlsType::Plain;
    const std::string domain_port = get_domain_and_port_from_url(url);
    std::lock_guard<std::mutex> l(g_tls_mu);
    const auto it = g_tls_type.find(domain_port);
    if (it == g_tls_type.end()) return std::nullopt;
    return it->second;
}

std::optional<bool> get_cached_tls_accept_invalid_cert(const std::string& url) {
    if (!allow_insecure_tls_fallback()) return false;
    if (is_plain(url)) return false;
    const std::string domain_port = get_domain_and_port_from_url(url);
    std::lock_guard<std::mutex> l(g_tls_mu);
    const auto it = g_tls_danger.find(domain_port);
    if (it == g_tls_danger.end()) return std::nullopt;
    return it->second;
}

}  // namespace hbb_common
