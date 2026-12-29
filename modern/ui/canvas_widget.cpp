// SPDX-License-Identifier: AGPL-3.0-only
// canvas_widget.cpp — Native GTK3 GtkDrawingArea + Cairo ARGB32 remote desktop
// framebuffer renderer with Whiteboard annotation overlay, remote cursor
// compositing, Quality Monitor HUD, and full GDK mouse/keyboard forwarding.
#include <rustdesk/ui/gtk_app.hpp>
#include <rustdesk/keyboard_shortcuts.hpp>

#include <gdk/gdkkeysyms.h>

#include <algorithm>
#include <cmath>
#include <sstream>

namespace rustdesk::ui::gtk {

namespace {

std::optional<hbb::ControlKey> gdk_keyval_to_control(guint keyval) {
    switch (keyval) {
        case GDK_KEY_Return: return hbb::ControlKey::Return;
        case GDK_KEY_KP_Enter: return hbb::ControlKey::NumpadEnter;
        case GDK_KEY_BackSpace: return hbb::ControlKey::Backspace;
        case GDK_KEY_Tab:
        case GDK_KEY_ISO_Left_Tab: return hbb::ControlKey::Tab;
        case GDK_KEY_Escape: return hbb::ControlKey::Escape;
        case GDK_KEY_Delete: return hbb::ControlKey::Delete;
        case GDK_KEY_Insert: return hbb::ControlKey::Insert;
        case GDK_KEY_Home: return hbb::ControlKey::Home;
        case GDK_KEY_End: return hbb::ControlKey::End;
        case GDK_KEY_Page_Up: return hbb::ControlKey::PageUp;
        case GDK_KEY_Page_Down: return hbb::ControlKey::PageDown;
        case GDK_KEY_Up: return hbb::ControlKey::UpArrow;
        case GDK_KEY_Down: return hbb::ControlKey::DownArrow;
        case GDK_KEY_Left: return hbb::ControlKey::LeftArrow;
        case GDK_KEY_Right: return hbb::ControlKey::RightArrow;
        case GDK_KEY_Shift_L: return hbb::ControlKey::Shift;
        case GDK_KEY_Shift_R: return hbb::ControlKey::RShift;
        case GDK_KEY_Control_L: return hbb::ControlKey::Control;
        case GDK_KEY_Control_R: return hbb::ControlKey::RControl;
        case GDK_KEY_Alt_L: return hbb::ControlKey::Alt;
        case GDK_KEY_Alt_R: return hbb::ControlKey::RAlt;
        case GDK_KEY_Super_L: return hbb::ControlKey::Meta;
        case GDK_KEY_Super_R: return hbb::ControlKey::RWin;
        case GDK_KEY_Caps_Lock: return hbb::ControlKey::CapsLock;
        case GDK_KEY_Num_Lock: return hbb::ControlKey::NumLock;
        case GDK_KEY_Scroll_Lock: return hbb::ControlKey::Scroll;
        case GDK_KEY_Pause: return hbb::ControlKey::Pause;
        case GDK_KEY_Print: return hbb::ControlKey::Print;
        case GDK_KEY_space: return hbb::ControlKey::Space;
        case GDK_KEY_F1: return hbb::ControlKey::F1;
        case GDK_KEY_F2: return hbb::ControlKey::F2;
        case GDK_KEY_F3: return hbb::ControlKey::F3;
        case GDK_KEY_F4: return hbb::ControlKey::F4;
        case GDK_KEY_F5: return hbb::ControlKey::F5;
        case GDK_KEY_F6: return hbb::ControlKey::F6;
        case GDK_KEY_F7: return hbb::ControlKey::F7;
        case GDK_KEY_F8: return hbb::ControlKey::F8;
        case GDK_KEY_F9: return hbb::ControlKey::F9;
        case GDK_KEY_F10: return hbb::ControlKey::F10;
        case GDK_KEY_F11: return hbb::ControlKey::F11;
        case GDK_KEY_F12: return hbb::ControlKey::F12;
        default: return std::nullopt;
    }
}

int32_t gdk_button_to_mask(guint button) {
    switch (button) {
        case 1: return 1;   // Left
        case 3: return 2;   // Right
        case 2: return 4;   // Middle
        case 8: return 8;   // Back
        case 9: return 16;  // Forward
        default: return 1;
    }
}

}  // namespace

RemoteCanvasWidget::RemoteCanvasWidget(SessionController* controller) : controller_(controller) {
    drawing_area_ = gtk_drawing_area_new();
    gtk_widget_set_hexpand(drawing_area_, TRUE);
    gtk_widget_set_vexpand(drawing_area_, TRUE);
    gtk_widget_set_can_focus(drawing_area_, TRUE);
    gtk_widget_set_size_request(drawing_area_, 640, 360);
    gtk_widget_add_events(drawing_area_,
                          GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK |
                              GDK_BUTTON_RELEASE_MASK | GDK_SCROLL_MASK |
                              GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK);

    g_signal_connect(drawing_area_, "draw", G_CALLBACK(on_draw), this);
    g_signal_connect(drawing_area_, "motion-notify-event", G_CALLBACK(on_motion), this);
    g_signal_connect(drawing_area_, "button-press-event", G_CALLBACK(on_button), this);
    g_signal_connect(drawing_area_, "button-release-event", G_CALLBACK(on_button), this);
    g_signal_connect(drawing_area_, "scroll-event", G_CALLBACK(on_scroll), this);
    g_signal_connect(drawing_area_, "key-press-event", G_CALLBACK(on_key), this);
    g_signal_connect(drawing_area_, "key-release-event", G_CALLBACK(on_key), this);
}

RemoteCanvasWidget::~RemoteCanvasWidget() = default;

void RemoteCanvasWidget::queue_redraw() {
    if (drawing_area_ && GTK_IS_WIDGET(drawing_area_)) {
        gtk_widget_queue_draw(drawing_area_);
    }
}

void RemoteCanvasWidget::set_show_hud(bool show) {
    show_hud_ = show;
    queue_redraw();
}

void RemoteCanvasWidget::set_whiteboard_color(uint32_t argb) { wb_color_ = argb; }
void RemoteCanvasWidget::set_whiteboard_width(double width) { wb_width_ = width; }
void RemoteCanvasWidget::set_on_shortcut_action(
    std::function<void(const std::string& action_id)> cb) {
    on_shortcut_ = std::move(cb);
}

std::pair<int32_t, int32_t> RemoteCanvasWidget::map_widget_to_remote(double wx, double wy) const {
    if (!controller_ || !drawing_area_) {
        return {static_cast<int32_t>(wx), static_cast<int32_t>(wy)};
    }
    const auto frame = controller_->latest_frame();
    if (!frame.has_value() || frame->width == 0 || frame->height == 0) {
        return {static_cast<int32_t>(wx), static_cast<int32_t>(wy)};
    }
    const double aw = std::max(1, gtk_widget_get_allocated_width(drawing_area_));
    const double ah = std::max(1, gtk_widget_get_allocated_height(drawing_area_));
    const double fw = static_cast<double>(frame->width);
    const double fh = static_cast<double>(frame->height);

    const auto style = controller_->settings().view_style;
    double ox = 0.0;
    double oy = 0.0;
    double sx = 1.0;
    double sy = 1.0;

    if (style == ViewStyle::Adaptive) {
        const double scale = std::min(aw / fw, ah / fh);
        sx = sy = scale;
        ox = (aw - fw * scale) * 0.5;
        oy = (ah - fh * scale) * 0.5;
    } else if (style == ViewStyle::Stretch) {
        sx = aw / fw;
        sy = ah / fh;
    } else {
        ox = std::max(0.0, (aw - fw) * 0.5);
        oy = std::max(0.0, (ah - fh) * 0.5);
    }

    const int32_t rx = static_cast<int32_t>(std::clamp((wx - ox) / std::max(0.001, sx), 0.0, fw - 1.0));
    const int32_t ry = static_cast<int32_t>(std::clamp((wy - oy) / std::max(0.001, sy), 0.0, fh - 1.0));
    return {rx, ry};
}

void RemoteCanvasWidget::paint(cairo_t* cr, int width, int height) {
    if (!cr || width <= 0 || height <= 0) return;

    // Dark canvas background.
    cairo_set_source_rgb(cr, 0.08, 0.09, 0.12);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    if (!controller_) return;

    const auto frame = controller_->latest_frame();
    const auto settings = controller_->settings();

    if (frame.has_value() && frame->width > 0 && frame->height > 0 &&
        frame->bgra.size() >= static_cast<size_t>(frame->width) * frame->height * 4) {
        std::vector<uint8_t> buf = frame->bgra;
        cairo_surface_t* surf = cairo_image_surface_create_for_data(
            buf.data(), CAIRO_FORMAT_ARGB32, static_cast<int>(frame->width),
            static_cast<int>(frame->height), static_cast<int>(frame->width) * 4);

        const double aw = static_cast<double>(width);
        const double ah = static_cast<double>(height);
        const double fw = static_cast<double>(frame->width);
        const double fh = static_cast<double>(frame->height);

        double ox = 0.0;
        double oy = 0.0;
        double sx = 1.0;
        double sy = 1.0;
        if (settings.view_style == ViewStyle::Adaptive) {
            const double scale = std::min(aw / fw, ah / fh);
            sx = sy = scale;
            ox = (aw - fw * scale) * 0.5;
            oy = (ah - fh * scale) * 0.5;
        } else if (settings.view_style == ViewStyle::Stretch) {
            sx = aw / fw;
            sy = ah / fh;
        } else {
            ox = std::max(0.0, (aw - fw) * 0.5);
            oy = std::max(0.0, (ah - fh) * 0.5);
        }

        cairo_save(cr);
        cairo_translate(cr, ox, oy);
        cairo_scale(cr, sx, sy);
        cairo_set_source_surface(cr, surf, 0.0, 0.0);
        cairo_paint(cr);

        // Remote cursor crosshair/pointer indicator.
        if (settings.show_remote_cursor) {
            const auto [cx, cy] = controller_->remote_cursor_pos();
            if (cx >= 0 && cy >= 0 && cx < static_cast<int32_t>(frame->width) &&
                cy < static_cast<int32_t>(frame->height)) {
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.95);
                cairo_move_to(cr, cx, cy);
                cairo_line_to(cr, cx + 12, cy + 10);
                cairo_line_to(cr, cx + 5, cy + 11);
                cairo_line_to(cr, cx + 3, cy + 16);
                cairo_close_path(cr);
                cairo_fill_preserve(cr);
                cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
                cairo_set_line_width(cr, 1.2);
                cairo_stroke(cr);
            }
        }

        // Whiteboard strokes overlay.
        const auto strokes = controller_->whiteboard_strokes();
        if (!strokes.empty()) {
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            for (const auto& st : strokes) {
                if (st.points.empty()) continue;
                const auto [r, g, b, a] = whiteboard::argb_to_rgba(st.argb_color);
                cairo_set_source_rgba(cr, r / 255.0, g / 255.0, b / 255.0, a / 255.0);
                cairo_set_line_width(cr, st.width);
                cairo_move_to(cr, st.points[0].x, st.points[0].y);
                for (size_t i = 1; i < st.points.size(); ++i) {
                    cairo_line_to(cr, st.points[i].x, st.points[i].y);
                }
                cairo_stroke(cr);
            }
        }
        cairo_restore(cr);
        cairo_surface_destroy(surf);
    } else {
        // Waiting-for-frame placeholder with brand icon.
        draw_rustdesk_logo_cairo(cr, width * 0.5 - 32.0, height * 0.5 - 52.0, 64.0);
        cairo_set_source_rgba(cr, 0.85, 0.9, 0.98, 0.9);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 15.0);
        const std::string msg = controller_->is_connected() ? tr("Waiting for image...")
                                                            : tr("Connecting...");
        cairo_text_extents_t ext{};
        cairo_text_extents(cr, msg.c_str(), &ext);
        cairo_move_to(cr, (width - ext.width) * 0.5, height * 0.5 + 36.0);
        cairo_show_text(cr, msg.c_str());
    }

    // Optional Quality Monitor HUD overlay.
    if (show_hud_ || settings.show_quality_hud) {
        const auto q = controller_->quality_stats();
        std::ostringstream oss;
        oss << "Codec: " << (frame ? scrap::codec_format_name(frame->codec) : "-")
            << " | Frames: " << q.frames_decoded
            << " | RTT: " << q.last_rtt_ms << " ms"
            << " | Audio: " << q.audio_frames_decoded;
        const std::string hud = oss.str();

        cairo_set_source_rgba(cr, 0.05, 0.07, 0.10, 0.78);
        cairo_rectangle(cr, 10, 10, 410, 28);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, 0.45, 0.85, 1.0);
        cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 12.0);
        cairo_move_to(cr, 18, 28);
        cairo_show_text(cr, hud.c_str());
    }
}

