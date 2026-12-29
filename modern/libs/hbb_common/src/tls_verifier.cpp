// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/tls_verifier.hpp>

#include <openssl/err.h>

#include <stdexcept>
#include <string>

namespace hbb_common::tls_verifier {
namespace {

SSL_CTX* make_ctx(bool verify) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (ctx == nullptr) {
        throw std::runtime_error("SSL_CTX_new failed");
    }
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    if (verify) {
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        // Failure to load the default store is not fatal here: the handshake
        // will fail on verification, matching rustls' empty-root behaviour.
        (void)SSL_CTX_set_default_verify_paths(ctx);
    } else {
        SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
    }
    return ctx;
}

}  // namespace

ClientConfig::ClientConfig(ClientConfig&& other) noexcept
    : ctx_(other.ctx_), verify_peer_(other.verify_peer_) {
    other.ctx_ = nullptr;
}

ClientConfig& ClientConfig::operator=(ClientConfig&& other) noexcept {
    if (this != &other) {
        if (ctx_ != nullptr) SSL_CTX_free(ctx_);
        ctx_ = other.ctx_;
        verify_peer_ = other.verify_peer_;
        other.ctx_ = nullptr;
    }
    return *this;
}

ClientConfig::~ClientConfig() {
    if (ctx_ != nullptr) SSL_CTX_free(ctx_);
}

ClientConfig ClientConfig::safe() { return ClientConfig(make_ctx(true), true); }
ClientConfig ClientConfig::danger() { return ClientConfig(make_ctx(false), false); }
ClientConfig ClientConfig::create(bool danger_accept_invalid_cert) {
    return danger_accept_invalid_cert ? danger() : safe();
}

}  // namespace hbb_common::tls_verifier
