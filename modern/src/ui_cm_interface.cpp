// SPDX-License-Identifier: AGPL-3.0-only
// ui_cm_interface.cpp — C++20 implementation of modern src/ui_cm_interface.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/ui_cm_interface.hpp>

#include <hbb_common/lib.hpp>

#include <chrono>

namespace rustdesk::ui {

ConnectionManagerModel::ConnectionManagerModel() = default;
ConnectionManagerModel::~ConnectionManagerModel() { disconnect_all(); }

void ConnectionManagerModel::attach_server(server::RustDeskServer* server) {
    std::lock_guard<std::mutex> lk(mu_);
    server_ = server;
}

void ConnectionManagerModel::set_callbacks(CmCallbacks cb) {
    std::lock_guard<std::mutex> lk(mu_);
    callbacks_ = std::move(cb);
}

void ConnectionManagerModel::wire_auth_callbacks(server::ServerAuthConfig& auth,
                                                 uint64_t approval_timeout_ms) {
    auth.on_incoming_approval = [this, approval_timeout_ms](
                                    const server::IncomingSessionInfo& info) -> bool {
        auto gate = std::make_shared<PendingGate>();
        CmClientRecord rec;
        rec.conn_id = info.conn_id;
        rec.peer_id = info.peer_id;
        rec.peer_name = info.peer_name;
        rec.peer_ip = info.peer_ip;
        rec.peer_platform = info.peer_platform;
        rec.kind = info.kind;
        rec.pending_approval = true;
        rec.authorized = false;
        rec.active = true;

        std::function<void(const CmClientRecord&)> on_req;
        {
            std::lock_guard<std::mutex> lk(mu_);
            clients_[info.conn_id] = rec;
            gates_[info.conn_id] = gate;
            on_req = callbacks_.on_incoming_request;
        }
        if (on_req) on_req(rec);

        std::unique_lock<std::mutex> glk(gate->mu);
        const bool decided = gate->cv.wait_for(glk, std::chrono::milliseconds(approval_timeout_ms),
                                               [&]() { return gate->decided; });
        const bool approved = decided && gate->approved;

        {
            std::lock_guard<std::mutex> lk(mu_);
            gates_.erase(info.conn_id);
            auto it = clients_.find(info.conn_id);
            if (it != clients_.end()) {
                it->second.pending_approval = false;
                it->second.authorized = approved;
                it->second.active = approved;
            }
        }
        return approved;
    };

    auth.on_chat_message = [this](int32_t conn_id, const std::string& text) {
        CmChatMessage m{hbb_common::get_time(), false, text};
        std::function<void(int32_t, const CmChatMessage&)> cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            clients_[conn_id].chat_log.push_back(m);
            cb = callbacks_.on_chat_received;
        }
        if (cb) cb(conn_id, m);
    };

    auth.on_session_update = [this](const server::SessionSnapshot& snap) {
        CmClientRecord rec;
        std::function<void(const CmClientRecord&)> on_upd;
        std::function<void(int32_t)> on_disc;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto& c = clients_[snap.conn_id];
            c.conn_id = snap.conn_id;
            if (!snap.peer_id.empty()) c.peer_id = snap.peer_id;
            if (!snap.peer_name.empty()) c.peer_name = snap.peer_name;
            if (!snap.peer_ip.empty()) c.peer_ip = snap.peer_ip;
            c.kind = snap.kind;
            c.authorized = snap.authorized;
            c.active = snap.active;
            c.permissions = snap.permissions;
            rec = c;
            on_upd = callbacks_.on_client_updated;
            on_disc = callbacks_.on_client_disconnected;
        }
        if (snap.active) {
            if (on_upd) on_upd(rec);
        } else {
            if (on_disc) on_disc(snap.conn_id);
        }
    };
}

bool ConnectionManagerModel::accept_client(int32_t conn_id) {
    std::shared_ptr<PendingGate> gate;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gates_.find(conn_id);
        if (it == gates_.end()) return false;
        gate = it->second;
    }
    {
        std::lock_guard<std::mutex> glk(gate->mu);
        gate->decided = true;
        gate->approved = true;
    }
    gate->cv.notify_all();
    return true;
}

bool ConnectionManagerModel::dismiss_client(int32_t conn_id) {
    std::shared_ptr<PendingGate> gate;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gates_.find(conn_id);
        if (it == gates_.end()) return false;
        gate = it->second;
    }
    {
        std::lock_guard<std::mutex> glk(gate->mu);
        gate->decided = true;
        gate->approved = false;
    }
    gate->cv.notify_all();
    return true;
}

bool ConnectionManagerModel::send_chat(int32_t conn_id, const std::string& text) {
    server::RustDeskServer* srv = nullptr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        srv = server_;
    }
    if (!srv || !srv->send_chat(conn_id, text)) return false;
    CmChatMessage m{hbb_common::get_time(), true, text};
    std::function<void(int32_t, const CmChatMessage&)> cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        clients_[conn_id].chat_log.push_back(m);
        cb = callbacks_.on_chat_received;
    }
    if (cb) cb(conn_id, m);
    return true;
}

bool ConnectionManagerModel::set_permission(int32_t conn_id,
                                            hbb::PermissionInfo::Permission perm, bool enabled) {
    server::RustDeskServer* srv = nullptr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        srv = server_;
    }
    if (!srv || !srv->set_permission(conn_id, perm, enabled)) return false;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = clients_.find(conn_id);
    if (it != clients_.end()) {
        auto& p = it->second.permissions;
        switch (perm) {
            case hbb::PermissionInfo::Keyboard: p.keyboard = enabled; break;
            case hbb::PermissionInfo::Clipboard: p.clipboard = enabled; break;
            case hbb::PermissionInfo::Audio: p.audio = enabled; break;
            case hbb::PermissionInfo::File: p.file = enabled; break;
            case hbb::PermissionInfo::Restart: p.restart = enabled; break;
            case hbb::PermissionInfo::Recording: p.recording = enabled; break;
            case hbb::PermissionInfo::BlockInput: p.block_input = enabled; break;
            case hbb::PermissionInfo::PrivacyMode: p.privacy_mode = enabled; break;
            default: break;
        }
    }
    return true;
}

bool ConnectionManagerModel::disconnect_client(int32_t conn_id, const std::string& reason) {
    (void)dismiss_client(conn_id);
    server::RustDeskServer* srv = nullptr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        srv = server_;
    }
    return srv ? srv->disconnect(conn_id, reason) : false;
}

void ConnectionManagerModel::disconnect_all() {
    std::vector<int32_t> ids;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& [cid, rec] : clients_) {
            if (rec.active || rec.pending_approval) ids.push_back(cid);
        }
    }
    for (int32_t cid : ids) (void)disconnect_client(cid);
}

std::vector<CmClientRecord> ConnectionManagerModel::clients() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<CmClientRecord> out;
    out.reserve(clients_.size());
    for (const auto& [cid, rec] : clients_) out.push_back(rec);
    return out;
}

std::optional<CmClientRecord> ConnectionManagerModel::get_client(int32_t conn_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = clients_.find(conn_id);
    if (it == clients_.end()) return std::nullopt;
    return it->second;
}

}  // namespace rustdesk::ui
