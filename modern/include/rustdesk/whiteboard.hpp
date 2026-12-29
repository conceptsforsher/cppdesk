// SPDX-License-Identifier: AGPL-3.0-only
// whiteboard.hpp — translation of modern src/whiteboard/ (mod, client, server, linux, win_linux; commit 8cf2266).
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace rustdesk::whiteboard {

inline constexpr std::chrono::milliseconds kRippleDuration{500};

struct Cursor {
    float x = 0.0f;
    float y = 0.0f;
    uint32_t argb = 0xFFFF0000;
    int32_t btns = 0;
    std::string text;

    bool operator==(const Cursor&) const = default;
};

enum class CustomEventKind {
    Cursor,
    Clear,
    Exit,
};

struct CustomEvent {
    CustomEventKind kind = CustomEventKind::Clear;
    Cursor cursor;

    static CustomEvent make_cursor(Cursor c) { return {CustomEventKind::Cursor, std::move(c)}; }
    static CustomEvent make_clear() { return {CustomEventKind::Clear, {}}; }
    static CustomEvent make_exit() { return {CustomEventKind::Exit, {}}; }

    std::string to_json() const;
    static CustomEvent from_json(const std::string& json);
};

// Unpacks 0xAARRGGBB -> (r, g, b, a).
std::tuple<uint8_t, uint8_t, uint8_t, uint8_t> argb_to_rgba(uint32_t argb);

// Click ripple animation (radius 0..45, alpha 1..0 over 500ms).
struct Ripple {
    float x = 0.0f;
    float y = 0.0f;
    std::chrono::steady_clock::time_point start_time = std::chrono::steady_clock::now();

    static void retain_active(std::vector<Ripple>& ripples);
    std::pair<float, float> get_radius_alpha() const;
};

// Key formatting helper (`<conn_id>-cursor`).
std::string get_key_cursor(int32_t conn_id);

// Client-side coalescing dispatcher (sends 1 in 4 moves, flushes before clicks).
class WhiteboardClient {
public:
    using Sink = std::function<void(const std::string&, const CustomEvent&)>;

    explicit WhiteboardClient(Sink sink = nullptr);

    void register_key(const std::string& key);
    void unregister_key(const std::string& key);
    void update(const std::string& key, const CustomEvent& evt);
    void flush_stale(std::chrono::milliseconds max_age = std::chrono::milliseconds{300});
    size_t active_connections() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

// Offscreen / overlay ARGB32 Cairo renderer for cursors, labels, and click ripples.
struct WhiteboardFrame {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> argb32;  // width * height * 4 bytes
};

WhiteboardFrame render_whiteboard_frame(int width,
                                        int height,
                                        const std::vector<Cursor>& cursors,
                                        const std::vector<Ripple>& ripples);

bool is_supported();

}  // namespace rustdesk::whiteboard
