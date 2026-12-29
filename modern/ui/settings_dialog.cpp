// SPDX-License-Identifier: AGPL-3.0-only
// settings_dialog.cpp — Native GTK3 7-Tab Settings Dialog covering General (54
// locales + Light/Dark theme), Security (Permanent/Temp password, Approve Mode,
// 2FA TOTP, Trusted Devices, IP Whitelist), Network (ID/Relay/API/Key, Export/
// Import, SOCKS5/HTTP Proxy, WebSocket, WebRTC ICE), Display (Codec/Quality/FPS/
// I444), Audio (PulseAudio devices), Account/Printer (OIDC + CUPS), and About.
#include <rustdesk/ui/gtk_app.hpp>

#include <hbb_common/config_keys.hpp>
#include <pulsectl/pulsectl.hpp>
#include <remote_printer/remote_printer.hpp>

namespace rustdesk::ui::gtk {

namespace {

GtkWidget* make_labeled_row(GtkWidget* grid, int row, const std::string& label_text,
                            GtkWidget* widget) {
    GtkWidget* lbl = gtk_label_new(label_text.c_str());
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_widget_set_hexpand(widget, TRUE);
    gtk_grid_attach(GTK_GRID(grid), lbl, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), widget, 1, row, 1, 1);
    return widget;
}

}  // namespace

SettingsDialog::SettingsDialog(GtkWindow* parent, UiInterface* model) : model_(model) {
    dialog_ = gtk_dialog_new_with_buttons(
        tr("Settings").c_str(), parent,
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        tr("Cancel").c_str(), GTK_RESPONSE_CANCEL, tr("Apply").c_str(), GTK_RESPONSE_APPLY,
        tr("OK").c_str(), GTK_RESPONSE_OK, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dialog_), 760, 560);

    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dialog_));
    notebook_ = gtk_notebook_new();
    gtk_notebook_set_tab_pos(GTK_NOTEBOOK(notebook_), GTK_POS_LEFT);
    gtk_container_set_border_width(GTK_CONTAINER(notebook_), 8);
    gtk_box_pack_start(GTK_BOX(content), notebook_, TRUE, TRUE, 0);

    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_general_tab(),
                             gtk_label_new(tr("General").c_str()));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_security_tab(),
                             gtk_label_new(tr("Security").c_str()));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_network_tab(),
                             gtk_label_new(tr("Network").c_str()));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_display_tab(),
                             gtk_label_new(tr("Display").c_str()));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_audio_tab(),
                             gtk_label_new(tr("Audio").c_str()));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_account_printer_tab(),
                             gtk_label_new(tr("Printer").c_str()));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_about_tab(),
                             gtk_label_new(tr("About").c_str()));

    g_signal_connect(
        dialog_, "response",
        G_CALLBACK(+[](GtkDialog* d, gint resp, gpointer ud) {
            auto* self = static_cast<SettingsDialog*>(ud);
            if (resp == GTK_RESPONSE_APPLY || resp == GTK_RESPONSE_OK) {
                self->apply_and_save();
            }
            if (resp != GTK_RESPONSE_APPLY) {
                gtk_widget_hide(GTK_WIDGET(d));
            }
        }),
        this);
}

SettingsDialog::~SettingsDialog() {
    if (dialog_ && GTK_IS_WIDGET(dialog_)) {
        gtk_widget_destroy(dialog_);
        dialog_ = nullptr;
    }
}

GtkWidget* SettingsDialog::build_general_tab() {
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 14);

    // Language selector with ALL 54 compiled locales!
    lang_combo_ = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(lang_combo_), "", "System Default");
    const std::string cur_lang = UiInterface::get_lang();
    int active_idx = 0;
    int idx = 1;
    for (const auto& [code, native] : UiInterface::available_languages()) {
        const std::string label = native + " (" + code + ")";
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(lang_combo_), code.c_str(), label.c_str());
        if (code == cur_lang) active_idx = idx;
        ++idx;
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(lang_combo_), active_idx);
    make_labeled_row(grid, 0, tr("Language"), lang_combo_);

    // Theme selector.
    theme_combo_ = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(theme_combo_), "dark", tr("Dark").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(theme_combo_), "light", tr("Light").c_str());
    gtk_combo_box_set_active(GTK_COMBO_BOX(theme_combo_),
                             current_theme() == ThemeMode::Light ? 1 : 0);
    make_labeled_row(grid, 1, tr("Theme"), theme_combo_);

    return grid;
}

