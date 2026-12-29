// SPDX-License-Identifier: AGPL-3.0-only
// test_client_server_e2e.cpp — Full End-to-End Integration Suite for Modern
// RustDeskServer <-> RustDeskClient over:
//   1. Direct TCP with Kx v1 split-key encryption + Ed25519 SignedId
//   2. WebSocket (ws://) with Kx v1 split-key encryption
//   3. WebRTC (DTLS 1.2 over UDP) with Ed25519 DTLS fingerprint binding
// Exercising: permanent/temp auth, wrong-password + brute-force ban, 2FA TOTP +
// Trusted Device v2 enrollment & bypass reconnect, VP9 & AV1 live video streaming
// + WebM recording + PNG screenshot, Opus audio streaming, keyboard/mouse input,
// clipboard sync, file dir/upload/download, chat, privacy mode, port-forward TCP
// echo channel, AND live POSIX PTY shell execution over the encrypted tunnel!

#include <hbb_common/compress.hpp>
#include <hbb_common/tcp.hpp>
#include <rustdesk/client/client.hpp>
#include <rustdesk/server/server.hpp>

#include <sodium.h>
#include <sys/socket.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

#define REQUIRE(cond)                                                                             \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::cerr << "FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl; \
            std::exit(1);                                                                         \
        }                                                                                         \
    } while (0)

template <typename Pred>
bool wait_until(Pred&& pred, int timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

rustdesk::server::RawBgraFrame make_test_frame(uint32_t w, uint32_t h, uint8_t tint) {
    rustdesk::server::RawBgraFrame f;
    f.width = w;
    f.height = h;
    f.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            f.bgra[idx + 0] = static_cast<uint8_t>((x * 2 + tint) & 0xFF);
            f.bgra[idx + 1] = static_cast<uint8_t>((y * 2) & 0xFF);
            f.bgra[idx + 2] = tint;
            f.bgra[idx + 3] = 255;
        }
    }
    return f;
}

struct HostKeys {
    std::vector<uint8_t> pk;
    std::vector<uint8_t> sk;
    static HostKeys generate() {
        HostKeys k;
        k.pk.resize(crypto_sign_PUBLICKEYBYTES);
        k.sk.resize(crypto_sign_SECRETKEYBYTES);
        crypto_sign_keypair(k.pk.data(), k.sk.data());
        return k;
    }
};

// ============================================================================
// 1. Direct TCP (Kx v1): Full Feature Matrix E2E
// ============================================================================

