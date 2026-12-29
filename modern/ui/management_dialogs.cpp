// SPDX-License-Identifier: AGPL-3.0-only
// management_dialogs.cpp — Native GTK3 Trusted Devices v2 Manager, Peer / LAN /
// Wake-on-LAN Manager, and Audit Log & Plugin Manager Dialogs.
#include <rustdesk/ui/gtk_extras.hpp>

#include <hbb_common/lib.hpp>

namespace rustdesk::ui::gtk {

// --- TrustedDevicesDialog ----------------------------------------------------

TrustedDevicesDialog::TrustedDevicesDialog(GtkWindow* parent, trusted_devices::Grants* grants)
    : grants_(grants) {
    dialog_ = gtk_dialog_new_with_buttons(
        tr("Trusted Devices").c_str(), parent,
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        tr("Clear All").c_str(), GTK_RESPONSE_REJECT, tr("Close").c_str(), GTK_RESPONSE_CLOSE,
        nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dialog_), 640, 400);

    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dialog_));
    store_ = gtk_list_store_new(4, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    tree_ = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store_));
    const char* cols[4] = {"Peer ID", "Device Name", "Platform", "Status"};
    for (int i = 0; i < 4; ++i) {
        GtkCellRenderer* r = gtk_cell_renderer_text_new();
        GtkTreeViewColumn* c =
            gtk_tree_view_column_new_with_attributes(cols[i], r, "text", i, nullptr);
        gtk_tree_view_column_set_expand(c, i == 1 ? TRUE : FALSE);
        gtk_tree_view_append_column(GTK_TREE_VIEW(tree_), c);
    }

    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(scroll), tree_);
    gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 8);

    g_signal_connect(
        dialog_, "response",
        G_CALLBACK(+[](GtkDialog* d, gint resp, gpointer ud) {
            auto* self = static_cast<TrustedDevicesDialog*>(ud);
            if (resp == GTK_RESPONSE_REJECT) self->clear_all();
            else gtk_widget_hide(GTK_WIDGET(d));
        }),
        this);

    reload();
}

TrustedDevicesDialog::~TrustedDevicesDialog() {
    if (dialog_ && GTK_IS_WIDGET(dialog_)) {
        gtk_widget_destroy(dialog_);
        dialog_ = nullptr;
    }
}

void TrustedDevicesDialog::reload() {
    if (!store_) return;
    gtk_list_store_clear(store_);
    if (!grants_) return;
    const int64_t now = hbb_common::get_time();
    for (const auto& rec : grants_->records) {
        GtkTreeIter iter{};
        gtk_list_store_append(store_, &iter);
        gtk_list_store_set(store_, &iter, 0, rec.info.id.c_str(), 1, rec.info.name.c_str(), 2,
                           rec.info.platform.c_str(), 3, rec.current(now) ? "Active" : "Expired",
                           -1);
    }
}

void TrustedDevicesDialog::clear_all() {
    if (grants_) grants_->revoke(grants_->scope);
    reload();
}

size_t TrustedDevicesDialog::row_count() const {
    return store_ ? static_cast<size_t>(
                        gtk_tree_model_iter_n_children(GTK_TREE_MODEL(store_), nullptr))
                  : 0;
}

void TrustedDevicesDialog::show() {
    reload();
    if (dialog_) gtk_widget_show_all(dialog_);
}

// --- PeerManagementDialog (LAN Discovery + Wake-on-LAN) ----------------------

PeerManagementDialog::PeerManagementDialog(GtkWindow* parent, UiInterface* model) : model_(model) {
    dialog_ = gtk_dialog_new_with_buttons(
        "LAN Discovery & Wake-on-LAN", parent,
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        tr("Close").c_str(), GTK_RESPONSE_CLOSE, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dialog_), 660, 420);

    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dialog_));
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    gtk_box_pack_start(GTK_BOX(content), box, TRUE, TRUE, 0);

    GtkWidget* wol_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    wol_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(wol_entry_), "MAC address (e.g. AA:BB:CC:DD:EE:FF)");
    GtkWidget* wol_btn = gtk_button_new_with_label("Send Wake-on-LAN");
    gtk_style_context_add_class(gtk_widget_get_style_context(wol_btn), "primary-btn");
    g_signal_connect(
        wol_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<PeerManagementDialog*>(ud);
            (void)self->trigger_wol(gtk_entry_get_text(GTK_ENTRY(self->wol_entry_)));
        }),
        this);
    gtk_box_pack_start(GTK_BOX(wol_row), wol_entry_, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(wol_row), wol_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), wol_row, FALSE, FALSE, 0);

    lan_store_ = gtk_list_store_new(4, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget* tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(lan_store_));
    const char* cols[4] = {"Peer ID", "Hostname", "IP", "MAC"};
    for (int i = 0; i < 4; ++i) {
        GtkCellRenderer* r = gtk_cell_renderer_text_new();
        GtkTreeViewColumn* c =
            gtk_tree_view_column_new_with_attributes(cols[i], r, "text", i, nullptr);
        gtk_tree_view_column_set_expand(c, i == 1 ? TRUE : FALSE);
        gtk_tree_view_append_column(GTK_TREE_VIEW(tree), c);
    }
    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(scroll), tree);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);

    status_label_ = gtk_label_new(tr("Ready").c_str());
    gtk_label_set_xalign(GTK_LABEL(status_label_), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), status_label_, FALSE, FALSE, 0);

    reload_lan();
}

