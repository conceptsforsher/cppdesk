// remote.cpp — полная реализация src/ui/remote.rs (контроллер удалённой сессии,
// io_loop, буфер обмена, видео/аудио, передача файлов, чат и проброс портов).
#include <rustdesk/ui_remote.hpp>

#include <rustdesk/common.hpp>
#include <rustdesk/platform.hpp>
#include <rustdesk/port_forward.hpp>
#include <rustdesk/whoami.hpp>

#include <enigo/enigo.hpp>
#include <hbb_common/compress.hpp>
#include <hbb_common/config.hpp>
#include <hbb_common/fs.hpp>
#include <hbb_common/icon.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

#if !defined(_WIN32)
#include <poll.h>
#endif

namespace rustdesk::ui {
namespace {

std::mutex& client_enigo_lock() {
    static std::mutex m;
    return m;
}

bool get_enigo_key_state(::enigo::Key key) {
#if defined(__APPLE__)
    if (key == ::enigo::Key{::enigo::KeyKind::NumLock}) {
        return true;
    }
#endif
    std::lock_guard<std::mutex> lock(client_enigo_lock());
    static auto* e = new ::enigo::Enigo();
    return e->get_key_state(key);
}

struct RemoveJob {
    std::vector<hbb::FileEntry> files;
    std::string path;
    std::string sep;
    bool is_remote = false;
    bool no_confirm = false;
    std::chrono::steady_clock::time_point last_update_job_status = std::chrono::steady_clock::now();
};

uint64_t sum_entry_sizes(const std::vector<hbb::FileEntry>& entries) {
    uint64_t total = 0;
    for (const auto& e : entries) {
        total += e.size();
    }
    return total;
}

std::string utf32_to_utf8(uint32_t cp) {
    std::string out;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

}  // namespace

std::shared_ptr<RemoteHandler> RemoteHandler::create(std::string cmd, std::string id,
                                                     std::vector<std::string> args,
                                                     std::shared_ptr<RemoteView> view) {
    return std::shared_ptr<RemoteHandler>(
        new RemoteHandler(std::move(cmd), std::move(id), std::move(args), std::move(view)));
}

RemoteHandler::RemoteHandler(std::string cmd, std::string id, std::vector<std::string> args,
                             std::shared_ptr<RemoteView> view)
    : view_(std::move(view)),
      cmd_(std::move(cmd)),
      id_(std::move(id)),
      args_(std::move(args)),
      lc_(std::make_shared<LoginShared>()) {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    lc_->handler.initialize(id_, is_file_transfer(), is_port_forward());
}

RemoteHandler::~RemoteHandler() { disconnect(); }

void RemoteHandler::set_view(std::shared_ptr<RemoteView> view) {
    std::unique_lock l(mu_);
    view_ = std::move(view);
}

std::shared_ptr<RemoteView> RemoteHandler::view() const {
    std::shared_lock l(mu_);
    return view_;
}

void RemoteHandler::disconnect() {
    {
        std::unique_lock l(mu_);
        if (sender_) {
            sender_->send(DataClose{});
            sender_.reset();
        }
    }
    if (io_thread_.joinable() && io_thread_.get_id() != std::this_thread::get_id()) {
        io_thread_.join();
    }
}

void RemoteHandler::reconnect() {
    disconnect();
    auto self = shared_from_this();
    io_thread_ = std::thread([self]() { self->io_loop_entry(); });
}

void RemoteHandler::send_data(Data data) {
    std::shared_lock l(mu_);
    if (sender_) {
        sender_->send(std::move(data));
    }
}

void RemoteHandler::msgbox(const std::string& msgtype, const std::string& title,
                           const std::string& text) {
    if (auto v = view()) {
        v->msgbox(msgtype, title, text);
    }
}

void RemoteHandler::on_error(const std::string& err) { msgbox("error", "Error", err); }

bool RemoteHandler::handle_login_error(const std::string& err) {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.handle_login_error(err, *this);
}

void RemoteHandler::handle_peer_info(const hbb::PeerInfo& pi) {
    std::string username;
    {
        std::lock_guard<std::mutex> lock(lc_->mutex);
        username = lc_->handler.get_username(pi);
    }
    if (is_file_transfer()) {
        if (pi.username().empty()) {
            on_error("No active console user logged on, please connect and logon first.");
            return;
        }
    } else if (!is_port_forward()) {
        if (pi.displays_size() == 0) {
            {
                std::lock_guard<std::mutex> lock(lc_->mutex);
                lc_->handler.handle_peer_info(username, pi);
            }
            msgbox("error", "Remote Error", "No Display");
            return;
        }
        int cur = pi.current_display();
        if (cur < 0 || cur >= pi.displays_size()) {
            cur = 0;
        }
        const auto& d = pi.displays(cur);
        notify_display(d.x(), d.y(), d.width(), d.height());
    }
    {
        std::lock_guard<std::mutex> lock(lc_->mutex);
        lc_->handler.handle_peer_info(username, pi);
    }
    if (auto v = view()) {
        v->update_pi(pi, username);
        if (is_file_transfer()) {
            v->close_success();
        } else if (!is_port_forward()) {
            v->msgbox("success", "Successful", "Connected, waiting for image...");
        }
    }
#if defined(_WIN32)
    try {
        std::string ext = hbb_common::kAppName;
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        const auto p = std::filesystem::temp_directory_path() / (id_ + "." + ext);
        std::ofstream f(p);
        platform::add_recent_document(p.string());
    } catch (...) {
    }
#endif
}

void RemoteHandler::handle_hash(const hbb::Hash& hash, hbb_common::TcpFramedStream& peer) {
    rustdesk::handle_hash(lc_, hash, *this, peer);
}

void RemoteHandler::handle_login_from_ui(const std::string& password, bool remember,
                                         hbb_common::TcpFramedStream& peer) {
    rustdesk::handle_login_from_ui(lc_, password, remember, peer);
}

void RemoteHandler::handle_test_delay(const hbb::TestDelay& t, hbb_common::TcpFramedStream& peer) {
    rustdesk::handle_test_delay(t, peer);
}

hbb_common::PeerInfoSerde RemoteHandler::get_default_pi() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.config().info;
}

std::string RemoteHandler::get_option(const std::string& k) const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.get_option(k);
}