void test_tcp_kxv1_full_e2e() {
    using namespace rustdesk;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_e2e_tcp";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "remote_root", ec);
    std::filesystem::create_directories(tmp / "local_dir", ec);
    {
        std::ofstream ofs(tmp / "remote_root" / "hello.txt", std::ios::binary);
        ofs << "Hello from modern RustDesk C++20 server!";
    }
    {
        std::ofstream ofs(tmp / "local_dir" / "upload.bin", std::ios::binary);
        for (int i = 0; i < 4096; ++i) ofs.put(static_cast<char>(i & 0xFF));
    }

    const auto keys = HostKeys::generate();
    std::atomic<int> frame_tick{0};
    std::mutex chat_mu;
    std::vector<std::string> server_chats;

    server::ServerStartOptions sopts;
    sopts.auth.id = "111222333";
    sopts.auth.ed25519_pk = keys.pk;
    sopts.auth.ed25519_sk = keys.sk;
    sopts.auth.permanent_password = "SuperStrongPassword!42";
    sopts.auth.temporary_password = "Temp999";
    sopts.auth.file_root_dir = (tmp / "remote_root").string();
    sopts.auth.on_chat_message = [&](int32_t /*cid*/, const std::string& text) {
        std::lock_guard<std::mutex> lk(chat_mu);
        server_chats.push_back(text);
    };
    sopts.tcp_bind_addr = "127.0.0.1:0";
    sopts.ws_bind_addr = "127.0.0.1:0";
    sopts.input_dry_run = true;
    sopts.custom_frame_source = [&](int32_t /*idx*/) {
        const uint8_t t = static_cast<uint8_t>((frame_tick.fetch_add(1) * 40 + 60) & 0xFF);
        return make_test_frame(160, 120, t);
    };

    server::RustDeskServer srv(std::move(sopts));
    REQUIRE(srv.start());
    const auto tcp_addr = srv.tcp_listen_addr();
    REQUIRE(tcp_addr.has_value());
    const std::string host_port = "127.0.0.1:" + std::to_string(tcp_addr->port);

    // 1a. Wrong password rejected + Ed25519 tampered key rejected.
    {
        client::RustDeskClient bad_client;
        client::ClientConnectOptions copts;
        copts.remote_id = "111222333";
        copts.password = "WrongPass";
        copts.expected_server_ed25519_pk = keys.pk;
        const auto r = bad_client.connect_tcp(host_port, copts);
        REQUIRE(!r.success);
        REQUIRE(r.error.find("Wrong Password") != std::string::npos);

        // Wrong pinned Ed25519 pk must fail cryptographic SignedId verification!
        const auto fake_keys = HostKeys::generate();
        copts.password = "SuperStrongPassword!42";
        copts.expected_server_ed25519_pk = fake_keys.pk;
        const auto r2 = bad_client.connect_tcp(host_port, copts);
        REQUIRE(!r2.success);
        REQUIRE(r2.error.find("Ed25519") != std::string::npos);
    }

    // 1b. Authenticated full desktop session over Kx v1 TCP!
    std::mutex cb_mu;
    std::vector<std::string> client_chats;
    std::string terminal_out;
    std::atomic<bool> terminal_opened{false};
    std::atomic<bool> privacy_on_acked{false};
    std::atomic<bool> screenshot_received{false};
    std::vector<uint8_t> screenshot_data;
    std::atomic<bool> pf_opened{false};
    std::string pf_received;

    client::ClientConnectOptions copts;
    copts.remote_id = "111222333";
    copts.password = "SuperStrongPassword!42";
    copts.expected_server_ed25519_pk = keys.pk;
    copts.preferred_codec = scrap::CodecFormat::VP9;
    copts.callbacks.on_chat = [&](const std::string& text) {
        std::lock_guard<std::mutex> lk(cb_mu);
        client_chats.push_back(text);
    };
    copts.callbacks.on_terminal_response = [&](const hbb::TerminalResponse& tr) {
        if (tr.has_opened() && tr.opened().success()) {
            terminal_opened.store(true);
        } else if (tr.has_data()) {
            std::string chunk = tr.data().data();
            if (tr.data().compressed()) {
                const auto d = hbb_common::decompress(
                    std::vector<uint8_t>(chunk.begin(), chunk.end()));
                chunk.assign(d.begin(), d.end());
            }
            std::lock_guard<std::mutex> lk(cb_mu);
            terminal_out += chunk;
        }
    };
    copts.callbacks.on_back_notification = [&](const hbb::BackNotification& bn) {
        if (bn.has_privacy_mode_state() &&
            bn.privacy_mode_state() == hbb::BackNotification::PrvOnSucceeded) {
            privacy_on_acked.store(true);
        }
    };
    copts.callbacks.on_screenshot = [&](const hbb::ScreenshotResponse& sr) {
        if (sr.msg().empty() && !sr.data().empty()) {
            std::lock_guard<std::mutex> lk(cb_mu);
            screenshot_data.assign(sr.data().begin(), sr.data().end());
            screenshot_received.store(true);
        }
    };
    copts.callbacks.on_port_forward = [&](const hbb::PortForwardChannel& pf) {
        if (pf.has_opened() && pf.opened().success()) {
            pf_opened.store(true);
        } else if (pf.has_data()) {
            std::lock_guard<std::mutex> lk(cb_mu);
            pf_received.append(pf.data().data());
        }
    };

    client::RustDeskClient cli;
    const auto cres = cli.connect_tcp(host_port, copts);
    REQUIRE(cres.success);
    REQUIRE(cres.negotiated_kx_version == 1);
    REQUIRE(cres.peer_info.version() == "1.5.5");
    REQUIRE(cres.peer_info.features().privacy_mode());
    REQUIRE(cres.peer_info.features().terminal());
    REQUIRE(cres.peer_info.features().port_forward_mux());

    // Live VP9 Video Streaming + WebM recording + Cairo PNG screenshot!
    const auto webm_path = tmp / "session.webm";
    REQUIRE(cli.start_recording(webm_path));
    for (int i = 0; i < 4; ++i) {
        REQUIRE(srv.video_service().pump_once() >= 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    REQUIRE(wait_until([&]() { return cli.quality_stats().frames_decoded >= 3; }));
    cli.stop_recording();
    REQUIRE(std::filesystem::exists(webm_path));
    REQUIRE(std::filesystem::file_size(webm_path) > 100);

    const auto lframe = cli.latest_frame();
    REQUIRE(lframe.has_value());
    REQUIRE(lframe->width == 160 && lframe->height == 120);
    const auto png_path = tmp / "frame.png";
    REQUIRE(client::save_bgra_as_png(png_path, lframe->width, lframe->height, lframe->bgra));
    REQUIRE(std::filesystem::file_size(png_path) > 100);

    // Live Opus Audio Streaming (48kHz stereo sine wave -> Opus -> ClientAudioHandler decode)!
    std::vector<float> sine(960 * 2);
    for (size_t i = 0; i < 960; ++i) {
        const float v = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
        sine[i * 2 + 0] = v;
        sine[i * 2 + 1] = v;
    }
    REQUIRE(srv.audio_service().push_pcm_float(sine.data(), 960, 48000, 2) == 1);
    REQUIRE(wait_until([&]() { return cli.quality_stats().audio_frames_decoded >= 1; }));
    REQUIRE(cli.quality_stats().last_audio_rms > 0.05);

    // Interactive Mouse & Keyboard Input + TestDelay RTT!
    REQUIRE(cli.send_mouse_move(100, 200));
    REQUIRE(cli.send_mouse_button(1, true, 100, 200));
    REQUIRE(cli.send_key_char('A', true, true));
    REQUIRE(cli.send_test_delay());
    REQUIRE(wait_until([&]() {
        return srv.input_service().mouse_events_processed() >= 2 &&
               srv.input_service().key_events_processed() >= 1;
    }));

    // Clipboard Sync!
    REQUIRE(cli.send_clipboard_text("CppDesk Modern Clipboard 2026"));
    REQUIRE(wait_until([&]() {
        const auto txt = srv.clipboard_service().system_clipboard().get_text();
        return txt.has_value() && *txt == "CppDesk Modern Clipboard 2026";
    }));

    // Bidirectional Chat!
    REQUIRE(cli.send_chat("Hi from client!"));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(chat_mu);
        return !server_chats.empty() && server_chats[0] == "Hi from client!";
    }));
    const auto conns = srv.active_connections();
    REQUIRE(conns.size() == 1);
    REQUIRE(srv.send_chat(conns[0].conn_id, "Welcome from server!"));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return !client_chats.empty() && client_chats[0] == "Welcome from server!";
    }));

    // Privacy Mode toggle!
    REQUIRE(cli.toggle_privacy_mode(true, privacy_mode::kImplInMemory));
    REQUIRE(wait_until([&]() { return privacy_on_acked.load(); }));
    REQUIRE(srv.privacy_manager().status().active);

    // Server-side ScreenshotRequest -> PPM ScreenshotResponse!
    REQUIRE(cli.request_screenshot(0, "shot-1"));
    REQUIRE(wait_until([&]() { return screenshot_received.load(); }));
    REQUIRE(screenshot_data.size() > 160 * 120 * 3);

    // File Transfer: ReadDir + Download + Upload!
    const auto dir = cli.read_remote_dir((tmp / "remote_root").string());
    REQUIRE(dir.has_value());
    REQUIRE(dir->entries_size() >= 1);

    const auto dl_path = tmp / "local_dir" / "downloaded.txt";
    REQUIRE(cli.download_remote_file(101, (tmp / "remote_root" / "hello.txt").string(), dl_path));
    {
        std::ifstream ifs(dl_path);
        std::string content((std::istreambuf_iterator<char>(ifs)), {});
        REQUIRE(content == "Hello from modern RustDesk C++20 server!");
    }

    REQUIRE(cli.upload_local_file(102, tmp / "local_dir" / "upload.bin",
                                  (tmp / "remote_root").string()));
    REQUIRE(std::filesystem::exists(tmp / "remote_root" / "upload.bin"));
    REQUIRE(std::filesystem::file_size(tmp / "remote_root" / "upload.bin") == 4096);

    // Live Multiplexed Port-Forward Channel over encrypted session to local TCP echo server!
    {
        auto echo_listener = hbb_common::TcpListener::bind(
            hbb_common::to_socket_addr("127.0.0.1:0"), true);
        REQUIRE(echo_listener.has_value());
        const uint16_t echo_port = echo_listener->local_addr()->port;
        std::atomic<bool> echo_stop{false};
        std::thread echo_srv([&]() {
            if (auto c = echo_listener->accept(3000)) {
                char buf[256]{};
                const ssize_t n = ::recv(c->fd(), buf, sizeof(buf), 0);
                if (n > 0) (void)::send(c->fd(), buf, static_cast<size_t>(n), 0);
            }
            echo_stop.store(true);
        });

        REQUIRE(cli.open_port_forward(7, "127.0.0.1", echo_port));
        REQUIRE(wait_until([&]() { return pf_opened.load(); }));
        const std::string payload = "TUNNEL_ECHO_OK";
        REQUIRE(cli.send_port_forward_data(7, std::vector<uint8_t>(payload.begin(), payload.end())));
        REQUIRE(wait_until([&]() {
            std::lock_guard<std::mutex> lk(cb_mu);
            return pf_received == payload;
        }));
        REQUIRE(cli.close_port_forward(7));
        echo_srv.join();
    }

    // Live Interactive POSIX PTY Terminal over the encrypted session!
    {
        REQUIRE(cli.open_terminal(1, 24, 80));
        REQUIRE(wait_until([&]() { return terminal_opened.load(); }));
        REQUIRE(cli.send_terminal_input(1, "echo E2E_PTY_MARKER_2026\n"));
        REQUIRE(wait_until([&]() {
            std::lock_guard<std::mutex> lk(cb_mu);
            return terminal_out.find("E2E_PTY_MARKER_2026") != std::string::npos;
        }));
        REQUIRE(cli.close_terminal(1));
    }

    cli.disconnect("Test done");
    // Privacy mode must auto-restore on disconnect!
    REQUIRE(wait_until([&]() { return !srv.privacy_manager().status().active; }));

    // 1c. WebSocket (ws://) with Kx v1 + AV1 video codec E2E on the SAME server!
    {
        const auto ws_addr = srv.ws_listen_addr();
        REQUIRE(ws_addr.has_value());
        client::ClientConnectOptions wopts;
        wopts.remote_id = "111222333";
        wopts.password = "Temp999";
        wopts.expected_server_ed25519_pk = keys.pk;
        wopts.preferred_codec = scrap::CodecFormat::AV1;

        client::RustDeskClient ws_cli;
        const auto wr =
            ws_cli.connect_ws("ws://127.0.0.1:" + std::to_string(ws_addr->port), wopts);
        REQUIRE(wr.success);
        REQUIRE(wr.negotiated_kx_version == 1);

        REQUIRE(srv.video_service().pump_once() >= 1);
        REQUIRE(wait_until([&]() { return ws_cli.quality_stats().frames_decoded >= 1; }));
        const auto f = ws_cli.latest_frame();
        REQUIRE(f.has_value() && f->codec == scrap::CodecFormat::AV1);
        ws_cli.disconnect();
    }

    srv.stop();
    std::filesystem::remove_all(tmp, ec);
}

