// SPDX-License-Identifier: AGPL-3.0-only
// uinput_and_rdp_input.cpp — C++20 implementation of modern src/server/uinput.rs
// and src/server/rdp_input.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/server/uinput_and_rdp_input.hpp>

#if defined(__linux__)
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rustdesk::server {

#if !defined(__linux__)
namespace {
constexpr uint16_t EV_SYN = 0x00;
constexpr uint16_t EV_KEY = 0x01;
constexpr uint16_t EV_REL = 0x02;
constexpr uint16_t EV_ABS = 0x03;
constexpr uint16_t SYN_REPORT = 0;
constexpr uint16_t REL_X = 0;
constexpr uint16_t REL_Y = 1;
constexpr uint16_t REL_HWHEEL = 6;
constexpr uint16_t REL_WHEEL = 8;
constexpr uint16_t ABS_X = 0;
constexpr uint16_t ABS_Y = 1;
constexpr uint16_t BTN_LEFT = 0x110;
constexpr uint16_t BTN_RIGHT = 0x111;
constexpr uint16_t BTN_MIDDLE = 0x112;
constexpr uint16_t BTN_SIDE = 0x113;
constexpr uint16_t BTN_EXTRA = 0x114;
}  // namespace
#endif

std::optional<uint16_t> control_key_to_linux_evdev(hbb::ControlKey key) {
#if defined(__linux__)
    switch (key) {
        case hbb::ControlKey::Alt: return KEY_LEFTALT;
        case hbb::ControlKey::RAlt: return KEY_RIGHTALT;
        case hbb::ControlKey::Backspace: return KEY_BACKSPACE;
        case hbb::ControlKey::CapsLock: return KEY_CAPSLOCK;
        case hbb::ControlKey::Control: return KEY_LEFTCTRL;
        case hbb::ControlKey::RControl: return KEY_RIGHTCTRL;
        case hbb::ControlKey::Delete: return KEY_DELETE;
        case hbb::ControlKey::DownArrow: return KEY_DOWN;
        case hbb::ControlKey::End: return KEY_END;
        case hbb::ControlKey::Escape: return KEY_ESC;
        case hbb::ControlKey::F1: return KEY_F1;
        case hbb::ControlKey::F2: return KEY_F2;
        case hbb::ControlKey::F3: return KEY_F3;
        case hbb::ControlKey::F4: return KEY_F4;
        case hbb::ControlKey::F5: return KEY_F5;
        case hbb::ControlKey::F6: return KEY_F6;
        case hbb::ControlKey::F7: return KEY_F7;
        case hbb::ControlKey::F8: return KEY_F8;
        case hbb::ControlKey::F9: return KEY_F9;
        case hbb::ControlKey::F10: return KEY_F10;
        case hbb::ControlKey::F11: return KEY_F11;
        case hbb::ControlKey::F12: return KEY_F12;
        case hbb::ControlKey::Home: return KEY_HOME;
        case hbb::ControlKey::LeftArrow: return KEY_LEFT;
        case hbb::ControlKey::Meta: return KEY_LEFTMETA;
        case hbb::ControlKey::RWin: return KEY_RIGHTMETA;
        case hbb::ControlKey::PageDown: return KEY_PAGEDOWN;
        case hbb::ControlKey::PageUp: return KEY_PAGEUP;
        case hbb::ControlKey::Return: return KEY_ENTER;
        case hbb::ControlKey::NumpadEnter: return KEY_KPENTER;
        case hbb::ControlKey::RightArrow: return KEY_RIGHT;
        case hbb::ControlKey::Shift: return KEY_LEFTSHIFT;
        case hbb::ControlKey::RShift: return KEY_RIGHTSHIFT;
        case hbb::ControlKey::Space: return KEY_SPACE;
        case hbb::ControlKey::Tab: return KEY_TAB;
        case hbb::ControlKey::UpArrow: return KEY_UP;
        case hbb::ControlKey::Insert: return KEY_INSERT;
        case hbb::ControlKey::NumLock: return KEY_NUMLOCK;
        case hbb::ControlKey::Scroll: return KEY_SCROLLLOCK;
        case hbb::ControlKey::Pause: return KEY_PAUSE;
        case hbb::ControlKey::Print: return KEY_SYSRQ;
        case hbb::ControlKey::VolumeMute: return KEY_MUTE;
        case hbb::ControlKey::VolumeUp: return KEY_VOLUMEUP;
        case hbb::ControlKey::VolumeDown: return KEY_VOLUMEDOWN;
        case hbb::ControlKey::Numpad0: return KEY_KP0;
        case hbb::ControlKey::Numpad1: return KEY_KP1;
        case hbb::ControlKey::Numpad2: return KEY_KP2;
        case hbb::ControlKey::Numpad3: return KEY_KP3;
        case hbb::ControlKey::Numpad4: return KEY_KP4;
        case hbb::ControlKey::Numpad5: return KEY_KP5;
        case hbb::ControlKey::Numpad6: return KEY_KP6;
        case hbb::ControlKey::Numpad7: return KEY_KP7;
        case hbb::ControlKey::Numpad8: return KEY_KP8;
        case hbb::ControlKey::Numpad9: return KEY_KP9;
        case hbb::ControlKey::Add: return KEY_KPPLUS;
        case hbb::ControlKey::Subtract: return KEY_KPMINUS;
        case hbb::ControlKey::Multiply: return KEY_KPASTERISK;
        case hbb::ControlKey::Divide: return KEY_KPSLASH;
        case hbb::ControlKey::Decimal: return KEY_KPDOT;
        default: return std::nullopt;
    }
#else
    (void)key;
    return std::nullopt;
#endif
}

std::optional<LinuxKeyMapping> ascii_to_linux_evdev(uint32_t ch) {
#if defined(__linux__)
    static constexpr uint16_t kLetterCodes[26] = {
        KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
        KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
        KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
    };
    static constexpr uint16_t kDigitCodes[10] = {
        KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
    };
    if (ch >= 'a' && ch <= 'z') return LinuxKeyMapping{kLetterCodes[ch - 'a'], false};
    if (ch >= 'A' && ch <= 'Z') return LinuxKeyMapping{kLetterCodes[ch - 'A'], true};
    if (ch >= '0' && ch <= '9') return LinuxKeyMapping{kDigitCodes[ch - '0'], false};
    switch (ch) {
        case ' ': return LinuxKeyMapping{KEY_SPACE, false};
        case '-': return LinuxKeyMapping{KEY_MINUS, false};
        case '_': return LinuxKeyMapping{KEY_MINUS, true};
        case '=': return LinuxKeyMapping{KEY_EQUAL, false};
        case '+': return LinuxKeyMapping{KEY_EQUAL, true};
        case '[': return LinuxKeyMapping{KEY_LEFTBRACE, false};
        case '{': return LinuxKeyMapping{KEY_LEFTBRACE, true};
        case ']': return LinuxKeyMapping{KEY_RIGHTBRACE, false};
        case '}': return LinuxKeyMapping{KEY_RIGHTBRACE, true};
        case ';': return LinuxKeyMapping{KEY_SEMICOLON, false};
        case ':': return LinuxKeyMapping{KEY_SEMICOLON, true};
        case '\'': return LinuxKeyMapping{KEY_APOSTROPHE, false};
        case '"': return LinuxKeyMapping{KEY_APOSTROPHE, true};
        case '`': return LinuxKeyMapping{KEY_GRAVE, false};
        case '~': return LinuxKeyMapping{KEY_GRAVE, true};
        case '\\': return LinuxKeyMapping{KEY_BACKSLASH, false};
        case '|': return LinuxKeyMapping{KEY_BACKSLASH, true};
        case ',': return LinuxKeyMapping{KEY_COMMA, false};
        case '<': return LinuxKeyMapping{KEY_COMMA, true};
        case '.': return LinuxKeyMapping{KEY_DOT, false};
        case '>': return LinuxKeyMapping{KEY_DOT, true};
        case '/': return LinuxKeyMapping{KEY_SLASH, false};
        case '?': return LinuxKeyMapping{KEY_SLASH, true};
        case '!': return LinuxKeyMapping{KEY_1, true};
        case '@': return LinuxKeyMapping{KEY_2, true};
        case '#': return LinuxKeyMapping{KEY_3, true};
        case '$': return LinuxKeyMapping{KEY_4, true};
        case '%': return LinuxKeyMapping{KEY_5, true};
        case '^': return LinuxKeyMapping{KEY_6, true};
        case '&': return LinuxKeyMapping{KEY_7, true};
        case '*': return LinuxKeyMapping{KEY_8, true};
        case '(': return LinuxKeyMapping{KEY_9, true};
        case ')': return LinuxKeyMapping{KEY_0, true};
        default: return std::nullopt;
    }
#else
    (void)ch;
    return std::nullopt;
#endif
}

UinputController::~UinputController() { close_device(); }

bool UinputController::open_device(int32_t abs_width, int32_t abs_height) {
    close_device();
#if defined(__linux__)
    const int fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;

    ::ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ::ioctl(fd, UI_SET_EVBIT, EV_REL);
    ::ioctl(fd, UI_SET_EVBIT, EV_ABS);
    for (int k = 1; k < 248; ++k) ::ioctl(fd, UI_SET_KEYBIT, k);
    ::ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    ::ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
    ::ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);
    ::ioctl(fd, UI_SET_KEYBIT, BTN_SIDE);
    ::ioctl(fd, UI_SET_KEYBIT, BTN_EXTRA);
    ::ioctl(fd, UI_SET_RELBIT, REL_X);
    ::ioctl(fd, UI_SET_RELBIT, REL_Y);
    ::ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
    ::ioctl(fd, UI_SET_RELBIT, REL_HWHEEL);
    ::ioctl(fd, UI_SET_ABSBIT, ABS_X);
    ::ioctl(fd, UI_SET_ABSBIT, ABS_Y);

    uinput_abs_setup abs_x{};
    abs_x.code = ABS_X;
    abs_x.absinfo.minimum = 0;
    abs_x.absinfo.maximum = std::max(1, abs_width - 1);
    ::ioctl(fd, UI_ABS_SETUP, &abs_x);

    uinput_abs_setup abs_y{};
    abs_y.code = ABS_Y;
    abs_y.absinfo.minimum = 0;
    abs_y.absinfo.maximum = std::max(1, abs_height - 1);
    ::ioctl(fd, UI_ABS_SETUP, &abs_y);

    uinput_setup usetup{};
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor = 0x1D6B;
    usetup.id.product = 0x0104;
    std::strncpy(usetup.name, "CppDesk Virtual Input", UINPUT_MAX_NAME_SIZE - 1);
    if (::ioctl(fd, UI_DEV_SETUP, &usetup) != 0 || ::ioctl(fd, UI_DEV_CREATE) != 0) {
        ::close(fd);
        return false;
    }
    fd_ = fd;
    return true;
#else
    (void)abs_width;
    (void)abs_height;
    return false;
#endif
}