gboolean RemoteCanvasWidget::on_draw(GtkWidget* w, cairo_t* cr, gpointer user_data) {
    auto* self = static_cast<RemoteCanvasWidget*>(user_data);
    self->paint(cr, gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
    return FALSE;
}

gboolean RemoteCanvasWidget::on_motion(GtkWidget* /*w*/, GdkEventMotion* ev, gpointer user_data) {
    auto* self = static_cast<RemoteCanvasWidget*>(user_data);
    if (!self->controller_) return FALSE;
    const auto [rx, ry] = self->map_widget_to_remote(ev->x, ev->y);
    (void)self->controller_->on_pointer_move(rx, ry);
    if (self->controller_->settings().whiteboard_enabled) self->queue_redraw();
    return TRUE;
}

gboolean RemoteCanvasWidget::on_button(GtkWidget* w, GdkEventButton* ev, gpointer user_data) {
    auto* self = static_cast<RemoteCanvasWidget*>(user_data);
    gtk_widget_grab_focus(w);
    if (!self->controller_) return FALSE;
    const auto [rx, ry] = self->map_widget_to_remote(ev->x, ev->y);
    const bool down = (ev->type == GDK_BUTTON_PRESS || ev->type == GDK_2BUTTON_PRESS);
    if (self->controller_->settings().whiteboard_enabled && ev->button == 1) {
        if (down) self->controller_->whiteboard_begin_stroke(rx, ry, self->wb_color_, self->wb_width_);
        else self->controller_->whiteboard_end_stroke();
        self->queue_redraw();
        return TRUE;
    }
    (void)self->controller_->on_pointer_button(gdk_button_to_mask(ev->button), down, rx, ry);
    return TRUE;
}

gboolean RemoteCanvasWidget::on_scroll(GtkWidget* /*w*/, GdkEventScroll* ev, gpointer user_data) {
    auto* self = static_cast<RemoteCanvasWidget*>(user_data);
    if (!self->controller_) return FALSE;
    int32_t dx = 0;
    int32_t dy = 0;
    if (ev->direction == GDK_SCROLL_UP) dy = 1;
    else if (ev->direction == GDK_SCROLL_DOWN) dy = -1;
    else if (ev->direction == GDK_SCROLL_LEFT) dx = -1;
    else if (ev->direction == GDK_SCROLL_RIGHT) dx = 1;
    (void)self->controller_->on_pointer_scroll(dx, dy);
    return TRUE;
}

gboolean RemoteCanvasWidget::on_key(GtkWidget* /*w*/, GdkEventKey* ev, gpointer user_data) {
    auto* self = static_cast<RemoteCanvasWidget*>(user_data);
    if (!self->controller_) return FALSE;
    const bool down = (ev->type == GDK_KEY_PRESS);

    // Check customizable local keyboard shortcuts on key-press before forwarding.
    if (down && self->on_shortcut_) {
        const auto bindings = keyboard::shortcuts::load_from_config();
        if (bindings.enabled && !bindings.pass_through) {
            if (const auto kname = keyboard::shortcuts::keysym_to_key_name(ev->keyval)) {
                const bool alt = (ev->state & GDK_MOD1_MASK) != 0;
                const bool ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
                const bool shift = (ev->state & GDK_SHIFT_MASK) != 0;
                const bool cmd = (ev->state & GDK_SUPER_MASK) != 0;
                const auto mods = keyboard::shortcuts::normalize_modifiers(alt, ctrl, shift, cmd);
                if (const auto action =
                        keyboard::shortcuts::match_normalized(*kname, mods, bindings)) {
                    self->on_shortcut_(*action);
                    return TRUE;
                }
            }
        }
    }

    if (auto ck = gdk_keyval_to_control(ev->keyval)) {
        (void)self->controller_->on_key_control(*ck, down, false);
        return TRUE;
    }
    const guint32 uni = gdk_keyval_to_unicode(ev->keyval);
    if (uni > 0) {
        (void)self->controller_->on_key_char(uni, down, false);
        return TRUE;
    }
    return FALSE;
}

}  // namespace rustdesk::ui::gtk
