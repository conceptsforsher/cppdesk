// SPDX-License-Identifier: AGPL-3.0-only
// test_wave5b_ui_cli.cpp — Comprehensive tests for UiInterface, SessionController,
// ConnectionManagerModel (including live click-to-accept approval!), and core_main CLI.

#include <rustdesk/core_main.hpp>
#include <rustdesk/server/server.hpp>
#include <rustdesk/ui_cm_interface.hpp>
#include <rustdesk/ui_interface.hpp>
#include <rustdesk/ui_session_interface.hpp>

#include <sodium.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <thread>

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

void test_ui_interface() {
    using namespace rustdesk::ui;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave5b_ui_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    ::setenv("HOME", tmp.c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (tmp / ".config").c_str(), 1);

    UiInterface ui;
    REQUIRE(ui.app_version() == "1.5.5");
    REQUIRE(ui.available_languages().size() == 54);
    REQUIRE(!ui.translate_with_lang("de", "Settings").empty());
    REQUIRE(!ui.translate_with_lang("ru", "Settings").empty());

    const std::string id = ui.get_id();
    REQUIRE(!id.empty());
    REQUIRE(ui.set_id("555444333"));
    REQUIRE(ui.get_id() == "555444333");

    const std::string tp1 = ui.get_temporary_password();
    const std::string tp2 = ui.regenerate_temporary_password(10);
    REQUIRE(tp1.size() >= 6 && tp2.size() == 10 && tp1 != tp2);

    REQUIRE(ui.set_permanent_password("MyUiPass#2026"));
    REQUIRE(ui.has_permanent_password());

    ui.set_approve_mode(rustdesk::server::ApproveMode::ClickOnly);
    REQUIRE(ui.get_approve_mode() == rustdesk::server::ApproveMode::ClickOnly);
    ui.set_approve_mode(rustdesk::server::ApproveMode::Both);

    // 2FA setup flow via UiInterface
    const std::string otp_uri = ui.start_2fa_setup();
    REQUIRE(otp_uri.rfind("otpauth://totp/", 0) == 0);

    // Server config import/export roundtrip
    ServerEndpointConfig sc{"id.example.org", "relay.example.org", "https://api.example.org",
                            "PUBKEY123"};
    ui.set_server_config(sc);
    const std::string enc = ui.export_server_config_encoded();
    REQUIRE(!enc.empty());
    ui.set_server_config({});
    REQUIRE(ui.import_server_config_encoded(enc));
    const auto sc2 = ui.get_server_config();
    REQUIRE(sc2.id_server == "id.example.org" && sc2.relay_server == "relay.example.org" &&
            sc2.api_server == "https://api.example.org" && sc2.key == "PUBKEY123");

    // Recent + Favorites + Filter
    PeerCard p1;
    p1.id = "111000111";
    p1.hostname = "prod-db-01";
    p1.username = "ops";
    p1.platform = "Linux";
    p1.alias = "Primary DB";
    p1.tags = {"prod", "db"};
    ui.upsert_recent_peer(p1);
    ui.set_favorite("111000111", true);
    REQUIRE(ui.is_favorite("111000111"));
    REQUIRE(ui.load_recent_peers().size() == 1);
    REQUIRE(ui.load_favorite_peers().size() == 1);

    const auto filtered = UiInterface::filter_peers({p1}, "primary", {"prod"});
    REQUIRE(filtered.size() == 1);
    REQUIRE(UiInterface::filter_peers({p1}, "primary", {"staging"}).empty());

    const auto snap = ui.snapshot(true, true);
    REQUIRE(snap.my_id == "555444333" && snap.service_running && snap.rendezvous_online);

    std::filesystem::remove_all(tmp, ec);
}

