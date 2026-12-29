// SPDX-License-Identifier: AGPL-3.0-only
// macos.cpp — Native macOS platform implementation of modern src/platform/macos.rs
// (rustdesk@8cf2266, v1.5.5) compiled on Apple targets.
#if defined(__APPLE__)
#include <rustdesk/platform.hpp>
#include <rustdesk/platform_desktop.hpp>

#include <ApplicationServices/ApplicationServices.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <unistd.h>
#include <xxhash.h>

#include <cstdlib>
#include <cstring>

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
    if (const char* u = std::getenv("USER"); u && *u) return u;
    if (struct passwd* pw = ::getpwuid(::geteuid()); pw && pw->pw_name) return pw->pw_name;
    return "user";
}

std::string get_hostname() {
    char buf[256]{};
    if (::gethostname(buf, sizeof(buf) - 1) == 0 && buf[0] != '\0') return buf;
    return "mac-host";
}

std::string get_platform_name() { return "Mac OS"; }
std::string get_display_server() { return "Quartz"; }
bool is_wayland() { return false; }

std::optional<CursorPos> get_cursor_pos() {
    CGEventRef ev = CGEventCreate(nullptr);
    if (!ev) return std::nullopt;
    const CGPoint pt = CGEventGetLocation(ev);
    CFRelease(ev);
    return CursorPos{static_cast<int32_t>(pt.x), static_cast<int32_t>(pt.y)};
}

std::optional<CursorImage> get_cursor_data() { return std::nullopt; }

bool verify_os_password(const std::string& /*username*/, const std::string& /*password*/) {
    return false;
}

bool lock_screen() { return false; }
bool is_root() { return ::geteuid() == 0; }
std::string detect_desktop_environment() { return "Aqua"; }
std::string get_os_pretty_name() { return "macOS"; }

}  // namespace rustdesk::platform
#endif
