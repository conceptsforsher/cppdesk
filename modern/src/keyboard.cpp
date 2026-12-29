// SPDX-License-Identifier: AGPL-3.0-only
// keyboard.cpp — C++20 implementation of modern src/keyboard.rs and
// src/keyboard/shortcuts.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/keyboard.hpp>

#include <algorithm>
#include <cctype>
#include <sstream>

namespace rustdesk::keyboard {

namespace {

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

hbb::KeyboardMode to_proto_mode(KeyboardMode mode) {
    switch (mode) {
        case KeyboardMode::Legacy: return hbb::KeyboardMode::Legacy;
        case KeyboardMode::Map: return hbb::KeyboardMode::Map;
        case KeyboardMode::Translate: return hbb::KeyboardMode::Translate;
        case KeyboardMode::Auto: return hbb::KeyboardMode::Map;
    }
    return hbb::KeyboardMode::Legacy;
}

hbb::ControlKey swap_modifier_key(hbb::ControlKey k) {
    switch (k) {
        case hbb::ControlKey::Control: return hbb::ControlKey::Meta;
        case hbb::ControlKey::RControl: return hbb::ControlKey::RWin;
        case hbb::ControlKey::Meta: return hbb::ControlKey::Control;
        case hbb::ControlKey::RWin: return hbb::ControlKey::RControl;
        default: return k;
    }
}

bool should_swap(PlatformOs local_os, PlatformOs remote_os, bool allow_swap_key) {
    if (!allow_swap_key) return false;
    return (local_os == PlatformOs::MacOS && remote_os != PlatformOs::MacOS) ||
           (local_os != PlatformOs::MacOS && remote_os == PlatformOs::MacOS);
}

}  // namespace

std::string keyboard_mode_to_string(KeyboardMode mode) {
    switch (mode) {
        case KeyboardMode::Legacy: return "legacy";
        case KeyboardMode::Map: return "map";
        case KeyboardMode::Translate: return "translate";
        case KeyboardMode::Auto: return "auto";
    }
    return "legacy";
}

KeyboardMode parse_keyboard_mode(const std::string& s) {
    const std::string low = to_lower_ascii(s);
    if (low == "map") return KeyboardMode::Map;
    if (low == "translate") return KeyboardMode::Translate;
    if (low == "auto") return KeyboardMode::Auto;
    return KeyboardMode::Legacy;
}

const std::vector<KeyMapping>& all_key_mappings() {
    static const std::vector<KeyMapping> kTable = {
        // Modifiers
        {hbb::ControlKey::Control, "Control", 0xE0, 0xFFE3, 29, 0xA2, 0x3B, 0},
        {hbb::ControlKey::RControl, "RControl", 0xE4, 0xFFE4, 97, 0xA3, 0x3E, 0},
        {hbb::ControlKey::Shift, "Shift", 0xE1, 0xFFE1, 42, 0xA0, 0x38, 0},
        {hbb::ControlKey::RShift, "RShift", 0xE5, 0xFFE2, 54, 0xA1, 0x3C, 0},
        {hbb::ControlKey::Alt, "Alt", 0xE2, 0xFFE9, 56, 0xA4, 0x3A, 0},
        {hbb::ControlKey::RAlt, "RAlt", 0xE6, 0xFFEA, 100, 0xA5, 0x3D, 0},
        {hbb::ControlKey::Meta, "Meta", 0xE3, 0xFFEB, 125, 0x5B, 0x37, 0},
        {hbb::ControlKey::RWin, "RWin", 0xE7, 0xFFEC, 126, 0x5C, 0x36, 0},
        {hbb::ControlKey::Apps, "Apps", 0x65, 0xFF67, 127, 0x5D, 0x6E, 0},
        // Editing & Navigation
        {hbb::ControlKey::Return, "Return", 0x28, 0xFF0D, 28, 0x0D, 0x24, '\r'},
        {hbb::ControlKey::Escape, "Escape", 0x29, 0xFF1B, 1, 0x1B, 0x35, 0x1B},
        {hbb::ControlKey::Backspace, "Backspace", 0x2A, 0xFF08, 14, 0x08, 0x33, '\b'},
        {hbb::ControlKey::Tab, "Tab", 0x2B, 0xFF09, 15, 0x09, 0x30, '\t'},
        {hbb::ControlKey::Space, "Space", 0x2C, 0x0020, 57, 0x20, 0x31, ' '},
        {hbb::ControlKey::CapsLock, "CapsLock", 0x39, 0xFFE5, 58, 0x14, 0x39, 0},
        {hbb::ControlKey::Snapshot, "PrintScreen", 0x46, 0xFF61, 99, 0x2C, 0x69, 0},
        {hbb::ControlKey::Scroll, "ScrollLock", 0x47, 0xFF14, 70, 0x91, 0x6B, 0},
        {hbb::ControlKey::Pause, "Pause", 0x48, 0xFF13, 119, 0x13, 0x71, 0},
        {hbb::ControlKey::Insert, "Insert", 0x49, 0xFF63, 110, 0x2D, 0x72, 0},
        {hbb::ControlKey::Home, "Home", 0x4A, 0xFF50, 102, 0x24, 0x73, 0},
        {hbb::ControlKey::PageUp, "PageUp", 0x4B, 0xFF55, 104, 0x21, 0x74, 0},
        {hbb::ControlKey::Delete, "Delete", 0x4C, 0xFFFF, 111, 0x2E, 0x75, 0x7F},
        {hbb::ControlKey::End, "End", 0x4D, 0xFF57, 107, 0x23, 0x77, 0},
        {hbb::ControlKey::PageDown, "PageDown", 0x4E, 0xFF56, 109, 0x22, 0x79, 0},
        {hbb::ControlKey::RightArrow, "RightArrow", 0x4F, 0xFF53, 106, 0x27, 0x7C, 0},
        {hbb::ControlKey::LeftArrow, "LeftArrow", 0x50, 0xFF51, 105, 0x25, 0x7B, 0},
        {hbb::ControlKey::DownArrow, "DownArrow", 0x51, 0xFF54, 108, 0x28, 0x7D, 0},
        {hbb::ControlKey::UpArrow, "UpArrow", 0x52, 0xFF52, 103, 0x26, 0x7E, 0},
        // Function keys F1-F12
        {hbb::ControlKey::F1, "F1", 0x3A, 0xFFBE, 59, 0x70, 0x7A, 0},
        {hbb::ControlKey::F2, "F2", 0x3B, 0xFFBF, 60, 0x71, 0x78, 0},
        {hbb::ControlKey::F3, "F3", 0x3C, 0xFFC0, 61, 0x72, 0x63, 0},
        {hbb::ControlKey::F4, "F4", 0x3D, 0xFFC1, 62, 0x73, 0x76, 0},
        {hbb::ControlKey::F5, "F5", 0x3E, 0xFFC2, 63, 0x74, 0x60, 0},
        {hbb::ControlKey::F6, "F6", 0x3F, 0xFFC3, 64, 0x75, 0x61, 0},
        {hbb::ControlKey::F7, "F7", 0x40, 0xFFC4, 65, 0x76, 0x62, 0},
        {hbb::ControlKey::F8, "F8", 0x41, 0xFFC5, 66, 0x77, 0x64, 0},
        {hbb::ControlKey::F9, "F9", 0x42, 0xFFC6, 67, 0x78, 0x65, 0},
        {hbb::ControlKey::F10, "F10", 0x43, 0xFFC7, 68, 0x79, 0x6D, 0},
        {hbb::ControlKey::F11, "F11", 0x44, 0xFFC8, 87, 0x7A, 0x67, 0},
        {hbb::ControlKey::F12, "F12", 0x45, 0xFFC9, 88, 0x7B, 0x6F, 0},
        // Numpad
        {hbb::ControlKey::NumLock, "NumLock", 0x53, 0xFF7F, 69, 0x90, 0x47, 0},
        {hbb::ControlKey::Divide, "Divide", 0x54, 0xFFAF, 98, 0x6F, 0x4B, '/'},
        {hbb::ControlKey::Multiply, "Multiply", 0x55, 0xFFAA, 55, 0x6A, 0x43, '*'},
        {hbb::ControlKey::Subtract, "Subtract", 0x56, 0xFFAD, 74, 0x6D, 0x4E, '-'},
        {hbb::ControlKey::Add, "Add", 0x57, 0xFFAB, 78, 0x6B, 0x45, '+'},
        {hbb::ControlKey::NumpadEnter, "NumpadEnter", 0x58, 0xFF8D, 96, 0x0D, 0x4C, '\r'},
        {hbb::ControlKey::Numpad1, "Numpad1", 0x59, 0xFFB1, 79, 0x61, 0x53, '1'},
        {hbb::ControlKey::Numpad2, "Numpad2", 0x5A, 0xFFB2, 80, 0x62, 0x54, '2'},
        {hbb::ControlKey::Numpad3, "Numpad3", 0x5B, 0xFFB3, 81, 0x63, 0x55, '3'},
        {hbb::ControlKey::Numpad4, "Numpad4", 0x5C, 0xFFB4, 75, 0x64, 0x56, '4'},
        {hbb::ControlKey::Numpad5, "Numpad5", 0x5D, 0xFFB5, 76, 0x65, 0x57, '5'},
        {hbb::ControlKey::Numpad6, "Numpad6", 0x5E, 0xFFB6, 77, 0x66, 0x58, '6'},
        {hbb::ControlKey::Numpad7, "Numpad7", 0x5F, 0xFFB7, 71, 0x67, 0x59, '7'},
        {hbb::ControlKey::Numpad8, "Numpad8", 0x60, 0xFFB8, 72, 0x68, 0x5B, '8'},
        {hbb::ControlKey::Numpad9, "Numpad9", 0x61, 0xFFB9, 73, 0x69, 0x5C, '9'},
        {hbb::ControlKey::Numpad0, "Numpad0", 0x62, 0xFFB0, 82, 0x60, 0x52, '0'},
        {hbb::ControlKey::Decimal, "Decimal", 0x63, 0xFFAE, 83, 0x6E, 0x41, '.'},
        {hbb::ControlKey::Equals, "NumpadEquals", 0x67, 0xFFBD, 117, 0xBB, 0x51, '='},
        // Media & System
        {hbb::ControlKey::VolumeMute, "VolumeMute", 0x7F, 0x1008FF12, 113, 0xAD, 0x4A, 0},
        {hbb::ControlKey::VolumeUp, "VolumeUp", 0x80, 0x1008FF13, 115, 0xAF, 0x48, 0},
        {hbb::ControlKey::VolumeDown, "VolumeDown", 0x81, 0x1008FF11, 114, 0xAE, 0x49, 0},
        {hbb::ControlKey::Power, "Power", 0x66, 0x1008FF2A, 116, 0x5E, 0x7F, 0},
        {hbb::ControlKey::Help, "Help", 0x75, 0xFF6A, 138, 0x2F, 0x72, 0},
        {hbb::ControlKey::Cancel, "Cancel", 0x9B, 0xFF69, 223, 0x03, 0xFFFF, 0},
        {hbb::ControlKey::Clear, "Clear", 0x9C, 0xFF0B, 355, 0x0C, 0x47, 0},
        // Printable ANSI letters (A-Z)
        {hbb::ControlKey::Unknown, "A", 0x04, 'a', 30, 'A', 0x00, 'a'},
        {hbb::ControlKey::Unknown, "B", 0x05, 'b', 48, 'B', 0x0B, 'b'},
        {hbb::ControlKey::Unknown, "C", 0x06, 'c', 46, 'C', 0x08, 'c'},
        {hbb::ControlKey::Unknown, "D", 0x07, 'd', 32, 'D', 0x02, 'd'},
        {hbb::ControlKey::Unknown, "E", 0x08, 'e', 18, 'E', 0x0E, 'e'},
        {hbb::ControlKey::Unknown, "F", 0x09, 'f', 33, 'F', 0x03, 'f'},
        {hbb::ControlKey::Unknown, "G", 0x0A, 'g', 34, 'G', 0x05, 'g'},
        {hbb::ControlKey::Unknown, "H", 0x0B, 'h', 35, 'H', 0x04, 'h'},
        {hbb::ControlKey::Unknown, "I", 0x0C, 'i', 23, 'I', 0x22, 'i'},
        {hbb::ControlKey::Unknown, "J", 0x0D, 'j', 36, 'J', 0x26, 'j'},
        {hbb::ControlKey::Unknown, "K", 0x0E, 'k', 37, 'K', 0x28, 'k'},
        {hbb::ControlKey::Unknown, "L", 0x0F, 'l', 38, 'L', 0x25, 'l'},
        {hbb::ControlKey::Unknown, "M", 0x10, 'm', 50, 'M', 0x2E, 'm'},
        {hbb::ControlKey::Unknown, "N", 0x11, 'n', 49, 'N', 0x2D, 'n'},
        {hbb::ControlKey::Unknown, "O", 0x12, 'o', 24, 'O', 0x1F, 'o'},
        {hbb::ControlKey::Unknown, "P", 0x13, 'p', 25, 'P', 0x23, 'p'},
        {hbb::ControlKey::Unknown, "Q", 0x14, 'q', 16, 'Q', 0x0C, 'q'},
        {hbb::ControlKey::Unknown, "R", 0x15, 'r', 19, 'R', 0x0F, 'r'},
        {hbb::ControlKey::Unknown, "S", 0x16, 's', 31, 'S', 0x01, 's'},
        {hbb::ControlKey::Unknown, "T", 0x17, 't', 20, 'T', 0x11, 't'},
        {hbb::ControlKey::Unknown, "U", 0x18, 'u', 22, 'U', 0x20, 'u'},
        {hbb::ControlKey::Unknown, "V", 0x19, 'v', 47, 'V', 0x09, 'v'},
        {hbb::ControlKey::Unknown, "W", 0x1A, 'w', 17, 'W', 0x0D, 'w'},
        {hbb::ControlKey::Unknown, "X", 0x1B, 'x', 45, 'X', 0x07, 'x'},
        {hbb::ControlKey::Unknown, "Y", 0x1C, 'y', 21, 'Y', 0x10, 'y'},
        {hbb::ControlKey::Unknown, "Z", 0x1D, 'z', 44, 'Z', 0x06, 'z'},
        // Digits 1-9, 0
        {hbb::ControlKey::Unknown, "1", 0x1E, '1', 2, '1', 0x12, '1'},
        {hbb::ControlKey::Unknown, "2", 0x1F, '2', 3, '2', 0x13, '2'},
        {hbb::ControlKey::Unknown, "3", 0x20, '3', 4, '3', 0x14, '3'},
        {hbb::ControlKey::Unknown, "4", 0x21, '4', 5, '4', 0x15, '4'},
        {hbb::ControlKey::Unknown, "5", 0x22, '5', 6, '5', 0x17, '5'},
        {hbb::ControlKey::Unknown, "6", 0x23, '6', 7, '6', 0x16, '6'},
        {hbb::ControlKey::Unknown, "7", 0x24, '7', 8, '7', 0x1A, '7'},
        {hbb::ControlKey::Unknown, "8", 0x25, '8', 9, '8', 0x1C, '8'},
        {hbb::ControlKey::Unknown, "9", 0x26, '9', 10, '9', 0x19, '9'},
        {hbb::ControlKey::Unknown, "0", 0x27, '0', 11, '0', 0x1D, '0'},
        // Punctuation
        {hbb::ControlKey::Unknown, "Minus", 0x2D, '-', 12, 0xBD, 0x1B, '-'},
        {hbb::ControlKey::Unknown, "Equal", 0x2E, '=', 13, 0xBB, 0x18, '='},
        {hbb::ControlKey::Unknown, "BracketLeft", 0x2F, '[', 26, 0xDB, 0x21, '['},
        {hbb::ControlKey::Unknown, "BracketRight", 0x30, ']', 27, 0xDD, 0x1E, ']'},
        {hbb::ControlKey::Unknown, "Backslash", 0x31, '\\', 43, 0xDC, 0x2A, '\\'},
        {hbb::ControlKey::Unknown, "Semicolon", 0x33, ';', 39, 0xBA, 0x29, ';'},
        {hbb::ControlKey::Unknown, "Quote", 0x34, '\'', 40, 0xDE, 0x27, '\''},
        {hbb::ControlKey::Unknown, "Backquote", 0x35, '`', 41, 0xC0, 0x32, '`'},
        {hbb::ControlKey::Unknown, "Comma", 0x36, ',', 51, 0xBC, 0x2B, ','},
        {hbb::ControlKey::Unknown, "Period", 0x37, '.', 52, 0xBE, 0x2F, '.'},
        {hbb::ControlKey::Unknown, "Slash", 0x38, '/', 53, 0xBF, 0x2C, '/'},
    };
    return kTable;
}

std::optional<KeyMapping> lookup_by_control_key(hbb::ControlKey key) {
    if (key == hbb::ControlKey::Unknown) return std::nullopt;
    for (const auto& m : all_key_mappings()) {
        if (m.control_key == key) return m;
    }
    return std::nullopt;
}

std::optional<KeyMapping> lookup_by_x11_keysym(uint32_t keysym) {
    if (keysym >= 'A' && keysym <= 'Z') keysym = keysym - 'A' + 'a';
    for (const auto& m : all_key_mappings()) {
        if (m.x11_keysym == keysym) return m;
    }
    return std::nullopt;
}

std::optional<KeyMapping> lookup_by_linux_evdev(uint16_t evdev) {
    for (const auto& m : all_key_mappings()) {
        if (m.linux_evdev == evdev) return m;
    }
    return std::nullopt;
}

std::optional<KeyMapping> lookup_by_win_vk(uint16_t vk) {
    for (const auto& m : all_key_mappings()) {
        if (m.win_vk == vk) return m;
    }
    return std::nullopt;
}

std::optional<KeyMapping> lookup_by_usb_hid(uint32_t hid) {
    for (const auto& m : all_key_mappings()) {
        if (m.usb_hid == hid) return m;
    }
    return std::nullopt;
}

std::optional<KeyMapping> lookup_by_name(const std::string& name) {
    const std::string low = to_lower_ascii(name);
    for (const auto& m : all_key_mappings()) {
        if (to_lower_ascii(m.name) == low) return m;
    }
    return std::nullopt;
}

// --- ModifierState -----------------------------------------------------------

void ModifierState::on_key_event(const hbb::KeyEvent& ev) {
    if (ev.press()) return;  // Press is atomic down+up, leaves no held state.
    if (ev.has_control_key()) {
        const int k = static_cast<int>(ev.control_key());
        if (ev.down()) {
            pressed_controls_.insert(k);
        } else {
            pressed_controls_.erase(k);
        }
    } else if (ev.has_chr()) {
        if (ev.down()) {
            pressed_chars_.insert(ev.chr());
        } else {
            pressed_chars_.erase(ev.chr());
        }
    }
}

bool ModifierState::is_ctrl_down() const {
    return is_pressed(hbb::ControlKey::Control) || is_pressed(hbb::ControlKey::RControl);
}

bool ModifierState::is_shift_down() const {
    return is_pressed(hbb::ControlKey::Shift) || is_pressed(hbb::ControlKey::RShift);
}

bool ModifierState::is_alt_down() const {
    return is_pressed(hbb::ControlKey::Alt) || is_pressed(hbb::ControlKey::RAlt);
}

bool ModifierState::is_meta_down() const {
    return is_pressed(hbb::ControlKey::Meta) || is_pressed(hbb::ControlKey::RWin);
}

bool ModifierState::is_pressed(hbb::ControlKey key) const {
    return pressed_controls_.count(static_cast<int>(key)) > 0;
}

size_t ModifierState::pressed_count() const {
    return pressed_controls_.size() + pressed_chars_.size();
}

std::vector<hbb::KeyEvent> ModifierState::release_all() {
    std::vector<hbb::KeyEvent> out;
    out.reserve(pressed_controls_.size() + pressed_chars_.size());
    for (uint32_t ch : pressed_chars_) {
        hbb::KeyEvent ev;
        ev.set_down(false);
        ev.set_chr(ch);
        out.push_back(std::move(ev));
    }
    for (int ck : pressed_controls_) {
        hbb::KeyEvent ev;
        ev.set_down(false);
        ev.set_control_key(static_cast<hbb::ControlKey>(ck));
        out.push_back(std::move(ev));
    }
    pressed_chars_.clear();
    pressed_controls_.clear();
    return out;
}

void ModifierState::reset() {
    pressed_controls_.clear();
    pressed_chars_.clear();
    lock_modes_ = 0;
}

// --- KeyEvent Translation ----------------------------------------------------

hbb::KeyEvent build_key_event(KeyboardMode mode, uint32_t x11_keysym, uint16_t linux_evdev,
                              uint32_t unicode_char, bool down, bool press,
                              const std::vector<hbb::ControlKey>& modifiers, int32_t /*lock_modes*/,
                              bool swap_cmd_ctrl) {
    hbb::KeyEvent ev;
    ev.set_down(down);
    ev.set_press(press);
    ev.set_mode(to_proto_mode(mode));
    for (auto mod : modifiers) {
        ev.add_modifiers(swap_cmd_ctrl ? swap_modifier_key(mod) : mod);
    }

    const auto by_evdev = linux_evdev != 0 ? lookup_by_linux_evdev(linux_evdev) : std::nullopt;
    const auto by_sym = x11_keysym != 0 ? lookup_by_x11_keysym(x11_keysym) : std::nullopt;
    const auto mapping = by_evdev.has_value() ? by_evdev : by_sym;

    if (mode == KeyboardMode::Map || mode == KeyboardMode::Auto) {
        if (mapping.has_value() && mapping->control_key != hbb::ControlKey::Unknown) {
            auto ck = mapping->control_key;
            if (swap_cmd_ctrl) ck = swap_modifier_key(ck);
            ev.set_control_key(ck);
        } else if (linux_evdev != 0) {
            ev.set_chr(linux_evdev);
        } else if (mapping.has_value() && mapping->linux_evdev != 0) {
            ev.set_chr(mapping->linux_evdev);
        } else if (unicode_char != 0) {
            ev.set_unicode(unicode_char);
        }
        return ev;
    }

    if (mode == KeyboardMode::Translate) {
        if (mapping.has_value() && mapping->control_key != hbb::ControlKey::Unknown) {
            auto ck = mapping->control_key;
            if (swap_cmd_ctrl) ck = swap_modifier_key(ck);
            ev.set_control_key(ck);
        } else if (unicode_char != 0) {
            ev.set_unicode(unicode_char);
        } else if (mapping.has_value() && mapping->chr != 0) {
            ev.set_unicode(mapping->chr);
        }
        return ev;
    }

    // Legacy mode
    if (mapping.has_value() && mapping->control_key != hbb::ControlKey::Unknown) {
        auto ck = mapping->control_key;
        if (swap_cmd_ctrl) ck = swap_modifier_key(ck);
        ev.set_control_key(ck);
    } else if (unicode_char != 0) {
        ev.set_chr(unicode_char);
    } else if (mapping.has_value() && mapping->chr != 0) {
        ev.set_chr(mapping->chr);
    }
    return ev;
}

hbb::KeyEvent apply_key_swap(const hbb::KeyEvent& ev, PlatformOs local_os, PlatformOs remote_os,
                             bool allow_swap_key) {
    if (!should_swap(local_os, remote_os, allow_swap_key)) {
        return ev;
    }
    hbb::KeyEvent out = ev;
    if (out.has_control_key()) {
        out.set_control_key(swap_modifier_key(out.control_key()));
    }
    for (int i = 0; i < out.modifiers_size(); ++i) {
        out.set_modifiers(i, swap_modifier_key(out.modifiers(i)));
    }
    return out;
}

// --- Shortcuts ---------------------------------------------------------------

std::string ShortcutCombo::to_string() const {
    std::string out;
    auto add = [&](const std::string& part) {
        if (!out.empty()) out.push_back('+');
        out += part;
    };
    if (ctrl) add("Ctrl");
    if (shift) add("Shift");
    if (alt) add("Alt");
    if (meta) add("Meta");
    if (key != hbb::ControlKey::Unknown) {
        if (auto m = lookup_by_control_key(key)) {
            add(m->name);
        }
    } else if (chr != 0 && chr < 128) {
        add(std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(chr)))));
    }
    return out;
}

