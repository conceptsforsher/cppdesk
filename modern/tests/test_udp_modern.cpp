// SPDX-License-Identifier: AGPL-3.0-only
// test_udp_modern.cpp — M05a UDP direct socket.
#include <hbb_common/udp.hpp>

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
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

void test_loopback() {
    using hbb_common::SocketAddr;
    using hbb_common::UdpSocket;
    auto a = UdpSocket::bind_host("127.0.0.1:0");
    auto b = UdpSocket::bind_host("127.0.0.1:0");
    const auto a_addr = a.local_addr();
    const auto b_addr = b.local_addr();
    REQUIRE(a_addr.has_value());
    REQUIRE(b_addr.has_value());

    const std::string msg = "hello-udp";
    b.send_to(std::vector<uint8_t>(msg.begin(), msg.end()), *a_addr);
    SocketAddr from;
    const auto got = a.recv_from(from, 2000);
    REQUIRE(got.has_value());
    REQUIRE(std::string(got->begin(), got->end()) == msg);
    REQUIRE(from.port == b_addr->port);

    // Raw bytes and timeout.
    const uint8_t raw[] = {1, 2, 3, 4};
    b.send_to(raw, sizeof raw, *a_addr);
    const auto got2 = a.recv_from(from, 2000);
    REQUIRE(got2.has_value());
    REQUIRE(got2->size() == sizeof raw);
    REQUIRE(std::memcmp(got2->data(), raw, sizeof raw) == 0);
    REQUIRE(!a.recv_from(from, 20).has_value());
}

void test_reuse() {
    using hbb_common::UdpSocket;
    auto first = UdpSocket::bind_host("127.0.0.1:0", true);
    const auto addr = first.local_addr();
    REQUIRE(addr.has_value());
    auto second = UdpSocket::bind(*addr, true);
    auto second_addr = second.local_addr();
    REQUIRE(second_addr.has_value());
    REQUIRE(second_addr->port == addr->port);
}

}  // namespace

int main() {
    try {
        test_loopback();
        test_reuse();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_udp_modern exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_udp_modern: all checks passed\n");
    return 0;
}
