// SPDX-License-Identifier: AGPL-3.0-only
// platform_linux.cpp — translation of modern libs/base/src/platform/linux.rs
// and shared platform helpers.
#include <base/platform.hpp>

#include <hbb_common/json.hpp>
#include <hbb_common/sh.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#if defined(__linux__) || defined(__unix__)
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace base::platform {
namespace {

bool is_rust_whitespace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\x0B' || c == '\x0C' || c == '\r';
}

std::string trim_rust(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && is_rust_whitespace(s[start])) ++start;
    size_t end = s.size();
    while (end > start && is_rust_whitespace(s[end - 1])) --end;
    return s.substr(start, end - start);
}

std::string trim_matches_double_quote(std::string s) {
    size_t start = 0;
    while (start < s.size() && s[start] == '"') ++start;
    size_t end = s.size();
    while (end > start && s[end - 1] == '"') --end;
    return s.substr(start, end - start);
}

std::vector<std::string> split_whitespace(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && is_rust_whitespace(s[i])) ++i;
        const size_t start = i;
        while (i < s.size() && !is_rust_whitespace(s[i])) ++i;
        if (i > start) out.push_back(s.substr(start, i - start));
    }
    return out;
}

std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find('\n', start);
        const bool last = end == std::string::npos;
        if (last) end = s.size();
        std::string line = s.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(std::move(line));
        if (last) break;
        start = end + 1;
    }
    return out;
}

#if defined(__linux__) || defined(__unix__)
struct ProcOutput {
    int exit_status = -1;
    std::string stdout_data;
    std::string stderr_data;
    bool ok = false;
};

ProcOutput run_process_capture(const std::string& program, const std::vector<std::string>& args) {
    ProcOutput res;
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (::pipe(out_pipe) != 0) return res;
    if (::pipe(err_pipe) != 0) {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        return res;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        return res;
    }
    if (pid == 0) {
        ::close(out_pipe[0]);
        ::close(err_pipe[0]);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
        int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::close(devnull);
        }
        std::vector<std::string> storage;
        storage.reserve(args.size() + 1);
        storage.push_back(program);
        for (const auto& a : args) storage.push_back(a);
        std::vector<char*> argv;
        argv.reserve(storage.size() + 1);
        for (auto& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execvp(program.c_str(), argv.data());
        ::_exit(127);
    }
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    // Drain both pipes concurrently to avoid pipe deadlock on large output.
    ::fcntl(out_pipe[0], F_SETFL, O_NONBLOCK);
    ::fcntl(err_pipe[0], F_SETFL, O_NONBLOCK);
    bool open_out = true;
    bool open_err = true;
    char buf[4096];
    while (open_out || open_err) {
        bool progress = false;
        if (open_out) {
            const ssize_t n = ::read(out_pipe[0], buf, sizeof buf);
            if (n > 0) {
                res.stdout_data.append(buf, static_cast<size_t>(n));
                progress = true;
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                open_out = false;
                progress = true;
            }
        }
        if (open_err) {
            const ssize_t n = ::read(err_pipe[0], buf, sizeof buf);
            if (n > 0) {
                res.stderr_data.append(buf, static_cast<size_t>(n));
                progress = true;
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                open_err = false;
                progress = true;
            }
        }
        if (!progress && (open_out || open_err)) {
            ::usleep(1000);
        }
    }
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    res.exit_status = status;
    res.ok = true;
    return res;
}
#endif

std::mutex g_distro_mutex;
std::optional<DistroInfo> g_cached_distro;

}  // namespace

// --- Shared parsing helpers (cross-platform) --------------------------------

DistroInfo parse_os_release(const std::string& content) {
    DistroInfo info;
    for (const std::string& raw_line : split_lines(content)) {
        const std::string line = trim_rust(raw_line);
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim_rust(line.substr(0, eq));
        const std::string val = trim_matches_double_quote(trim_rust(line.substr(eq + 1)));
        if (key == "NAME") {
            info.name = val;
        } else if (key == "ID") {
            info.id = val;
        } else if (key == "ID_LIKE") {
            info.id_like = val;
        } else if (key == "VERSION_ID") {
            info.version_id = val;
        } else if (key == "PRETTY_NAME") {
            info.pretty_name = val;
        }
    }
    return info;
}