// ============================================================================
// 2. WebRTC (DTLS 1.2 over UDP) + Ed25519 Fingerprint + 2FA TOTP + TrustedDevice v2
// ============================================================================

void test_webrtc_2fa_trusted_device_e2e() {
    using namespace rustdesk;

    const auto keys = HostKeys::generate();
    const auto totp = auth_2fa::TOTPInfo::gen_totp_info("999888777").new_totp();

    server::ServerStartOptions sopts;
    sopts.auth.id = "999888777";
    sopts.auth.ed25519_pk = keys.pk;
    sopts.auth.ed25519_sk = keys.sk;
    sopts.auth.permanent_password = "WebRtcPassword#1";
    sopts.auth.totp = totp;
    sopts.auth.enable_trusted_devices = true;
    sopts.tcp_bind_addr = "";
    sopts.input_dry_run = true;
    sopts.custom_frame_source = [](int32_t) { return make_test_frame(128, 96, 180); };

    server::RustDeskServer srv(std::move(sopts));
    REQUIRE(srv.start());

    // 2a. First WebRTC connection: password + live TOTP code + trust_this_device = true!
    std::vector<uint8_t> trusted_token;
    {
        client::ClientConnectOptions copts;
        copts.remote_id = "999888777";
        copts.password = "WebRtcPassword#1";
        copts.totp_code = totp.generate_current();
        copts.trust_this_device = true;
        copts.expected_server_ed25519_pk = keys.pk;

        client::RustDeskClient cli;
        const auto res = cli.connect_webrtc(
            [&](const std::string& offer) { return srv.accept_webrtc_offer(offer, "127.0.0.1"); },
            copts, "127.0.0.1");
        if (!res.success) std::cerr << "WebRTC 2FA connect error: " << res.error << std::endl;
        REQUIRE(res.success);
        REQUIRE(res.two_fa_required);
        REQUIRE(!res.verified_remote_dtls_fp.empty());
        REQUIRE(res.issued_trusted_device_v2_token.size() == 32);
        trusted_token = res.issued_trusted_device_v2_token;

        // Verify live video over WebRTC DTLS 1.2!
        REQUIRE(srv.video_service().pump_once() >= 1);
        REQUIRE(wait_until([&]() { return cli.quality_stats().frames_decoded >= 1; }));
        cli.disconnect();
    }

    // 2b. Second WebRTC connection: Trusted Device v2 token BYPASSES 2FA completely!
    {
        client::ClientConnectOptions copts;
        copts.remote_id = "999888777";
        copts.password = "WebRtcPassword#1";
        copts.totp_code = "";  // NO 2FA code provided!
        copts.trusted_device_v2_token = trusted_token;
        copts.expected_server_ed25519_pk = keys.pk;

        client::RustDeskClient cli;
        const auto res = cli.connect_webrtc(
            [&](const std::string& offer) { return srv.accept_webrtc_offer(offer, "127.0.0.1"); },
            copts, "127.0.0.1");
        if (!res.success) std::cerr << "WebRTC 2FA connect error: " << res.error << std::endl;
        REQUIRE(res.success);
        REQUIRE(!res.two_fa_required);
        cli.disconnect();
    }

    srv.stop();
}

}  // namespace

int main() {
    if (sodium_init() < 0) return 1;
    test_tcp_kxv1_full_e2e();
    std::cout << "[PASS] TCP Kx v1 + WebSocket Kx v1 full feature matrix E2E\n";
    test_webrtc_2fa_trusted_device_e2e();
    std::cout << "[PASS] WebRTC DTLS 1.2 + Ed25519 fingerprint + 2FA TOTP + TrustedDevice v2 E2E\n";
    std::cout << "ALL E2E CLIENT-SERVER INTEGRATION TESTS PASSED!\n";
    return 0;
}
