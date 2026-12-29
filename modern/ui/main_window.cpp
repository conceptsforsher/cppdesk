// SPDX-License-Identifier: AGPL-3.0-only
// main_window.cpp — Native GTK3 Main Desktop Window matching modern RustDesk
// v1.5.5 (Your Desktop ID/Password/Service sidebar + Control Remote Desktop
// connect bar + 5 Peer Tabs: Recent, Favorites, LAN, Address Book, Groups).
#include <rustdesk/ui/gtk_app.hpp>

namespace rustdesk::ui::gtk {

MainWindow::MainWindow(UiInterface* model, ConnectionManagerModel* cm_model)
    : model_(model), cm_model_(cm_model) {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(
        GTK_WINDOW(window_),
        (UiInterface::app_name() + " " + UiInterface::app_version()).c_str());
    gtk_window_set_default_size(GTK_WINDOW(window_), 1080, 680);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window_), root);

    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_container_set_border_width(GTK_CONTAINER(body), 16);
    gtk_box_pack_start(GTK_BOX(root), body, TRUE, TRUE, 0);

    gtk_box_pack_start(GTK_BOX(body), build_left_pane(), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(body), build_right_pane(), TRUE, TRUE, 0);

    // Bottom status bar.
    GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(footer), 8);
    status_dot_ = gtk_label_new("●");
    gtk_style_context_add_class(gtk_widget_get_style_context(status_dot_), "status-online");
    status_text_ = gtk_label_new(tr("Ready").c_str());
    gtk_label_set_xalign(GTK_LABEL(status_text_), 0.0f);

    GtkWidget* ver_lbl = gtk_label_new(
        ("v" + UiInterface::app_version() + " • AGPL-3.0-only").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(ver_lbl), "muted-label");

    gtk_box_pack_start(GTK_BOX(footer), status_dot_, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(footer), status_text_, TRUE, TRUE, 2);
    gtk_box_pack_end(GTK_BOX(footer), ver_lbl, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(root), footer, FALSE, FALSE, 0);

    refresh_identity();
    refresh_peer_tabs();
}

MainWindow::~MainWindow() { close(); }

