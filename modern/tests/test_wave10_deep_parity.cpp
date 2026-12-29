// SPDX-License-Identifier: AGPL-3.0-only
// test_wave10_deep_parity.cpp — Comprehensive verification of Wave 10 deep
// RustDesk v1.5.5 C++20 modules:
//   1. StaticRefreshController (all codecs, HW backends, quality tiers, VPX rate-control)
//   2. KeyboardShortcuts (54 action IDs, Apple/Linux modifiers, defense-in-depth, JSON, LocalConfig)
//   3. Unix IPC Peer Credential Auth (real kernel AF_UNIX socketpair SO_PEERCRED + /proc/pid/exe)
//   4. HbbsSyncEngine (real loopback HTTP server: sysinfo upload, SHA-256 skip, strategy apply,
//      protected-key rejection, forced disconnect signal, modified_at watermark)

#include <hbb_common/config.hpp>
#include <rustdesk/hbbs_sync.hpp>
#include <rustdesk/ipc_auth.hpp>
#include <rustdesk/keyboard_shortcuts.hpp>
#include <rustdesk/server/static_refresh.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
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

void test_static_refresh() {
    using namespace rustdesk::server;

    REQUIRE(classify_hardware_backend("h264_nvenc") == HardwareBackend::Nvenc);
    REQUIRE(classify_hardware_backend("hevc_qsv") == HardwareBackend::Qsv);
    REQUIRE(classify_hardware_backend("h264_amf") == HardwareBackend::Amf);
    REQUIRE(classify_hardware_backend("h264_vaapi") == HardwareBackend::Vaapi);
    REQUIRE(classify_hardware_backend("hevc_videotoolbox") == HardwareBackend::VideoToolbox);
    REQUIRE(classify_hardware_backend("h264_mediacodec") == HardwareBackend::MediaCodec);
    REQUIRE(classify_hardware_backend("libx264") == HardwareBackend::Other);

    // Exact upstream measured repeat-frame budgets.
    REQUIRE(max_repeat_frames(scrap::CodecFormat::VP8, 0.1f, HardwareBackend::Other) == 20);
    REQUIRE(max_repeat_frames(scrap::CodecFormat::VP8, 1.0f, HardwareBackend::Other) == 30);
    REQUIRE(max_repeat_frames(scrap::CodecFormat::VP9, 0.1f, HardwareBackend::Other) == 40);
    REQUIRE(max_repeat_frames(scrap::CodecFormat::VP9, 0.66f, HardwareBackend::Other) == 20);
    REQUIRE(max_repeat_frames(scrap::CodecFormat::H264, 0.1f, HardwareBackend::Nvenc) == 80);
    REQUIRE(max_repeat_frames(scrap::CodecFormat::H265, 1.0f, HardwareBackend::Amf) == 120);
    REQUIRE(max_repeat_frames(scrap::CodecFormat::AV1, 1.0f, HardwareBackend::Other) == 0);

    // Deterministic VP9 static refinement lifecycle (including VPX rate-control no-output).
    auto t0 = std::chrono::steady_clock::now();
    StaticRefreshController vp9(StaticRefreshSource::Monitor, scrap::CodecFormat::VP9);
    vp9.on_new_frame();
    // Before encoded, never repeats.
    REQUIRE(!vp9.evaluate(std::chrono::milliseconds(33), kBrBalanced, t0 + std::chrono::milliseconds(200)).should_encode);
    // VP9 rate-control no-output still marks source ready.
    vp9.on_frame_encoded(/*sent=*/false, /*vpx_no_output=*/true, t0);
    REQUIRE(vp9.is_source_ready());
    // Too soon (< 100ms initial repeat interval).
    REQUIRE(!vp9.evaluate(std::chrono::milliseconds(33), kBrBalanced, t0 + std::chrono::milliseconds(50)).should_encode);
    // After 100ms -> should repeat!
    const auto d1 = vp9.evaluate(std::chrono::milliseconds(33), kBrBalanced, t0 + std::chrono::milliseconds(110));
    REQUIRE(d1.should_encode && d1.repeat_index == 0 && d1.repeat_limit == 20);
    vp9.record_repeat_output(t0 + std::chrono::milliseconds(110));
    REQUIRE(vp9.repeat_output_count() == 1);

    // Non-VPX H264 stops after 3 consecutive failures.
    StaticRefreshController h264(StaticRefreshSource::Monitor, scrap::CodecFormat::H264, HardwareBackend::Nvenc);
    h264.on_new_frame();
    h264.on_frame_encoded(true, false, t0);
    for (int i = 0; i < 3; ++i) {
        h264.record_repeat_no_output(/*is_error=*/true, t0 + std::chrono::milliseconds(200 * (i + 1)));
    }
    REQUIRE(!h264.evaluate(std::chrono::milliseconds(33), kBrBalanced, t0 + std::chrono::seconds(2)).should_encode);

    // Camera source never runs monitor static refresh.
    StaticRefreshController cam(StaticRefreshSource::Camera, scrap::CodecFormat::VP9);
    cam.on_new_frame();
    cam.on_frame_encoded(true, false, t0);
    REQUIRE(!cam.evaluate(std::chrono::milliseconds(33), kBrBalanced, t0 + std::chrono::seconds(2)).should_encode);
}

