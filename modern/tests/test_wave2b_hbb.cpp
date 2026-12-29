// SPDX-License-Identifier: AGPL-3.0-only
// test_wave2b_hbb.cpp — comprehensive tests for permanent_password, config_ext,
// Kx v1 split-key wire vectors, SOCKS5/HTTP CONNECT tunnels, WebRTC DTLS 1.2
// over UDP loopback, and unified Stream (Tcp / WebSocket / WebRTC).
#include <hbb_common/config.hpp>
#include <hbb_common/config_ext.hpp>
#include <hbb_common/password_security.hpp>
#include <hbb_common/permanent_password.hpp>
#include <hbb_common/stream.hpp>
#include <hbb_common/transport_ext.hpp>
#include <hbb_common/webrtc.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sodium.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define REQUIRE(cond) check((cond), #cond, __LINE__)

std::string to_hex(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0F]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

std::string b64_std(const std::vector<uint8_t>& v) {
    const size_t maxlen = sodium_base64_encoded_len(v.size(), sodium_base64_VARIANT_ORIGINAL);
    std::string out(maxlen, '\0');
    sodium_bin2base64(out.data(), maxlen, v.data(), v.size(), sodium_base64_VARIANT_ORIGINAL);
    out.resize(std::strlen(out.c_str()));
    return out;
}

// ============================================================================
// 1. permanent_password (all 15 upstream tests)
// ============================================================================

