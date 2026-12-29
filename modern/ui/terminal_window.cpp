// SPDX-License-Identifier: AGPL-3.0-only
// terminal_window.cpp — Native GTK3 Multi-Tab Interactive POSIX Remote Terminal
// Window with real ANSI SGR color rendering (modern RustDesk v1.5.5
// terminal_page.dart parity).
#include <rustdesk/ui/gtk_app.hpp>

#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace rustdesk::ui::gtk {

namespace {

struct AnsiColorDef {
    int code;
    const char* name;
    const char* hex;
};

constexpr AnsiColorDef kAnsiColors[] = {
    {30, "ansi_fg_30", "#1e222a"}, {31, "ansi_fg_31", "#e06c75"},
    {32, "ansi_fg_32", "#98c379"}, {33, "ansi_fg_33", "#e5c07b"},
    {34, "ansi_fg_34", "#61afef"}, {35, "ansi_fg_35", "#c678dd"},
    {36, "ansi_fg_36", "#56b6c2"}, {37, "ansi_fg_37", "#dcdfe4"},
    {90, "ansi_fg_90", "#5c6370"}, {91, "ansi_fg_91", "#ff7b86"},
    {92, "ansi_fg_92", "#b5e890"}, {93, "ansi_fg_93", "#ffd68a"},
    {94, "ansi_fg_94", "#7cc4ff"}, {95, "ansi_fg_95", "#de97ff"},
    {96, "ansi_fg_96", "#6edbe8"}, {97, "ansi_fg_97", "#ffffff"},
};

void init_ansi_tags(GtkTextBuffer* buf) {
    gtk_text_buffer_create_tag(buf, "ansi_bold", "weight", PANGO_WEIGHT_BOLD, nullptr);
    for (const auto& c : kAnsiColors) {
        gtk_text_buffer_create_tag(buf, c.name, "foreground", c.hex, nullptr);
    }
}

const char* ansi_tag_for_code(int code) {
    for (const auto& c : kAnsiColors) {
        if (c.code == code) return c.name;
    }
    return nullptr;
}

// Parses ANSI SGR color sequences (\x1b[...m), strips other CSI/OSC sequences,
// and inserts styled UTF-8 spans into `buf`.
void insert_ansi_styled(GtkTextBuffer* buf, const std::string& in) {
    GtkTextIter end{};
    gtk_text_buffer_get_end_iter(buf, &end);

    const char* cur_color_tag = nullptr;
    bool cur_bold = false;
    std::string run;

    auto flush_run = [&]() {
        if (run.empty()) return;
        gtk_text_buffer_get_end_iter(buf, &end);
        const gint start_off = gtk_text_iter_get_offset(&end);
        gtk_text_buffer_insert(buf, &end, run.c_str(), static_cast<gint>(run.size()));
        if (cur_color_tag || cur_bold) {
            GtkTextIter s_it{};
            GtkTextIter e_it{};
            gtk_text_buffer_get_iter_at_offset(buf, &s_it, start_off);
            gtk_text_buffer_get_end_iter(buf, &e_it);
            if (cur_color_tag) {
                gtk_text_buffer_apply_tag_by_name(buf, cur_color_tag, &s_it, &e_it);
            }
            if (cur_bold) {
                gtk_text_buffer_apply_tag_by_name(buf, "ansi_bold", &s_it, &e_it);
            }
        }
        run.clear();
    };

    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\x1b' && i + 1 < in.size()) {
            if (in[i + 1] == '[') {
                flush_run();
                size_t j = i + 2;
                while (j < in.size() && !(in[j] >= '@' && in[j] <= '~')) ++j;
                if (j < in.size() && in[j] == 'm') {
                    const std::string params = in.substr(i + 2, j - (i + 2));
                    if (params.empty()) {
                        cur_color_tag = nullptr;
                        cur_bold = false;
                    } else {
                        std::istringstream iss(params);
                        std::string tok;
                        while (std::getline(iss, tok, ';')) {
                            const int code = tok.empty() ? 0 : std::atoi(tok.c_str());
                            if (code == 0) {
                                cur_color_tag = nullptr;
                                cur_bold = false;
                            } else if (code == 1) {
                                cur_bold = true;
                            } else if (code == 22) {
                                cur_bold = false;
                            } else if (code == 39) {
                                cur_color_tag = nullptr;
                            } else if (const char* t = ansi_tag_for_code(code)) {
                                cur_color_tag = t;
                            }
                        }
                    }
                }
                i = (j < in.size()) ? j : (in.size() - 1);
                continue;
            }
            if (in[i + 1] == ']') {
                flush_run();
                i += 2;
                while (i < in.size() && in[i] != '\x07') ++i;
                continue;
            }
        }
        if (in[i] != '\r') run.push_back(in[i]);
    }
    flush_run();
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
    init_ansi_tags(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)));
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
            insert_ansi_styled(buf, text);
            return;
        }
    }
}

std::string TerminalWindow::terminal_text(int32_t terminal_id) const {
    for (const auto& tab : tabs_) {
        if (tab.terminal_id == terminal_id && tab.text_view && GTK_IS_TEXT_VIEW(tab.text_view)) {
            GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab.text_view));
            GtkTextIter start{};
            GtkTextIter end{};
            gtk_text_buffer_get_start_iter(buf, &start);
            gtk_text_buffer_get_end_iter(buf, &end);
            gchar* txt = gtk_text_buffer_get_text(buf, &start, &end, FALSE);
            std::string out = txt ? txt : "";
            if (txt) g_free(txt);
            return out;
        }
    }
    return {};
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
