// SPDX-License-Identifier: AGPL-3.0-only
// linux_desktop.cpp — C++20 implementation of cross-platform desktop & system
// inspection (systemd/logind sessions, /etc/os-release, machine hardware UUID,
// XDG .desktop entry, macOS launchd plist, and PulseAudio device discovery).
#include <rustdesk/platform_desktop.hpp>

#include <pulsectl/pulsectl.hpp>

#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <sstream>

namespace rustdesk::platform {

namespace {

std::string trim_line(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

std::string strip_quotes(std::string s) {
    s = trim_line(std::move(s));
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                          (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

}  // namespace

std::vector<SystemSessionEntry> list_os_sessions() {
    std::vector<SystemSessionEntry> out;
#ifdef __linux__
    std::error_code ec;
    const std::filesystem::path sess_dir("/run/systemd/sessions");
    if (std::filesystem::is_directory(sess_dir, ec)) {
        for (const auto& ent : std::filesystem::directory_iterator(sess_dir, ec)) {
            if (!ent.is_regular_file(ec)) continue;
            const std::string name = ent.path().filename().string();
            if (name.find('.') != std::string::npos) continue;
            std::ifstream ifs(ent.path());
            if (!ifs) continue;
            SystemSessionEntry s;
            s.session_id = name;
            std::string line;
            while (std::getline(ifs, line)) {
                const auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string k = line.substr(0, eq);
                const std::string v = trim_line(line.substr(eq + 1));
                if (k == "UID") s.uid = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10));
                else if (k == "USER") s.user = v;
                else if (k == "SEAT") s.seat = v;
                else if (k == "TYPE") s.session_type = v;
                else if (k == "STATE") s.active = (v == "active");
            }
            if (!s.user.empty() || !s.session_type.empty()) out.push_back(std::move(s));
        }
    }
    if (out.empty()) {
        SystemSessionEntry cur;
        cur.session_id = "local";
        cur.uid = static_cast<uint32_t>(::getuid());
        if (const char* u = std::getenv("USER")) cur.user = u;
        if (const char* t = std::getenv("XDG_SESSION_TYPE")) cur.session_type = t;
        else if (std::getenv("WAYLAND_DISPLAY")) cur.session_type = "wayland";
        else if (std::getenv("DISPLAY")) cur.session_type = "x11";
        else cur.session_type = "tty";
        cur.active = true;
        out.push_back(std::move(cur));
    }
#endif
    return out;
}

std::string detect_desktop_environment() {
    if (const char* xdg = std::getenv("XDG_CURRENT_DESKTOP"); xdg && *xdg) return xdg;
    if (const char* ds = std::getenv("DESKTOP_SESSION"); ds && *ds) return ds;
    if (std::getenv("WAYLAND_DISPLAY")) return "Wayland";
    if (std::getenv("DISPLAY")) return "X11";
    return "Headless";
}

bool is_process_elevated() {
#ifdef __linux__
    return ::geteuid() == 0;
#else
    return false;
#endif
}

std::string generate_xdg_desktop_entry(const DesktopAppEntry& entry) {
    std::ostringstream oss;
    oss << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Name=" << entry.name << "\n"
        << "Comment=" << entry.comment << "\n"
        << "Exec=" << entry.exec_path << " %u\n"
        << "Icon=" << entry.icon_name << "\n"
        << "Terminal=false\n"
        << "MimeType=x-scheme-handler/rustdesk;\n"
        << "Categories=";
    for (const auto& cat : entry.categories) oss << cat << ";";
    oss << "\n";
    return oss.str();
}

std::string generate_macos_launchd_plist(const std::string& label, const std::string& exe_path) {
    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
           "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        << "<plist version=\"1.0\">\n"
        << "<dict>\n"
        << "  <key>Label</key><string>" << label << "</string>\n"
        << "  <key>ProgramArguments</key>\n"
        << "  <array>\n"
        << "    <string>" << exe_path << "</string>\n"
        << "    <string>--service</string>\n"
        << "  </array>\n"
        << "  <key>RunAtLoad</key><true/>\n"
        << "  <key>KeepAlive</key><true/>\n"
        << "</dict>\n"
        << "</plist>\n";
    return oss.str();
}

std::string get_machine_hardware_id() {
    for (const char* p : {"/etc/machine-id", "/var/lib/dbus/machine-id",
                          "/sys/class/dmi/id/product_uuid"}) {
        std::ifstream ifs(p);
        if (!ifs) continue;
        std::string line;
        if (std::getline(ifs, line)) {
            line = trim_line(std::move(line));
            if (!line.empty()) return line;
        }
    }
    return "cppdesk-machine-fallback";
}

std::string get_os_pretty_name() {
    std::ifstream ifs("/etc/os-release");
    if (ifs) {
        std::string line;
        while (std::getline(ifs, line)) {
            if (line.rfind("PRETTY_NAME=", 0) == 0) {
                return strip_quotes(line.substr(12));
            }
        }
    }
    return "Linux";
}

std::vector<AudioDeviceEntry> list_audio_capture_devices() {
    std::vector<AudioDeviceEntry> out;
    try {
        auto ctrl = pulsectl::SourceController::create();
        const auto devs = ctrl.list_devices();
        const auto def = ctrl.get_default_device();
        for (const auto& d : devs) {
            AudioDeviceEntry e;
            e.name = d.name.value_or("");
            e.description = d.description.value_or(e.name);
            e.is_monitor = (e.name.find(".monitor") != std::string::npos);
            e.is_default = (def.name.has_value() && d.name.has_value() && *def.name == *d.name);
            out.push_back(std::move(e));
        }
    } catch (...) {
        // Headless CI runners without running PulseAudio/PipeWire daemon return empty cleanly.
    }
    return out;
}

}  // namespace rustdesk::platform
