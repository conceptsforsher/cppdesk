// test_ui.cpp — tests for the UI controller, ConnectionManager (_cm IPC + FS),
// RemoteHandler + Remote::io_loop (VP9, cursor, chat, files), and GTK3+Cairo windows (step 22).
#include <rustdesk/client.hpp>
#include <rustdesk/common.hpp>
#include <rustdesk/gtk_ui.hpp>
#include <rustdesk/ipc.hpp>
#include <rustdesk/ui.hpp>
#include <rustdesk/ui_cm.hpp>
#include <rustdesk/ui_remote.hpp>

#include <hbb_common/compress.hpp>
#include <hbb_common/config.hpp>
#include <hbb_common/tcp.hpp>
#include <scrap/scrap.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <gdk/gdkkeysyms.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

struct TempHome {
    fs::path dir;
    std::string old_home;
    std::string old_xdg;
    bool had_home = false;
    bool had_xdg = false;

    TempHome() {
        if (const char* h = std::getenv("HOME")) {
            had_home = true;
            old_home = h;
        }
        if (const char* x = std::getenv("XDG_CONFIG_HOME")) {
            had_xdg = true;
            old_xdg = x;
        }
        dir = fs::temp_directory_path() /
              ("cppdesk_test_ui_" + std::to_string(static_cast<long>(::getpid())));
        fs::remove_all(dir);
        fs::create_directories(dir);
        ::setenv("HOME", dir.c_str(), 1);
        ::setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
    }

