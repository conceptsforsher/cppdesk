// SPDX-License-Identifier: AGPL-3.0-only
// win.cpp — port of libs/enigo/src/win/{win_impl,keycodes}.rs for Windows (SendInput).
#ifdef _WIN32

#include <enigo/enigo.hpp>

#include <windows.h>

namespace enigo {
namespace {

WORD key_to_vk(Key key) {
    if (key.kind == KeyKind::Layout) {
        SHORT vk = VkKeyScanW(static_cast<WCHAR>(key.payload));
        return static_cast<WORD>(vk & 0xFF);
    }
    if (key.kind == KeyKind::Raw) {
        return static_cast<WORD>(key.payload);
    }
    switch (key.kind) {
        case KeyKind::Alt: case KeyKind::Option: return VK_MENU;
        case KeyKind::Backspace: return VK_BACK;
        case KeyKind::CapsLock: return VK_CAPITAL;
        case KeyKind::Control: return VK_CONTROL;
        case KeyKind::Delete: return VK_DELETE;
        case KeyKind::DownArrow: return VK_DOWN;
        case KeyKind::End: return VK_END;
        case KeyKind::Escape: return VK_ESCAPE;
        case KeyKind::F1: return VK_F1;
        case KeyKind::F2: return VK_F2;
        case KeyKind::F3: return VK_F3;
        case KeyKind::F4: return VK_F4;
        case KeyKind::F5: return VK_F5;
        case KeyKind::F6: return VK_F6;
        case KeyKind::F7: return VK_F7;
        case KeyKind::F8: return VK_F8;
        case KeyKind::F9: return VK_F9;
        case KeyKind::F10: return VK_F10;
        case KeyKind::F11: return VK_F11;
        case KeyKind::F12: return VK_F12;
        case KeyKind::Home: return VK_HOME;
        case KeyKind::LeftArrow: return VK_LEFT;
        case KeyKind::Meta: case KeyKind::Command: case KeyKind::Super: case KeyKind::Windows:
            return VK_LWIN;
        case KeyKind::PageDown: return VK_NEXT;
        case KeyKind::PageUp: return VK_PRIOR;
        case KeyKind::Return: case KeyKind::NumpadEnter: return VK_RETURN;
        case KeyKind::RightArrow: return VK_RIGHT;
        case KeyKind::Shift: return VK_SHIFT;
        case KeyKind::Space: return VK_SPACE;
        case KeyKind::Tab: return VK_TAB;
        case KeyKind::UpArrow: return VK_UP;
        case KeyKind::Numpad0: return VK_NUMPAD0;
        case KeyKind::Numpad1: return VK_NUMPAD1;
        case KeyKind::Numpad2: return VK_NUMPAD2;
        case KeyKind::Numpad3: return VK_NUMPAD3;
        case KeyKind::Numpad4: return VK_NUMPAD4;
        case KeyKind::Numpad5: return VK_NUMPAD5;
        case KeyKind::Numpad6: return VK_NUMPAD6;
        case KeyKind::Numpad7: return VK_NUMPAD7;
        case KeyKind::Numpad8: return VK_NUMPAD8;
        case KeyKind::Numpad9: return VK_NUMPAD9;
        case KeyKind::Cancel: return VK_CANCEL;
        case KeyKind::Clear: return VK_CLEAR;
        case KeyKind::Menu: return VK_MENU;
        case KeyKind::Pause: return VK_PAUSE;
        case KeyKind::Insert: return VK_INSERT;
        case KeyKind::Help: return VK_HELP;
        case KeyKind::Sleep: return VK_SLEEP;
        case KeyKind::Separator: return VK_SEPARATOR;
        case KeyKind::Scroll: return VK_SCROLL;
        case KeyKind::NumLock: return VK_NUMLOCK;
        case KeyKind::RWin: return VK_RWIN;
        case KeyKind::Apps: return VK_APPS;
        case KeyKind::Multiply: return VK_MULTIPLY;
        case KeyKind::Add: return VK_ADD;
        case KeyKind::Subtract: return VK_SUBTRACT;
        case KeyKind::Decimal: return VK_DECIMAL;
        case KeyKind::Divide: return VK_DIVIDE;
        case KeyKind::Snapshot: return VK_SNAPSHOT;
        default: return 0;
    }
}

void send_mouse(DWORD flags, DWORD data, LONG dx, LONG dy) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = dx;
    input.mi.dy = dy;
    input.mi.mouseData = data;
    input.mi.dwFlags = flags;
    SendInput(1, &input, sizeof(INPUT));
}

void send_key(WORD vk, DWORD flags) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = vk;
    input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    input.ki.dwFlags = flags;
    SendInput(1, &input, sizeof(INPUT));
}

}  // namespace

