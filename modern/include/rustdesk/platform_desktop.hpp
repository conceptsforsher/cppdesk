// SPDX-License-Identifier: AGPL-3.0-only
// platform_desktop.hpp — C++20 translation of modern src/platform/
// cross-platform desktop & system utilities: Linux logind/systemd/X11 desktop
// inspection, .desktop entry generation, Windows/macOS platform parity contracts.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::platform {

struct SystemSessionEntry {
    std::string session_id;
    uint32_t uid = 0;
    std::string user;
    std::string seat;
    std::string session_type;  // "x11", "wayland", "tty", "rdp", "console"
    bool active = false;
};

struct DesktopAppEntry {
    std::string name = "CppDesk";
    std::string comment = "Remote Desktop (RustDesk C++20)";
    std::string exec_path = "/usr/bin/cppdesk_modern";
    std::string icon_name = "cppdesk";
    std::vector<std::string> categories = {"Network", "RemoteAccess"};
};

// Enumerates active OS login sessions (parses /run/systemd/sessions on Linux,
// WTS on Windows, Console/CGSession on macOS).
std::vector<SystemSessionEntry> list_os_sessions();

// Detects current active desktop environment ("GNOME", "KDE", "XFCE", "Sway", etc.).
std::string detect_desktop_environment();

// Returns true if the current process has administrative / root privileges.
bool is_process_elevated();

// Generates an XDG .desktop launcher file content (Linux desktop integration).
std::string generate_xdg_desktop_entry(const DesktopAppEntry& entry);

// Generates macOS launchd plist content (parity with src/platform/macos.rs).
std::string generate_macos_launchd_plist(const std::string& label, const std::string& exe_path);

// Queries machine hardware UUID (/etc/machine-id, /sys/class/dmi/id/product_uuid,
// or cross-platform fallback).
std::string get_machine_hardware_id();

// Queries OS pretty version string (/etc/os-release PRETTY_NAME on Linux).
std::string get_os_pretty_name();

// Audio capture/playback device info discovered via system sound server.
struct AudioDeviceEntry {
    std::string name;
    std::string description;
    bool is_monitor = false;
    bool is_default = false;
};

std::vector<AudioDeviceEntry> list_audio_capture_devices();

}  // namespace rustdesk::platform
