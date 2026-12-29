// SPDX-License-Identifier: AGPL-3.0-only
// remote_window.cpp — Native GTK3 Remote Desktop Session Window with
// multi-monitor bar, Display/Quality/Codec/Actions/Recording/Privacy/Whiteboard
// toolbar, embedded live Chat drawer, and File Transfer / Terminal / Port Forward
// launchers (modern RustDesk v1.5.5 Flutter desktop remote page parity).
#include <rustdesk/ui/gtk_app.hpp>
#include <rustdesk/keyboard_shortcuts.hpp>

#include <filesystem>
#include <sstream>

namespace rustdesk::ui::gtk {

RemoteSessionWindow::RemoteSessionWindow(std::shared_ptr<SessionController> controller)
    : controller_(std::move(controller)) {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_),
                         ("CppDesk — " + controller_->remote_id()).c_str());
    gtk_window_set_default_size(GTK_WINDOW(window_), 1180, 760);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window_), root);

    build_toolbar(root);
    build_display_bar(root);

    GtkWidget* paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(root), paned, TRUE, TRUE, 0);

    canvas_ = std::make_unique<RemoteCanvasWidget>(controller_.get());
    canvas_->set_on_shortcut_action([this](const std::string& action) {
        using namespace keyboard::shortcuts::action_id;
        if (action == SEND_CTRL_ALT_DEL) {
            (void)controller_->send_ctrl_alt_del();
        } else if (action == INSERT_LOCK) {
            (void)controller_->lock_remote_screen();
        } else if (action == REFRESH) {
            (void)controller_->refresh_video();
        } else if (action == TOGGLE_CHAT && chat_box_) {
            const gboolean vis = gtk_widget_get_visible(chat_box_);
            gtk_widget_set_visible(chat_box_, vis ? FALSE : TRUE);
        } else if (action == TOGGLE_QUALITY_MONITOR) {
            auto s = controller_->settings();
            s.show_quality_hud = !s.show_quality_hud;
            controller_->apply_settings(s);
            canvas_->set_show_hud(s.show_quality_hud);
        } else if (action == SCREENSHOT) {
            const auto out = std::filesystem::temp_directory_path() /
                             ("cppdesk_shot_" + controller_->remote_id() + ".png");
            (void)controller_->save_screenshot(out);
        } else if (action == TOGGLE_BLOCK_INPUT) {
            (void)controller_->toggle_block_input(!controller_->settings().block_remote_input);
        } else if (action == TOGGLE_MUTE) {
            auto s = controller_->settings();
            s.enable_audio = !s.enable_audio;
            controller_->apply_settings(s);
        } else if (action == TOGGLE_VIEW_ONLY) {
            auto s = controller_->settings();
            s.view_only = !s.view_only;
            controller_->apply_settings(s);
        } else if (action == TOGGLE_VOICE_CALL) {
            (void)controller_->raw_client().send_voice_call_request(true);
        }
    });
    gtk_paned_pack1(GTK_PANED(paned), canvas_->widget(), TRUE, FALSE);

    build_chat_drawer(paned);

    // Bottom status bar.
    GtkWidget* status_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(status_bar), 4);
    status_label_ = gtk_label_new(tr("Ready").c_str());
    gtk_label_set_xalign(GTK_LABEL(status_label_), 0.0f);
    gtk_box_pack_start(GTK_BOX(status_bar), status_label_, TRUE, TRUE, 4);
    gtk_box_pack_start(GTK_BOX(root), status_bar, FALSE, FALSE, 0);

    // Periodic UI refresh for frames/stats (30 Hz while window is alive).
    refresh_timer_id_ = g_timeout_add(
        33,
        +[](gpointer ud) -> gboolean {
            auto* self = static_cast<RemoteSessionWindow*>(ud);
            self->refresh_ui();
            return G_SOURCE_CONTINUE;
        },
        this);
}

RemoteSessionWindow::~RemoteSessionWindow() { close(); }