DistroInfo load_distro_info_from_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return DistroInfo{};
    std::ostringstream ss;
    ss << in.rdbuf();
    return parse_os_release(ss.str());
}

DistroInfo get_distro() {
    std::lock_guard<std::mutex> lock(g_distro_mutex);
    if (!g_cached_distro.has_value()) {
        // Upstream uses awk on /etc/os-release for NAME and VERSION_ID.
        // Reading /etc/os-release directly handles the same key-value pairs
        // cleanly and populates all DistroInfo fields (name, id, id_like,
        // version_id, pretty_name).
        DistroInfo info = load_distro_info_from_file("/etc/os-release");
        if (info.name.empty() && info.version_id.empty()) {
            info = load_distro_info_from_file("/usr/lib/os-release");
        }
        g_cached_distro = info;
    }
    return *g_cached_distro;
}

void reset_distro_cache_for_test() {
    std::lock_guard<std::mutex> lock(g_distro_mutex);
    g_cached_distro.reset();
}

DisplayServer parse_display_server(const std::string& value) {
    std::string lower = value;
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == kDisplayServerWayland) return DisplayServer::Wayland;
    if (lower == kDisplayServerX11) return DisplayServer::X11;
    return DisplayServer::Unknown;
}

std::string display_server_to_string(DisplayServer server) {
    switch (server) {
        case DisplayServer::X11: return kDisplayServerX11;
        case DisplayServer::Wayland: return kDisplayServerWayland;
        case DisplayServer::Unknown: return "unknown";
    }
    return "unknown";
}

int32_t transform_degrees(int32_t wl_output_transform) {
    switch (wl_output_transform) {
        case 0: return 0;    // Normal
        case 1: return 90;   // 90
        case 2: return 180;  // 180
        case 3: return 270;  // 270
        case 4: return 0;    // Flipped
        case 5: return 90;   // Flipped90
        case 6: return 180;  // Flipped180
        case 7: return 270;  // Flipped270
        default: return 0;
    }
}

std::string serialize_wayland_displays(const std::vector<WaylandDisplayInfo>& displays) {
    hbb_common::json::Array arr;
    arr.reserve(displays.size());
    for (const auto& d : displays) {
        hbb_common::json::Object obj;
        obj.push_back({"name", hbb_common::json::Value(d.name)});
        obj.push_back({"x", hbb_common::json::Value(d.x)});
        obj.push_back({"y", hbb_common::json::Value(d.y)});
        obj.push_back({"width", hbb_common::json::Value(d.width)});
        obj.push_back({"height", hbb_common::json::Value(d.height)});
        if (d.logical_size.has_value()) {
            hbb_common::json::Array ls;
            ls.push_back(hbb_common::json::Value(d.logical_size->first));
            ls.push_back(hbb_common::json::Value(d.logical_size->second));
            obj.push_back({"logical_size", hbb_common::json::Value(std::move(ls))});
        } else {
            obj.push_back({"logical_size", hbb_common::json::Value(nullptr)});
        }
        obj.push_back({"refresh_rate", hbb_common::json::Value(d.refresh_rate)});
        obj.push_back({"transform", hbb_common::json::Value(d.transform)});
        arr.push_back(hbb_common::json::Value(std::move(obj)));
    }
    return hbb_common::json::dump(hbb_common::json::Value(std::move(arr)));
}

std::vector<WaylandDisplayInfo> deserialize_wayland_displays(const std::string& json) {
    const auto parsed = hbb_common::json::parse(json);
    if (!parsed.is_array()) {
        throw std::runtime_error("WaylandDisplayInfo list is not an array");
    }
    std::vector<WaylandDisplayInfo> out;
    for (const auto& item : *parsed.as_array()) {
        if (!item.is_object()) continue;
        const auto& obj = *item.as_object();
        auto get_i32 = [&](const char* key, int32_t def = 0) -> int32_t {
            for (const auto& m : obj) {
                if (m.key == key) {
                    if (const auto v = m.value.as_i64()) return static_cast<int32_t>(*v);
                }
            }
            return def;
        };
        auto get_str = [&](const char* key) -> std::string {
            for (const auto& m : obj) {
                if (m.key == key && m.value.is_string()) return *m.value.as_string();
            }
            return "";
        };
        WaylandDisplayInfo d;
        d.name = get_str("name");
        d.x = get_i32("x");
        d.y = get_i32("y");
        d.width = get_i32("width");
        d.height = get_i32("height");
        d.refresh_rate = get_i32("refresh_rate");
        d.transform = get_i32("transform");
        for (const auto& m : obj) {
            if (m.key == "logical_size" && m.value.is_array()) {
                const auto& a = *m.value.as_array();
                if (a.size() == 2 && a[0].as_i64() && a[1].as_i64()) {
                    d.logical_size = std::make_pair(static_cast<int32_t>(*a[0].as_i64()),
                                                    static_cast<int32_t>(*a[1].as_i64()));
                }
            }
        }
        out.push_back(std::move(d));
    }
    return out;
}