GtkWidget* MainWindow::build_left_pane() {
    GtkWidget* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_size_request(col, 300, -1);

    // Brand header with Cairo logo.
    GtkWidget* brand_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* logo = gtk_drawing_area_new();
    gtk_widget_set_size_request(logo, 36, 36);
    g_signal_connect(
        logo, "draw",
        G_CALLBACK(+[](GtkWidget*, cairo_t* cr, gpointer) -> gboolean {
            draw_rustdesk_logo_cairo(cr, 0, 0, 36.0);
            return FALSE;
        }),
        nullptr);
    GtkWidget* title = gtk_label_new(tr("Your Desktop").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "section-title");
    gtk_box_pack_start(GTK_BOX(brand_row), logo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(brand_row), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(col), brand_row, FALSE, FALSE, 0);

    // ID & Password sidebar card.
    GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "sidebar-card");

    GtkWidget* id_hdr = gtk_label_new(tr("ID").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(id_hdr), "muted-label");
    gtk_label_set_xalign(GTK_LABEL(id_hdr), 0.0f);
    id_label_ = gtk_label_new("---");
    gtk_style_context_add_class(gtk_widget_get_style_context(id_label_), "id-display");
    gtk_label_set_selectable(GTK_LABEL(id_label_), TRUE);
    gtk_label_set_xalign(GTK_LABEL(id_label_), 0.0f);

    GtkWidget* id_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* copy_id_btn = gtk_button_new_with_label(tr("Copy").c_str());
    g_signal_connect(
        copy_id_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            GtkClipboard* cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
            const std::string id = self->model_->get_id();
            gtk_clipboard_set_text(cb, id.c_str(), static_cast<gint>(id.size()));
        }),
        this);
    gtk_box_pack_start(GTK_BOX(id_btns), copy_id_btn, FALSE, FALSE, 0);

    GtkWidget* pw_hdr = gtk_label_new(tr("One-time Password").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(pw_hdr), "muted-label");
    gtk_label_set_xalign(GTK_LABEL(pw_hdr), 0.0f);
    pw_label_ = gtk_label_new("••••••••");
    gtk_style_context_add_class(gtk_widget_get_style_context(pw_label_), "pw-display");
    gtk_label_set_xalign(GTK_LABEL(pw_label_), 0.0f);

    GtkWidget* pw_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    pw_toggle_btn_ = gtk_button_new_with_label(tr("Show").c_str());
    g_signal_connect(
        pw_toggle_btn_, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            self->pw_visible_ = !self->pw_visible_;
            self->refresh_identity();
        }),
        this);
    GtkWidget* pw_refresh_btn = gtk_button_new_with_label(tr("Refresh").c_str());
    g_signal_connect(
        pw_refresh_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            (void)self->model_->regenerate_temporary_password();
            self->refresh_identity();
        }),
        this);
    gtk_box_pack_start(GTK_BOX(pw_btns), pw_toggle_btn_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pw_btns), pw_refresh_btn, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(card), id_hdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), id_label_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), id_btns, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(card), pw_hdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), pw_label_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), pw_btns, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(col), card, FALSE, FALSE, 0);

    // Quick tools (Settings, Connection Manager, Dark/Light Theme toggle).
    GtkWidget* settings_btn = gtk_button_new_with_label(tr("Settings").c_str());
    g_signal_connect(
        settings_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            if (self->on_open_settings_) self->on_open_settings_();
        }),
        this);
    GtkWidget* cm_btn = gtk_button_new_with_label(tr("Connection Manager").c_str());
    g_signal_connect(
        cm_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            if (self->on_open_cm_) self->on_open_cm_();
        }),
        this);
    GtkWidget* lan_btn = gtk_button_new_with_label(tr("LAN / Wake-on-LAN").c_str());
    g_signal_connect(
        lan_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            if (self->on_open_peers_mgr_) self->on_open_peers_mgr_();
        }),
        this);
    GtkWidget* td_btn = gtk_button_new_with_label(tr("Trusted Devices").c_str());
    g_signal_connect(
        td_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            if (self->on_open_trusted_devices_) self->on_open_trusted_devices_();
        }),
        this);
    GtkWidget* audit_btn = gtk_button_new_with_label(tr("Audit & Plugins").c_str());
    g_signal_connect(
        audit_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            if (self->on_open_audit_plugins_) self->on_open_audit_plugins_();
        }),
        this);
    GtkWidget* theme_btn = gtk_button_new_with_label(tr("Theme").c_str());
    g_signal_connect(
        theme_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer) {
            apply_theme(current_theme() == ThemeMode::Dark ? ThemeMode::Light : ThemeMode::Dark);
        }),
        nullptr);

    gtk_box_pack_end(GTK_BOX(col), theme_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(col), audit_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(col), td_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(col), lan_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(col), cm_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(col), settings_btn, FALSE, FALSE, 0);
    return col;
}