void test_permanent_password() {
    using namespace hbb_common;

    // 1. H1 storage roundtrip
    {
        const auto h1 = compute_permanent_password_h1("p@ssw0rd", "salt123");
        const auto stored = encode_permanent_password_storage_from_h1(h1);
        REQUIRE(stored.rfind(kPermanentPasswordHashPrefix, 0) == 0);
        REQUIRE(is_permanent_password_hashed_storage(stored));
        const auto decoded = decode_permanent_password_h1_from_hashed_storage(stored);
        REQUIRE(decoded.has_value() && constant_time_eq_32(*decoded, h1));
    }

    // 2. Encrypted storage uses "01" outer and "00" inner
    {
        const auto h1 = compute_permanent_password_h1("p@ssw0rd", "salt123");
        const auto storage = encode_permanent_password_encrypted_storage_from_h1(h1);
        REQUIRE(storage.has_value());
        REQUIRE(storage->rfind(kPermanentPasswordEncVersion, 0) == 0);
        REQUIRE(!is_permanent_password_hashed_storage(*storage));
        const auto [inner, decrypted, should_store] =
            decrypt_permanent_password_str_or_original(*storage);
        REQUIRE(decrypted);
        REQUIRE(!should_store);
        REQUIRE(inner.rfind(kPermanentPasswordHashPrefix, 0) == 0);
        const auto decoded = decode_permanent_password_h1_from_storage(*storage);
        REQUIRE(decoded.has_value() && *decoded == h1);
    }

    // 3. Encrypted hashed storage matches plain with salt
    {
        const std::string salt = "salt123";
        const auto h1 = compute_permanent_password_h1("p@ssw0rd", salt);
        const auto storage = *encode_permanent_password_encrypted_storage_from_h1(h1);
        REQUIRE(local_permanent_password_storage_is_usable_for_auth(storage, salt));
        REQUIRE(local_permanent_password_storage_matches_plain(storage, salt, "p@ssw0rd"));
        REQUIRE(!local_permanent_password_storage_matches_plain(storage, salt, "wrong"));
    }

    // 4-5. HBBS "00" hashed preset password storage
    {
        const std::string salt = "salt123";
        const auto h1 = compute_permanent_password_h1("p@ssw0rd", salt);
        const auto storage = encode_permanent_password_storage_from_h1(h1);
        REQUIRE(decode_preset_password_h1_from_storage(storage) == h1);
        REQUIRE(preset_permanent_password_storage_is_usable_for_auth(storage, salt));
        REQUIRE(preset_permanent_password_storage_matches_plain(storage, salt, "p@ssw0rd"));
        REQUIRE(!preset_permanent_password_storage_matches_plain(storage, salt, "wrong"));
    }

    // 6. Encrypted "01" hash storage is not accepted as preset storage
    {
        const std::string salt = "salt123";
        const auto h1 = compute_permanent_password_h1("p@ssw0rd", salt);
        const auto storage = *encode_permanent_password_encrypted_storage_from_h1(h1);
        REQUIRE(!preset_permanent_password_storage_is_usable_for_auth(storage, salt));
        REQUIRE(!preset_permanent_password_storage_matches_plain(storage, salt, "p@ssw0rd"));
    }

    // 7. HBBS "00"-shaped preset password without salt stays plaintext
    {
        const auto h1 = compute_permanent_password_h1("p@ssw0rd", "salt123");
        const auto storage = encode_permanent_password_storage_from_h1(h1);
        REQUIRE(preset_permanent_password_storage_is_usable_for_auth(storage, ""));
        REQUIRE(preset_permanent_password_storage_matches_plain(storage, "", storage));
        REQUIRE(!preset_permanent_password_storage_matches_plain(storage, "", "p@ssw0rd"));
    }

    // 8. Hashed local storage without salt is not usable
    {
        const auto h1 = compute_permanent_password_h1("p@ssw0rd", "salt123");
        const auto storage = *encode_permanent_password_encrypted_storage_from_h1(h1);
        REQUIRE(!local_permanent_password_storage_is_usable_for_auth(storage, ""));
        REQUIRE(!local_permanent_password_storage_matches_plain(storage, "", "p@ssw0rd"));
    }

    // 9-10. Legacy plain & malformed preset password handling
    {
        const std::string storage = "01not-a-valid-hash";
        REQUIRE(preset_permanent_password_storage_is_usable_for_auth(storage, ""));
        REQUIRE(preset_permanent_password_storage_matches_plain(storage, "", storage));
        for (const std::string& bad : {"01not-a-valid-hash", "00not-a-valid-hash"}) {
            REQUIRE(!preset_permanent_password_storage_is_usable_for_auth(bad, "preset-salt"));
            REQUIRE(!preset_permanent_password_storage_matches_plain(bad, "preset-salt", bad));
        }
    }

    // 11. Invalid "01" encrypted non-hash is rejected
    {
        const std::vector<uint8_t> plain{'n', 'o', 't', '-', 'a', '-', 'h', 'a', 's', 'h'};
        const auto enc = symmetric_crypt(plain, true);
        REQUIRE(enc.has_value());
        const std::string bad01 = std::string(kPermanentPasswordEncVersion) + b64_std(*enc);
        REQUIRE(!local_permanent_password_storage_is_usable_for_auth(bad01, "salt123"));
        REQUIRE(!local_permanent_password_storage_matches_plain(bad01, "salt123", bad01));
    }

    // 12-15. password_is_empty_or_not_hashed
    {
        const auto legacy =
            encrypt_str_or_original("legacy-secret", kPasswordEncVersion, kEncryptMaxLen);
        REQUIRE(password_is_empty_or_not_hashed(""));
        REQUIRE(password_is_empty_or_not_hashed("00secret"));
        REQUIRE(password_is_empty_or_not_hashed(legacy));

        const std::vector<uint8_t> invalid_payload(crypto_secretbox_MACBYTES + 1, 42);
        const std::string locked00 = std::string(kPasswordEncVersion) + b64_std(invalid_payload);
        REQUIRE(!password_is_empty_or_not_hashed(locked00));
        REQUIRE(!password_is_empty_or_not_hashed("01not-a-valid-hash"));
    }
}

// ============================================================================
// 2. Kx v1 split-key wire vectors (exact byte-for-byte parity with tcp.rs)
// ============================================================================

