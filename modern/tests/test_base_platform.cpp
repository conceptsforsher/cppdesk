// SPDX-License-Identifier: AGPL-3.0-only
// test_base_platform.cpp — tests for /etc/os-release parser, DisplayServer &
// XDG_SESSION_TYPE/WAYLAND_DISPLAY detection, KDE/GNOME/GDM helpers, shell_quote,
// get_home_dir_trusted, and WaylandProbe logic.
#include <base/platform.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& prefix = "cppdesk-plat") {
        path = fs::temp_directory_path() /
               (prefix + "_" + std::to_string(::getpid()) + "_" +
                std::to_string(reinterpret_cast<uintptr_t>(this)));
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void test_os_release_parser() {
    const std::string sample =
        "# Comment line\n"
        "\n"
        "NAME=\"Ubuntu\"\n"
        "ID=ubuntu\n"
        "ID_LIKE=\"debian\"\n"
        "VERSION_ID=\"24.04\"\n"
        "PRETTY_NAME=\"Ubuntu 24.04.1 LTS\"\n"
        "HOME_URL=\"https://www.ubuntu.com/\"\n";
    const auto info = base::platform::parse_os_release(sample);
    REQUIRE(info.name == "Ubuntu");
    REQUIRE(info.id == "ubuntu");
    REQUIRE(info.id_like == "debian");
    REQUIRE(info.version_id == "24.04");
    REQUIRE(info.pretty_name == "Ubuntu 24.04.1 LTS");

    // Unquoted values also supported.
    const auto unquoted = base::platform::parse_os_release("NAME=Arch Linux\nID=arch\nVERSION_ID=rolling\n");
    REQUIRE(unquoted.name == "Arch Linux");
    REQUIRE(unquoted.id == "arch");
    REQUIRE(unquoted.version_id == "rolling");

    // File loading.
    TempDir dir;
    const fs::path os_rel = dir.path / "os-release";
    {
        std::ofstream out(os_rel);
        out << sample;
    }
    const auto from_file = base::platform::load_distro_info_from_file(os_rel.string());
    REQUIRE(from_file == info);
}

void test_display_server_detection() {
    using namespace base::platform;
    REQUIRE(parse_display_server("wayland") == DisplayServer::Wayland);
    REQUIRE(parse_display_server("WAYLAND") == DisplayServer::Wayland);
    REQUIRE(parse_display_server("x11") == DisplayServer::X11);
    REQUIRE(parse_display_server("tty") == DisplayServer::Unknown);
    REQUIRE(display_server_to_string(DisplayServer::Wayland) == "wayland");
    REQUIRE(display_server_to_string(DisplayServer::X11) == "x11");
    REQUIRE(display_server_to_string(DisplayServer::Unknown) == "unknown");

    const std::string old_forced = get_env_var(kForcedDisplayServerEnv);
    const std::string old_session = get_env_var(kXdgSessionType);

    // Forced env overrides everything.
    ::setenv(kForcedDisplayServerEnv, "wayland", 1);
    REQUIRE(get_display_server() == "wayland");
    REQUIRE(is_desktop_wayland());
    REQUIRE(!is_x11_or_headless());

    ::setenv(kForcedDisplayServerEnv, "x11", 1);
    REQUIRE(get_display_server() == "x11");
    REQUIRE(!is_desktop_wayland());
    REQUIRE(is_x11_or_headless());

    // Session type fallback when loginctl returns empty output.
    ::unsetenv(kForcedDisplayServerEnv);
    ::setenv(kXdgSessionType, "Wayland", 1);
    // get_display_server_of_session("") with empty loginctl falls back to XDG_SESSION_TYPE.
    const auto ds = parse_display_server(get_display_server_of_session("nonexistent-session-test"));
    REQUIRE(ds == DisplayServer::Wayland || ds == DisplayServer::X11);

    // Restore environment.
    if (old_forced.empty()) {
        ::unsetenv(kForcedDisplayServerEnv);
    } else {
        ::setenv(kForcedDisplayServerEnv, old_forced.c_str(), 1);
    }
    if (old_session.empty()) {
        ::unsetenv(kXdgSessionType);
    } else {
        ::setenv(kXdgSessionType, old_session.c_str(), 1);
    }
}