    ~TempHome() {
        if (had_home) {
            ::setenv("HOME", old_home.c_str(), 1);
        } else {
            ::unsetenv("HOME");
        }
        if (had_xdg) {
            ::setenv("XDG_CONFIG_HOME", old_xdg.c_str(), 1);
        } else {
            ::unsetenv("XDG_CONFIG_HOME");
        }
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// --- 1. UI controller test (src/ui/ui.cpp) ------------------------------------

void test_ui_controller() {
    auto childs = std::make_shared<rustdesk::ui::ChildsState>();
    rustdesk::ui::UI ui(childs, false);

    REQUIRE(ui.get_version() == "1.1.2");
    REQUIRE(ui.get_app_name() == "RustDesk");
#if defined(__linux__)
    REQUIRE(ui.get_software_ext() == "deb");
#endif
    REQUIRE(ui.get_icon().find("data:image/png;base64,") == 0);

    ui.save_size(12, 34, 820, 560);
    const auto sz = ui.get_size();
    REQUIRE(sz[0] == 12 && sz[1] == 34 && sz[2] == 820 && sz[3] == 560);

    ui.set_remote_id("987654321");
    REQUIRE(ui.get_remote_id() == "987654321");

    REQUIRE(ui.test_if_valid_server("127.0.0.1").empty());
    REQUIRE(!ui.test_if_valid_server("invalid host with spaces").empty());

    {
        std::lock_guard<std::mutex> lock(rustdesk::update_url_lock());
        rustdesk::software_update_url() = "https://rustdesk.com/rustdesk-1.2.3";
    }
    REQUIRE(ui.get_software_update_url() == "https://rustdesk.com/rustdesk-1.2.3");
    REQUIRE(ui.get_new_version() == "1.2.3");
    REQUIRE(ui.get_software_store_path().find("rustdesk-1.2.3.deb") != std::string::npos);
    {
        std::lock_guard<std::mutex> lock(rustdesk::update_url_lock());
        rustdesk::software_update_url().clear();
    }

    // Verify the session list refresh flag.
    REQUIRE(!ui.recent_sessions_updated());
    {
        std::lock_guard<std::mutex> lock(childs->mutex);
        childs->updated = true;
    }
    REQUIRE(ui.recent_sessions_updated());
    REQUIRE(!ui.recent_sessions_updated());

    // Verify reading and removing recent sessions.
    hbb_common::PeerConfig pcfg;
    pcfg.info.username = "alice";
    pcfg.info.hostname = "laptop";
    pcfg.info.platform = "Linux";
    hbb_common::peer_store(pcfg, "123123123");

    bool found = false;
    for (const auto& [id, user, host, plat] : ui.get_recent_sessions()) {
        if (id == "123123123") {
            REQUIRE(user == "alice");
            REQUIRE(host == "laptop");
            REQUIRE(plat == "Linux");
            found = true;
        }
    }
    REQUIRE(found);

    ui.remove_peer("123123123");
    for (const auto& [id, user, host, plat] : ui.get_recent_sessions()) {
        (void)user;
        (void)host;
        (void)plat;
        REQUIRE(id != "123123123");
    }
}

// --- 2. ConnectionManager test (_cm IPC + chat + permissions + FS) ------------

class MockCmView : public rustdesk::ui::CmView {
public:
    std::mutex mu;
    std::condition_variable cv;
    int added = 0;
    int removed = 0;
    int32_t last_id = 0;
    std::string last_peer_id;
    std::string last_name;
    bool last_kb = false;
    bool last_audio = false;
    std::string last_msg;
    int64_t last_click = 0;

    void add_connection(int32_t id, bool /*is_file_transfer*/, const std::string& /*port_forward*/,
                        const std::string& peer_id, const std::string& name, bool /*authorized*/,
                        bool keyboard, bool /*clipboard*/, bool audio) override {
        {
            std::lock_guard<std::mutex> l(mu);
            ++added;
            last_id = id;
            last_peer_id = peer_id;
            last_name = name;
            last_kb = keyboard;
            last_audio = audio;
        }
        cv.notify_all();
    }

    void remove_connection(int32_t id) override {
        {
            std::lock_guard<std::mutex> l(mu);
            ++removed;
            last_id = id;
        }
        cv.notify_all();
    }

    void new_message(int32_t /*id*/, const std::string& text) override {
        {
            std::lock_guard<std::mutex> l(mu);
            last_msg = text;
        }
        cv.notify_all();
    }

    void reset_click_callback(int64_t ms) override {
        {
            std::lock_guard<std::mutex> l(mu);
            last_click = ms;
        }
        cv.notify_all();
    }
};

void test_cm_ipc_end_to_end(const fs::path& workdir) {
    auto view = std::make_shared<MockCmView>();
    auto cm = rustdesk::ui::ConnectionManager::create(view);
    const std::string postfix = "_cm_test_" + std::to_string(static_cast<long>(::getpid()));
    cm->start_background(postfix, false);

    // Connect to the _cm IPC listener.
    std::optional<rustdesk::ipc::Connection> conn;
    for (int i = 0; i < 40; ++i) {
        try {
            conn.emplace(rustdesk::ipc::connect(500, postfix));
            break;
        } catch (const std::exception&) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    REQUIRE(conn.has_value());

    // 1. Client login (Login) -> add_connection.
    rustdesk::ipc::Data::Login login{};
    login.id = 42;
    login.is_file_transfer = false;
    login.peer_id = "111222333";
    login.name = "alice";
    login.authorized = false;
    login.keyboard = true;
    login.clipboard = true;
    login.audio = false;
    conn->send(login);

    {
        std::unique_lock<std::mutex> l(view->mu);
        REQUIRE(view->cv.wait_for(l, std::chrono::seconds(3), [&] { return view->added == 1; }));
        REQUIRE(view->last_id == 42);
        REQUIRE(view->last_peer_id == "111222333");
        REQUIRE(view->last_name == "alice");
        REQUIRE(view->last_kb == true);
        REQUIRE(view->last_audio == false);
    }

    // 2. Incoming chat and ClickTime from the server -> CmView.
    conn->send(rustdesk::ipc::Data::ChatMessage{"hi from server"});
    conn->send(rustdesk::ipc::Data::ClickTime{1234567});
    {
        std::unique_lock<std::mutex> l(view->mu);
        REQUIRE(view->cv.wait_for(l, std::chrono::seconds(3),
                                  [&] { return view->last_msg == "hi from server" &&
                                               view->last_click == 1234567; }));
    }

    // 3. Outgoing commands from ConnectionManager to the server.
    cm->authorize(42);
    cm->switch_permission(42, "audio", true);
    cm->send_msg(42, "hello from cm");

    auto d1 = conn->next_timeout(2000);
    REQUIRE(d1 && d1->is<rustdesk::ipc::Data::Authorize>());
    auto d2 = conn->next_timeout(2000);
    REQUIRE(d2 && d2->is<rustdesk::ipc::Data::SwitchPermission>());
    REQUIRE(d2->get_if<rustdesk::ipc::Data::SwitchPermission>()->name == "audio");
    REQUIRE(d2->get_if<rustdesk::ipc::Data::SwitchPermission>()->enabled == true);
    auto d3 = conn->next_timeout(2000);
    REQUIRE(d3 && d3->is<rustdesk::ipc::Data::ChatMessage>());
    REQUIRE(d3->get_if<rustdesk::ipc::Data::ChatMessage>()->text == "hello from cm");

    // 4. File operations via IPC::FS (CreateDir, NewWrite/WriteBlock/WriteDone, ReadDir, Remove).
    const fs::path sub = workdir / "cm_fs_sub";
    auto recv_proto = [&]() -> hbb::Message {
        auto d = conn->next_timeout(2000);
        REQUIRE(d && d->is<rustdesk::ipc::Data::RawMessage>());
        const auto& raw = d->get_if<rustdesk::ipc::Data::RawMessage>()->value;
        hbb::Message m;
        REQUIRE(m.ParseFromArray(raw.data(), static_cast<int>(raw.size())));
        return m;
    };

    conn->send(rustdesk::ipc::Data::FS{rustdesk::ipc::FS::CreateDir{sub.string(), 10}});
    {
        auto m = recv_proto();
        REQUIRE(m.union_case() == hbb::Message::kFileResponse);
        REQUIRE(m.file_response().union_case() == hbb::FileResponse::kDone);
        REQUIRE(m.file_response().done().id() == 10);
        REQUIRE(fs::is_directory(sub));
    }

    const std::string payload = "hello from cm ipc write job!";
    conn->send(rustdesk::ipc::Data::FS{
        rustdesk::ipc::FS::NewWrite{sub.string(), 11, {{"note.txt", 1700000000ULL}}}});
    conn->send(rustdesk::ipc::Data::FS{rustdesk::ipc::FS::WriteBlock{
        11, 0, std::vector<uint8_t>(payload.begin(), payload.end()), false}});
    conn->send(rustdesk::ipc::Data::FS{rustdesk::ipc::FS::WriteDone{11, 0}});
    {
        auto m = recv_proto();
        REQUIRE(m.file_response().union_case() == hbb::FileResponse::kDone);
        REQUIRE(m.file_response().done().id() == 11);
        std::ifstream f(sub / "note.txt", std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        REQUIRE(got == payload);
    }

    conn->send(rustdesk::ipc::Data::FS{rustdesk::ipc::FS::ReadDir{sub.string(), false}});
    {
        auto m = recv_proto();
        REQUIRE(m.file_response().union_case() == hbb::FileResponse::kDir);
        bool saw_note = false;
        for (const auto& e : m.file_response().dir().entries()) {
            if (e.name() == "note.txt") saw_note = true;
        }
        REQUIRE(saw_note);
    }

    conn->send(rustdesk::ipc::Data::FS{
        rustdesk::ipc::FS::RemoveFile{(sub / "note.txt").string(), 12, 0}});
    {
        auto m = recv_proto();
        REQUIRE(m.file_response().union_case() == hbb::FileResponse::kDone);
        REQUIRE(!fs::exists(sub / "note.txt"));
    }

    conn->send(rustdesk::ipc::Data::FS{rustdesk::ipc::FS::RemoveDir{sub.string(), 13, false}});
    {
        auto m = recv_proto();
        REQUIRE(m.file_response().union_case() == hbb::FileResponse::kDone);
        REQUIRE(!fs::exists(sub));
    }

    // 5. Connection close -> Close and remove_connection.
    cm->close(42);
    auto d_close = conn->next_timeout(2000);
    REQUIRE(d_close && d_close->is<rustdesk::ipc::Data::Close>());

    conn.reset();
    {
        std::unique_lock<std::mutex> l(view->mu);
        REQUIRE(view->cv.wait_for(l, std::chrono::seconds(3), [&] { return view->removed == 1; }));
    }
    cm->stop();
}

// --- 3. End-to-end test of RemoteHandler + Remote::io_loop --------------------

class MockRemoteView : public rustdesk::ui::RemoteView {
public:
    std::mutex mu;
    std::condition_variable cv;
    bool got_conn_type = false;
    bool direct = false;
    bool asked_password = false;
    bool got_pi = false;
    std::string username;
    int32_t disp_w = 0;
    int32_t disp_h = 0;
    int frames = 0;
    size_t frame_w = 0;
    size_t frame_h = 0;
    uint64_t cursor_id = 0;
    size_t cursor_rgba_len = 0;
    int32_t cursor_x = -1;
    int32_t cursor_y = -1;
    std::string chat_msg;
    bool kb_perm_seen = false;
    bool kb_perm_val = true;
    int32_t switched_disp = -1;

    void set_connection_type(bool /*secured*/, bool d) override {
        {
            std::lock_guard<std::mutex> l(mu);
            got_conn_type = true;
            direct = d;
        }
        cv.notify_all();
    }
    void msgbox(const std::string& msgtype, const std::string& /*title*/,
                const std::string& /*text*/) override {
        if (msgtype == "input-password") {
            {
                std::lock_guard<std::mutex> l(mu);
                asked_password = true;
            }
            cv.notify_all();
        }
    }
    void close_success() override {}
    void adapt_size() override {}
    void update_pi(const hbb::PeerInfo& /*pi*/, const std::string& u) override {
        {
            std::lock_guard<std::mutex> l(mu);
            got_pi = true;
            username = u;
        }
        cv.notify_all();
    }
    void set_display(int32_t /*x*/, int32_t /*y*/, int32_t w, int32_t h) override {
        {
            std::lock_guard<std::mutex> l(mu);
            disp_w = w;
            disp_h = h;
        }
        cv.notify_all();
    }
    void switch_display(int32_t d) override {
        {
            std::lock_guard<std::mutex> l(mu);
            switched_disp = d;
        }
        cv.notify_all();
    }
    void render_frame(const uint8_t* /*bgra*/, size_t w, size_t h) override {
        {
            std::lock_guard<std::mutex> l(mu);
            ++frames;
            frame_w = w;
            frame_h = h;
        }
        cv.notify_all();
    }
    void set_cursor_data(const rustdesk::ui::CursorImage& c) override {
        {
            std::lock_guard<std::mutex> l(mu);
            cursor_id = c.id;
            cursor_rgba_len = c.rgba.size();
        }
        cv.notify_all();
    }
    void set_cursor_id(uint64_t id) override {
        {
            std::lock_guard<std::mutex> l(mu);
            cursor_id = id;
        }
        cv.notify_all();
    }
    void set_cursor_position(int32_t x, int32_t y) override {
        {
            std::lock_guard<std::mutex> l(mu);
            cursor_x = x;
            cursor_y = y;
        }
        cv.notify_all();
    }
    void new_message(const std::string& text) override {
        {
            std::lock_guard<std::mutex> l(mu);
            chat_msg = text;
        }
        cv.notify_all();
    }
    void set_permission(const std::string& name, bool enabled) override {
        if (name == "keyboard") {
            {
                std::lock_guard<std::mutex> l(mu);
                kb_perm_seen = true;
                kb_perm_val = enabled;
            }
            cv.notify_all();
        }
    }
    void update_folder_files(int32_t, const std::string&, const std::vector<hbb::FileEntry>&,
                             uint64_t, bool) override {}
    void job_progress(int32_t, int32_t, double, uint64_t) override {}
    void job_done(int32_t, int32_t) override {}
    void job_error(int32_t, const std::string&, int32_t) override {}
    void confirm_delete_files(int32_t, int32_t, const std::string&) override {}
};

void test_remote_io_loop_end_to_end(const fs::path& workdir) {
    auto view = std::make_shared<MockRemoteView>();
    auto handler = rustdesk::ui::RemoteHandler::create("--connect", "555666777", {}, view);

    // Test the basic helper methods of RemoteHandler.
    REQUIRE(!handler->is_file_transfer());
    REQUIRE(!handler->is_port_forward());
    REQUIRE(handler->get_char("VK_A", 0) == "a");
    handler->save_size(10, 20, 1280, 720);
    const auto rsz = handler->get_size();
    REQUIRE(rsz[2] == 1280 && rsz[3] == 720);

    // Set up a loopback TCP connection.
    auto bind_addr = hbb_common::parse_socket_addr("127.0.0.1:0");
    REQUIRE(bind_addr.has_value());
    auto listener = hbb_common::TcpListener::bind(*bind_addr, true);
    REQUIRE(listener.has_value());
    auto listen_addr = listener->local_addr();
    REQUIRE(listen_addr.has_value());

    // Local file for the send_files test (read_jobs -> handle_read_jobs).
    const fs::path upload_file = workdir / "upload_sample.txt";
    {
        std::ofstream f(upload_file, std::ios::binary);
        f << "cppdesk-upload-payload-12345";
    }

    std::atomic<bool> server_ok{false};
    std::thread server_th([&]() {
        auto srv = listener->accept(3000);
        if (!srv) return;

        // 1. Send Hash and wait for an empty LoginRequest first (click-to-accept),
        //    then LoginRequest with the hashed password after handler->login().
        {
            hbb::Message m;
            m.mutable_hash()->set_salt("s1");
            m.mutable_hash()->set_challenge("c1");
            srv->send(m);
        }
        bool got_authed_login = false;
        for (int attempt = 0; attempt < 2; ++attempt) {
            auto raw_login = srv->next_timeout(3000);
            if (!raw_login) return;
            hbb::Message login_msg;
            if (!login_msg.ParseFromArray(raw_login->data(), static_cast<int>(raw_login->size()))) {
                return;
            }
            if (login_msg.union_case() != hbb::Message::kLoginRequest) return;
            if (!login_msg.login_request().password().empty()) {
                got_authed_login = true;
                break;
            }
        }
        if (!got_authed_login) return;

        // 2. Send PeerInfo with a 64x64 display.
        {
            hbb::Message m;
            auto* pi = m.mutable_login_response()->mutable_peer_info();
            pi->set_username("bob");
            pi->set_hostname("workstation");
            pi->set_platform("Linux");
            pi->set_current_display(0);
            auto* d = pi->add_displays();
            d->set_x(0);
            d->set_y(0);
            d->set_width(64);
            d->set_height(64);
            srv->send(m);
        }

        // 3. Send a real 64x64 VP9 frame.
        {
            constexpr size_t kW = 64, kH = 64;
            std::vector<uint8_t> bgra(kW * kH * 4);
            for (size_t i = 0; i < kW * kH; ++i) {
                bgra[i * 4 + 0] = 0x20;
                bgra[i * 4 + 1] = 0x90;
                bgra[i * 4 + 2] = 0xE0;
                bgra[i * 4 + 3] = 0xFF;
            }
            std::vector<uint8_t> i420;
            scrap::bgra_to_i420(kW, kH, bgra, i420);
            scrap::Config cfg{};
            cfg.width = kW;
            cfg.height = kH;
            cfg.bitrate = 256;
            cfg.codec = scrap::VideoCodecId::VP9;
            cfg.rc_min_quantizer = 2;
            cfg.rc_max_quantizer = 50;
            cfg.speed = 6;
            scrap::Encoder enc(cfg, 1);
            auto pkts = enc.encode(0, i420, scrap::kStrideAlign);
            auto flushed = enc.flush();
            pkts.insert(pkts.end(), std::make_move_iterator(flushed.begin()),
                        std::make_move_iterator(flushed.end()));
            hbb::Message m;
            auto* vp9s = m.mutable_video_frame()->mutable_vp9s();
            for (const auto& p : pkts) {
                auto* f = vp9s->add_frames();
                f->set_data(p.data.data(), p.data.size());
                f->set_key(p.key);
                f->set_pts(p.pts);
            }
            srv->send(m);
        }

        // 4. Cursor + position + chat + permissions + display switch + TestDelay.
        {
            hbb::Message m;
            auto* cd = m.mutable_cursor_data();
            cd->set_id(77);
            cd->set_hotx(1);
            cd->set_hoty(2);
            cd->set_width(8);
            cd->set_height(8);
            std::vector<uint8_t> rgba(8 * 8 * 4, 0xCC);
            auto comp = hbb_common::compress(rgba, 3);
            cd->set_colors(comp.data(), comp.size());
            srv->send(m);
        }
        {
            hbb::Message m;
            m.mutable_cursor_position()->set_x(12);
            m.mutable_cursor_position()->set_y(34);
            srv->send(m);
        }
        {
            hbb::Message m;
            m.mutable_misc()->mutable_chat_message()->set_text("ping from host");
            srv->send(m);
        }
        {
            hbb::Message m;
            auto* p = m.mutable_misc()->mutable_permission_info();
            p->set_permission(hbb::Keyboard);
            p->set_enabled(false);
            srv->send(m);
        }
        {
            hbb::Message m;
            auto* sd = m.mutable_misc()->mutable_switch_display();
            sd->set_display(0);
            sd->set_x(0);
            sd->set_y(0);
            sd->set_width(64);
            sd->set_height(64);
            srv->send(m);
        }
        {
            hbb::Message m;
            m.mutable_test_delay()->set_time(999);
            srv->send(m);
        }

        // 5. Collect client messages: TestDelay, Chat, Mouse, Key, ReadDir, Receive, Block.
        bool got_delay = false, got_chat = false, got_mouse = false, got_key = false;
        bool got_readdir = false, got_recv = false, got_block = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline &&
               !(got_delay && got_chat && got_mouse && got_key && got_readdir && got_recv &&
                 got_block)) {
            auto frame = srv->next_timeout(500);
            if (!frame) continue;
            hbb::Message m;
            if (!m.ParseFromArray(frame->data(), static_cast<int>(frame->size()))) continue;
            if (m.union_case() == hbb::Message::kTestDelay && m.test_delay().time() == 999) {
                got_delay = true;
            } else if (m.union_case() == hbb::Message::kMisc &&
                       m.misc().union_case() == hbb::Misc::kChatMessage &&
                       m.misc().chat_message().text() == "pong from client") {
                got_chat = true;
            } else if (m.union_case() == hbb::Message::kMouseEvent &&
                       m.mouse_event().x() == 10 && m.mouse_event().y() == 20) {
                got_mouse = true;
            } else if (m.union_case() == hbb::Message::kKeyEvent &&
                       m.key_event().union_case() == hbb::KeyEvent::kChr &&
                       m.key_event().chr() == 'a') {
                got_key = true;
            } else if (m.union_case() == hbb::Message::kFileAction) {
                const auto& fa = m.file_action();
                if (fa.union_case() == hbb::FileAction::kReadDir) got_readdir = true;
                if (fa.union_case() == hbb::FileAction::kReceive) got_recv = true;
            } else if (m.union_case() == hbb::Message::kFileResponse &&
                       m.file_response().union_case() == hbb::FileResponse::kBlock) {
                got_block = true;
            }
        }
        server_ok.store(got_delay && got_chat && got_mouse && got_key && got_readdir &&
                        got_recv && got_block);
    });

    auto client_stream = hbb_common::TcpFramedStream::connect(*listen_addr, *bind_addr, 3000);
    REQUIRE(client_stream.has_value());

    std::thread client_th([&]() {
        handler->run_with_stream(std::move(*client_stream), true, false);
    });

    // Wait for the password prompt and log in.
    {
        std::unique_lock<std::mutex> l(view->mu);
        REQUIRE(view->cv.wait_for(l, std::chrono::seconds(3),
                                  [&] { return view->asked_password; }));
    }
    handler->login("secret123", false);

    // Wait for PeerInfo, VP9 frame, cursor, chat, permissions, and display switch.
    {
        std::unique_lock<std::mutex> l(view->mu);
        REQUIRE(view->cv.wait_for(l, std::chrono::seconds(5), [&] {
            return view->got_pi && view->frames >= 1 && view->cursor_id == 77 &&
                   view->cursor_x == 12 && view->chat_msg == "ping from host" &&
                   view->kb_perm_seen && view->switched_disp == 0;
        }));
        REQUIRE(view->got_conn_type && view->direct);
        REQUIRE(view->username == "bob");
        REQUIRE(view->disp_w == 64 && view->disp_h == 64);
        REQUIRE(view->frame_w == 64 && view->frame_h == 64);
        REQUIRE(view->cursor_rgba_len == 8 * 8 * 4);
        REQUIRE(view->cursor_y == 34);
        REQUIRE(view->kb_perm_val == false);
    }

    // Send client actions and file upload.
    handler->send_chat("pong from client");
    handler->send_mouse(0, 10, 20, false, false, false, false);
    handler->key_down_or_up(1, "VK_A", 'a', false, false, false, false, false);
    handler->read_remote_dir("/tmp", false);
    handler->send_files(7, upload_file.string(), "/remote/dst", false, false);

    server_th.join();
    handler->disconnect();
    client_th.join();
    REQUIRE(server_ok.load());
}

// --- 4. GDK -> KEY_MAP key mapping test ---------------------------------------

void test_gdk_keyval_mapping() {
#if defined(__linux__)
    using rustdesk::ui::gtk_frontend::gdk_keyval_to_vk;
    const auto& km = rustdesk::key_map();
    REQUIRE(gdk_keyval_to_vk(GDK_KEY_a) == "VK_A");
    REQUIRE(gdk_keyval_to_vk(GDK_KEY_Z) == "VK_Z");
    REQUIRE(gdk_keyval_to_vk(GDK_KEY_5) == "VK_5");
    REQUIRE(gdk_keyval_to_vk(GDK_KEY_Return) == "VK_RETURN");
    REQUIRE(gdk_keyval_to_vk(GDK_KEY_F12) == "VK_F12");
    REQUIRE(gdk_keyval_to_vk(GDK_KEY_Left) == "VK_LEFT");
    REQUIRE(gdk_keyval_to_vk(GDK_KEY_Shift_L) == "VK_SHIFT");
    for (uint32_t kv : {uint32_t(GDK_KEY_a), uint32_t(GDK_KEY_Return), uint32_t(GDK_KEY_F12),
                        uint32_t(GDK_KEY_Left), uint32_t(GDK_KEY_Escape), uint32_t(GDK_KEY_space)}) {
        const std::string vk = gdk_keyval_to_vk(kv);
        REQUIRE(!vk.empty());
        REQUIRE(km.find(vk) != km.end());
    }
#endif
}

// --- 5. Live smoke test of GTK3 + Cairo windows under Xvfb --------------------

void test_xvfb_gtk_windows() {
#if defined(__linux__)
    const char* disp = ":93";
    pid_t xvfb_pid = ::fork();
    if (xvfb_pid == 0) {
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
        int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, 0);
            ::dup2(devnull, 1);
            ::dup2(devnull, 2);
            if (devnull > 2) ::close(devnull);
        }
        ::execlp("Xvfb", "Xvfb", disp, "-screen", "0", "800x600x24", "-nolisten", "tcp",
                 static_cast<char*>(nullptr));
        ::_exit(127);
    }
    REQUIRE(xvfb_pid > 0);

    struct XvfbGuard {
        pid_t pid;
        ~XvfbGuard() {
            if (pid > 0) {
                ::kill(pid, SIGTERM);
                int status = 0;
                ::waitpid(pid, &status, 0);
            }
        }
    } guard{xvfb_pid};

    ::setenv("DISPLAY", disp, 1);

    bool ok = false;
    for (int i = 0; i < 60; ++i) {
        int status = 0;
        if (::waitpid(xvfb_pid, &status, WNOHANG) == xvfb_pid) {
            guard.pid = -1;
            std::cout << "Xvfb not installed; skipping live GTK3 window smoke test\n";
            return;
        }
        if (rustdesk::ui::gtk_frontend::smoke_test_gtk_windows()) {
            ok = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    REQUIRE(ok);
#endif
}

}  // namespace

int main() {
    try {
        TempHome home;
        test_ui_controller();
        test_cm_ipc_end_to_end(home.dir);
        test_remote_io_loop_end_to_end(home.dir);
        test_gdk_keyval_mapping();
        test_xvfb_gtk_windows();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_ui exception: %s\n", e.what());
        return 1;
    }
    std::cout << "test_ui: all checks passed\n";
    return 0;
}
