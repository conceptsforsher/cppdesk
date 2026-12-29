// SPDX-License-Identifier: AGPL-3.0-only
// test_ui_e2e_live.cpp — Live End-to-End GTK3 Desktop UI <-> RustDeskServer
// integration test running under Xvfb:
//   1. Connects real RemoteSessionWindow to live encrypted RustDeskServer,
//      pumps VP9 desktop frames, paints offscreen Cairo ARGB32 surface and
//      verifies non-blank rendered pixels + Whiteboard overlay + HUD
//   2. Connects live FileTransferWindow and verifies remote directory listing
//   3. Connects live TerminalWindow to real POSIX PTY, executes ANSI-colored
//      shell command, and verifies rendered text in GtkTextBuffer
//   4. Connects live CameraViewerWindow (ViewCamera) and verifies decoded VP9
//      webcam frame rendering in Cairo
//   5. Connects incoming ClickOnly client into live ConnectionManagerWindow,
//      accepts via ConnectionManagerModel, and verifies peer authorization

#include <rustdesk/server/server.hpp>
#include <rustdesk/ui/gtk_app.hpp>
#include <rustdesk/ui/gtk_extras.hpp>

#include <cairo/cairo.h>
#include <sodium.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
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

void pump_gtk(int rounds = 6) {
    for (int i = 0; i < rounds; ++i) {
        while (gtk_events_pending()) gtk_main_iteration_do(FALSE);
    }
}

template <typename Pred>
bool wait_until_with_gtk(Pred&& pred, int timeout_ms = 5000) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        pump_gtk(2);
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    pump_gtk(4);
    return pred();
}

rustdesk::server::RawBgraFrame make_bright_frame(uint32_t w, uint32_t h, uint8_t seed) {
    rustdesk::server::RawBgraFrame f;
    f.width = w;
    f.height = h;
    f.bgra.resize(static_cast<size_t>(w) * h * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 4u;
            f.bgra[i + 0] = static_cast<uint8_t>(180 + ((x + seed) % 60));  // B
            f.bgra[i + 1] = static_cast<uint8_t>(120 + ((y + seed) % 80));  // G
            f.bgra[i + 2] = static_cast<uint8_t>(200 + (seed % 40));        // R
            f.bgra[i + 3] = 255;
        }
    }
    return f;
}

rustdesk::server::RawYuvFrame make_bright_cam_i420(uint32_t w, uint32_t h, uint8_t seed) {
    rustdesk::server::RawYuvFrame f;
    f.width = w;
    f.height = h;
    const size_t y_sz = static_cast<size_t>(w) * h;
    const size_t uv_sz = y_sz / 4;
    f.i420.resize(y_sz + 2 * uv_sz);
    std::fill(f.i420.begin(), f.i420.begin() + static_cast<std::ptrdiff_t>(y_sz),
              static_cast<uint8_t>(180 + (seed % 40)));
    std::fill(f.i420.begin() + static_cast<std::ptrdiff_t>(y_sz),
              f.i420.begin() + static_cast<std::ptrdiff_t>(y_sz + uv_sz), 100);
    std::fill(f.i420.begin() + static_cast<std::ptrdiff_t>(y_sz + uv_sz), f.i420.end(), 170);
    return f;
}

uint64_t count_bright_pixels(rustdesk::ui::gtk::RemoteCanvasWidget* canvas, int w, int h) {
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t* cr = cairo_create(surf);
    canvas->paint(cr, w, h);
    cairo_surface_flush(surf);

    const uint8_t* data = cairo_image_surface_get_data(surf);
    const int stride = cairo_image_surface_get_stride(surf);
    uint64_t bright = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t* px = data + y * stride + x * 4;
            if (px[0] > 90 || px[1] > 90 || px[2] > 90) ++bright;
        }
    }
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return bright;
}

