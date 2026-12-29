// SPDX-License-Identifier: AGPL-3.0-only
// uinput_linux.cpp — Linux /dev/uinput virtual keyboard & pointer driver.
#include <enigo/uinput.hpp>

#if defined(__linux__)
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include <cctype>
#include <cerrno>
#include <cstring>
#include <system_error>

namespace enigo {

uint16_t mouse_button_to_linux_evdev(MouseButton btn) {
#if defined(__linux__)
    switch (btn) {
        case MouseButton::Left: return BTN_LEFT;
        case MouseButton::Middle: return BTN_MIDDLE;
        case MouseButton::Right: return BTN_RIGHT;
        case MouseButton::Back: return BTN_SIDE;
        case MouseButton::Forward: return BTN_EXTRA;
        default: return BTN_LEFT;
    }
#else
    (void)btn;
    return 0;
#endif
}

uint16_t key_to_linux_evdev(const Key& key) {
#if defined(__linux__)
    if (key.kind == KeyKind::Layout) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(key.payload & 0xFF)));
        switch (c) {
            case 'a': return KEY_A; case 'b': return KEY_B; case 'c': return KEY_C;
            case 'd': return KEY_D; case 'e': return KEY_E; case 'f': return KEY_F;
            case 'g': return KEY_G; case 'h': return KEY_H; case 'i': return KEY_I;
            case 'j': return KEY_J; case 'k': return KEY_K; case 'l': return KEY_L;
            case 'm': return KEY_M; case 'n': return KEY_N; case 'o': return KEY_O;
            case 'p': return KEY_P; case 'q': return KEY_Q; case 'r': return KEY_R;
            case 's': return KEY_S; case 't': return KEY_T; case 'u': return KEY_U;
            case 'v': return KEY_V; case 'w': return KEY_W; case 'x': return KEY_X;
            case 'y': return KEY_Y; case 'z': return KEY_Z;
            case '0': return KEY_0; case '1': return KEY_1; case '2': return KEY_2;
            case '3': return KEY_3; case '4': return KEY_4; case '5': return KEY_5;
            case '6': return KEY_6; case '7': return KEY_7; case '8': return KEY_8;
            case '9': return KEY_9;
            case ' ': return KEY_SPACE;
            case '-': return KEY_MINUS;
            case '=': return KEY_EQUAL;
            case '[': return KEY_LEFTBRACE;
            case ']': return KEY_RIGHTBRACE;
            case '\\': return KEY_BACKSLASH;
            case ';': return KEY_SEMICOLON;
            case '\'': return KEY_APOSTROPHE;
            case '`': return KEY_GRAVE;
            case ',': return KEY_COMMA;
            case '.': return KEY_DOT;
            case '/': return KEY_SLASH;
            default: return 0;
        }
    }
    if (key.kind == KeyKind::Raw) return static_cast<uint16_t>(key.payload);
    switch (key.kind) {
        case KeyKind::Alt: return KEY_LEFTALT;
        case KeyKind::Backspace: return KEY_BACKSPACE;
        case KeyKind::CapsLock: return KEY_CAPSLOCK;
        case KeyKind::Control: return KEY_LEFTCTRL;
        case KeyKind::Delete: return KEY_DELETE;
        case KeyKind::DownArrow: return KEY_DOWN;
        case KeyKind::End: return KEY_END;
        case KeyKind::Escape: return KEY_ESC;
        case KeyKind::F1: return KEY_F1; case KeyKind::F2: return KEY_F2;
        case KeyKind::F3: return KEY_F3; case KeyKind::F4: return KEY_F4;
        case KeyKind::F5: return KEY_F5; case KeyKind::F6: return KEY_F6;
        case KeyKind::F7: return KEY_F7; case KeyKind::F8: return KEY_F8;
        case KeyKind::F9: return KEY_F9; case KeyKind::F10: return KEY_F10;
        case KeyKind::F11: return KEY_F11; case KeyKind::F12: return KEY_F12;
        case KeyKind::Home: return KEY_HOME;
        case KeyKind::LeftArrow: return KEY_LEFT;
        case KeyKind::Meta: return KEY_LEFTMETA;
        case KeyKind::PageDown: return KEY_PAGEDOWN;
        case KeyKind::PageUp: return KEY_PAGEUP;
        case KeyKind::Return: return KEY_ENTER;
        case KeyKind::RightArrow: return KEY_RIGHT;
        case KeyKind::Shift: return KEY_LEFTSHIFT;
        case KeyKind::Space: return KEY_SPACE;
        case KeyKind::Tab: return KEY_TAB;
        case KeyKind::UpArrow: return KEY_UP;
        case KeyKind::Numpad0: return KEY_KP0; case KeyKind::Numpad1: return KEY_KP1;
        case KeyKind::Numpad2: return KEY_KP2; case KeyKind::Numpad3: return KEY_KP3;
        case KeyKind::Numpad4: return KEY_KP4; case KeyKind::Numpad5: return KEY_KP5;
        case KeyKind::Numpad6: return KEY_KP6; case KeyKind::Numpad7: return KEY_KP7;
        case KeyKind::Numpad8: return KEY_KP8; case KeyKind::Numpad9: return KEY_KP9;
        case KeyKind::Cancel: return KEY_CANCEL;
        case KeyKind::Clear: return KEY_CLEAR;
        case KeyKind::RAlt: return KEY_RIGHTALT;
        case KeyKind::RControl: return KEY_RIGHTCTRL;
        case KeyKind::RShift: return KEY_RIGHTSHIFT;
        case KeyKind::RWin: return KEY_RIGHTMETA;
        case KeyKind::Pause: return KEY_PAUSE;
        case KeyKind::Print: return KEY_PRINT;
        case KeyKind::Snapshot: return KEY_SYSRQ;
        case KeyKind::Insert: return KEY_INSERT;
        case KeyKind::Help: return KEY_HELP;
        case KeyKind::Sleep: return KEY_SLEEP;
        case KeyKind::Multiply: return KEY_KPASTERISK;
        case KeyKind::Add: return KEY_KPPLUS;
        case KeyKind::Subtract: return KEY_KPMINUS;
        case KeyKind::Decimal: return KEY_KPDOT;
        case KeyKind::Divide: return KEY_KPSLASH;
        case KeyKind::NumLock: return KEY_NUMLOCK;
        case KeyKind::Scroll: return KEY_SCROLLLOCK;
        case KeyKind::Mute: return KEY_MUTE;
        case KeyKind::VolumeDown: return KEY_VOLUMEDOWN;
        case KeyKind::VolumeUp: return KEY_VOLUMEUP;
        case KeyKind::MediaNextTrack: return KEY_NEXTSONG;
        case KeyKind::MediaPrevTrack: return KEY_PREVIOUSSONG;
        case KeyKind::MediaStop: return KEY_STOPCD;
        case KeyKind::MediaPlayPause: return KEY_PLAYPAUSE;
        default: return 0;
    }
