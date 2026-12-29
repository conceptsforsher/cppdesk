// windows.cpp — translation of src/platform/windows.rs (Win32 cursor, service, installation, input).
#include <rustdesk/platform.hpp>

#if defined(_WIN32)

#include <rustdesk/common.hpp>
#include <rustdesk/ipc.hpp>
#include <rustdesk/process.hpp>

#include <cppdesk/version.hpp>
#include <hbb_common/config.hpp>

#include <windows.h>
#include <wtsapi32.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

extern "C" {
HANDLE LaunchProcessWin(const wchar_t* cmd, DWORD session_id, BOOL as_user);
BOOL selectInputDesktop();
BOOL inputDesktopSelected();
int handleMask(uint8_t* out, const uint8_t* mask, int width, int height, int bmWidthBytes);
void drawOutline(uint8_t* out, const uint8_t* in_, int width, int height);
int get_di_bits(uint8_t* out, HDC dc, HBITMAP hbmColor, int width, int height);
void blank_screen(BOOL v);
void AddRecentDocument(const wchar_t* path);
}

namespace rustdesk::platform {
namespace {

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 1), L'\0');
    if (n > 0) {
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    }
    return w;
}

std::string get_win_error() {
    wchar_t buf[256] = {};
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_FROM_SYSTEM |
                                       FORMAT_MESSAGE_ARGUMENT_ARRAY,
                                   nullptr, GetLastError(), 0, buf, 255, nullptr);
    if (n == 0) return "";
    int len = static_cast<int>(n);
    while (len > 0 && buf[len - 1] < L' ') --len;
    const int need = WideCharToMultiByte(CP_UTF8, 0, buf, len, nullptr, 0, nullptr, nullptr);
    if (need <= 0) return "";
    std::string out(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, len, out.data(), need, nullptr, nullptr);
    return out;
}

struct IconGuard {
    ICONINFO ii{};
    explicit IconGuard(HICON icon) {
        if (!GetIconInfo(icon, &ii) || !ii.hbmMask) {
            throw std::runtime_error("GetIconInfo failed");
        }
    }
    ~IconGuard() {
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
    }
    bool is_color() const { return ii.hbmColor != nullptr; }
};

bool fix_cursor_mask(std::vector<uint8_t>& mbits, std::vector<uint8_t>& cbits, size_t width,
                     size_t height, size_t width_bytes) {
    for (size_t i = 0; i < width * height; ++i) {
        if (cbits[i * 4 + 3] != 0) {
            return false;
        }
    }
    const size_t packed_width_bytes = (width + 7) >> 3;
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < packed_width_bytes; ++x) {
            mbits[y * packed_width_bytes + x] =
                static_cast<uint8_t>(~mbits[y * width_bytes + x]);
        }
    }
    const size_t bytes_row = width << 2;
    for (size_t y = 0; y < height; ++y) {
        uint8_t bitmask = 0x80;
        for (size_t x = 0; x < width; ++x) {
            const size_t mask_idx = y * packed_width_bytes + (x >> 3);
            const size_t pix_idx = y * bytes_row + (x << 2);
            if ((mbits[mask_idx] & bitmask) == 0) {
                for (size_t b1 = 0; b1 < 4; ++b1) {
                    if (cbits[pix_idx + b1] != 0) {
                        mbits[mask_idx] ^= bitmask;
                        for (size_t b2 = b1; b2 < 4; ++b2) {
                            cbits[pix_idx + b2] = 0;
                        }
                        break;
                    }
                }
            }
            bitmask >>= 1;
            if (bitmask == 0) bitmask = 0x80;
        }
    }
    size_t pix_idx = 0;
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
            const size_t mask_idx = y * packed_width_bytes + (x >> 3);
            const uint8_t alpha = ((mbits[mask_idx] << (x & 0x7)) & 0x80) == 0 ? 0 : 255;
            const uint8_t r = cbits[pix_idx + 2];
            const uint8_t g = cbits[pix_idx + 1];
            const uint8_t b = cbits[pix_idx + 0];
            cbits[pix_idx + 0] = r;
            cbits[pix_idx + 1] = g;
            cbits[pix_idx + 2] = b;
            cbits[pix_idx + 3] = alpha;
            pix_idx += 4;
        }
    }
    return true;
}

SERVICE_STATUS_HANDLE g_status_handle = nullptr;
std::atomic<bool> g_win_service_running{false};