void RemoteHandler::save_close_state(const std::string& k, const std::string& v) {
    std::unique_lock l(mu_);
    close_state_[k] = v;
}

bool RemoteHandler::is_file_transfer() const { return cmd_ == "--file-transfer"; }

bool RemoteHandler::is_port_forward() const { return cmd_ == "--port-forward" || is_rdp(); }

bool RemoteHandler::is_rdp() const { return cmd_ == "--rdp"; }

void RemoteHandler::login(const std::string& password, bool remember) {
    send_data(DataLogin{password, remember});
}

void RemoteHandler::new_rdp() { send_data(DataNewRdp{}); }

std::string RemoteHandler::peer_platform() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.config().info.platform;
}

void RemoteHandler::send_mouse(int32_t mask, int32_t x, int32_t y, bool alt, bool ctrl, bool shift,
                               bool command) {
    hbb::Message msg_out;
    auto* me = msg_out.mutable_mouse_event();
    me->set_mask(mask);
    me->set_x(x);
    me->set_y(y);
    if (alt) me->add_modifiers(hbb::Alt);
    if (shift) me->add_modifiers(hbb::Shift);
    if (ctrl) me->add_modifiers(hbb::Control);
    if (command) me->add_modifiers(hbb::Meta);
    send_data(DataMessage{std::move(msg_out)});
#if defined(__APPLE__)
    const int32_t buttons = mask >> 3;
    const int32_t evt_type = mask & 0x7;
    if (buttons == 1 && evt_type == 1 && ctrl && peer_platform() != "Mac OS") {
        send_mouse((1 << 3) | 2, x, y, alt, ctrl, shift, command);
    }
#endif
}

std::optional<hbb::KeyEvent> RemoteHandler::get_key_event(int32_t down_or_up,
                                                          const std::string& name,
                                                          int32_t code) const {
    hbb::KeyEvent key_event;
    if (down_or_up == 2) {
        if (code <= 0xFF) {
            return std::nullopt;
        }
        key_event.set_unicode(static_cast<uint32_t>(code));
        return key_event;
    }
    const auto& km = key_map();
    if (const auto it = km.find(name); it != km.end()) {
        if (it->second.kind == Key::Kind::Chr) {
            key_event.set_chr(it->second.code);
            return key_event;
        }
        if (it->second.kind == Key::Kind::ControlKey) {
            key_event.set_control_key(it->second.control);
            return key_event;
        }
    }
#if defined(__APPLE__)
    switch (code) {
        case 0x4C: key_event.set_control_key(hbb::NumpadEnter); return key_event;
        case 0x69: key_event.set_control_key(hbb::Snapshot); return key_event;
        case 0x72: key_event.set_control_key(hbb::Help); return key_event;
        case 0x47:
            key_event.set_control_key(peer_platform() == "Mac OS" ? hbb::Clear : hbb::NumLock);
            return key_event;
        case 0x51: key_event.set_control_key(hbb::Equals); return key_event;
        case 0x2F: key_event.set_chr('.'); return key_event;
        case 0x32: key_event.set_chr('`'); return key_event;
        default: return std::nullopt;
    }
#elif defined(_WIN32)
    switch (code) {
        case 0x2C: key_event.set_control_key(hbb::Snapshot); return key_event;
        case 0x91: key_event.set_control_key(hbb::Scroll); return key_event;
        case 0x90: key_event.set_control_key(hbb::NumLock); return key_event;
        case 0x5C: key_event.set_control_key(hbb::RWin); return key_event;
        case 0x5D: key_event.set_control_key(hbb::Apps); return key_event;
        case 0xBE: key_event.set_chr('.'); return key_event;
        case 0xC0: key_event.set_chr('`'); return key_event;
        default: return std::nullopt;
    }
#else
    if (name == "VK_PERIOD" || code == '.') {
        key_event.set_chr('.');
        return key_event;
    }
    if (name == "VK_GRAVE" || code == '`') {
        key_event.set_chr('`');
        return key_event;
    }
    return std::nullopt;
#endif
}

std::string RemoteHandler::get_char(const std::string& name, int32_t code) const {
    if (const auto ev = get_key_event(1, name, code)) {
        if (ev->union_case() == hbb::KeyEvent::kChr) {
            return utf32_to_utf8(ev->chr());
        }
    }
    return "";
}

