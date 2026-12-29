// SPDX-License-Identifier: AGPL-3.0-only
// client.hpp — C++20 translation of modern src/client.rs, src/client/io_loop.rs,
// src/client/file_trait.rs, src/client/screenshot.rs, and src/client/audio_handler.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Full multi-transport RustDesk client engine supporting Direct TCP (Kx v1),
// WebSocket (Kx v1), WebRTC (DTLS 1.2 + Ed25519 fingerprint verification),
// Relay, multi-codec video decoding (VP8/VP9/AV1/H264/H265), Opus audio decoding,
// WebM session recording, PNG/PPM screenshots, interactive input, clipboard,
// file transfer, POSIX remote terminal, multiplexed port forwarding, chat,
// privacy mode, virtual displays, 2FA TOTP, and Trusted Device v2 tokens.
#pragma once

#include <hbb_common/stream.hpp>
#include <message.pb.h>
#include <scrap/modern_codecs.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::client {

struct TransportCandidate;

enum class ClientMode {
    RemoteDesktop,
    FileTransfer,
    PortForward,
    ViewCamera,
    Terminal,
};

struct DecodedFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t display = 0;
    scrap::CodecFormat codec = scrap::CodecFormat::VP9;
    std::vector<uint8_t> bgra;
    int64_t pts = 0;
    bool keyframe = false;
};

struct QualityStats {
    uint64_t frames_decoded = 0;
    uint64_t video_bytes_rx = 0;
    uint64_t audio_frames_decoded = 0;
    uint32_t last_rtt_ms = 0;
    uint32_t target_bitrate_kbps = 0;
    double last_audio_rms = 0.0;
};

struct ClientCallbacks {
    std::function<void(const hbb::PeerInfo&)> on_peer_info;
    std::function<void(const DecodedFrame&)> on_video_frame;
    std::function<void(int32_t x, int32_t y)> on_cursor_pos;
    std::function<void(const hbb::CursorData&)> on_cursor_data;
    std::function<void(const std::vector<float>& pcm, uint32_t sample_rate, uint32_t channels)>
        on_audio_pcm;
    std::function<void(const hbb::Clipboard&)> on_clipboard;
    std::function<void(const hbb::Cliprdr&)> on_cliprdr;
    std::function<void(const std::string& text)> on_chat;
    std::function<void(const hbb::FileResponse&)> on_file_response;
    std::function<void(const hbb::TerminalResponse&)> on_terminal_response;
    std::function<void(const hbb::PortForwardChannel&)> on_port_forward;
    std::function<void(const hbb::ScreenshotResponse&)> on_screenshot;
    std::function<void(const hbb::BackNotification&)> on_back_notification;
    std::function<void(const hbb::PermissionInfo&)> on_permission_info;
    std::function<void(const hbb::VoiceCallResponse&)> on_voice_call_response;
    std::function<void(const std::string& response)> on_elevation_response;
    std::function<void(const hbb::PluginRequest&)> on_plugin_response;
    std::function<void(const hbb::PluginFailure&)> on_plugin_failure;
    std::function<void(const std::string& reason)> on_disconnected;
};

struct ClientConnectOptions {
    std::string remote_id;
    std::string my_id = "200000002";
    std::string my_name = "cppdesk-client";
    std::string my_platform = "Linux";
    std::string version = "1.5.5";

    std::string password;
    std::string os_username;
    std::string os_password;
    std::string totp_code;
    bool trust_this_device = false;
    std::vector<uint8_t> trusted_device_v2_token;

    // Optional 32-byte host Ed25519 public key for cryptographic peer identity &
    // WebRTC DTLS fingerprint authentication.
    std::vector<uint8_t> expected_server_ed25519_pk;

    ClientMode mode = ClientMode::RemoteDesktop;
    scrap::CodecFormat preferred_codec = scrap::CodecFormat::VP9;
    hbb::ImageQuality quality = hbb::ImageQuality::Balanced;
    int32_t custom_fps = 30;
    uint64_t connect_timeout_ms = 10'000;

    ClientCallbacks callbacks;
};

struct ClientConnectResult {
    bool success = false;
    std::string error;
    bool two_fa_required = false;
    bool enable_trusted_devices = false;
    hbb::PeerInfo peer_info;
    std::vector<uint8_t> issued_trusted_device_v2_token;
    uint32_t negotiated_kx_version = 0;
    std::string verified_remote_dtls_fp;
};

// Saves BGRA framebuffer to PNG (via Cairo) or PPM image file.
bool save_bgra_as_png(const std::filesystem::path& path, uint32_t width, uint32_t height,
                      const std::vector<uint8_t>& bgra);
bool save_bgra_as_ppm(const std::filesystem::path& path, uint32_t width, uint32_t height,
                      const std::vector<uint8_t>& bgra);

// Client-side Opus audio decoder & playback ring buffer (src/client/audio_handler.rs).
class ClientAudioHandler {
public:
    ClientAudioHandler();
    ~ClientAudioHandler();

    void configure(uint32_t sample_rate, uint32_t channels);
    std::vector<float> decode_packet(const uint8_t* data, size_t len);
    uint32_t sample_rate() const;
    uint32_t channels() const;
    uint64_t frames_decoded() const;
    double last_rms() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Active RustDesk client session over TCP, WebSocket, WebRTC, or Relay.
class RustDeskClient {
public:
    RustDeskClient();
    ~RustDeskClient();