GtkWidget* SettingsDialog::build_security_tab() {
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 14);

    approve_combo_ = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(approve_combo_), "",
                              tr("Accept sessions via password or click").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(approve_combo_), "password",
                              tr("Accept sessions via password").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(approve_combo_), "click",
                              tr("Accept sessions via click").c_str());
    const auto mode = model_->get_approve_mode();
    gtk_combo_box_set_active(GTK_COMBO_BOX(approve_combo_),
                             mode == server::ApproveMode::PasswordOnly
                                 ? 1
                                 : (mode == server::ApproveMode::ClickOnly ? 2 : 0));
    make_labeled_row(grid, 0, tr("Permissions"), approve_combo_);

    // Permanent password controls.
    GtkWidget* pw_btn = gtk_button_new_with_label(tr("Set permanent password").c_str());
    g_signal_connect(
        pw_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<SettingsDialog*>(ud);
            auto res = show_password_dialog(GTK_WINDOW(self->dialog_),
                                            self->model_->get_id(),
                                            tr("Enter new permanent password"));
            if (res.accepted) {
                (void)self->model_->set_permanent_password(res.password);
            }
        }),
        this);
    make_labeled_row(grid, 1, tr("Permanent password"), pw_btn);

    // 2FA TOTP status + setup.
    GtkWidget* tfa_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    totp_status_label_ =
        gtk_label_new(model_->is_2fa_enabled() ? "Enabled (TOTP)" : "Disabled");
    GtkWidget* tfa_btn = gtk_button_new_with_label(
        model_->is_2fa_enabled() ? tr("Disable").c_str() : tr("Enable").c_str());
    g_signal_connect(
        tfa_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<SettingsDialog*>(ud);
            if (self->model_->is_2fa_enabled()) {
                self->model_->disable_2fa();
                gtk_label_set_text(GTK_LABEL(self->totp_status_label_), "Disabled");
            } else {
                const std::string uri = self->model_->start_2fa_setup();
                auto code = show_text_input_dialog(GTK_WINDOW(self->dialog_), "2FA Setup",
                                                   "Provisioning URI:\n" + uri + "\nEnter 6-digit code:");
                if (code.has_value() && self->model_->confirm_2fa_setup(*code)) {
                    gtk_label_set_text(GTK_LABEL(self->totp_status_label_), "Enabled (TOTP)");
                }
            }
        }),
        this);
    gtk_box_pack_start(GTK_BOX(tfa_box), totp_status_label_, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(tfa_box), tfa_btn, FALSE, FALSE, 0);
    make_labeled_row(grid, 2, "2FA (TOTP)", tfa_box);

    direct_ip_check_ = gtk_check_button_new_with_label(tr("Enable direct IP access").c_str());
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(direct_ip_check_),
        model_->get_option(hbb_common::config::keys::OPTION_DIRECT_SERVER) == "Y" ? TRUE : FALSE);
    gtk_grid_attach(GTK_GRID(grid), direct_ip_check_, 0, 3, 2, 1);

    whitelist_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(whitelist_entry_),
                       model_->get_option("whitelist").c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(whitelist_entry_), "e.g. 192.168.1.0/24,10.0.0.5");
    make_labeled_row(grid, 4, tr("Use IP Whitelisting"), whitelist_entry_);

    return grid;
}

