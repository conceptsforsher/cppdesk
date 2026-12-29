// SPDX-License-Identifier: AGPL-3.0-only
// ui_cm_interface.hpp — C++20 translation of modern src/ui_cm_interface.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Incoming Connection Manager (CM) controller: manages incoming approval
// prompts (accept / dismiss with timeout), active peer sessions, live
// per-connection permission switches, bidirectional chat history, and
// disconnect controls.
#pragma once

#include <rustdesk/server/server.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::ui {

struct CmChatMessage {
    int64_t timestamp_ms = 0;
    bool from_host = false;
    std::string text;
};

struct CmClientRecord {
    int32_t conn_id = 0;
    std::string peer_id;
    std::string peer_name;
    std::string peer_ip;
    std::string peer_platform;
    server::SessionKind kind = server::SessionKind::RemoteDesktop;
    bool pending_approval = false;
    bool authorized = false;
    bool active = true;
    server::ConnectionPermissions permissions;
    std::vector<CmChatMessage> chat_log;
};

struct CmCallbacks {
    std::function<void(const CmClientRecord&)> on_incoming_request;
    std::function<void(const CmClientRecord&)> on_client_updated;
    std::function<void(int32_t conn_id, const CmChatMessage&)> on_chat_received;
    std::function<void(int32_t conn_id)> on_client_disconnected;
};

class ConnectionManagerModel {
public:
    ConnectionManagerModel();
    ~ConnectionManagerModel();

    void attach_server(server::RustDeskServer* server);
    void set_callbacks(CmCallbacks cb);

    // Produces ServerAuthConfig callbacks wired to this CM model.
    void wire_auth_callbacks(server::ServerAuthConfig& auth, uint64_t approval_timeout_ms = 30'000);

    // UI actions on pending/active incoming clients.
    bool accept_client(int32_t conn_id);
    bool dismiss_client(int32_t conn_id);
    bool send_chat(int32_t conn_id, const std::string& text);
    bool set_permission(int32_t conn_id, hbb::PermissionInfo::Permission perm, bool enabled);
    bool disconnect_client(int32_t conn_id, const std::string& reason = "Disconnected by host");
    void disconnect_all();

    std::vector<CmClientRecord> clients() const;
    std::optional<CmClientRecord> get_client(int32_t conn_id) const;

private:
    struct PendingGate {
        std::mutex mu;
        std::condition_variable cv;
        bool decided = false;
        bool approved = false;
    };

    mutable std::mutex mu_;
    server::RustDeskServer* server_ = nullptr;
    CmCallbacks callbacks_;
    std::unordered_map<int32_t, CmClientRecord> clients_;
    std::unordered_map<int32_t, std::shared_ptr<PendingGate>> gates_;
};

}  // namespace rustdesk::ui