std::optional<ShortcutCombo> ShortcutCombo::parse(const std::string& expr) {
    if (expr.empty()) return std::nullopt;
    ShortcutCombo combo;
    std::istringstream iss(expr);
    std::string tok;
    bool got_key = false;
    while (std::getline(iss, tok, '+')) {
        std::string low = to_lower_ascii(tok);
        while (!low.empty() && low.front() == ' ') low.erase(0, 1);
        while (!low.empty() && low.back() == ' ') low.pop_back();
        if (low.empty()) continue;
        if (low == "ctrl" || low == "control") {
            combo.ctrl = true;
        } else if (low == "shift") {
            combo.shift = true;
        } else if (low == "alt" || low == "option") {
            combo.alt = true;
        } else if (low == "meta" || low == "win" || low == "cmd" || low == "super") {
            combo.meta = true;
        } else if (auto m = lookup_by_name(low)) {
            if (m->control_key != hbb::ControlKey::Unknown) {
                combo.key = m->control_key;
            } else {
                combo.chr = m->chr;
            }
            got_key = true;
        } else if (low.size() == 1) {
            combo.chr = static_cast<uint32_t>(static_cast<unsigned char>(low[0]));
            got_key = true;
        } else {
            return std::nullopt;
        }
    }
    if (!got_key) return std::nullopt;
    return combo;
}

