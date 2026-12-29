// SPDX-License-Identifier: AGPL-3.0-only
// server.cpp — C++20 implementation of modern src/server/mod.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/server/server.hpp>

#include <hbb_common/webrtc.hpp>

#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace rustdesk::server {

struct RustDeskServer::Impl {
    ServerStartOptions opts;
    DisplayService display;
    VideoService video;
    AudioService audio;
    InputService input;
    ClipboardService clipboard;
    PrinterService printer;
    TerminalService terminal;
    LoginFailureChecker login_checker;
    privacy_mode::PrivacyModeManager privacy;
    VirtualDisplayManager virtual_display;
    CameraService camera;
    ServerRecordingService recorder;
    SwitchSidesCoordinator switch_sides;
    VoiceCallManager voice_call;
    ElevationManager elevation;
    PluginRegistry plugins;
    ClipboardFileBridge clip_bridge;
    std::shared_ptr<ServerContext> ctx;

    std::atomic<bool> running{false};
    std::atomic<int32_t> next_conn_id{1};

    std::optional<hbb_common::TcpListener> tcp_listener;
    std::optional<hbb_common::WsListener> ws_listener;
    std::unique_ptr<rendezvous::RendezvousMediator> mediator;

    std::thread tcp_accept_thread;
    std::thread ws_accept_thread;

    mutable std::mutex conns_mu;
    std::unordered_map<int32_t, std::shared_ptr<ServerConnection>> active_conns;
    std::vector<std::thread> worker_threads;

    explicit Impl(ServerStartOptions options)
        : opts(std::move(options)),
          video(opts.custom_frame_source),
          privacy(std::make_shared<privacy_mode::InMemoryPrivacyBackend>(true)),
          camera(opts.custom_camera_source),
          recorder(opts.recording_policy) {
        input.set_dry_run(opts.input_dry_run);
        ctx = std::make_shared<ServerContext>();
        ctx->auth = opts.auth;
        ctx->display = &display;
        ctx->video = &video;
        ctx->audio = &audio;
        ctx->input = &input;
        ctx->clipboard = &clipboard;
        ctx->printer = &printer;
        ctx->terminal = &terminal;
        ctx->login_checker = &login_checker;
        ctx->privacy = &privacy;
        ctx->virtual_display = &virtual_display;
        ctx->camera = &camera;
        ctx->recorder = &recorder;
        ctx->switch_sides = &switch_sides;
        ctx->voice_call = &voice_call;
        ctx->elevation = &elevation;
        ctx->plugins = &plugins;
        ctx->clip_bridge = &clip_bridge;
        ctx->trusted_scope = trusted_devices::sha256_bytes(
            reinterpret_cast<const uint8_t*>(opts.auth.id.data()), opts.auth.id.size());
        ctx->trusted_grants.revoke(ctx->trusted_scope);

        clip_bridge.set_sender([this](int32_t cid, const hbb::Message& m) {
            std::shared_ptr<ServerConnection> conn;
            {
                std::lock_guard<std::mutex> lk(conns_mu);
                auto it = active_conns.find(cid);
                if (it != active_conns.end()) conn = it->second;
            }
            return conn ? conn->send_message(m) : false;
        });
    }

    int32_t spawn_connection(hbb_common::Stream stream) {
        const int32_t cid = next_conn_id.fetch_add(1, std::memory_order_acq_rel);
        auto conn = std::make_shared<ServerConnection>(cid, std::move(stream), ctx);
        std::lock_guard<std::mutex> lk(conns_mu);
        active_conns[cid] = conn;
        worker_threads.emplace_back([this, cid, conn]() {
            (void)conn->run();
            std::lock_guard<std::mutex> ulk(conns_mu);
            active_conns.erase(cid);
        });
        return cid;
    }
};

RustDeskServer::RustDeskServer(ServerStartOptions opts)
    : impl_(std::make_unique<Impl>(std::move(opts))) {}

RustDeskServer::~RustDeskServer() { stop(); }

