// SPDX-License-Identifier: AGPL-3.0-only
// privacy_mode.cpp — C++20 implementation of modern src/privacy_mode/
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/privacy_mode.hpp>

#if defined(__linux__)
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#endif

#include <cstdlib>
#include <mutex>

namespace rustdesk::privacy_mode {

// --- LinuxX11PrivacyBackend --------------------------------------------------

LinuxX11PrivacyBackend::LinuxX11PrivacyBackend(std::string display_name)
    : display_name_(std::move(display_name)) {}

LinuxX11PrivacyBackend::~LinuxX11PrivacyBackend() {
    if (active_) {
        std::string ignored;
        (void)turn_off(0, ignored);
    }
}

bool LinuxX11PrivacyBackend::is_supported() const {
#if defined(__linux__)
    const char* disp = display_name_.empty() ? std::getenv("DISPLAY") : display_name_.c_str();
    if (!disp || !*disp) return false;
    Display* dpy = XOpenDisplay(disp);
    if (!dpy) return false;
    int event_base = 0, error_base = 0;
    const bool ok = XRRQueryExtension(dpy, &event_base, &error_base) != 0;
    XCloseDisplay(dpy);
    return ok;
#else
    return false;
#endif
}

bool LinuxX11PrivacyBackend::turn_on(int32_t /*conn_id*/, std::string& err_out) {
#if defined(__linux__)
    const char* disp = display_name_.empty() ? std::getenv("DISPLAY") : display_name_.c_str();
    if (!disp || !*disp) {
        err_out = "DISPLAY is not set";
        return false;
    }
    Display* dpy = XOpenDisplay(disp);
    if (!dpy) {
        err_out = "failed to open X11 display";
        return false;
    }
    saved_gammas_.clear();
    Window root = DefaultRootWindow(dpy);
    XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
    if (res) {
        for (int i = 0; i < res->ncrtc; ++i) {
            const RRCrtc crtc = res->crtcs[i];
            const int gamma_sz = XRRGetCrtcGammaSize(dpy, crtc);
            if (gamma_sz <= 0) continue;
            XRRCrtcGamma* orig = XRRGetCrtcGamma(dpy, crtc);
            if (orig) {
                SavedOutput so;
                so.crtc = static_cast<uint64_t>(crtc);
                so.red.assign(orig->red, orig->red + gamma_sz);
                so.green.assign(orig->green, orig->green + gamma_sz);
                so.blue.assign(orig->blue, orig->blue + gamma_sz);
                saved_gammas_.push_back(std::move(so));
                XRRFreeGamma(orig);
            }
            XRRCrtcGamma* zero = XRRAllocGamma(gamma_sz);
            if (zero) {
                std::fill(zero->red, zero->red + gamma_sz, static_cast<unsigned short>(0));
                std::fill(zero->green, zero->green + gamma_sz, static_cast<unsigned short>(0));
                std::fill(zero->blue, zero->blue + gamma_sz, static_cast<unsigned short>(0));
                XRRSetCrtcGamma(dpy, crtc, zero);
                XRRFreeGamma(zero);
            }
        }
        XRRFreeScreenResources(res);
    }
    XFlush(dpy);
    XCloseDisplay(dpy);
    active_ = true;
    return true;
#else
    err_out = "X11 privacy backend is Linux-only";
    return false;
#endif
}

bool LinuxX11PrivacyBackend::turn_off(int32_t /*conn_id*/, std::string& err_out) {
#if defined(__linux__)
    const char* disp = display_name_.empty() ? std::getenv("DISPLAY") : display_name_.c_str();
    if (disp && *disp) {
        Display* dpy = XOpenDisplay(disp);
        if (dpy) {
            for (const auto& so : saved_gammas_) {
                const int sz = static_cast<int>(so.red.size());
                if (sz <= 0) continue;
                XRRCrtcGamma* restore = XRRAllocGamma(sz);
                if (restore) {
                    std::copy(so.red.begin(), so.red.end(), restore->red);
                    std::copy(so.green.begin(), so.green.end(), restore->green);
                    std::copy(so.blue.begin(), so.blue.end(), restore->blue);
                    XRRSetCrtcGamma(dpy, static_cast<RRCrtc>(so.crtc), restore);
                    XRRFreeGamma(restore);
                }
            }
            XFlush(dpy);
            XCloseDisplay(dpy);
        }
    }
    saved_gammas_.clear();
    active_ = false;
    input_blocked_ = false;
    (void)err_out;
    return true;
#else
    active_ = false;
    (void)err_out;
    return true;
#endif
}

bool LinuxX11PrivacyBackend::block_local_input(bool block) {
    input_blocked_ = block;
    return true;
}

// --- InMemoryPrivacyBackend --------------------------------------------------

bool InMemoryPrivacyBackend::turn_on(int32_t conn_id, std::string& err_out) {
    if (!supported_) {
        err_out = "privacy mode unsupported on this device";
        return false;
    }
    active_ = true;
    owner_conn_id_ = conn_id;
    input_blocked_ = true;
    return true;
}

bool InMemoryPrivacyBackend::turn_off(int32_t /*conn_id*/, std::string& /*err_out*/) {
    active_ = false;
    owner_conn_id_ = 0;
    input_blocked_ = false;
    return true;
}

// --- PrivacyModeManager ------------------------------------------------------

struct PrivacyModeManager::Impl {
    mutable std::mutex mu;
    std::shared_ptr<PrivacyBackend> backend;
    bool active = false;
    int32_t owner_conn_id = 0;
    std::string active_impl;
    std::string last_error;
    std::function<void(const PrivacyModeStatus&)> callback;

