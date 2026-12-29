// SPDX-License-Identifier: AGPL-3.0-only
// file_transfer_window.cpp — Native GTK3 Dual-Pane Local/Remote File Transfer
// Window (modern RustDesk v1.5.5 file_manager_page.dart parity).
#include <rustdesk/ui/gtk_app.hpp>

#include <base/fs.hpp>

namespace rustdesk::ui::gtk {

namespace {

enum {
    COL_TYPE = 0,
    COL_NAME = 1,
    COL_SIZE = 2,
    COL_COUNT = 3,
};

GtkWidget* make_file_tree(GtkListStore* store) {
    GtkWidget* tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    auto add_col = [&](const std::string& title, int col_id, bool expand) {
        GtkCellRenderer* r = gtk_cell_renderer_text_new();
        GtkTreeViewColumn* c = gtk_tree_view_column_new_with_attributes(
            title.c_str(), r, "text", col_id, nullptr);
        gtk_tree_view_column_set_expand(c, expand ? TRUE : FALSE);
        gtk_tree_view_column_set_resizable(c, TRUE);
        gtk_tree_view_append_column(GTK_TREE_VIEW(tree), c);
    };
    add_col(tr("Type"), COL_TYPE, false);
    add_col(tr("Name"), COL_NAME, true);
    add_col(tr("Size"), COL_SIZE, false);
    return tree;
}

std::string format_bytes(uint64_t sz) {
    if (sz < 1024) return std::to_string(sz) + " B";
    if (sz < 1024 * 1024) return std::to_string(sz / 1024) + " KB";
    return std::to_string(sz / (1024 * 1024)) + " MB";
}

}  // namespace

FileTransferWindow::FileTransferWindow(std::shared_ptr<SessionController> controller)
    : controller_(std::move(controller)),
      current_local_dir_(base::fs::get_home_as_string()) {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_),
                         (tr("Transfer file") + " — " + controller_->remote_id()).c_str());
    gtk_window_set_default_size(GTK_WINDOW(window_), 1040, 640);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(root), 10);
    gtk_container_add(GTK_CONTAINER(window_), root);

    // Top action bar.
    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* upload_btn = gtk_button_new_with_label((tr("Send") + " ->").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(upload_btn), "primary-btn");
    GtkWidget* download_btn = gtk_button_new_with_label(("<- " + tr("Receive")).c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(download_btn), "primary-btn");
    GtkWidget* hidden_chk = gtk_check_button_new_with_label(tr("Show Hidden Files").c_str());
    GtkWidget* refresh_btn = gtk_button_new_with_label(tr("Refresh").c_str());

    gtk_box_pack_start(GTK_BOX(bar), upload_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), download_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), refresh_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), hidden_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), bar, FALSE, FALSE, 0);

    // Dual panes.
    GtkWidget* paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(root), paned, TRUE, TRUE, 0);

    // Left: Local pane.
    GtkWidget* lbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget* lhdr = gtk_label_new(tr("Local Computer").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(lhdr), "section-title");
    gtk_label_set_xalign(GTK_LABEL(lhdr), 0.0f);
    local_path_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(local_path_entry_), current_local_dir_.c_str());
    local_store_ = gtk_list_store_new(COL_COUNT, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    local_tree_ = make_file_tree(local_store_);
    GtkWidget* lscroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(lscroll), local_tree_);
    gtk_box_pack_start(GTK_BOX(lbox), lhdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(lbox), local_path_entry_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(lbox), lscroll, TRUE, TRUE, 0);
    gtk_paned_pack1(GTK_PANED(paned), lbox, TRUE, FALSE);

    // Right: Remote pane.
    GtkWidget* rbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget* rhdr = gtk_label_new(tr("Remote Computer").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(rhdr), "section-title");
    gtk_label_set_xalign(GTK_LABEL(rhdr), 0.0f);
    remote_path_entry_ = gtk_entry_new();
    remote_store_ = gtk_list_store_new(COL_COUNT, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    remote_tree_ = make_file_tree(remote_store_);
    GtkWidget* rscroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_container_add(GTK_CONTAINER(rscroll), remote_tree_);
    gtk_box_pack_start(GTK_BOX(rbox), rhdr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(rbox), remote_path_entry_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(rbox), rscroll, TRUE, TRUE, 0);
    gtk_paned_pack2(GTK_PANED(paned), rbox, TRUE, FALSE);

    // Job status bar.
    job_status_label_ = gtk_label_new(tr("Ready").c_str());
    gtk_label_set_xalign(GTK_LABEL(job_status_label_), 0.0f);
    gtk_box_pack_start(GTK_BOX(root), job_status_label_, FALSE, FALSE, 0);

    // Wire signals.
    g_signal_connect(
        hidden_chk, "toggled",
        G_CALLBACK(+[](GtkToggleButton* tb, gpointer ud) {
            auto* self = static_cast<FileTransferWindow*>(ud);
            self->show_hidden_ = gtk_toggle_button_get_active(tb) != FALSE;
            self->refresh_local(self->current_local_dir_);
            self->refresh_remote(self->current_remote_dir_);
        }),
        this);

    g_signal_connect(
        refresh_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<FileTransferWindow*>(ud);
            self->refresh_local(gtk_entry_get_text(GTK_ENTRY(self->local_path_entry_)));
            self->refresh_remote(gtk_entry_get_text(GTK_ENTRY(self->remote_path_entry_)));
        }),
        this);

    g_signal_connect(
        upload_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<FileTransferWindow*>(ud);
            GtkTreeSelection* sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(self->local_tree_));
            GtkTreeModel* model = nullptr;
            GtkTreeIter iter{};
            if (gtk_tree_selection_get_selected(sel, &model, &iter)) {
                gchar* name = nullptr;
                gtk_tree_model_get(model, &iter, COL_NAME, &name, -1);
                if (name) {
                    const auto src = self->current_local_dir_ / name;
                    const bool ok = self->controller_->upload_file(src, self->current_remote_dir_);
                    gtk_label_set_text(GTK_LABEL(self->job_status_label_),
                                       ok ? "Upload complete" : "Upload failed");
                    g_free(name);
                    self->refresh_remote(self->current_remote_dir_);
                }
            }
        }),
        this);

    g_signal_connect(
        download_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<FileTransferWindow*>(ud);
            GtkTreeSelection* sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(self->remote_tree_));
            GtkTreeModel* model = nullptr;
            GtkTreeIter iter{};
            if (gtk_tree_selection_get_selected(sel, &model, &iter)) {
                gchar* name = nullptr;
                gtk_tree_model_get(model, &iter, COL_NAME, &name, -1);
                if (name) {
                    const std::string rpath =
                        (std::filesystem::path(self->current_remote_dir_) / name).string();
                    const auto dst = self->current_local_dir_ / name;
                    const bool ok = self->controller_->download_file(rpath, dst);
                    gtk_label_set_text(GTK_LABEL(self->job_status_label_),
                                       ok ? "Download complete" : "Download failed");
                    g_free(name);
                    self->refresh_local(self->current_local_dir_);
                }
            }
        }),
        this);

    refresh_local(current_local_dir_);
}