#else
    (void)key;
    return 0;
#endif
}

UinputDevice::~UinputDevice() { close(); }

UinputDevice::UinputDevice(UinputDevice&& other) noexcept : fd_(other.fd_) {
    other.fd_ = -1;
}

UinputDevice& UinputDevice::operator=(UinputDevice&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

UinputDevice UinputDevice::create_keyboard_and_mouse(const std::string& name,
                                                     int32_t abs_max_x,
                                                     int32_t abs_max_y) {
#if defined(__linux__)
    int fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(), "open /dev/uinput");
    }
    auto fail = [&](const char* what) -> UinputDevice {
        const int err = errno;
        ::close(fd);
        throw std::system_error(err, std::generic_category(), what);
    };

    if (::ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
        ::ioctl(fd, UI_SET_EVBIT, EV_REL) < 0 ||
        ::ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0 ||
        ::ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) {
        return fail("UI_SET_EVBIT");
    }
    for (int k = 1; k < 248; ++k) {
        (void)::ioctl(fd, UI_SET_KEYBIT, k);
    }
    for (int btn : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA}) {
        (void)::ioctl(fd, UI_SET_KEYBIT, btn);
    }
    for (int rel : {REL_X, REL_Y, REL_WHEEL, REL_HWHEEL}) {
        (void)::ioctl(fd, UI_SET_RELBIT, rel);
    }
    (void)::ioctl(fd, UI_SET_ABSBIT, ABS_X);
    (void)::ioctl(fd, UI_SET_ABSBIT, ABS_Y);

    uinput_abs_setup abs_x{};
    abs_x.code = ABS_X;
    abs_x.absinfo.minimum = 0;
    abs_x.absinfo.maximum = abs_max_x;
    (void)::ioctl(fd, UI_ABS_SETUP, &abs_x);

    uinput_abs_setup abs_y{};
    abs_y.code = ABS_Y;
    abs_y.absinfo.minimum = 0;
    abs_y.absinfo.maximum = abs_max_y;
    (void)::ioctl(fd, UI_ABS_SETUP, &abs_y);

    uinput_setup usetup{};
    usetup.id.bustype = BUS_VIRTUAL;
    usetup.id.vendor = 0x1234;
    usetup.id.product = 0x5678;
    std::strncpy(usetup.name, name.c_str(), UINPUT_MAX_NAME_SIZE - 1);

    if (::ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ::ioctl(fd, UI_DEV_CREATE) < 0) {
        return fail("UI_DEV_CREATE");
    }
    return UinputDevice(fd);