void RemoteHandler::key_down_or_up(int32_t down_or_up, const std::string& name, int32_t code,
                                   bool alt, bool ctrl, bool shift, bool command,
                                   bool /*extended*/) {
    auto key_event = get_key_event(down_or_up, name, code);
    if (!key_event) {
        return;
    }
    if (alt && !is_control_key(*key_event, hbb::Alt)) key_event->add_modifiers(hbb::Alt);
    if (shift && !is_control_key(*key_event, hbb::Shift)) key_event->add_modifiers(hbb::Shift);
    if (ctrl && !is_control_key(*key_event, hbb::Control)) key_event->add_modifiers(hbb::Control);
    if (command && !is_control_key(*key_event, hbb::Meta)) key_event->add_modifiers(hbb::Meta);

    if (is_control_key(*key_event, hbb::CapsLock)) {
        return;
    }
    if (get_enigo_key_state(::enigo::Key{::enigo::KeyKind::CapsLock}) &&
        valid_for_capslock(*key_event)) {
        key_event->add_modifiers(hbb::CapsLock);
    }
    if (peer_platform() != "Mac OS") {
        if (is_control_key(*key_event, hbb::NumLock)) {
            return;
        }
        if (get_enigo_key_state(::enigo::Key{::enigo::KeyKind::NumLock}) &&
            valid_for_numlock(*key_event)) {
            key_event->add_modifiers(hbb::NumLock);
        }
    }
    if (down_or_up == 1) {
        key_event->set_down(true);
    } else if (down_or_up == 3) {
        key_event->set_press(true);
    }
    hbb::Message msg_out;
    *msg_out.mutable_key_event() = std::move(*key_event);
    send_data(DataMessage{std::move(msg_out)});
}

void RemoteHandler::ctrl_alt_del() {
    if (peer_platform() == "Windows") {
        key_down_or_up(1, "CTRL_ALT_DEL", 0, false, false, false, false, false);
    } else {
        key_down_or_up(1, "VK_DELETE", 0, true, true, false, false, false);
        key_down_or_up(0, "VK_DELETE", 0, true, true, false, false, false);
    }
}

void RemoteHandler::lock_screen() {
    key_down_or_up(1, "LOCK_SCREEN", 0, false, false, false, false, false);
}

void RemoteHandler::transfer_file() {
    try {
        (void)run_me({"--file-transfer", id_});
    } catch (const std::exception&) {
    }
}

void RemoteHandler::tunnel() {
    try {
        (void)run_me({"--port-forward", id_});
    } catch (const std::exception&) {
    }
}

std::string RemoteHandler::get_icon() const { return hbb_common::kIcon; }

std::string RemoteHandler::get_home_dir() const { return hbb_common::get_home_as_string(); }

std::optional<hbb::FileDirectory> RemoteHandler::read_dir(const std::string& path,
                                                          bool include_hidden) const {
    try {
        hbb::FileDirectory fd = hbb_common::read_dir(hbb_common::make_path(path), include_hidden);
        fd.set_path(path);
        return fd;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

void RemoteHandler::read_remote_dir(const std::string& path, bool include_hidden) {
    hbb::Message msg_out;
    auto* rd = msg_out.mutable_file_action()->mutable_read_dir();
    rd->set_path(path);
    rd->set_include_hidden(include_hidden);
    send_data(DataMessage{std::move(msg_out)});
}

void RemoteHandler::send_chat(const std::string& text) {
    hbb::Message msg_out;
    msg_out.mutable_misc()->mutable_chat_message()->set_text(text);
    send_data(DataMessage{std::move(msg_out)});
}

void RemoteHandler::switch_display(int32_t display) {
    hbb::Message msg_out;
    msg_out.mutable_misc()->mutable_switch_display()->set_display(display);
    send_data(DataMessage{std::move(msg_out)});
}

void RemoteHandler::remove_file(int32_t id, const std::string& path, int32_t file_num,
                                bool is_remote) {
    send_data(DataRemoveFile{id, path, file_num, is_remote});
}

void RemoteHandler::remove_dir(int32_t id, const std::string& path, bool is_remote) {
    if (is_remote) {
        send_data(DataRemoveDir{id, path});
    } else {
        try {
            hbb_common::remove_all_empty_dir(hbb_common::make_path(path));
        } catch (const std::exception&) {
        }
    }
}

void RemoteHandler::remove_dir_all(int32_t id, const std::string& path, bool is_remote) {
    send_data(DataRemoveDirAll{id, path, is_remote});
}

void RemoteHandler::confirm_delete_files(int32_t id, int32_t file_num) {
    send_data(DataConfirmDeleteFiles{id, file_num});
}

void RemoteHandler::set_no_confirm(int32_t id) { send_data(DataSetNoConfirm{id}); }

void RemoteHandler::create_dir(int32_t id, const std::string& path, bool is_remote) {
    send_data(DataCreateDir{id, path, is_remote});
}

void RemoteHandler::cancel_job(int32_t id) { send_data(DataCancelJob{id}); }

void RemoteHandler::send_files(int32_t id, const std::string& path, const std::string& to,
                               bool include_hidden, bool is_remote) {
    send_data(DataSendFiles{id, path, to, include_hidden, is_remote});
}

std::string RemoteHandler::get_platform(bool is_remote) const {
    return is_remote ? peer_platform() : whoami::platform();
}

std::string RemoteHandler::get_path_sep(bool is_remote) const {
    return get_platform(is_remote) == "Windows" ? "\\" : "/";
}

std::string RemoteHandler::get_icon_path(int32_t file_type, const std::string& ext) const {
    namespace fs = std::filesystem;
    fs::path path = hbb_common::icon_path();
    std::error_code ec;
    if (file_type == static_cast<int32_t>(hbb::DirLink)) {
        fs::path np = path / "dir_link";
        if (!fs::exists(np, ec)) {
            fs::create_directory_symlink(path, np, ec);
        }
        path = np;
    } else if (file_type == static_cast<int32_t>(hbb::File)) {
        path = ext.empty() ? (path / "file") : (path / ("file." + ext));
        if (!fs::exists(path, ec)) {
            std::ofstream f(path);
        }
    } else if (file_type == static_cast<int32_t>(hbb::FileLink)) {
        fs::path np = path / "file_link";
        if (!fs::exists(np, ec)) {
            fs::path target = path / "file";
            if (!fs::exists(target, ec)) {
                std::ofstream f(target);
            }
            fs::create_symlink(target, np, ec);
        }
        path = np;
    }
    return path.string();
}

hbb_common::Size RemoteHandler::get_size() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    if (is_file_transfer()) return lc_->handler.config().size_ft;
    if (is_port_forward()) return lc_->handler.config().size_pf;
    return lc_->handler.config().size;
}

void RemoteHandler::save_size(int32_t x, int32_t y, int32_t w, int32_t h) {
    const hbb_common::Size sz = {x, y, w, h};
    auto cfg = hbb_common::peer_load(id_);
    if (is_file_transfer()) {
        std::unordered_map<std::string, std::string> cs;
        {
            std::shared_lock l(mu_);
            cs = close_state_;
        }
        bool changed = false;
        for (const auto& [k, v] : cs) {
            auto it = cfg.options.find(k);
            if (v.empty()) {
                if (it != cfg.options.end()) {
                    cfg.options.erase(it);
                    changed = true;
                }
            } else if (it == cfg.options.end() || it->second != v) {
                cfg.options[k] = v;
                changed = true;
            }
        }
        if (sz == cfg.size_ft && !changed) return;
        cfg.size_ft = sz;
    } else if (is_port_forward()) {
        if (sz == cfg.size_pf) return;
        cfg.size_pf = sz;
    } else {
        if (sz == cfg.size) return;
        cfg.size = sz;
    }
    std::lock_guard<std::mutex> lock(lc_->mutex);
    lc_->handler.save_config(std::move(cfg));
}

std::vector<std::tuple<int32_t, std::string, int32_t>> RemoteHandler::get_port_forwards() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.config().port_forwards;
}