Enigo::Enigo() = default;
Enigo::~Enigo() = default;
Enigo::Enigo(Enigo&&) noexcept = default;
Enigo& Enigo::operator=(Enigo&&) noexcept = default;
bool Enigo::ensure_connected() { return true; }
bool Enigo::is_connected() const { return true; }

void Enigo::mouse_move_to(int32_t x, int32_t y) {
    const int sw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int sh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    const int sx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int sy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (sw <= 1 || sh <= 1) return;
    const LONG nx = static_cast<LONG>(((x - sx) * 65535LL) / (sw - 1));
    const LONG ny = static_cast<LONG>(((y - sy) * 65535LL) / (sh - 1));
    send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, 0, nx, ny);
}

void Enigo::mouse_move_relative(int32_t x, int32_t y) {
    send_mouse(MOUSEEVENTF_MOVE, 0, x, y);
}

void Enigo::mouse_down(MouseButton button) {
    switch (button) {
        case MouseButton::Left: send_mouse(MOUSEEVENTF_LEFTDOWN, 0, 0, 0); break;
        case MouseButton::Middle: send_mouse(MOUSEEVENTF_MIDDLEDOWN, 0, 0, 0); break;
        case MouseButton::Right: send_mouse(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0); break;
        default: break;
    }
}

void Enigo::mouse_up(MouseButton button) {
    switch (button) {
        case MouseButton::Left: send_mouse(MOUSEEVENTF_LEFTUP, 0, 0, 0); break;
        case MouseButton::Middle: send_mouse(MOUSEEVENTF_MIDDLEUP, 0, 0, 0); break;
        case MouseButton::Right: send_mouse(MOUSEEVENTF_RIGHTUP, 0, 0, 0); break;
        default: break;
    }
}

void Enigo::mouse_click(MouseButton button) {
    mouse_down(button);
    mouse_up(button);
}

void Enigo::mouse_scroll_x(int32_t length) {
    send_mouse(MOUSEEVENTF_HWHEEL, static_cast<DWORD>(length * WHEEL_DELTA), 0, 0);
}

void Enigo::mouse_scroll_y(int32_t length) {
    send_mouse(MOUSEEVENTF_WHEEL, static_cast<DWORD>(length * WHEEL_DELTA), 0, 0);
}

bool Enigo::get_key_state(Key key) {
    const WORD vk = key_to_vk(key);
    if (vk == 0) return false;
    const SHORT st = GetKeyState(vk);
    if (key.kind == KeyKind::CapsLock || key.kind == KeyKind::NumLock ||
        key.kind == KeyKind::Scroll) {
        return (st & 1) != 0;
    }
    return (st & 0x8000) != 0;
}

void Enigo::key_sequence(const std::string& sequence) {
    int n = MultiByteToWideChar(CP_UTF8, 0, sequence.data(), static_cast<int>(sequence.size()),
                                nullptr, 0);
    if (n <= 0) return;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, sequence.data(), static_cast<int>(sequence.size()), w.data(),
                        n);
    for (wchar_t ch : w) {
        INPUT inputs[2]{};
        inputs[0].type = INPUT_KEYBOARD;
        inputs[0].ki.wScan = ch;
        inputs[0].ki.dwFlags = KEYEVENTF_UNICODE;
        inputs[1] = inputs[0];
        inputs[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, inputs, sizeof(INPUT));
    }
}

void Enigo::key_down(Key key) {
    const WORD vk = key_to_vk(key);
    if (vk != 0) send_key(vk, 0);
}

void Enigo::key_up(Key key) {
    const WORD vk = key_to_vk(key);
    if (vk != 0) send_key(vk, KEYEVENTF_KEYUP);
}

void Enigo::key_click(Key key) {
    key_down(key);
    key_up(key);
}

void Enigo::key_sequence_parse(const std::string& sequence) { dsl::eval(*this, sequence); }
void Enigo::reset_flag() { flags_ = 0; }
void Enigo::add_flag(Key /*key*/) {}

}  // namespace enigo

#endif  // _WIN32
