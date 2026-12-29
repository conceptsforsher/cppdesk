// SPDX-License-Identifier: AGPL-3.0-only
// test_websocket.cpp — tests for modern hbb_common WebSocket transport and helpers.
#include <hbb_common/config.hpp>
#include <hbb_common/config_keys.hpp>
#include <hbb_common/crypto.hpp>
#include <hbb_common/tls.hpp>
#include <hbb_common/websocket.hpp>

#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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

// Isolates Config2 TOML files into a temp directory for check_ws tests.
struct TempHomeGuard {
    std::filesystem::path old_home;
    std::filesystem::path tmp_dir;
    bool had_home = false;

    explicit TempHomeGuard() {
        const char* h = std::getenv("HOME");
        if (h != nullptr) {
            old_home = h;
            had_home = true;
        }
        tmp_dir = std::filesystem::temp_directory_path() /
                  ("cppdesk_ws_test_" + std::to_string(::getpid()) + "_" +
                   std::to_string(hbb_common::get_time()));
        std::filesystem::create_directories(tmp_dir);
        ::setenv("HOME", tmp_dir.c_str(), 1);
        ::setenv("XDG_CONFIG_HOME", (tmp_dir / ".config").c_str(), 1);
    }

    ~TempHomeGuard() {
        if (had_home) {
            ::setenv("HOME", old_home.c_str(), 1);
            ::unsetenv("XDG_CONFIG_HOME");
        } else {
            ::unsetenv("HOME");
            ::unsetenv("XDG_CONFIG_HOME");
        }
        std::error_code ec;
        std::filesystem::remove_all(tmp_dir, ec);
    }
};

// Generates a self-signed RSA-2048 certificate in memory using OpenSSL 3.
class SelfSignedCert {
public:
    SelfSignedCert() {
        EVP_PKEY* pkey = EVP_RSA_gen(2048);
        if (pkey == nullptr) {
            throw std::runtime_error("EVP_RSA_gen(2048) failed");
        }
        X509* x509 = X509_new();
        if (x509 == nullptr) {
            EVP_PKEY_free(pkey);
            throw std::runtime_error("X509_new failed");
        }
        X509_set_version(x509, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(x509), 1);
        X509_gmtime_adj(X509_getm_notBefore(x509), -3600);
        X509_gmtime_adj(X509_getm_notAfter(x509), 86400);
        X509_set_pubkey(x509, pkey);

        X509_NAME* name = X509_get_subject_name(x509);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>("target.invalid"), -1,
                                   -1, 0);
        X509_NAME_add_entry_by_txt(name, "O", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>("cppdesk-test"), -1, -1,
                                   0);
        X509_set_issuer_name(x509, name);

        // Subject Alternative Names for localhost / 127.0.0.1 / target.invalid.
        X509V3_CTX ctx{};
        X509V3_set_ctx_nodb(&ctx);
        X509V3_set_ctx(&ctx, x509, x509, nullptr, nullptr, 0);
        X509_EXTENSION* ext = X509V3_EXT_conf_nid(
            nullptr, &ctx, NID_subject_alt_name,
            "DNS:target.invalid,DNS:localhost,IP:127.0.0.1");
        if (ext != nullptr) {
            X509_add_ext(x509, ext, -1);
            X509_EXTENSION_free(ext);
        }

        if (X509_sign(x509, pkey, EVP_sha256()) <= 0) {
            X509_free(x509);
            EVP_PKEY_free(pkey);
            throw std::runtime_error("X509_sign failed");
        }

        ctx_ = SSL_CTX_new(TLS_server_method());
        if (ctx_ == nullptr) {
            X509_free(x509);
            EVP_PKEY_free(pkey);
            throw std::runtime_error("SSL_CTX_new failed");
        }
        if (SSL_CTX_use_certificate(ctx_, x509) != 1 ||
            SSL_CTX_use_PrivateKey(ctx_, pkey) != 1) {
            SSL_CTX_free(ctx_);
            X509_free(x509);
            EVP_PKEY_free(pkey);
            throw std::runtime_error("SSL_CTX_use_certificate/PrivateKey failed");
        }
        X509_free(x509);
        EVP_PKEY_free(pkey);
    }

    ~SelfSignedCert() {
        if (ctx_ != nullptr) SSL_CTX_free(ctx_);
    }

    SelfSignedCert(const SelfSignedCert&) = delete;
    SelfSignedCert& operator=(const SelfSignedCert&) = delete;

    SSL_CTX* ctx() const { return ctx_; }