void RemoteHandler::add_port_forward(int32_t port, const std::string& remote_host,
                                     int32_t remote_port) {
    auto cfg = hbb_common::peer_load(id_);
    for (const auto& pf : cfg.port_forwards) {
        if (std::get<0>(pf) == port) return;
    }
    cfg.port_forwards.emplace_back(port, remote_host, remote_port);
    {
        std::lock_guard<std::mutex> lock(lc_->mutex);
        lc_->handler.save_config(std::move(cfg));
    }
    send_data(DataAddPortForward{port, remote_host, remote_port});
}

void RemoteHandler::remove_port_forward(int32_t port) {
    auto cfg = hbb_common::peer_load(id_);
    cfg.port_forwards.erase(
        std::remove_if(cfg.port_forwards.begin(), cfg.port_forwards.end(),
                       [port](const auto& pf) { return std::get<0>(pf) == port; }),
        cfg.port_forwards.end());
    {
        std::lock_guard<std::mutex> lock(lc_->mutex);
        lc_->handler.save_config(std::move(cfg));
    }
    send_data(DataRemovePortForward{port});
}

std::string RemoteHandler::get_view_style() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.config().view_style;
}

void RemoteHandler::save_view_style(const std::string& value) {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    lc_->handler.save_view_style(value);
}

std::string RemoteHandler::get_image_quality() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.config().image_quality;
}

void RemoteHandler::save_image_quality(const std::string& value) {
    std::optional<hbb::Message> msg;
    {
        std::lock_guard<std::mutex> lock(lc_->mutex);
        msg = lc_->handler.save_image_quality(value);
    }
    if (msg) send_data(DataMessage{std::move(*msg)});
}

std::vector<int32_t> RemoteHandler::get_custom_image_quality() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.config().custom_image_quality;
}

void RemoteHandler::save_custom_image_quality(int32_t bitrate, int32_t quantizer) {
    hbb::Message msg;
    {
        std::lock_guard<std::mutex> lock(lc_->mutex);
        msg = lc_->handler.save_custom_image_quality(bitrate, quantizer);
    }
    send_data(DataMessage{std::move(msg)});
}

void RemoteHandler::refresh_video() { send_data(DataMessage{LoginConfigHandler::refresh()}); }

bool RemoteHandler::support_refresh() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.support_refresh;
}

bool RemoteHandler::get_toggle_option(const std::string& name) const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.get_toggle_option(name);
}

void RemoteHandler::toggle_option(const std::string& name) {
    std::optional<hbb::Message> msg;
    {
        std::lock_guard<std::mutex> lock(lc_->mutex);
        msg = lc_->handler.toggle_option(name);
    }
    if (msg) send_data(DataMessage{std::move(*msg)});
}

bool RemoteHandler::get_remember() const {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.remember;
}