    PrivacyModeStatus snapshot_locked() const {
        PrivacyModeStatus st;
        st.supported = backend && backend->is_supported();
        st.active = active;
        st.owner_conn_id = owner_conn_id;
        st.active_impl = active_impl;
        st.last_error = last_error;
        return st;
    }
};

PrivacyModeManager& PrivacyModeManager::instance() {
    static PrivacyModeManager mgr;
    return mgr;
}

PrivacyModeManager::PrivacyModeManager(std::shared_ptr<PrivacyBackend> backend)
    : impl_(std::make_unique<Impl>()) {
    if (backend) {
        impl_->backend = std::move(backend);
    } else {
#if defined(__linux__)
        auto x11 = std::make_shared<LinuxX11PrivacyBackend>();
        if (x11->is_supported()) {
            impl_->backend = std::move(x11);
        } else {
            impl_->backend = std::make_shared<InMemoryPrivacyBackend>(false);
        }
#else
        impl_->backend = std::make_shared<InMemoryPrivacyBackend>(false);
#endif
    }
}

PrivacyModeManager::~PrivacyModeManager() {
    emergency_restore_all();
}

void PrivacyModeManager::set_backend(std::shared_ptr<PrivacyBackend> backend) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->backend = std::move(backend);
    impl_->active = false;
    impl_->owner_conn_id = 0;
    impl_->active_impl.clear();
    impl_->last_error.clear();
}

std::vector<std::string> PrivacyModeManager::supported_impls() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->backend && impl_->backend->is_supported()) {
        return {impl_->backend->impl_key()};
    }
    return {};
}

PrivacyModeState PrivacyModeManager::state_for(int32_t conn_id) const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->active) return PrivacyModeState::Off;
    return (impl_->owner_conn_id == conn_id) ? PrivacyModeState::OnByMe
                                             : PrivacyModeState::OnByOther;
}

PrivacyModeStatus PrivacyModeManager::status() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->snapshot_locked();
}

bool PrivacyModeManager::turn_on(int32_t conn_id, const std::string& impl_key,
                                 std::string& err_out) {
    std::function<void(const PrivacyModeStatus&)> cb;
    PrivacyModeStatus snap;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (!impl_->backend || !impl_->backend->is_supported()) {
            err_out = "Privacy mode is not supported on this host";
            impl_->last_error = err_out;
            return false;
        }
        if (impl_->active && impl_->owner_conn_id != conn_id) {
            err_out = "Privacy mode is already enabled by another connection";
            impl_->last_error = err_out;
            return false;
        }
        if (impl_->active && impl_->owner_conn_id == conn_id) {
            return true;
        }
        if (!impl_key.empty() && impl_key != impl_->backend->impl_key()) {
            err_out = "Requested privacy mode implementation unavailable: " + impl_key;
            impl_->last_error = err_out;
            return false;
        }
        if (!impl_->backend->turn_on(conn_id, err_out)) {
            impl_->last_error = err_out;
            return false;
        }
        (void)impl_->backend->block_local_input(true);
        impl_->active = true;
        impl_->owner_conn_id = conn_id;
        impl_->active_impl = impl_->backend->impl_key();
        impl_->last_error.clear();
        snap = impl_->snapshot_locked();
        cb = impl_->callback;
    }
    if (cb) cb(snap);
    return true;
}

bool PrivacyModeManager::turn_off(int32_t conn_id, bool force) {
    std::function<void(const PrivacyModeStatus&)> cb;
    PrivacyModeStatus snap;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (!impl_->active) return true;
        if (!force && impl_->owner_conn_id != conn_id) {
            return false;
        }
        std::string err;
        if (impl_->backend) {
            (void)impl_->backend->block_local_input(false);
            (void)impl_->backend->turn_off(conn_id, err);
        }
        impl_->active = false;
        impl_->owner_conn_id = 0;
        impl_->active_impl.clear();
        snap = impl_->snapshot_locked();
        cb = impl_->callback;
    }
    if (cb) cb(snap);
    return true;
}

void PrivacyModeManager::on_connection_closed(int32_t conn_id) {
    (void)turn_off(conn_id, /*force=*/false);
}

void PrivacyModeManager::emergency_restore_all() {
    (void)turn_off(0, /*force=*/true);
}

void PrivacyModeManager::set_state_callback(std::function<void(const PrivacyModeStatus&)> cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->callback = std::move(cb);
}

// --- ScopedPrivacyMode -------------------------------------------------------

ScopedPrivacyMode::ScopedPrivacyMode(PrivacyModeManager& mgr, int32_t conn_id)
    : mgr_(mgr), conn_id_(conn_id) {}

ScopedPrivacyMode::~ScopedPrivacyMode() { disable(); }

bool ScopedPrivacyMode::enable(const std::string& impl_key, std::string& err_out) {
    if (enabled_) return true;
    if (mgr_.turn_on(conn_id_, impl_key, err_out)) {
        enabled_ = true;
        return true;
    }
    return false;
}

void ScopedPrivacyMode::disable() {
    if (enabled_) {
        (void)mgr_.turn_off(conn_id_, false);
        enabled_ = false;
    }
}

}  // namespace rustdesk::privacy_mode
