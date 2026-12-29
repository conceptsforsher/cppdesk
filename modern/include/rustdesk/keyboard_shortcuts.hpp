// SPDX-License-Identifier: AGPL-3.0-only
// keyboard_shortcuts.hpp — C++20 translation of modern src/keyboard/shortcuts.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Complete customizable local keyboard-shortcut engine for remote desktop
// sessions: all 54 upstream action IDs, modifier normalization (macOS Primary
// vs Linux/Windows Primary), defense-in-depth empty-modifier rejection,
// conflict detection, and JSON persistence via LocalConfig.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::keyboard::shortcuts {

namespace action_id {
inline constexpr const char* SEND_CTRL_ALT_DEL = "send_ctrl_alt_del";
inline constexpr const char* TOGGLE_FULLSCREEN = "toggle_fullscreen";
inline constexpr const char* SWITCH_DISPLAY_NEXT = "switch_display_next";
inline constexpr const char* SWITCH_DISPLAY_PREV = "switch_display_prev";
inline constexpr const char* SWITCH_DISPLAY_ALL = "switch_display_all";
inline constexpr const char* SCREENSHOT = "screenshot";
inline constexpr const char* INSERT_LOCK = "insert_lock";
inline constexpr const char* REFRESH = "refresh";
inline constexpr const char* TOGGLE_BLOCK_INPUT = "toggle_block_input";
inline constexpr const char* TOGGLE_RECORDING = "toggle_recording";
inline constexpr const char* SWITCH_SIDES = "switch_sides";
inline constexpr const char* CLOSE_TAB = "close_tab";
inline constexpr const char* TOGGLE_TOOLBAR = "toggle_toolbar";
inline constexpr const char* RESTART_REMOTE = "restart_remote";
inline constexpr const char* RESET_CANVAS = "reset_canvas";
inline constexpr const char* TOGGLE_MUTE = "toggle_mute";
inline constexpr const char* PIN_TOOLBAR = "pin_toolbar";
inline constexpr const char* VIEW_MODE_ORIGINAL = "view_mode_original";
inline constexpr const char* VIEW_MODE_ADAPTIVE = "view_mode_adaptive";
inline constexpr const char* TOGGLE_CHAT = "toggle_chat";
inline constexpr const char* TOGGLE_QUALITY_MONITOR = "toggle_quality_monitor";
inline constexpr const char* TOGGLE_SHOW_REMOTE_CURSOR = "toggle_show_remote_cursor";
inline constexpr const char* TOGGLE_SHOW_MY_CURSOR = "toggle_show_my_cursor";
inline constexpr const char* TOGGLE_DISABLE_CLIPBOARD = "toggle_disable_clipboard";
inline constexpr const char* PRIVACY_MODE_1 = "privacy_mode_1";
inline constexpr const char* PRIVACY_MODE_2 = "privacy_mode_2";
inline constexpr const char* KEYBOARD_MODE_MAP = "keyboard_mode_map";
inline constexpr const char* KEYBOARD_MODE_TRANSLATE = "keyboard_mode_translate";
inline constexpr const char* KEYBOARD_MODE_LEGACY = "keyboard_mode_legacy";
inline constexpr const char* CODEC_AUTO = "codec_auto";
inline constexpr const char* CODEC_VP8 = "codec_vp8";
inline constexpr const char* CODEC_VP9 = "codec_vp9";
inline constexpr const char* CODEC_AV1 = "codec_av1";
inline constexpr const char* CODEC_H264 = "codec_h264";
inline constexpr const char* CODEC_H265 = "codec_h265";
inline constexpr const char* PLUG_OUT_ALL_VIRTUAL_DISPLAYS = "plug_out_all_virtual_displays";
inline constexpr const char* TOGGLE_RELATIVE_MOUSE_MODE = "toggle_relative_mouse_mode";
inline constexpr const char* TOGGLE_FOLLOW_REMOTE_CURSOR = "toggle_follow_remote_cursor";
inline constexpr const char* TOGGLE_FOLLOW_REMOTE_WINDOW = "toggle_follow_remote_window";
inline constexpr const char* TOGGLE_ZOOM_CURSOR = "toggle_zoom_cursor";
inline constexpr const char* TOGGLE_REVERSE_MOUSE_WHEEL = "toggle_reverse_mouse_wheel";
inline constexpr const char* TOGGLE_SWAP_LEFT_RIGHT_MOUSE = "toggle_swap_left_right_mouse";
inline constexpr const char* TOGGLE_LOCK_AFTER_SESSION_END = "toggle_lock_after_session_end";
inline constexpr const char* TOGGLE_TRUE_COLOR = "toggle_true_color";
inline constexpr const char* TOGGLE_SWAP_CTRL_CMD = "toggle_swap_ctrl_cmd";
inline constexpr const char* TOGGLE_ENABLE_FILE_COPY_PASTE = "toggle_enable_file_copy_paste";
inline constexpr const char* VIEW_MODE_CUSTOM = "view_mode_custom";
inline constexpr const char* IMAGE_QUALITY_BEST = "image_quality_best";
inline constexpr const char* IMAGE_QUALITY_BALANCED = "image_quality_balanced";
inline constexpr const char* IMAGE_QUALITY_LOW = "image_quality_low";
inline constexpr const char* SEND_CLIPBOARD_KEYSTROKES = "send_clipboard_keystrokes";
inline constexpr const char* SWITCH_TAB_NEXT = "switch_tab_next";
inline constexpr const char* SWITCH_TAB_PREV = "switch_tab_prev";
inline constexpr const char* TOGGLE_VOICE_CALL = "toggle_voice_call";
inline constexpr const char* TOGGLE_VIEW_ONLY = "toggle_view_only";
}  // namespace action_id

