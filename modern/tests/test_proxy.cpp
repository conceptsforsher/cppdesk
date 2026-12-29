// SPDX-License-Identifier: AGPL-3.0-only
// test_proxy.cpp — M05e proxy scheme parsing (upstream host/port cases).
#include <hbb_common/proxy.hpp>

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

void test_host_port() {
    using hbb_common::ProxyScheme;
    for (const std::string host : {"localhost", "127.0.0.1", "[::1]"}) {
        for (int32_t port : {-1, 80, 443, 8443}) {
            const std::string authority =
                port < 0 ? host : host + ":" + std::to_string(port);
            for (const auto& p : {ProxyScheme::http(authority),
                                  ProxyScheme::https(authority)}) {
                const int32_t def = p.kind == hbb_common::ProxyKind::Http ? 80 : 443;
                REQUIRE(p.get_host_and_port() ==
                        host + ":" + std::to_string(port < 0 ? def : port));
            }
        }
    }
}

void test_domain() {
    using hbb_common::ProxyScheme;
    for (const std::string host : {"localhost", "127.0.0.1", "[::1]"}) {
        const std::string domain = host == "[::1]" ? "::1" : host;
        for (int32_t port : {-1, 80, 443, 8443}) {
            const std::string authority =
                port < 0 ? host : host + ":" + std::to_string(port);
            REQUIRE(ProxyScheme::http(authority).get_domain() == domain);
            REQUIRE(ProxyScheme::https(authority).get_domain() == domain);
        }
    }
}

void test_parse() {
    using hbb_common::ProxyKind;
    using hbb_common::ProxyScheme;
    {
        auto p = ProxyScheme::parse("http://user:pass@localhost:8080/path");
        REQUIRE(p.kind == ProxyKind::Http);
        REQUIRE(p.host == "localhost:8080");
        REQUIRE(p.auth.has_value());
        REQUIRE(p.auth->user_name == "user");
        REQUIRE(p.auth->password == "pass");
        REQUIRE(p.auth->get_basic_authorization() == "dXNlcjpwYXNz");
        REQUIRE(p.auth->get_proxy_authorization() ==
                "Proxy-Authorization: Basic dXNlcjpwYXNz\r\n");
        REQUIRE(p.get_host_and_port() == "localhost:8080");
        REQUIRE(p.get_domain() == "localhost");
    }
    {
        auto p = ProxyScheme::parse("https://[::1]:8443");
        REQUIRE(p.kind == ProxyKind::Https);
        REQUIRE(p.host == "[::1]:8443");
        REQUIRE(p.get_host_and_port() == "[::1]:8443");
        REQUIRE(p.get_domain() == "::1");
    }
    {
        auto p = ProxyScheme::parse("socks5://127.0.0.1:1080");
        REQUIRE(p.kind == ProxyKind::Socks5);
        REQUIRE(p.addr.port == 1080);
        REQUIRE(p.get_host_and_port() == "127.0.0.1:1080");
        REQUIRE(p.get_domain() == "127.0.0.1");
    }
    {
        auto p = ProxyScheme::parse("127.0.0.1:1081");
        REQUIRE(p.kind == ProxyKind::Socks5);
        REQUIRE(p.addr.port == 1081);
    }
    bool threw = false;
    try {
        (void)ProxyScheme::parse("ftp://localhost");
    } catch (const std::exception&) {
        threw = true;
    }
    REQUIRE(threw);
}

}  // namespace

int main() {
    try {
        test_host_port();
        test_domain();
        test_parse();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_proxy exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_proxy: all checks passed\n");
    return 0;
}