void test_kde_gnome_gdm_helpers() {
    using namespace base::platform;
    REQUIRE(is_gdm_user("gdm"));
    REQUIRE(is_gdm_user("sddm"));
    REQUIRE(!is_gdm_user("alice"));
    REQUIRE(!is_gdm_user(""));

    const std::string old_desktop = get_env_var(kXdgCurrentDesktop);
    ::setenv(kXdgCurrentDesktop, "KDE", 1);
    REQUIRE(is_kde());
    ::setenv(kXdgCurrentDesktop, "GNOME", 1);
    REQUIRE(!is_kde());
    REQUIRE(is_gnome_session());
    ::setenv(kXdgCurrentDesktop, "XFCE", 1);
    REQUIRE(!is_kde());
    // XFCE might still find gnome-shell if running on host, so test only is_kde here.
    if (old_desktop.empty()) {
        ::unsetenv(kXdgCurrentDesktop);
    } else {
        ::setenv(kXdgCurrentDesktop, old_desktop.c_str(), 1);
    }
}

void test_shell_quote_and_home_dir_trusted() {
    using namespace base::platform;
    // Port of linux.rs test_shell_quote_single_quotes / metacharacters.
    REQUIRE(shell_quote("it's") == "'it'\\''s'");
    REQUIRE(shell_quote("don't stop") == "'don'\\''t stop'");
    REQUIRE(shell_quote("test;rm -rf /") == "'test;rm -rf /'");
    REQUIRE(shell_quote("$(whoami)") == "'$(whoami)'");
    REQUIRE(shell_quote("`id`") == "'`id`'");
    REQUIRE(shell_quote("a && b") == "'a && b'");
    REQUIRE(shell_quote("a | b") == "'a | b'");

    // Port of linux.rs test_get_home_dir_trusted: ignores HOME env var.
    const std::string old_home = get_env_var("HOME");
    ::setenv("HOME", "/tmp/fake_malicious_home_cppdesk", 1);
    const auto result = get_home_dir_trusted();
    if (old_home.empty()) {
        ::unsetenv("HOME");
    } else {
        ::setenv("HOME", old_home.c_str(), 1);
    }
    if (result.has_value()) {
        REQUIRE(result->is_absolute());
        REQUIRE(fs::is_directory(*result));
        REQUIRE(result->string() != "/tmp/fake_malicious_home_cppdesk");
    }
}

void test_wayland_display_info_and_transform() {
    using namespace base::platform;
    REQUIRE(transform_degrees(0) == 0);
    REQUIRE(transform_degrees(1) == 90);
    REQUIRE(transform_degrees(2) == 180);
    REQUIRE(transform_degrees(3) == 270);
    REQUIRE(transform_degrees(4) == 0);
    REQUIRE(transform_degrees(5) == 90);
    REQUIRE(transform_degrees(6) == 180);
    REQUIRE(transform_degrees(7) == 270);
    REQUIRE(transform_degrees(99) == 0);

    WaylandDisplayInfo d1;
    d1.name = "DP-1";
    d1.x = 0;
    d1.y = 0;
    d1.width = 2560;
    d1.height = 1440;
    d1.logical_size = std::make_pair(1920, 1080);
    d1.refresh_rate = 60000;
    d1.transform = 90;

    WaylandDisplayInfo d2;
    d2.name = "HDMI-A-1";
    d2.x = 1920;
    d2.y = 0;
    d2.width = 1920;
    d2.height = 1080;
    d2.logical_size = std::nullopt;
    d2.refresh_rate = 60000;
    d2.transform = 0;

    const std::string json = serialize_wayland_displays({d1, d2});
    const auto parsed = deserialize_wayland_displays(json);
    REQUIRE(parsed.size() == 2);
    REQUIRE(parsed[0].name == "DP-1");
    REQUIRE(parsed[0].width == 2560);
    const std::optional<std::pair<int32_t, int32_t>> expected_logical = std::make_pair(1920, 1080);
    REQUIRE(parsed[0].logical_size == expected_logical);
    REQUIRE(parsed[0].transform == 90);
    REQUIRE(parsed[1].name == "HDMI-A-1");
    REQUIRE(!parsed[1].logical_size.has_value());
}

