// SPDX-License-Identifier: AGPL-3.0-only
// ui_session_interface.hpp — C++20 translation of modern src/ui_session_interface.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Per-session UI controller connecting the desktop/headless UI to a live
// RustDeskClient session, Cairo Whiteboard overlay, keyboard shortcut/modifier
// engine, quality HUD, multi-display switching, file transfer, terminal, and
// port-forward tunnel manager.
#pragma once

#include <rustdesk/client/client.hpp>
#include <rustdesk/keyboard.hpp>
#include <rustdesk/port_forward.hpp>
#include <rustdesk/whiteboard.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::ui {

enum class ViewStyle {
    Original,
    Adaptive,
    Stretch,
};

struct SessionChatEntry {
    int64_t timestamp_ms = 0;
    bool from_self = false;
    std::string sender;
    std::string text;
};

struct SessionUiSettings {
    ViewStyle view_style = ViewStyle::Adaptive;
    hbb::ImageQuality quality = hbb::ImageQuality::Balanced;
    scrap::CodecFormat preferred_codec = scrap::CodecFormat::VP9;
    keyboard::KeyboardMode keyboard_mode = keyboard::KeyboardMode::Map;
    int32_t custom_fps = 30;
    bool show_remote_cursor = true;
    bool follow_remote_cursor = false;
    bool enable_audio = true;
    bool enable_clipboard = true;
    bool view_only = false;
    bool privacy_mode = false;
    bool block_remote_input = false;
    bool whiteboard_enabled = false;
    bool show_quality_hud = false;
    bool swap_cmd_ctrl = false;
};

struct SessionUiCallbacks {
    std::function<void()> on_frame_updated;
    std::function<void(const hbb::PeerInfo&)> on_peer_info;
    std::function<void(const SessionChatEntry&)> on_chat;
    std::function<void(int32_t terminal_id, const std::string& text)> on_terminal_output;
    std::function<void(const std::string& status)> on_status_changed;
    std::function<void(const std::string& reason)> on_disconnected;
};

class SessionController {
public:
    explicit SessionController(std::string remote_id);
    ~SessionController();

    SessionController(const SessionController&) = delete;
    SessionController& operator=(const SessionController&) = delete;

    void set_callbacks(SessionUiCallbacks cb);

    // Connect over TCP, WebSocket, or WebRTC.
    client::ClientConnectResult connect_tcp(const std::string& host_port,
                                            const client::ClientConnectOptions& opts);
    client::ClientConnectResult connect_ws(const std::string& ws_url,
                                           const client::ClientConnectOptions& opts);
    client::ClientConnectResult connect_webrtc(
        const std::function<std::string(const std::string&)>& exchange_sdp,
        const client::ClientConnectOptions& opts);

    void disconnect(const std::string& reason = {});
    bool is_connected() const;
    std::string remote_id() const;

    // Input forwarding (respects view_only, keyboard mode, modifier tracking).
    bool on_pointer_move(int32_t x, int32_t y);
    bool on_pointer_button(int32_t button_mask, bool down, int32_t x, int32_t y);
    bool on_pointer_scroll(int32_t dx, int32_t dy);
    bool on_key_char(uint32_t ch, bool down, bool press = false);
    bool on_key_control(hbb::ControlKey key, bool down, bool press = false);
    bool send_ctrl_alt_del();
    bool lock_remote_screen();

    // Display, quality, codec, audio, clipboard, privacy, recording, screenshots.
    void apply_settings(const SessionUiSettings& settings);
    SessionUiSettings settings() const;
    bool switch_display(int32_t display_idx);
    int32_t current_display() const;
    bool refresh_video();
    bool toggle_privacy_mode(bool on, const std::string& impl_key = {});
    bool toggle_block_input(bool block);
    bool toggle_virtual_display(int32_t display_idx, bool on);
    bool start_recording(const std::filesystem::path& filepath);
    void stop_recording();
    bool is_recording() const;
    bool save_screenshot(const std::filesystem::path& path) const;

    // Whiteboard annotation overlay (Cairo ARGB + WhiteboardClient).
    struct WhiteboardPoint {
        double x = 0.0;
        double y = 0.0;
    };
    struct WhiteboardStroke {
        uint32_t argb_color = 0xFFFF3333u;
        double width = 3.0;
        std::vector<WhiteboardPoint> points;
    };

    void set_whiteboard_enabled(bool enabled);
    void whiteboard_begin_stroke(double x, double y, uint32_t argb_color = 0xFFFF3333u,
                                 double width = 3.0);
    void whiteboard_add_point(double x, double y);
    void whiteboard_end_stroke();
    void whiteboard_clear();
    void whiteboard_undo();
    std::vector<WhiteboardStroke> whiteboard_strokes() const;
    whiteboard::WhiteboardFrame render_whiteboard_overlay(int width, int height) const;

    // Chat, Clipboard, File Transfer, Terminal, Port Forwarding.
    bool send_chat(const std::string& text);
    std::vector<SessionChatEntry> chat_history() const;
    bool send_clipboard_text(const std::string& text);

    std::optional<hbb::FileDirectory> read_remote_dir(const std::string& path,
                                                      bool include_hidden = false);
    bool download_file(const std::string& remote_path, const std::filesystem::path& local_dest);
    bool upload_file(const std::filesystem::path& local_file, const std::string& remote_dest_dir);

    bool open_terminal(int32_t terminal_id = 0, uint32_t rows = 24, uint32_t cols = 80);
    bool send_terminal_input(int32_t terminal_id, const std::string& text);
    bool resize_terminal(int32_t terminal_id, uint32_t rows, uint32_t cols);
    bool close_terminal(int32_t terminal_id);
    std::string terminal_transcript(int32_t terminal_id = 0) const;

    bool add_port_forward_rule(const port_forward::PortForwardRule& rule);
    std::vector<port_forward::PortForwardRule> port_forward_rules() const;

    // Framebuffer & telemetry accessors for GUI canvas rendering.
    std::optional<client::DecodedFrame> latest_frame() const;
    hbb::PeerInfo peer_info() const;
    client::QualityStats quality_stats() const;
    std::pair<int32_t, int32_t> remote_cursor_pos() const;

    client::RustDeskClient& raw_client();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk::ui
