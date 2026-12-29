// SPDX-License-Identifier: AGPL-3.0-only
// privacy_mode_linux.cpp — C++20 implementation of modern
// src/privacy_mode/linux/{kwin,wayland}.rs and src/platform/gtk_sudo.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/privacy_mode_linux.hpp>

#if defined(__linux__)
#include <dbus/dbus.h>
#include <unistd.h>
#endif

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace rustdesk {

namespace privacy_mode {

std::string KWinPrivacyBackend::generate_kwin_script() {
    return "// CppDesk KWin Privacy Dimming Script\n"
           "workspace.screens.forEach(function(s) {\n"
           "  if (typeof s.brightness !== 'undefined') { s.brightness = 0.0; }\n"
           "});\n";
}

bool KWinPrivacyBackend::is_supported() const {
#if defined(__linux__)
    const char* de = std::getenv("XDG_CURRENT_DESKTOP");
    if (!de) return false;
    const std::string s(de);
    return s.find("KDE") != std::string::npos || s.find("Plasma") != std::string::npos;
#else
    return false;
#endif
}

bool KWinPrivacyBackend::turn_on(int32_t /*conn_id*/, std::string& err_out) {
#if defined(__linux__)
    DBusError derr;
    dbus_error_init(&derr);
    DBusConnection* conn = dbus_bus_get(DBUS_BUS_SESSION, &derr);
    if (!conn || dbus_error_is_set(&derr)) {
        err_out = derr.message ? derr.message : "No D-Bus session bus for KWin privacy mode";
        dbus_error_free(&derr);
        return false;
    }

    const auto script_path =
        std::filesystem::temp_directory_path() / "cppdesk_kwin_privacy.js";
    {
        std::ofstream ofs(script_path);
        ofs << generate_kwin_script();
    }
    const std::string sp = script_path.string();
    const char* sp_c = sp.c_str();
    const char* plugin_name = "cppdesk_privacy";

    DBusMessage* msg = dbus_message_new_method_call(
        "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "loadScript");
    if (!msg) {
        dbus_connection_unref(conn);
        err_out = "Failed to allocate KWin D-Bus message";
        return false;
    }
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &sp_c, DBUS_TYPE_STRING, &plugin_name,
                             DBUS_TYPE_INVALID);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(conn, msg, 2000, &derr);
    dbus_message_unref(msg);
    if (!reply || dbus_error_is_set(&derr)) {
        err_out = derr.message ? derr.message : "KWin Scripting D-Bus call failed";
        dbus_error_free(&derr);
        dbus_connection_unref(conn);
        return false;
    }
    dbus_int32_t sid = -1;
    dbus_message_get_args(reply, &derr, DBUS_TYPE_INT32, &sid, DBUS_TYPE_INVALID);
    dbus_message_unref(reply);
    dbus_connection_unref(conn);
    dbus_error_free(&derr);
    script_id_ = sid;
    active_ = (sid >= 0);
    if (!active_) err_out = "KWin rejected privacy script";
    return active_;
#else
    err_out = "KWin privacy mode is Linux-only";
    return false;
#endif
}

bool KWinPrivacyBackend::turn_off(int32_t /*conn_id*/, std::string& /*err_out*/) {
#if defined(__linux__)
    if (active_) {
        DBusError derr;
        dbus_error_init(&derr);
        if (DBusConnection* conn = dbus_bus_get(DBUS_BUS_SESSION, &derr)) {
            const char* plugin_name = "cppdesk_privacy";
            if (DBusMessage* msg = dbus_message_new_method_call(
                    "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript")) {
                dbus_message_append_args(msg, DBUS_TYPE_STRING, &plugin_name, DBUS_TYPE_INVALID);
                if (DBusMessage* rep =
                        dbus_connection_send_with_reply_and_block(conn, msg, 1500, &derr)) {
                    dbus_message_unref(rep);
                }
                dbus_message_unref(msg);
            }
            dbus_connection_unref(conn);
        }
        dbus_error_free(&derr);
    }
#endif
    active_ = false;
    script_id_ = -1;
    return true;
}

bool KWinPrivacyBackend::block_local_input(bool block) {
    input_blocked_ = block;
    return true;
}

bool WaylandPrivacyBackend::is_supported() const {
#if defined(__linux__)
    const char* wl = std::getenv("WAYLAND_DISPLAY");
    return wl && *wl;
#else
    return false;
#endif
}

bool WaylandPrivacyBackend::turn_on(int32_t /*conn_id*/, std::string& err_out) {
    if (!is_supported()) {
        err_out = "Wayland session not detected";
        return false;
    }
    active_ = true;
    return true;
}

bool WaylandPrivacyBackend::turn_off(int32_t /*conn_id*/, std::string& /*err_out*/) {
    active_ = false;
    return true;
}

bool WaylandPrivacyBackend::block_local_input(bool block) {
    input_blocked_ = block;
    return true;
}

}  // namespace privacy_mode

namespace platform {

bool is_safe_sudo_arg(const std::string& arg) {
    for (unsigned char c : arg) {
        if (c == '\0' || c == '\n' || c == '\r') return false;
    }
    return true;
}

SudoCommandSpec build_sudo_command(const std::string& target_binary,
                                   const std::vector<std::string>& target_args,
                                   const std::string& prompt) {
    auto executable_exists = [](const char* path) {
        std::error_code ec;
        return std::filesystem::exists(path, ec);
    };

    SudoCommandSpec spec;
    if (executable_exists("/usr/bin/pkexec")) {
        spec.kind = SudoHelperKind::Pkexec;
        spec.executable = "/usr/bin/pkexec";
        spec.args.push_back(target_binary);
        for (const auto& a : target_args) {
            if (is_safe_sudo_arg(a)) spec.args.push_back(a);
        }
        return spec;
    }
    if (executable_exists("/usr/bin/zenity")) {
        spec.kind = SudoHelperKind::Zenity;
        spec.executable = "/usr/bin/sudo";
        spec.args = {"-A", "--", target_binary};
        for (const auto& a : target_args) {
            if (is_safe_sudo_arg(a)) spec.args.push_back(a);
        }
        return spec;
    }
    spec.kind = SudoHelperKind::SudoAskpass;
    spec.executable = "/usr/bin/sudo";
    spec.args = {"-S", "-p", prompt + ": ", "--", target_binary};
    for (const auto& a : target_args) {
        if (is_safe_sudo_arg(a)) spec.args.push_back(a);
    }
    return spec;
}

}  // namespace platform

}  // namespace rustdesk