void test_wayland_probe_logic() {
    using namespace base::platform::wayland_probe;

    // env_names_wayland_endpoint latches when WAYLAND_DISPLAY or WAYLAND_SOCKET is non-empty.
    reset_probe_state_for_test();
    const std::string old_display = base::platform::get_env_var("WAYLAND_DISPLAY");
    const std::string old_socket = base::platform::get_env_var("WAYLAND_SOCKET");
    ::unsetenv("WAYLAND_DISPLAY");
    ::unsetenv("WAYLAND_SOCKET");
    REQUIRE(!env_names_wayland_endpoint());
    ::setenv("WAYLAND_DISPLAY", "wayland-0", 1);
    REQUIRE(env_names_wayland_endpoint());
    // Even after unsetting, the latch remains true.
    ::unsetenv("WAYLAND_DISPLAY");
    REQUIRE(env_names_wayland_endpoint());

    if (!old_display.empty()) {
        ::setenv("WAYLAND_DISPLAY", old_display.c_str(), 1);
    }
    if (!old_socket.empty()) {
        ::setenv("WAYLAND_SOCKET", old_socket.c_str(), 1);
    }
    reset_probe_state_for_test();

    // wayland_sockets_in: ignores .lock, non-wayland, non-socket; sorts numerically.
    TempDir dir;
    auto make_unix_socket = [](const fs::path& p) {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const std::string s = p.string();
        if (s.size() >= sizeof(addr.sun_path)) {
            ::close(fd);
            return -1;
        }
        std::memcpy(addr.sun_path, s.c_str(), s.size() + 1);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(fd);
            return -1;
        }
        return fd;
    };

    std::vector<int> fds;
    for (const char* name : {"wayland-10", "wayland-2", "wayland-0", "pipewire-0", "wayland-1.lock"}) {
        const int fd = make_unix_socket(dir.path / name);
        if (fd >= 0) fds.push_back(fd);
    }
    // Create a regular file named wayland-5 (must be ignored because not a socket).
    {
        std::ofstream out(dir.path / "wayland-5");
        out << "not a socket";
    }

    const auto sockets = wayland_sockets_in(dir.path);
    REQUIRE(sockets.size() == 3);
    REQUIRE(sockets[0].filename() == "wayland-0");
    REQUIRE(sockets[1].filename() == "wayland-2");
    REQUIRE(sockets[2].filename() == "wayland-10");

    for (int fd : fds) {
        if (fd >= 0) ::close(fd);
    }

    // drain_nonblocking & first_buffered_line on a pipe.
    int pipefd[2] = {-1, -1};
    REQUIRE(::pipe(pipefd) == 0);
    const std::string payload = "wayland-display-probe-v1\n[{\"name\":\"DP-1\"}]\n";
    REQUIRE(::write(pipefd[1], payload.data(), payload.size()) ==
            static_cast<ssize_t>(payload.size()));
    const auto line = first_buffered_line(pipefd[0]);
    REQUIRE(line.has_value());
    REQUIRE(*line == "wayland-display-probe-v1");
    // Write again since first_buffered_line() drained the pipe buffer.
    REQUIRE(::write(pipefd[1], payload.data(), payload.size()) ==
            static_cast<ssize_t>(payload.size()));
    const auto drained = drain_nonblocking(pipefd[0]);
    REQUIRE(drained.has_value());
    REQUIRE(drained->find("wayland-display-probe-v1") != std::string::npos);
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    // Invalid fd returns nullopt.
    REQUIRE(!drain_nonblocking(-1).has_value());

    // detect_compositor_name prefers XDG_CURRENT_DESKTOP.
    const std::string old_desktop = base::platform::get_env_var("XDG_CURRENT_DESKTOP");
    ::setenv("XDG_CURRENT_DESKTOP", "KDE", 1);
    REQUIRE(detect_compositor_name() == "KDE");
    if (old_desktop.empty()) {
        ::unsetenv("XDG_CURRENT_DESKTOP");
    } else {
        ::setenv("XDG_CURRENT_DESKTOP", old_desktop.c_str(), 1);
    }
}

}  // namespace

int main() {
    try {
        test_os_release_parser();
        test_display_server_detection();
        test_kde_gnome_gdm_helpers();
        test_shell_quote_and_home_dir_trusted();
        test_wayland_display_info_and_transform();
        test_wayland_probe_logic();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_base_platform exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_base_platform: all checks passed\n");
    return 0;
}