private:
    SSL_CTX* ctx_ = nullptr;
};

// Plain TCP loopback server socket (used by the mock HTTP CONNECT proxy).
struct RawTcpServer {
    int fd = -1;
    uint16_t port = 0;

    RawTcpServer() {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) throw std::runtime_error("socket failed");
        int one = 1;
        (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_port = 0;
        ::inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
            ::close(fd);
            throw std::runtime_error("bind failed");
        }
        socklen_t len = sizeof(sa);
        REQUIRE(::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len) == 0);
        port = ntohs(sa.sin_port);
        if (::listen(fd, 4) != 0) {
            ::close(fd);
            throw std::runtime_error("listen failed");
        }
    }

    ~RawTcpServer() {
        if (fd >= 0) ::close(fd);
    }

    int accept_one() {
        const int cfd = ::accept(fd, nullptr, nullptr);
        if (cfd < 0) throw std::runtime_error("accept failed");
        return cfd;
    }
};

void write_raw_fd(int fd, const std::vector<uint8_t>& data) {
    size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n <= 0) throw std::runtime_error("write_raw_fd failed");
        off += static_cast<size_t>(n);
    }
}

void read_exact_fd(int fd, uint8_t* dst, size_t len) {
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::recv(fd, dst + off, len - off, 0);
        if (n <= 0) throw std::runtime_error("read_exact_fd failed");
        off += static_cast<size_t>(n);
    }
}

// --- Tests -------------------------------------------------------------------

void test_endpoint_helpers() {
    REQUIRE(!hbb_common::is_ws_endpoint("127.0.0.1:21116"));
    REQUIRE(hbb_common::is_ws_endpoint("ws://127.0.0.1:21118"));
    REQUIRE(hbb_common::is_ws_endpoint("wss://example.com/ws/id"));
    REQUIRE(!hbb_common::is_wss_endpoint("ws://127.0.0.1:21118"));
    REQUIRE(hbb_common::is_wss_endpoint("wss://example.com/ws/id"));

    REQUIRE(hbb_common::normalize_ws_url("wss://example.com") == "wss://example.com:443/");
    REQUIRE(hbb_common::normalize_ws_url("ws://127.0.0.1:8080/ws/id?x=1") ==
            "ws://127.0.0.1:8080/ws/id?x=1");
    REQUIRE(hbb_common::normalize_ws_url("https://target.invalid/ws/relay") ==
            "wss://target.invalid:443/ws/relay");

    const auto p = hbb_common::parse_ws_url("wss://target.invalid/ws/relay");
    REQUIRE(p.secure);
    REQUIRE(p.host == "target.invalid");
    REQUIRE(p.port == 443);
    REQUIRE(p.path_and_query == "/ws/relay");
    REQUIRE(p.host_header == "target.invalid");

    const auto p6 = hbb_common::parse_ws_url("ws://[::1]:21118/ws/id?a=b");
    REQUIRE(!p6.secure);
    REQUIRE(p6.host == "::1");
    REQUIRE(p6.port == 21118);
    REQUIRE(p6.path_and_query == "/ws/id?a=b");
    REQUIRE(p6.host_header == "[::1]:21118");
}

