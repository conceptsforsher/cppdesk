// SPDX-License-Identifier: AGPL-3.0-only
// port_forward_window.cpp — Native GTK3 TCP / RDP Port Forwarding Manager
// Window (modern RustDesk v1.5.5 port_forward_page.dart parity).
#include <rustdesk/ui/gtk_app.hpp>

#include <cstdlib>

namespace rustdesk::ui::gtk {

namespace {

enum {
    PF_COL_LOCAL = 0,
    PF_COL_RHOST = 1,
    PF_COL_RPORT = 2,
    PF_COL_MODE = 3,
    PF_COL_STATUS = 4,
    PF_COL_COUNT = 5,
};

}  // namespace

PortForwardWindow::PortForwardWindow(std::shared_ptr<SessionController> controller)
    : controller_(std::move(controller)) {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_),
                         (tr("TCP Tunneling") + " — " + controller_->remote_id()).c_str());
    gtk_window_set_default_size(GTK_WINDOW(window_), 760, 480);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(root), 12);
    gtk_container_add(GTK_CONTAINER(window_), root);

    // Add tunnel bar.
    GtkWidget* form = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    local_port_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(local_port_entry_), "Local Port (e.g. 8080)");
    gtk_entry_set_width_chars(GTK_ENTRY(local_port_entry_), 14);

    remote_host_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(remote_host_entry_), "127.0.0.1");
    gtk_entry_set_placeholder_text(GTK_ENTRY(remote_host_entry_), "Remote Host");

    remote_port_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(remote_port_entry_), "Remote Port (e.g. 80)");
    gtk_entry_set_width_chars(GTK_ENTRY(remote_port_entry_), 14);

    rdp_check_ = gtk_check_button_new_with_label("RDP");

    GtkWidget* add_btn = gtk_button_new_with_label(tr("Add Tunnel").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(add_btn), "primary-btn");
    g_signal_connect(
        add_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<PortForwardWindow*>(ud);
            const int lp = std::atoi(gtk_entry_get_text(GTK_ENTRY(self->local_port_entry_)));
            const std::string rh = gtk_entry_get_text(GTK_ENTRY(self->remote_host_entry_));
            const int rp = std::atoi(gtk_entry_get_text(GTK_ENTRY(self->remote_port_entry_)));
            const bool is_rdp =
                gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->rdp_check_)) != FALSE;
            if (lp > 0 && lp <= 65535 && rp > 0 && rp <= 65535 && !rh.empty()) {
                (void)self->add_rule_from_inputs(static_cast<uint16_t>(lp), rh,
                                                 static_cast<uint16_t>(rp), is_rdp);
            }
        }),
        this);

    gtk_box_pack_start(GTK_BOX(form), local_port_entry_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(form), remote_host_entry_, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(form), remote_port_entry_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(form), rdp_check_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(form), add_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), form, FALSE, FALSE, 0);

    // Rules table.
    store_ = gtk_list_store_new(PF_COL_COUNT, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                G_TYPE_STRING, G_TYPE_STRING);
    tree_ = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store_));
    auto add_col = [&](const char* title, int col, bool expand) {
        GtkCellRenderer* r = gtk_cell_renderer_text_new();
        GtkTreeViewColumn* c =
            gtk_tree_view_column_new_with_attributes(title, r, "text", col, nullptr);
        gtk_tree_view_column_set_expand(c, expand ? TRUE : FALSE);
        gtk_tree_view_append_column(GTK_TREE_VIEW(tree_), c);
    };
    add_col("Local Port", PF_COL_LOCAL, false);
    add_col("Remote Host", PF_COL_RHOST, true);
    add_col("Remote Port", PF_COL_RPORT, false);
    add_col("Mode", PF_COL_MODE, false);
    add_col("Status", PF_COL_STATUS, false);

    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(scroll), tree_);
    gtk_box_pack_start(GTK_BOX(root), scroll, TRUE, TRUE, 0);

    reload_rules();
}

PortForwardWindow::~PortForwardWindow() { close(); }

bool PortForwardWindow::add_rule_from_inputs(uint16_t local_port, const std::string& remote_host,
                                             uint16_t remote_port, bool is_rdp) {
    if (!controller_) return false;
    port_forward::PortForwardRule rule{local_port, remote_host, remote_port, is_rdp};
    if (!controller_->add_port_forward_rule(rule)) return false;
    reload_rules();
    return true;
}

void PortForwardWindow::reload_rules() {
    if (!store_ || !controller_) return;
    gtk_list_store_clear(store_);
    for (const auto& r : controller_->port_forward_rules()) {
        GtkTreeIter iter{};
        gtk_list_store_append(store_, &iter);
        gtk_list_store_set(store_, &iter, PF_COL_LOCAL, std::to_string(r.local_port).c_str(),
                           PF_COL_RHOST, r.remote_host.c_str(), PF_COL_RPORT,
                           std::to_string(r.remote_port).c_str(), PF_COL_MODE,
                           r.is_rdp ? "RDP" : "TCP", PF_COL_STATUS, "Configured", -1);
    }
}

size_t PortForwardWindow::rule_count() const {
    return store_ ? static_cast<size_t>(
                        gtk_tree_model_iter_n_children(GTK_TREE_MODEL(store_), nullptr))
                  : 0;
}

void PortForwardWindow::show() {
    if (window_) gtk_widget_show_all(window_);
}

void PortForwardWindow::close() {
    if (window_ && GTK_IS_WIDGET(window_)) {
        gtk_widget_destroy(window_);
        window_ = nullptr;
    }
}

}  // namespace rustdesk::ui::gtk