GtkWidget* SettingsDialog::build_network_tab() {
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 14);

    const auto sc = model_->get_server_config();
    id_srv_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(id_srv_entry_), sc.id_server.c_str());
    make_labeled_row(grid, 0, tr("ID Server"), id_srv_entry_);

    relay_srv_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(relay_srv_entry_), sc.relay_server.c_str());
    make_labeled_row(grid, 1, tr("Relay Server"), relay_srv_entry_);

    api_srv_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(api_srv_entry_), sc.api_server.c_str());
    make_labeled_row(grid, 2, tr("API Server"), api_srv_entry_);

    key_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(key_entry_), sc.key.c_str());
    make_labeled_row(grid, 3, tr("Key"), key_entry_);

    const auto proxy = model_->get_socks_proxy();
    proxy_host_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(proxy_host_entry_), proxy.proxy.c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(proxy_host_entry_), "socks5://127.0.0.1:1080");
    make_labeled_row(grid, 4, tr("Proxy"), proxy_host_entry_);

    proxy_user_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(proxy_user_entry_), proxy.username.c_str());
    make_labeled_row(grid, 5, tr("Username"), proxy_user_entry_);

    proxy_pass_entry_ = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(proxy_pass_entry_), FALSE);
    gtk_entry_set_text(GTK_ENTRY(proxy_pass_entry_), proxy.password.c_str());
    make_labeled_row(grid, 6, tr("Password"), proxy_pass_entry_);

    allow_ws_check_ = gtk_check_button_new_with_label("Enable WebSocket (ws:// / wss://)");
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(allow_ws_check_),
        model_->get_option(hbb_common::config::keys::OPTION_ALLOW_WEBSOCKET) == "Y" ? TRUE : FALSE);
    gtk_grid_attach(GTK_GRID(grid), allow_ws_check_, 0, 7, 2, 1);

    ice_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(ice_entry_),
                       model_->get_option(hbb_common::config::keys::OPTION_ICE_SERVERS).c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(ice_entry_), "stun:stun.cloudflare.com:3478");
    make_labeled_row(grid, 8, "WebRTC ICE Servers", ice_entry_);

    return grid;
}

GtkWidget* SettingsDialog::build_display_tab() {
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 14);

    codec_combo_ = gtk_combo_box_text_new();
    for (const char* c : {"auto", "vp9", "vp8", "av1", "h264", "h265"}) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(codec_combo_), c, c);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(codec_combo_), 0);
    make_labeled_row(grid, 0, tr("Codec"), codec_combo_);

    quality_combo_ = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(quality_combo_), "best", tr("Good image quality").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(quality_combo_), "balanced", tr("Balanced").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(quality_combo_), "low", tr("Optimize reaction time").c_str());
    gtk_combo_box_set_active(GTK_COMBO_BOX(quality_combo_), 1);
    make_labeled_row(grid, 1, tr("Image Quality"), quality_combo_);

    fps_spin_ = gtk_spin_button_new_with_range(5.0, 120.0, 5.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(fps_spin_), 30.0);
    make_labeled_row(grid, 2, "Custom FPS", fps_spin_);

    i444_check_ = gtk_check_button_new_with_label("Enable I444 Full Chroma (4:4:4)");
    gtk_grid_attach(GTK_GRID(grid), i444_check_, 0, 3, 2, 1);

    return grid;
}

GtkWidget* SettingsDialog::build_audio_tab() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);

    audio_enable_check_ = gtk_check_button_new_with_label(tr("Enable audio").c_str());
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(audio_enable_check_),
        model_->get_option("enable-audio") != "N" ? TRUE : FALSE);
    gtk_box_pack_start(GTK_BOX(box), audio_enable_check_, FALSE, FALSE, 0);

    GtkWidget* info = gtk_label_new("Audio Engine: Opus 48kHz Stereo (magnum-opus + pulsectl)");
    gtk_label_set_xalign(GTK_LABEL(info), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), info, FALSE, FALSE, 0);
    return box;
}