void RemoteSessionWindow::build_toolbar(GtkWidget* parent_box) {
    GtkWidget* tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(tb), "session-toolbar");
    gtk_box_pack_start(GTK_BOX(parent_box), tb, FALSE, FALSE, 0);

    auto add_btn = [&](const std::string& label, GCallback cb, const char* css_cls = nullptr) {
        GtkWidget* b = gtk_button_new_with_label(label.c_str());
        if (css_cls) gtk_style_context_add_class(gtk_widget_get_style_context(b), css_cls);
        g_signal_connect(b, "clicked", cb, this);
        gtk_box_pack_start(GTK_BOX(tb), b, FALSE, FALSE, 0);
        return b;
    };

    // View style selector.
    GtkWidget* view_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view_combo), "adaptive", tr("Shrink").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view_combo), "original", tr("Original").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(view_combo), "stretch", tr("Stretch").c_str());
    gtk_combo_box_set_active(GTK_COMBO_BOX(view_combo), 0);
    g_signal_connect(
        view_combo, "changed",
        G_CALLBACK(+[](GtkComboBox* cb, gpointer ud) {
            auto* self = static_cast<RemoteSessionWindow*>(ud);
            auto s = self->controller_->settings();
            const int idx = gtk_combo_box_get_active(cb);
            if (idx == 1) s.view_style = ViewStyle::Original;
            else if (idx == 2) s.view_style = ViewStyle::Stretch;
            else s.view_style = ViewStyle::Adaptive;
            self->controller_->apply_settings(s);
            self->canvas_->queue_redraw();
        }),
        this);
    gtk_box_pack_start(GTK_BOX(tb), view_combo, FALSE, FALSE, 0);

    // Quality selector.
    GtkWidget* qual_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(qual_combo), "best", tr("Good image quality").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(qual_combo), "balanced", tr("Balanced").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(qual_combo), "low", tr("Optimize reaction time").c_str());
    gtk_combo_box_set_active(GTK_COMBO_BOX(qual_combo), 1);
    g_signal_connect(
        qual_combo, "changed",
        G_CALLBACK(+[](GtkComboBox* cb, gpointer ud) {
            auto* self = static_cast<RemoteSessionWindow*>(ud);
            auto s = self->controller_->settings();
            const int idx = gtk_combo_box_get_active(cb);
            if (idx == 0) s.quality = hbb::ImageQuality::Best;
            else if (idx == 2) s.quality = hbb::ImageQuality::Low;
            else s.quality = hbb::ImageQuality::Balanced;
            self->controller_->apply_settings(s);
        }),
        this);
    gtk_box_pack_start(GTK_BOX(tb), qual_combo, FALSE, FALSE, 0);

    // Codec selector (VP9 / AV1 / VP8 / H.264 / H.265).
    GtkWidget* codec_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(codec_combo), "vp9", "VP9");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(codec_combo), "av1", "AV1");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(codec_combo), "vp8", "VP8");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(codec_combo), "h264", "H.264");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(codec_combo), "h265", "H.265");
    gtk_combo_box_set_active(GTK_COMBO_BOX(codec_combo), 0);
    g_signal_connect(
        codec_combo, "changed",
        G_CALLBACK(+[](GtkComboBox* cb, gpointer ud) {
            auto* self = static_cast<RemoteSessionWindow*>(ud);
            auto s = self->controller_->settings();
            const int idx = gtk_combo_box_get_active(cb);
            if (idx == 1) s.preferred_codec = scrap::CodecFormat::AV1;
            else if (idx == 2) s.preferred_codec = scrap::CodecFormat::VP8;
            else if (idx == 3) s.preferred_codec = scrap::CodecFormat::H264;
            else if (idx == 4) s.preferred_codec = scrap::CodecFormat::H265;
            else s.preferred_codec = scrap::CodecFormat::VP9;
            self->controller_->apply_settings(s);
        }),
        this);
    gtk_box_pack_start(GTK_BOX(tb), codec_combo, FALSE, FALSE, 0);

    // Keyboard mode selector (Map / Translate / Legacy).
    GtkWidget* kb_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kb_combo), "map", tr("Map mode").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kb_combo), "translate", tr("Translate mode").c_str());
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kb_combo), "legacy", tr("Legacy mode").c_str());
    gtk_combo_box_set_active(GTK_COMBO_BOX(kb_combo), 0);
    g_signal_connect(
        kb_combo, "changed",
        G_CALLBACK(+[](GtkComboBox* cb, gpointer ud) {
            auto* self = static_cast<RemoteSessionWindow*>(ud);
            auto s = self->controller_->settings();
            const int idx = gtk_combo_box_get_active(cb);
            if (idx == 1) s.keyboard_mode = keyboard::KeyboardMode::Translate;
            else if (idx == 2) s.keyboard_mode = keyboard::KeyboardMode::Legacy;
            else s.keyboard_mode = keyboard::KeyboardMode::Map;
            self->controller_->apply_settings(s);
        }),
        this);
    gtk_box_pack_start(GTK_BOX(tb), kb_combo, FALSE, FALSE, 0);

    // Core action buttons.
    add_btn(tr("Ctrl + Alt + Del"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        static_cast<RemoteSessionWindow*>(ud)->controller_->send_ctrl_alt_del();
    }));

    privacy_btn_ = add_btn(tr("Privacy mode"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        const bool next = !self->controller_->settings().privacy_mode;
        (void)self->controller_->toggle_privacy_mode(next);
    }));

    record_btn_ = add_btn(tr("Record"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        if (self->controller_->is_recording()) {
            self->controller_->stop_recording();
            gtk_button_set_label(GTK_BUTTON(self->record_btn_), tr("Record").c_str());
        } else {
            const auto out = std::filesystem::temp_directory_path() /
                             ("cppdesk_" + self->controller_->remote_id() + ".webm");
            if (self->controller_->start_recording(out)) {
                gtk_button_set_label(GTK_BUTTON(self->record_btn_), tr("Stop recording").c_str());
            }
        }
    }));

    add_btn(tr("Screenshot"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        const auto out = std::filesystem::temp_directory_path() /
                         ("cppdesk_shot_" + self->controller_->remote_id() + ".png");
        (void)self->controller_->save_screenshot(out);
    }));

    wb_btn_ = add_btn(tr("Whiteboard"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        const bool next = !self->controller_->settings().whiteboard_enabled;
        self->controller_->set_whiteboard_enabled(next);
        self->canvas_->queue_redraw();
    }));

    add_btn("Undo", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        self->controller_->whiteboard_undo();
        self->canvas_->queue_redraw();
    }));

    add_btn("Clear WB", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        self->controller_->whiteboard_clear();
        self->canvas_->queue_redraw();
    }));

    add_btn(tr("Voice Call"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        (void)static_cast<RemoteSessionWindow*>(ud)->controller_->raw_client().send_voice_call_request(
            true);
    }));

    add_btn(tr("Elevate"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        (void)static_cast<RemoteSessionWindow*>(ud)->controller_->raw_client().send_elevation_request(
            true);
    }));

    add_btn("+Virtual Display", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        (void)self->controller_->toggle_virtual_display(0, true);
    }));

    add_btn("HUD", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        auto s = self->controller_->settings();
        s.show_quality_hud = !s.show_quality_hud;
        self->controller_->apply_settings(s);
        self->canvas_->set_show_hud(s.show_quality_hud);
    }));

    add_btn(tr("Transfer file"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        if (self->on_open_ft_) self->on_open_ft_(self->controller_);
    }));

    add_btn(tr("Terminal"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        if (self->on_open_term_) self->on_open_term_(self->controller_);
    }));

    add_btn(tr("TCP Tunneling"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        if (self->on_open_pf_) self->on_open_pf_(self->controller_);
    }));

    add_btn(tr("Chat"), G_CALLBACK(+[](GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        if (self->chat_box_) {
            const gboolean vis = gtk_widget_get_visible(self->chat_box_);
            gtk_widget_set_visible(self->chat_box_, vis ? FALSE : TRUE);
        }
    }));

    GtkWidget* disc = gtk_button_new_with_label(tr("Disconnect").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(disc), "danger-btn");
    g_signal_connect(
        disc, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* self = static_cast<RemoteSessionWindow*>(ud);
            self->controller_->disconnect("Closed by user");
            self->close();
        }),
        this);
    gtk_box_pack_end(GTK_BOX(tb), disc, FALSE, FALSE, 0);
}

