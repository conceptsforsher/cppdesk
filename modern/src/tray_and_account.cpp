// SPDX-License-Identifier: AGPL-3.0-only
// tray_and_account.cpp — C++20 implementation of TrayController, Account/Audit
// HTTP client, PluginRegistry, and Linux XRandR multi-monitor mode manager.
#include <rustdesk/tray_and_account.hpp>

#include <hbb_common/config_ext.hpp>
#include <hbb_common/json.hpp>
#include <hbb_common/lib.hpp>

#ifdef __linux__
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#endif

#include <atomic>
#include <cmath>
#include <mutex>

namespace rustdesk {

// --- TrayController ----------------------------------------------------------

struct TrayController::Impl {
    std::string app_name;
    mutable std::mutex mu;
    std::string id_label = "---";
    bool service_running = false;
    std::atomic<bool> running{false};
    TrayCallbacks cb;
};

TrayController::TrayController(std::string app_name) : impl_(std::make_unique<Impl>()) {
    impl_->app_name = std::move(app_name);
}

TrayController::~TrayController() { stop(); }

void TrayController::set_callbacks(TrayCallbacks cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->cb = std::move(cb);
}

void TrayController::set_id_label(const std::string& id) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->id_label = id;
}

void TrayController::set_service_running(bool running) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->service_running = running;
}

bool TrayController::start() {
    impl_->running.store(true, std::memory_order_release);
    return true;
}

void TrayController::stop() { impl_->running.store(false, std::memory_order_release); }

bool TrayController::is_running() const {
    return impl_->running.load(std::memory_order_acquire);
}

std::vector<std::string> TrayController::menu_items() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return {
        impl_->app_name + " (ID: " + impl_->id_label + ")",
        "Open Main Window",
        impl_->service_running ? "Stop Service" : "Start Service",
        "Settings",
        "Quit",
    };
}

// --- AuditEvent & AccountAndAuditClient --------------------------------------

std::string AuditEvent::to_json() const {
    const char* kind_str = "conn_open";
    switch (kind) {
        case AuditEventKind::ConnectionOpen: kind_str = "conn_open"; break;
        case AuditEventKind::ConnectionClose: kind_str = "conn_close"; break;
        case AuditEventKind::FileTransfer: kind_str = "file"; break;
        case AuditEventKind::Alarm: kind_str = "alarm"; break;
        case AuditEventKind::TerminalOpen: kind_str = "terminal"; break;
    }
    hbb_common::json::Object obj{
        {"action", kind_str},
        {"id", id},
        {"uuid", uuid},
        {"peer_id", peer_id},
        {"ip", peer_ip},
        {"session_id", session_id},
        {"info", detail},
        {"timestamp", timestamp_ms},
    };
    return hbb_common::json::dump(hbb_common::json::Value(std::move(obj)));
}

AccountAndAuditClient::AccountAndAuditClient(std::string api_server, std::string access_token)
    : api_server_(std::move(api_server)), access_token_(std::move(access_token)) {}

void AccountAndAuditClient::set_api_server(std::string url) {
    std::lock_guard<std::mutex> lk(mu_);
    api_server_ = std::move(url);
}

void AccountAndAuditClient::set_access_token(std::string token) {
    std::lock_guard<std::mutex> lk(mu_);
    access_token_ = std::move(token);
}

bool AccountAndAuditClient::is_logged_in() const {
    std::lock_guard<std::mutex> lk(mu_);
    return !access_token_.empty();
}

void AccountAndAuditClient::logout() {
    std::lock_guard<std::mutex> lk(mu_);
    access_token_.clear();
}

void AccountAndAuditClient::record_audit(AuditEvent evt) {
    if (evt.timestamp_ms == 0) evt.timestamp_ms = hbb_common::get_time();
    std::lock_guard<std::mutex> lk(mu_);
    pending_.push_back(std::move(evt));
}

std::vector<AuditEvent> AccountAndAuditClient::pending_audits() const {
    std::lock_guard<std::mutex> lk(mu_);
    return pending_;
}

