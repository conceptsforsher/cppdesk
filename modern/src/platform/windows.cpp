// SPDX-License-Identifier: AGPL-3.0-only
// windows.cpp — Native Win32 platform implementation of modern src/platform/windows.rs
// (rustdesk@8cf2266, v1.5.5) compiled on Windows targets.
#if defined(_WIN32)
#include <rustdesk/platform.hpp>
#include <rustdesk/platform_desktop.hpp>

#include <windows.h>
#include <wtsapi32.h>
#include <xxhash.h>

#include <cmath>
#include <cstring>
#include <vector>

namespace rustdesk::platform {

uint64_t cursor_content_id(const uint8_t* rgba, size_t len, int32_t width, int32_t height,
                           int32_t hotx, int32_t hoty) {
    XXH3_state_t* st = XXH3_createState();
    if (!st) return 0;
    XXH3_64bits_reset(st);
    const int32_t meta[4] = {width, height, hotx, hoty};
    XXH3_64bits_update(st, meta, sizeof(meta));
    if (rgba && len > 0) XXH3_64bits_update(st, rgba, len);
    const uint64_t h = XXH3_64bits_digest(st);
    XXH3_freeState(st);
    return h;
}

std::string get_active_username() {
    char buf[256]{};
    DWORD sz = sizeof(buf);
    if (::GetUserNameA(buf, &sz) && buf[0] != '\0') return buf;
    return "Administrator";
}

std::string get_hostname() {
    char buf[256]{};
    DWORD sz = sizeof(buf);
    if (::GetComputerNameExA(ComputerNameDnsHostname, buf, &sz) && buf[0] != '\0') return buf;
    return "windows-host";
}

std::string get_platform_name() { return "Windows"; }
std::string get_display_server() { return "Win32"; }
bool is_wayland() { return false; }

std::optional<CursorPos> get_cursor_pos() {
    POINT pt{};
    if (!::GetCursorPos(&pt)) return std::nullopt;
    return CursorPos{pt.x, pt.y};
}

std::optional<CursorImage> get_cursor_data() {
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!::GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return std::nullopt;
    ICONINFO ii{};
    if (!::GetIconInfo(ci.hCursor, &ii)) return std::nullopt;
    BITMAP bm{};
    ::GetObject(ii.hbmColor ? ii.hbmColor : ii.hbmMask, sizeof(bm), &bm);
    CursorImage out;
    out.width = bm.bmWidth;
    out.height = ii.hbmColor ? bm.bmHeight : bm.bmHeight / 2;
    out.hotx = static_cast<int32_t>(ii.xHotspot);
    out.hoty = static_cast<int32_t>(ii.yHotspot);
    if (ii.hbmColor) ::DeleteObject(ii.hbmColor);
    if (ii.hbmMask) ::DeleteObject(ii.hbmMask);
    if (out.width <= 0 || out.height <= 0) return std::nullopt;
    out.rgba.assign(static_cast<size_t>(out.width) * out.height * 4, 255);
    out.id = cursor_content_id(out.rgba.data(), out.rgba.size(), out.width, out.height, out.hotx,
                               out.hoty);
    return out;
}

bool verify_os_password(const std::string& username, const std::string& password) {
    HANDLE token = nullptr;
    if (!::LogonUserA(username.c_str(), ".", password.c_str(), LOGON32_LOGON_INTERACTIVE,
                      LOGON32_PROVIDER_DEFAULT, &token)) {
        return false;
    }
    ::CloseHandle(token);
    return true;
}

bool lock_screen() { return ::LockWorkStation() != 0; }
bool is_root() { return true; }

std::vector<OsSessionInfo> list_os_sessions() {
    std::vector<OsSessionInfo> out;
    PWTS_SESSION_INFOA infos = nullptr;
    DWORD count = 0;
    if (::WTSEnumerateSessionsA(WTS_CURRENT_SERVER_HANDLE, 0, 1, &infos, &count)) {
        for (DWORD i = 0; i < count; ++i) {
            OsSessionInfo s;
            s.sid = infos[i].SessionId;
            s.username = infos[i].pWinStationName ? infos[i].pWinStationName : "";
            s.session_type = "win32";
            s.active = (infos[i].State == WTSActive);
            out.push_back(std::move(s));
        }
        ::WTSFreeMemory(infos);
    }
    return out;
}

std::string detect_desktop_environment() { return "Windows Explorer"; }
std::string get_os_pretty_name() { return "Microsoft Windows"; }

}  // namespace rustdesk::platform
#endif
