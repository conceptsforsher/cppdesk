// SPDX-License-Identifier: AGPL-3.0-only
// test_socket_client.cpp — M05d host/port helpers (upstream tests).
#include <hbb_common/socket_client.hpp>

#include <cstdio>
#include <stdexcept>
#include <string>

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

void test_check_and_increase() {
    using hbb_common::check_port;
    using hbb_common::increase_port;
    REQUIRE(check_port("[1:2]:12", 32) == "[1:2]:12");
    REQUIRE(check_port("1:2", 32) == "[1:2]:32");
    REQUIRE(check_port("z1:2", 32) == "z1:2");
    REQUIRE(check_port("1.1.1.1", 32) == "1.1.1.1:32");
    REQUIRE(check_port("1.1.1.1:32", 32) == "1.1.1.1:32");
    REQUIRE(check_port("test.com:32", 0) == "test.com:32");

    REQUIRE(increase_port("[1:2]:12", 1) == "[1:2]:13");
    REQUIRE(increase_port("1.2.2.4:12", 1) == "1.2.2.4:13");
    REQUIRE(increase_port("1.2.2.4", 1) == "1.2.2.4");
    REQUIRE(increase_port("test.com", 1) == "test.com");
    REQUIRE(increase_port("test.com:13", 4) == "test.com:17");
    REQUIRE(increase_port("1:13", 4) == "1:13");
    REQUIRE(increase_port("22:1:13", 4) == "22:1:13");
    REQUIRE(increase_port("z1:2", 1) == "z1:3");
}

void test_split() {
    using hbb_common::split_host_port;
    auto a = split_host_port("[1:2]:12");
    REQUIRE(a.has_value());
    REQUIRE(a->first == "[1:2]");
    REQUIRE(a->second == 12);
    auto b = split_host_port("1.2.3.4:8080");
    REQUIRE(b.has_value());
    REQUIRE(b->first == "1.2.3.4");
    REQUIRE(b->second == 8080);
    REQUIRE(!split_host_port("1.2.3.4").has_value());
    REQUIRE(!split_host_port("1:2:3").has_value());
}

void test_valid_server() {
    using hbb_common::test_if_valid_server;
    using hbb_common::test_if_valid_server_for_proxy_;
    REQUIRE(test_if_valid_server("1.1.1.1", false).empty());
    REQUIRE(test_if_valid_server("1.1.1.1:1", false).empty());
    REQUIRE(!test_if_valid_server("a", false).empty());
    REQUIRE(test_if_valid_server_for_proxy_("a:0").empty());
    REQUIRE(test_if_valid_server_for_proxy_("1.1.1.1:0").empty());
    REQUIRE(test_if_valid_server_for_proxy_("abc.com:1").empty());
    REQUIRE(!test_if_valid_server_for_proxy_("abc.com").empty());
    REQUIRE(!test_if_valid_server_for_proxy_("abc.com:99999").empty());
}

void test_nat64() {
    using hbb_common::ipv4_to_ipv6;
    REQUIRE(ipv4_to_ipv6("1.1.1.1", true) == "1.1.1.1");
    REQUIRE(ipv4_to_ipv6("1.1.1.1", false) == "1.1.1.1.nip.io");
    REQUIRE(ipv4_to_ipv6("1.1.1.1:8080", false) == "1.1.1.1.nip.io:8080");
    REQUIRE(ipv4_to_ipv6("rustdesk.com", false) == "rustdesk.com");
}

}  // namespace

int main() {
    try {
        test_check_and_increase();
        test_split();
        test_valid_server();
        test_nat64();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_socket_client exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_socket_client: all checks passed\n");
    return 0;
}