void RemoteSessionWindow::build_display_bar(GtkWidget* parent_box) {
    display_bar_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(display_bar_), 4);
    gtk_box_pack_start(GTK_BOX(parent_box), display_bar_, FALSE, FALSE, 0);
    rebuild_display_buttons();
}

void RemoteSessionWindow::rebuild_display_buttons() {
    if (!display_bar_) return;
    GList* children = gtk_container_get_children(GTK_CONTAINER(display_bar_));
    for (GList* it = children; it != nullptr; it = it->next) {
        gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(children);

    const auto pi = controller_->peer_info();
    const int n = std::max(1, pi.displays_size());
    for (int i = 0; i < n; ++i) {
        std::string title = tr("Display") + " " + std::to_string(i + 1);
        if (i < pi.displays_size()) {
            title += " (" + std::to_string(pi.displays(i).width()) + "x" +
                     std::to_string(pi.displays(i).height()) + ")";
        }
        GtkWidget* b = gtk_button_new_with_label(title.c_str());
        g_object_set_data(G_OBJECT(b), "disp_idx", GINT_TO_POINTER(i));
        g_signal_connect(
            b, "clicked",
            G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
                auto* self = static_cast<RemoteSessionWindow*>(ud);
                const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "disp_idx"));
                (void)self->controller_->switch_display(idx);
            }),
            this);
        gtk_box_pack_start(GTK_BOX(display_bar_), b, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(display_bar_);
}

