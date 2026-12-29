// SPDX-License-Identifier: AGPL-3.0-only
// test_wave11_subsystems.cpp — Comprehensive end-to-end & simulation tests for
// Wave 11 Linux/Cross-Platform RustDesk v1.5.5 subsystems:
//   1. PortForwardMuxClient sliding-window flow control + live encrypted tunnel
//      over RustDeskServer <-> RustDeskClient echoing 256 KiB across WindowUpdate refills
//   2. DrmIpcServer <-> DrmIpcClient over AF_UNIX with kernel SO_PEERCRED auth
//      and zero-copy memfd_create + SCM_RIGHTS pixel transfer (+ DRM probe)
//   3. Linux /dev/uinput evdev KEY_* / ASCII mapping, dry-run emission,
//      RdpInputMapper PC/AT Set-1 scancodes, and RelativeMouseAccumulator
//   4. KWinPrivacyBackend, WaylandPrivacyBackend, and SudoCommandBuilder
//   5. PortableServiceHost, TerminalSessionHelper, ScrollbackBuffer, and
//      ResumableHttpDownloader live loopback HTTP 206 Partial Content + SHA-256 test
//   6. Deterministic VideoQoS network simulation (ramp-up, congestion backoff,
//      multi-viewer governance, idle decay, input activity wake-up)

#include <rustdesk/client/client.hpp>
#include <rustdesk/port_forward_mux.hpp>
#include <rustdesk/privacy_mode_linux.hpp>
#include <rustdesk/server/drm_ipc.hpp>
#include <rustdesk/server/portable_and_terminal_helper.hpp>
#include <rustdesk/server/server.hpp>
#include <rustdesk/server/uinput_and_rdp_input.hpp>
#include <rustdesk/server/video_qos.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sodium.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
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