PeerManagementDialog::~PeerManagementDialog() {
    if (dialog_ && GTK_IS_WIDGET(dialog_)) {
        gtk_widget_destroy(dialog_);
        dialog_ = nullptr;
    }
}

void PeerManagementDialog::reload_lan() {
    if (!lan_store_ || !model_) return;
    gtk_list_store_clear(lan_store_);
    for (const auto& p : model_->load_lan_peers()) {
        GtkTreeIter iter{};
        gtk_list_store_append(lan_store_, &iter);
        gtk_list_store_set(lan_store_, &iter, 0, p.id.c_str(), 1, p.hostname.c_str(), 2,
                           p.ip.c_str(), 3, p.mac.c_str(), -1);
    }
}

bool PeerManagementDialog::trigger_wol(const std::string& mac) {
    const bool ok = model_ && model_->send_wol(mac);
    if (status_label_) {
        gtk_label_set_text(GTK_LABEL(status_label_),
                           ok ? "Wake-on-LAN magic packet sent" : "Invalid MAC or broadcast error");
    }
    return ok;
}

size_t PeerManagementDialog::lan_row_count() const {
    return lan_store_ ? static_cast<size_t>(
                            gtk_tree_model_iter_n_children(GTK_TREE_MODEL(lan_store_), nullptr))
                      : 0;
}

void PeerManagementDialog::show() {
    reload_lan();
    if (dialog_) gtk_widget_show_all(dialog_);
}

// --- AuditAndPluginsDialog ---------------------------------------------------

AuditAndPluginsDialog::AuditAndPluginsDialog(GtkWindow* parent, AccountAndAuditClient* audit,
                                             PluginRegistry* plugins)
    : audit_(audit), plugins_(plugins) {
    dialog_ = gtk_dialog_new_with_buttons(
        "Audit Log & Plugins", parent,
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        tr("Close").c_str(), GTK_RESPONSE_CLOSE, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dialog_), 700, 440);

    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dialog_));
    GtkWidget* nb = gtk_notebook_new();
    gtk_box_pack_start(GTK_BOX(content), nb, TRUE, TRUE, 8);

    // Tab 1: Audit log.
    audit_store_ = gtk_list_store_new(3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget* atree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(audit_store_));
    const char* acols[3] = {"Peer ID", "IP", "Detail"};
    for (int i = 0; i < 3; ++i) {
        GtkCellRenderer* r = gtk_cell_renderer_text_new();
        GtkTreeViewColumn* c =
            gtk_tree_view_column_new_with_attributes(acols[i], r, "text", i, nullptr);
        gtk_tree_view_column_set_expand(c, i == 2 ? TRUE : FALSE);
        gtk_tree_view_append_column(GTK_TREE_VIEW(atree), c);
    }
    GtkWidget* ascroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(ascroll), atree);
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), ascroll, gtk_label_new("Audit Log"));

    // Tab 2: Installed Plugins.
    plugin_store_ = gtk_list_store_new(4, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget* ptree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(plugin_store_));
    const char* pcols[4] = {"ID", "Name", "Version", "State"};
    for (int i = 0; i < 4; ++i) {
        GtkCellRenderer* r = gtk_cell_renderer_text_new();
        GtkTreeViewColumn* c =
            gtk_tree_view_column_new_with_attributes(pcols[i], r, "text", i, nullptr);
        gtk_tree_view_column_set_expand(c, i == 1 ? TRUE : FALSE);
        gtk_tree_view_append_column(GTK_TREE_VIEW(ptree), c);
    }
    GtkWidget* pscroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(pscroll), ptree);
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), pscroll, gtk_label_new("Plugins"));

    reload();
}

AuditAndPluginsDialog::~AuditAndPluginsDialog() {
    if (dialog_ && GTK_IS_WIDGET(dialog_)) {
        gtk_widget_destroy(dialog_);
        dialog_ = nullptr;
    }
}

void AuditAndPluginsDialog::reload() {
    if (audit_store_) {
        gtk_list_store_clear(audit_store_);
        if (audit_) {
            for (const auto& ev : audit_->pending_audits()) {
                GtkTreeIter iter{};
                gtk_list_store_append(audit_store_, &iter);
                gtk_list_store_set(audit_store_, &iter, 0, ev.peer_id.c_str(), 1,
                                   ev.peer_ip.c_str(), 2, ev.detail.c_str(), -1);
            }
        }
    }
    if (plugin_store_) {
        gtk_list_store_clear(plugin_store_);
        if (plugins_) {
            for (const auto& pl : plugins_->list_plugins()) {
                GtkTreeIter iter{};
                gtk_list_store_append(plugin_store_, &iter);
                gtk_list_store_set(plugin_store_, &iter, 0, pl.id.c_str(), 1, pl.name.c_str(), 2,
                                   pl.version.c_str(), 3, pl.enabled ? "Enabled" : "Disabled", -1);
            }
        }
    }
}

size_t AuditAndPluginsDialog::audit_row_count() const {
    return audit_store_ ? static_cast<size_t>(
                              gtk_tree_model_iter_n_children(GTK_TREE_MODEL(audit_store_), nullptr))
                        : 0;
}

size_t AuditAndPluginsDialog::plugin_row_count() const {
    return plugin_store_
               ? static_cast<size_t>(
                     gtk_tree_model_iter_n_children(GTK_TREE_MODEL(plugin_store_), nullptr))
               : 0;
}

void AuditAndPluginsDialog::show() {
    reload();
    if (dialog_) gtk_widget_show_all(dialog_);
}

}  // namespace rustdesk::ui::gtk