std::vector<hbb::KeyEvent> build_system_shortcut_events(SystemShortcut shortcut,
                                                        PlatformOs remote_os) {
    std::vector<hbb::KeyEvent> evs;
    auto push_ctrl = [&](hbb::ControlKey k, bool down, bool press = false) {
        hbb::KeyEvent e;
        e.set_down(down);
        e.set_press(press);
        e.set_control_key(k);
        evs.push_back(std::move(e));
    };
    auto push_chr = [&](uint32_t ch, bool down) {
        hbb::KeyEvent e;
        e.set_down(down);
        e.set_chr(ch);
        evs.push_back(std::move(e));
    };

    switch (shortcut) {
        case SystemShortcut::CtrlAltDel:
            if (remote_os == PlatformOs::Windows) {
                push_ctrl(hbb::ControlKey::CtrlAltDel, true, true);
            } else {
                push_ctrl(hbb::ControlKey::Control, true);
                push_ctrl(hbb::ControlKey::Alt, true);
                push_ctrl(hbb::ControlKey::Delete, true);
                push_ctrl(hbb::ControlKey::Delete, false);
                push_ctrl(hbb::ControlKey::Alt, false);
                push_ctrl(hbb::ControlKey::Control, false);
            }
            break;
        case SystemShortcut::LockScreen:
            push_ctrl(hbb::ControlKey::LockScreen, true, true);
            break;
        case SystemShortcut::TaskManager:
            push_ctrl(hbb::ControlKey::Control, true);
            push_ctrl(hbb::ControlKey::Shift, true);
            push_ctrl(hbb::ControlKey::Escape, true);
            push_ctrl(hbb::ControlKey::Escape, false);
            push_ctrl(hbb::ControlKey::Shift, false);
            push_ctrl(hbb::ControlKey::Control, false);
            break;
        case SystemShortcut::AltTab:
            push_ctrl(remote_os == PlatformOs::MacOS ? hbb::ControlKey::Meta : hbb::ControlKey::Alt,
                      true);
            push_ctrl(hbb::ControlKey::Tab, true);
            push_ctrl(hbb::ControlKey::Tab, false);
            push_ctrl(remote_os == PlatformOs::MacOS ? hbb::ControlKey::Meta : hbb::ControlKey::Alt,
                      false);
            break;
        case SystemShortcut::PrintScreen:
            push_ctrl(hbb::ControlKey::Snapshot, true, true);
            break;
        case SystemShortcut::ShowDesktop:
            push_ctrl(hbb::ControlKey::Meta, true);
            push_chr('d', true);
            push_chr('d', false);
            push_ctrl(hbb::ControlKey::Meta, false);
            break;
        case SystemShortcut::SwitchInputMethod:
            push_ctrl(hbb::ControlKey::Meta, true);
            push_ctrl(hbb::ControlKey::Space, true);
            push_ctrl(hbb::ControlKey::Space, false);
            push_ctrl(hbb::ControlKey::Meta, false);
            break;
        case SystemShortcut::RestartRemote:
            push_ctrl(hbb::ControlKey::CtrlAltDel, true, true);
            break;
    }
    return evs;
}