void test_kx_v1_wire_vectors() {
    using namespace hbb_common;

    const std::vector<uint8_t> key(32, 0x11);
    auto v0 = StreamEncrypt::from_key(key);
    const std::vector<uint8_t> hello{'h', 'e', 'l', 'l', 'o'};
    const auto sealed_v0 = v0.enc(hello);
    REQUIRE(to_hex(sealed_v0.data(), sealed_v0.size()) ==
            "3b768f827fdcc4af555b9e42533be6611e2c333481");

    KxTranscript t;
    t.initiator_pk.assign(32, 0x22);
    t.responder_pk.assign(32, 0x33);
    t.advertised = 1;
    t.picked = 1;

    auto init1 = StreamEncrypt::new_split(key, true, t);
    REQUIRE(to_hex(init1.send_key.data(), 32) ==
            "c189ec6e1935c0751cfc85a0f075405cae507d7925bb19687caf56cbb54e0ecf");
    REQUIRE(init1.recv_key.has_value());
    REQUIRE(to_hex(init1.recv_key->data(), 32) ==
            "8a62648e9195cb10ea900c0a24d2a166c1e982347a2dc6833c3e756bf5715d36");

    // Different advertised version produces distinct subkeys (exact vector).
    t.advertised = 3;
    auto init3 = StreamEncrypt::new_split(key, true, t);
    REQUIRE(to_hex(init3.send_key.data(), 32) ==
            "25b0778ae600f9731c7fa457d1cc5d40071b0aa3d34c90b53e1d5344b0e7123a");
    REQUIRE(init3.recv_key.has_value());
    REQUIRE(to_hex(init3.recv_key->data(), 32) ==
            "5bbde0ac6a708d4cd1ff807125d79cb6030bde62f7a66b6cc1a79e31bd657756");

    // Initiator <-> Responder split-key seal/open roundtrip.
    auto resp3 = StreamEncrypt::new_split(key, false, t);
    auto ct_i2r = init3.enc(hello);
    auto ct_r2i = resp3.enc(hello);
    REQUIRE(ct_i2r != ct_r2i);  // Distinct directional keys!
    auto pt_r = ct_i2r;
    resp3.dec(pt_r);
    REQUIRE(pt_r == hello);
    auto pt_i = ct_r2i;
    init3.dec(pt_i);
    REQUIRE(pt_i == hello);

    // Mismatched transcript fails decryption.
    t.advertised = 2;
    auto wrong_resp = StreamEncrypt::new_split(key, false, t);
    bool threw = false;
    try {
        auto copy = ct_i2r;
        wrong_resp.dec(copy);
    } catch (...) {
        threw = true;
    }
    REQUIRE(threw);

    // Short public key rejected.
    t.initiator_pk.resize(31);
    threw = false;
    try {
        (void)StreamEncrypt::new_split(key, true, t);
    } catch (...) {
        threw = true;
    }
    REQUIRE(threw);

    // kx_version_for clamping.
    REQUIRE(kx_version_for(0) == 0);
    REQUIRE(kx_version_for(1) == 1);
    REQUIRE(kx_version_for(99) == kKxVersionLatest);
}

// ============================================================================
// 3. Proxy tunnels (SOCKS5 + HTTP CONNECT + SOCKS5 UDP framing)
// ============================================================================

