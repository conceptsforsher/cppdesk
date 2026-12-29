// SPDX-License-Identifier: AGPL-3.0-only
// tabbed_remote_window.cpp — Multi-tabbed Remote Desktop Workspace and
// CameraViewerWindow (modern RustDesk v1.5.5 desktop_tab.dart + camera_page.dart).
#include <rustdesk/ui/gtk_extras.hpp>

#include <filesystem>

namespace rustdesk::ui::gtk {

// --- TabbedRemoteWorkspace ---------------------------------------------------

TabbedRemoteWorkspace::TabbedRemoteWorkspace() {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_), "CppDesk — Remote Sessions");
    gtk_window_set_default_size(GTK_WINDOW(window_), 1240, 800);

    notebook_ = gtk_notebook_new();
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(notebook_), TRUE);
    gtk_container_add(GTK_CONTAINER(window_), notebook_);
}

TabbedRemoteWorkspace::~TabbedRemoteWorkspace() { close(); }

int TabbedRemoteWorkspace::add_session_tab(std::shared_ptr<SessionController> controller) {
    if (!controller || !notebook_) return -1;

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget* tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(tb), "session-toolbar");

    // Keyboard mode switcher per tab.
    GtkWidget* kb_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kb_combo), "map", "Map Mode");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kb_combo), "legacy", "Legacy Mode");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kb_combo), "translate", "Translate Mode");
    gtk_combo_box_set_active(GTK_COMBO_BOX(kb_combo), 0);

    GtkWidget* vo_chk = gtk_check_button_new_with_label(tr("View only").c_str());
    GtkWidget* blk_chk = gtk_check_button_new_with_label(tr("Block user input").c_str());
    GtkWidget* cad_btn = gtk_button_new_with_label("Ctrl+Alt+Del");

    auto* raw_ctrl = controller.get();
    g_signal_connect(
        kb_combo, "changed",
        G_CALLBACK(+[](GtkComboBox* cb, gpointer ud) {
            auto* c = static_cast<SessionController*>(ud);
            auto s = c->settings();
            const int idx = gtk_combo_box_get_active(cb);
            if (idx == 1) s.keyboard_mode = keyboard::KeyboardMode::Legacy;
            else if (idx == 2) s.keyboard_mode = keyboard::KeyboardMode::Translate;
            else s.keyboard_mode = keyboard::KeyboardMode::Map;
            c->apply_settings(s);
        }),
        raw_ctrl);
    g_signal_connect(
        vo_chk, "toggled",
        G_CALLBACK(+[](GtkToggleButton* b, gpointer ud) {
            auto* c = static_cast<SessionController*>(ud);
            auto s = c->settings();
            s.view_only = gtk_toggle_button_get_active(b) != FALSE;
            c->apply_settings(s);
        }),
        raw_ctrl);
    g_signal_connect(
        blk_chk, "toggled",
        G_CALLBACK(+[](GtkToggleButton* b, gpointer ud) {
            auto* c = static_cast<SessionController*>(ud);
            (void)c->toggle_block_input(gtk_toggle_button_get_active(b) != FALSE);
        }),
        raw_ctrl);
    g_signal_connect(
        cad_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            (void)static_cast<SessionController*>(ud)->send_ctrl_alt_del();
        }),
        raw_ctrl);

    gtk_box_pack_start(GTK_BOX(tb), kb_combo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tb), vo_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tb), blk_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tb), cad_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), tb, FALSE, FALSE, 0);

    auto canvas = std::make_unique<RemoteCanvasWidget>(raw_ctrl);
    gtk_box_pack_start(GTK_BOX(box), canvas->widget(), TRUE, TRUE, 0);

    // Tab header with title + close 'x' button.
    GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* lbl = gtk_label_new(controller->remote_id().c_str());
    GtkWidget* xbtn = gtk_button_new_with_label("×");
    gtk_button_set_relief(GTK_BUTTON(xbtn), GTK_RELIEF_NONE);
    g_object_set_data(G_OBJECT(xbtn), "page_widget", box);
    g_signal_connect(
        xbtn, "clicked",
        G_CALLBACK(+[](GtkButton* b, gpointer ud) {
            auto* self = static_cast<TabbedRemoteWorkspace*>(ud);
            GtkWidget* pw = GTK_WIDGET(g_object_get_data(G_OBJECT(b), "page_widget"));
            const int pg = gtk_notebook_page_num(GTK_NOTEBOOK(self->notebook_), pw);
            if (pg >= 0) (void)self->close_tab(pg);
        }),
        this);
    gtk_box_pack_start(GTK_BOX(hdr), lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hdr), xbtn, FALSE, FALSE, 0);
    gtk_widget_show_all(hdr);

    const int page_idx = gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), box, hdr);
    gtk_widget_show_all(box);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook_), page_idx);

    tabs_.push_back(TabEntry{std::move(controller), std::move(canvas), box});
    return page_idx;
}

