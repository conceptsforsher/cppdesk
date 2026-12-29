// SPDX-License-Identifier: AGPL-3.0-only
// gtk_app.cpp — GTK3 + Cairo Desktop Application Orchestrator for CppDesk Modern.
#include <rustdesk/ui/gtk_app.hpp>
#include <rustdesk/ui/gtk_extras.hpp>

#include <iostream>

namespace rustdesk::ui::gtk {

int run_desktop_app(const CliArgs& args) {
    int argc = 0;
    char** argv = nullptr;
    if (!gtk_init_check(&argc, &argv)) {
        std::cerr << "Unable to initialize GTK3 display (set DISPLAY or use --headless)\n";
        return 1;
    }

    apply_theme(ThemeMode::Dark);

    UiInterface ui_model;
    ConnectionManagerModel cm_model;
    trusted_devices::Grants trusted_grants;
    AccountAndAuditClient audit_client;
    PluginRegistry plugin_registry;

    std::vector<std::unique_ptr<RemoteSessionWindow>> remote_windows;
    std::vector<std::unique_ptr<CameraViewerWindow>> camera_windows;
    std::vector<std::unique_ptr<FileTransferWindow>> ft_windows;
    std::vector<std::unique_ptr<TerminalWindow>> term_windows;
    std::vector<std::unique_ptr<PortForwardWindow>> pf_windows;
    std::unique_ptr<SettingsDialog> settings_dlg;
    std::unique_ptr<ConnectionManagerWindow> cm_win;
    std::unique_ptr<PeerManagementDialog> peers_dlg;
    std::unique_ptr<TrustedDevicesDialog> trusted_dlg;
    std::unique_ptr<AuditAndPluginsDialog> audit_dlg;

    auto launch_session = [&](const std::string& target, client::ClientMode mode,
                              const std::string& initial_pw, GtkWindow* parent) {
        std::string pw = initial_pw;
        if (pw.empty()) {
            const auto pr = show_password_dialog(parent, target);
            if (!pr.accepted) return;
            pw = pr.password;
        }

        auto ctrl = std::make_shared<SessionController>(target);
        client::ClientConnectOptions copts;
        copts.remote_id = target;
        copts.password = pw;
        copts.mode = mode;

        auto res = ctrl->connect_tcp(target, copts);
        if (!res.success && res.two_fa_required) {
            const auto tfa = show_totp_dialog(parent, target, res.enable_trusted_devices);
            if (!tfa.accepted) return;
            copts.totp_code = tfa.code;
            copts.trust_this_device = tfa.trust_this_device;
            res = ctrl->connect_tcp(target, copts);
        }
        if (!res.success) {
            show_message_dialog(parent, GTK_MESSAGE_ERROR, tr("Connection Error"), res.error);
            return;
        }

        PeerCard card;
        card.id = target;
        card.hostname = res.peer_info.hostname();
        card.username = res.peer_info.username();
        card.platform = res.peer_info.platform();
        ui_model.upsert_recent_peer(card);

        if (mode == client::ClientMode::FileTransfer) {
            auto w = std::make_unique<FileTransferWindow>(ctrl);
            w->refresh_remote("");
            w->show();
            ft_windows.push_back(std::move(w));
        } else if (mode == client::ClientMode::Terminal) {
            auto w = std::make_unique<TerminalWindow>(ctrl);
            w->show();
            term_windows.push_back(std::move(w));
        } else if (mode == client::ClientMode::PortForward) {
            auto w = std::make_unique<PortForwardWindow>(ctrl);
            w->show();
            pf_windows.push_back(std::move(w));
        } else if (mode == client::ClientMode::ViewCamera) {
            auto w = std::make_unique<CameraViewerWindow>(ctrl);
            w->show();
            camera_windows.push_back(std::move(w));
        } else {
            auto w = std::make_unique<RemoteSessionWindow>(ctrl);
            w->set_on_open_file_transfer([&](std::shared_ptr<SessionController> sc) {
                auto fw = std::make_unique<FileTransferWindow>(std::move(sc));
                fw->refresh_remote("");
                fw->show();
                ft_windows.push_back(std::move(fw));
            });
            w->set_on_open_terminal([&](std::shared_ptr<SessionController> sc) {
                auto tw = std::make_unique<TerminalWindow>(std::move(sc));
                tw->show();
                term_windows.push_back(std::move(tw));
            });
            w->set_on_open_port_forward([&](std::shared_ptr<SessionController> sc) {
                auto pw_win = std::make_unique<PortForwardWindow>(std::move(sc));
                pw_win->show();
                pf_windows.push_back(std::move(pw_win));
            });
            w->show();
            remote_windows.push_back(std::move(w));
        }
    };

    if (args.command == CliCommand::ConnectionManager) {
        cm_win = std::make_unique<ConnectionManagerWindow>(&cm_model);
        g_signal_connect(cm_win->window(), "destroy", G_CALLBACK(gtk_main_quit), nullptr);
        cm_win->show();
        gtk_main();
        return 0;
    }

    MainWindow main_win(&ui_model, &cm_model);
    g_signal_connect(main_win.window(), "destroy", G_CALLBACK(gtk_main_quit), nullptr);

    main_win.set_on_connect([&](const std::string& target, client::ClientMode mode) {
        launch_session(target, mode, "", GTK_WINDOW(main_win.window()));
        main_win.refresh_peer_tabs();
    });
    main_win.set_on_open_settings([&]() {
        if (!settings_dlg) {
            settings_dlg =
                std::make_unique<SettingsDialog>(GTK_WINDOW(main_win.window()), &ui_model);
        }
        settings_dlg->show();
    });
    main_win.set_on_open_cm([&]() {
        if (!cm_win) cm_win = std::make_unique<ConnectionManagerWindow>(&cm_model);
        cm_win->refresh_clients();
        cm_win->show();
    });
    main_win.set_on_open_peers_mgr([&]() {
        if (!peers_dlg) {
            peers_dlg =
                std::make_unique<PeerManagementDialog>(GTK_WINDOW(main_win.window()), &ui_model);
        }
        peers_dlg->reload_lan();
        peers_dlg->show();
    });
    main_win.set_on_open_trusted_devices([&]() {
        if (!trusted_dlg) {
            trusted_dlg = std::make_unique<TrustedDevicesDialog>(GTK_WINDOW(main_win.window()),
                                                                 &trusted_grants);
        }
        trusted_dlg->reload();
        trusted_dlg->show();
    });
    main_win.set_on_open_audit_plugins([&]() {
        if (!audit_dlg) {
            audit_dlg = std::make_unique<AuditAndPluginsDialog>(GTK_WINDOW(main_win.window()),
                                                                &audit_client, &plugin_registry);
        }
        audit_dlg->reload();
        audit_dlg->show();
    });

    main_win.show();

    if ((args.command == CliCommand::Connect || args.command == CliCommand::FileTransfer ||
         args.command == CliCommand::Terminal || args.command == CliCommand::PortForward) &&
        !args.target.empty()) {
        client::ClientMode m = client::ClientMode::RemoteDesktop;
        if (args.command == CliCommand::FileTransfer) m = client::ClientMode::FileTransfer;
        else if (args.command == CliCommand::Terminal) m = client::ClientMode::Terminal;
        else if (args.command == CliCommand::PortForward) m = client::ClientMode::PortForward;
        launch_session(args.target, m, args.password, GTK_WINDOW(main_win.window()));
    }

    gtk_main();
    return 0;
}

}  // namespace rustdesk::ui::gtk