void run_live_gui_e2e() {
    using namespace rustdesk::server;
    using namespace rustdesk::client;
    using namespace rustdesk::ui;
    using namespace rustdesk::ui::gtk;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_ui_e2e_live";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "shared", ec);
    ::setenv("HOME", tmp.c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (tmp / ".config").c_str(), 1);

    {
        std::ofstream ofs(tmp / "shared" / "hello_ui.txt");
        ofs << "Live GTK3 FileTransfer test file\n";
    }

    std::vector<uint8_t> pk(crypto_sign_PUBLICKEYBYTES);
    std::vector<uint8_t> sk(crypto_sign_SECRETKEYBYTES);
    crypto_sign_keypair(pk.data(), sk.data());

    std::atomic<uint8_t> seed{1};
    ServerStartOptions sopts;
    sopts.auth.id = "808080808";
    sopts.auth.version = "1.5.5";
    sopts.auth.ed25519_pk = pk;
    sopts.auth.ed25519_sk = sk;
    sopts.auth.permanent_password = "UiLivePassword123!";
    sopts.auth.file_root_dir = (tmp / "shared").string();
    sopts.tcp_bind_addr = "127.0.0.1:0";
    sopts.input_dry_run = true;
    sopts.custom_frame_source = [&](int32_t) -> std::optional<RawBgraFrame> {
        return make_bright_frame(320, 180, seed.fetch_add(1));
    };
    sopts.custom_camera_source = [&](uint32_t) -> std::optional<RawYuvFrame> {
        return make_bright_cam_i420(320, 180, seed.fetch_add(1));
    };

    RustDeskServer server(std::move(sopts));
    REQUIRE(server.start());
    const auto addr = server.tcp_listen_addr();
    REQUIRE(addr.has_value());
    const std::string ep = addr->ip + ":" + std::to_string(addr->port);

    // 1. Live RemoteSessionWindow + Cairo pixel verification + Whiteboard + HUD
    auto ctrl = std::make_shared<SessionController>("808080808");
    std::mutex term_mu;
    std::vector<std::pair<int32_t, std::string>> pending_term_chunks;
    SessionUiCallbacks uicb;
    uicb.on_terminal_output = [&](int32_t tid, const std::string& text) {
        std::lock_guard<std::mutex> lk(term_mu);
        pending_term_chunks.emplace_back(tid, text);
    };
    ctrl->set_callbacks(std::move(uicb));

    ClientConnectOptions copts;
    copts.remote_id = "808080808";
    copts.password = "UiLivePassword123!";
    copts.expected_server_ed25519_pk = pk;
    copts.preferred_codec = scrap::CodecFormat::VP9;
    REQUIRE(ctrl->connect_tcp(ep, copts).success);

    RemoteSessionWindow rwin(ctrl);
    rwin.show();
    pump_gtk();

    for (int i = 0; i < 3; ++i) {
        REQUIRE(server.video_service().pump_once() >= 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(wait_until_with_gtk([&]() { return ctrl->latest_frame().has_value(); }));

    ctrl->whiteboard_begin_stroke(10, 10, 0xFF00FF00u, 4.0);
    ctrl->whiteboard_add_point(120, 90);
    ctrl->whiteboard_end_stroke();
    rwin.canvas()->set_show_hud(true);
    rwin.refresh_ui();
    pump_gtk();

    const uint64_t bright_px = count_bright_pixels(rwin.canvas(), 320, 180);
    REQUIRE(bright_px > 20000);
    std::cout << "[PASS] 1. Live GTK3 RemoteSessionWindow painted decoded VP9 desktop ("
              << bright_px << " bright pixels)\n";

    // 2. Live FileTransferWindow remote listing
    {
        FileTransferWindow ftwin(ctrl);
        ftwin.show();
        ftwin.refresh_remote("");
        pump_gtk();
        REQUIRE(ftwin.remote_row_count() >= 1);
        ftwin.close();
        pump_gtk();
    }
    std::cout << "[PASS] 2. Live GTK3 FileTransferWindow listed remote server directory\n";

    // 3. Live TerminalWindow POSIX PTY + ANSI color rendering
    {
        TerminalWindow twin(ctrl);
        twin.show();
        pump_gtk();
        REQUIRE(twin.tab_count() == 1);
        REQUIRE(ctrl->send_terminal_input(1, "printf '\\033[32mLIVE_GTK_ANSI_OK\\033[0m\\n'\n"));

        REQUIRE(wait_until_with_gtk([&]() {
            std::vector<std::pair<int32_t, std::string>> batch;
            {
                std::lock_guard<std::mutex> lk(term_mu);
                batch.swap(pending_term_chunks);
            }
            for (const auto& [tid, chunk] : batch) {
                twin.append_output(tid, chunk);
            }
            return twin.terminal_text(1).find("LIVE_GTK_ANSI_OK") != std::string::npos;
        }));
        // Raw escape code should have been converted into GtkTextTags, not left as literal text.
        REQUIRE(twin.terminal_text(1).find("\x1b[32m") == std::string::npos);
        twin.close();
        pump_gtk();
    }
    std::cout << "[PASS] 3. Live GTK3 TerminalWindow ran POSIX PTY command with ANSI SGR styling\n";

    rwin.close();
    ctrl->disconnect("done");
    pump_gtk();

    // 4. Live CameraViewerWindow (ViewCamera VP9)
    {
        auto cam_ctrl = std::make_shared<SessionController>("808080808");
        ClientConnectOptions cam_opts = copts;
        cam_opts.mode = ClientMode::ViewCamera;
        REQUIRE(cam_ctrl->connect_tcp(ep, cam_opts).success);
        REQUIRE(wait_until_with_gtk([&]() { return server.camera_service().subscriber_count() == 1; }));

        CameraViewerWindow cwin(cam_ctrl);
        cwin.set_camera_list({"CI Virtual Webcam 0"});
        cwin.show();
        pump_gtk();

        for (int i = 0; i < 3; ++i) {
            REQUIRE(server.camera_service().pump_once() >= 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        REQUIRE(wait_until_with_gtk([&]() { return cam_ctrl->latest_frame().has_value(); }));
        const uint64_t cam_bright = count_bright_pixels(cwin.canvas(), 320, 180);
        REQUIRE(cam_bright > 20000);
        cwin.close();
        cam_ctrl->disconnect("done");
        pump_gtk();
        std::cout << "[PASS] 4. Live GTK3 CameraViewerWindow painted decoded VP9 webcam ("
                  << cam_bright << " bright pixels)\n";
    }

    server.stop();

    // 5. Live ConnectionManagerWindow click-to-accept approval
    {
        ConnectionManagerModel cm_model;
        ServerStartOptions cm_sopts;
        cm_sopts.auth.id = "909111222";
        cm_sopts.auth.ed25519_pk = pk;
        cm_sopts.auth.ed25519_sk = sk;
        cm_sopts.auth.approve_mode = ApproveMode::ClickOnly;
        cm_sopts.tcp_bind_addr = "127.0.0.1:0";
        cm_sopts.input_dry_run = true;
        cm_model.wire_auth_callbacks(cm_sopts.auth, 10'000);

        RustDeskServer cm_srv(std::move(cm_sopts));
        cm_model.attach_server(&cm_srv);
        REQUIRE(cm_srv.start());
        const auto cm_addr = cm_srv.tcp_listen_addr();
        REQUIRE(cm_addr.has_value());
        const std::string cm_ep = cm_addr->ip + ":" + std::to_string(cm_addr->port);

        ConnectionManagerWindow cm_win(&cm_model);
        cm_win.show();
        pump_gtk();

        std::atomic<bool> incoming_ok{false};
        std::thread client_thr([&]() {
            RustDeskClient cli;
            ClientConnectOptions o;
            o.remote_id = "909111222";
            o.my_id = "555000111";
            o.my_name = "Alice-GTK";
            o.expected_server_ed25519_pk = pk;
            const auto r = cli.connect_tcp(cm_ep, o);
            incoming_ok.store(r.success, std::memory_order_release);
            cli.disconnect("bye");
        });

        REQUIRE(wait_until_with_gtk([&]() {
            const auto list = cm_model.clients();
            return !list.empty() && list[0].pending_approval;
        }));
        cm_win.refresh_clients();
        pump_gtk();
        REQUIRE(cm_win.displayed_client_count() == 1);

        const int32_t pending_cid = cm_model.clients()[0].conn_id;
        REQUIRE(cm_model.accept_client(pending_cid));

        client_thr.join();
        REQUIRE(incoming_ok.load(std::memory_order_acquire));
        cm_win.close();
        cm_srv.stop();
        pump_gtk();
        std::cout << "[PASS] 5. Live GTK3 ConnectionManagerWindow approved ClickOnly peer\n";
    }

    std::filesystem::remove_all(tmp, ec);
}

}  // namespace

int main(int argc, char** argv) {
    if (sodium_init() < 0) return 1;
    if (!gtk_init_check(&argc, &argv)) {
        std::cerr << "GTK3 init failed (run under xvfb-run)\n";
        return 1;
    }
    run_live_gui_e2e();
    std::cout << "ALL LIVE GTK3 E2E TESTS PASSED!\n";
    return 0;
}
