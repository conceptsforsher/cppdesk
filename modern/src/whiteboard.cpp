// SPDX-License-Identifier: AGPL-3.0-only
// whiteboard.cpp — translation of modern src/whiteboard/ (commit 8cf2266).
#include <rustdesk/whiteboard.hpp>

#include <base/platform.hpp>
#include <hbb_common/json.hpp>

#include <cairo/cairo.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace rustdesk::whiteboard {

std::tuple<uint8_t, uint8_t, uint8_t, uint8_t> argb_to_rgba(uint32_t argb) {
    return {
        static_cast<uint8_t>((argb >> 16) & 0xFF),
        static_cast<uint8_t>((argb >> 8) & 0xFF),
        static_cast<uint8_t>(argb & 0xFF),
        static_cast<uint8_t>((argb >> 24) & 0xFF),
    };
}

std::string CustomEvent::to_json() const {
    if (kind == CustomEventKind::Clear) {
        return hbb_common::json::dump(hbb_common::json::Object{{"t", "Clear"}});
    }
    if (kind == CustomEventKind::Exit) {
        return hbb_common::json::dump(hbb_common::json::Object{{"t", "Exit"}});
    }
    hbb_common::json::Object c{
        {"x", static_cast<double>(cursor.x)},
        {"y", static_cast<double>(cursor.y)},
        {"argb", static_cast<uint64_t>(cursor.argb)},
        {"btns", static_cast<int64_t>(cursor.btns)},
        {"text", cursor.text},
    };
    return hbb_common::json::dump(hbb_common::json::Object{
        {"t", "Cursor"},
        {"c", std::move(c)},
    });
}

CustomEvent CustomEvent::from_json(const std::string& json) {
    const auto val = hbb_common::json::parse(json);
    const auto* obj = val.as_object();
    if (!obj) throw std::runtime_error("Invalid whiteboard event JSON");
    std::string tag;
    const hbb_common::json::Object* content = nullptr;
    for (const auto& m : *obj) {
        if (m.key == "t" && m.value.as_string()) tag = *m.value.as_string();
        else if (m.key == "c") content = m.value.as_object();
    }
    if (tag == "Clear") return make_clear();
    if (tag == "Exit") return make_exit();
    if (tag == "Cursor" && content) {
        Cursor c;
        for (const auto& m : *content) {
            if (m.key == "x") {
                if (auto i = m.value.as_i64()) c.x = static_cast<float>(*i);
                else if (const auto* d = std::get_if<double>(&m.value.data)) c.x = static_cast<float>(*d);
            } else if (m.key == "y") {
                if (auto i = m.value.as_i64()) c.y = static_cast<float>(*i);
                else if (const auto* d = std::get_if<double>(&m.value.data)) c.y = static_cast<float>(*d);
            } else if (m.key == "argb" && m.value.as_u64()) {
                c.argb = static_cast<uint32_t>(*m.value.as_u64());
            } else if (m.key == "btns" && m.value.as_i64()) {
                c.btns = static_cast<int32_t>(*m.value.as_i64());
            } else if (m.key == "text" && m.value.as_string()) {
                c.text = *m.value.as_string();
            }
        }
        return make_cursor(std::move(c));
    }
    throw std::runtime_error("Unknown whiteboard event tag: " + tag);
}

void Ripple::retain_active(std::vector<Ripple>& ripples) {
    const auto now = std::chrono::steady_clock::now();
    ripples.erase(std::remove_if(ripples.begin(), ripples.end(),
                                 [&](const Ripple& r) { return (now - r.start_time) >= kRippleDuration; }),
                  ripples.end());
}

std::pair<float, float> Ripple::get_radius_alpha() const {
    const auto elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - start_time).count();
    const float dur = std::chrono::duration<float>(kRippleDuration).count();
    const float progress = std::clamp(elapsed / dur, 0.0f, 1.0f);
    return {45.0f * progress, 1.0f - progress};
}

std::string get_key_cursor(int32_t conn_id) {
    return std::to_string(conn_id) + "-cursor";
}

struct WhiteboardClient::Impl {
    struct ConnState {
        float last_x = 0.0f;
        float last_y = 0.0f;
        std::optional<CustomEvent> pending_evt;
        std::chrono::steady_clock::time_point last_tm = std::chrono::steady_clock::now();
        size_t move_count = 0;
    };

    mutable std::mutex mu;
    Sink sink;
    std::unordered_map<std::string, ConnState> conns;

    void emit_locked(ConnState& conn, const std::string& key, const CustomEvent& evt) {
        if (evt.kind == CustomEventKind::Cursor && evt.cursor.btns == 0) {
            conn.last_x = evt.cursor.x;
            conn.last_y = evt.cursor.y;
        }
        if (sink) sink(key, evt);
    }
};

WhiteboardClient::WhiteboardClient(Sink sink) : impl_(std::make_shared<Impl>()) {
    impl_->sink = std::move(sink);
}

