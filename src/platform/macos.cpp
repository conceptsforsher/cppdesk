// macos.cpp — translation of src/platform/macos.rs (CoreGraphics / Accessibility / launchctl).
#include <rustdesk/platform.hpp>

#if defined(__APPLE__)

#include <rustdesk/common.hpp>
#include <rustdesk/process.hpp>

#include <ApplicationServices/ApplicationServices.h>

#include <atomic>
#include <chrono>
#include <signal.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern "C" {
int CGSCurrentCursorSeed(void);
}

namespace rustdesk::platform {
namespace {

std::atomic<int> g_latest_seed{0};
std::atomic<bool> g_mac_service_running{false};

std::string get_active_user_flag(const std::string& flag) {
    try {
        const auto out = process::output("ls", {flag, "/dev/console"});
        std::istringstream iss(out.stdout_data);
        std::string a, b, user;
        if (iss >> a >> b >> user) {
            return user;
        }
    } catch (...) {
    }
    return "";
}

}  // namespace

bool is_process_trusted(bool prompt) {
    const void* keys[] = {kAXTrustedCheckOptionPrompt};
    const void* vals[] = {prompt ? kCFBooleanTrue : kCFBooleanFalse};
    CFDictionaryRef opts = CFDictionaryCreate(
        kCFAllocatorDefault, keys, vals, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    const bool trusted = AXIsProcessTrustedWithOptions(opts) != 0;
    if (opts) CFRelease(opts);
    return trusted;
}

bool is_can_screen_recording(bool /*prompt*/) {
    CFArrayRef list =
        CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    if (!list) return false;
    const CFIndex n = CFArrayGetCount(list);
    const pid_t me = ::getpid();
    bool can = false;
    for (CFIndex i = 0; i < n; ++i) {
        auto dict = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list, i));
        if (!dict) continue;
        if (!CFDictionaryContainsKey(dict, kCGWindowName)) continue;
        auto pid_num = static_cast<CFNumberRef>(CFDictionaryGetValue(dict, kCGWindowOwnerPID));
        int pid = 0;
        if (pid_num && CFNumberGetValue(pid_num, kCFNumberIntType, &pid) && pid != me) {
            can = true;
            break;
        }
    }
    CFRelease(list);
    return can;
}

std::optional<std::pair<int32_t, int32_t>> get_cursor_pos() {
    CGEventRef e = CGEventCreate(nullptr);
    if (!e) return std::nullopt;
    const CGPoint pt = CGEventGetLocation(e);
    CFRelease(e);
    return std::make_pair(static_cast<int32_t>(pt.x), static_cast<int32_t>(pt.y));
}

std::optional<uint64_t> get_cursor() {
    const int seed = CGSCurrentCursorSeed();
    if (seed == g_latest_seed.load()) {
        return std::nullopt;
    }
    g_latest_seed.store(seed);
    return static_cast<uint64_t>(seed);
}

void reset_input_cache() { g_latest_seed.store(0); }

hbb::CursorData get_cursor_data(uint64_t hcursor) {
    hbb::CursorData cd;
    cd.set_id(hcursor);
    return cd;
}

std::string get_active_username() { return get_active_user_flag("-l"); }
std::string get_active_userid() { return get_active_user_flag("-n"); }
bool is_prelogin() { return get_active_userid() == "0"; }
bool is_root() { return rustdesk::username() == "root"; }

std::optional<intptr_t> run_as_user(const std::string& arg) {
    const std::string uid = get_active_userid();
    const std::string exe = process::current_exe();
    return process::spawn("launchctl", {"asuser", uid, exe, arg});
}

void lock_screen() {
    try {
        (void)process::output(
            "/System/Library/CoreServices/Menu Extras/User.menu/Contents/Resources/CGSession",
            {"-suspend"});
    } catch (...) {
    }
}

void request_stop_os_service() { g_mac_service_running.store(false); }

void start_os_service() {
    g_mac_service_running.store(true);
    std::string uid;
    std::optional<pid_t> server_pid;
    while (g_mac_service_running.load()) {
        const std::string tmp = get_active_userid();
        bool start_new = false;
        if (tmp != uid && !tmp.empty()) {
            uid = tmp;
            if (server_pid) {
                ::kill(*server_pid, SIGKILL);
            }
        }
        if (server_pid) {
            int st = 0;
            if (::waitpid(*server_pid, &st, WNOHANG) != 0) {
                server_pid.reset();
                start_new = true;
            }
        } else {
            start_new = true;
        }
        if (start_new && g_mac_service_running.load()) {
            try {
                server_pid = static_cast<pid_t>(rustdesk::run_me({"--server"}));
            } catch (...) {
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kServiceIntervalMs));
    }
    if (server_pid) {
        ::kill(*server_pid, SIGKILL);
        int st = 0;
        ::waitpid(*server_pid, &st, 0);
    }
}

void toggle_privacy_mode(bool /*v*/) {}
void block_input(bool /*v*/) {}
bool is_installed() { return true; }
std::string get_display_server() { return "quartz"; }
bool is_active(const std::string&) { return true; }
std::string get_value_of_seat0(size_t) { return ""; }
bool get_cm() { return false; }
std::string get_display() { return ""; }
bool is_login_wayland() { return false; }
bool is_login_wayland_file(const std::string&) { return false; }
void fix_login_wayland() {}
std::string get_display_manager() { return ""; }
std::vector<std::pair<std::string, std::string>> get_pa_sources() { return {}; }
std::string get_pa_monitor() { return ""; }
std::string get_pa_source_name(const std::string&) { return ""; }

}  // namespace rustdesk::platform
#endif
