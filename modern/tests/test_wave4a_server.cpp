// SPDX-License-Identifier: AGPL-3.0-only
// test_wave4a_server.cpp — integration tests for Wave 4A server/platform
// subsystems: VideoQoS adaptive bitrate/FPS, real POSIX openpty() TerminalService,
// LoginFailureChecker, VirtualDisplayManager, and platform::linux (XXH3 cursor ID,
// XFixes live cursor capture under xvfb-run, PAM password check, WheelAccumulator).
#include <rustdesk/platform.hpp>
#include <rustdesk/server/login_failure_check.hpp>
#include <rustdesk/server/terminal_service.hpp>
#include <rustdesk/server/video_qos.hpp>
#include <rustdesk/virtual_display_manager.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <mutex>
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

void test_video_qos() {
    using namespace rustdesk::server;

    VideoQoS qos;
    qos.set_resolution(1920, 1080);
    qos.add_user(1, ImageQualityPreset::Best, 60);
    qos.add_user(2, ImageQualityPreset::Balanced, 30);

    auto snap = qos.snapshot();
    REQUIRE(snap.any_active && snap.subscriber_count == 2);
    REQUIRE(snap.effective_fps == 60);
    REQUIRE(snap.effective_ratio == 1.0f);  // Bounded by lower-quality subscriber

    // Simulate severe congestion (400ms RTT) -> bitrate & FPS scale down.
    const uint32_t before_kbps = qos.user_state(1)->bitrate_kbps;
    for (int i = 0; i < 6; ++i) {
        qos.on_user_delay_sample(1, 400);
        qos.update_adaptation();
    }
    const auto congested = qos.user_state(1);
    REQUIRE(congested.has_value());
    REQUIRE(congested->bitrate_kbps < before_kbps);
    REQUIRE(congested->dynamic_fps < 60);

    // Recovery under low latency (25ms RTT)
    for (int i = 0; i < 20; ++i) {
        qos.on_user_delay_sample(1, 25);
        qos.update_adaptation();
    }
    REQUIRE(qos.user_state(1)->bitrate_kbps > congested->bitrate_kbps);

    qos.set_user_paused(1, true);
    qos.set_user_paused(2, true);
    REQUIRE(!qos.snapshot().any_active);
    qos.remove_user(1);
    qos.remove_user(2);
    REQUIRE(qos.snapshot().subscriber_count == 0);
}