GtkWidget* MainWindow::build_right_pane() {
    GtkWidget* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);

    GtkWidget* hdr = gtk_label_new(tr("Control Remote Desktop").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(hdr), "section-title");
    gtk_label_set_xalign(GTK_LABEL(hdr), 0.0f);
    gtk_box_pack_start(GTK_BOX(col), hdr, FALSE, FALSE, 0);

    // Connect bar.
    GtkWidget* cbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    target_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(target_entry_),
                                   tr("Enter Remote ID or host:port").c_str());

    mode_combo_ = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode_combo_), "desktop", tr("Connect").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode_combo_), "file", tr("Transfer file").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode_combo_), "terminal", tr("Terminal").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode_combo_), "port", tr("TCP Tunneling").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode_combo_), "camera", tr("View Camera").c_str());
    gtk_combo_box_set_active(GTK_COMBO_BOX(mode_combo_), 0);

    GtkWidget* go_btn = gtk_button_new_with_label(tr("Connect").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(go_btn), "primary-btn");
    auto trigger_connect = +[](GtkWidget*, gpointer ud) {
        auto* self = static_cast<MainWindow*>(ud);
        if (!self->on_connect_) return;
        const std::string target = gtk_entry_get_text(GTK_ENTRY(self->target_entry_));
        if (target.empty()) return;
        const int idx = gtk_combo_box_get_active(GTK_COMBO_BOX(self->mode_combo_));
        client::ClientMode m = client::ClientMode::RemoteDesktop;
        if (idx == 1) m = client::ClientMode::FileTransfer;
        else if (idx == 2) m = client::ClientMode::Terminal;
        else if (idx == 3) m = client::ClientMode::PortForward;
        else if (idx == 4) m = client::ClientMode::ViewCamera;
        self->on_connect_(target, m);
    };
    g_signal_connect(go_btn, "clicked", G_CALLBACK(trigger_connect), this);
    g_signal_connect(target_entry_, "activate", G_CALLBACK(trigger_connect), this);

    gtk_box_pack_start(GTK_BOX(cbar), target_entry_, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(cbar), mode_combo_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cbar), go_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(col), cbar, FALSE, FALSE, 0);

    // Peer search filter bar.
    search_entry_ = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(search_entry_), tr("Search").c_str());
    g_signal_connect(
        search_entry_, "search-changed",
        G_CALLBACK(+[](GtkSearchEntry* e, gpointer ud) {
            auto* self = static_cast<MainWindow*>(ud);
            self->set_search_query(gtk_entry_get_text(GTK_ENTRY(e)));
        }),
        this);
    gtk_box_pack_start(GTK_BOX(col), search_entry_, FALSE, FALSE, 0);

    // 5-Tab Peer Workspace (Recent / Favorites / LAN / Address Book / Groups).
    peer_notebook_ = gtk_notebook_new();
    auto make_tab = [&](const std::string& name, GtkWidget*& out_flow) {
        GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
        out_flow = gtk_flow_box_new();
        gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(out_flow), GTK_SELECTION_NONE);
        gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(out_flow), 10);
        gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(out_flow), 10);
        gtk_container_set_border_width(GTK_CONTAINER(out_flow), 10);
        gtk_container_add(GTK_CONTAINER(scroll), out_flow);
        gtk_notebook_append_page(GTK_NOTEBOOK(peer_notebook_), scroll, gtk_label_new(name.c_str()));
    };

    make_tab(tr("Recent Sessions"), recent_box_);
    make_tab(tr("Favorites"), fav_box_);
    make_tab(tr("Discovered"), lan_box_);
    make_tab(tr("Address Book"), ab_box_);
    make_tab(tr("Groups"), group_box_);

    gtk_box_pack_start(GTK_BOX(col), peer_notebook_, TRUE, TRUE, 0);
    return col;
}

void MainWindow::populate_peer_list(GtkWidget* flow_box, const std::vector<PeerCard>& peers) {
    if (!flow_box) return;
    GList* children = gtk_container_get_children(GTK_CONTAINER(flow_box));
    for (GList* it = children; it != nullptr; it = it->next) {
        gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(children);

    const auto filtered = UiInterface::filter_peers(peers, search_query_);
    for (const auto& p : filtered) {
        GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_style_context_add_class(gtk_widget_get_style_context(card), "peer-card");
        gtk_widget_set_size_request(card, 210, 110);

        const std::string heading = p.alias.empty() ? (p.hostname.empty() ? p.id : p.hostname) : p.alias;
        GtkWidget* h = gtk_label_new(heading.c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(h), "section-title");
        gtk_label_set_xalign(GTK_LABEL(h), 0.0f);

        const std::string sub = p.id + (p.platform.empty() ? "" : (" • " + p.platform));
        GtkWidget* s = gtk_label_new(sub.c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(s), "muted-label");
        gtk_label_set_xalign(GTK_LABEL(s), 0.0f);

        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        GtkWidget* cbtn = gtk_button_new_with_label(tr("Connect").c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(cbtn), "primary-btn");
        g_object_set_data_full(G_OBJECT(cbtn), "peer_id", g_strdup(p.id.c_str()), g_free);
        g_signal_connect(
            cbtn, "clicked",
            G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                auto* self = static_cast<MainWindow*>(ud);
                const char* pid = static_cast<const char*>(g_object_get_data(G_OBJECT(b), "peer_id"));
                if (pid && self->on_connect_) {
                    self->on_connect_(pid, client::ClientMode::RemoteDesktop);
                }
            }),
            this);

        GtkWidget* fbtn = gtk_button_new_with_label(p.is_favorite ? "★" : "☆");
        g_object_set_data_full(G_OBJECT(fbtn), "peer_id", g_strdup(p.id.c_str()), g_free);
        g_signal_connect(
            fbtn, "clicked",
            G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                auto* self = static_cast<MainWindow*>(ud);
                const char* pid = static_cast<const char*>(g_object_get_data(G_OBJECT(b), "peer_id"));
                if (pid && self->model_) {
                    self->model_->set_favorite(pid, !self->model_->is_favorite(pid));
                    self->refresh_peer_tabs();
                }
            }),
            this);

        gtk_box_pack_start(GTK_BOX(row), cbtn, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(row), fbtn, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(card), h, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(card), s, FALSE, FALSE, 0);
        gtk_box_pack_end(GTK_BOX(card), row, FALSE, FALSE, 0);
        gtk_flow_box_insert(GTK_FLOW_BOX(flow_box), card, -1);
    }
    gtk_widget_show_all(flow_box);
}