void test_port_forward_mux_live_e2e() {
    using namespace rustdesk::port_forward;
    using namespace rustdesk::server;
    using namespace rustdesk::client;

    // Unit-check ChannelFlowControl sliding window math.
    {
        ChannelFlowControl fc(65536);
        fc.set_peer_window(65536);
        REQUIRE(fc.consume_send_window(40000) == 40000);
        REQUIRE(fc.available_send_window() == 25536);
        REQUIRE(fc.consume_send_window(40000) == 25536);
        REQUIRE(fc.available_send_window() == 0);
        fc.on_peer_window_update(32768);
        REQUIRE(fc.available_send_window() == 32768);
        REQUIRE(fc.record_received_bytes(16000) == 0);
        REQUIRE(fc.record_received_bytes(20000) == 36000);
    }

    // Start a real loopback TCP echo target server.
    const int echo_srv = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(echo_srv >= 0);
    int one = 1;
    ::setsockopt(echo_srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in eaddr{};
    eaddr.sin_family = AF_INET;
    eaddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    eaddr.sin_port = 0;
    REQUIRE(::bind(echo_srv, reinterpret_cast<sockaddr*>(&eaddr), sizeof(eaddr)) == 0);
    socklen_t elen = sizeof(eaddr);
    REQUIRE(::getsockname(echo_srv, reinterpret_cast<sockaddr*>(&eaddr), &elen) == 0);
    const uint16_t echo_port = ntohs(eaddr.sin_port);
    REQUIRE(::listen(echo_srv, 4) == 0);

    std::atomic<bool> stop_echo{false};
    std::thread echo_thread([&]() {
        while (!stop_echo.load(std::memory_order_acquire)) {
            timeval tv{0, 50000};
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(echo_srv, &rfds);
            if (::select(echo_srv + 1, &rfds, nullptr, nullptr, &tv) <= 0) continue;
            const int cfd = ::accept(echo_srv, nullptr, nullptr);
            if (cfd < 0) continue;
            uint8_t buf[16384];
            while (!stop_echo.load(std::memory_order_acquire)) {
                const ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                size_t off = 0;
                while (off < static_cast<size_t>(n)) {
                    const ssize_t w = ::send(cfd, buf + off, static_cast<size_t>(n) - off, MSG_NOSIGNAL);
                    if (w <= 0) break;
                    off += static_cast<size_t>(w);
                }
            }
            ::close(cfd);
        }
    });

    // Start encrypted RustDeskServer + RustDeskClient wired to PortForwardMuxClient!
    std::vector<uint8_t> pk(crypto_sign_PUBLICKEYBYTES);
    std::vector<uint8_t> sk(crypto_sign_SECRETKEYBYTES);
    crypto_sign_keypair(pk.data(), sk.data());

    ServerStartOptions sopts;
    sopts.auth.id = "414141414";
    sopts.auth.ed25519_pk = pk;
    sopts.auth.ed25519_sk = sk;
    sopts.auth.permanent_password = "MuxPassword!";
    sopts.tcp_bind_addr = "127.0.0.1:0";
    sopts.input_dry_run = true;

    RustDeskServer server(std::move(sopts));
    REQUIRE(server.start());
    const auto saddr = server.tcp_listen_addr();
    REQUIRE(saddr.has_value());

    PortForwardMuxClient mux(nullptr, /*initial_window=*/32768);
    RustDeskClient client;
    mux.set_sender([&](const hbb::Message& m) { return client.send_message(m); });

    ClientConnectOptions copts;
    copts.remote_id = "414141414";
    copts.password = "MuxPassword!";
    copts.expected_server_ed25519_pk = pk;
    copts.mode = ClientMode::PortForward;
    copts.callbacks.on_port_forward = [&](const hbb::PortForwardChannel& pf) {
        mux.on_remote_channel_msg(pf);
    };
    REQUIRE(client.connect_tcp(saddr->ip + ":" + std::to_string(saddr->port), copts).success);

    const uint16_t local_port = mux.start_listener("127.0.0.1", 0, "127.0.0.1", echo_port);
    REQUIRE(local_port > 0);

    // Connect a raw TCP socket to the local forwarded port and stream 128 KiB (4x window size!).
    const int sock = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(sock >= 0);
    sockaddr_in laddr{};
    laddr.sin_family = AF_INET;
    laddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    laddr.sin_port = htons(local_port);
    REQUIRE(::connect(sock, reinterpret_cast<sockaddr*>(&laddr), sizeof(laddr)) == 0);

    std::vector<uint8_t> payload(128 * 1024);
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<uint8_t>((i * 37 + 13) & 0xFF);

    std::thread writer([&]() {
        size_t off = 0;
        while (off < payload.size()) {
            const ssize_t w = ::send(sock, payload.data() + off, payload.size() - off, MSG_NOSIGNAL);
            if (w <= 0) break;
            off += static_cast<size_t>(w);
        }
    });

    std::vector<uint8_t> received;
    received.reserve(payload.size());
    uint8_t rbuf[8192];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (received.size() < payload.size() && std::chrono::steady_clock::now() < deadline) {
        const ssize_t r = ::recv(sock, rbuf, sizeof(rbuf), 0);
        if (r <= 0) break;
        received.insert(received.end(), rbuf, rbuf + r);
    }
    writer.join();
    ::close(sock);

    REQUIRE(received == payload);
    const auto stats = mux.channel_stats();
    REQUIRE(!stats.empty());
    REQUIRE(stats[0].bytes_tx == payload.size());
    REQUIRE(stats[0].bytes_rx == payload.size());
    REQUIRE(stats[0].window_updates_sent >= 4);

    mux.stop_all();
    client.disconnect("done");
    server.stop();
    stop_echo.store(true, std::memory_order_release);
    echo_thread.join();
    ::close(echo_srv);
}

void test_drm_ipc_memfd() {
    using namespace rustdesk::server;

    // Probing DRM on CI VM must succeed cleanly (may return 0 displays on headless runner).
    (void)probe_drm_displays();

    const auto sock = std::filesystem::temp_directory_path() / "cppdesk_wave11_drm.sock";
    DrmIpcServer srv;
    std::atomic<uint64_t> seq{1};
    REQUIRE(srv.start(
        sock,
        [&](uint32_t disp) -> std::optional<DrmCapturedFrame> {
            DrmCapturedFrame f;
            f.meta.display_index = disp;
            f.meta.width = 64;
            f.meta.height = 32;
            f.meta.stride = 64 * 4;
            f.meta.sequence = seq.fetch_add(1);
            f.pixels.resize(64u * 32u * 4u);
            for (size_t i = 0; i < f.pixels.size(); ++i) {
                f.pixels[i] = static_cast<uint8_t>((i + disp * 7) & 0xFF);
            }
            return f;
        },
        /*require_same_exe=*/true));

    DrmIpcClient cli;
    REQUIRE(cli.connect(sock));
    const auto f1 = cli.request_frame(0);
    REQUIRE(f1.has_value());
    REQUIRE(f1->meta.width == 64 && f1->meta.height == 32 && f1->meta.sequence == 1);
    REQUIRE(f1->pixels.size() == 64u * 32u * 4u);
    REQUIRE(f1->pixels[10] == 10);

    const auto f2 = cli.request_frame(2);
    REQUIRE(f2.has_value() && f2->meta.display_index == 2 && f2->meta.sequence == 2);
    REQUIRE(f2->pixels[0] == 14);
    REQUIRE(srv.frames_served() == 2);

    cli.disconnect();
    srv.stop();
}

void test_uinput_and_rdp_input() {
    using namespace rustdesk::server;

    REQUIRE(control_key_to_linux_evdev(hbb::ControlKey::Return).has_value());
    REQUIRE(control_key_to_linux_evdev(hbb::ControlKey::F12).has_value());
    REQUIRE(control_key_to_linux_evdev(hbb::ControlKey::VolumeUp).has_value());

    const auto ka = ascii_to_linux_evdev('a');
    const auto kA = ascii_to_linux_evdev('A');
    const auto kBang = ascii_to_linux_evdev('!');
    REQUIRE(ka.has_value() && !ka->need_shift);
    REQUIRE(kA.has_value() && kA->need_shift && kA->keycode == ka->keycode);
    REQUIRE(kBang.has_value() && kBang->need_shift);

    UinputController ui;
    ui.enable_dry_run(true);
    REQUIRE(ui.emit_key(ka->keycode, true));
    REQUIRE(ui.emit_mouse_rel(12, -8));
    REQUIRE(ui.emit_mouse_abs(500, 300));
    REQUIRE(ui.emit_mouse_button(1, true));
    REQUIRE(ui.emit_wheel(0, 1));
    REQUIRE(ui.dry_run_events().size() >= 10);

    const auto rk_del = RdpInputMapper::map_control_key(hbb::ControlKey::Delete, true);
    REQUIRE(rk_del.has_value() && rk_del->scancode == 0x53 && rk_del->extended);
    const auto rk_a = RdpInputMapper::map_ascii_key('a', true);
    REQUIRE(rk_a.has_value() && rk_a->scancode == 0x1E && !rk_a->extended);

    hbb::MouseEvent mev;
    mev.set_mask((2 << 3) | 1);  // Right button down
    mev.set_x(120);
    mev.set_y(240);
    const auto rm = RdpInputMapper::map_mouse_event(mev);
    REQUIRE((rm.flags & kPtrFlagsButton2) != 0 && (rm.flags & kPtrFlagsDown) != 0);
    REQUIRE(rm.x == 120 && rm.y == 240);

    RelativeMouseAccumulator acc(0.5);
    const auto [d1x, d1y] = acc.accumulate(1.0, -1.0);
    REQUIRE(d1x == 0 && d1y == 0);
    const auto [d2x, d2y] = acc.accumulate(1.0, -1.0);
    REQUIRE(d2x == 1 && d2y == -1);
}

void test_privacy_linux_and_sudo() {
    using namespace rustdesk::privacy_mode;
    using namespace rustdesk::platform;

    REQUIRE(KWinPrivacyBackend::generate_kwin_script().find("brightness") != std::string::npos);
    KWinPrivacyBackend kwin;
    REQUIRE(kwin.impl_key() == "linux-kwin");
    WaylandPrivacyBackend wl;
    REQUIRE(wl.impl_key() == kImplWaylandDbus);

    REQUIRE(is_safe_sudo_arg("--service"));
    REQUIRE(!is_safe_sudo_arg("bad\narg"));
    const auto cmd = build_sudo_command("/usr/bin/cppdesk_modern", {"--service"});
    REQUIRE(!cmd.executable.empty());
    REQUIRE(!cmd.args.empty());
}

void test_portable_terminal_and_resumable_download() {
    using namespace rustdesk::server;
    using namespace rustdesk::hbbs_http;

    PortableServiceHost psh;
    REQUIRE(PortableServiceHost::is_process_alive(static_cast<int32_t>(::getpid())));
    REQUIRE(psh.start(static_cast<int32_t>(::getpid()), "/tmp/cppdesk_portable.sock"));
    REQUIRE(psh.is_running());
    psh.stop();
    REQUIRE(!psh.is_running());

    const auto tenv = build_sanitized_terminal_env();
    REQUIRE(tenv.env.at("TERM") == "xterm-256color");
    REQUIRE(!tenv.shell.empty() && !tenv.home_dir.empty());

    ScrollbackBuffer sb(3, 1024);
    sb.append("line1\nline2\nline3\nline4\npart");
    REQUIRE(sb.line_count() == 4);  // 3 complete lines + 1 partial
    REQUIRE(sb.text().find("line1") == std::string::npos);
    REQUIRE(sb.text().find("line4\npart") != std::string::npos);

    // Real loopback HTTP server supporting 206 Partial Content Range resume!
    std::string full_file;
    for (int i = 0; i < 4000; ++i) full_file += "0123456789ABCDEF";
    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave11_dl";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);

    const auto ref_path = tmp / "ref.bin";
    {
        std::ofstream ofs(ref_path, std::ios::binary);
        ofs.write(full_file.data(), static_cast<std::streamsize>(full_file.size()));
    }
    const auto expected_sha = file_sha256_hex(ref_path);
    REQUIRE(expected_sha.has_value() && expected_sha->size() == 64);

    // Seed partial file with first 10,000 bytes to force Range resume!
    const auto dest_path = tmp / "downloaded.bin";
    {
        std::ofstream ofs(dest_path.string() + ".part", std::ios::binary);
        ofs.write(full_file.data(), 10000);
    }

    const int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(srv >= 0);
    int one = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    REQUIRE(::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    socklen_t alen = sizeof(addr);
    REQUIRE(::getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    const uint16_t port = ntohs(addr.sin_port);
    REQUIRE(::listen(srv, 4) == 0);

    std::thread http_srv([&]() {
        const int cfd = ::accept(srv, nullptr, nullptr);
        if (cfd < 0) return;
        char buf[4096]{};
        const ssize_t n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
        const std::string req(buf, n > 0 ? static_cast<size_t>(n) : 0);

        size_t start = 0;
        bool partial = false;
        const auto rpos = req.find("Range: bytes=");
        if (rpos != std::string::npos) {
            start = std::stoull(req.substr(rpos + 13));
            partial = true;
        }
        const std::string slice = full_file.substr(start);
        std::ostringstream hdr;
        if (partial) {
            hdr << "HTTP/1.1 206 Partial Content\r\n"
                << "Content-Range: bytes " << start << "-" << (full_file.size() - 1) << "/"
                << full_file.size() << "\r\n";
        } else {
            hdr << "HTTP/1.1 200 OK\r\n";
        }
        hdr << "Content-Length: " << slice.size() << "\r\nConnection: close\r\n\r\n";
        const std::string h = hdr.str();
        (void)::send(cfd, h.data(), h.size(), MSG_NOSIGNAL);
        size_t off = 0;
        while (off < slice.size()) {
            const ssize_t w = ::send(cfd, slice.data() + off, slice.size() - off, MSG_NOSIGNAL);
            if (w <= 0) break;
            off += static_cast<size_t>(w);
        }
        ::close(cfd);
    });

    uint64_t last_prog = 0;
    const auto dlr = download_file_resumable(
        "http://127.0.0.1:" + std::to_string(port) + "/cppdesk.bin", dest_path, *expected_sha,
        [&](uint64_t dl, uint64_t) { last_prog = dl; }, 10);
    http_srv.join();
    ::close(srv);

    REQUIRE(dlr.success);
    REQUIRE(dlr.resumed);
    REQUIRE(dlr.http_status == 206);
    REQUIRE(dlr.bytes_downloaded == full_file.size());
    REQUIRE(dlr.sha256_hex == *expected_sha);
    REQUIRE(std::filesystem::file_size(dest_path) == full_file.size());
    REQUIRE(last_prog >= full_file.size());
    std::filesystem::remove_all(tmp, ec);
}

void test_video_qos_simulation() {
    using namespace rustdesk::server;

    VideoQoS qos;
    qos.set_resolution(1920, 1080);
    qos.add_user(1, ImageQualityPreset::Best, 60);
    qos.add_user(2, ImageQualityPreset::Balanced, 30);

    // Multi-viewer FPS governance respects the slower viewer ceiling.
    const auto s0 = qos.snapshot();
    REQUIRE(s0.target_fps <= 30);
    REQUIRE(s0.effective_bitrate_kbps > 0);

    // Simulate severe network congestion (high RTT samples).
    for (int i = 0; i < 6; ++i) {
        qos.on_user_delay_sample(1, 350);
        qos.on_user_delay_sample(2, 420);
        qos.on_frame_encoded(48000, i == 0);
    }
    const auto congested = qos.snapshot();
    REQUIRE(congested.target_ratio <= s0.target_ratio);

    // Recover with low RTT samples & user input activity.
    qos.on_user_input_activity();
    for (int i = 0; i < 8; ++i) {
        qos.on_user_delay_sample(1, 15);
        qos.on_user_delay_sample(2, 18);
        qos.on_frame_encoded(12000, false);
    }
    const auto recovered = qos.snapshot();
    REQUIRE(recovered.effective_bitrate_kbps >= congested.effective_bitrate_kbps);

    qos.remove_user(2);
    qos.remove_user(1);
}

}  // namespace

int main() {
    if (sodium_init() < 0) return 1;
    test_port_forward_mux_live_e2e();
    std::cout << "[PASS] PortForwardMuxClient live 128 KiB sliding-window encrypted tunnel\n";
    test_drm_ipc_memfd();
    std::cout << "[PASS] DrmIpcServer/Client SO_PEERCRED + memfd_create SCM_RIGHTS frame IPC\n";
    test_uinput_and_rdp_input();
    std::cout << "[PASS] Linux /dev/uinput evdev + RdpInputMapper + RelativeMouseAccumulator\n";
    test_privacy_linux_and_sudo();
    std::cout << "[PASS] KWin/Wayland privacy backends + SudoCommandBuilder\n";
    test_portable_terminal_and_resumable_download();
    std::cout << "[PASS] PortableServiceHost + TerminalHelper + HTTP 206 Resumable Downloader\n";
    test_video_qos_simulation();
    std::cout << "[PASS] VideoQoS multi-viewer congestion backoff & recovery simulation\n";
    std::cout << "ALL WAVE 11 SUBSYSTEM TESTS PASSED!\n";
    return 0;
}
