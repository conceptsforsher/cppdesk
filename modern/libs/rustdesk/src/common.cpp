// SPDX-License-Identifier: AGPL-3.0-only
#include <rustdesk/common.hpp>

#include <hbb_common/lib.hpp>

#include <pwd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <cstring>

namespace rustdesk {
namespace {

std::atomic<bool> g_server_running{false};

}  // namespace

void set_server_running(bool b) { g_server_running.store(b); }
bool is_server_running() { return g_server_running.load(); }

bool is_support_multi_ui_session(const std::string& ver) {
    return is_support_multi_ui_session_num(hbb_common::get_version_number(ver));
}

bool is_support_multi_ui_session_num(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerMultiUiSession);
}

bool is_peer_naming_cursors_by_content(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerCursorContent);
}

bool is_support_file_copy_paste_num(int64_t ver) {
    return ver >= hbb_common::get_version_number("1.3.8");
}

bool is_support_remote_print(const std::string& ver) {
    return hbb_common::get_version_number(ver) >=
           hbb_common::get_version_number(kMinVerRemotePrint);
}

bool is_support_screenshot(const std::string& ver) {
    return is_support_screenshot_num(hbb_common::get_version_number(ver));
}

bool is_support_screenshot_num(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerScreenshot);
}

bool is_support_file_transfer_resume(const std::string& ver) {
    return is_support_file_transfer_resume_num(hbb_common::get_version_number(ver));
}

bool is_support_file_transfer_resume_num(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerFileTransferResume);
}

bool is_support_relative_mouse_mode(const std::string& ver) {
    return is_support_relative_mouse_mode_num(hbb_common::get_version_number(ver));
}

bool is_support_relative_mouse_mode_num(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerRelativeMouseMode);
}

bool valid_for_numlock(const hbb::KeyEvent& evt) {
    if (evt.union_case() != hbb::KeyEvent::kControlKey) return false;
    const int v = static_cast<int>(evt.control_key());
    return (v >= hbb::Numpad0 && v <= hbb::Numpad9) || v == hbb::Decimal;
}

namespace {
std::string trim_nul(std::string s) {
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}
}  // namespace

std::string username() {
    char buf[256] = {};
    if (::getlogin_r(buf, sizeof buf) == 0 && buf[0] != '\0') return trim_nul(buf);
    if (const char* u = std::getenv("USER"); u != nullptr && *u != '\0') return trim_nul(u);
    struct passwd pw {};
    struct passwd* out = nullptr;
    char tmp[1024] = {};
    if (::getpwuid_r(::geteuid(), &pw, tmp, sizeof tmp, &out) == 0 && out != nullptr &&
        out->pw_name != nullptr) {
        return trim_nul(out->pw_name);
    }
    return "";
}

std::string whoami_hostname() {
    char buf[256] = {};
    if (::gethostname(buf, sizeof buf - 1) != 0) return "localhost";
    std::string name(buf);
    for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return name;
}

std::string hostname() {
    std::string name = whoami_hostname();
#if defined(__APPLE__)
    if (name.size() > 6 && name.compare(name.size() - 6, 6, ".local") == 0) {
        name.resize(name.size() - 6);
    }
#endif
    return name;
}

int run_me(const std::vector<std::string>& args) {
    std::string exe;
    char buf[4096] = {};
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) exe.assign(buf, static_cast<size_t>(n));
    if (exe.empty()) throw std::system_error(errno, std::generic_category(), "run_me: current_exe");
    const pid_t pid = ::fork();
    if (pid < 0) throw std::system_error(errno, std::generic_category(), "run_me: fork");
    if (pid == 0) {
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(exe.c_str()));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execv(exe.c_str(), argv.data());
        ::_exit(127);
    }
    return static_cast<int>(pid);
}

}  // namespace rustdesk