bool RustDeskServer::start() {
    if (impl_->running.exchange(true, std::memory_order_acq_rel)) return true;

    try {
        if (!impl_->opts.tcp_bind_addr.empty()) {
            const auto addr = hbb_common::to_socket_addr(impl_->opts.tcp_bind_addr);
            auto listener = hbb_common::TcpListener::bind(addr, /*reuse=*/true);
            if (!listener.has_value()) {
                stop();
                return false;
            }
            impl_->tcp_listener = std::move(listener);
            impl_->tcp_accept_thread = std::thread([this]() {
                while (impl_->running.load(std::memory_order_acquire)) {
                    try {
                        auto accepted = impl_->tcp_listener->accept(100);
                        if (accepted.has_value()) {
                            (void)impl_->spawn_connection(
                                hbb_common::Stream::from(std::move(*accepted)));
                        }
                    } catch (...) {
                        if (!impl_->running.load(std::memory_order_acquire)) break;
                    }
                }
            });
        }

        if (!impl_->opts.ws_bind_addr.empty()) {
            auto listener = hbb_common::WsListener::bind(impl_->opts.ws_bind_addr);
            if (!listener.has_value()) {
                stop();
                return false;
            }
            impl_->ws_listener = std::move(listener);
            impl_->ws_accept_thread = std::thread([this]() {
                while (impl_->running.load(std::memory_order_acquire)) {
                    try {
                        auto accepted = impl_->ws_listener->accept(100);
                        if (accepted.has_value()) {
                            (void)impl_->spawn_connection(
                                hbb_common::Stream::from_ws(std::move(*accepted)));
                        }
                    } catch (...) {
                        if (!impl_->running.load(std::memory_order_acquire)) break;
                    }
                }
            });
        }

        if (impl_->opts.rendezvous_cfg.has_value()) {
            impl_->mediator =
                std::make_unique<rendezvous::RendezvousMediator>(*impl_->opts.rendezvous_cfg);
            impl_->mediator->set_relay_handler([this](const hbb::RequestRelay& req) {
                if (req.relay_server().empty()) return;
                try {
                    auto tcp = hbb_common::connect_tcp_target(req.relay_server(), 5000);
                    hbb::RendezvousMessage rm;
                    *rm.mutable_request_relay() = req;
                    (void)tcp.send(rm);
                    (void)impl_->spawn_connection(hbb_common::Stream::from(std::move(tcp)));
                } catch (...) {
                }
            });
            (void)impl_->mediator->start();
        }

        if (impl_->opts.auto_start_video_pump) {
            impl_->video.start();
        }
        return true;
    } catch (...) {
        stop();
        return false;
    }
}

void RustDeskServer::stop() {
    if (!impl_->running.exchange(false, std::memory_order_acq_rel)) return;
    impl_->video.stop();
    impl_->camera.stop();
    impl_->recorder.stop_all();
    if (impl_->mediator) {
        impl_->mediator->stop();
        impl_->mediator.reset();
    }

    // Close all active sessions first so worker threads unblock.
    {
        std::lock_guard<std::mutex> lk(impl_->conns_mu);
        for (auto& [cid, conn] : impl_->active_conns) {
            conn->close("Server shutting down");
        }
    }

    if (impl_->tcp_accept_thread.joinable()) impl_->tcp_accept_thread.join();
    if (impl_->ws_accept_thread.joinable()) impl_->ws_accept_thread.join();
    impl_->tcp_listener.reset();
    impl_->ws_listener.reset();

    std::vector<std::thread> workers;
    {
        std::lock_guard<std::mutex> lk(impl_->conns_mu);
        workers.swap(impl_->worker_threads);
    }
    for (auto& t : workers) {
        if (t.joinable()) t.join();
    }
    impl_->terminal.close_all();
}

bool RustDeskServer::is_running() const {
    return impl_->running.load(std::memory_order_acquire);
}

std::optional<hbb_common::ResolvedAddr> RustDeskServer::tcp_listen_addr() const {
    if (!impl_->tcp_listener.has_value()) return std::nullopt;
    return impl_->tcp_listener->local_addr();
}

std::optional<hbb_common::ResolvedAddr> RustDeskServer::ws_listen_addr() const {
    if (!impl_->ws_listener.has_value()) return std::nullopt;
    return impl_->ws_listener->local_addr();
}