size_t AccountAndAuditClient::flush_audits_http() {
    std::vector<AuditEvent> batch;
    std::string url;
    std::string token;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (api_server_.empty() || pending_.empty()) return 0;
        url = api_server_;
        if (!url.empty() && url.back() == '/') url.pop_back();
        url += "/api/audit/conn";
        token = access_token_;
        batch.swap(pending_);
    }

    size_t sent = 0;
    std::vector<AuditEvent> failed;
    for (const auto& ev : batch) {
        try {
            std::map<std::string, std::string> headers;
            headers["Content-Type"] = "application/json";
            if (!token.empty()) headers["Authorization"] = "Bearer " + token;
            hbbs_http::HttpClientOptions opts;
            opts.timeout_secs = 3;
            const auto resp = hbbs_http::request("POST", url, ev.to_json(), headers, opts);
            if (resp.is_success()) {
                ++sent;
            } else {
                failed.push_back(ev);
            }
        } catch (...) {
            failed.push_back(ev);
        }
    }
    if (!failed.empty()) {
        std::lock_guard<std::mutex> lk(mu_);
        pending_.insert(pending_.begin(), failed.begin(), failed.end());
    }
    return sent;
}

bool AccountAndAuditClient::apply_ab_sync_json(const std::string& raw_json) {
    if (raw_json.empty()) return false;
    try {
        (void)hbb_common::json::parse(raw_json);
        hbb_common::Ab::store(raw_json);
        return true;
    } catch (...) {
        return false;
    }
}

bool AccountAndAuditClient::apply_group_sync_json(const std::string& raw_json) {
    if (raw_json.empty()) return false;
    try {
        (void)hbb_common::json::parse(raw_json);
        hbb_common::Group::store(raw_json);
        return true;
    } catch (...) {
        return false;
    }
}

// --- PluginRegistry ----------------------------------------------------------

bool PluginRegistry::register_plugin(PluginDescriptor desc, Handler handler) {
    if (desc.id.empty() || !handler) return false;
    const std::string key = desc.id;
    std::lock_guard<std::mutex> lk(mu_);
    plugins_[key] = std::make_pair(std::move(desc), std::move(handler));
    return true;
}

bool PluginRegistry::unregister_plugin(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    return plugins_.erase(id) > 0;
}

bool PluginRegistry::set_enabled(const std::string& id, bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = plugins_.find(id);
    if (it == plugins_.end()) return false;
    it->second.first.enabled = enabled;
    return true;
}

std::vector<PluginDescriptor> PluginRegistry::list_plugins() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<PluginDescriptor> out;
    out.reserve(plugins_.size());
    for (const auto& [id, pair] : plugins_) out.push_back(pair.first);
    return out;
}

std::pair<std::optional<std::vector<uint8_t>>, std::optional<hbb::PluginFailure>>
PluginRegistry::dispatch(const hbb::PluginRequest& req) const {
    Handler handler;
    PluginDescriptor desc;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = plugins_.find(req.id());
        if (it == plugins_.end()) {
            hbb::PluginFailure fail;
            fail.set_id(req.id());
            fail.set_msg("Plugin not installed");
            return {std::nullopt, fail};
        }
        desc = it->second.first;
        if (!desc.enabled) {
            hbb::PluginFailure fail;
            fail.set_id(req.id());
            fail.set_name(desc.name);
            fail.set_msg("Plugin is disabled");
            return {std::nullopt, fail};
        }
        handler = it->second.second;
    }

    const std::vector<uint8_t> in(req.content().begin(), req.content().end());
    try {
        auto [ok, out] = handler(in);
        if (!ok) {
            hbb::PluginFailure fail;
            fail.set_id(desc.id);
            fail.set_name(desc.name);
            fail.set_msg("Plugin handler returned error");
            return {std::nullopt, fail};
        }
        return {std::move(out), std::nullopt};
    } catch (const std::exception& e) {
        hbb::PluginFailure fail;
        fail.set_id(desc.id);
        fail.set_name(desc.name);
        fail.set_msg(e.what());
        return {std::nullopt, fail};
    }
}

// --- Linux XRandR Multi-Monitor Resolution Manager ---------------------------

