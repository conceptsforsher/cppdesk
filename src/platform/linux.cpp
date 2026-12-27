// linux.cpp — src/platform/linux.rs, part 1 (see platform.hpp).
#include <rustdesk/platform.hpp>

#include <rustdesk/common.hpp>
#include <rustdesk/input_service.hpp>
#include <rustdesk/process.hpp>

#include <hbb_common/json.hpp>

#include <pulsectl/pulsectl.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
#undef None
#undef Bool
#undef Status

extern "C" {
using XdoHandle = const void*;
XdoHandle xdo_new(const char* display);
void xdo_free(XdoHandle xdo);
int xdo_get_mouse_location(XdoHandle xdo, int* x, int* y, int* screen_num);
}

namespace rustdesk::platform {
namespace {

bool is_rust_whitespace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\x0B' || c == '\x0C' || c == '\r';
}

// str::split_whitespace().
std::vector<std::string> split_whitespace(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && is_rust_whitespace(s[i])) {
            ++i;
        }
        const size_t start = i;
        while (i < s.size() && !is_rust_whitespace(s[i])) {
            ++i;
        }
        if (i > start) {
            out.push_back(s.substr(start, i - start));
        }
    }
    return out;
}

// str::lines(): split on '\n', drop one trailing '\r' per line, no final
// empty line.
std::vector<std::string> lines(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find('\n', start);
        const bool last = end == std::string::npos;
        if (last) {
            end = s.size();
        }
        std::string line = s.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        out.push_back(std::move(line));
        if (last) {
            break;
        }
        start = end + 1;
    }
    return out;
}

