// SPDX-License-Identifier: AGPL-3.0-only
// platform.hpp — C++20 translation of modern src/platform/{mod,linux,windows,macos,
// delegate,mobile_wheel}.rs (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rustdesk::platform {

struct CursorPosition {
    int32_t x = 0;
    int32_t y = 0;
};

struct CursorImageData {
    uint64_t id = 0;          // XXH3-64 content hash (matching upstream common.rs cursor_content_id)
    int32_t hotx = 0;
    int32_t hoty = 0;
    int32_t width = 0;
    int32_t height = 0;
    std::vector<uint8_t> rgba;  // width * height * 4 RGBA bytes
};

struct DisplayServerInfo {
    bool is_wayland = false;
    bool is_x11 = false;
    bool is_root = false;
    std::string display_env;
    std::string wayland_display_env;
    std::string session_type;
    std::string desktop_env;
    std::string active_user;
    std::string hostname;
    std::string os_name;
};

// Computes 64-bit XXH3 content hash of RGBA cursor pixels (uses libxxhash).
uint64_t cursor_content_id(const uint8_t* rgba, size_t len, int32_t width, int32_t height,
                           int32_t hotx, int32_t hoty);

// Queries current display server & user session info.
DisplayServerInfo query_display_server_info();

// Live X11 / platform cursor position query (returns nullopt if display unavailable).
std::optional<CursorPosition> get_cursor_pos();

// Live X11 XFixes cursor shape + RGBA bitmap capture (returns nullopt if unavailable).
std::optional<CursorImageData> get_cursor_data();

// Queries active username, hostname, and OS platform tag ("Linux" / "Windows" / "Mac OS").
std::string get_active_username();
std::string get_hostname();
std::string get_platform_name();
bool is_wayland_session();
bool is_installed_daemon();

// Verifies a local OS username + password via Linux PAM (`libpam`).
// Returns true iff PAM authentication succeeds.
bool verify_os_password(const std::string& username, const std::string& password,
                        std::string* err_out = nullptr);

// Locks the local desktop session (loginctl / xdg-screensaver / platform API).
bool lock_screen();

// Toggles blank wallpaper during remote session (stores/restores desktop wallpaper setting).
bool toggle_blank_wallpaper(bool blank);

// Mobile/touch smooth scroll wheel accumulator (src/platform/mobile_wheel.rs).
class WheelAccumulator {
public:
    // Accumulates fractional scroll delta and returns integer scroll ticks to emit.
    std::pair<int32_t, int32_t> accumulate(double dx, double dy);
    void reset();

private:
    double acc_x_ = 0.0;
    double acc_y_ = 0.0;
};

}  // namespace rustdesk::platform
