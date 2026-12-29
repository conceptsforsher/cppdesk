// SPDX-License-Identifier: AGPL-3.0-only
// linux.cpp — port of libs/enigo/src/linux.rs on top of libxdo.
#include <enigo/enigo.hpp>

#include <cstdio>
#include <cstdlib>
#include <string>

#include <unistd.h>

extern "C" {
using XdoPtr = const void*;
using XdoWindow = unsigned long;
XdoPtr xdo_new(const char* display);
void xdo_free(XdoPtr xdo);
int xdo_click_window(XdoPtr xdo, XdoWindow window, int button);
int xdo_mouse_down(XdoPtr xdo, XdoWindow window, int button);
int xdo_mouse_up(XdoPtr xdo, XdoWindow window, int button);
int xdo_move_mouse(XdoPtr xdo, int x, int y, int screen);
int xdo_move_mouse_relative(XdoPtr xdo, int x, int y);
int xdo_enter_text_window(XdoPtr xdo, XdoWindow window, const char* string, useconds_t delay);
int xdo_send_keysequence_window(XdoPtr xdo, XdoWindow window, const char* string, useconds_t delay);
int xdo_send_keysequence_window_down(XdoPtr xdo, XdoWindow window, const char* string, useconds_t delay);
int xdo_send_keysequence_window_up(XdoPtr xdo, XdoWindow window, const char* string, useconds_t delay);
unsigned int xdo_get_input_state(XdoPtr xdo);
}

namespace enigo {
namespace {

constexpr XdoWindow kCurrentWindow = 0;

int mousebutton(MouseButton button) {
    switch (button) {
        case MouseButton::Left:
            return 1;
        case MouseButton::Middle:
            return 2;
        case MouseButton::Right:
            return 3;
        case MouseButton::ScrollUp:
            return 4;
        case MouseButton::ScrollDown:
            return 5;
        case MouseButton::ScrollLeft:
            return 6;
        case MouseButton::ScrollRight:
            return 7;
    }
    return 1;
}

std::string keysequence(Key key) {
    if (key.kind == KeyKind::Layout) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "U%X", key.payload);
        return buf;
    }
    if (key.kind == KeyKind::Raw) {
        return std::to_string(static_cast<uint16_t>(key.payload));
    }
    switch (key.kind) {
        case KeyKind::Alt: return "Alt";
        case KeyKind::Backspace: return "BackSpace";
        case KeyKind::CapsLock: return "Caps_Lock";
        case KeyKind::Control: return "Control";
        case KeyKind::Delete: return "Delete";
        case KeyKind::DownArrow: return "Down";
        case KeyKind::End: return "End";
        case KeyKind::Escape: return "Escape";
        case KeyKind::F1: return "F1";
        case KeyKind::F10: return "F10";
        case KeyKind::F11: return "F11";
        case KeyKind::F12: return "F12";
        case KeyKind::F2: return "F2";
        case KeyKind::F3: return "F3";
        case KeyKind::F4: return "F4";
        case KeyKind::F5: return "F5";
        case KeyKind::F6: return "F6";
        case KeyKind::F7: return "F7";
        case KeyKind::F8: return "F8";
        case KeyKind::F9: return "F9";
        case KeyKind::Home: return "Home";
        case KeyKind::LeftArrow: return "Left";
        case KeyKind::Option: return "Option";
        case KeyKind::PageDown: return "Page_Down";
        case KeyKind::PageUp: return "Page_Up";
        case KeyKind::Return: return "Return";
        case KeyKind::RightArrow: return "Right";
        case KeyKind::Shift: return "Shift";
        case KeyKind::Space: return "space";
        case KeyKind::Tab: return "Tab";
        case KeyKind::UpArrow: return "Up";
        case KeyKind::Numpad0: return "U30";
        case KeyKind::Numpad1: return "U31";
        case KeyKind::Numpad2: return "U32";
        case KeyKind::Numpad3: return "U33";
        case KeyKind::Numpad4: return "U34";
        case KeyKind::Numpad5: return "U35";
        case KeyKind::Numpad6: return "U36";
        case KeyKind::Numpad7: return "U37";
        case KeyKind::Numpad8: return "U38";
        case KeyKind::Numpad9: return "U39";
        case KeyKind::Decimal: return "U2E";
        case KeyKind::Cancel: return "Cancel";
        case KeyKind::Clear: return "Clear";
        case KeyKind::Menu: return "Menu";
        case KeyKind::Pause: return "Pause";
        case KeyKind::Kana: return "Kana";
        case KeyKind::Hangul: return "Hangul";
        case KeyKind::Junja: return "";
        case KeyKind::Final: return "";
        case KeyKind::Hanja: return "Hanja";
        case KeyKind::Kanji: return "Kanji";
        case KeyKind::Convert: return "";
        case KeyKind::Select: return "Select";
        case KeyKind::Print: return "Print";
        case KeyKind::Execute: return "Execute";
        case KeyKind::Snapshot: return "3270_PrintScreen";
        case KeyKind::Insert: return "Insert";
        case KeyKind::Help: return "Help";
        case KeyKind::Sleep: return "";
        case KeyKind::Separator: return "KP_Separator";
        case KeyKind::VolumeUp: return "";
        case KeyKind::VolumeDown: return "";
        case KeyKind::Mute: return "";
        case KeyKind::Scroll: return "Scroll_Lock";
        case KeyKind::NumLock: return "Num_Lock";
        case KeyKind::RWin: return "";
        case KeyKind::Apps: return "";
        case KeyKind::Multiply: return "KP_Multiply";
        case KeyKind::Add: return "KP_Add";
        case KeyKind::Subtract: return "KP_Subtract";
        case KeyKind::Divide: return "KP_Divide";
        case KeyKind::Equals: return "KP_Equal";
        case KeyKind::NumpadEnter: return "KP_Enter";
        case KeyKind::Command:
        case KeyKind::Super:
        case KeyKind::Windows:
        case KeyKind::Meta:
            return "Super";
        default:
            return "";
    }
}

}  // namespace

