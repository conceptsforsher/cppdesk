// SPDX-License-Identifier: AGPL-3.0-only
// test_tls_verifier.cpp — M04 TLS client configuration (OpenSSL mapping).
#include <hbb_common/tls_verifier.hpp>

#include <cstdio>
#include <stdexcept>
#include <utility>

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

void test_configs() {
    using hbb_common::tls_verifier::ClientConfig;
    {
        auto safe = ClientConfig::safe();
        REQUIRE(safe.get() != nullptr);
        REQUIRE(safe.verifies_peer());
        REQUIRE(SSL_CTX_get_verify_mode(safe.get()) == SSL_VERIFY_PEER);
    }
    {
        auto danger = ClientConfig::danger();
        REQUIRE(danger.get() != nullptr);
        REQUIRE(!danger.verifies_peer());
        REQUIRE(SSL_CTX_get_verify_mode(danger.get()) == SSL_VERIFY_NONE);
    }
    {
        auto safe = ClientConfig::create(false);
        REQUIRE(safe.verifies_peer());
    }
    {
        auto danger = ClientConfig::create(true);
        REQUIRE(!danger.verifies_peer());
    }
    {
        auto a = ClientConfig::safe();
        auto b = std::move(a);
        REQUIRE(b.get() != nullptr);
        REQUIRE(a.get() == nullptr);
    }
}

}  // namespace

int main() {
    try {
        test_configs();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_tls_verifier exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_tls_verifier: all checks passed\n");
    return 0;
}