void test_proxy_tunnels() {
    using namespace hbb_common;

    // SOCKS5 UDP header encode/decode (IPv4 + IPv6)
    {
        const ResolvedAddr dst4{"203.0.113.42", 21116, AF_INET};
        const std::vector<uint8_t> payload{1, 2, 3, 4, 5};
        const auto pkt4 = socks5_encode_udp_header(dst4, payload.data(), payload.size());
        const auto dec4 = socks5_decode_udp_packet(pkt4.data(), pkt4.size());
        REQUIRE(dec4.has_value());
        REQUIRE(dec4->first.ip == "203.0.113.42" && dec4->first.port == 21116);
        REQUIRE(dec4->second == payload);

        const ResolvedAddr dst6{"2001:db8::1", 21117, AF_INET6};
        const auto pkt6 = socks5_encode_udp_header(dst6, payload.data(), payload.size());
        const auto dec6 = socks5_decode_udp_packet(pkt6.data(), pkt6.size());
        REQUIRE(dec6.has_value());
        REQUIRE(dec6->first.ip == "2001:db8::1" && dec6->first.port == 21117);
        REQUIRE(dec6->second == payload);
    }

    // Live loopback HTTP CONNECT handshake
    {
        auto listener = TcpListener::bind(to_socket_addr("127.0.0.1:0"), true);
        REQUIRE(listener.has_value());
        const uint16_t port = listener->local_addr()->port;
        std::string seen_req;
        std::thread srv([&]() {
            auto conn = listener->accept(5000);
            if (!conn.has_value()) return;
            char buf[512]{};
            const ssize_t n = ::recv(conn->fd(), buf, sizeof(buf) - 1, 0);
            if (n > 0) seen_req.assign(buf, static_cast<size_t>(n));
            const char* ok = "HTTP/1.1 200 Connection Established\r\n\r\n";
            (void)::send(conn->fd(), ok, std::strlen(ok), 0);
            // Echo one framed message over the tunneled TCP stream.
            if (auto frame = conn->next_timeout(3000)) {
                conn->send_raw(*frame);
            }
        });

        Socks5Server pconf;
        pconf.proxy = "http://127.0.0.1:" + std::to_string(port);
        pconf.username = "alice";
        pconf.password = "secret";
        auto tun = connect_via_proxy(pconf, "target.example.com", 21116, 5000);
        const std::vector<uint8_t> ping{'p', 'i', 'n', 'g'};
        REQUIRE(tun.send_raw(ping));
        const auto pong = tun.next_timeout(3000);
        REQUIRE(pong.has_value() && *pong == ping);
        srv.join();
        REQUIRE(seen_req.find("CONNECT target.example.com:21116 HTTP/1.1") != std::string::npos);
        REQUIRE(seen_req.find("Proxy-Authorization: Basic ") != std::string::npos);
    }

    // Live loopback SOCKS5 CONNECT handshake with user/pass auth
    {
        auto listener = TcpListener::bind(to_socket_addr("127.0.0.1:0"), true);
        REQUIRE(listener.has_value());
        const uint16_t port = listener->local_addr()->port;
        std::thread srv([&]() {
            auto conn = listener->accept(5000);
            if (!conn.has_value()) return;
            uint8_t buf[64]{};
            (void)::recv(conn->fd(), buf, 4, MSG_WAITALL);  // 05 02 00 02
            const uint8_t m_sel[2] = {0x05, 0x02};
            (void)::send(conn->fd(), m_sel, 2, 0);
            (void)::recv(conn->fd(), buf, 13, MSG_WAITALL);  // 01 04 user 06 pass12
            const uint8_t a_ok[2] = {0x01, 0x00};
            (void)::send(conn->fd(), a_ok, 2, 0);
            (void)::recv(conn->fd(), buf, 10, MSG_WAITALL);  // 05 01 00 01 <ip4> <port>
            const uint8_t rep[10] = {0x05, 0x00, 0x00, 0x01, 127, 0, 0, 1, 0x52, 0x7C};
            (void)::send(conn->fd(), rep, 10, 0);
            if (auto frame = conn->next_timeout(3000)) {
                conn->send_raw(*frame);
            }
        });

        Socks5Server pconf;
        pconf.proxy = "socks5://127.0.0.1:" + std::to_string(port);
        pconf.username = "user";
        pconf.password = "pass12";
        auto tun = connect_via_proxy(pconf, "127.0.0.1", 21116, 5000);
        const std::vector<uint8_t> msg{'s', 'o', 'c', 'k', 's'};
        REQUIRE(tun.send_raw(msg));
        const auto echo = tun.next_timeout(3000);
        REQUIRE(echo.has_value() && *echo == msg);
        srv.join();
    }
}

// ============================================================================
// 4. config_ext (LocalConfig, LanPeers, UserDefaultConfig, Ab, Group, Status, Policy)
// ============================================================================