void RemoteHandler::notify_cursor_data(const hbb::CursorData& cd) {
    auto v = view();
    if (!v) return;
    CursorImage img;
    img.id = cd.id();
    img.hotx = cd.hotx();
    img.hoty = cd.hoty();
    img.width = cd.width();
    img.height = cd.height();
    img.rgba = hbb_common::decompress(reinterpret_cast<const uint8_t*>(cd.colors().data()),
                                      cd.colors().size());
    v->set_cursor_data(img);
}

void RemoteHandler::notify_cursor_id(uint64_t id) {
    if (auto v = view()) v->set_cursor_id(id);
}

void RemoteHandler::notify_cursor_position(const hbb::CursorPosition& cp) {
    if (auto v = view()) v->set_cursor_position(cp.x(), cp.y());
}

void RemoteHandler::notify_display(int32_t x, int32_t y, int32_t w, int32_t h) {
    if (auto v = view()) v->set_display(x, y, w, h);
}

// --- Главные циклы IO (port_forward + Remote::io_loop) ------------------------

void RemoteHandler::run_port_forward_loop(hbb_common::mpsc::UnboundedSender<Data> sender,
                                          hbb_common::mpsc::UnboundedReceiver<Data> receiver) {
    auto start_one = [self = shared_from_this()](int32_t port, std::string remote_host,
                                                 int32_t remote_port,
                                                 hbb_common::mpsc::UnboundedReceiver<Data>& rx) {
        {
            std::lock_guard<std::mutex> lock(self->lc_->mutex);
            self->lc_->handler.port_forward = {remote_host, remote_port};
        }
        try {
            port_forward::listen(self->id_, port, self, rx);
        } catch (const std::exception& e) {
            self->on_error("Failed to listen on " + std::to_string(port) + ": " + e.what());
        }
    };

    if (is_rdp()) {
        start_one(0, "", 3389, receiver);
        return;
    }
    if (args_.empty()) {
        std::vector<std::tuple<int32_t, std::string, int32_t>> pfs;
        {
            std::lock_guard<std::mutex> lock(lc_->mutex);
            pfs = lc_->handler.config().port_forwards;
        }
        for (const auto& [p, rh, rp] : pfs) {
            sender.send(DataAddPortForward{p, rh, rp});
        }
        std::unordered_map<int32_t, hbb_common::mpsc::UnboundedSender<Data>> queues;
        while (auto d = receiver.recv()) {
            if (const auto* add = std::get_if<DataAddPortForward>(&*d)) {
                if (add->id <= 0 || add->b <= 0) continue;
                auto [tx, rx] = hbb_common::mpsc::unbounded_channel<Data>();
                queues[add->id] = tx;
                int32_t p = add->id;
                std::string rh = add->a;
                int32_t rp = add->b;
                std::thread([start_one, p, rh, rp, rx = std::move(rx)]() mutable {
                    start_one(p, rh, rp, rx);
                }).detach();
            } else if (const auto* rem = std::get_if<DataRemovePortForward>(&*d)) {
                if (auto it = queues.find(rem->id); it != queues.end()) {
                    it->second.send(DataClose{});
                    queues.erase(it);
                }
            } else if (std::holds_alternative<DataClose>(*d)) {
                for (auto& [k, q] : queues) {
                    (void)k;
                    q.send(DataClose{});
                }
                break;
            } else {
                for (auto& [k, q] : queues) {
                    (void)k;
                    q.send(*d);
                }
            }
        }
    } else {
        int32_t port = 0;
        int32_t remote_port = 0;
        try {
            if (args_.size() == 3) {
                port = std::stoi(args_[0]);
                remote_port = std::stoi(args_[2]);
            }
        } catch (...) {
        }
        if (args_.size() != 3 || port <= 0 || remote_port <= 0) {
            on_error(
                "Invalid arguments, usage: rustdesk --port-forward remote-id listen-port "
                "remote-host remote-port");
            return;
        }
        start_one(port, args_[1], remote_port, receiver);
    }
}

void RemoteHandler::io_loop_entry() {
    auto [sender, receiver] = hbb_common::mpsc::unbounded_channel<Data>();
    {
        std::unique_lock l(mu_);
        sender_ = sender;
    }
    if (is_port_forward()) {
        run_port_forward_loop(std::move(sender), std::move(receiver));
        return;
    }
    try {
        ClientSession sess = Client::start(id_);
        run_remote_session(std::move(sess.stream), sess.direct, std::move(sender),
                           std::move(receiver), true);
    } catch (const std::exception& e) {
        msgbox("error", "Connection Error", e.what());
    }
}

void RemoteHandler::run_with_stream(hbb_common::TcpFramedStream stream, bool direct,
                                    bool enable_clipboard) {
    auto [sender, receiver] = hbb_common::mpsc::unbounded_channel<Data>();
    {
        std::unique_lock l(mu_);
        sender_ = sender;
    }
    run_remote_session(std::move(stream), direct, std::move(sender), std::move(receiver),
                       enable_clipboard);
}