void send_close_ipc(const std::string& postfix) {
    try {
        auto conn = ipc::connect(1000, postfix);
        conn.send(ipc::Data::Close{});
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    } catch (...) {
    }
}

void send_sas_win() {
    using SendSasFn = void(WINAPI*)(BOOL);
    if (HMODULE mod = LoadLibraryA("sas.dll")) {
        if (auto fn = reinterpret_cast<SendSasFn>(GetProcAddress(mod, "SendSAS"))) {
            fn(FALSE);
        }
        FreeLibrary(mod);
    }
}

HANDLE launch_server_win(DWORD session_id, bool close_first) {
    if (close_first) {
        send_close_ipc("");
    }
    const std::string exe = process::current_exe();
    const std::wstring wcmd = to_wide("\"" + exe + "\" --server");
    return LaunchProcessWin(wcmd.c_str(), session_id, FALSE);
}

DWORD WINAPI service_ctrl_handler(DWORD control, DWORD /*event_type*/, LPVOID /*event_data*/,
                                  LPVOID /*context*/) {
    if (control == SERVICE_CONTROL_STOP) {
        g_win_service_running.store(false);
        send_close_ipc(kPostfixService);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_INTERROGATE) {
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI service_main_win(DWORD /*argc*/, LPWSTR* /*argv*/) {
    const std::wstring app = to_wide(hbb_common::kAppName);
    g_status_handle = RegisterServiceCtrlHandlerExW(app.c_str(), service_ctrl_handler, nullptr);
    if (!g_status_handle) return;

    SERVICE_STATUS st{};
    st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    st.dwCurrentState = SERVICE_RUNNING;
    st.dwControlsAccepted = SERVICE_ACCEPT_STOP;
    SetServiceStatus(g_status_handle, &st);

    g_win_service_running.store(true);
    DWORD session_id = WTSGetActiveConsoleSessionId();
    HANDLE h_proc = launch_server_win(session_id, true);

    while (g_win_service_running.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kServiceIntervalMs));
        const DWORD tmp = WTSGetActiveConsoleSessionId();
        if (tmp == 0xFFFFFFFF) continue;
        bool close_sent = false;
        if (tmp != session_id) {
            session_id = tmp;
            send_close_ipc("");
            close_sent = true;
        }
        DWORD exit_code = 0;
        if (!h_proc || (GetExitCodeProcess(h_proc, &exit_code) && exit_code != STILL_ACTIVE &&
                        CloseHandle(h_proc))) {
            h_proc = launch_server_win(session_id, !close_sent);
        }
    }

    if (h_proc) {
        send_close_ipc("");
        CloseHandle(h_proc);
    }

    st.dwCurrentState = SERVICE_STOPPED;
    st.dwControlsAccepted = 0;
    SetServiceStatus(g_status_handle, &st);
}

std::string write_temp_script(const std::string& content, const std::string& ext) {
    namespace fs = std::filesystem;
    fs::path p = fs::temp_directory_path() /
                 (std::string(hbb_common::kAppName) + "_" + std::to_string(get_time()) + "." + ext);
    std::string body = content;
    if (ext == "cmd") {
        body += "\ndel /f \"" + p.string() + "\"\n";
    }
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << body;
    out.flush();
    return p.string();
}

