// SPDX-License-Identifier: AGPL-3.0-only
// socket_client.hpp — translation of modern libs/hbb_common/src/socket_client.rs
// (pure host/port helpers). The connect_* helpers depend on websocket/proxy
// and arrive with those transports.
#pragma once

#include <optional>
#include <string>
#include <utility>

namespace hbb_common {

std::string check_port(const std::string& host, int32_t port);
std::string increase_port(const std::string& host, int32_t offset);
std::optional<std::pair<std::string, int32_t>> split_host_port(const std::string& host);

// "" when valid, otherwise the error string (upstream contract).
std::string test_if_valid_server(const std::string& host, bool test_with_proxy);
std::string test_if_valid_server_for_proxy_(const std::string& host);

// NAT64 helper: append ".nip.io" to a bare IPv4 when !ipv4.
std::string ipv4_to_ipv6(const std::string& addr, bool ipv4);

}  // namespace hbb_common
