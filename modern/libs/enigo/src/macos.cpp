// SPDX-License-Identifier: AGPL-3.0-only
// macos.cpp — port of libs/enigo/src/macos/{macos_impl,keycodes}.rs for macOS.
#ifdef __APPLE__

#include <enigo/enigo.hpp>

#include <ApplicationServices/ApplicationServices.h>

namespace enigo {
namespace {

CGKeyCode key_to_mac(Key key) {
    if (key.kind == KeyKind::Raw) return static_cast<CGKeyCode>(key.payload);
    switch (key.kind) {
        case KeyKind::Return: return 0x24;
        case KeyKind::Tab: return 0x30;
        case KeyKind::Space: return 0x31;
        case KeyKind::Backspace: return 0x33;
        case KeyKind::Escape: return 0x35;
        case KeyKind::Meta: case KeyKind::Command: case KeyKind::Super: return 0x37;
        case KeyKind::Shift: return 0x38;
        case KeyKind::CapsLock: return 0x39;
        case KeyKind::Option: case KeyKind::Alt: return 0x3A;
        case KeyKind::Control: return 0x3B;
        case KeyKind::Delete: return 0x75;
        case KeyKind::Home: return 0x73;
        case KeyKind::End: return 0x77;
        case KeyKind::PageUp: return 0x74;
        case KeyKind::PageDown: return 0x79;
        case KeyKind::LeftArrow: return 0x7B;
        case KeyKind::RightArrow: return 0x7C;
        case KeyKind::DownArrow: return 0x7D;
        case KeyKind::UpArrow: return 0x7E;
        default: return 0xFF;
    }
}

CGPoint current_mouse_pos() {
    CGEventRef ev = CGEventCreate(nullptr);
    CGPoint pt = CGEventGetLocation(ev);
    if (ev) CFRelease(ev);
    return pt;
}

}  // namespace

Enigo::Enigo() = default;
Enigo::~Enigo() = default;
Enigo::Enigo(Enigo&&) noexcept = default;
Enigo& Enigo::operator=(Enigo&&) noexcept = default;
bool Enigo::ensure_connected() { return true; }
bool Enigo::is_connected() const { return true; }

void Enigo::mouse_move_to(int32_t x, int32_t y) {
    CGPoint pt = CGPointMake(x, y);
    CGEventRef ev = CGEventCreateMouseEvent(nullptr, kCGEventMouseMoved, pt, kCGMouseButtonLeft);
    if (ev) {
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void Enigo::mouse_move_relative(int32_t x, int32_t y) {
    CGPoint pt = current_mouse_pos();
    mouse_move_to(static_cast<int32_t>(pt.x) + x, static_cast<int32_t>(pt.y) + y);
}

void Enigo::mouse_down(MouseButton button) {
    CGPoint pt = current_mouse_pos();
    CGEventType type = kCGEventLeftMouseDown;
    CGMouseButton btn = kCGMouseButtonLeft;
    if (button == MouseButton::Right) {
        type = kCGEventRightMouseDown;
        btn = kCGMouseButtonRight;
    } else if (button == MouseButton::Middle) {
        type = kCGEventOtherMouseDown;
        btn = kCGMouseButtonCenter;
    }
    CGEventRef ev = CGEventCreateMouseEvent(nullptr, type, pt, btn);
    if (ev) {
        if (flags_) CGEventSetFlags(ev, static_cast<CGEventFlags>(flags_));
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void Enigo::mouse_up(MouseButton button) {
    CGPoint pt = current_mouse_pos();
    CGEventType type = kCGEventLeftMouseUp;
    CGMouseButton btn = kCGMouseButtonLeft;
    if (button == MouseButton::Right) {
        type = kCGEventRightMouseUp;
        btn = kCGMouseButtonRight;
    } else if (button == MouseButton::Middle) {
        type = kCGEventOtherMouseUp;
        btn = kCGMouseButtonCenter;
    }
    CGEventRef ev = CGEventCreateMouseEvent(nullptr, type, pt, btn);
    if (ev) {
        if (flags_) CGEventSetFlags(ev, static_cast<CGEventFlags>(flags_));
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void Enigo::mouse_click(MouseButton button) {
    mouse_down(button);
    mouse_up(button);
}

void Enigo::mouse_scroll_x(int32_t length) {
    CGEventRef ev = CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitLine, 2, 0, length);
    if (ev) {
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void Enigo::mouse_scroll_y(int32_t length) {
    CGEventRef ev = CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitLine, 1, length);
    if (ev) {
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

bool Enigo::get_key_state(Key key) {
    const CGKeyCode code = key_to_mac(key);
    if (code == 0xFF) return false;
    return CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, code);
}

void Enigo::key_sequence(const std::string& sequence) {
    for (unsigned char ch : sequence) {
        UniChar uc = ch;
        CGEventRef down = CGEventCreateKeyboardEvent(nullptr, 0, true);
        CGEventRef up = CGEventCreateKeyboardEvent(nullptr, 0, false);
        if (down && up) {
            CGEventKeyboardSetUnicodeString(down, 1, &uc);
            CGEventKeyboardSetUnicodeString(up, 1, &uc);
            CGEventPost(kCGHIDEventTap, down);
            CGEventPost(kCGHIDEventTap, up);
        }
        if (down) CFRelease(down);
        if (up) CFRelease(up);
    }
}

void Enigo::key_down(Key key) {
    const CGKeyCode code = key_to_mac(key);
    if (code == 0xFF) return;
    CGEventRef ev = CGEventCreateKeyboardEvent(nullptr, code, true);
    if (ev) {
        if (flags_) CGEventSetFlags(ev, static_cast<CGEventFlags>(flags_));
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void Enigo::key_up(Key key) {
    const CGKeyCode code = key_to_mac(key);
    if (code == 0xFF) return;
    CGEventRef ev = CGEventCreateKeyboardEvent(nullptr, code, false);
    if (ev) {
        if (flags_) CGEventSetFlags(ev, static_cast<CGEventFlags>(flags_));
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void Enigo::key_click(Key key) {
    key_down(key);
    key_up(key);
}

void Enigo::key_sequence_parse(const std::string& sequence) { dsl::eval(*this, sequence); }
void Enigo::reset_flag() { flags_ = 0; }

void Enigo::add_flag(Key key) {
    switch (key.kind) {
        case KeyKind::Shift: flags_ |= kCGEventFlagMaskShift; break;
        case KeyKind::Control: flags_ |= kCGEventFlagMaskControl; break;
        case KeyKind::Alt: case KeyKind::Option: flags_ |= kCGEventFlagMaskAlternate; break;
        case KeyKind::Meta: case KeyKind::Command: case KeyKind::Super:
            flags_ |= kCGEventFlagMaskCommand;
            break;
        default: break;
    }
}

}  // namespace enigo

#endif  // __APPLE__