#else
    (void)name; (void)abs_max_x; (void)abs_max_y;
    throw std::system_error(std::make_error_code(std::errc::function_not_supported), "uinput");
#endif
}

void UinputDevice::emit(uint16_t type, uint16_t code, int32_t value) {
#if defined(__linux__)
    if (fd_ < 0) return;
    input_event ev{};
    ev.type = type;
    ev.code = code;
    ev.value = value;
    (void)::write(fd_, &ev, sizeof(ev));
#else
    (void)type; (void)code; (void)value;
#endif
}

void UinputDevice::syn() {
#if defined(__linux__)
    emit(EV_SYN, SYN_REPORT, 0);
#endif
}

void UinputDevice::key_down(uint16_t evdev_code) {
#if defined(__linux__)
    if (evdev_code == 0) return;
    emit(EV_KEY, evdev_code, 1);
    syn();
#else
    (void)evdev_code;
#endif
}

void UinputDevice::key_up(uint16_t evdev_code) {
#if defined(__linux__)
    if (evdev_code == 0) return;
    emit(EV_KEY, evdev_code, 0);
    syn();
#else
    (void)evdev_code;
#endif
}

void UinputDevice::key_click(uint16_t evdev_code) {
    key_down(evdev_code);
    key_up(evdev_code);
}

void UinputDevice::mouse_move_relative(int32_t dx, int32_t dy) {
#if defined(__linux__)
    if (dx != 0) emit(EV_REL, REL_X, dx);
    if (dy != 0) emit(EV_REL, REL_Y, dy);
    syn();
#else
    (void)dx; (void)dy;
#endif
}

void UinputDevice::mouse_move_absolute(int32_t x, int32_t y) {
#if defined(__linux__)
    emit(EV_ABS, ABS_X, x);
    emit(EV_ABS, ABS_Y, y);
    syn();
#else
    (void)x; (void)y;
#endif
}

void UinputDevice::mouse_button(MouseButton btn, bool down) {
#if defined(__linux__)
    emit(EV_KEY, mouse_button_to_linux_evdev(btn), down ? 1 : 0);
    syn();
#else
    (void)btn; (void)down;
#endif
}

void UinputDevice::mouse_scroll_y(int32_t delta) {
#if defined(__linux__)
    emit(EV_REL, REL_WHEEL, delta);
    syn();
#else
    (void)delta;
#endif
}

void UinputDevice::mouse_scroll_x(int32_t delta) {
#if defined(__linux__)
    emit(EV_REL, REL_HWHEEL, delta);
    syn();
#else
    (void)delta;
#endif
}

void UinputDevice::close() {
#if defined(__linux__)
    if (fd_ >= 0) {
        (void)::ioctl(fd_, UI_DEV_DESTROY);
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

}  // namespace enigo
