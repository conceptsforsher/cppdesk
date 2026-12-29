// SPDX-License-Identifier: AGPL-3.0-only
// keyboard.hpp — C++20 translation of modern src/keyboard.rs and
// src/keyboard/shortcuts.rs (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <message.pb.h>

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::keyboard {

enum class KeyboardMode {
    Legacy,
    Map,
    Translate,
    Auto,
};

std::string keyboard_mode_to_string(KeyboardMode mode);
KeyboardMode parse_keyboard_mode(const std::string& s);

// Complete key code mapping entry across RustDesk protobuf ControlKey,
// USB HID Usage ID (Page 0x07), Linux evdev/X11 keysym, Windows VK, macOS CGKeyCode.
struct KeyMapping {
    hbb::ControlKey control_key = hbb::ControlKey::Unknown;
    const char* name = "";
    uint32_t usb_hid = 0;      // USB HID Usage ID (Keyboard/Keypad Page 0x07)
    uint32_t x11_keysym = 0;   // X11 KeySym (XK_*)
    uint16_t linux_evdev = 0;  // Linux input-event-codes KEY_*
    uint16_t win_vk = 0;       // Win32 Virtual-Key code
    uint16_t mac_keycode = 0xFFFF;  // macOS Carbon/CGKeyCode
    uint32_t chr = 0;          // Unshifted Unicode codepoint if printable
};

// Full lookup tables (100+ standard ANSI/ISO/Media/Numpad/Function/Modifier keys).
const std::vector<KeyMapping>& all_key_mappings();
std::optional<KeyMapping> lookup_by_control_key(hbb::ControlKey key);
std::optional<KeyMapping> lookup_by_x11_keysym(uint32_t keysym);
std::optional<KeyMapping> lookup_by_linux_evdev(uint16_t evdev);
std::optional<KeyMapping> lookup_by_win_vk(uint16_t vk);
std::optional<KeyMapping> lookup_by_usb_hid(uint32_t hid);
std::optional<KeyMapping> lookup_by_name(const std::string& name);

// Lock key bitmask matching protobuf KeyEvent::lock_modes.
inline constexpr int32_t kLockModeCapsLock = 1 << 0;
inline constexpr int32_t kLockModeNumLock = 1 << 1;
inline constexpr int32_t kLockModeScrollLock = 1 << 2;

// Tracks pressed keys and modifiers to prevent stuck keys on disconnect / focus loss.
class ModifierState {
public:
    void on_key_event(const hbb::KeyEvent& ev);
    void set_lock_modes(int32_t lock_modes) { lock_modes_ = lock_modes; }
    int32_t lock_modes() const { return lock_modes_; }

    bool is_ctrl_down() const;
    bool is_shift_down() const;
    bool is_alt_down() const;
    bool is_meta_down() const;
    bool is_pressed(hbb::ControlKey key) const;
    size_t pressed_count() const;

    // Generates KeyEvent releases for every currently held key & modifier, then clears state.
    std::vector<hbb::KeyEvent> release_all();

    void reset();

private:
    std::set<int> pressed_controls_;
    std::set<uint32_t> pressed_chars_;
    int32_t lock_modes_ = 0;
};

// Platform OS hint for modifier swapping (macOS Cmd <-> Win/Linux Ctrl).
enum class PlatformOs {
    Linux,
    Windows,
    MacOS,
    Other,
};

// Builds a protobuf KeyEvent in Legacy, Map, or Translate mode with optional Cmd/Ctrl swap.
hbb::KeyEvent build_key_event(KeyboardMode mode, uint32_t x11_keysym, uint16_t linux_evdev,
                              uint32_t unicode_char, bool down, bool press,
                              const std::vector<hbb::ControlKey>& modifiers, int32_t lock_modes,
                              bool swap_cmd_ctrl = false);

// Applies macOS <-> Windows/Linux Cmd/Ctrl modifier swapping on a KeyEvent.
hbb::KeyEvent apply_key_swap(const hbb::KeyEvent& ev, PlatformOs local_os, PlatformOs remote_os,
                             bool allow_swap_key);

// --- System & Custom Shortcuts (src/keyboard/shortcuts.rs) -------------------

enum class SystemShortcut {
    CtrlAltDel,
    LockScreen,
    TaskManager,
    AltTab,
    PrintScreen,
    ShowDesktop,
    SwitchInputMethod,
    RestartRemote,
};

struct ShortcutCombo {
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool meta = false;
    hbb::ControlKey key = hbb::ControlKey::Unknown;
    uint32_t chr = 0;

    std::string to_string() const;
    static std::optional<ShortcutCombo> parse(const std::string& expr);
    bool operator==(const ShortcutCombo&) const = default;
};

// Generates the sequence of protobuf KeyEvents for a system shortcut targeting `remote_os`.
std::vector<hbb::KeyEvent> build_system_shortcut_events(SystemShortcut shortcut,
                                                        PlatformOs remote_os);

// Maps host-side local shortcut chord to action name (e.g., fullscreen toggle, grab keyboard).
class ShortcutRegistry {
public:
    ShortcutRegistry();

    void bind(const std::string& action, const ShortcutCombo& combo);
    void unbind(const std::string& action);
    std::optional<std::string> match(const ShortcutCombo& combo) const;
    std::optional<ShortcutCombo> get_binding(const std::string& action) const;
    std::unordered_map<std::string, ShortcutCombo> all_bindings() const { return bindings_; }

private:
    std::unordered_map<std::string, ShortcutCombo> bindings_;
};

}  // namespace rustdesk::keyboard
