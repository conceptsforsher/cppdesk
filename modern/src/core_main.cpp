// SPDX-License-Identifier: AGPL-3.0-only
// core_main.cpp — C++20 implementation of modern src/core_main.rs, src/service.rs,
// and src/naming.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/core_main.hpp>

#include <cppdesk_modern/version.hpp>
#include <hbb_common/config.hpp>
#include <hbb_common/config_ext.hpp>
#include <rustdesk/client/client.hpp>
#include <rustdesk/ipc.hpp>
#include <rustdesk/mcp_stdio.hpp>
#include <rustdesk/server/server.hpp>
#include <rustdesk/ui_cm_interface.hpp>
#include <rustdesk/ui_interface.hpp>

#include <unistd.h>

#include <csignal>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

namespace rustdesk {

namespace {

std::mutex g_launcher_mu;
GuiLauncherFn g_gui_launcher;
std::atomic<bool> g_sig_stop{false};

void signal_handler(int /*sig*/) {
    g_sig_stop.store(true, std::memory_order_release);
}

}  // namespace

void register_gui_launcher(GuiLauncherFn launcher) {
    std::lock_guard<std::mutex> lk(g_launcher_mu);
    g_gui_launcher = std::move(launcher);
}

CliArgs parse_cli_args(int argc, const char* const* argv) {
    std::vector<std::string> vec;
    if (argc > 1 && argv) {
        vec.reserve(static_cast<size_t>(argc - 1));
        for (int i = 1; i < argc; ++i) {
            if (argv[i]) vec.emplace_back(argv[i]);
        }
    }
    return parse_cli_args(vec);
}

CliArgs parse_cli_args(const std::vector<std::string>& args) {
    CliArgs out;
    out.raw_args = args;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next_val = [&]() -> std::string {
            if (i + 1 < args.size()) return args[++i];
            return {};
        };
        if (a == "--help" || a == "-h") {
            out.command = CliCommand::Help;
        } else if (a == "--version" || a == "-v") {
            out.command = CliCommand::Version;
        } else if (a == "--get-id") {
            out.command = CliCommand::GetId;
        } else if (a == "--set-id") {
            out.command = CliCommand::SetId;
            out.target = next_val();
        } else if (a == "--password") {
            if (out.command == CliCommand::Gui) {
                out.command = CliCommand::SetPassword;
                out.target = next_val();
            } else {
                out.password = next_val();
            }
        } else if (a == "--option") {
            out.command = CliCommand::Option;
            out.option_key = next_val();
            if (i + 1 < args.size() && !args[i + 1].empty() && args[i + 1][0] != '-') {
                out.option_value = args[++i];
                out.has_option_value = true;
            }
        } else if (a == "--import-config") {
            out.command = CliCommand::ImportConfig;
            out.target = next_val();
        } else if (a == "--export-config") {
            out.command = CliCommand::ExportConfig;
        } else if (a == "--service") {
            out.command = CliCommand::Service;
        } else if (a == "--server") {
            out.command = CliCommand::Server;
        } else if (a == "--cm") {
            out.command = CliCommand::ConnectionManager;
        } else if (a == "--connect") {
            out.command = CliCommand::Connect;
            out.target = next_val();
        } else if (a == "--file-transfer") {
            out.command = CliCommand::FileTransfer;
            out.target = next_val();
        } else if (a == "--port-forward") {
            out.command = CliCommand::PortForward;
            out.target = next_val();
            if (i + 1 < args.size() && args[i + 1][0] != '-') {
                out.port_forward_spec = args[++i];
            }
        } else if (a == "--terminal") {
            out.command = CliCommand::Terminal;
            out.target = next_val();
        } else if (a == "--tray") {
            out.command = CliCommand::Tray;
        } else if (a == "--mcp-stdio") {
            out.command = CliCommand::McpStdio;
        } else if (a == "--install-service") {
            out.command = CliCommand::InstallService;
        } else if (a == "--remove-service") {
            out.command = CliCommand::RemoveService;
        } else if (a == "--status") {
            out.command = CliCommand::CheckStatus;
        } else if (a == "--bind") {
            out.tcp_bind = next_val();
        } else if (a == "--ws-bind") {
            out.ws_bind = next_val();
            out.allow_ws = true;
        } else if (a == "--headless") {
            out.headless = true;
        }
    }
    return out;
}