void RemoteSessionWindow::build_chat_drawer(GtkWidget* parent_paned) {
    chat_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(chat_box_), 8);
    gtk_widget_set_size_request(chat_box_, 260, -1);

    GtkWidget* hdr = gtk_label_new(tr("Chat").c_str());
    gtk_style_context_add_class(gtk_widget_get_style_context(hdr), "section-title");
    gtk_label_set_xalign(GTK_LABEL(hdr), 0.0f);
    gtk_box_pack_start(GTK_BOX(chat_box_), hdr, FALSE, FALSE, 0);

    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    chat_view_ = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(chat_view_), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(chat_view_), GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(scroll), chat_view_);
    gtk_box_pack_start(GTK_BOX(chat_box_), scroll, TRUE, TRUE, 0);

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    chat_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(chat_entry_), tr("Write a message").c_str());
    GtkWidget* send_btn = gtk_button_new_with_label(tr("Send").c_str());
    auto send_cb = +[](GtkWidget*, gpointer ud) {
        auto* self = static_cast<RemoteSessionWindow*>(ud);
        const std::string text = gtk_entry_get_text(GTK_ENTRY(self->chat_entry_));
        if (!text.empty()) {
            (void)self->controller_->send_chat(text);
            gtk_entry_set_text(GTK_ENTRY(self->chat_entry_), "");
            self->append_chat_message(SessionChatEntry{0, true, "Me", text});
        }
    };
    g_signal_connect(send_btn, "clicked", G_CALLBACK(send_cb), this);
    g_signal_connect(chat_entry_, "activate", G_CALLBACK(send_cb), this);
    gtk_box_pack_start(GTK_BOX(row), chat_entry_, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), send_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(chat_box_), row, FALSE, FALSE, 0);

    gtk_paned_pack2(GTK_PANED(parent_paned), chat_box_, FALSE, TRUE);
}

void RemoteSessionWindow::show() {
    if (window_) {
        gtk_widget_show_all(window_);
        if (chat_box_) gtk_widget_set_visible(chat_box_, FALSE);
    }
}

void RemoteSessionWindow::close() {
    if (refresh_timer_id_ != 0) {
        g_source_remove(refresh_timer_id_);
        refresh_timer_id_ = 0;
    }
    if (window_ && GTK_IS_WIDGET(window_)) {
        gtk_widget_destroy(window_);
        window_ = nullptr;
    }
}

void RemoteSessionWindow::refresh_ui() {
    if (!controller_) return;
    if (canvas_) canvas_->queue_redraw();
    if (status_label_ && GTK_IS_LABEL(status_label_)) {
        const auto q = controller_->quality_stats();
        const auto pi = controller_->peer_info();
        std::ostringstream oss;
        oss << (controller_->is_connected() ? tr("Connected") : tr("Disconnected"))
            << " | " << pi.hostname() << " (" << pi.platform() << ")"
            << " | Frames: " << q.frames_decoded
            << " | RTT: " << q.last_rtt_ms << "ms";
        gtk_label_set_text(GTK_LABEL(status_label_), oss.str().c_str());
    }
}

void RemoteSessionWindow::append_chat_message(const SessionChatEntry& entry) {
    if (!chat_view_ || !GTK_IS_TEXT_VIEW(chat_view_)) return;
    GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_view_));
    GtkTextIter end{};
    gtk_text_buffer_get_end_iter(buf, &end);
    const std::string line = "[" + entry.sender + "] " + entry.text + "\n";
    gtk_text_buffer_insert(buf, &end, line.c_str(), -1);
}

void RemoteSessionWindow::set_on_open_file_transfer(
    std::function<void(std::shared_ptr<SessionController>)> cb) {
    on_open_ft_ = std::move(cb);
}

void RemoteSessionWindow::set_on_open_terminal(
    std::function<void(std::shared_ptr<SessionController>)> cb) {
    on_open_term_ = std::move(cb);
}

void RemoteSessionWindow::set_on_open_port_forward(
    std::function<void(std::shared_ptr<SessionController>)> cb) {
    on_open_pf_ = std::move(cb);
}

}  // namespace rustdesk::ui::gtk
