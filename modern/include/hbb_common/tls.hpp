// SPDX-License-Identifier: AGPL-3.0-only
// tls.hpp — translation of modern libs/hbb_common/src/tls.rs.
// Per-domain TLS policy cache used by the WebSocket/HTTP clients.
#pragma once

#include <optional>
#include <string>

namespace hbb_common {

enum class TlsType { Plain, NativeTls, Rustls };

bool is_plain(const std::string& url);
std::string get_domain_and_port_from_url(const std::string& url);

void upsert_tls_cache(const std::string& url, TlsType tls_type,
                      bool danger_accept_invalid_cert);
void reset_tls_cache();
std::optional<TlsType> get_cached_tls_type(const std::string& url);
std::optional<bool> get_cached_tls_accept_invalid_cert(const std::string& url);

}  // namespace hbb_common