bool TabbedRemoteWorkspace::close_tab(int page_index) {
    if (!notebook_ || page_index < 0 || static_cast<size_t>(page_index) >= tabs_.size()) {
        return false;
    }
    tabs_[static_cast<size_t>(page_index)].controller->disconnect("Tab closed");
    gtk_notebook_remove_page(GTK_NOTEBOOK(notebook_), page_index);
    tabs_.erase(tabs_.begin() + page_index);
    return true;
}

int TabbedRemoteWorkspace::tab_count() const { return static_cast<int>(tabs_.size()); }

void TabbedRemoteWorkspace::show() {
    if (window_) gtk_widget_show_all(window_);
}

void TabbedRemoteWorkspace::close() {
    for (auto& t : tabs_) {
        if (t.controller) t.controller->disconnect("Workspace closed");
    }
    tabs_.clear();
    if (window_ && GTK_IS_WIDGET(window_)) {
        gtk_widget_destroy(window_);
        window_ = nullptr;
    }
}

// --- CameraViewerWindow ------------------------------------------------------

CameraViewerWindow::CameraViewerWindow(std::shared_ptr<SessionController> controller)
    : controller_(std::move(controller)) {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_),
                         (tr("View Camera") + " — " + controller_->remote_id()).c_str());
    gtk_window_set_default_size(GTK_WINDOW(window_), 800, 560);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_add(GTK_CONTAINER(window_), root);

    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(bar), "session-toolbar");
    cam_combo_ = gtk_combo_box_text_new();
    GtkWidget* snap_btn = gtk_button_new_with_label(tr("Screenshot").c_str());
    g_signal_connect(
        snap_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<CameraViewerWindow*>(ud);
            const auto out = std::filesystem::temp_directory_path() /
                             ("cppdesk_cam_" + self->controller_->remote_id() + ".png");
            (void)self->controller_->save_screenshot(out);
        }),
        this);

    gtk_box_pack_start(GTK_BOX(bar), cam_combo_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), snap_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), bar, FALSE, FALSE, 0);

    canvas_ = std::make_unique<RemoteCanvasWidget>(controller_.get());
    gtk_box_pack_start(GTK_BOX(root), canvas_->widget(), TRUE, TRUE, 0);

    set_camera_list({"Camera 0"});
}

CameraViewerWindow::~CameraViewerWindow() { close(); }

void CameraViewerWindow::set_camera_list(const std::vector<std::string>& names) {
    if (!cam_combo_) return;
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(cam_combo_));
    cam_count_ = 0;
    for (size_t i = 0; i < names.size(); ++i) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(cam_combo_), std::to_string(i).c_str(),
                                  names[i].c_str());
        ++cam_count_;
    }
    if (cam_count_ > 0) gtk_combo_box_set_active(GTK_COMBO_BOX(cam_combo_), 0);
}

int CameraViewerWindow::camera_count() const { return cam_count_; }

void CameraViewerWindow::show() {
    if (window_) gtk_widget_show_all(window_);
}

void CameraViewerWindow::close() {
    if (window_ && GTK_IS_WIDGET(window_)) {
        gtk_widget_destroy(window_);
        window_ = nullptr;
    }
}

}  // namespace rustdesk::ui::gtk