Enigo::Enigo() {
    if (const char* disp = std::getenv("DISPLAY"); disp && disp[0] != '\0') {
        handle_ = xdo_new(nullptr);
    }
}

Enigo::~Enigo() {
    if (handle_) {
        xdo_free(handle_);
        handle_ = nullptr;
    }
}

Enigo::Enigo(Enigo&& other) noexcept
    : handle_(other.handle_), delay_(other.delay_), flags_(other.flags_) {
    other.handle_ = nullptr;
}

Enigo& Enigo::operator=(Enigo&& other) noexcept {
    if (this != &other) {
        if (handle_) {
            xdo_free(handle_);
        }
        handle_ = other.handle_;
        delay_ = other.delay_;
        flags_ = other.flags_;
        other.handle_ = nullptr;
    }
    return *this;
}

bool Enigo::ensure_connected() {
    if (handle_) {
        return true;
    }
    if (const char* disp = std::getenv("DISPLAY"); disp && disp[0] != '\0') {
        handle_ = xdo_new(nullptr);
    }
    return handle_ != nullptr;
}

bool Enigo::is_connected() const { return handle_ != nullptr; }

void Enigo::mouse_move_to(int32_t x, int32_t y) {
    if (!ensure_connected()) return;
    xdo_move_mouse(handle_, x, y, 0);
}

void Enigo::mouse_move_relative(int32_t x, int32_t y) {
    if (!ensure_connected()) return;
    xdo_move_mouse_relative(handle_, x, y);
}

void Enigo::mouse_down(MouseButton button) {
    if (!ensure_connected()) return;
    xdo_mouse_down(handle_, kCurrentWindow, mousebutton(button));
}

void Enigo::mouse_up(MouseButton button) {
    if (!ensure_connected()) return;
    xdo_mouse_up(handle_, kCurrentWindow, mousebutton(button));
}

void Enigo::mouse_click(MouseButton button) {
    if (!ensure_connected()) return;
    xdo_click_window(handle_, kCurrentWindow, mousebutton(button));
}

void Enigo::mouse_scroll_x(int32_t length) {
    const MouseButton button = length < 0 ? MouseButton::ScrollLeft : MouseButton::ScrollRight;
    if (length < 0) length = -length;
    for (int32_t i = 0; i < length; ++i) {
        mouse_click(button);
    }
}

void Enigo::mouse_scroll_y(int32_t length) {
    const MouseButton button = length < 0 ? MouseButton::ScrollUp : MouseButton::ScrollDown;
    if (length < 0) length = -length;
    for (int32_t i = 0; i < length; ++i) {
        mouse_click(button);
    }
}

bool Enigo::get_key_state(Key key) {
    if (!ensure_connected()) return false;
    const unsigned int mask = xdo_get_input_state(handle_);
    constexpr unsigned int kModShift = 1u << 0;
    constexpr unsigned int kModLock = 1u << 1;
    constexpr unsigned int kModControl = 1u << 2;
    constexpr unsigned int kModAlt = 1u << 3;
    constexpr unsigned int kModNumlock = 1u << 4;
    constexpr unsigned int kModMeta = 1u << 6;
    switch (key.kind) {
        case KeyKind::Shift: return (mask & kModShift) != 0;
        case KeyKind::CapsLock: return (mask & kModLock) != 0;
        case KeyKind::Control: return (mask & kModControl) != 0;
        case KeyKind::Alt: return (mask & kModAlt) != 0;
        case KeyKind::NumLock: return (mask & kModNumlock) != 0;
        case KeyKind::Meta: return (mask & kModMeta) != 0;
        default: return false;
    }
}

void Enigo::key_sequence(const std::string& sequence) {
    if (!ensure_connected()) return;
    xdo_enter_text_window(handle_, kCurrentWindow, sequence.c_str(),
                          static_cast<useconds_t>(delay_));
}

void Enigo::key_down(Key key) {
    if (!ensure_connected()) return;
    const std::string seq = keysequence(key);
    xdo_send_keysequence_window_down(handle_, kCurrentWindow, seq.c_str(),
                                     static_cast<useconds_t>(delay_));
}

void Enigo::key_up(Key key) {
    if (!ensure_connected()) return;
    const std::string seq = keysequence(key);
    xdo_send_keysequence_window_up(handle_, kCurrentWindow, seq.c_str(),
                                   static_cast<useconds_t>(delay_));
}

void Enigo::key_click(Key key) {
    if (!ensure_connected()) return;
    const std::string seq = keysequence(key);
    xdo_send_keysequence_window(handle_, kCurrentWindow, seq.c_str(),
                                static_cast<useconds_t>(delay_));
}

void Enigo::key_sequence_parse(const std::string& sequence) {
    dsl::eval(*this, sequence);
}

void Enigo::reset_flag() { flags_ = 0; }
void Enigo::add_flag(Key /*key*/) {}

}  // namespace enigo