void test_config_ext() {
    using namespace hbb_common;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave2b_cfg_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    ::setenv("HOME", tmp.c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (tmp / ".config").c_str(), 1);

    // LocalConfig
    LocalConfig::set_size(10, 20, 1280, 720);
    REQUIRE((LocalConfig::get_size() == Size{10, 20, 1280, 720}));
    LocalConfig::set_remote_id("123456789");
    REQUIRE(LocalConfig::get_remote_id() == "123456789");
    LocalConfig::set_fav({"111", "222"});
    REQUIRE(LocalConfig::get_fav().size() == 2);
    LocalConfig::set_option("custom-key", "val1");
    REQUIRE(LocalConfig::get_option("custom-key") == "val1");
    LocalConfig::set_flutter_option("theme", "dark");
    REQUIRE(LocalConfig::get_flutter_option("theme") == "dark");

    // LanPeers
    DiscoveryPeer dp{"987654321", "aa:bb:cc:dd:ee:ff", "192.168.1.42", "alice", "ws1", "Linux"};
    LanPeers::store({dp});
    const auto loaded_lan = LanPeers::load();
    REQUIRE(loaded_lan.peers.size() == 1);
    REQUIRE(loaded_lan.peers[0].is_same_peer(dp));
    REQUIRE(LanPeers::modify_time().has_value());

    // UserDefaultConfig
    UserDefaultConfig udef;
    udef.set("view_style", "shrink");
    REQUIRE(UserDefaultConfig::load().get("view_style") == "shrink");

    // Ab & Group caches
    Ab::store(R"({"guid":"g1","name":"Team","rule":3,"tags":["prod"],"peers":[{"id":"555","alias":"srv","online":true}]})");
    const auto ab = Ab::load();
    REQUIRE(ab.entries.size() == 1);
    REQUIRE(ab.entries[0].name == "Team");
    REQUIRE(ab.entries[0].peers.size() == 1 && ab.entries[0].peers[0].id == "555");
    Ab::remove();

    Group::store(R"({"peers":[{"id":"777","device_group_name":"ops"}],"users":[{"name":"bob"}],"device_groups":[{"name":"ops"}]})");
    const auto grp = Group::load();
    REQUIRE(grp.peers.size() == 1 && grp.users.size() == 1 && grp.device_groups.size() == 1);
    Group::remove();

    // Status
    Status::set("last-sync", "ok");
    REQUIRE(Status::get("last-sync") == "ok");

    // Permanent password config + policy overrides
    reset_policy_overrides();
    REQUIRE(set_permanent_password("TopSecret123!"));
    REQUIRE(has_local_permanent_password());
    REQUIRE(has_permanent_password());
    REQUIRE(!is_using_preset_password());
    const auto [pstorage, psalt] = get_local_permanent_password_storage_and_salt();
    REQUIRE(local_permanent_password_storage_matches_plain(pstorage, psalt, "TopSecret123!"));

    // Trusted device v2 storage
    set_trusted_devices_v2("{\"v\":2}");
    REQUIRE(has_trusted_devices_v2());
    set_peer_trusted_device_v2("555", "tok-abc");
    REQUIRE(get_peer_trusted_device_v2("555") == "tok-abc");
    REQUIRE(peer_exists("555"));
    REQUIRE(batch_peers({"555", "999999"}).size() == 1);

    // Preserving keys merge
    Config2::set_option("keep-me", "orig");
    set_options_preserving_keys({{"other", "new"}, {"keep-me", "overwrite"}}, {"keep-me"});
    REQUIRE(Config2::get_option("keep-me") == "orig");
    REQUIRE(Config2::get_option("other") == "new");

    std::filesystem::remove_all(tmp, ec);
}

// ============================================================================
// 5. WebRTC (STUN RFC 5389, SDP/ICE, LIVE DTLS 1.2 over UDP loopback, Stream)
// ============================================================================

