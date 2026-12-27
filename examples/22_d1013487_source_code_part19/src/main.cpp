// main.cpp — полная точка входа cppdesk (перевод src/main.rs, step 22, часть 19 d1013487).
//
// Поддерживает все режимы работы RustDesk 1.1.2:
//   --version                 печать версии и выход
//   --service                 супервизор системного сервиса (platform::start_os_service)
//   --server / -s             серверный демон (start_server(true, true))
//   --import-config <path>    импорт конфигурации
//   --remove <path>           отложенное удаление файла после обновления
//   --uninstall / --update / --reinstall  (Windows)
//   -p <id:local:remote[:host]>           CLI проброс портов (cli::start_one_port_forward)
//   --cm                      окно менеджера подключений
//   --connect / --file-transfer / --port-forward / --rdp / --play / --install / --tray
//   (без аргументов)          запуск фонового сервера + главного окна GTK3

#include <rustdesk/cli.hpp>
#include <rustdesk/common.hpp>
#include <rustdesk/platform.hpp>
#include <rustdesk/server.hpp>
#include <rustdesk/ui.hpp>

#include <cppdesk/version.hpp>
#include <hbb_common/config.hpp>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

int run_cli_port_forward(const std::string& spec) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t pos = spec.find(':', start);
        if (pos == std::string::npos) {
            parts.push_back(spec.substr(start));
            break;
        }
        parts.push_back(spec.substr(start, pos - start));
        start = pos + 1;
    }
    if (parts.size() < 3) {
        std::cerr << "Wrong port-forward options (expected remote-id:local-port:remote-port[:remote-host])\n";
        return 1;
    }
    int32_t local_port = 0;
    int32_t remote_port = 0;
    try {
        local_port = std::stoi(parts[1]);
    } catch (...) {
        std::cerr << "Wrong local-port\n";
        return 1;
    }
    try {
        remote_port = std::stoi(parts[2]);
    } catch (...) {
        std::cerr << "Wrong remote-port\n";
        return 1;
    }
    const std::string remote_host = (parts.size() > 3 && !parts[3].empty()) ? parts[3] : "localhost";
    rustdesk::cli::start_one_port_forward(parts[0], local_port, remote_host, remote_port);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }

    if (!args.empty() && (args[0] == "--version" || args[0] == "-V")) {
        std::cout << cppdesk::kVersion << '\n';
        return 0;
    }

    if (!args.empty() && (args[0] == "--help" || args[0] == "-h")) {
        std::cout << "cppdesk " << cppdesk::kVersion << " (C++20 translation of RustDesk)\n"
                  << "Usage: cppdesk [OPTIONS]\n"
                  << "  --version                            Print version\n"
                  << "  --service                            Start OS service supervisor\n"
                  << "  --server, -s                         Start desktop server daemon\n"
                  << "  --cm                                 Start connection manager UI\n"
                  << "  --connect <id>                       Connect to remote desktop\n"
                  << "  --file-transfer <id>                 Open file transfer session\n"
                  << "  --port-forward <id> [lp rh rp]       Open port forwarding UI\n"
                  << "  -p <id:local:remote[:host]>          Headless CLI port forward\n"
                  << "  --rdp <id>                           Start RDP tunnel\n"
                  << "  --play <file>                        Connect using .rustdesk file\n"
                  << "  --install                            Open installer UI\n"
                  << "  --tray                               Run system tray icon\n"
                  << "  --import-config <path>               Import config file\n"
                  << "  --remove <path>                      Remove file after 1s\n";
        return 0;
    }

    if (args.empty()) {
        std::thread([]() { rustdesk::start_server(false, false); }).detach();
    } else if (args[0] == "-p" && args.size() >= 2) {
        return run_cli_port_forward(args[1]);
    } else if (args[0] == "--uninstall") {
#if defined(_WIN32)
        try {
            rustdesk::platform::uninstall_me();
        } catch (const std::exception& e) {
            std::cerr << "Failed to uninstall: " << e.what() << '\n';
        }
#endif
        return 0;
    } else if (args[0] == "--update") {
#if defined(_WIN32)
        try {
            rustdesk::platform::update_me();
        } catch (const std::exception&) {
        }
#endif
        return 0;
    } else if (args[0] == "--reinstall") {
#if defined(_WIN32)
        try {
            rustdesk::platform::uninstall_me();
        } catch (...) {
        }
        try {
            rustdesk::platform::install_me("desktopicon startmenu");
        } catch (...) {
        }
#endif
        return 0;
    } else if (args[0] == "--remove") {
        if (args.size() == 2) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::error_code ec;
            std::filesystem::remove(args[1], ec);
        }
        return 0;
    } else if (args[0] == "--service") {
        rustdesk::platform::start_os_service();
        return 0;
    } else if (args[0] == "--server" || args[0] == "-s") {
        rustdesk::start_server(true, true);
        return 0;
    } else if (args[0] == "--import-config") {
        if (args.size() == 2) {
            hbb_common::import_config(args[1]);
        }
        return 0;
    }

    rustdesk::ui::start(args);
    return 0;
}
