// SPDX-License-Identifier: AGPL-3.0-only
// cm_window.cpp — Native GTK3 Incoming Connection Manager Window (modern
// RustDesk v1.5.5 connection_page.dart / ui_cm_interface.rs parity).
#include <rustdesk/ui/gtk_app.hpp>

namespace rustdesk::ui::gtk {

ConnectionManagerWindow::ConnectionManagerWindow(ConnectionManagerModel* model) : model_(model) {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_), (tr("Connection Manager") + " — CppDesk").c_str());
    gtk_window_set_default_size(GTK_WINDOW(window_), 740, 500);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(root), 12);
    gtk_container_add(GTK_CONTAINER(window_), root);

    GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    status_label_ = gtk_label_new(tr("Waiting for incoming connections").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(status_label_), "section-title");
    gtk_label_set_xalign(GTK_LABEL(status_label_), 0.0f);

    GtkWidget* disc_all = gtk_button_new_with_label(tr("Disconnect all").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(disc_all), "danger-btn");
    g_signal_connect(
        disc_all, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<ConnectionManagerWindow*>(ud);
            if (self->model_) self->model_->disconnect_all();
            self->refresh_clients();
        }),
        this);

    gtk_box_pack_start(GTK_BOX(hdr), status_label_, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(hdr), disc_all, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), hdr, FALSE, FALSE, 0);

    GtkWidget* paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(root), paned, TRUE, TRUE, 0);

    // Left: Active & pending clients list with Accept/Dismiss + permission toggles.
    GtkWidget* lscroll = gtk_scrolled_window_new(nullptr, nullptr);
    clients_list_ = gtk_list_box_new();
    gtk_container_add(GTK_CONTAINER(lscroll), clients_list_);
    gtk_widget_set_size_request(lscroll, 420, -1);
    gtk_paned_pack1(GTK_PANED(paned), lscroll, TRUE, FALSE);

    // Right: Live chat panel for selected client.
    GtkWidget* cbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget* chdr = gtk_label_new(tr("Chat").c_str());
    gtk_label_set_xalign(GTK_LABEL(chdr), 0.0f);
    GtkWidget* cscroll = gtk_scrolled_window_new(nullptr, nullptr);
    chat_view_ = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(chat_view_), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(chat_view_), GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(cscroll), chat_view_);

    GtkWidget* crow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    chat_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(chat_entry_), tr("Write a message").c_str());
    GtkWidget* send_btn = gtk_button_new_with_label(tr("Send").c_str());
    auto send_cb = +[](GtkWidget*, gpointer ud) {
        auto* self = static_cast<ConnectionManagerWindow*>(ud);
        if (!self->model_ || self->selected_conn_id_ <= 0) return;
        const std::string text = gtk_entry_get_text(GTK_ENTRY(self->chat_entry_));
        if (!text.empty()) {
            (void)self->model_->send_chat(self->selected_conn_id_, text);
            gtk_entry_set_text(GTK_ENTRY(self->chat_entry_), "");
            self->refresh_clients();
        }
    };
    g_signal_connect(send_btn, "clicked", G_CALLBACK(send_cb), this);
    g_signal_connect(chat_entry_, "activate", G_CALLBACK(send_cb), this);

    gtk_box_pack_start(GTK_BOX(crow), chat_entry_, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(crow), send_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cbox), chdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(cbox), cscroll, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(cbox), crow, FALSE, FALSE, 0);
    gtk_paned_pack2(GTK_PANED(paned), cbox, TRUE, TRUE);

    refresh_clients();
}

ConnectionManagerWindow::~ConnectionManagerWindow() { close(); }