ShortcutRegistry::ShortcutRegistry() {
    if (auto c = ShortcutCombo::parse("Ctrl+Alt+F")) bind("toggle_fullscreen", *c);
    if (auto c = ShortcutCombo::parse("Ctrl+Alt+K")) bind("toggle_grab_keyboard", *c);
    if (auto c = ShortcutCombo::parse("Ctrl+Alt+S")) bind("take_screenshot", *c);
    if (auto c = ShortcutCombo::parse("Ctrl+Alt+R")) bind("toggle_recording", *c);
    if (auto c = ShortcutCombo::parse("Ctrl+Alt+P")) bind("toggle_privacy_mode", *c);
    if (auto c = ShortcutCombo::parse("Ctrl+Alt+W")) bind("toggle_whiteboard", *c);
}

void ShortcutRegistry::bind(const std::string& action, const ShortcutCombo& combo) {
    bindings_[action] = combo;
}

void ShortcutRegistry::unbind(const std::string& action) {
    bindings_.erase(action);
}

std::optional<std::string> ShortcutRegistry::match(const ShortcutCombo& combo) const {
    for (const auto& [action, b] : bindings_) {
        if (b == combo) return action;
    }
    return std::nullopt;
}

std::optional<ShortcutCombo> ShortcutRegistry::get_binding(const std::string& action) const {
    auto it = bindings_.find(action);
    if (it == bindings_.end()) return std::nullopt;
    return it->second;
}

}  // namespace rustdesk::keyboard