void UinputController::enable_dry_run(bool dry_run) { dry_run_ = dry_run; }

void UinputController::close_device() {
#if defined(__linux__)
    if (fd_ >= 0) {
        ::ioctl(fd_, UI_DEV_DESTROY);
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

bool UinputController::write_event(uint16_t type, uint16_t code, int32_t value) {
    if (dry_run_) {
        recorded_.push_back(RecordedEvent{type, code, value});
        return true;
    }
#if defined(__linux__)
    if (fd_ < 0) return false;
    input_event ev{};
    ev.type = type;
    ev.code = code;
    ev.value = value;
    return ::write(fd_, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev));
#else
    return false;
#endif
}

bool UinputController::sync() { return write_event(EV_SYN, SYN_REPORT, 0); }

bool UinputController::emit_key(uint16_t evdev_code, bool down) {
    return write_event(EV_KEY, evdev_code, down ? 1 : 0) && sync();
}

bool UinputController::emit_mouse_rel(int32_t dx, int32_t dy) {
    bool ok = true;
    if (dx != 0) ok = ok && write_event(EV_REL, REL_X, dx);
    if (dy != 0) ok = ok && write_event(EV_REL, REL_Y, dy);
    return ok && sync();
}

bool UinputController::emit_mouse_abs(int32_t x, int32_t y) {
    return write_event(EV_ABS, ABS_X, x) && write_event(EV_ABS, ABS_Y, y) && sync();
}

bool UinputController::emit_mouse_button(int32_t button_mask, bool down) {
    uint16_t btn = BTN_LEFT;
    if (button_mask == 2) btn = BTN_RIGHT;
    else if (button_mask == 4) btn = BTN_MIDDLE;
    else if (button_mask == 8) btn = BTN_SIDE;
    else if (button_mask == 16) btn = BTN_EXTRA;
    return write_event(EV_KEY, btn, down ? 1 : 0) && sync();
}

bool UinputController::emit_wheel(int32_t dx, int32_t dy) {
    bool ok = true;
    if (dy != 0) ok = ok && write_event(EV_REL, REL_WHEEL, dy);
    if (dx != 0) ok = ok && write_event(EV_REL, REL_HWHEEL, dx);
    return ok && sync();
}

// --- RdpInputMapper (PC/AT Set-1 Scancodes) ----------------------------------

std::optional<RdpKeyEvent> RdpInputMapper::map_control_key(hbb::ControlKey key, bool down) {
    switch (key) {
        case hbb::ControlKey::Escape: return RdpKeyEvent{0x01, false, down};
        case hbb::ControlKey::Backspace: return RdpKeyEvent{0x0E, false, down};
        case hbb::ControlKey::Tab: return RdpKeyEvent{0x0F, false, down};
        case hbb::ControlKey::Return: return RdpKeyEvent{0x1C, false, down};
        case hbb::ControlKey::NumpadEnter: return RdpKeyEvent{0x1C, true, down};
        case hbb::ControlKey::Control: return RdpKeyEvent{0x1D, false, down};
        case hbb::ControlKey::RControl: return RdpKeyEvent{0x1D, true, down};
        case hbb::ControlKey::Shift: return RdpKeyEvent{0x2A, false, down};
        case hbb::ControlKey::RShift: return RdpKeyEvent{0x36, false, down};
        case hbb::ControlKey::Alt: return RdpKeyEvent{0x38, false, down};
        case hbb::ControlKey::RAlt: return RdpKeyEvent{0x38, true, down};
        case hbb::ControlKey::Space: return RdpKeyEvent{0x39, false, down};
        case hbb::ControlKey::CapsLock: return RdpKeyEvent{0x3A, false, down};
        case hbb::ControlKey::F1: return RdpKeyEvent{0x3B, false, down};
        case hbb::ControlKey::F2: return RdpKeyEvent{0x3C, false, down};
        case hbb::ControlKey::F3: return RdpKeyEvent{0x3D, false, down};
        case hbb::ControlKey::F4: return RdpKeyEvent{0x3E, false, down};
        case hbb::ControlKey::F5: return RdpKeyEvent{0x3F, false, down};
        case hbb::ControlKey::F6: return RdpKeyEvent{0x40, false, down};
        case hbb::ControlKey::F7: return RdpKeyEvent{0x41, false, down};
        case hbb::ControlKey::F8: return RdpKeyEvent{0x42, false, down};
        case hbb::ControlKey::F9: return RdpKeyEvent{0x43, false, down};
        case hbb::ControlKey::F10: return RdpKeyEvent{0x44, false, down};
        case hbb::ControlKey::F11: return RdpKeyEvent{0x57, false, down};
        case hbb::ControlKey::F12: return RdpKeyEvent{0x58, false, down};
        case hbb::ControlKey::Home: return RdpKeyEvent{0x47, true, down};
        case hbb::ControlKey::UpArrow: return RdpKeyEvent{0x48, true, down};
        case hbb::ControlKey::PageUp: return RdpKeyEvent{0x49, true, down};
        case hbb::ControlKey::LeftArrow: return RdpKeyEvent{0x4B, true, down};
        case hbb::ControlKey::RightArrow: return RdpKeyEvent{0x4D, true, down};
        case hbb::ControlKey::End: return RdpKeyEvent{0x4F, true, down};
        case hbb::ControlKey::DownArrow: return RdpKeyEvent{0x50, true, down};
        case hbb::ControlKey::PageDown: return RdpKeyEvent{0x51, true, down};
        case hbb::ControlKey::Insert: return RdpKeyEvent{0x52, true, down};
        case hbb::ControlKey::Delete: return RdpKeyEvent{0x53, true, down};
        case hbb::ControlKey::Meta: return RdpKeyEvent{0x5B, true, down};
        case hbb::ControlKey::RWin: return RdpKeyEvent{0x5C, true, down};
        default: return std::nullopt;
    }
}

std::optional<RdpKeyEvent> RdpInputMapper::map_ascii_key(uint32_t ch, bool down) {
    static constexpr uint16_t kAlphaScan[26] = {
        0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
    };
    if (ch >= 'a' && ch <= 'z') return RdpKeyEvent{kAlphaScan[ch - 'a'], false, down};
    if (ch >= 'A' && ch <= 'Z') return RdpKeyEvent{kAlphaScan[ch - 'A'], false, down};
    if (ch >= '1' && ch <= '9') return RdpKeyEvent{static_cast<uint16_t>(0x02 + (ch - '1')), false, down};
    if (ch == '0') return RdpKeyEvent{0x0B, false, down};
    if (ch == ' ') return RdpKeyEvent{0x39, false, down};
    return std::nullopt;
}

RdpMouseEvent RdpInputMapper::map_mouse_event(const hbb::MouseEvent& ev) {
    RdpMouseEvent out;
    out.x = static_cast<uint16_t>(std::clamp(ev.x(), 0, 65535));
    out.y = static_cast<uint16_t>(std::clamp(ev.y(), 0, 65535));
    const int32_t type = ev.mask() & 0x7;
    const int32_t btn = ev.mask() >> 3;
    if (type == 0) {
        out.flags = kPtrFlagsMove;
    } else if (type == 1 || type == 2) {
        uint16_t bf = kPtrFlagsButton1;
        if (btn == 2) bf = kPtrFlagsButton2;
        else if (btn == 4) bf = kPtrFlagsButton3;
        out.flags = bf | (type == 1 ? kPtrFlagsDown : 0u);
    } else if (type == 3) {
        const uint16_t steps = static_cast<uint16_t>(std::min(255, std::abs(ev.y()) * 120));
        out.flags = kPtrFlagsWheel | (ev.y() < 0 ? kPtrFlagsWheelNegative : 0u) | (steps & 0x00FFu);
    }
    return out;
}

RelativeMouseAccumulator::RelativeMouseAccumulator(double sensitivity)
    : sensitivity_(std::clamp(sensitivity, 0.1, 10.0)) {}

void RelativeMouseAccumulator::set_sensitivity(double s) {
    sensitivity_ = std::clamp(s, 0.1, 10.0);
}

std::pair<int32_t, int32_t> RelativeMouseAccumulator::accumulate(double dx, double dy) {
    rem_x_ += dx * sensitivity_;
    rem_y_ += dy * sensitivity_;
    const int32_t ix = static_cast<int32_t>(std::trunc(rem_x_));
    const int32_t iy = static_cast<int32_t>(std::trunc(rem_y_));
    rem_x_ -= ix;
    rem_y_ -= iy;
    return {ix, iy};
}

void RelativeMouseAccumulator::reset() {
    rem_x_ = 0.0;
    rem_y_ = 0.0;
}

}  // namespace rustdesk::server
