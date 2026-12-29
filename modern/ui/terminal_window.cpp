// SPDX-License-Identifier: AGPL-3.0-only
// terminal_window.cpp — Native GTK3 Multi-Tab Interactive POSIX Remote Terminal
// Window (modern RustDesk v1.5.5 terminal_page.dart parity).
#include <rustdesk/ui/gtk_app.hpp>

namespace rustdesk::ui::gtk {

namespace {

// Strips ANSI CSI/OSC escape sequences so GTK TextView renders clean terminal text.
std::string strip_ansi(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\x1b' && i + 1 < in.size()) {
            if (in[i + 1] == '[') {
                i += 2;
                while (i < in.size() && !(in[i] >= '@' && in[i] <= '~')) ++i;
                continue;
            }
            if (in[i + 1] == ']') {
                i += 2;
                while (i < in.size() && in[i] != '\x07') ++i;
                continue;
            }
        }
        if (in[i] != '\r') out.push_back(in[i]);
    }
    return out;
}

}  // namespace

TerminalWindow::TerminalWindow(std::shared_ptr<SessionController> controller)
    : controller_(std::move(controller)) {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_),
                         (tr("Terminal") + " — " + controller_->remote_id()).c_str());
    gtk_window_set_default_size(GTK_WINDOW(window_), 860, 540);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(root), 8);
    gtk_container_add(GTK_CONTAINER(window_), root);

    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* new_tab_btn = gtk_button_new_with_label(("+ " + tr("New Terminal")).c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(new_tab_btn), "primary-btn");
    g_signal_connect(
        new_tab_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            (void)static_cast<TerminalWindow*>(ud)->open_new_tab();
        }),
        this);

    GtkWidget* sigint_btn = gtk_button_new_with_label("Ctrl+C");
    g_signal_connect(
        sigint_btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<TerminalWindow*>(ud);
            const int pg = gtk_notebook_get_current_page(GTK_NOTEBOOK(self->notebook_));
            if (pg >= 0 && static_cast<size_t>(pg) < self->tabs_.size()) {
                (void)self->controller_->send_terminal_input(self->tabs_[pg].terminal_id, "\x03");
            }
        }),
        this);

    gtk_box_pack_start(GTK_BOX(bar), new_tab_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), sigint_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), bar, FALSE, FALSE, 0);

    notebook_ = gtk_notebook_new();
    gtk_box_pack_start(GTK_BOX(root), notebook_, TRUE, TRUE, 0);

    (void)open_new_tab();
}

TerminalWindow::~TerminalWindow() { close(); }

int32_t TerminalWindow::open_new_tab() {
    const int32_t tid = next_tid_++;
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    GtkWidget* view = gtk_text_view_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(view), "terminal-view");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_CHAR);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Enter shell command...");
    GtkWidget* send_btn = gtk_button_new_with_label(tr("Send").c_str());

    g_object_set_data(G_OBJECT(entry), "tid", GINT_TO_POINTER(tid));
    g_object_set_data(G_OBJECT(send_btn), "tid", GINT_TO_POINTER(tid));
    g_object_set_data(G_OBJECT(send_btn), "entry", entry);

    auto submit = +[](GtkWidget* w, gpointer ud) {
        auto* self = static_cast<TerminalWindow*>(ud);
        const int32_t id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "tid"));
        GtkWidget* ent = GTK_IS_ENTRY(w) ? w : GTK_WIDGET(g_object_get_data(G_OBJECT(w), "entry"));
        if (!ent) return;
        const std::string cmd = gtk_entry_get_text(GTK_ENTRY(ent));
        (void)self->controller_->send_terminal_input(id, cmd + "\n");
        gtk_entry_set_text(GTK_ENTRY(ent), "");
    };
    g_signal_connect(entry, "activate", G_CALLBACK(submit), this);
    g_signal_connect(send_btn, "clicked", G_CALLBACK(submit), this);

    gtk_box_pack_start(GTK_BOX(row), entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), send_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);

    GtkWidget* tab_lbl = gtk_label_new(("Shell #" + std::to_string(tid)).c_str());
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), box, tab_lbl);
    gtk_widget_show_all(box);

    tabs_.push_back(TabWidgets{tid, box, view, entry});
    if (controller_ && controller_->is_connected()) {
        (void)controller_->open_terminal(tid, 24, 80);
    }
    return tid;
}

void TerminalWindow::append_output(int32_t terminal_id, const std::string& text) {
    for (auto& tab : tabs_) {
        if (tab.terminal_id == terminal_id && tab.text_view && GTK_IS_TEXT_VIEW(tab.text_view)) {
            GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab.text_view));
            GtkTextIter end{};
            gtk_text_buffer_get_end_iter(buf, &end);
            const std::string clean = strip_ansi(text);
            gtk_text_buffer_insert(buf, &end, clean.c_str(), -1);
            return;
        }
    }
}

size_t TerminalWindow::tab_count() const { return tabs_.size(); }

void TerminalWindow::show() {
    if (window_) gtk_widget_show_all(window_);
}

void TerminalWindow::close() {
    if (controller_ && controller_->is_connected()) {
        for (const auto& t : tabs_) (void)controller_->close_terminal(t.terminal_id);
    }
    if (window_ && GTK_IS_WIDGET(window_)) {
        gtk_widget_destroy(window_);
        window_ = nullptr;
    }
    tabs_.clear();
}

}  // namespace rustdesk::ui::gtk
