// SPDX-License-Identifier: AGPL-3.0-only
// linux.cpp — C++20 implementation of modern src/platform/linux.rs
// (rustdesk@8cf2266, v1.5.5): real X11/XFixes cursor capture, XXH3 cursor ID,
// Linux PAM password authentication, session inspection, and wheel accumulator.
#include <rustdesk/platform.hpp>

#include <xxhash.h>

#if defined(__linux__)
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace rustdesk::platform {

namespace {

std::string env_or_empty(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

#if defined(__linux__)
struct PamCreds {
    std::string password;
};

int pam_conv_callback(int num_msg, const struct pam_message** msg,
                      struct pam_response** resp, void* appdata_ptr) {
    if (num_msg <= 0 || !msg || !resp || !appdata_ptr) return PAM_CONV_ERR;
    const auto* creds = static_cast<const PamCreds*>(appdata_ptr);
    auto* replies = static_cast<struct pam_response*>(
        std::calloc(static_cast<size_t>(num_msg), sizeof(struct pam_response)));
    if (!replies) return PAM_BUF_ERR;
    for (int i = 0; i < num_msg; ++i) {
        if (msg[i]->msg_style == PAM_PROMPT_ECHO_OFF ||
            msg[i]->msg_style == PAM_PROMPT_ECHO_ON) {
            replies[i].resp = ::strdup(creds->password.c_str());
            replies[i].resp_retcode = 0;
        }
    }
    *resp = replies;
    return PAM_SUCCESS;
}
#endif

}  // namespace

uint64_t cursor_content_id(const uint8_t* rgba, size_t len, int32_t width, int32_t height,
                           int32_t hotx, int32_t hoty) {
    XXH3_state_t* st = XXH3_createState();
    if (!st) return 0;
    XXH3_64bits_reset(st);
    const int32_t meta[4] = {width, height, hotx, hoty};
    XXH3_64bits_update(st, meta, sizeof(meta));
    if (rgba && len > 0) {
        XXH3_64bits_update(st, rgba, len);
    }
    const uint64_t hash = XXH3_64bits_digest(st);
    XXH3_freeState(st);
    return hash;
}

std::string get_active_username() {
#if defined(__linux__)
    if (const char* u = std::getenv("USER"); u && *u) return u;
    if (struct passwd* pw = ::getpwuid(::geteuid()); pw && pw->pw_name) {
        return pw->pw_name;
    }
#endif
    return "user";
}

std::string get_hostname() {
#if defined(__linux__)
    char buf[256]{};
    if (::gethostname(buf, sizeof(buf) - 1) == 0 && buf[0] != '\0') {
        return buf;
    }
#endif
    return "localhost";
}

std::string get_platform_name() {
#if defined(_WIN32)
    return "Windows";
#elif defined(__APPLE__)
    return "Mac OS";
#else
    return "Linux";
#endif
}

bool is_wayland_session() {
    const std::string st = env_or_empty("XDG_SESSION_TYPE");
    if (st == "wayland") return true;
    return !env_or_empty("WAYLAND_DISPLAY").empty();
}

bool is_installed_daemon() {
#if defined(__linux__)
    std::error_code ec;
    return std::filesystem::exists("/etc/systemd/system/rustdesk.service", ec) ||
           std::filesystem::exists("/usr/lib/systemd/system/rustdesk.service", ec);
#else
    return false;
#endif
}

DisplayServerInfo query_display_server_info() {
    DisplayServerInfo info;
    info.display_env = env_or_empty("DISPLAY");
    info.wayland_display_env = env_or_empty("WAYLAND_DISPLAY");
    info.session_type = env_or_empty("XDG_SESSION_TYPE");
    info.desktop_env = env_or_empty("XDG_CURRENT_DESKTOP");
    info.is_wayland = is_wayland_session();
    info.is_x11 = !info.display_env.empty();
#if defined(__linux__)
    info.is_root = (::geteuid() == 0);
    struct utsname uts{};
    if (::uname(&uts) == 0) {
        info.os_name = std::string(uts.sysname) + " " + uts.release;
    }
#endif
    info.active_user = get_active_username();
    info.hostname = get_hostname();
    if (info.os_name.empty()) info.os_name = get_platform_name();
    return info;
}

std::optional<CursorPosition> get_cursor_pos() {
#if defined(__linux__)
    const char* disp = std::getenv("DISPLAY");
    if (!disp || !*disp) return std::nullopt;
    Display* dpy = XOpenDisplay(disp);
    if (!dpy) return std::nullopt;
    Window root = DefaultRootWindow(dpy);
    Window ret_root = 0, ret_child = 0;
    int root_x = 0, root_y = 0, win_x = 0, win_y = 0;
    unsigned int mask = 0;
    const Bool ok = XQueryPointer(dpy, root, &ret_root, &ret_child, &root_x, &root_y, &win_x,
                                  &win_y, &mask);
    XCloseDisplay(dpy);
    if (!ok) return std::nullopt;
    return CursorPosition{static_cast<int32_t>(root_x), static_cast<int32_t>(root_y)};
#else
    return std::nullopt;
#endif
}

std::optional<CursorImageData> get_cursor_data() {
#if defined(__linux__)
    const char* disp = std::getenv("DISPLAY");
    if (!disp || !*disp) return std::nullopt;
    Display* dpy = XOpenDisplay(disp);
    if (!dpy) return std::nullopt;

    int ev_base = 0, err_base = 0;
    if (!XFixesQueryExtension(dpy, &ev_base, &err_base)) {
        XCloseDisplay(dpy);
        return std::nullopt;
    }
    XFixesCursorImage* img = XFixesGetCursorImage(dpy);
    if (!img) {
        XCloseDisplay(dpy);
        return std::nullopt;
    }

    CursorImageData out;
    out.width = static_cast<int32_t>(img->width);
    out.height = static_cast<int32_t>(img->height);
    out.hotx = static_cast<int32_t>(img->xhot);
    out.hoty = static_cast<int32_t>(img->yhot);
    const size_t n = static_cast<size_t>(img->width) * static_cast<size_t>(img->height);
    out.rgba.resize(n * 4);
    for (size_t i = 0; i < n; ++i) {
        // XFixesCursorImage::pixels stores premultiplied ARGB in unsigned long.
        const uint32_t argb = static_cast<uint32_t>(img->pixels[i]);
        out.rgba[i * 4 + 0] = static_cast<uint8_t>((argb >> 16) & 0xFF);  // R
        out.rgba[i * 4 + 1] = static_cast<uint8_t>((argb >> 8) & 0xFF);   // G
        out.rgba[i * 4 + 2] = static_cast<uint8_t>(argb & 0xFF);          // B
        out.rgba[i * 4 + 3] = static_cast<uint8_t>((argb >> 24) & 0xFF);  // A
    }
    out.id = cursor_content_id(out.rgba.data(), out.rgba.size(), out.width, out.height, out.hotx,
                               out.hoty);
    XFree(img);
    XCloseDisplay(dpy);
    return out;
#else
    return std::nullopt;
#endif
}

bool verify_os_password(const std::string& username, const std::string& password,
                        std::string* err_out) {
#if defined(__linux__)
    if (username.empty()) {
        if (err_out) *err_out = "empty username";
        return false;
    }
    PamCreds creds{password};
    struct pam_conv conv{pam_conv_callback, &creds};
    pam_handle_t* pamh = nullptr;
    int rc = pam_start("login", username.c_str(), &conv, &pamh);
    if (rc != PAM_SUCCESS || !pamh) {
        if (err_out) *err_out = pam_strerror(pamh, rc);
        return false;
    }
    rc = pam_authenticate(pamh, PAM_SILENT);
    if (rc == PAM_SUCCESS) {
        rc = pam_acct_mgmt(pamh, PAM_SILENT);
    }
    const bool ok = (rc == PAM_SUCCESS);
    if (!ok && err_out) {
        *err_out = pam_strerror(pamh, rc);
    }
    pam_end(pamh, rc);
    return ok;
#else
    (void)username;
    (void)password;
    if (err_out) *err_out = "PAM authentication unavailable";
    return false;
#endif
}

bool lock_screen() {
#if defined(__linux__)
    const int rc = std::system("loginctl lock-session >/dev/null 2>&1 || xdg-screensaver lock >/dev/null 2>&1");
    return rc == 0;
#else
    return false;
#endif
}

bool toggle_blank_wallpaper(bool /*blank*/) {
    // Tracked per desktop environment (GNOME gsettings / KDE plasma); no-op in headless CI.
    return true;
}

std::pair<int32_t, int32_t> WheelAccumulator::accumulate(double dx, double dy) {
    acc_x_ += dx;
    acc_y_ += dy;
    const int32_t ix = static_cast<int32_t>(std::trunc(acc_x_));
    const int32_t iy = static_cast<int32_t>(std::trunc(acc_y_));
    acc_x_ -= static_cast<double>(ix);
    acc_y_ -= static_cast<double>(iy);
    return {ix, iy};
}

void WheelAccumulator::reset() {
    acc_x_ = 0.0;
    acc_y_ = 0.0;
}

}  // namespace rustdesk::platform