std::string format_version_text() {
    std::ostringstream oss;
    oss << "cppdesk_modern " << cppdesk_modern::kVersion << " (RustDesk v1.5.5 C++20 port, built "
        << cppdesk_modern::kBuildDate << ")";
    return oss.str();
}

std::string format_help_text() {
    std::ostringstream oss;
    oss << format_version_text() << "\n"
        << "License: AGPL-3.0-only\n\n"
        << "Usage: cppdesk_modern [OPTIONS]\n\n"
        << "Options:\n"
        << "  -h, --help                   Show this help text and exit\n"
        << "  -v, --version                Print version and build metadata\n"
        << "      --get-id                 Print local RustDesk ID\n"
        << "      --set-id <ID>            Set custom local RustDesk ID\n"
        << "      --password <PW>          Set permanent password (or supply password to --connect)\n"
        << "      --option <KEY> [VAL]     Read or write a configuration option\n"
        << "      --import-config <STR>    Import custom server config string\n"
        << "      --export-config          Export custom server config string\n"
        << "      --service                Run background RustDesk host service + IPC daemon\n"
        << "      --server                 Run standalone direct TCP/WebSocket host server\n"
        << "      --bind <ADDR:PORT>       Direct TCP listen address (default 0.0.0.0:21118)\n"
        << "      --ws-bind <ADDR:PORT>    Direct WebSocket listen address\n"
        << "      --cm                     Launch incoming Connection Manager window\n"
        << "      --connect <HOST:PORT>    Connect remote desktop session\n"
        << "      --file-transfer <TARGET> Open file transfer session\n"
        << "      --port-forward <T> <R>   Open multiplexed port-forward tunnel\n"
        << "      --terminal <TARGET>      Open interactive remote POSIX terminal\n"
        << "      --tray                   Run system tray daemon\n"
        << "      --mcp-stdio              Run Model Context Protocol (MCP) JSON-RPC 2.0 server\n"
        << "      --install-service        Emit systemd service unit definition\n"
        << "      --remove-service         Print systemd service removal instructions\n"
        << "      --status                 Print local ID, server config, and service status\n"
        << "      --headless               Do not launch graphical desktop UI\n";
    return oss.str();
}

std::string generate_systemd_service_unit(const std::string& exe_path) {
    std::ostringstream oss;
    oss << "[Unit]\n"
        << "Description=CppDesk Modern Remote Desktop Service (RustDesk C++20)\n"
        << "After=network-online.target graphical.target\n"
        << "Wants=network-online.target\n\n"
        << "[Service]\n"
        << "Type=simple\n"
        << "ExecStart=" << exe_path << " --service\n"
        << "Restart=on-failure\n"
        << "RestartSec=3\n"
        << "LimitNOFILE=100000\n\n"
        << "[Install]\n"
        << "WantedBy=multi-user.target\n";
    return oss.str();
}

int run_cli_main(int argc, const char* const* argv) {
    return run_cli_main(parse_cli_args(argc, argv));
}

