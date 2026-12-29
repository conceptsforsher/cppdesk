// SPDX-License-Identifier: AGPL-3.0-only
// connection.hpp — C++20 translation of modern src/server/connection.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Full per-client server session engine: Ed25519 SignedId + Kx v0/v1 split-key
// & WebRTC DTLS fingerprint handshake, permanent/temp/OS/2FA/TrustedDevice-v2
// authentication with LoginFailureChecker rate limiting, and complete dispatch
// for Video, Audio, Input, Clipboard/Cliprdr, FileTransfer, POSIX Terminal,
// PortForwardChannel, Screenshot, PrivacyMode, VirtualDisplay, Chat, and VoiceCall.
#pragma once

#include <base/fs.hpp>
#include <hbb_common/stream.hpp>
#include <message.pb.h>
#include <rustdesk/auth_2fa.hpp>
#include <rustdesk/privacy_mode.hpp>
#include <rustdesk/server/camera_service.hpp>
#include <rustdesk/server/clipboard_file_service.hpp>
#include <rustdesk/server/login_failure_check.hpp>
#include <rustdesk/server/recording_service.hpp>
#include <rustdesk/server/services.hpp>
#include <rustdesk/server/switch_sides_and_voice.hpp>
#include <rustdesk/server/terminal_service.hpp>
#include <rustdesk/tray_and_account.hpp>
#include <rustdesk/trusted_devices.hpp>
#include <rustdesk/virtual_display_manager.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::server {

enum class ApproveMode {
    Both,
    PasswordOnly,
    ClickOnly,
};

struct ConnectionPermissions {
    bool keyboard = true;
    bool clipboard = true;
    bool audio = true;
    bool file = true;
    bool restart = true;
    bool recording = true;
    bool block_input = true;
    bool privacy_mode = true;
    bool terminal = true;
    bool port_forward = true;
};

enum class SessionKind {
    RemoteDesktop,
    FileTransfer,
    PortForward,
    ViewCamera,
    Terminal,
};

struct IncomingSessionInfo {
    int32_t conn_id = 0;
    std::string peer_id;
    std::string peer_name;
    std::string peer_platform;
    std::string peer_ip;
    std::string peer_version;
    SessionKind kind = SessionKind::RemoteDesktop;
    bool authenticated_by_password = false;
    bool authenticated_by_trusted_device = false;
    bool is_webrtc = false;
    bool is_websocket = false;
};

struct SessionSnapshot {
    int32_t conn_id = 0;
    std::string peer_id;
    std::string peer_name;
    std::string peer_ip;
    SessionKind kind = SessionKind::RemoteDesktop;
    bool active = false;
    bool authorized = false;
    ConnectionPermissions permissions;
    uint64_t messages_rx = 0;
    uint64_t messages_tx = 0;
};

struct ServerAuthConfig {
    std::string id = "100000001";
    std::string version = "1.5.5";
    std::vector<uint8_t> ed25519_pk;  // 32 bytes
    std::vector<uint8_t> ed25519_sk;  // 64 bytes
    std::string salt = "rustdesk-salt";
    std::string temporary_password;
    std::string permanent_password;  // plain or encoded storage
    ApproveMode approve_mode = ApproveMode::Both;
    std::optional<auth_2fa::Totp> totp;
    bool enable_trusted_devices = true;
    bool allow_os_login = false;
    std::vector<std::string> ip_whitelist;
    ConnectionPermissions default_permissions;
    std::string file_root_dir;  // optional sandbox root override for file transfer

    // Optional Connection Manager callbacks.
    std::function<bool(const IncomingSessionInfo&)> on_incoming_approval;
    std::function<void(int32_t conn_id, const std::string& text)> on_chat_message;
    std::function<void(const SessionSnapshot&)> on_session_update;
};

