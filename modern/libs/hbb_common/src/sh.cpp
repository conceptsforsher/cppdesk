// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/sh.hpp>

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>

namespace hbb_common::sh {
namespace {

std::string find_cmd_path(const char* cmd) {
    const std::string bin = std::string("/bin/") + cmd;
    if (::access(bin.c_str(), X_OK) == 0) return bin;
    const std::string usr = std::string("/usr/bin/") + cmd;
    if (::access(usr.c_str(), X_OK) == 0) return usr;
    FILE* p = ::popen((std::string("which ") + cmd + " 2>/dev/null").c_str(), "r");
    if (p != nullptr) {
        char buf[512] = {};
        const size_t n = std::fread(buf, 1, sizeof buf - 1, p);
        ::pclose(p);
        if (n > 0) {
            std::string out(buf, n);
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
            if (!out.empty()) return out;
        }
    }
    return cmd;
}

std::string& cached_cmd(const char* name) {
    static std::string loginctl = find_cmd_path("loginctl");
    static std::string ps = find_cmd_path("ps");
    static std::string sh = find_cmd_path("sh");
    const std::string n = name;
    if (n == "loginctl") return loginctl;
    if (n == "ps") return ps;
    return sh;
}

}  // namespace

std::string cmd_loginctl() { return cached_cmd("loginctl"); }
std::string cmd_ps() { return cached_cmd("ps"); }
std::string cmd_sh() { return cached_cmd("sh"); }

std::string run_cmds_trim_newline(const std::string& cmds) {
    int fds[2];
    if (::pipe(fds) != 0) throw std::system_error(errno, std::generic_category(), "pipe");
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        throw std::system_error(errno, std::generic_category(), "fork");
    }
    if (pid == 0) {
        ::close(fds[0]);
        ::dup2(fds[1], STDOUT_FILENO);
        ::close(fds[1]);
        const std::string sh = cmd_sh();
        ::execl(sh.c_str(), "sh", "-c", cmds.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(fds[1]);
    std::string out;
    char buf[4096];
    while (true) {
        const ssize_t n = ::read(fds[0], buf, sizeof buf);
        if (n > 0) {
            out.append(buf, static_cast<size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    ::close(fds[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

}  // namespace hbb_common::sh