void RemoteHandler::run_remote_session(hbb_common::TcpFramedStream peer, bool direct,
                                       hbb_common::mpsc::UnboundedSender<Data> sender,
                                       hbb_common::mpsc::UnboundedReceiver<Data> receiver,
                                       bool enable_clipboard) {
    VideoHandler video_handler;
    AudioHandler audio_handler;
    auto old_clipboard = std::make_shared<ClipboardState>();
    std::vector<hbb_common::TransferJob> read_jobs;
    std::vector<hbb_common::TransferJob> write_jobs;
    std::unordered_map<int32_t, RemoveJob> remove_jobs;
    auto last_recv_time = std::chrono::steady_clock::now();
    auto last_job_update = std::chrono::steady_clock::now();
    std::unordered_map<int32_t, uint64_t> last_transfered;
    auto perm_clipboard = std::make_shared<std::atomic<bool>>(true);
    auto perm_keyboard = std::make_shared<std::atomic<bool>>(true);
    bool first_frame = false;

    // Поток опроса клиентского буфера обмена (Remote::start_clipboard parity).
    auto stop_cb = std::make_shared<std::atomic<bool>>(false);
    std::thread cb_thread;
    if (enable_clipboard && !is_file_transfer()) {
        try {
            auto ctx = std::make_shared<ClipboardContext>(ClipboardContext::create());
            // Игнорируем исходное содержимое буфера до запуска сессии.
            (void)check_clipboard(*ctx, old_clipboard);
            auto lc_ref = lc_;
            cb_thread = std::thread([ctx, old_clipboard, sender, perm_clipboard, perm_keyboard,
                                     lc_ref, stop_cb]() {
                while (!stop_cb->load()) {
                    for (int i = 0; i < 10 && !stop_cb->load(); ++i) {
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(kClipboardIntervalMs / 10));
                    }
                    if (stop_cb->load()) break;
                    bool disabled = false;
                    {
                        std::lock_guard<std::mutex> l(lc_ref->mutex);
                        disabled = lc_ref->handler.config().disable_clipboard;
                    }
                    if (!perm_clipboard->load() || !perm_keyboard->load() || disabled) {
                        continue;
                    }
                    if (auto msg = check_clipboard(*ctx, old_clipboard)) {
                        sender.send(DataMessage{std::move(*msg)});
                    }
                }
            });
        } catch (const std::exception&) {
        }
    }

    auto handle_job_status = [&](int32_t id, int32_t file_num, std::optional<std::string> err) {
        if (auto it = remove_jobs.find(id); it != remove_jobs.end()) {
            if (it->second.no_confirm) {
                const size_t next = static_cast<size_t>(file_num + 1);
                if (next < it->second.files.size()) {
                    const std::string p =
                        it->second.path + it->second.sep + it->second.files[next].name();
                    sender.send(DataRemoveFile{id, p, static_cast<int32_t>(next),
                                               it->second.is_remote});
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() -
                                        it->second.last_update_job_status)
                                        .count();
                    if (ms >= 1000) {
                        it->second.last_update_job_status = std::chrono::steady_clock::now();
                    } else {
                        return;
                    }
                } else {
                    remove_jobs.erase(it);
                }
            }
        }
        if (auto v = view()) {
            if (err) {
                v->job_error(id, *err, file_num);
            } else {
                v->job_done(id, file_num);
            }
        }
    };

    auto update_jobs_status = [&]() {
        const auto now = std::chrono::steady_clock::now();
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_job_update).count();
        if (elapsed < 1000) return;
        auto emit_one = [&](const hbb_common::TransferJob& job) {
            const uint64_t tr = job.transfered();
            const uint64_t prev = last_transfered[job.id()];
            last_transfered[job.id()] = tr;
            const double speed = static_cast<double>(tr >= prev ? tr - prev : 0) /
                                 (static_cast<double>(elapsed) / 1000.0);
            if (auto v = view()) {
                v->job_progress(job.id(), job.file_num() - 1, speed, job.finished_size());
            }
        };
        for (const auto& j : read_jobs) emit_one(j);
        for (const auto& j : write_jobs) emit_one(j);
        last_job_update = now;
    };

    auto handle_msg_from_ui = [&](Data&& data) -> bool {
        if (std::holds_alternative<DataClose>(data)) {
            return false;
        }
        if (const auto* l = std::get_if<DataLogin>(&data)) {
            handle_login_from_ui(l->password, l->remember, peer);
        } else if (const auto* m = std::get_if<DataMessage>(&data)) {
            peer.send(m->message);
        } else if (const auto* sf = std::get_if<DataSendFiles>(&data)) {
            if (sf->d) {  // is_remote
                write_jobs.push_back(hbb_common::TransferJob::new_write(sf->id, sf->b, {}));
                peer.send(hbb_common::new_send(sf->id, sf->a, sf->c));
            } else {
                try {
                    auto job = hbb_common::TransferJob::new_read(sf->id, sf->a, sf->c);
                    if (auto v = view()) {
                        v->update_folder_files(job.id(), "", job.files(),
                                               sum_entry_sizes(job.files()), true);
                    }
                    auto files = job.files();
                    read_jobs.push_back(std::move(job));
                    peer.send(hbb_common::new_receive(sf->id, sf->b, std::move(files)));
                } catch (const std::exception& e) {
                    handle_job_status(sf->id, -1, e.what());
                }
            }
        } else if (const auto* nc = std::get_if<DataSetNoConfirm>(&data)) {
            if (auto it = remove_jobs.find(nc->id); it != remove_jobs.end()) {
                it->second.no_confirm = true;
            }
        } else if (const auto* cd = std::get_if<DataConfirmDeleteFiles>(&data)) {
            if (auto it = remove_jobs.find(cd->a); it != remove_jobs.end()) {
                const size_t i = static_cast<size_t>(cd->b);
                if (i < it->second.files.size()) {
                    if (auto v = view()) {
                        v->confirm_delete_files(cd->a, cd->b, it->second.files[i].name());
                    }
                }
            }
        } else if (const auto* rda = std::get_if<DataRemoveDirAll>(&data)) {
            const std::string sep = get_path_sep(rda->flag);
            if (rda->flag) {
                hbb::Message msg_out;
                auto* af = msg_out.mutable_file_action()->mutable_all_files();
                af->set_id(rda->id);
                af->set_path(rda->path);
                af->set_include_hidden(true);
                peer.send(msg_out);
                remove_jobs[rda->id] = RemoveJob{{}, rda->path, sep, true, false};
            } else {
                try {
                    auto entries = hbb_common::get_recursive_files(rda->path, true);
                    if (auto v = view()) {
                        v->update_folder_files(rda->id, "", entries, sum_entry_sizes(entries), true);
                    }
                    remove_jobs[rda->id] =
                        RemoveJob{std::move(entries), rda->path, sep, false, false};
                } catch (const std::exception& e) {
                    handle_job_status(rda->id, -1, e.what());
                }
            }
        } else if (const auto* cj = std::get_if<DataCancelJob>(&data)) {
            hbb::Message msg_out;
            msg_out.mutable_file_action()->mutable_cancel()->set_id(cj->id);
            peer.send(msg_out);
            if (auto* job = hbb_common::get_job(cj->id, write_jobs)) {
                job->remove_download_file();
                hbb_common::remove_job(cj->id, write_jobs);
            }
            hbb_common::remove_job(cj->id, read_jobs);
            remove_jobs.erase(cj->id);
        } else if (const auto* rd = std::get_if<DataRemoveDir>(&data)) {
            hbb::Message msg_out;
            auto* f = msg_out.mutable_file_action()->mutable_remove_dir();
            f->set_id(rd->id);
            f->set_path(rd->path);
            f->set_recursive(true);
            peer.send(msg_out);
        } else if (const auto* rf = std::get_if<DataRemoveFile>(&data)) {
            if (rf->flag) {
                hbb::Message msg_out;
                auto* f = msg_out.mutable_file_action()->mutable_remove_file();
                f->set_id(rf->id);
                f->set_path(rf->path);
                f->set_file_num(rf->num);
                peer.send(msg_out);
            } else {
                try {
                    hbb_common::remove_file(rf->path);
                    handle_job_status(rf->id, rf->num, std::nullopt);
                } catch (const std::exception& e) {
                    handle_job_status(rf->id, rf->num, e.what());
                }
            }
        } else if (const auto* cr = std::get_if<DataCreateDir>(&data)) {
            if (cr->flag) {
                hbb::Message msg_out;
                auto* f = msg_out.mutable_file_action()->mutable_create();
                f->set_id(cr->id);
                f->set_path(cr->path);
                peer.send(msg_out);
            } else {
                try {
                    hbb_common::create_dir(cr->path);
                    handle_job_status(cr->id, -1, std::nullopt);
                } catch (const std::exception& e) {
                    handle_job_status(cr->id, -1, e.what());
                }
            }
        }
        return true;
    };

    auto handle_msg_from_peer = [&](const std::vector<uint8_t>& bytes) -> bool {
        hbb::Message msg_in;
        if (!msg_in.ParseFromArray(bytes.data(), static_cast<int>(bytes.size()))) {
            return true;
        }
        switch (msg_in.union_case()) {
            case hbb::Message::kVideoFrame: {
                if (!first_frame) {
                    first_frame = true;
                    if (auto v = view()) {
                        v->close_success();
                        v->adapt_size();
                    }
                }
                const auto& vf = msg_in.video_frame();
                if (vf.union_case() == hbb::VideoFrame::kVp9S) {
                    try {
                        if (video_handler.handle_vp9s(vf.vp9s())) {
                            if (auto v = view()) {
                                v->render_frame(video_handler.rgb().data(), video_handler.width(),
                                                video_handler.height());
                            }
                        }
                    } catch (const std::exception&) {
                    }
                }
                break;
            }
            case hbb::Message::kHash:
                handle_hash(msg_in.hash(), peer);
                break;
            case hbb::Message::kLoginResponse: {
                const auto& lr = msg_in.login_response();
                if (lr.union_case() == hbb::LoginResponse::kError) {
                    if (!handle_login_error(lr.error())) {
                        return false;
                    }
                } else if (lr.union_case() == hbb::LoginResponse::kPeerInfo) {
                    handle_peer_info(lr.peer_info());
                }
                break;
            }
            case hbb::Message::kCursorData:
                notify_cursor_data(msg_in.cursor_data());
                break;
            case hbb::Message::kCursorId:
                notify_cursor_id(msg_in.cursor_id());
                break;
            case hbb::Message::kCursorPosition:
                notify_cursor_position(msg_in.cursor_position());
                break;
            case hbb::Message::kClipboard: {
                bool disabled = false;
                {
                    std::lock_guard<std::mutex> l(lc_->mutex);
                    disabled = lc_->handler.config().disable_clipboard;
                }
                if (!disabled) {
                    update_clipboard(msg_in.clipboard(), old_clipboard);
                }
                break;
            }
            case hbb::Message::kFileResponse: {
                const auto& fr = msg_in.file_response();
                switch (fr.union_case()) {
                    case hbb::FileResponse::kDir: {
                        const auto& fd = fr.dir();
                        std::vector<hbb::FileEntry> entries(fd.entries().begin(),
                                                            fd.entries().end());
                        if (auto v = view()) {
                            v->update_folder_files(fd.id(), fd.id() <= 0 ? fd.path() : "", entries,
                                                   sum_entry_sizes(entries), fd.id() > 0);
                        }
                        if (auto* job = hbb_common::get_job(fd.id(), write_jobs)) {
                            job->set_files(std::move(entries));
                        } else if (auto it = remove_jobs.find(fd.id()); it != remove_jobs.end()) {
                            it->second.files = std::move(entries);
                        }
                        break;
                    }
                    case hbb::FileResponse::kBlock: {
                        const auto& blk = fr.block();
                        if (auto* job = hbb_common::get_job(blk.id(), write_jobs)) {
                            try {
                                job->write(blk);
                            } catch (const std::exception&) {
                            }
                            update_jobs_status();
                        }
                        break;
                    }
                    case hbb::FileResponse::kDone: {
                        const auto& d = fr.done();
                        if (auto* job = hbb_common::get_job(d.id(), write_jobs)) {
                            job->modify_time();
                            hbb_common::remove_job(d.id(), write_jobs);
                        }
                        handle_job_status(d.id(), d.file_num(), std::nullopt);
                        break;
                    }
                    case hbb::FileResponse::kError: {
                        const auto& e = fr.error();
                        handle_job_status(e.id(), e.file_num(), e.error());
                        break;
                    }
                    default:
                        break;
                }
                break;
            }
            case hbb::Message::kMisc: {
                const auto& misc = msg_in.misc();
                switch (misc.union_case()) {
                    case hbb::Misc::kAudioFormat:
                        audio_handler.handle_format(misc.audio_format());
                        break;
                    case hbb::Misc::kChatMessage:
                        if (auto v = view()) v->new_message(misc.chat_message().text());
                        break;
                    case hbb::Misc::kPermissionInfo: {
                        const auto& p = misc.permission_info();
                        if (p.permission() == hbb::Keyboard) {
                            perm_keyboard->store(p.enabled());
                            if (auto v = view()) v->set_permission("keyboard", p.enabled());
                        } else if (p.permission() == hbb::PermissionClipboard) {
                            perm_clipboard->store(p.enabled());
                            if (auto v = view()) v->set_permission("clipboard", p.enabled());
                        } else if (p.permission() == hbb::Audio) {
                            if (auto v = view()) v->set_permission("audio", p.enabled());
                        }
                        break;
                    }
                    case hbb::Misc::kSwitchDisplay: {
                        const auto& s = misc.switch_display();
                        if (auto v = view()) v->switch_display(s.display());
                        video_handler.reset();
                        if (s.width() > 0 && s.height() > 0) {
                            notify_display(s.x(), s.y(), s.width(), s.height());
                        }
                        break;
                    }
                    case hbb::Misc::kCloseReason:
                        msgbox("error", "Connection Error", misc.close_reason());
                        return false;
                    default:
                        break;
                }
                break;
            }
            case hbb::Message::kTestDelay:
                handle_test_delay(msg_in.test_delay(), peer);
                break;
            case hbb::Message::kAudioFrame: {
                bool disabled = false;
                {
                    std::lock_guard<std::mutex> l(lc_->mutex);
                    disabled = lc_->handler.config().disable_audio;
                }
                audio_handler.handle_frame(msg_in.audio_frame(), !disabled);
                break;
            }
            default:
                break;
        }
        return true;
    };

    if (auto v = view()) {
        v->set_connection_type(peer.is_secured(), direct);
    }

    bool running = true;
    while (running) {
        receiver.clear_wake();
        while (auto d = receiver.try_recv()) {
            if (!handle_msg_from_ui(std::move(*d))) {
                running = false;
                break;
            }
        }
        if (!running) break;

        try {
            while (auto bytes = peer.try_next()) {
                last_recv_time = std::chrono::steady_clock::now();
                if (!handle_msg_from_peer(*bytes)) {
                    running = false;
                    break;
                }
            }
            if (running && peer.peer_closed()) {
                msgbox("error", "Connection Error", "Reset by the peer");
                break;
            }
        } catch (const std::exception& e) {
            msgbox("error", "Connection Error", e.what());
            break;
        }
        if (!running) break;

        if (!read_jobs.empty()) {
            try {
                hbb_common::handle_read_jobs(read_jobs, peer);
                update_jobs_status();
            } catch (const std::exception& e) {
                msgbox("error", "Connection Error", e.what());
                break;
            }
        }

        if (std::chrono::steady_clock::now() - last_recv_time >= kSec30) {
            msgbox("error", "Connection Error", "Timeout");
            break;
        }

#if !defined(_WIN32)
        struct pollfd pfds[2] = {};
        pfds[0].fd = peer.fd();
        pfds[0].events = POLLIN;
        pfds[1].fd = receiver.wake_fd();
        pfds[1].events = POLLIN;
        const int wait_ms = read_jobs.empty() ? 50 : 1;
        ::poll(pfds, 2, wait_ms);
#else
        std::this_thread::sleep_for(std::chrono::milliseconds(read_jobs.empty() ? 10 : 1));
#endif
    }

    stop_cb->store(true);
    if (cb_thread.joinable()) {
        cb_thread.join();
    }
    audio_handler.stop();
}

}  // namespace rustdesk::ui
