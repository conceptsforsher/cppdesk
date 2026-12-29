// SPDX-License-Identifier: AGPL-3.0-only
// test_tls_stream.cpp — M05c TLS URL cache + Stream over TCP.
#include <hbb_common/stream.hpp>
#include <hbb_common/tcp.hpp>
#include <hbb_common/tls.hpp>

#include <arpa/inet.h>

#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

void test_domain() {
    using hbb_common::get_domain_and_port_from_url;
    REQUIRE(get_domain_and_port_from_url("http://example.com") == "example.com");
    REQUIRE(get_domain_and_port_from_url("https://example.com") == "example.com");
    REQUIRE(get_domain_and_port_from_url("ws://example.com/path") == "example.com");
    REQUIRE(get_domain_and_port_from_url("wss://example.com:8080/path") ==
            "example.com:8080");
    REQUIRE(get_domain_and_port_from_url("https://user:pass@example.com") ==
            "example.com");
    REQUIRE(get_domain_and_port_from_url("https://example.com?query=param") ==
            "example.com");
    REQUIRE(get_domain_and_port_from_url("https://example.com:8443?query=param") ==
            "example.com:8443");
    REQUIRE(get_domain_and_port_from_url("ftp://example.com/resource") ==
            "example.com");
    REQUIRE(get_domain_and_port_from_url("example.com/path") == "example.com");
    REQUIRE(get_domain_and_port_from_url("example.com:8080/path") ==
            "example.com:8080");
}

void test_cache() {
    using namespace hbb_common;
    reset_tls_cache();
    REQUIRE(is_plain("ws://x"));
    REQUIRE(is_plain("http://x"));
    REQUIRE(!is_plain("https://x"));
    REQUIRE(get_cached_tls_type("http://x").value() == TlsType::Plain);
    REQUIRE(!get_cached_tls_type("https://example.com").has_value());

    upsert_tls_cache("https://example.com/path", TlsType::Rustls, true);
    REQUIRE(get_cached_tls_type("https://example.com/other").value() == TlsType::Rustls);
    // allow-insecure-tls-fallback defaults off -> false, regardless of cache.
    REQUIRE(get_cached_tls_accept_invalid_cert("https://example.com").value() == false);

    reset_tls_cache();
    REQUIRE(!get_cached_tls_type("https://example.com").has_value());
}

void test_stream() {
    using hbb_common::ResolvedAddr;
    using hbb_common::Stream;
    using hbb_common::TcpFramedStream;
    using hbb_common::TcpListener;
    const ResolvedAddr local{AF_INET, "127.0.0.1", 0};
    auto listener = TcpListener::bind(local, true);
    REQUIRE(listener.has_value());
    const auto addr = listener->local_addr();
    REQUIRE(addr.has_value());

    std::optional<TcpFramedStream> accepted;
    std::thread acceptor([&] { accepted = listener->accept(2000); });
    auto client = TcpFramedStream::connect(*addr, local, 2000);
    acceptor.join();
    REQUIRE(client.has_value());
    REQUIRE(accepted.has_value());

    Stream client_stream(std::move(*client));
    Stream server_stream(std::move(*accepted));
    REQUIRE(!client_stream.is_webrtc());
    REQUIRE(!client_stream.rx_progress().has_value());
    REQUIRE(!client_stream.webrtc_relayed().has_value());

    const std::string msg = "stream-over-tcp";
    REQUIRE(client_stream.send_raw(std::vector<uint8_t>(msg.begin(), msg.end())));
    auto got = server_stream.next_timeout(2000);
    REQUIRE(got.has_value());
    REQUIRE(std::string(got->begin(), got->end()) == msg);
}

}  // namespace

int main() {
    try {
        test_domain();
        test_cache();
        test_stream();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_tls_stream exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_tls_stream: all checks passed\n");
    return 0;
}