void test_keyboard_shortcuts() {
    using namespace rustdesk::keyboard::shortcuts;

    REQUIRE(all_action_ids().size() == 55);
    REQUIRE(is_valid_action_id(action_id::SEND_CTRL_ALT_DEL));
    REQUIRE(is_valid_action_id(action_id::TOGGLE_VOICE_CALL));
    REQUIRE(!is_valid_action_id("nonexistent_action"));

    Bindings b;
    b.enabled = true;
    b.pass_through = false;
    b.bindings = default_bindings();
    REQUIRE(b.bindings.size() == 9);

    // Linux Primary=Ctrl vs Apple Primary=Command.
    const auto linux_mods = normalize_modifiers(/*alt=*/true, /*ctrl=*/true, /*shift=*/true, /*cmd=*/false, false);
    const auto mac_mods = normalize_modifiers(/*alt=*/true, /*ctrl=*/false, /*shift=*/true, /*cmd=*/true, true);
    REQUIRE(mods_equal(linux_mods, mac_mods));

    const auto act = match_normalized("p", linux_mods, b);
    REQUIRE(act.has_value() && *act == action_id::SCREENSHOT);

    // Pass-through suspends all bindings.
    b.pass_through = true;
    REQUIRE(!match_normalized("p", linux_mods, b).has_value());
    b.pass_through = false;

    // Defense-in-depth: empty-modifier binding never fires.
    b.bindings.push_back(Binding{action_id::REFRESH, {}, "r"});
    REQUIRE(!match_normalized("r", {}, b).has_value());

    // Conflict detection.
    const auto conf = find_conflict(b, action_id::REFRESH, linux_mods, "p");
    REQUIRE(conf.has_value() && *conf == action_id::SCREENSHOT);
    REQUIRE(!find_conflict(b, action_id::SCREENSHOT, linux_mods, "p").has_value());

    // Keysym mapping.
    REQUIRE(keysym_to_key_name('P').value_or("") == "p");
    REQUIRE(keysym_to_key_name(0xFFFF).value_or("") == "delete");
    REQUIRE(keysym_to_key_name(0xFF53).value_or("") == "arrow_right");
    REQUIRE(keysym_to_key_name(0xFFBE).value_or("") == "f1");

    // JSON roundtrip & LocalConfig persistence (empty-mods entry is dropped cleanly on parse).
    const std::string js = to_json(b);
    const auto parsed = from_json(js);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->enabled && !parsed->pass_through);
    REQUIRE(parsed->bindings.size() == 9);

    save_to_config(*parsed);
    const auto loaded = load_from_config();
    REQUIRE(loaded == *parsed);
}