void test_webrtc_and_unified_stream() {
    using namespace hbb_common;

    // STUN RFC 5389 Binding Request / Response roundtrip (IPv4 & IPv6)
    {
        const std::array<uint8_t, 12> tx{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
        const auto req = stun_encode_binding_request(tx);
        REQUIRE(req.size() == 20);
        REQUIRE(is_stun_packet(req.data(), req.size()));
        REQUIRE(!is_dtls_packet(req.data(), req.size()));

        const ResolvedAddr r4{"198.51.100.7", 54321, AF_INET};
        const auto resp4 = stun_encode_binding_response(tx, r4);
        const auto parsed4 = stun_parse_binding_response(resp4.data(), resp4.size());
        REQUIRE(parsed4.has_value());
        REQUIRE(parsed4->tx_id == tx);
        REQUIRE(parsed4->mapped_addr.ip == "198.51.100.7");
        REQUIRE(parsed4->mapped_addr.port == 54321);

        const ResolvedAddr r6{"2001:db8::42", 44332, AF_INET6};
        const auto resp6 = stun_encode_binding_response(tx, r6);
        const auto parsed6 = stun_parse_binding_response(resp6.data(), resp6.size());
        REQUIRE(parsed6.has_value());
        REQUIRE(parsed6->mapped_addr.ip == "2001:db8::42");
        REQUIRE(parsed6->mapped_addr.port == 44332);
    }

    // ICE server URL parser
    {
        const auto turn = parse_ice_server_url("turn:alice:p%40ss@turn.example.com:3478?transport=udp");
        REQUIRE(turn.has_value());
        REQUIRE(turn->is_turn);
        REQUIRE(turn->username == "alice");
        REQUIRE(turn->credential == "p@ss");
        REQUIRE(WebRTCStream::default_stun_servers().size() == 4);
    }

    // LIVE dual-endpoint DTLS 1.2 over UDP loopback handshake + 180 KiB reliable transfer!
    {
        WebRtcOptions offer_opts;
        offer_opts.role = WebRtcRole::Offerer;
        offer_opts.session_key = "loopback-offer";
        offer_opts.bind_ip = "127.0.0.1";

        WebRtcOptions answer_opts;
        answer_opts.role = WebRtcRole::Answerer;
        answer_opts.session_key = "loopback-answer";
        answer_opts.bind_ip = "127.0.0.1";

        auto offerer = WebRTCStream::create(offer_opts);
        auto answerer = WebRTCStream::create(answer_opts);

        const std::string offer_ep = offerer.local_endpoint();
        const std::string answer_ep = answerer.local_endpoint();
        REQUIRE(is_webrtc_endpoint(offer_ep));
        REQUIRE(WebRTCStream::endpoint_declares_all_ice(offer_ep));
        REQUIRE(WebRTCStream::active_session_count() >= 2);

        answerer.set_remote_endpoint(offer_ep);
        offerer.set_remote_endpoint(answer_ep);

        REQUIRE(offerer.wait_connected(5000));
        REQUIRE(answerer.wait_connected(5000));

        // DTLS SHA-256 fingerprints cross-match!
        const auto off_local_fp = offerer.local_dtls_fingerprint();
        const auto off_remote_fp = offerer.remote_dtls_fingerprint();
        const auto ans_local_fp = answerer.local_dtls_fingerprint();
        const auto ans_remote_fp = answerer.remote_dtls_fingerprint();
        REQUIRE(off_local_fp.has_value() && ans_remote_fp.has_value());
        REQUIRE(ans_local_fp.has_value() && off_remote_fp.has_value());
        REQUIRE(*off_local_fp == *ans_remote_fp);
        REQUIRE(*ans_local_fp == *off_remote_fp);
        REQUIRE(*off_local_fp != *ans_local_fp);  // Distinct ephemeral certs!

        // Identity binding via set_key toggles is_secured()
        REQUIRE(!offerer.is_secured());
        offerer.set_key(std::vector<uint8_t>(32, 0xAA));
        REQUIRE(offerer.is_secured());

        // Wrap both in unified Stream::WebRTC and transfer small + 180 KiB fragmented message!
        Stream s_off = Stream::from_webrtc(offerer);
        Stream s_ans = Stream::from_webrtc(answerer);
        REQUIRE(s_off.is_webrtc());
        REQUIRE(s_off.dtls_fingerprint(true) == off_local_fp);
        REQUIRE(s_off.dtls_fingerprint(false) == ans_local_fp);

        // set_negotiated_key v1 must reject WebRTC (upstream parity!)
        KxTranscript kt;
        kt.initiator_pk.assign(32, 1);
        kt.responder_pk.assign(32, 2);
        kt.advertised = 1;
        kt.picked = 1;
        bool rejected_v1 = false;
        try {
            s_off.set_negotiated_key(std::vector<uint8_t>(32, 0), true, kt);
        } catch (...) {
            rejected_v1 = true;
        }
        REQUIRE(rejected_v1);

        // Send 180 KiB payload (157 MTU-safe encrypted DTLS ARQ fragments)
        std::vector<uint8_t> big(180 * 1024);
        for (size_t i = 0; i < big.size(); ++i) {
            big[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
        }
        const uint64_t rx_before = s_ans.rx_progress().value_or(0);
        REQUIRE(s_off.send_raw(big));
        const auto got = s_ans.next_timeout(8000);
        REQUIRE(got.has_value());
        REQUIRE(got->size() == big.size());
        REQUIRE(*got == big);
        const uint64_t rx_after = s_ans.rx_progress().value_or(0);
        REQUIRE(rx_after > rx_before);

        // Reverse direction reply
        const std::vector<uint8_t> ack{'O', 'K', '!'};
        REQUIRE(s_ans.send_raw(ack));
        const auto got_ack = s_off.next_timeout(5000);
        REQUIRE(got_ack.has_value() && *got_ack == ack);

        s_off.close_webrtc();
        s_ans.close_webrtc();
    }
}

}  // namespace

int main() {
    if (sodium_init() < 0) {
        std::cerr << "sodium_init failed\n";
        return 1;
    }
    test_permanent_password();
    test_kx_v1_wire_vectors();
    test_proxy_tunnels();
    test_config_ext();
    test_webrtc_and_unified_stream();

    if (g_failures != 0) {
        std::cerr << g_failures << " Wave 2B failure(s)\n";
        return 1;
    }
    std::cout << "test_wave2b_hbb: permanent_password, Kx v1 vectors, SOCKS5/HTTP tunnels, "
                 "config_ext, WebRTC DTLS 1.2 over UDP & unified Stream passed.\n";
    return 0;
}