namespace platform {

std::vector<DisplayModeInfo> query_display_modes(int32_t display_idx) {
    std::vector<DisplayModeInfo> out;
#ifdef __linux__
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) return out;
    Window root = DefaultRootWindow(dpy);
    XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
    if (res) {
        int active_idx = 0;
        for (int i = 0; i < res->noutput; ++i) {
            XRROutputInfo* oi = XRRGetOutputInfo(dpy, res, res->outputs[i]);
            if (!oi) continue;
            if (oi->connection == RR_Connected && oi->crtc != None) {
                if (active_idx == display_idx) {
                    XRRCrtcInfo* ci = XRRGetCrtcInfo(dpy, res, oi->crtc);
                    RRMode cur_mode = ci ? ci->mode : None;
                    for (int m = 0; m < oi->nmode; ++m) {
                        const RRMode mid = oi->modes[m];
                        for (int k = 0; k < res->nmode; ++k) {
                            if (res->modes[k].id == mid) {
                                const auto& mi = res->modes[k];
                                DisplayModeInfo dmi;
                                dmi.width = mi.width;
                                dmi.height = mi.height;
                                const double denom =
                                    static_cast<double>(mi.hTotal) * static_cast<double>(mi.vTotal);
                                dmi.refresh_hz =
                                    denom > 0.0 ? (static_cast<double>(mi.dotClock) / denom) : 60.0;
                                dmi.current = (mid == cur_mode);
                                out.push_back(dmi);
                                break;
                            }
                        }
                    }
                    if (ci) XRRFreeCrtcInfo(ci);
                    XRRFreeOutputInfo(oi);
                    break;
                }
                ++active_idx;
            }
            XRRFreeOutputInfo(oi);
        }
        XRRFreeScreenResources(res);
    }
    XCloseDisplay(dpy);
#else
    (void)display_idx;
#endif
    return out;
}

bool change_display_resolution(int32_t display_idx, uint32_t width, uint32_t height,
                               std::string* err_out) {
#ifdef __linux__
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        if (err_out) *err_out = "No X11 display";
        return false;
    }
    Window root = DefaultRootWindow(dpy);
    XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
    bool ok = false;
    if (res) {
        int active_idx = 0;
        for (int i = 0; i < res->noutput && !ok; ++i) {
            XRROutputInfo* oi = XRRGetOutputInfo(dpy, res, res->outputs[i]);
            if (!oi) continue;
            if (oi->connection == RR_Connected && oi->crtc != None) {
                if (active_idx == display_idx) {
                    XRRCrtcInfo* ci = XRRGetCrtcInfo(dpy, res, oi->crtc);
                    RRMode target_mode = None;
                    for (int m = 0; m < oi->nmode; ++m) {
                        for (int k = 0; k < res->nmode; ++k) {
                            if (res->modes[k].id == oi->modes[m] && res->modes[k].width == width &&
                                res->modes[k].height == height) {
                                target_mode = res->modes[k].id;
                                break;
                            }
                        }
                        if (target_mode != None) break;
                    }
                    if (ci && target_mode != None) {
                        const Status st = XRRSetCrtcConfig(dpy, res, oi->crtc, CurrentTime, ci->x,
                                                           ci->y, target_mode, ci->rotation,
                                                           ci->outputs, ci->noutput);
                        ok = (st == RRSetConfigSuccess);
                        if (!ok && err_out) *err_out = "XRRSetCrtcConfig failed";
                    } else if (err_out) {
                        *err_out = "Requested resolution not supported by output";
                    }
                    if (ci) XRRFreeCrtcInfo(ci);
                    XRRFreeOutputInfo(oi);
                    break;
                }
                ++active_idx;
            }
            XRRFreeOutputInfo(oi);
        }
        XRRFreeScreenResources(res);
    }
    XCloseDisplay(dpy);
    return ok;
#else
    (void)display_idx;
    (void)width;
    (void)height;
    if (err_out) *err_out = "Unsupported platform";
    return false;
#endif
}

}  // namespace platform

}  // namespace rustdesk