void test_accept_key_vector() {
    REQUIRE(hbb_common::compute_ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==") ==
            "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

void test_check_ws() {
    using hbb_common::Config2;
    using hbb_common::check_ws;
    using hbb_common::config::keys::OPTION_ALLOW_WEBSOCKET;

    const auto saved_opts = Config2::get_options();
    Config2::set_option(OPTION_ALLOW_WEBSOCKET, "Y");

    // Not set custom-rendezvous-server
    Config2::set_option("custom-rendezvous-server", "");
    Config2::set_option("relay-server", "");
    Config2::set_option("api-server", "");
    REQUIRE(check_ws("127.0.0.1:21115") == "ws://127.0.0.1:21118");
    REQUIRE(check_ws("127.0.0.1:21116") == "ws://127.0.0.1:21118");
    REQUIRE(check_ws("127.0.0.1:21117") == "ws://127.0.0.1:21119");
    REQUIRE(check_ws("rustdesk.com:21115") == "ws://rustdesk.com/ws/id");
    REQUIRE(check_ws("rustdesk.com:21116") == "ws://rustdesk.com/ws/id");
    REQUIRE(check_ws("rustdesk.com:21117") == "ws://rustdesk.com/ws/relay");

    // Set relay-server without port + api-server https
    Config2::set_option("relay-server", "127.0.0.1");
    Config2::set_option("api-server", "https://api.rustdesk.com");
    REQUIRE(check_ws("[0:0:0:0:0:0:0:1]:21115") == "ws://[0:0:0:0:0:0:0:1]:21118");
    REQUIRE(check_ws("[0:0:0:0:0:0:0:1]:21116") == "ws://[0:0:0:0:0:0:0:1]:21118");
    REQUIRE(check_ws("[0:0:0:0:0:0:0:1]:21117") == "ws://[0:0:0:0:0:0:0:1]:21119");
    REQUIRE(check_ws("rustdesk.com:21115") == "wss://rustdesk.com/ws/id");
    REQUIRE(check_ws("rustdesk.com:21116") == "wss://rustdesk.com/ws/id");
    REQUIRE(check_ws("rustdesk.com:21117") == "wss://rustdesk.com/ws/relay");

    // Set relay-server with custom port
    Config2::set_option("relay-server", "127.0.0.1:34567");
    REQUIRE(check_ws("rustdesk.com:21115") == "wss://rustdesk.com/ws/id");
    REQUIRE(check_ws("rustdesk.com:21116") == "wss://rustdesk.com/ws/id");
    REQUIRE(check_ws("rustdesk.com:34567") == "wss://rustdesk.com/ws/relay");

    // Set custom-rendezvous-server with custom port
    Config2::set_option("custom-rendezvous-server", "127.0.0.1:23456");
    Config2::set_option("relay-server", "");
    Config2::set_option("api-server", "");
    REQUIRE(check_ws("127.0.0.1:23455") == "ws://127.0.0.1:23458");
    REQUIRE(check_ws("127.0.0.1:23456") == "ws://127.0.0.1:23458");
    REQUIRE(check_ws("127.0.0.1:23457") == "ws://127.0.0.1:23459");
    Config2::set_option("relay-server", "127.0.0.1:34567");
    REQUIRE(check_ws("127.0.0.1:34567") == "ws://127.0.0.1:34569");

    // Set websocket-port reverse proxy on own servers
    Config2::set_option("custom-rendezvous-server", "rustdesk.com");
    Config2::set_option("relay-server", "relay.rustdesk.com");
    Config2::set_option("api-server", "https://rustdesk.com:8443");
    Config2::set_option(hbb_common::config::keys::OPTION_WEBSOCKET_PORT, "8443");
    REQUIRE(check_ws("rustdesk.com:21116") == "wss://rustdesk.com:8443/ws/id");
    REQUIRE(check_ws("rustdesk.com:21117") == "wss://rustdesk.com:8443/ws/relay");
    REQUIRE(check_ws("relay.rustdesk.com:21117") == "wss://relay.rustdesk.com:8443/ws/relay");
    // Peer's server keeps default port
    REQUIRE(check_ws("example.com:21116") == "wss://example.com/ws/id");
    REQUIRE(check_ws("example.com:21117") == "wss://example.com/ws/relay");
    REQUIRE(check_ws("127.0.0.1:21116") == "ws://127.0.0.1:21118");

    // Restore options
    Config2::set_options(saved_opts);
}

void test_loopback_ws_framing_and_modes() {
    auto listener_opt = hbb_common::WsListener::bind("127.0.0.1:0");
    REQUIRE(listener_opt.has_value());
    auto listener = std::move(*listener_opt);
    const auto laddr = listener.local_addr();
    REQUIRE(laddr.has_value());
    const uint16_t port = laddr->port;
    const std::string url = "ws://127.0.0.1:" + std::to_string(port) + "/ws/id";

    std::atomic<bool> server_ok{false};
    std::string server_err;
    std::jthread server_thread([&]() {
        try {
            auto srv_opt = listener.accept(5000);
            REQUIRE(srv_opt.has_value());
            auto srv = std::move(*srv_opt);

            // Small (<126B), medium (16KB), large (>70KB) binary frames.
            for (const size_t sz :
                 {size_t(5), size_t(37), size_t(125), size_t(126), size_t(16384), size_t(75000)}) {
                std::vector<uint8_t> payload(sz);
                for (size_t i = 0; i < sz; ++i) {
                    payload[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
                }
                REQUIRE(srv.send_bytes(payload));
                auto got = srv.next_timeout(5000);
                REQUIRE(got.has_value());
                REQUIRE(*got == payload);
            }

            srv.close();
        } catch (const std::exception& e) {
            server_err = e.what();
        }
        server_ok = true;
    });

    auto client = hbb_common::WsFramedStream::connect(url, 5000);
    REQUIRE(!client.is_secured());
    REQUIRE(client.is_secured_tls() == false);
    REQUIRE(client.local_addr().has_value());
    REQUIRE(client.peer_addr().has_value());

    for (const size_t sz :
         {size_t(5), size_t(37), size_t(125), size_t(126), size_t(16384), size_t(75000)}) {
        std::vector<uint8_t> payload(sz);
        for (size_t i = 0; i < sz; ++i) {
            payload[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
        }
        REQUIRE(client.send_raw(payload));
        auto got = client.next_timeout(5000);
        REQUIRE(got.has_value());
        REQUIRE(*got == payload);
    }

    // Wait for server close.
    REQUIRE(!client.next_timeout(5000).has_value());
    server_thread.join();
    REQUIRE(server_ok.load());
    REQUIRE(server_err.empty());
}

void test_raw_framing_fragmented_ping_pong_close_and_limits() {
    // Verify low-level frame parsing/masking/reassembly directly.
    const std::array<uint8_t, 4> mask = {0x12, 0x34, 0x56, 0x78};
    const std::vector<uint8_t> hello = {'h', 'e', 'l', 'l', 'o'};
    const auto masked = hbb_common::build_ws_frame_with_mask(
        true, hbb_common::kWsOpBinary, hello.data(), hello.size(), true, mask);
    hbb_common::WsFrameHeader hdr{};
    size_t hdr_len = 0;
    REQUIRE(hbb_common::try_parse_ws_frame(masked.data(), masked.size(), 0,
                                           hbb_common::kWsDefaultMaxFrameSize,
                                           hbb_common::kWsDefaultMaxMessageSize, true, hdr,
                                           hdr_len));
    REQUIRE(hdr.fin && hdr.masked && hdr.opcode == hbb_common::kWsOpBinary);
    REQUIRE(hdr.payload_len == hello.size());
    std::vector<uint8_t> decoded(masked.begin() + static_cast<std::ptrdiff_t>(hdr_len),
                                 masked.end());
    hbb_common::ws_apply_mask(decoded.data(), decoded.size(), hdr.mask_key);
    REQUIRE(decoded == hello);

    // Exercise Ping/Pong, fragmented binary frames, and Close over loopback.
    auto listener_opt = hbb_common::WsListener::bind("127.0.0.1:0");
    REQUIRE(listener_opt.has_value());
    auto listener = std::move(*listener_opt);
    const uint16_t port = listener.local_addr()->port;
    const std::string url = "ws://127.0.0.1:" + std::to_string(port) + "/ws/id";

    std::atomic<bool> ping_verified{false};
    std::jthread server_thread([&]() {
        try {
            auto srv_opt = listener.accept(5000);
            REQUIRE(srv_opt.has_value());
            auto srv = std::move(*srv_opt);
            const int fd = srv.fd();

            // Send Ping frame; client must reply with masked Pong carrying same payload.
            const std::vector<uint8_t> ping_payload = {'p', 'i', 'n', 'g'};
            const auto ping_frame = hbb_common::build_ws_frame_with_mask(
                true, hbb_common::kWsOpPing, ping_payload.data(), ping_payload.size(), false, mask);
            write_raw_fd(fd, ping_frame);

            // Read client's masked Pong frame directly from fd.
            std::vector<uint8_t> pong_buf;
            uint8_t tmp[128];
            while (pong_buf.size() < 2 + 4 + ping_payload.size()) {
                const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
                REQUIRE(n > 0);
                pong_buf.insert(pong_buf.end(), tmp, tmp + n);
            }
            hbb_common::WsFrameHeader ph{};
            size_t ph_len = 0;
            REQUIRE(hbb_common::try_parse_ws_frame(pong_buf.data(), pong_buf.size(), 0,
                                                   hbb_common::kWsDefaultMaxFrameSize,
                                                   hbb_common::kWsDefaultMaxMessageSize, true, ph,
                                                   ph_len));
            REQUIRE(ph.opcode == hbb_common::kWsOpPong);
            REQUIRE(ph.fin && ph.masked);
            std::vector<uint8_t> pong_data(
                pong_buf.begin() + static_cast<std::ptrdiff_t>(ph_len),
                pong_buf.begin() + static_cast<std::ptrdiff_t>(ph_len + ph.payload_len));
            hbb_common::ws_apply_mask(pong_data.data(), pong_data.size(), ph.mask_key);
            REQUIRE(pong_data == ping_payload);
            ping_verified = true;

            // Send fragmented Binary message (FIN=0 + Continuation FIN=1).
            std::vector<uint8_t> part1(100, 0xAA);
            std::vector<uint8_t> part2(150, 0xBB);
            const auto f1 = hbb_common::build_ws_frame_with_mask(
                false, hbb_common::kWsOpBinary, part1.data(), part1.size(), false, mask);
            const auto f2 = hbb_common::build_ws_frame_with_mask(
                true, hbb_common::kWsOpContinuation, part2.data(), part2.size(), false, mask);
            write_raw_fd(fd, f1);
            write_raw_fd(fd, f2);

            // Send Close frame (with status code 1000).
            const std::vector<uint8_t> close_payload = {0x03, 0xE8};
            const auto close_frame = hbb_common::build_ws_frame_with_mask(
                true, hbb_common::kWsOpClose, close_payload.data(), close_payload.size(), false,
                mask);
            write_raw_fd(fd, close_frame);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "ping/frag server_thread error: %s\n", e.what());
        }
    });

    auto client = hbb_common::WsFramedStream::connect(url, 5000);
    auto got = client.next_timeout(5000);
    REQUIRE(got.has_value());
    std::vector<uint8_t> expected;
    expected.insert(expected.end(), 100, 0xAA);
    expected.insert(expected.end(), 150, 0xBB);
    REQUIRE(*got == expected);

    // Close frame yields nullopt and marks peer_closed.
    REQUIRE(!client.next_timeout(5000).has_value());
    REQUIRE(client.peer_closed());
    server_thread.join();
    REQUIRE(ping_verified.load());

    // Verify max_packet_length refuses an oversized frame on its header alone.
    auto l2_opt = hbb_common::WsListener::bind("127.0.0.1:0");
    REQUIRE(l2_opt.has_value());
    auto l2 = std::move(*l2_opt);
    const uint16_t p2 = l2.local_addr()->port;
    std::jthread t2([&]() {
        try {
            auto s = l2.accept(5000);
            if (!s.has_value()) return;
            const int fd = s->fd();
            // 16-bit extended length header declaring 16385 (16 KiB + 1) bytes, header only.
            std::vector<uint8_t> hdr_frame = {0x82, 0x7E, 0x40, 0x01};
            write_raw_fd(fd, hdr_frame);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        } catch (...) {
        }
    });
    auto c2 =
        hbb_common::WsFramedStream::connect("ws://127.0.0.1:" + std::to_string(p2) + "/", 5000);
    c2.set_max_packet_length(16 * 1024);
    bool caught_too_long = false;
    try {
        (void)c2.next_timeout(2000);
    } catch (const std::system_error& e) {
        caught_too_long = (std::string(e.what()).find("Message too long") != std::string::npos);
    }
    REQUIRE(caught_too_long);
    t2.join();

    // Verify max_packet_length bounds fragmented message reassembly after lifting/restoring.
    auto l3_opt = hbb_common::WsListener::bind("127.0.0.1:0");
    REQUIRE(l3_opt.has_value());
    auto l3 = std::move(*l3_opt);
    const uint16_t p3 = l3.local_addr()->port;
    std::jthread t3([&]() {
        try {
            auto s = l3.accept(5000);
            if (!s.has_value()) return;
            auto& srv = *s;
            std::vector<uint8_t> small(8 * 1024, 0x22);
            (void)srv.send_bytes(small);
            std::vector<uint8_t> large(200'000, 0x33);
            (void)srv.send_bytes(large);
        } catch (...) {
        }
    });
    auto c3 =
        hbb_common::WsFramedStream::connect("ws://127.0.0.1:" + std::to_string(p3) + "/", 5000);
    c3.set_max_packet_length(16 * 1024);
    auto small_got = c3.next_timeout(5000);
    REQUIRE(small_got.has_value() && small_got->size() == 8 * 1024);
    c3.set_max_packet_length(static_cast<size_t>(-1));  // clamp to upstream defaults
    auto large_got = c3.next_timeout(5000);
    REQUIRE(large_got.has_value() && large_got->size() == 200'000);
    t3.join();

    // Two frames each under cap reassembling over cap must be refused.
    auto l4_opt = hbb_common::WsListener::bind("127.0.0.1:0");
    REQUIRE(l4_opt.has_value());
    auto l4 = std::move(*l4_opt);
    const uint16_t p4 = l4.local_addr()->port;
    std::jthread t4([&]() {
        try {
            auto s = l4.accept(5000);
            if (!s.has_value()) return;
            const int fd = s->fd();
            std::vector<uint8_t> chunk(12 * 1024, 0x77);
            const auto f1 = hbb_common::build_ws_frame_with_mask(
                false, hbb_common::kWsOpBinary, chunk.data(), chunk.size(), false, mask);
            const auto f2 = hbb_common::build_ws_frame_with_mask(
                true, hbb_common::kWsOpContinuation, chunk.data(), chunk.size(), false, mask);
            write_raw_fd(fd, f1);
            write_raw_fd(fd, f2);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        } catch (...) {
        }
    });
    auto c4 =
        hbb_common::WsFramedStream::connect("ws://127.0.0.1:" + std::to_string(p4) + "/", 5000);
    c4.set_max_packet_length(16 * 1024);
    bool frag_too_long = false;
    try {
        (void)c4.next_timeout(2000);
    } catch (const std::system_error& e) {
        frag_too_long = (std::string(e.what()).find("Message too long") != std::string::npos);
    }
    REQUIRE(frag_too_long);
    t4.join();
}

void test_secured_stream_secretbox_and_plaintext_text_rejection() {
    auto listener_opt = hbb_common::WsListener::bind("127.0.0.1:0");
    REQUIRE(listener_opt.has_value());
    auto listener = std::move(*listener_opt);
    const uint16_t port = listener.local_addr()->port;
    const std::string url = "ws://127.0.0.1:" + std::to_string(port) + "/ws/id";

    const std::vector<uint8_t> key = hbb_common::crypto::secretbox_gen_key();
    REQUIRE(key.size() == 32);

    std::jthread server_thread([&]() {
        try {
            auto srv_opt = listener.accept(5000);
            REQUIRE(srv_opt.has_value());
            auto srv = std::move(*srv_opt);
            srv.set_key(key);
            REQUIRE(srv.is_secured());

            auto got = srv.next_timeout(5000);
            REQUIRE(got.has_value());
            REQUIRE(std::string(got->begin(), got->end()) == "secret-payload-123");
            REQUIRE(srv.send_raw(std::vector<uint8_t>{'r', 'e', 'p', 'l', 'y'}));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "secured server_thread error: %s\n", e.what());
        }
    });

    auto client = hbb_common::WsFramedStream::connect(url, 5000);
    client.set_key(key);
    REQUIRE(client.is_secured());
    const std::vector<uint8_t> plain = {'s', 'e', 'c', 'r', 'e', 't', '-', 'p', 'a', 'y', 'l',
                                        'o', 'a', 'd', '-', '1', '2', '3'};
    REQUIRE(client.send_raw(plain));
    auto resp = client.next_timeout(5000);
    REQUIRE(resp.has_value());
    REQUIRE(std::string(resp->begin(), resp->end()) == "reply");

    // Verify secured stream rejects plaintext Text frame (upstream test).
    auto l2_opt = hbb_common::WsListener::bind("127.0.0.1:0");
    REQUIRE(l2_opt.has_value());
    auto l2 = std::move(*l2_opt);
    const uint16_t p2 = l2.local_addr()->port;
    std::atomic<bool> sent_text{false};
    std::jthread t2([&]() {
        try {
            auto s = l2.accept(5000);
            if (!s.has_value()) return;
            const std::string txt = "plaintext";
            const std::array<uint8_t, 4> zero_mask = {0, 0, 0, 0};
            const auto frame = hbb_common::build_ws_frame_with_mask(
                true, hbb_common::kWsOpText, reinterpret_cast<const uint8_t*>(txt.data()), txt.size(),
                false, zero_mask);
            write_raw_fd(s->fd(), frame);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            sent_text = true;
        } catch (...) {
            sent_text = true;
        }
    });
    auto c2 =
        hbb_common::WsFramedStream::connect("ws://127.0.0.1:" + std::to_string(p2) + "/", 5000);
    c2.set_key(key);
    bool rejected = false;
    try {
        (void)c2.next_timeout(5000);
    } catch (const std::exception& e) {
        rejected = (std::string(e.what()).find("text frame") != std::string::npos);
    }
    REQUIRE(rejected);
    t2.join();
    REQUIRE(sent_text.load());
    server_thread.join();
}

void test_loopback_wss_tls() {
    SelfSignedCert cert;
    auto listener_opt = hbb_common::WsListener::bind("127.0.0.1:0", cert.ctx());
    REQUIRE(listener_opt.has_value());
    auto listener = std::move(*listener_opt);
    const uint16_t port = listener.local_addr()->port;
    const std::string url = "wss://127.0.0.1:" + std::to_string(port) + "/ws/relay";

    std::atomic<bool> server_done{false};
    std::jthread server_thread([&]() {
        try {
            auto srv_opt = listener.accept(5000);
            REQUIRE(srv_opt.has_value());
            auto srv = std::move(*srv_opt);
            auto got = srv.next_timeout(5000);
            REQUIRE(got.has_value());
            REQUIRE(std::string(got->begin(), got->end()) == "tls-ws-ping");
            REQUIRE(srv.send_bytes(
                std::vector<uint8_t>{'t', 'l', 's', '-', 'w', 's', '-', 'p', 'o', 'n', 'g'}));
            server_done = true;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "wss server_thread error: %s\n", e.what());
        }
    });

    auto client =
        hbb_common::WsFramedStream::connect(url, 5000, /*danger_accept_invalid_certs=*/true);
    REQUIRE(client.is_secured_tls());
    REQUIRE(client.send_raw(
        std::vector<uint8_t>{'t', 'l', 's', '-', 'w', 's', '-', 'p', 'i', 'n', 'g'}));
    auto resp = client.next_timeout(5000);
    REQUIRE(resp.has_value());
    REQUIRE(std::string(resp->begin(), resp->end()) == "tls-ws-pong");

    server_thread.join();
    REQUIRE(server_done.load());

    // Self-signed cert must be rejected when danger_accept_invalid_certs == false.
    auto l2_opt = hbb_common::WsListener::bind("127.0.0.1:0", cert.ctx());
    REQUIRE(l2_opt.has_value());
    auto l2 = std::move(*l2_opt);
    const uint16_t p2 = l2.local_addr()->port;
    std::jthread reject_thread([&]() {
        (void)l2.accept(2000);
    });
    bool rejected = false;
    try {
        (void)hbb_common::WsFramedStream::connect(
            "wss://127.0.0.1:" + std::to_string(p2) + "/ws/id", 2000,
            /*danger_accept_invalid_certs=*/false);
    } catch (const std::exception& e) {
        rejected = (std::string(e.what()).find("TLS handshake failed") != std::string::npos);
    }
    REQUIRE(rejected);
    reject_thread.join();
}

void test_proxy_connect_wss_bidirectional() {
    SelfSignedCert cert;
    RawTcpServer proxy_server;
    const uint16_t proxy_port = proxy_server.port;

    std::atomic<bool> proxy_ok{false};
    std::jthread proxy_thread([&]() {
        try {
            const int fd = proxy_server.accept_one();

            // Read HTTP CONNECT request until \r\n\r\n.
            std::string req;
            char ch = 0;
            while (req.find("\r\n\r\n") == std::string::npos && req.size() < 4096) {
                const ssize_t n = ::recv(fd, &ch, 1, 0);
                REQUIRE(n > 0);
                req.push_back(ch);
            }
            REQUIRE(req.rfind("CONNECT target.invalid:443 HTTP/1.1\r\n", 0) == 0);

            const std::string ok = "HTTP/1.1 200 Connection Established\r\n\r\n";
            write_raw_fd(fd, std::vector<uint8_t>(ok.begin(), ok.end()));

            // Upgrade the tunneled connection with TLS + WebSocket server handshake.
            SSL* ssl = SSL_new(cert.ctx());
            REQUIRE(ssl != nullptr);
            REQUIRE(SSL_set_fd(ssl, fd) == 1);
            auto srv = hbb_common::WsFramedStream::accept_from_fd(fd, ssl, 5000);

            // 4 MiB server -> client (16 frames x 256 KiB, matching proxy_tests.rs).
            for (uint8_t seq = 0; seq < 16; ++seq) {
                std::vector<uint8_t> payload(256 * 1024, static_cast<uint8_t>(64 + seq));
                REQUIRE(srv.send_bytes(payload));
            }

            // 4 MiB client -> server (16 frames x 256 KiB).
            for (uint8_t seq = 0; seq < 16; ++seq) {
                auto msg = srv.next_timeout(15'000);
                REQUIRE(msg.has_value());
                REQUIRE(msg->size() == 256 * 1024);
                REQUIRE((*msg)[0] == seq);
                REQUIRE((*msg)[msg->size() - 1] == seq);
            }
            proxy_ok = true;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "proxy_thread error: %s\n", e.what());
        }
    });

    const std::string proxy_url = "http://127.0.0.1:" + std::to_string(proxy_port);
    hbb_common::Socks5Server proxy_conf{proxy_url, "", ""};
    auto client = hbb_common::WsFramedStream::connect(
        "wss://target.invalid/ws/relay", 15'000, /*danger_accept_invalid_certs=*/true,
        proxy_conf);
    REQUIRE(client.is_secured_tls());

    for (uint8_t seq = 0; seq < 16; ++seq) {
        auto msg = client.next_timeout(15'000);
        REQUIRE(msg.has_value());
        REQUIRE(msg->size() == 256 * 1024);
        REQUIRE((*msg)[0] == static_cast<uint8_t>(64 + seq));
        REQUIRE((*msg)[msg->size() - 1] == static_cast<uint8_t>(64 + seq));
    }

    for (uint8_t seq = 0; seq < 16; ++seq) {
        std::vector<uint8_t> payload(256 * 1024, seq);
        REQUIRE(client.send_bytes(payload));
    }

    proxy_thread.join();
    REQUIRE(proxy_ok.load());
}

void test_proxy_read_progresses_before_drain() {
    // Mirrors proxy_tests.rs read_progresses_while_proxy_flush_is_blocked:
    // small socket buffer forces backpressure while peer reply arrives first.
    int sv[2] = {-1, -1};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    int sndbuf = 64;
    (void)::setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    std::vector<uint8_t> payload(4096, 0x5A);
    std::jthread writer([&]() {
        try {
            size_t off = 0;
            while (off < payload.size()) {
                const ssize_t n =
                    ::send(sv[0], payload.data() + off, payload.size() - off, MSG_NOSIGNAL);
                REQUIRE(n > 0);
                off += static_cast<size_t>(n);
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "writer error: %s\n", e.what());
        }
    });

    const std::string pong = "pong";
    auto res = ::send(sv[1], pong.data(), pong.size(), MSG_NOSIGNAL);
    REQUIRE(res == 4);

    char reply[4] = {};
    size_t r = 0;
    while (r < 4) {
        const ssize_t n = ::recv(sv[0], reply + r, 4 - r, 0);
        REQUIRE(n > 0);
        r += static_cast<size_t>(n);
    }
    REQUIRE(std::memcmp(reply, "pong", 4) == 0);

    std::vector<uint8_t> received(4096);
    size_t got = 0;
    while (got < received.size()) {
        const ssize_t n = ::recv(sv[1], received.data() + got, received.size() - got, 0);
        REQUIRE(n > 0);
        got += static_cast<size_t>(n);
    }
    REQUIRE(received == payload);
    writer.join();
    ::close(sv[0]);
    ::close(sv[1]);
}

}  // namespace

int main() {
    try {
        TempHomeGuard guard;
        hbb_common::Config2::set_options({});

        auto run_case = [](const char* name, void (*fn)()) {
            std::fprintf(stderr, "[test_websocket] running %s...\n", name);
            std::fflush(stderr);
            fn();
        };
        run_case("test_endpoint_helpers", test_endpoint_helpers);
        run_case("test_accept_key_vector", test_accept_key_vector);
        run_case("test_check_ws", test_check_ws);
        run_case("test_loopback_ws_framing_and_modes", test_loopback_ws_framing_and_modes);
        run_case("test_raw_framing_fragmented_ping_pong_close_and_limits",
                 test_raw_framing_fragmented_ping_pong_close_and_limits);
        run_case("test_secured_stream_secretbox_and_plaintext_text_rejection",
                 test_secured_stream_secretbox_and_plaintext_text_rejection);
        run_case("test_loopback_wss_tls", test_loopback_wss_tls);
        run_case("test_proxy_connect_wss_bidirectional", test_proxy_connect_wss_bidirectional);
        run_case("test_proxy_read_progresses_before_drain",
                 test_proxy_read_progresses_before_drain);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_websocket exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_websocket: all checks passed\n");
    return 0;
}