std::string shell_quote(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('\'');
    for (char c : s) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out.push_back(c);
        }
    }
    out.push_back('\'');
    return out;
}

// --- Linux-specific implementation -------------------------------------------

#if defined(__linux__)

namespace {

std::string run_cmds_raw(const std::string& cmds) {
    const std::string sh = hbb_common::sh::cmd_sh();
    const ProcOutput out = run_process_capture(sh, {"-c", cmds});
    if (!out.ok) return "";
    return out.stdout_data;
}

std::optional<std::string> run_loginctl(const std::optional<std::vector<std::string>>& args) {
    if (std::getenv("FLATPAK_ID") != nullptr) {
        std::string l_args = hbb_common::sh::cmd_loginctl();
        if (args.has_value()) {
            for (size_t i = 0; i < args->size(); ++i) {
                if (i > 0) l_args.push_back(' ');
                l_args += (*args)[i];
            }
        }
        const ProcOutput res = run_process_capture("flatpak-spawn", {"--host", l_args});
        if (res.ok) return res.stdout_data;
    }
    std::vector<std::string> cmd_args;
    if (args.has_value()) cmd_args = *args;
    const ProcOutput out = run_process_capture(hbb_common::sh::cmd_loginctl(), cmd_args);
    if (!out.ok) return std::nullopt;
    return out.stdout_data;
}

std::vector<std::string> line_values(const std::vector<size_t>& indices, const std::string& line) {
    const auto fields = split_whitespace(line);
    std::vector<std::string> out;
    out.reserve(indices.size());
    for (size_t idx : indices) {
        out.push_back(idx < fields.size() ? fields[idx] : "");
    }
    return out;
}

bool ignore_loginctl_line(const std::string& line) {
    if (line.find("sessions") != std::string::npos) return true;
    // split(" ").count() < 4 -> at least 3 spaces in the line.
    size_t spaces = 0;
    for (char c : line) {
        if (c == ' ') ++spaces;
    }
    return spaces < 3;
}

bool is_gdm_wayland_or_active_line(const std::string& line, bool ignore_gdm_wayland) {
    const auto fields = split_whitespace(line);
    if (fields.empty()) return false;
    const std::string& sid = fields[0];
    if (!is_active(sid)) return false;
    if (ignore_gdm_wayland) {
        const std::string user = fields.size() > 2 ? fields[2] : "";
        if (is_gdm_user(user) && get_display_server_of_session(sid) == kDisplayServerWayland) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> get_values_of_seat0_impl(const std::vector<size_t>& indices,
                                                  bool ignore_gdm_wayland) {
    if (const auto output = run_loginctl(std::nullopt)) {
        const auto lines = split_lines(*output);
        // First pass: lines containing "seat0".
        for (const std::string& line : lines) {
            if (ignore_loginctl_line(line)) continue;
            if (line.find("seat0") == std::string::npos) continue;
            if (is_gdm_wayland_or_active_line(line, ignore_gdm_wayland)) {
                return line_values(indices, line);
            }
        }
        // Second pass: no seat0 (https://github.com/rustdesk/rustdesk/issues/73).
        for (const std::string& line : lines) {
            if (ignore_loginctl_line(line)) continue;
            const auto fields = split_whitespace(line);
            if (fields.empty()) continue;
            const std::string& sid = fields[0];
            if (!is_active(sid)) continue;
            const std::string d = get_display_server_of_session(sid);
            if (ignore_gdm_wayland) {
                const std::string user = fields.size() > 2 ? fields[2] : "";
                if (is_gdm_user(user) && d == kDisplayServerWayland) continue;
            }
            if (d == "tty" || d == "unspecified") continue;
            return line_values(indices, line);
        }
    }
    return line_values(indices, "");
}

}  // namespace

std::string get_env_var(const std::string& key) {
    const char* v = std::getenv(key.c_str());
    return v != nullptr ? std::string(v) : "";
}

bool is_kde() {
    const char* env = std::getenv(kXdgCurrentDesktop);
    return env != nullptr && std::string(env) == kDisplayDesktopKde;
}

bool is_kde_session() {
    const ProcOutput out = run_process_capture(hbb_common::sh::cmd_sh(), {"-c", "pgrep -f kded[0-9]+"});
    return out.ok && !out.stdout_data.empty();
}

bool is_gnome_session() {
    const char* desktop = std::getenv(kXdgCurrentDesktop);
    if (desktop != nullptr) {
        const std::string d(desktop);
        if (d.find("GNOME") != std::string::npos || d.find("gnome") != std::string::npos ||
            d.find("ubuntu") != std::string::npos) {
            return true;
        }
    }
    const ProcOutput out =
        run_process_capture(hbb_common::sh::cmd_sh(), {"-c", "pgrep -f gnome-shell"});
    return out.ok && !out.stdout_data.empty();
}

bool is_gdm_user(const std::string& username) { return username == "gdm" || username == "sddm"; }

bool is_desktop_wayland() { return get_display_server() == kDisplayServerWayland; }

bool is_x11_or_headless() { return !is_desktop_wayland(); }

bool is_root() { return ::geteuid() == 0; }

std::string get_display_server() {
    if (const char* forced = std::getenv(kForcedDisplayServerEnv)) {
        if (forced[0] != '\0') return std::string(forced);
    }
    if (!run_loginctl(std::nullopt).has_value()) {
        return kDisplayServerX11;
    }
    std::string session = get_values_of_seat0({0}).front();
    if (session.empty()) {
        const char* sid = std::getenv("XDG_SESSION_ID");
        if (sid != nullptr && sid[0] != '\0') session = sid;
        if (session.empty()) {
            session = run_cmds_raw("cat /proc/self/sessionid");
            if (session == "4294967295") session.clear();
        }
    }
    if (session.empty()) {
        const char* st = std::getenv(kXdgSessionType);
        return st != nullptr ? std::string(st) : std::string(kDisplayServerX11);
    }
    return get_display_server_of_session(session);
}

std::string get_display_server_of_session(const std::string& session) {
    std::string display_server;
    if (const auto output = run_loginctl(std::vector<std::string>{"show-session", "-p", "Type", session})) {
        display_server = hbb_common::json::from_utf8_lossy(*output);
        size_t pos = 0;
        while ((pos = display_server.find("Type=", pos)) != std::string::npos) {
            display_server.erase(pos, 5);
        }
        while (!display_server.empty() && is_rust_whitespace(display_server.back())) {
            display_server.pop_back();
        }
    }
    if (display_server.empty() || display_server == "tty" ||
        display_server == "unspecified") {
        const char* sestype = std::getenv(kXdgSessionType);
        if (sestype != nullptr && sestype[0] != '\0') {
            std::string lower(sestype);
            for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return lower;
        }
        display_server = kDisplayServerX11;
    }
    for (auto& c : display_server) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return display_server;
}

std::vector<std::string> get_values_of_seat0(const std::vector<size_t>& indices) {
    return get_values_of_seat0_impl(indices, true);
}

std::vector<std::string> get_values_of_seat0_with_gdm_wayland(const std::vector<size_t>& indices) {
    return get_values_of_seat0_impl(indices, false);
}

std::string get_active_userid() {
    // libs/base/src/platform/linux.rs uses seat0 column 1 (UID).
    const auto vals = get_values_of_seat0({1});
    return vals.empty() ? "" : vals[0];
}

std::string get_active_username() {
    const auto vals = get_values_of_seat0({2});
    return vals.empty() ? "" : vals[0];
}

bool is_active(const std::string& sid) {
    if (const auto output = run_loginctl(std::vector<std::string>{"show-session", "-p", "State", sid})) {
        return output->find("active") != std::string::npos;
    }
    return false;
}

bool is_active_and_seat0(const std::string& sid) {
    if (const auto output = run_loginctl(std::vector<std::string>{"show-session", sid})) {
        const std::string s = hbb_common::json::from_utf8_lossy(*output);
        return s.find("State=active") != std::string::npos &&
               s.find("Seat=seat0") != std::string::npos;
    }
    return false;
}

bool is_session_locked(const std::string& sid) {
    if (const auto output =
            run_loginctl(std::vector<std::string>{"show-session", sid, "--property=LockedHint"})) {
        return output->find("LockedHint=yes") != std::string::npos;
    }
    return false;
}

std::string run_cmds(const std::string& cmds) {
    return run_cmds_raw(cmds);
}

std::optional<std::filesystem::path> get_home_dir_trusted() {
    const uid_t uid = ::geteuid();
    struct passwd pw {};
    struct passwd* out = nullptr;
    char buf[4096] = {};
    if (::getpwuid_r(uid, &pw, buf, sizeof buf, &out) != 0 || out == nullptr ||
        out->pw_dir == nullptr) {
        return std::nullopt;
    }
    const std::filesystem::path home(out->pw_dir);
    std::error_code ec;
    if (std::filesystem::is_directory(home, ec) && !ec) {
        return home;
    }
    return std::nullopt;
}

void system_message(const std::string& title, const std::string& msg, bool forever) {
    const std::string timeout = forever ? "0" : "3";
    struct Candidate {
        const char* prog;
        std::vector<std::string> args;
    };
    const std::vector<Candidate> candidates = {
        {"notify-send", {title, msg}},
        {"zenity", {"--info", "--timeout", timeout, "--title", title, "--text", msg}},
        {"kdialog", {"--title", title, "--msgbox", msg}},
        {"xmessage", {"-center", "-timeout", timeout, title, msg}},
    };
    for (const auto& c : candidates) {
        const pid_t pid = ::fork();
        if (pid == 0) {
            std::vector<std::string> storage;
            storage.push_back(c.prog);
            for (const auto& a : c.args) storage.push_back(a);
            std::vector<char*> argv;
            for (auto& s : storage) argv.push_back(s.data());
            argv.push_back(nullptr);
            ::execvp(c.prog, argv.data());
            ::_exit(127);
        }
        if (pid > 0) {
            return;
        }
    }
    throw std::runtime_error("failed to post system message");
}

void register_breakdown_handler(std::function<void()> callback) {
#if defined(NDEBUG)
    static std::function<void()> g_cb;
    g_cb = std::move(callback);
    static void (*g_handler)(int) = +[](int /*sig*/) {
        if (g_cb) g_cb();
        ::_exit(0);
    };
    ::signal(SIGSEGV, g_handler);
#else
    (void)callback;
#endif
}

#else  // !__linux__

std::string get_env_var(const std::string& key) {
    const char* v = std::getenv(key.c_str());
    return v != nullptr ? std::string(v) : "";
}
bool is_kde() { return false; }
bool is_kde_session() { return false; }
bool is_gnome_session() { return false; }
bool is_gdm_user(const std::string& username) { return username == "gdm" || username == "sddm"; }
bool is_desktop_wayland() { return false; }
bool is_x11_or_headless() { return true; }
bool is_root() {
#if defined(_WIN32)
    return true;
#else
    return ::geteuid() == 0;
#endif
}
std::string get_display_server() { return kDisplayServerX11; }
std::string get_display_server_of_session(const std::string&) { return kDisplayServerX11; }
std::vector<std::string> get_values_of_seat0(const std::vector<size_t>& indices) {
    return std::vector<std::string>(indices.size(), "");
}
std::vector<std::string> get_values_of_seat0_with_gdm_wayland(const std::vector<size_t>& indices) {
    return std::vector<std::string>(indices.size(), "");
}
std::string get_active_userid() { return ""; }
std::string get_active_username() { return ""; }
bool is_active(const std::string&) { return false; }
bool is_active_and_seat0(const std::string&) { return false; }
bool is_session_locked(const std::string&) { return false; }
std::string run_cmds(const std::string&) { return ""; }
std::optional<std::filesystem::path> get_home_dir_trusted() { return std::nullopt; }
void system_message(const std::string&, const std::string&, bool) {}
void register_breakdown_handler(std::function<void()>) {}

#endif  // __linux__

}  // namespace base::platform