std::string RustDeskServer::accept_webrtc_offer(const std::string& offer_endpoint,
                                                const std::string& bind_ip) {
    hbb_common::WebRtcOptions wopts;
    wopts.role = hbb_common::WebRtcRole::Answerer;
    wopts.bind_ip = bind_ip;
    wopts.bind_port = 0;
    wopts.gather_stun = false;
    auto rtc = hbb_common::WebRTCStream::create(wopts);
    const std::string answer = rtc.local_endpoint();
    rtc.set_remote_endpoint(offer_endpoint);

    std::lock_guard<std::mutex> lk(impl_->conns_mu);
    impl_->worker_threads.emplace_back([this, rtc = std::move(rtc)]() mutable {
        if (!rtc.wait_connected(10'000)) {
            rtc.close();
            return;
        }
        const int32_t cid = impl_->next_conn_id.fetch_add(1, std::memory_order_acq_rel);
        auto conn = std::make_shared<ServerConnection>(
            cid, hbb_common::Stream::from_webrtc(std::move(rtc)), impl_->ctx);
        {
            std::lock_guard<std::mutex> clk(impl_->conns_mu);
            impl_->active_conns[cid] = conn;
        }
        (void)conn->run();
        {
            std::lock_guard<std::mutex> clk(impl_->conns_mu);
            impl_->active_conns.erase(cid);
        }
    });
    return answer;
}

int32_t RustDeskServer::accept_stream(hbb_common::Stream stream) {
    return impl_->spawn_connection(std::move(stream));
}

std::vector<SessionSnapshot> RustDeskServer::active_connections() const {
    std::lock_guard<std::mutex> lk(impl_->conns_mu);
    std::vector<SessionSnapshot> out;
    out.reserve(impl_->active_conns.size());
    for (const auto& [cid, conn] : impl_->active_conns) {
        out.push_back(conn->snapshot());
    }
    return out;
}

bool RustDeskServer::send_message(int32_t conn_id, const hbb::Message& msg) {
    std::shared_ptr<ServerConnection> conn;
    {
        std::lock_guard<std::mutex> lk(impl_->conns_mu);
        auto it = impl_->active_conns.find(conn_id);
        if (it != impl_->active_conns.end()) conn = it->second;
    }
    return conn ? conn->send_message(msg) : false;
}

bool RustDeskServer::send_chat(int32_t conn_id, const std::string& text) {
    std::shared_ptr<ServerConnection> conn;
    {
        std::lock_guard<std::mutex> lk(impl_->conns_mu);
        auto it = impl_->active_conns.find(conn_id);
        if (it != impl_->active_conns.end()) conn = it->second;
    }
    return conn ? conn->send_chat(text) : false;
}

bool RustDeskServer::set_permission(int32_t conn_id, hbb::PermissionInfo::Permission perm,
                                    bool enabled) {
    std::shared_ptr<ServerConnection> conn;
    {
        std::lock_guard<std::mutex> lk(impl_->conns_mu);
        auto it = impl_->active_conns.find(conn_id);
        if (it != impl_->active_conns.end()) conn = it->second;
    }
    if (!conn) return false;
    conn->set_permission(perm, enabled);
    return true;
}

bool RustDeskServer::disconnect(int32_t conn_id, const std::string& reason) {
    std::shared_ptr<ServerConnection> conn;
    {
        std::lock_guard<std::mutex> lk(impl_->conns_mu);
        auto it = impl_->active_conns.find(conn_id);
        if (it != impl_->active_conns.end()) conn = it->second;
    }
    if (!conn) return false;
    conn->close(reason);
    return true;
}

DisplayService& RustDeskServer::display_service() { return impl_->display; }
VideoService& RustDeskServer::video_service() { return impl_->video; }
AudioService& RustDeskServer::audio_service() { return impl_->audio; }
InputService& RustDeskServer::input_service() { return impl_->input; }
ClipboardService& RustDeskServer::clipboard_service() { return impl_->clipboard; }
PrinterService& RustDeskServer::printer_service() { return impl_->printer; }
TerminalService& RustDeskServer::terminal_service() { return impl_->terminal; }
LoginFailureChecker& RustDeskServer::login_checker() { return impl_->login_checker; }
privacy_mode::PrivacyModeManager& RustDeskServer::privacy_manager() { return impl_->privacy; }
VirtualDisplayManager& RustDeskServer::virtual_display_manager() { return impl_->virtual_display; }
CameraService& RustDeskServer::camera_service() { return impl_->camera; }
ServerRecordingService& RustDeskServer::recording_service() { return impl_->recorder; }
SwitchSidesCoordinator& RustDeskServer::switch_sides() { return impl_->switch_sides; }
VoiceCallManager& RustDeskServer::voice_call_manager() { return impl_->voice_call; }
ElevationManager& RustDeskServer::elevation_manager() { return impl_->elevation; }
PluginRegistry& RustDeskServer::plugin_registry() { return impl_->plugins; }
ClipboardFileBridge& RustDeskServer::clipboard_file_bridge() { return impl_->clip_bridge; }
ServerContext& RustDeskServer::context() { return *impl_->ctx; }

}  // namespace rustdesk::server
