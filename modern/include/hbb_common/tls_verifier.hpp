// SPDX-License-Identifier: AGPL-3.0-only
// tls_verifier.hpp — translation of modern libs/hbb_common/src/verifier.rs.
//
// rustls `ClientConfig` -> OpenSSL `SSL_CTX`. The safe configuration verifies
// the peer against the system CA store; the dangerous one disables verification
// exactly like `NoVerifier` upstream.
#pragma once

#include <openssl/ssl.h>

namespace hbb_common::tls_verifier {

class ClientConfig {
public:
    static ClientConfig safe();
    static ClientConfig danger();
    static ClientConfig create(bool danger_accept_invalid_cert);

    ~ClientConfig();
    ClientConfig(const ClientConfig&) = delete;
    ClientConfig& operator=(const ClientConfig&) = delete;
    ClientConfig(ClientConfig&& other) noexcept;
    ClientConfig& operator=(ClientConfig&& other) noexcept;

    SSL_CTX* get() const { return ctx_; }
    bool verifies_peer() const { return verify_peer_; }

private:
    ClientConfig(SSL_CTX* ctx, bool verify_peer) : ctx_(ctx), verify_peer_(verify_peer) {}

    SSL_CTX* ctx_ = nullptr;
    bool verify_peer_ = true;
};

}  // namespace hbb_common::tls_verifier