// `Command::new(program).args(args).output()` -> Ok(stdout, lossy) or Err.
std::optional<std::string> command_stdout(const std::string& program,
                                          const std::vector<std::string>& args) {
    try {
        const process::Output out = process::output(program, args);
        return hbb_common::json::from_utf8_lossy(out.stdout_data);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

}  // namespace

std::optional<std::pair<int32_t, int32_t>> get_cursor_pos() {
    thread_local XdoHandle xdo = nullptr;
    thread_local std::string xdo_display;

    const char* env = std::getenv("DISPLAY");
    const std::string cur = (env && env[0] != '\0') ? env : "";
    if (cur.empty()) {
        if (xdo) {
            xdo_free(xdo);
            xdo = nullptr;
            xdo_display.clear();
        }
        return std::nullopt;
    }
    if (!xdo || xdo_display != cur) {
        if (xdo) {
            xdo_free(xdo);
            xdo = nullptr;
        }
        xdo = xdo_new(nullptr);
        xdo_display = cur;
    }
    if (!xdo) {
        return std::nullopt;
    }
    int x = 0;
    int y = 0;
    xdo_get_mouse_location(xdo, &x, &y, nullptr);
    return std::make_pair(static_cast<int32_t>(x), static_cast<int32_t>(y));
}

void reset_input_cache() {}

namespace {

Display* thread_x11_display() {
    thread_local Display* dpy = nullptr;
    thread_local std::string dpy_name;

    const char* env = std::getenv("DISPLAY");
    const std::string cur = (env && env[0] != '\0') ? env : "";
    if (cur.empty()) {
        if (dpy) {
            XCloseDisplay(dpy);
            dpy = nullptr;
            dpy_name.clear();
        }
        return nullptr;
    }
    if (!dpy || dpy_name != cur) {
        if (dpy) {
            XCloseDisplay(dpy);
            dpy = nullptr;
        }
        dpy = XOpenDisplay(nullptr);
        dpy_name = cur;
    }
    return dpy;
}

}  // namespace

std::optional<uint64_t> get_cursor() {
    Display* dpy = thread_x11_display();
    if (!dpy) {
        return std::nullopt;
    }
    XFixesCursorImage* img = XFixesGetCursorImage(dpy);
    if (!img) {
        return std::nullopt;
    }
    const uint64_t serial = static_cast<uint64_t>(img->cursor_serial);
    XFree(img);
    return serial;
}

hbb::CursorData get_cursor_data(uint64_t hcursor) {
    Display* dpy = thread_x11_display();
    if (dpy) {
        XFixesCursorImage* img = XFixesGetCursorImage(dpy);
        if (img) {
            const bool match = (hcursor == static_cast<uint64_t>(img->cursor_serial));
            hbb::CursorData cd;
            if (match) {
                cd.set_hotx(static_cast<int32_t>(img->xhot));
                cd.set_hoty(static_cast<int32_t>(img->yhot));
                cd.set_width(static_cast<int32_t>(img->width));
                cd.set_height(static_cast<int32_t>(img->height));
                cd.set_id(static_cast<uint64_t>(img->cursor_serial));
                const size_t n = static_cast<size_t>(img->width) * static_cast<size_t>(img->height);
                std::string colors(n * 4, '\0');
                for (size_t i = 0; i < n; ++i) {
                    const unsigned long p = img->pixels[i];
                    const uint8_t a = static_cast<uint8_t>((p >> 24) & 0xFFu);
                    const uint8_t r = static_cast<uint8_t>((p >> 16) & 0xFFu);
                    const uint8_t g = static_cast<uint8_t>((p >> 8) & 0xFFu);
                    const uint8_t b = static_cast<uint8_t>(p & 0xFFu);
                    if (a == 0) {
                        continue;
                    }
                    colors[i * 4 + 0] = static_cast<char>(r);
                    colors[i * 4 + 1] = static_cast<char>(g);
                    colors[i * 4 + 2] = static_cast<char>(b);
                    colors[i * 4 + 3] = static_cast<char>(a);
                }
                cd.set_colors(std::move(colors));
            }
            XFree(img);
            if (match) {
                return cd;
            }
        }
    }
    throw std::runtime_error("Failed to get cursor image of " + std::to_string(hcursor));
}

std::string get_active_userid() {
    return get_value_of_seat0(1);
}

bool is_active(const std::string& sid) {
    if (const auto out = command_stdout("loginctl", {"show-session", "-p", "State", sid})) {
        // Substring test, verbatim: "State=inactive" contains "active" too.
        return out->find("active") != std::string::npos;
    }
    return false;
}

std::string get_value_of_seat0(size_t i) {
    if (const auto out = command_stdout("loginctl", {})) {
        for (const std::string& line : lines(*out)) {
            if (line.find("seat0") != std::string::npos) {
                const auto fields = split_whitespace(line);
                if (!fields.empty()) {
                    if (is_active(fields[0])) {
                        if (i < fields.size()) {
                            return fields[i];
                        }
                    }
                }
            }
        }
    }
    return "";
}

std::string get_display_server() {
    const std::string session = get_value_of_seat0(0);
    if (auto out = command_stdout("loginctl", {"show-session", "-p", "Type", session})) {
        std::string s = *out;
        // .replace("Type=", "") — every occurrence.
        size_t pos = 0;
        while ((pos = s.find("Type=", pos)) != std::string::npos) {
            s.erase(pos, 5);
        }
        while (!s.empty() && is_rust_whitespace(s.back())) {
            s.pop_back();  // trim_end()
        }
        return s;
    }
    return "";
}

std::string get_active_username() {
    return get_value_of_seat0(2);
}

bool is_prelogin() {
    const size_t n = get_active_userid().size();
    return n < 4 && n > 1;
}

bool is_root() {
    return rustdesk::username() == "root";
}

std::optional<intptr_t> run_as_user(const std::string& arg) {
    const std::string uid = get_active_userid();
    const std::string cmd = process::current_exe();  // `?`: throws
    // cmd.to_str().unwrap_or(""): a non-UTF-8 path becomes "".
    const std::string exe = hbb_common::json::is_valid_utf8(cmd) ? cmd : "";
    const intptr_t task = process::spawn(
        "sudo", {"XDG_RUNTIME_DIR=/run/user/" + uid, "-u", get_active_username(), exe, arg});
    return task;
}

void lock_screen() {
    std::thread([] {
        hbb::KeyEvent evt;
        evt.set_down(true);
        evt.add_modifiers(hbb::Meta);
        evt.set_chr('l');
        input_service::handle_key(evt);
        evt.set_down(false);
        input_service::handle_key(evt);
    }).detach();
}

void toggle_privacy_mode(bool /*v*/) {
    // https://unix.stackexchange.com/questions/17170/disable-keyboard-mouse-input-on-unix-under-x
}

void block_input(bool /*v*/) {
    //
}

bool is_installed() {
    return true;
}

std::vector<std::pair<std::string, std::string>> get_pa_sources() {
    std::vector<std::pair<std::string, std::string>> out;
    try {
        auto ctrl = pulsectl::SourceController::create();
        for (const auto& dev : ctrl.list_devices()) {
            out.emplace_back(dev.name.value_or(""), dev.description.value_or(""));
        }
    } catch (const std::exception&) {
        // Нет активного сервера PulseAudio — возвращаем пустой список (log::error parity).
    }
    return out;
}

std::string get_pa_monitor() {
    for (const auto& [name, desc] : get_pa_sources()) {
        (void)desc;
        if (name.find("monitor") != std::string::npos) {
            return name;
        }
    }
    return "";
}

std::string get_pa_source_name(const std::string& desc) {
    for (const auto& [name, d] : get_pa_sources()) {
        if (d == desc) {
            return name;
        }
    }
    return "";
}

namespace {

std::atomic<bool> g_service_running{false};

void os_service_signal_handler(int /*sig*/) {
    g_service_running.store(false, std::memory_order_seq_cst);
}

std::string read_file_to_string(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "";
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace

void request_stop_os_service() {
    g_service_running.store(false, std::memory_order_seq_cst);
}

bool get_cm() {
    std::string exe;
    try {
        exe = process::current_exe();
    } catch (const std::exception&) {
        exe.clear();
    }
    const std::string needle = exe + " --cm";
    if (const auto out = command_stdout("ps", {"aux"})) {
        for (const std::string& line : lines(*out)) {
            if (line.find(needle) != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

std::string get_display() {
    const std::string user = get_active_username();
    if (const auto out = command_stdout("w", {user})) {
        for (const std::string& line : lines(*out)) {
            const auto fields = split_whitespace(line);
            if (fields.size() >= 3 && fields[1] == fields[2] && !fields[2].empty() &&
                fields[2][0] == ':') {
                return fields[2];
            }
        }
    }
    // Фоллбек для пользователя gdm (ls -l /tmp/.X11-unix/).
    if (const auto out = command_stdout("ls", {"-l", "/tmp/.X11-unix/"})) {
        for (const std::string& line : lines(*out)) {
            const auto fields = split_whitespace(line);
            if (fields.size() >= 3 && fields[2] == user) {
                const std::string& last = fields.back();
                if (!last.empty() && last[0] == 'X') {
                    std::string disp = last;
                    for (char& c : disp) {
                        if (c == 'X') c = ':';
                    }
                    return disp;
                }
            }
        }
    }
    return "";
}

bool is_login_wayland_file(const std::string& conf_path) {
    const std::string contents = read_file_to_string(conf_path);
    return contents.find("#WaylandEnable=false") != std::string::npos;
}

bool is_login_wayland() {
    return is_login_wayland_file("/etc/gdm3/custom.conf");
}

void fix_login_wayland() {
    (void)command_stdout("pkexec", {"sed", "-i", "s/#WaylandEnable=false/WaylandEnable=false/g",
                                    "/etc/gdm3/custom.conf"});
}

std::string get_display_manager() {
    const std::string contents = read_file_to_string("/etc/X11/default-display-manager");
    if (!contents.empty()) {
        std::string trimmed = contents;
        while (!trimmed.empty() && is_rust_whitespace(trimmed.back())) {
            trimmed.pop_back();
        }
        const size_t slash = trimmed.rfind('/');
        if (slash != std::string::npos && slash + 1 < trimmed.size()) {
            return trimmed.substr(slash + 1);
        }
        if (!trimmed.empty()) {
            return trimmed;
        }
    }
    return "gdm3";
}

void start_os_service() {
    g_service_running.store(true, std::memory_order_seq_cst);
    std::signal(SIGINT, os_service_signal_handler);
    std::signal(SIGTERM, os_service_signal_handler);

    std::string uid;
    std::optional<pid_t> server_pid;
    bool cm0 = false;
    auto last_restart = std::chrono::steady_clock::now();

    auto kill_server = [&]() {
        if (server_pid) {
            ::kill(*server_pid, SIGKILL);
            int st = 0;
            ::waitpid(*server_pid, &st, WNOHANG);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            last_restart = std::chrono::steady_clock::now();
        }
    };

    while (g_service_running.load(std::memory_order_seq_cst)) {
        const bool cm = get_cm();
        const std::string tmp = get_active_userid();
        bool start_new = false;
        const auto elapsed_s = std::chrono::duration_cast<std::chrono::seconds>(
                                   std::chrono::steady_clock::now() - last_restart)
                                   .count();
        if (tmp != uid && !tmp.empty()) {
            uid = tmp;
            const std::string xauth = "/run/user/" + uid + "/gdm/Xauthority";
            ::setenv("XAUTHORITY", xauth.c_str(), 1);
            const std::string disp = get_display();
            ::setenv("DISPLAY", disp.c_str(), 1);
            kill_server();
        } else if (!cm && ((cm0 && elapsed_s > 60) || elapsed_s > 3600)) {
            kill_server();
        }

        if (server_pid) {
            int st = 0;
            const pid_t r = ::waitpid(*server_pid, &st, WNOHANG);
            if (r == *server_pid || r < 0) {
                server_pid.reset();
                start_new = true;
            }
        } else {
            start_new = true;
        }

        if (start_new && g_service_running.load(std::memory_order_seq_cst)) {
            try {
                const intptr_t pid = rustdesk::run_me({"--server"});
                server_pid = static_cast<pid_t>(pid);
            } catch (const std::exception&) {
                // log::error parity.
            }
        }
        cm0 = cm;
        std::this_thread::sleep_for(std::chrono::milliseconds(kServiceIntervalMs));
    }

    if (server_pid) {
        ::kill(*server_pid, SIGKILL);
        int st = 0;
        ::waitpid(*server_pid, &st, 0);
        server_pid.reset();
    }
    std::cout << "Exit\n";
}

}  // namespace rustdesk::platform