void test_real_posix_pty_terminal() {
    using namespace rustdesk::server;

    TerminalService term;
    std::mutex out_mu;
    std::string collected;
    std::atomic<bool> exited{false};

    auto on_out = [&](int32_t tid, const std::vector<uint8_t>& data, bool is_exit, int32_t code) {
        (void)tid;
        (void)code;
        if (!data.empty()) {
            std::lock_guard<std::mutex> lk(out_mu);
            collected.append(reinterpret_cast<const char*>(data.data()), data.size());
        }
        if (is_exit) exited.store(true, std::memory_order_release);
    };

    std::string err;
    REQUIRE(term.open_session(1, 24, 80, "/bin/sh", "svc-1", /*persistent=*/true, on_out, err));
    const auto info = term.session_info(1);
    REQUIRE(info.has_value() && info->running && info->child_pid > 0);

    // Resize via real ioctl(TIOCSWINSZ)
    REQUIRE(term.resize(1, 40, 120));
    REQUIRE(term.session_info(1)->rows == 40 && term.session_info(1)->cols == 120);

    // Execute real shell command over PTY and wait for marker in output!
    REQUIRE(term.write_input(1, "echo CPPDESK_PTY_MARKER_42\n"));
    bool saw_marker = false;
    for (int i = 0; i < 80; ++i) {
        {
            std::lock_guard<std::mutex> lk(out_mu);
            if (collected.find("CPPDESK_PTY_MARKER_42") != std::string::npos) {
                saw_marker = true;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    REQUIRE(saw_marker);

    // Persistent disconnect keeps session alive; reattach replays scrollback!
    term.on_connection_closed();
    REQUIRE(term.list_sessions().size() == 1);
    std::vector<uint8_t> replay;
    REQUIRE(term.attach_session(1, on_out, replay));
    const std::string replay_str(replay.begin(), replay.end());
    REQUIRE(replay_str.find("CPPDESK_PTY_MARKER_42") != std::string::npos);

    // Clean close via protobuf TerminalAction
    hbb::TerminalAction close_act;
    close_act.mutable_close()->set_terminal_id(1);
    const auto close_resp = term.handle_action(close_act, nullptr);
    REQUIRE(close_resp.has_value() && close_resp->has_closed());
    REQUIRE(term.list_sessions().empty());
}

void test_login_failure_checker() {
    using namespace rustdesk::server;

    LoginCheckPolicy pol;
    pol.max_short_failures = 3;
    pol.max_long_failures = 6;
    pol.short_ban_secs = 60;
    pol.long_ban_secs = 3600;
    LoginFailureChecker chk(pol);

    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(chk.check("10.0.0.1", t0).allowed);
    REQUIRE(chk.record_failure("10.0.0.1", t0).allowed);
    REQUIRE(chk.record_failure("10.0.0.1", t0).allowed);
    const auto v3 = chk.record_failure("10.0.0.1", t0);
    REQUIRE(!v3.allowed && v3.retry_after_secs == 60);
    REQUIRE(!chk.check("10.0.0.1", t0 + std::chrono::seconds(30)).allowed);
    REQUIRE(chk.check("10.0.0.1", t0 + std::chrono::seconds(61)).allowed);

    // 6th failure triggers long ban.
    const auto t1 = t0 + std::chrono::seconds(62);
    chk.record_failure("10.0.0.1", t1);
    chk.record_failure("10.0.0.1", t1);
    const auto v6 = chk.record_failure("10.0.0.1", t1);
    REQUIRE(!v6.allowed && v6.retry_after_secs == 3600);

    // Success clears history.
    chk.record_success("10.0.0.1");
    REQUIRE(chk.check("10.0.0.1", t1).allowed);
}

void test_virtual_display_manager() {
    auto x11 = std::make_shared<virtual_display::X11RandRBackend>(":99");
    rustdesk::VirtualDisplayManager mgr(x11);
    REQUIRE(mgr.is_supported());

    std::string err;
    const auto d0 = mgr.plug_in(10, 1920, 1080, 60, err);
    const auto d1 = mgr.plug_in(10, 1280, 720, 60, err);
    REQUIRE(d0.has_value() && d1.has_value() && *d0 != *d1);
    REQUIRE(mgr.active_displays().size() == 2);

    REQUIRE(mgr.change_resolution(*d0, 2560, 1440, 120, err));
    REQUIRE(mgr.active_displays()[0].width == 2560 && mgr.active_displays()[0].refresh_rate == 120);

    REQUIRE(mgr.plug_out_for_connection(10) == 2);
    REQUIRE(mgr.active_displays().empty());
}

void test_platform_linux() {
    using namespace rustdesk::platform;

    const auto info = query_display_server_info();
    REQUIRE(!info.active_user.empty());
    REQUIRE(!info.hostname.empty());
    REQUIRE(get_platform_name() == "Linux");

    // XXH3 cursor content ID determinism & sensitivity.
    const std::vector<uint8_t> rgba1(16 * 16 * 4, 0xAA);
    auto rgba2 = rgba1;
    rgba2[0] = 0xBB;
    const uint64_t h1 = cursor_content_id(rgba1.data(), rgba1.size(), 16, 16, 0, 0);
    const uint64_t h1b = cursor_content_id(rgba1.data(), rgba1.size(), 16, 16, 0, 0);
    const uint64_t h2 = cursor_content_id(rgba2.data(), rgba2.size(), 16, 16, 0, 0);
    REQUIRE(h1 != 0 && h1 == h1b && h1 != h2);

    // Live X11/XFixes cursor position & cursor image under xvfb-run.
    if (std::getenv("DISPLAY") != nullptr) {
        const auto pos = get_cursor_pos();
        REQUIRE(pos.has_value());
        (void)get_cursor_data();
    }

    // PAM verification rejects obviously invalid user/password safely without crashing.
    std::string pam_err;
    REQUIRE(!verify_os_password("nonexistent_cppdesk_user_xyz", "wrong_pass", &pam_err));

    // WheelAccumulator fractional scrolling.
    WheelAccumulator wa;
    REQUIRE((wa.accumulate(0.4, -0.6) == std::pair<int32_t, int32_t>{0, 0}));
    REQUIRE((wa.accumulate(0.7, -0.6) == std::pair<int32_t, int32_t>{1, -1}));
}

}  // namespace

int main() {
    test_video_qos();
    test_real_posix_pty_terminal();
    test_login_failure_checker();
    test_virtual_display_manager();
    test_platform_linux();

    if (g_failures != 0) {
        std::cerr << g_failures << " Wave 4A failure(s)\n";
        return 1;
    }
    std::cout << "test_wave4a_server: VideoQoS, live POSIX openpty TerminalService, "
                 "LoginFailureChecker, VirtualDisplayManager & Linux platform passed.\n";
    return 0;
}
