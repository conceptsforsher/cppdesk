// SPDX-License-Identifier: AGPL-3.0-only
// tray_and_account.hpp — C++20 translation of modern src/tray.rs,
// src/hbbs_http/{account,record_upload,sync}, src/plugin/, and
// src/platform/linux_desktop (XRandR display mode management & systemd/logind).
#pragma once

#include <message.pb.h>
#include <rustdesk/hbbs_http.hpp>
#include <systray/systray.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk {

// --- System Tray Service (src/tray.rs) ---------------------------------------

struct TrayCallbacks {
    std::function<void()> on_open_main;
    std::function<void()> on_toggle_service;
    std::function<void()> on_open_settings;
    std::function<void()> on_quit;
};

class TrayController {
public:
    explicit TrayController(std::string app_name = "CppDesk");
    ~TrayController();

    void set_callbacks(TrayCallbacks cb);
    void set_id_label(const std::string& id);
    void set_service_running(bool running);
    bool start();
    void stop();
    bool is_running() const;

    // Builds menu item descriptors (testable even in headless environments).
    std::vector<std::string> menu_items() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- Audit Event Poster & Account Sync (src/hbbs_http/account.rs) ------------

enum class AuditEventKind {
    ConnectionOpen,
    ConnectionClose,
    FileTransfer,
    Alarm,
    TerminalOpen,
};

struct AuditEvent {
    AuditEventKind kind = AuditEventKind::ConnectionOpen;
    std::string id;
    std::string uuid;
    std::string peer_id;
    std::string peer_ip;
    std::string session_id;
    std::string detail;
    int64_t timestamp_ms = 0;

    std::string to_json() const;
};

class AccountAndAuditClient {
public:
    explicit AccountAndAuditClient(std::string api_server = {}, std::string access_token = {});

    void set_api_server(std::string url);
    void set_access_token(std::string token);
    bool is_logged_in() const;
    void logout();

    // Formats & queues audit events (flushing via hbbs_http when api_server is configured).
    void record_audit(AuditEvent evt);
    std::vector<AuditEvent> pending_audits() const;
    size_t flush_audits_http();

    // Syncs Address Book & Device Groups JSON payloads into local Ab/Group caches.
    bool apply_ab_sync_json(const std::string& raw_json);
    bool apply_group_sync_json(const std::string& raw_json);

private:
    mutable std::mutex mu_;
    std::string api_server_;
    std::string access_token_;
    std::vector<AuditEvent> pending_;
};

// --- Plugin Registry & Request Dispatcher (src/plugin/) ----------------------

struct PluginDescriptor {
    std::string id;
    std::string name;
    std::string version;
    std::string description;
    bool enabled = true;
};

class PluginRegistry {
public:
    using Handler =
        std::function<std::pair<bool, std::vector<uint8_t>>(const std::vector<uint8_t>& content)>;

    bool register_plugin(PluginDescriptor desc, Handler handler);
    bool unregister_plugin(const std::string& id);
    bool set_enabled(const std::string& id, bool enabled);
    std::vector<PluginDescriptor> list_plugins() const;

    // Dispatches protobuf hbb::PluginRequest; returns response bytes or hbb::PluginFailure.
    std::pair<std::optional<std::vector<uint8_t>>, std::optional<hbb::PluginFailure>>
    dispatch(const hbb::PluginRequest& req) const;

private:
    mutable std::mutex mu_;
    std::unordered_map<std::string, std::pair<PluginDescriptor, Handler>> plugins_;
};

// --- Linux XRandR Multi-Monitor Resolution Manager ---------------------------

namespace platform {

struct DisplayModeInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    double refresh_hz = 60.0;
    bool current = false;
};

// Queries supported resolutions for `display_idx` via live X11 XRandR (empty if headless).
std::vector<DisplayModeInfo> query_display_modes(int32_t display_idx = 0);

// Attempts to switch `display_idx` to `(width, height)` via XRandR.
bool change_display_resolution(int32_t display_idx, uint32_t width, uint32_t height,
                               std::string* err_out = nullptr);

}  // namespace platform

}  // namespace rustdesk