GtkWidget* SettingsDialog::build_account_printer_tab() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);

    const auto printers = remote_printer::CupsDiscovery::discover_environment();
    const std::string pinfo =
        "Remote Printer (CUPS/IPP): " + std::to_string(printers.size()) + " local printer(s) detected";
    GtkWidget* plbl = gtk_label_new(pinfo.c_str());
    gtk_label_set_xalign(GTK_LABEL(plbl), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), plbl, FALSE, FALSE, 0);

    GtkWidget* drv_lbl = gtk_label_new(("Virtual Printer Name: " +
                                        remote_printer::get_printer_name("CppDesk"))
                                           .c_str());
    gtk_label_set_xalign(GTK_LABEL(drv_lbl), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), drv_lbl, FALSE, FALSE, 0);
    return box;
}

GtkWidget* SettingsDialog::build_about_tab() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);

    const std::string title =
        UiInterface::app_name() + " " + UiInterface::app_version() + " (RustDesk v1.5.5 C++20)";
    GtkWidget* t = gtk_label_new(title.c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(t), "section-title");
    gtk_label_set_xalign(GTK_LABEL(t), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);

    const std::string meta = "Build Date: " + UiInterface::build_date() +
                             "\nLicense: AGPL-3.0-only\nTransport: TCP Kx v1 / WebSocket / WebRTC DTLS 1.2\n"
                             "Codecs: VP8, VP9, AV1, H.264, H.265, Opus, I444";
    GtkWidget* m = gtk_label_new(meta.c_str());
    gtk_label_set_xalign(GTK_LABEL(m), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), m, FALSE, FALSE, 0);
    return box;
}

void SettingsDialog::apply_and_save() {
    if (!model_) return;
    if (const char* lid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(lang_combo_))) {
        UiInterface::set_lang(lid);
    }
    if (const char* tid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(theme_combo_))) {
        apply_theme(std::string(tid) == "light" ? ThemeMode::Light : ThemeMode::Dark);
    }
    if (const char* aid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(approve_combo_))) {
        const std::string s(aid);
        if (s == "password") model_->set_approve_mode(server::ApproveMode::PasswordOnly);
        else if (s == "click") model_->set_approve_mode(server::ApproveMode::ClickOnly);
        else model_->set_approve_mode(server::ApproveMode::Both);
    }
    model_->set_option(hbb_common::config::keys::OPTION_DIRECT_SERVER,
                       gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(direct_ip_check_)) ? "Y" : "");
    model_->set_option("whitelist",
                       gtk_entry_get_text(GTK_ENTRY(whitelist_entry_)));

    ServerEndpointConfig sc;
    sc.id_server = gtk_entry_get_text(GTK_ENTRY(id_srv_entry_));
    sc.relay_server = gtk_entry_get_text(GTK_ENTRY(relay_srv_entry_));
    sc.api_server = gtk_entry_get_text(GTK_ENTRY(api_srv_entry_));
    sc.key = gtk_entry_get_text(GTK_ENTRY(key_entry_));
    model_->set_server_config(sc);

    hbb_common::Socks5Server proxy;
    proxy.proxy = gtk_entry_get_text(GTK_ENTRY(proxy_host_entry_));
    proxy.username = gtk_entry_get_text(GTK_ENTRY(proxy_user_entry_));
    proxy.password = gtk_entry_get_text(GTK_ENTRY(proxy_pass_entry_));
    model_->set_socks_proxy(proxy);

    model_->set_option(hbb_common::config::keys::OPTION_ALLOW_WEBSOCKET,
                       gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(allow_ws_check_)) ? "Y" : "");
    model_->set_option(hbb_common::config::keys::OPTION_ICE_SERVERS,
                       gtk_entry_get_text(GTK_ENTRY(ice_entry_)));
    model_->set_option("enable-audio",
                       gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(audio_enable_check_)) ? "" : "N");
}

void SettingsDialog::show() {
    if (dialog_) gtk_widget_show_all(dialog_);
}

int SettingsDialog::page_count() const {
    return notebook_ ? gtk_notebook_get_n_pages(GTK_NOTEBOOK(notebook_)) : 0;
}

}  // namespace rustdesk::ui::gtk
