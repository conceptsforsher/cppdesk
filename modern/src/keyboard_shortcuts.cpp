// SPDX-License-Identifier: AGPL-3.0-only
// keyboard_shortcuts.cpp — C++20 implementation of modern src/keyboard/shortcuts.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/keyboard_shortcuts.hpp>

#include <hbb_common/config_ext.hpp>
#include <hbb_common/json.hpp>

#include <algorithm>
#include <cctype>
#include <set>

namespace rustdesk::keyboard::shortcuts {

namespace {

constexpr const char* kLocalConfigKey = "keyboard-shortcuts";

std::string modifier_to_str(Modifier m) {
    switch (m) {
        case Modifier::Primary: return "primary";
        case Modifier::Ctrl: return "ctrl";
        case Modifier::Alt: return "alt";
        case Modifier::Shift: return "shift";
    }
    return "primary";
}

std::optional<Modifier> str_to_modifier(const std::string& s) {
    if (s == "primary") return Modifier::Primary;
    if (s == "ctrl") return Modifier::Ctrl;
    if (s == "alt") return Modifier::Alt;
    if (s == "shift") return Modifier::Shift;
    return std::nullopt;
}

std::string normalize_key_str(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

const hbb_common::json::Value* find_member(const hbb_common::json::Object& obj,
                                           const std::string& key) {
    for (const auto& m : obj) {
        if (m.key == key) return &m.value;
    }
    return nullptr;
}

}  // namespace

const std::vector<std::string>& all_action_ids() {
    static const std::vector<std::string> ids = {
        action_id::SEND_CTRL_ALT_DEL,
        action_id::TOGGLE_FULLSCREEN,
        action_id::SWITCH_DISPLAY_NEXT,
        action_id::SWITCH_DISPLAY_PREV,
        action_id::SWITCH_DISPLAY_ALL,
        action_id::SCREENSHOT,
        action_id::INSERT_LOCK,
        action_id::REFRESH,
        action_id::TOGGLE_BLOCK_INPUT,
        action_id::TOGGLE_RECORDING,
        action_id::SWITCH_SIDES,
        action_id::CLOSE_TAB,
        action_id::TOGGLE_TOOLBAR,
        action_id::RESTART_REMOTE,
        action_id::RESET_CANVAS,
        action_id::TOGGLE_MUTE,
        action_id::PIN_TOOLBAR,
        action_id::VIEW_MODE_ORIGINAL,
        action_id::VIEW_MODE_ADAPTIVE,
        action_id::TOGGLE_CHAT,
        action_id::TOGGLE_QUALITY_MONITOR,
        action_id::TOGGLE_SHOW_REMOTE_CURSOR,
        action_id::TOGGLE_SHOW_MY_CURSOR,
        action_id::TOGGLE_DISABLE_CLIPBOARD,
        action_id::PRIVACY_MODE_1,
        action_id::PRIVACY_MODE_2,
        action_id::KEYBOARD_MODE_MAP,
        action_id::KEYBOARD_MODE_TRANSLATE,
        action_id::KEYBOARD_MODE_LEGACY,
        action_id::CODEC_AUTO,
        action_id::CODEC_VP8,
        action_id::CODEC_VP9,
        action_id::CODEC_AV1,
        action_id::CODEC_H264,
        action_id::CODEC_H265,
        action_id::PLUG_OUT_ALL_VIRTUAL_DISPLAYS,
        action_id::TOGGLE_RELATIVE_MOUSE_MODE,
        action_id::TOGGLE_FOLLOW_REMOTE_CURSOR,
        action_id::TOGGLE_FOLLOW_REMOTE_WINDOW,
        action_id::TOGGLE_ZOOM_CURSOR,
        action_id::TOGGLE_REVERSE_MOUSE_WHEEL,
        action_id::TOGGLE_SWAP_LEFT_RIGHT_MOUSE,
        action_id::TOGGLE_LOCK_AFTER_SESSION_END,
        action_id::TOGGLE_TRUE_COLOR,
        action_id::TOGGLE_SWAP_CTRL_CMD,
        action_id::TOGGLE_ENABLE_FILE_COPY_PASTE,
        action_id::VIEW_MODE_CUSTOM,
        action_id::IMAGE_QUALITY_BEST,
        action_id::IMAGE_QUALITY_BALANCED,
        action_id::IMAGE_QUALITY_LOW,
        action_id::SEND_CLIPBOARD_KEYSTROKES,
        action_id::SWITCH_TAB_NEXT,
        action_id::SWITCH_TAB_PREV,
        action_id::TOGGLE_VOICE_CALL,
        action_id::TOGGLE_VIEW_ONLY,
    };
    return ids;
}

bool is_valid_action_id(const std::string& id) {
    const auto& ids = all_action_ids();
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

std::vector<Binding> default_bindings() {
    const std::vector<Modifier> prefix = {Modifier::Primary, Modifier::Alt, Modifier::Shift};
    return {
        {action_id::SEND_CTRL_ALT_DEL, prefix, "delete"},
        {action_id::TOGGLE_FULLSCREEN, prefix, "enter"},
        {action_id::SWITCH_DISPLAY_NEXT, prefix, "arrow_right"},
        {action_id::SWITCH_DISPLAY_PREV, prefix, "arrow_left"},
        {action_id::SCREENSHOT, prefix, "p"},
        {action_id::TOGGLE_SHOW_REMOTE_CURSOR, prefix, "m"},
        {action_id::TOGGLE_MUTE, prefix, "s"},
        {action_id::TOGGLE_BLOCK_INPUT, prefix, "i"},
        {action_id::TOGGLE_CHAT, prefix, "c"},
    };
}

std::vector<Modifier> normalize_modifiers(bool alt, bool ctrl, bool shift, bool command,
                                          bool is_apple_platform) {
    std::vector<Modifier> out;
    if (is_apple_platform) {
        if (command) out.push_back(Modifier::Primary);
        if (ctrl) out.push_back(Modifier::Ctrl);
    } else {
        if (ctrl) out.push_back(Modifier::Primary);
    }
    if (alt) out.push_back(Modifier::Alt);
    if (shift) out.push_back(Modifier::Shift);
    return out;
}

bool mods_equal(const std::vector<Modifier>& a, const std::vector<Modifier>& b) {
    std::set<int> sa;
    std::set<int> sb;
    for (auto m : a) sa.insert(static_cast<int>(m));
    for (auto m : b) sb.insert(static_cast<int>(m));
    return sa == sb;
}

std::optional<std::string> match_normalized(const std::string& key,
                                            const std::vector<Modifier>& mods,
                                            const Bindings& b) {
    if (!b.enabled || b.pass_through || mods.empty()) return std::nullopt;
    const std::string nk = normalize_key_str(key);
    for (const auto& binding : b.bindings) {
        if (binding.mods.empty()) continue;  // defense-in-depth
        if (normalize_key_str(binding.key) == nk && mods_equal(binding.mods, mods)) {
            return binding.action;
        }
    }
    return std::nullopt;
}

std::optional<std::string> find_conflict(const Bindings& b, const std::string& for_action,
                                         const std::vector<Modifier>& mods,
                                         const std::string& key) {
    if (mods.empty() || key.empty()) return std::nullopt;
    const std::string nk = normalize_key_str(key);
    for (const auto& binding : b.bindings) {
        if (binding.action == for_action || binding.mods.empty()) continue;
        if (normalize_key_str(binding.key) == nk && mods_equal(binding.mods, mods)) {
            return binding.action;
        }
    }
    return std::nullopt;
}

std::optional<std::string> keysym_to_key_name(uint32_t keysym) {
    if (keysym >= 'A' && keysym <= 'Z') {
        return std::string(1, static_cast<char>(keysym - 'A' + 'a'));
    }
    if (keysym >= 'a' && keysym <= 'z') {
        return std::string(1, static_cast<char>(keysym));
    }
    if (keysym >= '0' && keysym <= '9') {
        return std::string("digit") + static_cast<char>(keysym);
    }
    switch (keysym) {
        case 0xFFFF: return "delete";
        case 0xFF08: return "backspace";
        case 0xFF09: return "tab";
        case 0x0020: return "space";
        case 0xFF50: return "home";
        case 0xFF57: return "end";
        case 0xFF55: return "page_up";
        case 0xFF56: return "page_down";
        case 0xFF63: return "insert";
        case 0xFF0D:
        case 0xFF8D: return "enter";
        case 0xFF51: return "arrow_left";
        case 0xFF52: return "arrow_up";
        case 0xFF53: return "arrow_right";
        case 0xFF54: return "arrow_down";
        case 0xFFBE: return "f1";
        case 0xFFBF: return "f2";
        case 0xFFC0: return "f3";
        case 0xFFC1: return "f4";
        case 0xFFC2: return "f5";
        case 0xFFC3: return "f6";
        case 0xFFC4: return "f7";
        case 0xFFC5: return "f8";
        case 0xFFC6: return "f9";
        case 0xFFC7: return "f10";
        case 0xFFC8: return "f11";
        case 0xFFC9: return "f12";
        default: return std::nullopt;
    }
}

std::string to_json(const Bindings& b) {
    using namespace hbb_common::json;
    Object root;
    root.push_back(Member{"enabled", Value(b.enabled)});
    root.push_back(Member{"pass_through", Value(b.pass_through)});
    Array arr;
    for (const auto& item : b.bindings) {
        Object obj;
        obj.push_back(Member{"action", Value(item.action)});
        Array mods;
        for (auto m : item.mods) mods.emplace_back(modifier_to_str(m));
        obj.push_back(Member{"mods", Value(std::move(mods))});
        obj.push_back(Member{"key", Value(item.key)});
        arr.emplace_back(std::move(obj));
    }
    root.push_back(Member{"bindings", Value(std::move(arr))});
    return dump(Value(std::move(root)));
}

std::optional<Bindings> from_json(const std::string& raw_json) {
    if (raw_json.empty()) return std::nullopt;
    try {
        const auto parsed = hbb_common::json::parse(raw_json);
        const auto* obj = parsed.as_object();
        if (!obj) return std::nullopt;
        Bindings out;
        if (const auto* v = find_member(*obj, "enabled")) {
            if (const auto* b = v->as_bool()) out.enabled = *b;
        }
        if (const auto* v = find_member(*obj, "pass_through")) {
            if (const auto* b = v->as_bool()) out.pass_through = *b;
        }
        if (const auto* v = find_member(*obj, "bindings")) {
            if (const auto* arr = v->as_array()) {
                for (const auto& elem : *arr) {
                    const auto* bo = elem.as_object();
                    if (!bo) continue;
                    Binding b;
                    if (const auto* a = find_member(*bo, "action")) {
                        if (const auto* s = a->as_string()) b.action = *s;
                    }
                    if (const auto* k = find_member(*bo, "key")) {
                        if (const auto* s = k->as_string()) b.key = *s;
                    }
                    if (const auto* m = find_member(*bo, "mods")) {
                        if (const auto* marr = m->as_array()) {
                            for (const auto& mv : *marr) {
                                if (const auto* s = mv.as_string()) {
                                    if (auto pm = str_to_modifier(*s)) b.mods.push_back(*pm);
                                }
                            }
                        }
                    }
                    if (!b.action.empty() && !b.key.empty() && !b.mods.empty()) {
                        out.bindings.push_back(std::move(b));
                    }
                }
            }
        }
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

Bindings load_from_config() {
    const std::string raw = hbb_common::LocalConfig::get_option(kLocalConfigKey);
    if (auto parsed = from_json(raw)) return *parsed;
    return Bindings{};
}

void save_to_config(const Bindings& b) {
    hbb_common::LocalConfig::set_option(kLocalConfigKey, to_json(b));
}

}  // namespace rustdesk::keyboard::shortcuts