void test_ipc_peer_auth() {
    using namespace rustdesk::ipc::auth;

    int fds[2] = {-1, -1};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

    const auto creds = peer_cred_from_fd(fds[0]);
    REQUIRE(creds.has_value());
    REQUIRE(creds->pid == static_cast<int32_t>(::getpid()));
    REQUIRE(creds->uid == static_cast<uint32_t>(::geteuid()));
    REQUIRE(creds->gid == static_cast<uint32_t>(::getegid()));

    const auto pexe = peer_exe_from_pid(creds->pid);
    const auto sexe = current_exe_path();
    REQUIRE(pexe.has_value() && sexe.has_value());
    REQUIRE(std::filesystem::equivalent(*pexe, *sexe));

    // Main + same-executable check passes for our own process.
    const auto v_main = verify_unix_ipc_peer(fds[0], IpcChannelKind::Main, std::nullopt, true);
    REQUIRE(v_main.allowed);

    // Service channel matches active UID.
    const auto v_srv_ok = verify_unix_ipc_peer(fds[0], IpcChannelKind::Service, creds->uid, true);
    REQUIRE(v_srv_ok.allowed);

    // Mismatched non-root active UID is rejected (unless running as root).
    if (creds->uid != 0) {
        const auto v_srv_bad =
            verify_unix_ipc_peer(fds[0], IpcChannelKind::Service, creds->uid + 12345u, false);
        REQUIRE(!v_srv_bad.allowed);

        // PortableService requires root (uid == 0).
        const auto v_port = verify_unix_ipc_peer(fds[0], IpcChannelKind::PortableService);
        REQUIRE(!v_port.allowed);
    }

    ::close(fds[0]);
    ::close(fds[1]);
}

