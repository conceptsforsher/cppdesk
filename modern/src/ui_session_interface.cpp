// SPDX-License-Identifier: AGPL-3.0-only
// ui_session_interface.cpp — C++20 implementation of modern src/ui_session_interface.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/ui_session_interface.hpp>

#include <cairo/cairo.h>
#include <hbb_common/compress.hpp>
#include <hbb_common/lib.hpp>

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace rustdesk::ui {

struct SessionController::Impl {
    std::string remote_id;
    client::RustDeskClient client;
    SessionUiCallbacks callbacks;
    SessionUiSettings settings;

    mutable std::mutex mu;
    int32_t current_display = 0;
    int32_t cursor_x = 0;
    int32_t cursor_y = 0;
    std::atomic<int32_t> next_job_id{1};

    keyboard::ModifierState modifiers;
    std::vector<SessionChatEntry> chats;
    std::unordered_map<int32_t, std::string> terminal_bufs;
    std::vector<port_forward::PortForwardRule> pf_rules;

    // Whiteboard state.
    std::vector<WhiteboardStroke> strokes;
    bool stroke_active = false;
    whiteboard::WhiteboardClient wb_client;

    explicit Impl(std::string rid) : remote_id(std::move(rid)) {}

    client::ClientConnectOptions wire_callbacks(const client::ClientConnectOptions& base) {
        client::ClientConnectOptions out = base;
        out.callbacks.on_peer_info = [this](const hbb::PeerInfo& pi) {
            {
                std::lock_guard<std::mutex> lk(mu);
                current_display = pi.current_display();
            }
            if (callbacks.on_peer_info) callbacks.on_peer_info(pi);
        };
        out.callbacks.on_video_frame = [this](const client::DecodedFrame&) {
            if (callbacks.on_frame_updated) callbacks.on_frame_updated();
        };
        out.callbacks.on_cursor_pos = [this](int32_t x, int32_t y) {
            {
                std::lock_guard<std::mutex> lk(mu);
                cursor_x = x;
                cursor_y = y;
            }
            if (callbacks.on_frame_updated) callbacks.on_frame_updated();
        };
        out.callbacks.on_chat = [this](const std::string& text) {
            SessionChatEntry e{hbb_common::get_time(), false, remote_id, text};
            {
                std::lock_guard<std::mutex> lk(mu);
                chats.push_back(e);
            }
            if (callbacks.on_chat) callbacks.on_chat(e);
        };
        out.callbacks.on_terminal_response = [this](const hbb::TerminalResponse& tr) {
            if (tr.has_data()) {
                std::string chunk = tr.data().data();
                if (tr.data().compressed()) {
                    const auto d = hbb_common::decompress(
                        std::vector<uint8_t>(chunk.begin(), chunk.end()));
                    chunk.assign(d.begin(), d.end());
                }
                {
                    std::lock_guard<std::mutex> lk(mu);
                    terminal_bufs[tr.data().terminal_id()] += chunk;
                }
                if (callbacks.on_terminal_output) {
                    callbacks.on_terminal_output(tr.data().terminal_id(), chunk);
                }
            }
        };
        out.callbacks.on_disconnected = [this](const std::string& reason) {
            if (callbacks.on_disconnected) callbacks.on_disconnected(reason);
        };
        return out;
    }
};

SessionController::SessionController(std::string remote_id)
    : impl_(std::make_unique<Impl>(std::move(remote_id))) {}

SessionController::~SessionController() { disconnect(); }

void SessionController::set_callbacks(SessionUiCallbacks cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->callbacks = std::move(cb);
}

client::ClientConnectResult SessionController::connect_tcp(const std::string& host_port,
                                                           const client::ClientConnectOptions& opts) {
    return impl_->client.connect_tcp(host_port, impl_->wire_callbacks(opts));
}

client::ClientConnectResult SessionController::connect_ws(const std::string& ws_url,
                                                          const client::ClientConnectOptions& opts) {
    return impl_->client.connect_ws(ws_url, impl_->wire_callbacks(opts));
}

client::ClientConnectResult SessionController::connect_webrtc(
    const std::function<std::string(const std::string&)>& exchange_sdp,
    const client::ClientConnectOptions& opts) {
    return impl_->client.connect_webrtc(exchange_sdp, impl_->wire_callbacks(opts));
}

void SessionController::disconnect(const std::string& reason) {
    impl_->client.disconnect(reason);
}

bool SessionController::is_connected() const { return impl_->client.is_connected(); }
std::string SessionController::remote_id() const { return impl_->remote_id; }

bool SessionController::on_pointer_move(int32_t x, int32_t y) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->settings.view_only) return false;
        if (impl_->settings.whiteboard_enabled && impl_->stroke_active) {
            if (!impl_->strokes.empty()) {
                impl_->strokes.back().points.push_back(WhiteboardPoint{static_cast<double>(x),
                                                                       static_cast<double>(y)});
            }
            return true;
        }
    }
    return impl_->client.send_mouse_move(x, y);
}