void ConnectionManagerWindow::refresh_clients() {
    if (!clients_list_ || !model_) return;
    GList* ch = gtk_container_get_children(GTK_CONTAINER(clients_list_));
    for (GList* it = ch; it != nullptr; it = it->next) gtk_widget_destroy(GTK_WIDGET(it->data));
    g_list_free(ch);

    const auto list = model_->clients();
    for (const auto& rec : list) {
        if (!rec.active && !rec.pending_approval) continue;
        if (selected_conn_id_ == 0) selected_conn_id_ = rec.conn_id;

        GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_style_context_add_class(gtk_widget_get_style_context(card), "peer-card");

        const std::string title =
            rec.peer_name + " (" + rec.peer_id + ") — " + rec.peer_ip +
            (rec.pending_approval ? " [PENDING]" : " [CONNECTED]");
        GtkWidget* tlbl = gtk_label_new(title.c_str());
        gtk_label_set_xalign(GTK_LABEL(tlbl), 0.0f);
        gtk_box_pack_start(GTK_BOX(card), tlbl, FALSE, FALSE, 0);

        GtkWidget* btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        if (rec.pending_approval) {
            GtkWidget* acc = gtk_button_new_with_label(tr("Accept").c_str());
            gtk_style_context_add_class(gtk_widget_get_style_context(acc), "primary-btn");
            g_object_set_data(G_OBJECT(acc), "cid", GINT_TO_POINTER(rec.conn_id));
            g_signal_connect(
                acc, "clicked",
                G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                    auto* self = static_cast<ConnectionManagerWindow*>(ud);
                    const int32_t cid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "cid"));
                    (void)self->model_->accept_client(cid);
                    self->refresh_clients();
                }),
                this);

            GtkWidget* dism = gtk_button_new_with_label(tr("Dismiss").c_str());
            gtk_style_context_add_class(gtk_widget_get_style_context(dism), "danger-btn");
            g_object_set_data(G_OBJECT(dism), "cid", GINT_TO_POINTER(rec.conn_id));
            g_signal_connect(
                dism, "clicked",
                G_CALLBACK(+[](GtkButton* b, gpointer ud) {
                    auto* self = static_cast<ConnectionManagerWindow*>(ud);
                    const int32_t cid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "cid"));
                    (void)self->model_->dismiss_client(cid);
                    self->refresh_clients();
                }),
                this);
            gtk_box_pack_start(GTK_BOX(btns), acc, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(btns), dism, FALSE, FALSE, 0);
        } else {
            auto add_perm_chk = [&](const char* lbl, hbb::PermissionInfo::Permission p, bool on) {
                GtkWidget* chk = gtk_check_button_new_with_label(lbl);
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chk), on ? TRUE : FALSE);
                g_object_set_data(G_OBJECT(chk), "cid", GINT_TO_POINTER(rec.conn_id));
                g_object_set_data(G_OBJECT(chk), "perm", GINT_TO_POINTER(static_cast<int>(p)));
                g_signal_connect(
                    chk, "toggled",
                    G_CALLBACK(+[](GtkToggleButton* tb, gpointer ud) {
                        auto* self = static_cast<ConnectionManagerWindow*>(ud);
                        const int32_t cid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tb), "cid"));
                        const auto perm = static_cast<hbb::PermissionInfo::Permission>(
                            GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tb), "perm")));
                        (void)self->model_->set_permission(
                            cid, perm, gtk_toggle_button_get_active(tb) != FALSE);
                    }),
                    this);
                gtk_box_pack_start(GTK_BOX(btns), chk, FALSE, FALSE, 0);
            };
            add_perm_chk("KB", hbb::PermissionInfo::Keyboard, rec.permissions.keyboard);
            add_perm_chk("Clip", hbb::PermissionInfo::Clipboard, rec.permissions.clipboard);
            add_perm_chk("Audio", hbb::PermissionInfo::Audio, rec.permissions.audio);
            add_perm_chk("File", hbb::PermissionInfo::File, rec.permissions.file);
        }

        gtk_box_pack_start(GTK_BOX(card), btns, FALSE, FALSE, 0);
        gtk_list_box_insert(GTK_LIST_BOX(clients_list_), card, -1);
    }

    gtk_label_set_text(
        GTK_LABEL(status_label_),
        (std::to_string(displayed_client_count()) + " active / pending connection(s)").c_str());
    gtk_widget_show_all(clients_list_);
}

size_t ConnectionManagerWindow::displayed_client_count() const {
    if (!clients_list_) return 0;
    GList* ch = gtk_container_get_children(GTK_CONTAINER(clients_list_));
    const size_t n = g_list_length(ch);
    g_list_free(ch);
    return n;
}

void ConnectionManagerWindow::show() {
    if (window_) gtk_widget_show_all(window_);
}

void ConnectionManagerWindow::close() {
    if (window_ && GTK_IS_WIDGET(window_)) {
        gtk_widget_destroy(window_);
        window_ = nullptr;
    }
}

}  // namespace rustdesk::ui::gtk