void test_session_controller_and_cm_click_approval() {
    using namespace rustdesk;

    ui::ConnectionManagerModel cm;
    std::atomic<int32_t> pending_cid{0};
    cm.set_callbacks({
        .on_incoming_request = [&](const ui::CmClientRecord& rec) { pending_cid.store(rec.conn_id); },
        .on_client_updated = nullptr,
        .on_chat_received = nullptr,
        .on_client_disconnected = nullptr,
    });

    server::ServerStartOptions sopts;
    sopts.auth.id = "777888999";
    sopts.auth.approve_mode = server::ApproveMode::ClickOnly;
    cm.wire_auth_callbacks(sopts.auth, 5000);
    sopts.tcp_bind_addr = "127.0.0.1:0";
    sopts.input_dry_run = true;
    sopts.custom_frame_source = [](int32_t) {
        server::RawBgraFrame f;
        f.width = 96;
        f.height = 64;
        f.bgra.assign(96 * 64 * 4, 200);
        return f;
    };

    server::RustDeskServer srv(std::move(sopts));
    cm.attach_server(&srv);
    REQUIRE(srv.start());
    const std::string addr = "127.0.0.1:" + std::to_string(srv.tcp_listen_addr()->port);

    // Background CM user clicks "Accept" as soon as incoming request arrives!
    std::thread cm_approver([&]() {
        if (wait_until([&]() { return pending_cid.load() > 0; }, 4000)) {
            (void)cm.accept_client(pending_cid.load());
        }
    });

    ui::SessionController sess("777888999");
    client::ClientConnectOptions copts;
    copts.remote_id = "777888999";
    copts.my_name = "Operator-PC";
    const auto res = sess.connect_tcp(addr, copts);
    cm_approver.join();
    REQUIRE(res.success);

    // Verify whiteboard overlay rendering + undo/clear
    sess.set_whiteboard_enabled(true);
    sess.whiteboard_begin_stroke(10.0, 10.0, 0xFF00FF00u, 4.0);
    sess.whiteboard_add_point(80.0, 50.0);
    sess.whiteboard_end_stroke();
    REQUIRE(sess.whiteboard_strokes().size() == 1);
    const auto wb = sess.render_whiteboard_overlay(96, 64);
    REQUIRE(wb.argb32.size() == 96 * 64 * 4);
    bool has_ink = false;
    for (uint8_t b : wb.argb32) {
        if (b != 0) {
            has_ink = true;
            break;
        }
    }
    REQUIRE(has_ink);
    sess.whiteboard_undo();
    REQUIRE(sess.whiteboard_strokes().empty());
    sess.set_whiteboard_enabled(false);

    // Verify CM chat & permission toggle over live session!
    const int32_t cid = pending_cid.load();
    REQUIRE(cm.send_chat(cid, "Approved by operator"));
    REQUIRE(wait_until([&]() { return !sess.chat_history().empty(); }));
    REQUIRE(sess.chat_history()[0].text == "Approved by operator");
    REQUIRE(cm.set_permission(cid, hbb::PermissionInfo::Keyboard, false));

    // Verify screenshot saving after pumping one frame
    REQUIRE(srv.video_service().pump_once() >= 1);
    REQUIRE(wait_until([&]() { return sess.latest_frame().has_value(); }));
    const auto shot = std::filesystem::temp_directory_path() / "cppdesk_wave5b_shot.png";
    REQUIRE(sess.save_screenshot(shot));
    REQUIRE(std::filesystem::file_size(shot) > 80);
    std::error_code ec;
    std::filesystem::remove(shot, ec);

    sess.disconnect();
    srv.stop();
}

void test_cli_parser_and_commands() {
    using namespace rustdesk;
    {
        const auto a = parse_cli_args({"--version"});
        REQUIRE(a.command == CliCommand::Version);
        REQUIRE(format_version_text().find("1.5.5") != std::string::npos);
        REQUIRE(run_cli_main(a) == 0);
    }
    {
        const auto a = parse_cli_args({"--help"});
        REQUIRE(a.command == CliCommand::Help);
        REQUIRE(format_help_text().find("--mcp-stdio") != std::string::npos);
        REQUIRE(run_cli_main(a) == 0);
    }
    {
        const auto a = parse_cli_args({"--connect", "127.0.0.1:21118", "--password", "abc"});
        REQUIRE(a.command == CliCommand::Connect && a.target == "127.0.0.1:21118" &&
                a.password == "abc");
    }
    {
        const auto a = parse_cli_args({"--option", "allow-websocket", "Y"});
        REQUIRE(a.command == CliCommand::Option && a.option_key == "allow-websocket" &&
                a.has_option_value && a.option_value == "Y");
    }
    {
        const auto unit = generate_systemd_service_unit("/usr/local/bin/cppdesk_modern");
        REQUIRE(unit.find("ExecStart=/usr/local/bin/cppdesk_modern --service") != std::string::npos);
    }
}

}  // namespace

int main() {
    if (sodium_init() < 0) return 1;
    test_ui_interface();
    std::cout << "[PASS] UiInterface (54 locales, ID/password/2FA, server config, peers)\n";
    test_session_controller_and_cm_click_approval();
    std::cout << "[PASS] SessionController + ConnectionManagerModel live click-to-accept + Whiteboard\n";
    test_cli_parser_and_commands();
    std::cout << "[PASS] core_main CLI parser, help/version, systemd unit generator\n";
    std::cout << "ALL WAVE 5B UI-INTERFACE & CLI TESTS PASSED!\n";
    return 0;
}