void test_hbbs_sync_live_http() {
    using namespace rustdesk::hbbs_sync;

    // Spin up a real local loopback HTTP/1.1 server for /api/sysinfo and /api/heartbeat.
    const int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(srv >= 0);
    int opt = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    REQUIRE(::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    socklen_t alen = sizeof(addr);
    REQUIRE(::getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    const uint16_t port = ntohs(addr.sin_port);
    REQUIRE(::listen(srv, 8) == 0);

    std::atomic<int> sysinfo_hits{0};
    std::atomic<int> heartbeat_hits{0};
    std::atomic<bool> stop_srv{false};

    std::thread http_thread([&]() {
        while (!stop_srv.load(std::memory_order_acquire)) {
            timeval tv{0, 100000};
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(srv, &rfds);
            if (::select(srv + 1, &rfds, nullptr, nullptr, &tv) <= 0) continue;
            const int cfd = ::accept(srv, nullptr, nullptr);
            if (cfd < 0) continue;

            char buf[8192]{};
            const ssize_t n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
            const std::string req(buf, n > 0 ? static_cast<size_t>(n) : 0);

            std::string body;
            if (req.find("POST /api/sysinfo") != std::string::npos) {
                ++sysinfo_hits;
                body = "SYSINFO_UPDATED";
            } else if (req.find("POST /api/heartbeat") != std::string::npos) {
                const int hit = ++heartbeat_hits;
                if (hit == 1) {
                    body = R"({"modified_at":1700001234,"disconnect":[42,99],"strategy":{"config_options":{"custom-fps":"45","password":"evil-override"}}})";
                } else {
                    body = R"({"sysinfo":true,"modified_at":1700001234})";
                }
            }
            std::ostringstream resp;
            resp << "HTTP/1.1 200 OK\r\n"
                 << "Content-Type: application/json\r\n"
                 << "Content-Length: " << body.size() << "\r\n"
                 << "Connection: close\r\n\r\n"
                 << body;
            const std::string out = resp.str();
            (void)::send(cfd, out.data(), out.size(), 0);
            ::close(cfd);
        }
    });

    // Verify clamping of idle heartbeat interval.
    hbb_common::Config2::set_option("api-idle-heartbeat-interval-seconds", "3");
    REQUIRE(idle_heartbeat_interval().count() == 15);
    hbb_common::Config2::set_option("api-idle-heartbeat-interval-seconds", "9999");
    REQUIRE(idle_heartbeat_interval().count() == 300);
    hbb_common::Config2::set_option("api-idle-heartbeat-interval-seconds", "30");
    REQUIRE(idle_heartbeat_interval().count() == 30);

    HbbsSyncEngine engine("http://127.0.0.1:" + std::to_string(port) + "/api/heartbeat");
    SysinfoPayload sys;
    sys.id = "555666777";
    sys.uuid_b64 = "dGVzdC11dWlk";
    sys.hostname = "ci-box";
    sys.username = "runner";
    sys.os = "Ubuntu Linux";
    sys.cpu = "x86_64";
    sys.memory = "16GB";

    const auto t0 = std::chrono::steady_clock::now();
    hbb_common::Config2::set_option("password", "original-secret");

    // Tick 1: uploads sysinfo + sends heartbeat + applies safe strategy + rejects password override!
    const auto r1 = engine.tick(sys, {42}, t0);
    REQUIRE(r1.sysinfo_uploaded);
    REQUIRE(r1.heartbeat_sent);
    REQUIRE(r1.is_pro);
    REQUIRE(r1.strategy_options_applied == 1);
    REQUIRE(hbb_common::Config2::get_option("custom-fps") == "45");
    REQUIRE(hbb_common::Config2::get_option("password") == "original-secret");
    REQUIRE(r1.disconnect_conn_ids.size() == 2 && r1.disconnect_conn_ids[0] == 42 &&
            r1.disconnect_conn_ids[1] == 99);
    REQUIRE(engine.strategy_timestamp() == 1700001234);

    // Tick 2 (idle, only 5s later): skips both sysinfo and heartbeat!
    const auto r2 = engine.tick(sys, {}, t0 + std::chrono::seconds(5));
    REQUIRE(!r2.sysinfo_uploaded);
    REQUIRE(!r2.heartbeat_sent);

    // Tick 3 (after 35s): heartbeat runs, server replies {"sysinfo":true} -> clears hash.
    const auto r3 = engine.tick(sys, {}, t0 + std::chrono::seconds(35));
    REQUIRE(!r3.sysinfo_uploaded);
    REQUIRE(r3.heartbeat_sent);
    REQUIRE(engine.last_sysinfo_hash().empty());

    // Tick 4: forced sysinfo re-upload triggers!
    const auto r4 = engine.tick(sys, {1}, t0 + std::chrono::seconds(40));
    REQUIRE(r4.sysinfo_uploaded);
    REQUIRE(sysinfo_hits.load() == 2);

    stop_srv.store(true, std::memory_order_release);
    http_thread.join();
    ::close(srv);
}

}  // namespace

int main() {
    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave10_deep";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    ::setenv("HOME", tmp.c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (tmp / ".config").c_str(), 1);

    test_static_refresh();
    std::cout << "[PASS] StaticRefreshController (codecs, HW backends, VPX no-output, cutoff)\n";
    test_keyboard_shortcuts();
    std::cout << "[PASS] KeyboardShortcuts (55 actions, modifiers, defense-in-depth, JSON/Config)\n";
    test_ipc_peer_auth();
    std::cout << "[PASS] Unix IPC SO_PEERCRED + /proc/<pid>/exe peer authentication\n";
    test_hbbs_sync_live_http();
    std::cout << "[PASS] HbbsSyncEngine live HTTP sysinfo dedup, strategy sync & disconnect\n";

    std::filesystem::remove_all(tmp, ec);
    std::cout << "ALL WAVE 10 DEEP PARITY TESTS PASSED!\n";
    return 0;
}
