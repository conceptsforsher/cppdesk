// SPDX-License-Identifier: AGPL-3.0-only
// theme.cpp — GTK3 CSS theming (Light/Dark), 54-locale UI helper, and Cairo
// vector icon rendering for CppDesk Modern Desktop UI.
#include <rustdesk/ui/gtk_app.hpp>

#include <cmath>

namespace rustdesk::ui::gtk {

namespace {

ThemeMode g_theme = ThemeMode::Dark;
GtkCssProvider* g_css_provider = nullptr;

constexpr const char* kDarkCss = R"CSS(
window, dialog {
    background-color: #1a1d24;
    color: #e6ebf5;
    font-family: "Inter", "Ubuntu", "Cantarell", sans-serif;
}
.sidebar-card {
    background-color: #232834;
    border-radius: 12px;
    padding: 16px;
    border: 1px solid #2f3646;
}
.peer-card {
    background-color: #242936;
    border-radius: 10px;
    padding: 12px;
    border: 1px solid #323a4c;
}
.peer-card:hover {
    border-color: #2c8cff;
    background-color: #2a3142;
}
.id-display {
    font-size: 24px;
    font-weight: 700;
    color: #5ca8ff;
    letter-spacing: 1px;
}
.pw-display {
    font-size: 16px;
    font-weight: 600;
    color: #dbe4f3;
}
.section-title {
    font-size: 15px;
    font-weight: 700;
    color: #ffffff;
}
.muted-label {
    color: #8f9bb3;
    font-size: 12px;
}
.primary-btn {
    background-image: none;
    background-color: #2c8cff;
    color: #ffffff;
    border-radius: 8px;
    font-weight: 600;
    padding: 8px 16px;
    border: none;
}
.primary-btn:hover {
    background-color: #1f7ae8;
}
.danger-btn {
    background-image: none;
    background-color: #e04856;
    color: #ffffff;
    border-radius: 8px;
    font-weight: 600;
    padding: 6px 12px;
    border: none;
}
.session-toolbar {
    background-color: #14171e;
    border-bottom: 1px solid #2b3140;
    padding: 6px 10px;
}
.terminal-view text {
    background-color: #0e1116;
    color: #d7e3f4;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 13px;
}
.status-online { color: #3cd070; font-weight: 600; }
.status-offline { color: #f06470; font-weight: 600; }
entry, combobox, spinbutton {
    background-color: #141820;
    color: #e6ebf5;
    border: 1px solid #363f54;
    border-radius: 6px;
}
)CSS";

constexpr const char* kLightCss = R"CSS(
window, dialog {
    background-color: #f4f6fa;
    color: #1e2430;
    font-family: "Inter", "Ubuntu", "Cantarell", sans-serif;
}
.sidebar-card {
    background-color: #ffffff;
    border-radius: 12px;
    padding: 16px;
    border: 1px solid #dce2ee;
}
.peer-card {
    background-color: #ffffff;
    border-radius: 10px;
    padding: 12px;
    border: 1px solid #dce2ee;
}
.peer-card:hover {
    border-color: #1c7ef0;
    background-color: #f0f6ff;
}
.id-display {
    font-size: 24px;
    font-weight: 700;
    color: #1565d8;
    letter-spacing: 1px;
}
.pw-display {
    font-size: 16px;
    font-weight: 600;
    color: #2b3445;
}
.section-title {
    font-size: 15px;
    font-weight: 700;
    color: #141821;
}
.muted-label {
    color: #637085;
    font-size: 12px;
}
.primary-btn {
    background-image: none;
    background-color: #1c7ef0;
    color: #ffffff;
    border-radius: 8px;
    font-weight: 600;
    padding: 8px 16px;
    border: none;
}
.danger-btn {
    background-image: none;
    background-color: #d93848;
    color: #ffffff;
    border-radius: 8px;
    font-weight: 600;
    padding: 6px 12px;
    border: none;
}
.session-toolbar {
    background-color: #e9edf5;
    border-bottom: 1px solid #cfd7e6;
    padding: 6px 10px;
}
.terminal-view text {
    background-color: #141820;
    color: #e6f0ff;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 13px;
}
.status-online { color: #199e4b; font-weight: 600; }
.status-offline { color: #cc3344; font-weight: 600; }
)CSS";

}  // namespace

void apply_theme(ThemeMode mode) {
    g_theme = mode;
    GdkScreen* screen = gdk_screen_get_default();
    if (!screen) return;

    if (g_css_provider) {
        gtk_style_context_remove_provider_for_screen(screen, GTK_STYLE_PROVIDER(g_css_provider));
        g_object_unref(g_css_provider);
        g_css_provider = nullptr;
    }

    g_css_provider = gtk_css_provider_new();
    const char* css = (mode == ThemeMode::Dark) ? kDarkCss : kLightCss;
    gtk_css_provider_load_from_data(g_css_provider, css, -1, nullptr);
    gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(g_css_provider),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

ThemeMode current_theme() { return g_theme; }

std::string tr(const std::string& key) {
    return UiInterface::translate(key);
}

void draw_rustdesk_logo_cairo(cairo_t* cr, double x, double y, double size) {
    if (!cr || size <= 0.0) return;
    cairo_save(cr);
    const double cx = x + size * 0.5;
    const double cy = y + size * 0.5;
    const double r = size * 0.42;

    // Outer circle badge
    cairo_set_source_rgb(cr, 0.17, 0.55, 1.0);
    cairo_arc(cr, cx, cy, size * 0.48, 0.0, 2.0 * M_PI);
    cairo_fill(cr);

    // Stylized interlocking remote-control arcs
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_set_line_width(cr, size * 0.11);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_arc(cr, cx, cy, r * 0.72, -M_PI * 0.85, M_PI * 0.15);
    cairo_stroke(cr);
    cairo_arc(cr, cx, cy, r * 0.72, M_PI * 0.35, M_PI * 1.35);
    cairo_stroke(cr);

    cairo_restore(cr);
}

}  // namespace rustdesk::ui::gtk
