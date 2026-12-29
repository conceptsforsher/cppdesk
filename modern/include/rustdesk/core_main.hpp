// SPDX-License-Identifier: AGPL-3.0-only
// core_main.hpp — C++20 translation of modern src/core_main.rs, src/main.rs,
// src/service.rs, and src/naming.rs (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk {

enum class CliCommand {
    Gui,
    Help,
    Version,
    GetId,
    SetId,
    SetPassword,
    Option,
    ImportConfig,
    ExportConfig,
    Service,
    Server,
    ConnectionManager,
    Connect,
    FileTransfer,
    PortForward,
    Terminal,
    Tray,
    McpStdio,
    InstallService,
    RemoveService,
    CheckStatus,
};

struct CliArgs {
    CliCommand command = CliCommand::Gui;
    std::string target;          // peer ID / host:port / file / value
    std::string password;
    std::string option_key;
    std::string option_value;
    bool has_option_value = false;
    std::string tcp_bind = "0.0.0.0:21118";
    std::string ws_bind;
    std::string port_forward_spec;
    bool headless = false;
    bool allow_ws = false;
    std::vector<std::string> raw_args;
};

// Parses standard RustDesk v1.5.5 CLI flags (--version, --help, --service,
// --server, --cm, --connect, --file-transfer, --port-forward, --terminal,
// --tray, --get-id, --set-id, --password, --option, --import-config,
// --export-config, --mcp-stdio, --install-service, --remove-service).
CliArgs parse_cli_args(int argc, const char* const* argv);
CliArgs parse_cli_args(const std::vector<std::string>& args);

// Renders usage/help banner and version string.
std::string format_help_text();
std::string format_version_text();

// Generates systemd unit file content for Linux service installation.
std::string generate_systemd_service_unit(const std::string& exe_path);

// Optional GUI launcher hook registered by modern/ui (GTK3+Cairo desktop app).
using GuiLauncherFn = std::function<int(const CliArgs&)>;
void register_gui_launcher(GuiLauncherFn launcher);

// Main CLI/service/GUI entry dispatcher.
int run_cli_main(const CliArgs& args);
int run_cli_main(int argc, const char* const* argv);

}  // namespace rustdesk
