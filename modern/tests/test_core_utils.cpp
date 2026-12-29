// SPDX-License-Identifier: AGPL-3.0-only
// test_core_utils.cpp — tests for auth_2fa, update_hash, audio_resampler, lan, and kcp_stream.
#include <rustdesk/audio_resampler.hpp>
#include <rustdesk/auth_2fa.hpp>
#include <rustdesk/kcp_stream.hpp>
#include <rustdesk/lan.hpp>
#include <rustdesk/update_hash.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void require(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}
#define REQUIRE(cond) require((cond), #cond, __LINE__)

void test_auth_2fa() {
    using namespace rustdesk::auth_2fa;

    // RFC 6238 / RFC 4226 known SHA-1 vector: secret = "12345678901234567890"
    const std::string rfc_secret_str = "12345678901234567890";
    std::vector<uint8_t> rfc_secret(rfc_secret_str.begin(), rfc_secret_str.end());
    Totp totp8(rfc_secret, 8, 1, 30, "RustDesk Connection", "123456789");
    REQUIRE(totp8.generate_at(59) == "94287082");
    REQUIRE(totp8.generate_at(1111111109) == "07081804");
    REQUIRE(totp8.check_at("94287082", 59));
    REQUIRE(totp8.check_at("94287082", 65));  // skew=1 accepts previous step
    REQUIRE(!totp8.check_at("00000000", 59));

    // Base32 round-trip
    const std::string b32 = base32_encode(rfc_secret);
    REQUIRE(base32_decode(b32) == rfc_secret);

    // TOTPInfo encrypted JSON round-trip
    auto info = TOTPInfo::gen_totp_info("987654321", 6);
    const std::string encoded = info.into_string();
    auto decoded = TOTPInfo::from_str(encoded);
    const std::string code = decoded.generate_current();
    REQUIRE(code.size() == 6);
    REQUIRE(decoded.check_current(code));
    REQUIRE(decoded.get_url().find("otpauth://totp/") == 0);

    // Upstream test: telegram_bot_debug_redacts_both_token_fields
    TelegramBot bot;
    bot.token_str = "test-telegram-token";
    bot.token = {17, 29, 43};
    bot.chat_id = "test-chat";
    const std::string dbg = bot.debug_string();
    REQUIRE(dbg.find(bot.token_str) == std::string::npos);
    REQUIRE(dbg.find("17") == std::string::npos);
    REQUIRE(dbg.find(bot.chat_id) != std::string::npos);

    // Upstream test: telegram_request_has_no_tls_fallback_and_hides_the_token
    const int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(srv >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    REQUIRE(::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    REQUIRE(::listen(srv, 4) == 0);
    socklen_t alen = sizeof(addr);
    REQUIRE(::getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    const uint16_t port = ntohs(addr.sin_port);
    std::atomic<int> attempts{0};
    std::thread acceptor([&]() {
        const int c = ::accept(srv, nullptr, nullptr);
        if (c >= 0) {
            attempts.fetch_add(1);
            ::close(c);
        }
    });
    const std::string secret_token = "123456:test-telegram-token";
    bool threw = false;
    std::string err_msg;
    try {
        (void)post_telegram("https://127.0.0.1:" + std::to_string(port) + "/bot" + secret_token + "/sendMessage", "");
    } catch (const std::exception& e) {
        threw = true;
        err_msg = e.what();
    }
    ::close(srv);
    acceptor.join();
    REQUIRE(threw);
    REQUIRE(err_msg.find(secret_token) == std::string::npos);
    REQUIRE(attempts.load() == 1);
}

void test_update_hash() {
    using namespace rustdesk::update_hash;
    const std::string expected = "304ca1638c5effa6832e0e15b958a8f74847efe4df9c3f3187216e921c168fed";
    std::istringstream ss("rustdesk");
    ss.seekg(0, std::ios::end);
    verify_sha256_reader(ss, "  304CA1638C5EFFA6832E0E15B958A8F74847EFE4DF9C3F3187216E921C168FED  ");
    REQUIRE(ss.tellg() == 0);

    bool invalid_caught = false;
    try {
        verify_sha256_reader(ss, "invalid");
    } catch (const Sha256VerificationError& e) {
        invalid_caught = (e.kind == Sha256ErrorKind::InvalidExpected);
    }
    REQUIRE(invalid_caught);

    bool mismatch_caught = false;
    try {
        verify_sha256_reader(ss, std::string(64, '0'));
    } catch (const Sha256VerificationError& e) {
        mismatch_caught = (e.kind == Sha256ErrorKind::Mismatch);
    }
    REQUIRE(mismatch_caught);
    REQUIRE(ss.tellg() == 0);
}

void test_audio_resampler() {
    using namespace rustdesk::audio;
    constexpr uint32_t kInRate = 24000;
    constexpr uint32_t kOutRate = 48000;
    constexpr uint16_t kCh = 2;
    constexpr size_t kChunkFrames = 240;
    constexpr size_t kChunkCount = 4;
    constexpr float kFreq = 997.0f;
    constexpr float kAmp = 0.5f;
    constexpr float kTwoPi = 6.28318530717958647692f;

    std::vector<float> input;
    input.reserve(kChunkFrames * kChunkCount * kCh);
    for (size_t f = 0; f < kChunkFrames * kChunkCount; ++f) {
        const float s = kAmp * std::sin(kTwoPi * kFreq * static_cast<float>(f) / static_cast<float>(kInRate));
        input.push_back(s);
        input.push_back(s);
    }

    AudioResamplerConfig cfg{kInRate, kOutRate, kCh};
    AudioResampler whole(cfg);
    const auto whole_out = whole.process(input);
    const size_t expected_frames = kChunkFrames * kChunkCount * kOutRate / kInRate - 1;

    for (size_t chunk_frames : {kChunkFrames, size_t{73}}) {
        AudioResampler r(cfg);
        std::vector<float> concat;
        const size_t step = chunk_frames * kCh;
        for (size_t off = 0; off < input.size(); off += step) {
            const size_t len = std::min(step, input.size() - off);
            auto part = r.process(input.data() + off, len);
            concat.insert(concat.end(), part.begin(), part.end());
        }
        REQUIRE(concat.size() / kCh == expected_frames);
        REQUIRE(concat == whole_out);
    }

    // Downsample across packet boundaries (upstream test)
    AudioResampler down(AudioResamplerConfig{2, 1, 1});
    auto out = down.process({0.0f, 1.0f, 2.0f});
    auto out2 = down.process({3.0f, 4.0f, 5.0f, 6.0f});
    out.insert(out.end(), out2.begin(), out2.end());
    REQUIRE((out == std::vector<float>{0.0f, 2.0f, 4.0f, 6.0f}));

    // FixedFrameAudioResampler emits exact packets
    FixedFrameAudioResampler fixed(cfg, 480);
    auto packets = fixed.process(input);
    REQUIRE(packets.size() >= 2);
    for (const auto& pkt : packets) {
        REQUIRE(pkt.size() == 480 * kCh);
    }
}

void test_lan() {
    using namespace rustdesk::lan;
    auto ifaces = []() {
        NetworkInterface nif;
        nif.name = "eth0";
        nif.ipv4.push_back({{203, 0, 113, 10}, {255, 255, 255, 0}});
        return std::vector<NetworkInterface>{nif};
    };
    REQUIRE(!is_local_ping({198, 51, 100, 20}, ifaces));
    for (std::array<uint8_t, 4> ip : std::vector<std::array<uint8_t, 4>>{
             {203, 0, 113, 20}, {10, 77, 2, 20}, {172, 16, 0, 1},
             {192, 168, 0, 1}, {169, 254, 1, 2}, {100, 64, 0, 1}, {127, 0, 0, 1}}) {
        REQUIRE(is_local_ping(ip, ifaces));
    }

    // Full cache only refreshes existing peers (upstream lan/discovery.rs test)
    DiscoveryPeer peer;
    peer.id = "123456";
    peer.online = true;
    peer.ip_mac["192.0.2.2"] = "02:00:00:00:00:02";
    REQUIRE(!discovery::merge(peer, std::nullopt, kMaxPeers).has_value());

    DiscoveryPeer old;
    old.id = peer.id;
    old.ip_mac["192.0.2.1"] = "02:00:00:00:00:01";
    auto saved = discovery::merge(peer, old, kMaxPeers);
    REQUIRE(saved.has_value());
    REQUIRE(saved->online);
    REQUIRE(saved->ip_mac == peer.ip_mac);

    // Wake-on-LAN Magic Packet verification
    auto mac = parse_mac_addr("aa:bb:cc:dd:ee:ff");
    REQUIRE(mac.has_value());
    auto pkt = build_wol_magic_packet(*mac);
    REQUIRE(pkt.size() == 102);
    for (int i = 0; i < 6; ++i) REQUIRE(pkt[i] == 0xFF);
    for (int rep = 0; rep < 16; ++rep) {
        REQUIRE(pkt[6 + rep * 6] == 0xAA);
        REQUIRE(pkt[6 + rep * 6 + 5] == 0xFF);
    }
}

std::pair<int, int> make_connected_udp_pair() {
    auto bind_lo = []() {
        int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        return fd;
    };
    int a = bind_lo();
    int b = bind_lo();
    sockaddr_in aa{}, bb{};
    socklen_t la = sizeof(aa), lb = sizeof(bb);
    ::getsockname(a, reinterpret_cast<sockaddr*>(&aa), &la);
    ::getsockname(b, reinterpret_cast<sockaddr*>(&bb), &lb);
    ::connect(a, reinterpret_cast<sockaddr*>(&bb), sizeof(bb));
    ::connect(b, reinterpret_cast<sockaddr*>(&aa), sizeof(aa));
    return {a, b};
}

void test_kcp_stream() {
    using namespace rustdesk;
    // 1. Roundtrip + graceful close
    {
        auto [fd_a, fd_b] = make_connected_udp_pair();
        std::optional<KcpStream> sa, sb;
        std::thread tb([&]() { sb = KcpStream::accept(fd_b, std::chrono::seconds(5)); });
        sa = KcpStream::connect(fd_a, std::chrono::seconds(5));
        tb.join();

        REQUIRE(sa->send_bytes({'p', 'i', 'n', 'g'}));
        auto got = sb->next_timeout(5000);
        REQUIRE(got.has_value() && *got == (std::vector<uint8_t>{'p', 'i', 'n', 'g'}));

        REQUIRE(sb->send_bytes({'p', 'o', 'n', 'g'}));
        auto got2 = sa->next_timeout(5000);
        REQUIRE(got2.has_value() && *got2 == (std::vector<uint8_t>{'p', 'o', 'n', 'g'}));
        REQUIRE(sa->peer_silent_for().has_value());

        sa->close();
        auto eof = sb->next_timeout(3000);
        REQUIRE(!eof.has_value());
    }

    // 2. Upstream test: 50 x 32KB frames queued and immediate close delivers ALL frames intact!
    {
        auto [fd_a, fd_b] = make_connected_udp_pair();
        std::optional<KcpStream> tx, rx;
        std::thread tb([&]() { rx = KcpStream::accept(fd_b, std::chrono::seconds(5)); });
        tx = KcpStream::connect(fd_a, std::chrono::seconds(5));
        tb.join();

        constexpr size_t kN = 50;
        const std::vector<uint8_t> payload(32 * 1024, 7);
        std::thread sender([&]() {
            for (size_t i = 0; i < kN; ++i) {
                (void)tx->send_bytes(payload);
            }
            tx->close();
        });
        size_t got = 0;
        while (auto frame = rx->next_timeout(8000)) {
            REQUIRE(frame->size() == payload.size());
            REQUIRE((*frame)[0] == 7 && (*frame)[frame->size() - 1] == 7);
            ++got;
        }
        sender.join();
        REQUIRE(got == kN);
    }
}

}  // namespace

int main() {
    test_auth_2fa();
    test_update_hash();
    test_audio_resampler();
    test_lan();
    test_kcp_stream();
    if (g_failures != 0) {
        std::cerr << g_failures << " core_utils failure(s)\n";
        return 1;
    }
    std::cout << "test_core_utils_modern: auth_2fa, update_hash, audio_resampler, lan & kcp_stream all passed.\n";
    return 0;
}
