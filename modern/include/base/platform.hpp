// SPDX-License-Identifier: AGPL-3.0-only
// platform.hpp — translation of modern libs/base/src/platform/
// (mod.rs, linux.rs, linux/wayland_probe.rs, windows.rs, macos.rs).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace base::platform {

// --- Constants (linux.rs) ---------------------------------------------------

inline constexpr const char* kDisplayServerWayland = "wayland";
inline constexpr const char* kDisplayServerX11 = "x11";
inline constexpr const char* kDisplayDesktopKde = "KDE";
inline constexpr const char* kXdgCurrentDesktop = "XDG_CURRENT_DESKTOP";
inline constexpr const char* kXdgSessionType = "XDG_SESSION_TYPE";
inline constexpr const char* kForcedDisplayServerEnv = "RUSTDESK_FORCED_DISPLAY_SERVER";
inline constexpr const char* kWaylandDisplayProbeArg = "--wayland-display-probe";
inline constexpr const char* kWaylandProbeMagic = "wayland-display-probe-v1";

// --- Distro info (/etc/os-release) ------------------------------------------

struct DistroInfo {
    std::string name;
    std::string id;
    std::string id_like;
    std::string version_id;
    std::string pretty_name;

    bool operator==(const DistroInfo&) const = default;
};

// Parses /etc/os-release formatted text (double quotes stripped).
DistroInfo parse_os_release(const std::string& content);
// Reads /etc/os-release (or the given path) and returns parsed DistroInfo.
DistroInfo load_distro_info_from_file(const std::string& path);
// Cached production DistroInfo (equivalent to `lazy_static! DISTRO`).
DistroInfo get_distro();
void reset_distro_cache_for_test();

// --- Display server & session helpers ---------------------------------------

enum class DisplayServer {
    X11,
    Wayland,
    Unknown,
};

DisplayServer parse_display_server(const std::string& value);
std::string display_server_to_string(DisplayServer server);

// Linux/Wayland/Session queries (linux.rs):
std::string get_env_var(const std::string& key);
bool is_kde();
bool is_kde_session();
bool is_gnome_session();
bool is_gdm_user(const std::string& username);
bool is_desktop_wayland();
bool is_x11_or_headless();
bool is_root();

std::string get_display_server();
std::string get_display_server_of_session(const std::string& session);

std::vector<std::string> get_values_of_seat0(const std::vector<size_t>& indices);
std::vector<std::string> get_values_of_seat0_with_gdm_wayland(const std::vector<size_t>& indices);
std::string get_active_userid();
std::string get_active_username();

bool is_active(const std::string& sid);
bool is_active_and_seat0(const std::string& sid);
bool is_session_locked(const std::string& sid);

// Shell execution helper matching upstream `run_cmds` (keeps trailing newline).
std::string run_cmds(const std::string& cmds);
// Single-quote shell escaping (linux.rs `shell_quote`).
std::string shell_quote(const std::string& s);
// Trusted home directory lookup via getpwuid (linux.rs `get_home_dir_trusted`).
std::optional<std::filesystem::path> get_home_dir_trusted();
// Posts a desktop notification via notify-send/zenity/kdialog/xmessage.
void system_message(const std::string& title, const std::string& msg, bool forever);

// --- Wayland display info & probe -------------------------------------------

struct WaylandDisplayInfo {
    std::string name;
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
    std::optional<std::pair<int32_t, int32_t>> logical_size;
    int32_t refresh_rate = 0;
    int32_t transform = 0;
};

std::string serialize_wayland_displays(const std::vector<WaylandDisplayInfo>& displays);
std::vector<WaylandDisplayInfo> deserialize_wayland_displays(const std::string& json);

// Converts Wireland wl_output transform enum values (0..7) to degrees.
int32_t transform_degrees(int32_t wl_output_transform);

namespace wayland_probe {

// Upstream `env_names_wayland_endpoint()`: latches whether WAYLAND_DISPLAY or
// WAYLAND_SOCKET was non-empty in this process.
bool env_names_wayland_endpoint();

// Scans `dir` for `wayland-*` Unix sockets (excluding `.lock`), sorted by
// numeric display suffix ascending (non-numeric last).
std::vector<std::filesystem::path> wayland_sockets_in(const std::filesystem::path& dir);

// Derives `/run/user/<uid>` from seat0 uid (including GDM/Wayland greeter).
std::filesystem::path seat0_runtime_dir();

// Drops privileges to the owner of `dir` when running as root; refuses if
// uid == 0 or if setgid/setuid fails.
void drop_to_dir_owner(const std::filesystem::path& dir);

// Reads buffered bytes non-blocking (capped at 64 KiB). Returns nullopt if
// fd invalid or fcntl fails.
std::optional<std::string> drain_nonblocking(int fd);

// Parses first line / full output of probe subprocess.
std::optional<std::string> first_buffered_line(int fd);

// Connects to the first usable wayland socket in `dir` and returns parsed
// display list (throws if none usable).
std::vector<WaylandDisplayInfo> probe_runtime_dir(const std::filesystem::path& dir);

// Full parent-side runtime-dir probe with subprocess isolation & 2s deadline.
std::vector<WaylandDisplayInfo> wayland_displays_from_runtime_dir(bool named_endpoint);

// Entry point for the isolated probe child process.
int wayland_display_probe_child_main();

// Compositor identification & portal/pipewire availability checks.
std::string detect_compositor_name();
bool is_portal_available();
bool is_pipewire_available();

// Resets latched probe flags for unit tests.
void reset_probe_state_for_test();

}  // namespace wayland_probe

// --- Breakdown signal handler (mod.rs, non-debug builds) --------------------

void register_breakdown_handler(std::function<void()> callback);

// --- Windows-specific (windows.rs) ------------------------------------------

void start_cpu_performance_monitor();
std::optional<double> cpu_usage_one_minute();
void sync_cpu_usage(std::optional<double> cpu_usage);
bool is_windows_version_or_greater(uint32_t os_major, uint32_t os_minor, uint32_t build_number,
                                   uint32_t service_pack_major, uint32_t service_pack_minor);

// --- macOS-specific (macos.rs) ----------------------------------------------

std::string alert(const std::string& app, const std::string& alert_type,
                  const std::string& title, const std::string& message,
                  const std::vector<std::string>& buttons);

}  // namespace base::platform