void WhiteboardClient::register_key(const std::string& key) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->conns.find(key) == impl_->conns.end()) {
        impl_->conns.emplace(key, Impl::ConnState{});
    }
}

void WhiteboardClient::unregister_key(const std::string& key) {
    bool empty = false;
    Sink s;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->conns.erase(key);
        empty = impl_->conns.empty();
        s = impl_->sink;
    }
    if (s) {
        s(key, CustomEvent::make_clear());
        if (empty) s("", CustomEvent::make_exit());
    }
}

void WhiteboardClient::update(const std::string& key, const CustomEvent& evt) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->conns.find(key);
    if (it == impl_->conns.end()) return;
    auto& conn = it->second;
    if (evt.kind == CustomEventKind::Cursor) {
        conn.move_count++;
        conn.last_tm = std::chrono::steady_clock::now();
        if (evt.cursor.btns == 0) {
            // Coalesce cursor motion: forward 1 out of every 4 move events (upstream parity).
            if (conn.move_count > 3) {
                conn.move_count = 0;
                conn.pending_evt.reset();
                impl_->emit_locked(conn, key, evt);
            } else {
                conn.pending_evt = evt;
            }
        } else {
            if (conn.pending_evt.has_value()) {
                auto pending = *conn.pending_evt;
                conn.pending_evt.reset();
                conn.move_count = 0;
                impl_->emit_locked(conn, key, pending);
            }
            Cursor click = evt.cursor;
            click.x = conn.last_x;
            click.y = conn.last_y;
            impl_->emit_locked(conn, key, CustomEvent::make_cursor(std::move(click)));
        }
    } else {
        impl_->emit_locked(conn, key, evt);
    }
}

void WhiteboardClient::flush_stale(std::chrono::milliseconds max_age) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    const auto now = std::chrono::steady_clock::now();
    for (auto& [key, conn] : impl_->conns) {
        if (conn.pending_evt.has_value() && (now - conn.last_tm) > max_age) {
            auto pending = *conn.pending_evt;
            conn.pending_evt.reset();
            conn.move_count = 0;
            impl_->emit_locked(conn, key, pending);
        }
    }
}

size_t WhiteboardClient::active_connections() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->conns.size();
}

WhiteboardFrame render_whiteboard_frame(int width,
                                        int height,
                                        const std::vector<Cursor>& cursors,
                                        const std::vector<Ripple>& ripples) {
    WhiteboardFrame frame;
    if (width <= 0 || height <= 0) return frame;
    frame.width = width;
    frame.height = height;
    frame.argb32.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);

    cairo_surface_t* surf = cairo_image_surface_create_for_data(
        frame.argb32.data(), CAIRO_FORMAT_ARGB32, width, height, width * 4);
    cairo_t* cr = cairo_create(surf);

    // Draw click ripples
    for (const auto& ripple : ripples) {
        const auto [radius, alpha] = ripple.get_radius_alpha();
        if (radius <= 0.1f || alpha <= 0.01f) continue;
        cairo_set_source_rgba(cr, 0.2, 0.6, 1.0, static_cast<double>(alpha));
        cairo_set_line_width(cr, 3.0);
        cairo_arc(cr, ripple.x, ripple.y, radius, 0.0, 2.0 * 3.14159265358979323846);
        cairo_stroke(cr);
    }

    // Draw peer cursors + labels
    for (const auto& cursor : cursors) {
        const auto [r, g, b, a] = argb_to_rgba(cursor.argb);
        const double dr = r / 255.0, dg = g / 255.0, db = b / 255.0, da = a / 255.0;
        cairo_save(cr);
        cairo_translate(cr, cursor.x, cursor.y);
        cairo_move_to(cr, 0, 0);
        cairo_line_to(cr, 0, 18);
        cairo_line_to(cr, 5, 14);
        cairo_line_to(cr, 9, 21);
        cairo_line_to(cr, 12, 19);
        cairo_line_to(cr, 8, 12);
        cairo_line_to(cr, 14, 12);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, dr, dg, db, da);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, da);
        cairo_set_line_width(cr, 1.2);
        cairo_stroke(cr);

        if (!cursor.text.empty()) {
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 12.0);
            cairo_text_extents_t ext{};
            cairo_text_extents(cr, cursor.text.c_str(), &ext);
            const double pad = 4.0;
            cairo_set_source_rgba(cr, dr, dg, db, da * 0.9);
            cairo_rectangle(cr, 16.0, 12.0, ext.width + pad * 2, ext.height + pad * 2);
            cairo_fill(cr);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, da);
            cairo_move_to(cr, 16.0 + pad, 12.0 + pad + ext.height);
            cairo_show_text(cr, cursor.text.c_str());
        }
        cairo_restore(cr);
    }

    cairo_surface_flush(surf);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return frame;
}

bool is_supported() {
#if defined(__linux__)
    return base::platform::is_x11_or_headless() || !base::platform::get_env_var("DISPLAY").empty();
#else
    return true;
#endif
}

}  // namespace rustdesk::whiteboard
