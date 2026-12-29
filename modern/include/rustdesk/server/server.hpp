// SPDX-License-Identifier: AGPL-3.0-only
// server.hpp — C++20 translation of modern src/server/mod.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Multi-transport RustDesk host server coordinating Direct TCP, WebSocket,
// WebRTC (DTLS 1.2 + Ed25519 fingerprint binding), Relay/RendezvousMediator,
// Connection Manager controls, and all host services.
#pragma once

#include <hbb_common/stream.hpp>
#include <hbb_common/tcp.hpp>
#include <hbb_common/websocket.hpp>
#include <rustdesk/rendezvous_mediator.hpp>
#include <rustdesk/server/connection.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::server {

struct ServerStartOptions {
    ServerAuthConfig auth;
    std::string tcp_bind_addr = "127.0.0.1:0";  // empty = disable direct TCP listener
    std::string ws_bind_addr;                   // empty = disable direct WS listener
    std::optional<rendezvous::MediatorConfig> rendezvous_cfg;
    FrameSourceFn custom_frame_source;  // optional synthetic frame source for headless/CI tests
    CameraFrameSourceFn custom_camera_source;  // optional synthetic camera source for CI
    RecordingPolicy recording_policy;
    bool input_dry_run = false;         // true = do not move host cursor/keyboard
    bool auto_start_video_pump = false; // true = run background video capture pump thread
};

class RustDeskServer {
public:
    explicit RustDeskServer(ServerStartOptions opts);
    ~RustDeskServer();

    RustDeskServer(const RustDeskServer&) = delete;
    RustDeskServer& operator=(const RustDeskServer&) = delete;

    // Starts configured TCP, WebSocket, and Rendezvous listeners.
    bool start();
    void stop();
    bool is_running() const;

    // Bound endpoints (available after start()).
    std::optional<hbb_common::ResolvedAddr> tcp_listen_addr() const;
    std::optional<hbb_common::ResolvedAddr> ws_listen_addr() const;

    // Accepts an incoming WebRTC offer endpoint, spawns an Answerer WebRTCStream +
    // ServerConnection worker thread, and returns the local WebRTC answer endpoint.
    std::string accept_webrtc_offer(const std::string& offer_endpoint,
                                    const std::string& bind_ip = "127.0.0.1");

    // Hands off an already-established transport stream (e.g., from Relay / PunchHole)
    // to a new ServerConnection worker thread and returns its assigned conn_id.
    int32_t accept_stream(hbb_common::Stream stream);

    // Connection Manager inspection & control.
    std::vector<SessionSnapshot> active_connections() const;
    bool send_message(int32_t conn_id, const hbb::Message& msg);
    bool send_chat(int32_t conn_id, const std::string& text);
    bool set_permission(int32_t conn_id, hbb::PermissionInfo::Permission perm, bool enabled);
    bool disconnect(int32_t conn_id, const std::string& reason = {});

    // Access to underlying host services (for audio/video injection, configuration, tests).
    DisplayService& display_service();
    VideoService& video_service();
    AudioService& audio_service();
    InputService& input_service();
    ClipboardService& clipboard_service();
    PrinterService& printer_service();
    TerminalService& terminal_service();
    LoginFailureChecker& login_checker();
    privacy_mode::PrivacyModeManager& privacy_manager();
    VirtualDisplayManager& virtual_display_manager();
    CameraService& camera_service();
    ServerRecordingService& recording_service();
    SwitchSidesCoordinator& switch_sides();
    VoiceCallManager& voice_call_manager();
    ElevationManager& elevation_manager();
    PluginRegistry& plugin_registry();
    ClipboardFileBridge& clipboard_file_bridge();
    ServerContext& context();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk::server