struct ServerContext {
    ServerAuthConfig auth;
    DisplayService* display = nullptr;
    VideoService* video = nullptr;
    AudioService* audio = nullptr;
    InputService* input = nullptr;
    ClipboardService* clipboard = nullptr;
    PrinterService* printer = nullptr;
    TerminalService* terminal = nullptr;
    LoginFailureChecker* login_checker = nullptr;
    privacy_mode::PrivacyModeManager* privacy = nullptr;
    VirtualDisplayManager* virtual_display = nullptr;
    CameraService* camera = nullptr;
    ServerRecordingService* recorder = nullptr;
    SwitchSidesCoordinator* switch_sides = nullptr;
    VoiceCallManager* voice_call = nullptr;
    ElevationManager* elevation = nullptr;
    PluginRegistry* plugins = nullptr;
    ClipboardFileBridge* clip_bridge = nullptr;

    // Shared trusted-device v2 grants (protected by trusted_mu).
    std::mutex trusted_mu;
    trusted_devices::Grants trusted_grants;
    trusted_devices::Digest trusted_scope{};
};

// Computes standard RustDesk password challenge response:
// SHA-256(SHA-256(password || salt) || challenge).
std::vector<uint8_t> compute_password_challenge_response(const std::string& password,
                                                         const std::string& salt,
                                                         const std::string& challenge);

// Computes SHA-256(h1_32_bytes || challenge).
std::vector<uint8_t> compute_h1_challenge_response(const std::array<uint8_t, 32>& h1,
                                                   const std::string& challenge);

// Manages a single authenticated remote peer connection over any hbb_common::Stream
// (direct TCP with Kx v1, WebSocket with Kx v1, or WebRTC DTLS 1.2).
class ServerConnection {
public:
    ServerConnection(int32_t conn_id, hbb_common::Stream stream,
                     std::shared_ptr<ServerContext> ctx);
    ~ServerConnection();

    ServerConnection(const ServerConnection&) = delete;
    ServerConnection& operator=(const ServerConnection&) = delete;

    // Runs the full connection lifecycle (handshake -> auth -> dispatch loop -> cleanup)
    // on the calling thread. Returns true if authentication succeeded.
    bool run();

    // Thread-safe server-to-client message send.
    bool send_message(const hbb::Message& msg);

    // Convenience CM actions.
    bool send_chat(const std::string& text);
    void set_permission(hbb::PermissionInfo::Permission perm, bool enabled);
    void close(const std::string& reason = {});

    int32_t conn_id() const { return conn_id_; }
    SessionSnapshot snapshot() const;

private:
    bool run_handshake();
    bool run_login(const std::string& peer_ip);
    void run_dispatch_loop();
    void handle_message(const hbb::Message& msg);
    void handle_file_action(const hbb::FileAction& fa);
    void handle_terminal_action(const hbb::TerminalAction& ta);
    void handle_port_forward_channel(const hbb::PortForwardChannel& pf);
    void handle_misc(const hbb::Misc& misc);
    void handle_cliprdr(const hbb::Cliprdr& cr);
    void cleanup();

    int32_t conn_id_ = 0;
    hbb_common::Stream stream_;
    std::shared_ptr<ServerContext> ctx_;

    mutable std::mutex send_mu_;
    mutable std::mutex state_mu_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> authorized_{false};
    std::atomic<uint64_t> rx_count_{0};
    std::atomic<uint64_t> tx_count_{0};

    std::string peer_id_;
    std::string peer_name_;
    std::string peer_ip_;
    std::string peer_platform_;
    SessionKind kind_ = SessionKind::RemoteDesktop;
    ConnectionPermissions perms_;
    int32_t current_display_ = 0;
    scrap::CodecFormat codec_ = scrap::CodecFormat::VP9;
    ImageQualityPreset quality_ = ImageQualityPreset::Balanced;
    uint32_t fps_ = 30;
    bool subscribed_video_ = false;
    bool subscribed_audio_ = false;
    bool subscribed_camera_ = false;

    // Active file transfer jobs (keyed by job id).
    std::unordered_map<int32_t, base::fs::TransferJob> write_jobs_;
    std::unordered_map<int32_t, base::fs::TransferJob> read_jobs_;

    // Active server-side TCP port-forward channels (keyed by channel_id).
    struct PortForwardChannelState;
    std::mutex pf_mu_;
    std::unordered_map<int32_t, std::shared_ptr<PortForwardChannelState>> pf_channels_;
};

}  // namespace rustdesk::server