enum class Modifier {
    Primary,
    Ctrl,
    Alt,
    Shift,
};

struct Binding {
    std::string action;
    std::vector<Modifier> mods;
    std::string key;
    bool operator==(const Binding&) const = default;
};

struct Bindings {
    bool enabled = false;
    bool pass_through = false;
    std::vector<Binding> bindings;
    bool operator==(const Bindings&) const = default;
};

// Returns all 54 canonical action IDs registered by RustDesk v1.5.5.
const std::vector<std::string>& all_action_ids();
bool is_valid_action_id(const std::string& id);

// Returns upstream default shortcut bindings (Primary+Alt+Shift + key).
std::vector<Binding> default_bindings();

// Normalizes modifier booleans using Apple (Command=Primary) or Linux/Windows (Ctrl=Primary) rules.
std::vector<Modifier> normalize_modifiers(bool alt, bool ctrl, bool shift, bool command,
                                          bool is_apple_platform = false);

// Order-independent modifier set comparison.
bool mods_equal(const std::vector<Modifier>& a, const std::vector<Modifier>& b);

// Matches (key, mods) against `b`. Never fires when disabled, pass_through, or empty mods.
std::optional<std::string> match_normalized(const std::string& key,
                                            const std::vector<Modifier>& mods,
                                            const Bindings& b);

// Detects whether `(mods, key)` conflicts with an existing binding for another action.
std::optional<std::string> find_conflict(const Bindings& b, const std::string& for_action,
                                         const std::vector<Modifier>& mods,
                                         const std::string& key);

// Maps X11/GDK keysym (e.g. 'p', 0xFF0D, 0xFFFF, 0xFF53) to normalized shortcut key name.
std::optional<std::string> keysym_to_key_name(uint32_t keysym);

// JSON serialization / deserialization and LocalConfig ("keyboard-shortcuts") persistence.
std::string to_json(const Bindings& b);
std::optional<Bindings> from_json(const std::string& raw_json);
Bindings load_from_config();
void save_to_config(const Bindings& b);

}  // namespace rustdesk::keyboard::shortcuts