void MainWindow::refresh_identity() {
    if (!model_) return;
    if (id_label_) gtk_label_set_text(GTK_LABEL(id_label_), model_->get_id().c_str());
    if (pw_label_) {
        const std::string pw =
            pw_visible_ ? model_->get_temporary_password() : std::string("••••••••");
        gtk_label_set_text(GTK_LABEL(pw_label_), pw.c_str());
    }
    if (pw_toggle_btn_) {
        gtk_button_set_label(GTK_BUTTON(pw_toggle_btn_),
                             (pw_visible_ ? tr("Hide") : tr("Show")).c_str());
    }
}

void MainWindow::refresh_peer_tabs() {
    if (!model_) return;
    populate_peer_list(recent_box_, model_->load_recent_peers());
    populate_peer_list(fav_box_, model_->load_favorite_peers());
    populate_peer_list(lan_box_, model_->load_lan_peers());
    populate_peer_list(ab_box_, model_->load_address_book_peers());
    populate_peer_list(group_box_, model_->load_group_peers());
}

void MainWindow::set_search_query(const std::string& query) {
    search_query_ = query;
    refresh_peer_tabs();
}

void MainWindow::set_connect_target(const std::string& target) {
    if (target_entry_) gtk_entry_set_text(GTK_ENTRY(target_entry_), target.c_str());
}

std::string MainWindow::connect_target() const {
    return target_entry_ ? std::string(gtk_entry_get_text(GTK_ENTRY(target_entry_))) : std::string();
}

int MainWindow::peer_tab_count() const {
    return peer_notebook_ ? gtk_notebook_get_n_pages(GTK_NOTEBOOK(peer_notebook_)) : 0;
}

void MainWindow::set_on_connect(
    std::function<void(const std::string&, client::ClientMode)> cb) {
    on_connect_ = std::move(cb);
}

void MainWindow::set_on_open_settings(std::function<void()> cb) {
    on_open_settings_ = std::move(cb);
}

void MainWindow::set_on_open_cm(std::function<void()> cb) { on_open_cm_ = std::move(cb); }

void MainWindow::set_on_open_peers_mgr(std::function<void()> cb) {
    on_open_peers_mgr_ = std::move(cb);
}

void MainWindow::set_on_open_trusted_devices(std::function<void()> cb) {
    on_open_trusted_devices_ = std::move(cb);
}

void MainWindow::set_on_open_audit_plugins(std::function<void()> cb) {
    on_open_audit_plugins_ = std::move(cb);
}

void MainWindow::show() {
    if (window_) gtk_widget_show_all(window_);
}

void MainWindow::close() {
    if (window_ && GTK_IS_WIDGET(window_)) {
        gtk_widget_destroy(window_);
        window_ = nullptr;
    }
}

}  // namespace rustdesk::ui::gtk