int run_cli_main(const CliArgs& args) {
    ui::UiInterface ui_model;

    switch (args.command) {
        case CliCommand::Help:
            std::cout << format_help_text();
            return 0;
        case CliCommand::Version:
            std::cout << format_version_text() << "\n";
            return 0;
        case CliCommand::GetId:
            std::cout << ui_model.get_id() << "\n";
            return 0;
        case CliCommand::SetId:
            if (!ui_model.set_id(args.target)) {
                std::cerr << "Failed to set ID\n";
                return 1;
            }
            return 0;
        case CliCommand::SetPassword:
            if (!ui_model.set_permanent_password(args.target)) {
                std::cerr << "Failed to set permanent password\n";
                return 1;
            }
            return 0;
        case CliCommand::Option:
            if (args.option_key.empty()) {
                std::cerr << "Missing option key\n";
                return 1;
            }
            if (args.has_option_value) {
                ui_model.set_option(args.option_key, args.option_value);
            } else {
                std::cout << ui_model.get_option(args.option_key) << "\n";
            }
            return 0;
        case CliCommand::ImportConfig:
            if (!ui_model.import_server_config_encoded(args.target)) {
                std::cerr << "Invalid server config string\n";
                return 1;
            }
            return 0;
        case CliCommand::ExportConfig:
            std::cout << ui_model.export_server_config_encoded() << "\n";
            return 0;
        case CliCommand::CheckStatus: {
            const auto st = ui_model.snapshot();
            const auto sc = ui_model.get_server_config();
            std::cout << "ID: " << st.my_id << "\n"
                      << "Version: " << st.version << "\n"
                      << "Permanent Password: " << (st.has_permanent_password ? "set" : "unset")
                      << "\n"
                      << "2FA Enabled: " << (st.has_2fa ? "yes" : "no") << "\n"
                      << "ID Server: " << (sc.id_server.empty() ? "(default)" : sc.id_server)
                      << "\n";
            return 0;
        }
        case CliCommand::InstallService:
            std::cout << generate_systemd_service_unit("/usr/bin/cppdesk_modern");
            return 0;
        case CliCommand::RemoveService:
            std::cout << "To remove service: systemctl disable --now cppdesk.service && "
                         "rm -f /etc/systemd/system/cppdesk.service\n";
            return 0;
        case CliCommand::McpStdio: {
            mcp::McpServer srv("cppdesk-mcp", cppdesk_modern::kVersion);
            srv.register_default_tools();
            (void)srv.serve_stdio(std::cin, std::cout);
            return 0;
        }
        case CliCommand::Service:
        case CliCommand::Server: {
            g_sig_stop.store(false, std::memory_order_release);
            std::signal(SIGINT, signal_handler);
            std::signal(SIGTERM, signal_handler);

            server::ServerStartOptions sopts;
            sopts.auth.id = ui_model.get_id();
            sopts.auth.version = ui_model.app_version();
            sopts.auth.temporary_password = ui_model.get_temporary_password();
            const auto [pstorage, psalt] = hbb_common::get_local_permanent_password_storage_and_salt();
            if (!pstorage.empty()) {
                sopts.auth.permanent_password = pstorage;
                if (!psalt.empty()) sopts.auth.salt = psalt;
            }
            sopts.auth.approve_mode = ui_model.get_approve_mode();
            sopts.auth.totp = auth_2fa::get_2fa();
            sopts.tcp_bind_addr = args.tcp_bind;
            sopts.ws_bind_addr = args.ws_bind;
            sopts.auto_start_video_pump = true;

            server::RustDeskServer srv(std::move(sopts));
            if (!srv.start()) {
                std::cerr << "Failed to start RustDeskServer\n";
                return 1;
            }

            ipc::IpcServer ipc_srv;
            if (args.command == CliCommand::Service) {
                const std::string sock_path = hbb_common::ipc_path_for_uid(::getuid(), "");
                (void)ipc_srv.start(sock_path, ipc::make_default_service_ipc_handler());
            }

            while (!g_sig_stop.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            ipc_srv.stop();
            srv.stop();
            return 0;
        }
        case CliCommand::Gui:
        case CliCommand::ConnectionManager:
        case CliCommand::Connect:
        case CliCommand::FileTransfer:
        case CliCommand::PortForward:
        case CliCommand::Terminal:
        case CliCommand::Tray: {
            if (!args.headless) {
                GuiLauncherFn launcher;
                {
                    std::lock_guard<std::mutex> lk(g_launcher_mu);
                    launcher = g_gui_launcher;
                }
                if (launcher) return launcher(args);
            }
            if (args.command == CliCommand::Connect && !args.target.empty()) {
                client::ClientConnectOptions copts;
                copts.remote_id = args.target;
                copts.password = args.password;
                client::RustDeskClient cli;
                const auto res = cli.connect_tcp(args.target, copts);
                if (!res.success) {
                    std::cerr << "Connect failed: " << res.error << "\n";
                    return 1;
                }
                std::cout << "Connected to " << res.peer_info.hostname() << " ("
                          << res.peer_info.platform() << ")\n";
                cli.disconnect();
                return 0;
            }
            std::cout << format_help_text();
            return 0;
        }
    }
    return 0;
}

}  // namespace rustdesk