bool SessionController::on_pointer_button(int32_t button_mask, bool down, int32_t x, int32_t y) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->settings.view_only) return false;
        if (impl_->settings.whiteboard_enabled && button_mask == 1) {
            if (down) {
                WhiteboardStroke st;
                st.points.push_back(WhiteboardPoint{static_cast<double>(x), static_cast<double>(y)});
                impl_->strokes.push_back(std::move(st));
                impl_->stroke_active = true;
            } else {
                impl_->stroke_active = false;
            }
            return true;
        }
    }
    return impl_->client.send_mouse_button(button_mask, down, x, y);
}

bool SessionController::on_pointer_scroll(int32_t dx, int32_t dy) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->settings.view_only) return false;
    }
    return impl_->client.send_mouse_scroll(dx, dy);
}

bool SessionController::on_key_char(uint32_t ch, bool down, bool press) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->settings.view_only) return false;
    }
    return impl_->client.send_key_char(ch, down, press);
}

bool SessionController::on_key_control(hbb::ControlKey key, bool down, bool press) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->settings.view_only) return false;
        if (impl_->settings.swap_cmd_ctrl) {
            if (key == hbb::ControlKey::Control) key = hbb::ControlKey::Meta;
            else if (key == hbb::ControlKey::Meta) key = hbb::ControlKey::Control;
        }
    }
    return impl_->client.send_key_control(key, down, press);
}

bool SessionController::send_ctrl_alt_del() {
    return on_key_control(hbb::ControlKey::CtrlAltDel, true, true);
}

bool SessionController::lock_remote_screen() {
    return on_key_control(hbb::ControlKey::LockScreen, true, true);
}

void SessionController::apply_settings(const SessionUiSettings& s) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->settings = s;
    }
    if (!impl_->client.is_connected()) return;
    hbb::OptionMessage opt;
    opt.set_image_quality(s.quality);
    opt.set_custom_fps(s.custom_fps);
    opt.set_show_remote_cursor(s.show_remote_cursor ? hbb::OptionMessage::Yes
                                                    : hbb::OptionMessage::No);
    opt.set_disable_audio(s.enable_audio ? hbb::OptionMessage::No : hbb::OptionMessage::Yes);
    opt.set_disable_clipboard(s.enable_clipboard ? hbb::OptionMessage::No
                                                 : hbb::OptionMessage::Yes);
    opt.set_block_input(s.block_remote_input ? hbb::OptionMessage::Yes : hbb::OptionMessage::No);
    (void)impl_->client.send_option(opt);
}

SessionUiSettings SessionController::settings() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->settings;
}

bool SessionController::switch_display(int32_t display_idx) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->current_display = display_idx;
    }
    return impl_->client.switch_display(display_idx);
}

int32_t SessionController::current_display() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->current_display;
}

bool SessionController::refresh_video() { return impl_->client.refresh_video(); }

bool SessionController::toggle_privacy_mode(bool on, const std::string& impl_key) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->settings.privacy_mode = on;
    }
    return impl_->client.toggle_privacy_mode(on, impl_key);
}

bool SessionController::toggle_block_input(bool block) {
    auto s = settings();
    s.block_remote_input = block;
    apply_settings(s);
    return true;
}

bool SessionController::toggle_virtual_display(int32_t display_idx, bool on) {
    return impl_->client.toggle_virtual_display(display_idx, on);
}

bool SessionController::start_recording(const std::filesystem::path& filepath) {
    return impl_->client.start_recording(filepath);
}

void SessionController::stop_recording() { impl_->client.stop_recording(); }
bool SessionController::is_recording() const { return impl_->client.is_recording(); }

bool SessionController::save_screenshot(const std::filesystem::path& path) const {
    const auto frame = impl_->client.latest_frame();
    if (!frame.has_value()) return false;
    if (path.extension() == ".ppm") {
        return client::save_bgra_as_ppm(path, frame->width, frame->height, frame->bgra);
    }
    return client::save_bgra_as_png(path, frame->width, frame->height, frame->bgra);
}

void SessionController::set_whiteboard_enabled(bool enabled) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->settings.whiteboard_enabled = enabled;
}

void SessionController::whiteboard_begin_stroke(double x, double y, uint32_t argb_color,
                                                double width) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    WhiteboardStroke s;
    s.argb_color = argb_color;
    s.width = width;
    s.points.push_back(WhiteboardPoint{x, y});
    impl_->strokes.push_back(std::move(s));
    impl_->stroke_active = true;
}