void run_elevated_cmd(const std::string& cmds, bool show) {
    const std::string path = write_temp_script(cmds, "cmd");
    const std::wstring wpath = to_wide(path);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = wpath.c_str();
    sei.nShow = show ? SW_SHOW : SW_HIDE;
    if (ShellExecuteExW(&sei) && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        CloseHandle(sei.hProcess);
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

}  // namespace

std::optional<std::pair<int32_t, int32_t>> get_cursor_pos() {
    POINT pt{};
    if (!GetCursorPos(&pt)) return std::nullopt;
    return std::make_pair(static_cast<int32_t>(pt.x), static_cast<int32_t>(pt.y));
}

void reset_input_cache() {}

std::optional<uint64_t> get_cursor() {
    CURSORINFO ci{};
    ci.cbSize = sizeof(CURSORINFO);
    if (!GetCursorInfo(&ci)) {
        throw std::runtime_error("GetCursorInfo: " + get_win_error());
    }
    if ((ci.flags & CURSOR_SHOWING) == 0) {
        return std::nullopt;
    }
    return reinterpret_cast<uint64_t>(ci.hCursor);
}

hbb::CursorData get_cursor_data(uint64_t hcursor) {
    IconGuard ig(reinterpret_cast<HICON>(hcursor));
    BITMAP bm{};
    if (!GetObjectA(ig.ii.hbmMask, sizeof(BITMAP), &bm) || bm.bmPlanes != 1 || bm.bmBitsPixel != 1) {
        throw std::runtime_error("Unsupported cursor bitmap");
    }
    int width = bm.bmWidth;
    int height = ig.is_color() ? bm.bmHeight : bm.bmHeight / 2;
    std::vector<uint8_t> cbits(static_cast<size_t>(width * height * 4), 0);
    std::vector<uint8_t> mbits(static_cast<size_t>(bm.bmWidthBytes * bm.bmHeight), 0);
    if (GetBitmapBits(ig.ii.hbmMask, static_cast<LONG>(mbits.size()), mbits.data()) !=
        static_cast<LONG>(mbits.size())) {
        throw std::runtime_error("Failed to copy cursor mask bitmap");
    }
    bool do_outline = false;
    if (ig.is_color()) {
        HDC hdc = GetDC(nullptr);
        HDC cdc = CreateCompatibleDC(hdc);
        HGDIOBJ old = SelectObject(cdc, ig.ii.hbmColor);
        const int r = get_di_bits(cbits.data(), cdc, ig.ii.hbmColor, width, height);
        SelectObject(cdc, old);
        DeleteDC(cdc);
        ReleaseDC(nullptr, hdc);
        if (r > 0) throw std::runtime_error("get_di_bits failed");
        do_outline = fix_cursor_mask(mbits, cbits, static_cast<size_t>(width),
                                     static_cast<size_t>(height),
                                     static_cast<size_t>(bm.bmWidthBytes));
    } else {
        do_outline = handleMask(cbits.data(), mbits.data(), width, height, bm.bmWidthBytes) > 0;
    }
    int hotx = static_cast<int>(ig.ii.xHotspot);
    int hoty = static_cast<int>(ig.ii.yHotspot);
    if (do_outline) {
        std::vector<uint8_t> outline(static_cast<size_t>((width + 2) * (height + 2) * 4), 0);
        drawOutline(outline.data(), cbits.data(), width, height);
        cbits = std::move(outline);
        width += 2;
        height += 2;
        hotx += 1;
        hoty += 1;
    }
    hbb::CursorData cd;
    cd.set_id(hcursor);
    cd.set_hotx(hotx);
    cd.set_hoty(hoty);
    cd.set_width(width);
    cd.set_height(height);
    cd.set_colors(cbits.data(), cbits.size());
    return cd;
}

void start_os_service() {
    std::wstring app = to_wide(hbb_common::kAppName);
    SERVICE_TABLE_ENTRYW table[] = {{app.data(), service_main_win}, {nullptr, nullptr}};
    StartServiceCtrlDispatcherW(table);
}

void request_stop_os_service() { g_win_service_running.store(false); }

bool desktop_changed() { return inputDesktopSelected() == FALSE; }

bool try_change_desktop() {
    if (inputDesktopSelected() == FALSE) {
        return selectInputDesktop() == TRUE;
    }
    return false;
}

std::string get_active_username() {
    const std::string name = rustdesk::username();
    if (name != "SYSTEM") return name;
    try {
        const auto out = process::output("query", {"user"});
        std::istringstream iss(out.stdout_data);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.find("Active") != std::string::npos) {
                std::istringstream ls(line);
                std::string user;
                if (ls >> user) {
                    if (!user.empty() && user[0] == '>') user.erase(0, 1);
                    return user;
                }
            }
        }
    } catch (...) {
    }
    return "";
}

bool is_prelogin() {
    const std::string u = get_active_username();
    return u.empty() || u == "SYSTEM";
}

bool is_root() { return rustdesk::username() == "SYSTEM"; }

std::optional<intptr_t> run_as_user(const std::string& arg) {
    const std::string exe = process::current_exe();
    const DWORD sid = WTSGetActiveConsoleSessionId();
    const std::wstring wcmd = to_wide("\"" + exe + "\" " + arg);
    HANDLE h = LaunchProcessWin(wcmd.c_str(), sid, TRUE);
    if (!h) {
        throw std::runtime_error("Failed to launch " + arg + ": " + get_win_error());
    }
    CloseHandle(h);
    return std::nullopt;
}

void lock_screen() { LockWorkStation(); }

