// SPDX-License-Identifier: AGPL-3.0-only
// platform_macos.cpp — translation of modern libs/base/src/platform/macos.rs
// (alert dialog via osascript JavaScript for Automation).
#include <base/platform.hpp>

#include <hbb_common/json.hpp>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace base::platform {

namespace {

#if defined(__APPLE__)

std::string json_escape(const std::string& s) {
    hbb_common::json::Value v(s);
    return hbb_common::json::dump(v);
}

#endif

}  // namespace

std::string alert(const std::string& app, const std::string& alert_type,
                  const std::string& title, const std::string& message,
                  const std::vector<std::string>& buttons) {
#if defined(__APPLE__)
    if (app.find('\'') != std::string::npos) {
        throw std::invalid_argument("invalid app name for AppleScript");
    }
    // Build JXA script parameterized via arguments to avoid shell injection.
    const std::string script =
        "function run(argv) {\n"
        "  var App = Application('" +
        app +
        "');\n"
        "  App.includeStandardAdditions = true;\n"
        "  var params = JSON.parse(argv[0]);\n"
        "  return App.displayAlert(params.title, {\n"
        "    message: params.message,\n"
        "    'as': params.alert_type,\n"
        "    buttons: params.buttons\n"
        "  });\n"
        "}\n";

    hbb_common::json::Object obj;
    obj.push_back({"title", hbb_common::json::Value(title)});
    obj.push_back({"message", hbb_common::json::Value(message)});
    obj.push_back({"alert_type", hbb_common::json::Value(alert_type)});
    hbb_common::json::Array btn_arr;
    btn_arr.reserve(buttons.size());
    for (const auto& b : buttons) {
        btn_arr.push_back(hbb_common::json::Value(b));
    }
    obj.push_back({"buttons", hbb_common::json::Value(std::move(btn_arr))});
    const std::string params_json = hbb_common::json::dump(hbb_common::json::Value(std::move(obj)));

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (::pipe(out_pipe) != 0) {
        throw std::runtime_error("alert: pipe failed");
    }
    if (::pipe(err_pipe) != 0) {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        throw std::runtime_error("alert: pipe failed");
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        throw std::runtime_error("alert: fork failed");
    }
    if (pid == 0) {
        ::close(out_pipe[0]);
        ::close(err_pipe[0]);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
        const char* argv[] = {"/usr/bin/osascript", "-l", "JavaScript", "-e", script.c_str(),
                              params_json.c_str(), nullptr};
        ::execv("/usr/bin/osascript", const_cast<char* const*>(argv));
        ::_exit(127);
    }
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    auto read_all = [](int fd) {
        std::string out;
        char buf[4096];
        while (true) {
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n > 0) {
                out.append(buf, static_cast<size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                break;
            }
        }
        return out;
    };
    const std::string stdout_str = read_all(out_pipe[0]);
    const std::string stderr_str = read_all(err_pipe[0]);
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        throw std::runtime_error("alert failed: " + stderr_str);
    }

    // JXA returns {"buttonReturned": "<button>"} (or a string fallback).
    const std::string trimmed = [&]() {
        size_t s = 0;
        while (s < stdout_str.size() && std::isspace(static_cast<unsigned char>(stdout_str[s]))) ++s;
        size_t e = stdout_str.size();
        while (e > s && std::isspace(static_cast<unsigned char>(stdout_str[e - 1]))) --e;
        return stdout_str.substr(s, e - s);
    }();
    if (trimmed.empty()) return "";
    try {
        const auto parsed = hbb_common::json::parse(trimmed);
        if (parsed.is_object()) {
            for (const auto& m : *parsed.as_object()) {
                if (m.key == "buttonReturned" && m.value.is_string()) {
                    return *m.value.as_string();
                }
            }
        } else if (parsed.is_string()) {
            return *parsed.as_string();
        }
    } catch (const std::exception&) {
    }
    return trimmed;
#else
    (void)app;
    (void)alert_type;
    (void)title;
    (void)message;
    (void)buttons;
    throw std::runtime_error("macos alert is only supported on macOS");
#endif
}

}  // namespace base::platform