void SessionController::whiteboard_add_point(double x, double y) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->stroke_active && !impl_->strokes.empty()) {
        impl_->strokes.back().points.push_back(WhiteboardPoint{x, y});
    }
}

void SessionController::whiteboard_end_stroke() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->stroke_active = false;
}

void SessionController::whiteboard_clear() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->strokes.clear();
    impl_->stroke_active = false;
}

void SessionController::whiteboard_undo() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->strokes.empty()) impl_->strokes.pop_back();
}

std::vector<SessionController::WhiteboardStroke> SessionController::whiteboard_strokes() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->strokes;
}

whiteboard::WhiteboardFrame SessionController::render_whiteboard_overlay(int width,
                                                                         int height) const {
    whiteboard::WhiteboardFrame out;
    if (width <= 0 || height <= 0) return out;
    out.width = width;
    out.height = height;
    out.argb32.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);

    cairo_surface_t* surf = cairo_image_surface_create_for_data(
        out.argb32.data(), CAIRO_FORMAT_ARGB32, width, height, width * 4);
    cairo_t* cr = cairo_create(surf);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    const auto strokes = whiteboard_strokes();
    for (const auto& s : strokes) {
        if (s.points.empty()) continue;
        const auto [r, g, b, a] = whiteboard::argb_to_rgba(s.argb_color);
        cairo_set_source_rgba(cr, r / 255.0, g / 255.0, b / 255.0, a / 255.0);
        cairo_set_line_width(cr, s.width);
        cairo_move_to(cr, s.points[0].x, s.points[0].y);
        for (size_t i = 1; i < s.points.size(); ++i) {
            cairo_line_to(cr, s.points[i].x, s.points[i].y);
        }
        cairo_stroke(cr);
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return out;
}

bool SessionController::send_chat(const std::string& text) {
    if (!impl_->client.send_chat(text)) return false;
    SessionChatEntry e{hbb_common::get_time(), true, "Me", text};
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->chats.push_back(e);
    }
    if (impl_->callbacks.on_chat) impl_->callbacks.on_chat(e);
    return true;
}

std::vector<SessionChatEntry> SessionController::chat_history() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->chats;
}

bool SessionController::send_clipboard_text(const std::string& text) {
    return impl_->client.send_clipboard_text(text);
}

std::optional<hbb::FileDirectory> SessionController::read_remote_dir(const std::string& path,
                                                                     bool include_hidden) {
    return impl_->client.read_remote_dir(path, include_hidden);
}

bool SessionController::download_file(const std::string& remote_path,
                                      const std::filesystem::path& local_dest) {
    return impl_->client.download_remote_file(impl_->next_job_id.fetch_add(1), remote_path,
                                              local_dest);
}

bool SessionController::upload_file(const std::filesystem::path& local_file,
                                    const std::string& remote_dest_dir) {
    return impl_->client.upload_local_file(impl_->next_job_id.fetch_add(1), local_file,
                                           remote_dest_dir);
}

bool SessionController::open_terminal(int32_t terminal_id, uint32_t rows, uint32_t cols) {
    return impl_->client.open_terminal(terminal_id, rows, cols);
}

bool SessionController::send_terminal_input(int32_t terminal_id, const std::string& text) {
    return impl_->client.send_terminal_input(terminal_id, text);
}

bool SessionController::resize_terminal(int32_t terminal_id, uint32_t rows, uint32_t cols) {
    return impl_->client.resize_terminal(terminal_id, rows, cols);
}

bool SessionController::close_terminal(int32_t terminal_id) {
    return impl_->client.close_terminal(terminal_id);
}

std::string SessionController::terminal_transcript(int32_t terminal_id) const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->terminal_bufs.find(terminal_id);
    return it == impl_->terminal_bufs.end() ? std::string() : it->second;
}

bool SessionController::add_port_forward_rule(const port_forward::PortForwardRule& rule) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->pf_rules.push_back(rule);
    return true;
}

std::vector<port_forward::PortForwardRule> SessionController::port_forward_rules() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->pf_rules;
}

std::optional<client::DecodedFrame> SessionController::latest_frame() const {
    return impl_->client.latest_frame();
}

hbb::PeerInfo SessionController::peer_info() const { return impl_->client.peer_info(); }

client::QualityStats SessionController::quality_stats() const {
    return impl_->client.quality_stats();
}

std::pair<int32_t, int32_t> SessionController::remote_cursor_pos() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return {impl_->cursor_x, impl_->cursor_y};
}

client::RustDeskClient& SessionController::raw_client() { return impl_->client; }

}  // namespace rustdesk::ui