void toggle_privacy_mode(bool v) {
    blank_screen(v ? TRUE : FALSE);
    BlockInput(v ? TRUE : FALSE);
}

void block_input(bool v) { BlockInput(v ? TRUE : FALSE); }

void add_recent_document(const std::string& path) {
    const std::wstring w = to_wide(path);
    AddRecentDocument(w.c_str());
}

std::tuple<std::string, std::string, std::string, std::string> get_install_info() {
    const std::string app = hbb_common::kAppName;
    const std::string subkey =
        "HKEY_LOCAL_MACHINE\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" + app;
    const char* pf_env = std::getenv("ProgramFiles");
    const std::string pf = (pf_env && pf_env[0]) ? pf_env : "C:\\Program Files";
    const std::string path = pf + "\\" + app;
    const std::string start_menu = "%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs\\" + app;
    const std::string exe = path + "\\" + app + ".exe";
    return {subkey, path, start_menu, exe};
}

bool is_installed() {
    const auto [subkey, path, start_menu, exe] = get_install_info();
    (void)subkey;
    (void)path;
    (void)start_menu;
    std::error_code ec;
    if (!std::filesystem::exists(exe, ec)) return false;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    const std::wstring app = to_wide(hbb_common::kAppName);
    SC_HANDLE svc = OpenServiceW(scm, app.c_str(), SERVICE_QUERY_CONFIG);
    const bool ok = (svc != nullptr);
    if (svc) CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok;
}

std::string get_installed_version() {
    const auto [subkey, path, start_menu, exe] = get_install_info();
    (void)subkey;
    (void)path;
    (void)start_menu;
    try {
        const auto out = process::output(exe, {"--version"});
        const size_t nl = out.stdout_data.find('\n');
        std::string line = (nl == std::string::npos) ? out.stdout_data : out.stdout_data.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return line;
    } catch (...) {
        return "";
    }
}

void update_me() {
    const auto [subkey, path, start_menu, exe] = get_install_info();
    (void)subkey;
    (void)path;
    (void)start_menu;
    const std::string src = process::current_exe();
    const std::string app = hbb_common::kAppName;
    const std::string cmds = "sc stop " + app + "\ntaskkill /F /IM " + app + ".exe\ncopy /Y \"" +
                             src + "\" \"" + exe + "\"\nsc start " + app + "\n";
    std::this_thread::sleep_for(std::chrono::seconds(1));
    run_elevated_cmd(cmds, false);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    process::spawn(exe, {});
    process::spawn(exe, {"--remove", src});
}

void install_me(const std::string& options) {
    const auto [subkey, path, start_menu, exe] = get_install_info();
    const std::string src = process::current_exe();
    const std::string app = hbb_common::kAppName;
    const std::string cfg = hbb_common::save_tmp();
    std::string cmds = "md \"" + path + "\"\ncopy /Y \"" + src + "\" \"" + exe + "\"\n";
    cmds += "reg add " + subkey + " /f /v DisplayName /t REG_SZ /d \"" + app + "\"\n";
    cmds += "reg add " + subkey + " /f /v UninstallString /t REG_SZ /d \"\\\"" + exe +
            "\\\" --uninstall\"\n";
    cmds += "sc create " + app + " binpath= \"\\\"" + exe + "\\\" --import-config \\\"" + cfg +
            "\\\"\" start= auto\n";
    cmds += "sc start " + app + "\nsc stop " + app + "\nsc delete " + app + "\n";
    cmds += "sc create " + app + " binpath= \"\\\"" + exe +
            "\\\" --service\" start= auto DisplayName= \"" + app + " Service\"\n";
    cmds += "netsh advfirewall firewall add rule name=\"" + app +
            " Service\" dir=in action=allow program=\"" + exe + "\" enable=yes\n";
    cmds += "sc start " + app + "\n";
    (void)options;
    run_elevated_cmd(cmds, false);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    process::spawn(exe, {});
}

void uninstall_me() {
    const auto [subkey, path, start_menu, exe] = get_install_info();
    (void)exe;
    const std::string app = hbb_common::kAppName;
    const std::string cmds = "sc stop " + app + "\nsc delete " + app + "\ntaskkill /F /IM " + app +
                             ".exe\nreg delete " + subkey + " /f\nrd /s /q \"" + path +
                             "\"\nrd /s /q \"" + start_menu + "\"\n";
    run_elevated_cmd(cmds, true);
}

std::string get_display_server() { return ""; }
std::string get_active_userid() { return ""; }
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