FileTransferWindow::~FileTransferWindow() { close(); }

void FileTransferWindow::show() {
    if (window_) gtk_widget_show_all(window_);
}

void FileTransferWindow::close() {
    if (window_ && GTK_IS_WIDGET(window_)) {
        gtk_widget_destroy(window_);
        window_ = nullptr;
    }
}

void FileTransferWindow::refresh_local(const std::filesystem::path& dir) {
    if (!local_store_) return;
    current_local_dir_ = dir;
    if (local_path_entry_) gtk_entry_set_text(GTK_ENTRY(local_path_entry_), dir.c_str());
    gtk_list_store_clear(local_store_);
    try {
        const auto fd = base::fs::read_dir(dir, show_hidden_);
        for (const auto& e : fd.entries()) {
            GtkTreeIter iter{};
            gtk_list_store_append(local_store_, &iter);
            const char* typ = (e.entry_type() == hbb::FileType::Dir) ? "DIR" : "FILE";
            const std::string sz =
                (e.entry_type() == hbb::FileType::Dir) ? "-" : format_bytes(e.size());
            gtk_list_store_set(local_store_, &iter, COL_TYPE, typ, COL_NAME, e.name().c_str(),
                               COL_SIZE, sz.c_str(), -1);
        }
    } catch (...) {
    }
}

void FileTransferWindow::refresh_remote(const std::string& dir) {
    if (!remote_store_ || !controller_) return;
    current_remote_dir_ = dir;
    if (remote_path_entry_) gtk_entry_set_text(GTK_ENTRY(remote_path_entry_), dir.c_str());
    gtk_list_store_clear(remote_store_);
    if (!controller_->is_connected()) return;
    const auto fd = controller_->read_remote_dir(dir, show_hidden_);
    if (!fd.has_value()) return;
    current_remote_dir_ = fd->path();
    if (remote_path_entry_) {
        gtk_entry_set_text(GTK_ENTRY(remote_path_entry_), current_remote_dir_.c_str());
    }
    for (const auto& e : fd->entries()) {
        GtkTreeIter iter{};
        gtk_list_store_append(remote_store_, &iter);
        const char* typ = (e.entry_type() == hbb::FileType::Dir) ? "DIR" : "FILE";
        const std::string sz =
            (e.entry_type() == hbb::FileType::Dir) ? "-" : format_bytes(e.size());
        gtk_list_store_set(remote_store_, &iter, COL_TYPE, typ, COL_NAME, e.name().c_str(),
                           COL_SIZE, sz.c_str(), -1);
    }
}

size_t FileTransferWindow::local_row_count() const {
    return local_store_ ? static_cast<size_t>(
                              gtk_tree_model_iter_n_children(GTK_TREE_MODEL(local_store_), nullptr))
                        : 0;
}

size_t FileTransferWindow::remote_row_count() const {
    return remote_store_
               ? static_cast<size_t>(
                     gtk_tree_model_iter_n_children(GTK_TREE_MODEL(remote_store_), nullptr))
               : 0;
}

}  // namespace rustdesk::ui::gtk
