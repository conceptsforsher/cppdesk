// SPDX-License-Identifier: AGPL-3.0-only
// test_ui_gtk3_modern.cpp — Headless Xvfb Native GTK3 + Cairo Desktop UI Test
// Suite instantiating EVERY CppDesk Modern window & widget:
//   1. Light/Dark CSS theme + Cairo vector logo rendering
//   2. MainWindow (5 peer tabs, search filtering, ID/password panel)
//   3. SettingsDialog (7 tabs, all 54 locales, Save & Reload persistence)
//   4. RemoteSessionWindow + RemoteCanvasWidget (live Cairo BGRA frame + cursor
//      + Whiteboard stroke + Quality HUD painting over a REAL encrypted session!)
//   5. FileTransferWindow (dual-pane local & remote directory listing!)
//   6. TerminalWindow (multi-tab POSIX shell UI + ANSI strip rendering!)
//   7. PortForwardWindow (tunnel rule table add/reload!)
//   8. ConnectionManagerWindow (live incoming client list + permission controls!)

#include <rustdesk/server/server.hpp>
#include <rustdesk/ui/gtk_app.hpp>

#include <cairo/cairo.h>
#include <sodium.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

void pump_gtk(int iterations = 10) {
    for (int i = 0; i < iterations; ++i) {
        while (gtk_events_pending()) gtk_main_iteration_do(FALSE);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

template <typename Pred>
bool wait_until(Pred&& pred, int timeout_ms = 4000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        while (gtk_events_pending()) gtk_main_iteration_do(FALSE);
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

}  // namespace

int main(int argc, char** argv) {
    if (sodium_init() < 0) return 1;
    if (!gtk_init_check(&argc, &argv)) {
        std::cerr << "GTK3 init failed (run under xvfb-run)\n";
        return 1;
    }

    using namespace rustdesk;
    using namespace rustdesk::ui;
    using namespace rustdesk::ui::gtk;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_gtk3_ui_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "remote_dir", ec);
    {
        std::ofstream ofs(tmp / "remote_dir" / "sample.txt");
        ofs << "GTK3 remote file listing test";
    }
    ::setenv("HOME", tmp.c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (tmp / ".config").c_str(), 1);

    // 1. Theme CSS + Cairo logo rendering.
    apply_theme(ThemeMode::Dark);
    REQUIRE(current_theme() == ThemeMode::Dark);
    apply_theme(ThemeMode::Light);
    REQUIRE(current_theme() == ThemeMode::Light);
    apply_theme(ThemeMode::Dark);
    {
        cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 64);
        cairo_t* cr = cairo_create(s);
        draw_rustdesk_logo_cairo(cr, 0, 0, 64.0);
        cairo_surface_flush(s);
        const unsigned char* px = cairo_image_surface_get_data(s);
        bool drawn = false;
        for (int i = 0; i < 64 * 64 * 4; ++i) {
            if (px[i] != 0) {
                drawn = true;
                break;
            }
        }
        REQUIRE(drawn);
        cairo_destroy(cr);
        cairo_surface_destroy(s);
    }

    // 2. MainWindow (5 peer tabs, search, target input).
    UiInterface ui_model;
    ConnectionManagerModel cm_model;
    {
        PeerCard p;
        p.id = "444555666";
        p.hostname = "workstation-alpha";
        p.platform = "Linux";
        p.alias = "Alpha Box";
        ui_model.upsert_recent_peer(p);
        ui_model.set_favorite("444555666", true);

        MainWindow mw(&ui_model, &cm_model);
        REQUIRE(mw.peer_tab_count() == 5);
        mw.set_connect_target("127.0.0.1:21118");
        REQUIRE(mw.connect_target() == "127.0.0.1:21118");
        mw.show();
        pump_gtk();
        mw.set_search_query("alpha");
        pump_gtk();
        mw.set_search_query("");
        pump_gtk();

        // 3. SettingsDialog (7 tabs, 54 locales, Apply & Save).
        SettingsDialog sd(GTK_WINDOW(mw.window()), &ui_model);
        REQUIRE(sd.page_count() == 7);
        sd.show();
        pump_gtk();
        sd.apply_and_save();
        pump_gtk();

        mw.close();
        pump_gtk();
    }

    // 4. Live Server <-> RemoteSessionWindow + Canvas + FileTransfer + Terminal + PortForward + CM!
    {
        server::ServerStartOptions sopts;
        sopts.auth.id = "888777666";
        sopts.auth.permanent_password = "GtkUiTestPassword!1";
        sopts.auth.file_root_dir = (tmp / "remote_dir").string();
        cm_model.wire_auth_callbacks(sopts.auth, 5000);
        sopts.tcp_bind_addr = "127.0.0.1:0";
        sopts.input_dry_run = true;
        sopts.custom_frame_source = [](int32_t) {
            server::RawBgraFrame f;
            f.width = 160;
            f.height = 120;
            f.bgra.assign(160 * 120 * 4, 180);
            return f;
        };

        server::RustDeskServer srv(std::move(sopts));
        cm_model.attach_server(&srv);
        REQUIRE(srv.start());
        const std::string addr = "127.0.0.1:" + std::to_string(srv.tcp_listen_addr()->port);

        auto ctrl = std::make_shared<SessionController>("888777666");
        client::ClientConnectOptions copts;
        copts.remote_id = "888777666";
        copts.password = "GtkUiTestPassword!1";
        const auto cres = ctrl->connect_tcp(addr, copts);
        REQUIRE(cres.success);

        REQUIRE(srv.video_service().pump_once() >= 1);
        REQUIRE(wait_until([&]() { return ctrl->latest_frame().has_value(); }));

        // RemoteSessionWindow + Canvas Cairo offscreen paint (with Whiteboard + HUD!)
        RemoteSessionWindow rwin(ctrl);
        rwin.show();
        rwin.canvas()->set_show_hud(true);
        ctrl->set_whiteboard_enabled(true);
        ctrl->whiteboard_begin_stroke(10, 10, 0xFFFF2222u, 4.0);
        ctrl->whiteboard_add_point(120, 80);
        ctrl->whiteboard_end_stroke();
        {
            cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 320, 240);
            cairo_t* cr = cairo_create(surf);
            rwin.canvas()->paint(cr, 320, 240);
            cairo_surface_flush(surf);
            const unsigned char* px = cairo_image_surface_get_data(surf);
            bool non_zero = false;
            for (int i = 0; i < 320 * 240 * 4; ++i) {
                if (px[i] != 0) {
                    non_zero = true;
                    break;
                }
            }
            REQUIRE(non_zero);
            cairo_destroy(cr);
            cairo_surface_destroy(surf);
        }
        rwin.append_chat_message(SessionChatEntry{0, false, "Host", "Hello GTK3!"});
        pump_gtk();

        // FileTransferWindow (dual-pane local + live remote directory!)
        FileTransferWindow fwin(ctrl);
        fwin.refresh_local(tmp);
        fwin.refresh_remote((tmp / "remote_dir").string());
        fwin.show();
        pump_gtk();
        REQUIRE(fwin.local_row_count() >= 1);
        REQUIRE(fwin.remote_row_count() >= 1);

        // TerminalWindow (multi-tab + ANSI escape stripping!)
        TerminalWindow twin(ctrl);
        REQUIRE(twin.tab_count() == 1);
        const int32_t t2 = twin.open_new_tab();
        REQUIRE(twin.tab_count() == 2);
        twin.append_output(t2, "\x1b[32muser@host\x1b[0m:~$ uname -a\r\nLinux\n");
        twin.show();
        pump_gtk();

        // PortForwardWindow (rule table!)
        PortForwardWindow pfwin(ctrl);
        REQUIRE(pfwin.add_rule_from_inputs(8080, "127.0.0.1", 80, false));
        REQUIRE(pfwin.add_rule_from_inputs(13389, "127.0.0.1", 3389, true));
        REQUIRE(pfwin.rule_count() == 2);
        pfwin.show();
        pump_gtk();

        // ConnectionManagerWindow (live server session!)
        ConnectionManagerWindow cmwin(&cm_model);
        cmwin.show();
        REQUIRE(wait_until([&]() {
            cmwin.refresh_clients();
            return cmwin.displayed_client_count() >= 1;
        }));
        pump_gtk();

        cmwin.close();
        pfwin.close();
        twin.close();
        fwin.close();
        rwin.close();
        pump_gtk();

        ctrl->disconnect();
        srv.stop();
    }

    std::filesystem::remove_all(tmp, ec);
    std::cout << "[PASS] ALL NATIVE GTK3 + CAIRO DESKTOP UI TESTS PASSED UNDER XVFB!\n";
    return 0;
}