    RustDeskClient(const RustDeskClient&) = delete;
    RustDeskClient& operator=(const RustDeskClient&) = delete;

    // Connects over Direct TCP (Kx v1 encrypted).
    ClientConnectResult connect_tcp(const std::string& host_port,
                                    const ClientConnectOptions& opts);

    // Connects over WebSocket ws:// or wss:// (Kx v1 encrypted).
    ClientConnectResult connect_ws(const std::string& ws_url,
                                   const ClientConnectOptions& opts);

    // Connects over WebRTC (DTLS 1.2 over UDP with Ed25519 DTLS fingerprint binding).
    // `exchange_sdp` receives the client's local offer endpoint and returns the server's answer.
    ClientConnectResult connect_webrtc(
        const std::function<std::string(const std::string& offer_endpoint)>& exchange_sdp,
        const ClientConnectOptions& opts, const std::string& bind_ip = "127.0.0.1");

    // Performs full handshake + login + starts background io_loop on any established Stream.
    ClientConnectResult connect_stream(hbb_common::Stream stream,
                                       const ClientConnectOptions& opts);

    // Happy Eyeballs multi-transport race (TCP / WS / WebRTC / Relay) then handshake + login.
    ClientConnectResult connect_raced(const std::vector<TransportCandidate>& candidates,
                                      const ClientConnectOptions& opts,
                                      uint64_t race_timeout_ms = 8000);

    void disconnect(const std::string& reason = {});
    bool is_connected() const;

    // Low-level thread-safe send.
    bool send_message(const hbb::Message& msg);

    // Input controls.
    bool send_mouse_move(int32_t x, int32_t y);
    bool send_mouse_button(int32_t button_mask, bool down, int32_t x = 0, int32_t y = 0);
    bool send_mouse_scroll(int32_t dx, int32_t dy);
    bool send_key_char(uint32_t ch, bool down, bool press = false);
    bool send_key_control(hbb::ControlKey key, bool down, bool press = false);

    // Clipboard, chat, display, quality, privacy, virtual display.
    bool send_clipboard_text(const std::string& text, bool compress_large = true);
    bool send_clipboard(const hbb::Clipboard& cb);
    bool send_chat(const std::string& text);
    bool switch_display(int32_t display_idx);
    bool refresh_video();
    bool send_option(const hbb::OptionMessage& opt);
    bool toggle_privacy_mode(bool on, const std::string& impl_key = {});
    bool toggle_virtual_display(int32_t display_idx, bool on);
    bool send_test_delay();

    // Screenshot & WebM session recording.
    bool request_screenshot(int32_t display_idx, const std::string& sid);
    bool start_recording(const std::filesystem::path& filepath);
    void stop_recording();
    bool is_recording() const;

    // Synchronous / helper file-transfer actions.
    std::optional<hbb::FileDirectory> read_remote_dir(const std::string& path,
                                                      bool include_hidden = false,
                                                      uint64_t timeout_ms = 5000);
    bool create_remote_dir(int32_t job_id, const std::string& path);
    bool remove_remote_file(int32_t job_id, const std::string& path);
    bool rename_remote_file(int32_t job_id, const std::string& path, const std::string& new_name);
    bool download_remote_file(int32_t job_id, const std::string& remote_path,
                              const std::filesystem::path& local_dest_file,
                              uint64_t timeout_ms = 10'000);
    bool upload_local_file(int32_t job_id, const std::filesystem::path& local_file,
                           const std::string& remote_dest_dir, uint64_t timeout_ms = 10'000);

    // Interactive POSIX remote terminal actions.
    bool open_terminal(int32_t terminal_id, uint32_t rows = 24, uint32_t cols = 80);
    bool send_terminal_input(int32_t terminal_id, const std::string& input);
    bool resize_terminal(int32_t terminal_id, uint32_t rows, uint32_t cols);
    bool close_terminal(int32_t terminal_id);

    // Multiplexed port-forward channel actions.
    bool open_port_forward(int32_t channel_id, const std::string& host, int32_t port,
                           uint32_t window = 256 * 1024);
    bool send_port_forward_data(int32_t channel_id, const std::vector<uint8_t>& data);
    bool close_port_forward(int32_t channel_id);

    // Voice call, Cliprdr, Elevation, and Plugin signaling.
    bool send_voice_call_request(bool connect);
    bool send_cliprdr(const hbb::Cliprdr& cr);
    bool send_elevation_request(bool direct, const std::string& username = {},
                                const std::string& password = {});
    bool send_plugin_request(const std::string& plugin_id,
                             const std::vector<uint8_t>& content);

    // Live state inspection.
    hbb::PeerInfo peer_info() const;
    std::optional<DecodedFrame> latest_frame() const;
    std::optional<hbb::CursorData> current_cursor() const;
    size_t cursor_cache_size() const;
    uint64_t cursor_cache_hits() const;
    uint64_t cursor_cache_misses() const;
    QualityStats quality_stats() const;
    std::vector<uint8_t> issued_trusted_device_token() const;
    uint32_t negotiated_kx_version() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk::client
