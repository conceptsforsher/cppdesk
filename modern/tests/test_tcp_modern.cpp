// SPDX-License-Identifier: AGPL-3.0-only
// test_tcp_modern.cpp — M05b framed TCP: loopback, framing, secretbox.
#include <hbb_common/tcp.hpp>

#include <arpa/inet.h>

#include <cstdio>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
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
    using hbb_common::ResolvedAddr;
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

    const std::string msg = "hello-tcp-framing";
    REQUIRE(client->send_raw(std::vector<uint8_t>(msg.begin(), msg.end())));
    auto got = accepted->next_timeout(2000);
    REQUIRE(got.has_value());
    REQUIRE(std::string(got->begin(), got->end()) == msg);

    // Empty frame survives the codec.
    REQUIRE(client->send_raw({}));
    auto empty = accepted->next_timeout(2000);
    REQUIRE(empty.has_value());
    REQUIRE(empty->empty());

    // Timeout without data.
    REQUIRE(!accepted->next_timeout(20).has_value());

    // Secretbox both directions.
    std::vector<uint8_t> key(32);
    for (size_t i = 0; i < key.size(); ++i) key[i] = static_cast<uint8_t>(i);
    client->set_key(key);
    accepted->set_key(key);
    REQUIRE(client->is_secured());
    REQUIRE(accepted->is_secured());
    const std::string secret = "encrypted-payload";
    REQUIRE(client->send_raw(std::vector<uint8_t>(secret.begin(), secret.end())));
    auto dec = accepted->next_timeout(2000);
    REQUIRE(dec.has_value());
    REQUIRE(std::string(dec->begin(), dec->end()) == secret);

    // A different key must not decrypt.
    std::vector<uint8_t> wrong(32, 0xAA);
    accepted->set_key(wrong);
    REQUIRE(client->send_raw(std::vector<uint8_t>(secret.begin(), secret.end())));
    bool threw = false;
    try {
        (void)accepted->next_timeout(2000);
    } catch (const std::exception&) {
        threw = true;
    }
    REQUIRE(threw);
}

}  // namespace

int main() {
    try {
        test_loopback();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_tcp_modern exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_tcp_modern: all checks passed\n");
    return 0;
}
