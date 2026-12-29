// SPDX-License-Identifier: AGPL-3.0-only
// privacy_mode_linux.hpp — C++20 translation of modern
// src/privacy_mode/linux/{kwin,wayland}.rs and src/platform/gtk_sudo.rs
// (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <rustdesk/privacy_mode.hpp>

#include <string>
#include <vector>

namespace rustdesk {

namespace privacy_mode {

// KDE KWin D-Bus scripting privacy backend (org.kde.KWin /Scripting) that dims
// physical displays during remote privacy sessions and restores them on exit.
class KWinPrivacyBackend : public PrivacyBackend {
public:
    std::string impl_key() const override { return "linux-kwin"; }
    bool is_supported() const override;
    bool turn_on(int32_t conn_id, std::string& err_out) override;
    bool turn_off(int32_t conn_id, std::string& err_out) override;
    bool is_on() const override { return active_; }
    bool block_local_input(bool block) override;

    // Generates the KWin JS privacy dimming script loaded via D-Bus.
    static std::string generate_kwin_script();

private:
    bool active_ = false;
    bool input_blocked_ = false;
    int script_id_ = -1;
};

// Wayland privacy mode backend (blanking physical output / compositor DPMS off).
class WaylandPrivacyBackend : public PrivacyBackend {
public:
    std::string impl_key() const override { return kImplWaylandDbus; }
    bool is_supported() const override;
    bool turn_on(int32_t conn_id, std::string& err_out) override;
    bool turn_off(int32_t conn_id, std::string& err_out) override;
    bool is_on() const override { return active_; }
    bool block_local_input(bool block) override;

private:
    bool active_ = false;
    bool input_blocked_ = false;
};

}  // namespace privacy_mode

namespace platform {

enum class SudoHelperKind {
    Pkexec,
    GtkSudo,
    Zenity,
    KDialog,
    SudoAskpass,
};

struct SudoCommandSpec {
    SudoHelperKind kind = SudoHelperKind::Pkexec;
    std::string executable;
    std::vector<std::string> args;
};

// Detects the preferred graphical privilege escalation helper installed on Linux.
SudoCommandSpec build_sudo_command(
    const std::string& target_binary, const std::vector<std::string>& target_args,
    const std::string& prompt = "CppDesk requires administrator privileges");

// Sanitizes a command argument for safe shell/desktop display (rejects NUL/newlines).
bool is_safe_sudo_arg(const std::string& arg);

}  // namespace platform

}  // namespace rustdesk
