// SPDX-License-Identifier: AGPL-3.0-only
// wayland_service.cpp — C++20 implementation of modern src/server/wayland.rs &
// src/server/uinput.rs (XDG Desktop Portal ScreenCast + RemoteDesktop D-Bus
// protocol + restore-token persistence + Linux /dev/uinput virtual input).
#include <rustdesk/server/wayland_service.hpp>

#include <hbb_common/config_ext.hpp>

#ifdef __linux__
#include <dbus/dbus.h>
#include <linux/input-event-codes.h>
#include <unistd.h>
#endif

#include <atomic>
#include <random>

namespace rustdesk::server {

namespace {

constexpr char kPortalBusName[] = "org.freedesktop.portal.Desktop";
constexpr char kPortalObjectPath[] = "/org/freedesktop/portal/desktop";
constexpr char kRemoteDesktopIface[] = "org.freedesktop.portal.RemoteDesktop";
constexpr char kScreenCastIface[] = "org.freedesktop.portal.ScreenCast";
constexpr char kRestoreTokenKey[] = "wayland-restore-token";

std::string make_portal_token(const std::string& prefix) {
    static std::atomic<uint64_t> seq{1};
    return prefix + "_" + std::to_string(seq.fetch_add(1, std::memory_order_relaxed));
}

}  // namespace

struct WaylandPortalService::Impl {
    mutable std::mutex mu;
    WaylandSessionState state;
    std::optional<enigo::UinputDevice> uinput;
#ifdef __linux__
    DBusConnection* conn = nullptr;
#endif

    void close_dbus_locked() {
#ifdef __linux__
        if (state.pipewire_fd >= 0) {
            ::close(state.pipewire_fd);
            state.pipewire_fd = -1;
        }
        if (conn) {
            dbus_connection_unref(conn);
            conn = nullptr;
        }
#endif
        state.active = false;
        state.dbus_connected = false;
        state.session_handle.clear();
        state.streams.clear();
    }
};

WaylandPortalService::WaylandPortalService() : impl_(std::make_unique<Impl>()) {}

WaylandPortalService::~WaylandPortalService() { stop_session(); }

scrap::WaylandPortalStatus WaylandPortalService::probe() const {
    return scrap::probe_wayland_portal_and_pipewire();
}

std::string WaylandPortalService::load_restore_token() {
    return hbb_common::LocalConfig::get_option(kRestoreTokenKey);
}

void WaylandPortalService::save_restore_token(const std::string& token) {
    hbb_common::LocalConfig::set_option(kRestoreTokenKey, token);
}

void WaylandPortalService::clear_restore_token() {
    hbb_common::LocalConfig::set_option(kRestoreTokenKey, "");
}

bool WaylandPortalService::start_session(const WaylandSessionConfig& cfg) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->close_dbus_locked();
    impl_->state.restore_token =
        cfg.restore_token.empty() ? load_restore_token() : cfg.restore_token;

#ifdef __linux__
    DBusError err;
    dbus_error_init(&err);
    DBusConnection* c = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (!c || dbus_error_is_set(&err)) {
        impl_->state.last_error =
            dbus_error_is_set(&err) ? std::string(err.message) : "No D-Bus session bus";
        dbus_error_free(&err);
        return false;
    }
    impl_->conn = c;
    impl_->state.dbus_connected = true;

    const auto status = scrap::probe_wayland_portal_and_pipewire();
    impl_->state.portal_available =
        status.screencast_portal_available || status.remote_desktop_portal_available;
    if (!impl_->state.portal_available) {
        impl_->state.last_error = "org.freedesktop.portal.Desktop not running on session bus";
        impl_->close_dbus_locked();
        return false;
    }

    // Call CreateSession on RemoteDesktop (or ScreenCast) portal interface.
    const char* iface =
        cfg.request_remote_desktop ? kRemoteDesktopIface : kScreenCastIface;
    DBusMessage* msg =
        dbus_message_new_method_call(kPortalBusName, kPortalObjectPath, iface, "CreateSession");
    if (!msg) {
        impl_->state.last_error = "dbus_message_new_method_call failed";
        impl_->close_dbus_locked();
        return false;
    }

    const std::string handle_tok = make_portal_token("cppdesk_req");
    const std::string session_tok = make_portal_token("cppdesk_sess");
    const char* htok_c = handle_tok.c_str();
    const char* stok_c = session_tok.c_str();

    DBusMessageIter args, dict, entry, var;
    dbus_message_iter_init_append(msg, &args);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &dict);

    const char* k1 = "handle_token";
    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k1);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &htok_c);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(&dict, &entry);

    const char* k2 = "session_handle_token";
    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k2);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &stok_c);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(&dict, &entry);

    dbus_message_iter_close_container(&args, &dict);

    DBusMessage* reply = dbus_connection_send_with_reply_and_block(c, msg, 3000, &err);
    dbus_message_unref(msg);
    if (!reply || dbus_error_is_set(&err)) {
        impl_->state.last_error =
            dbus_error_is_set(&err) ? std::string(err.message) : "CreateSession failed";
        dbus_error_free(&err);
        if (reply) dbus_message_unref(reply);
        impl_->close_dbus_locked();
        return false;
    }

    const char* req_path = nullptr;
    if (dbus_message_get_args(reply, &err, DBUS_TYPE_OBJECT_PATH, &req_path, DBUS_TYPE_INVALID) &&
        req_path) {
        impl_->state.session_handle = req_path;
        impl_->state.active = true;
    }
    dbus_error_free(&err);
    dbus_message_unref(reply);
    return impl_->state.active;
#else
    (void)cfg;
    impl_->state.last_error = "Wayland portal supported on Linux only";
    return false;
#endif
}

void WaylandPortalService::stop_session() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->close_dbus_locked();
    if (impl_->uinput.has_value()) {
        impl_->uinput->close();
        impl_->uinput.reset();
    }
}

WaylandSessionState WaylandPortalService::state() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->state;
}

bool WaylandPortalService::notify_pointer_motion_absolute(uint32_t stream_node_id, double x,
                                                          double y) {
    std::lock_guard<std::mutex> lk(impl_->mu);
#ifdef __linux__
    if (!impl_->conn || !impl_->state.active || impl_->state.session_handle.empty()) return false;
    DBusMessage* msg = dbus_message_new_method_call(
        kPortalBusName, kPortalObjectPath, kRemoteDesktopIface, "NotifyPointerMotionAbsolute");
    if (!msg) return false;
    const char* sh = impl_->state.session_handle.c_str();
    DBusMessageIter args, opts;
    dbus_message_iter_init_append(msg, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &opts);
    dbus_message_iter_close_container(&args, &opts);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &stream_node_id);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_DOUBLE, &x);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_DOUBLE, &y);
    const dbus_bool_t ok = dbus_connection_send(impl_->conn, msg, nullptr);
    dbus_connection_flush(impl_->conn);
    dbus_message_unref(msg);
    return ok != FALSE;
#else
    (void)stream_node_id;
    (void)x;
    (void)y;
    return false;
#endif
}

bool WaylandPortalService::notify_pointer_button(int32_t linux_button_code, bool pressed) {
    std::lock_guard<std::mutex> lk(impl_->mu);
#ifdef __linux__
    if (!impl_->conn || !impl_->state.active || impl_->state.session_handle.empty()) return false;
    DBusMessage* msg = dbus_message_new_method_call(
        kPortalBusName, kPortalObjectPath, kRemoteDesktopIface, "NotifyPointerButton");
    if (!msg) return false;
    const char* sh = impl_->state.session_handle.c_str();
    const uint32_t st = pressed ? 1u : 0u;
    DBusMessageIter args, opts;
    dbus_message_iter_init_append(msg, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &opts);
    dbus_message_iter_close_container(&args, &opts);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &linux_button_code);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &st);
    const dbus_bool_t ok = dbus_connection_send(impl_->conn, msg, nullptr);
    dbus_connection_flush(impl_->conn);
    dbus_message_unref(msg);
    return ok != FALSE;
#else
    (void)linux_button_code;
    (void)pressed;
    return false;
#endif
}

bool WaylandPortalService::notify_pointer_axis(double dx, double dy) {
    std::lock_guard<std::mutex> lk(impl_->mu);
#ifdef __linux__
    if (!impl_->conn || !impl_->state.active || impl_->state.session_handle.empty()) return false;
    DBusMessage* msg = dbus_message_new_method_call(
        kPortalBusName, kPortalObjectPath, kRemoteDesktopIface, "NotifyPointerAxis");
    if (!msg) return false;
    const char* sh = impl_->state.session_handle.c_str();
    DBusMessageIter args, opts;
    dbus_message_iter_init_append(msg, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &opts);
    dbus_message_iter_close_container(&args, &opts);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_DOUBLE, &dx);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_DOUBLE, &dy);
    const dbus_bool_t ok = dbus_connection_send(impl_->conn, msg, nullptr);
    dbus_connection_flush(impl_->conn);
    dbus_message_unref(msg);
    return ok != FALSE;
#else
    (void)dx;
    (void)dy;
    return false;
#endif
}

bool WaylandPortalService::notify_keyboard_keycode(int32_t evdev_keycode, bool pressed) {
    std::lock_guard<std::mutex> lk(impl_->mu);
#ifdef __linux__
    if (!impl_->conn || !impl_->state.active || impl_->state.session_handle.empty()) return false;
    DBusMessage* msg = dbus_message_new_method_call(
        kPortalBusName, kPortalObjectPath, kRemoteDesktopIface, "NotifyKeyboardKeycode");
    if (!msg) return false;
    const char* sh = impl_->state.session_handle.c_str();
    const uint32_t st = pressed ? 1u : 0u;
    DBusMessageIter args, opts;
    dbus_message_iter_init_append(msg, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &opts);
    dbus_message_iter_close_container(&args, &opts);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &evdev_keycode);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &st);
    const dbus_bool_t ok = dbus_connection_send(impl_->conn, msg, nullptr);
    dbus_connection_flush(impl_->conn);
    dbus_message_unref(msg);
    return ok != FALSE;
#else
    (void)evdev_keycode;
    (void)pressed;
    return false;
#endif
}

int32_t WaylandPortalService::mouse_mask_to_linux_btn(int32_t mask) {
    const int32_t btn = (mask >> 3) & 0x1F;
#ifdef __linux__
    switch (btn) {
        case 2: return BTN_RIGHT;
        case 4: return BTN_MIDDLE;
        case 8: return BTN_SIDE;
        case 16: return BTN_EXTRA;
        default: return BTN_LEFT;
    }
#else
    switch (btn) {
        case 2: return 0x111;
        case 4: return 0x112;
        case 8: return 0x113;
        case 16: return 0x114;
        default: return 0x110;
    }
#endif
}

std::optional<int32_t> WaylandPortalService::control_key_to_evdev(hbb::ControlKey key) {
#ifdef __linux__
    switch (key) {
        case hbb::ControlKey::Return: return KEY_ENTER;
        case hbb::ControlKey::NumpadEnter: return KEY_KPENTER;
        case hbb::ControlKey::Backspace: return KEY_BACKSPACE;
        case hbb::ControlKey::Tab: return KEY_TAB;
        case hbb::ControlKey::Escape: return KEY_ESC;
        case hbb::ControlKey::Space: return KEY_SPACE;
        case hbb::ControlKey::Delete: return KEY_DELETE;
        case hbb::ControlKey::Insert: return KEY_INSERT;
        case hbb::ControlKey::Home: return KEY_HOME;
        case hbb::ControlKey::End: return KEY_END;
        case hbb::ControlKey::PageUp: return KEY_PAGEUP;
        case hbb::ControlKey::PageDown: return KEY_PAGEDOWN;
        case hbb::ControlKey::UpArrow: return KEY_UP;
        case hbb::ControlKey::DownArrow: return KEY_DOWN;
        case hbb::ControlKey::LeftArrow: return KEY_LEFT;
        case hbb::ControlKey::RightArrow: return KEY_RIGHT;
        case hbb::ControlKey::Shift: return KEY_LEFTSHIFT;
        case hbb::ControlKey::RShift: return KEY_RIGHTSHIFT;
        case hbb::ControlKey::Control: return KEY_LEFTCTRL;
        case hbb::ControlKey::RControl: return KEY_RIGHTCTRL;
        case hbb::ControlKey::Alt: return KEY_LEFTALT;
        case hbb::ControlKey::RAlt: return KEY_RIGHTALT;
        case hbb::ControlKey::Meta: return KEY_LEFTMETA;
        case hbb::ControlKey::RWin: return KEY_RIGHTMETA;
        case hbb::ControlKey::CapsLock: return KEY_CAPSLOCK;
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
        default: return std::nullopt;
    }
#else
    (void)key;
    return std::nullopt;
#endif
}

bool WaylandPortalService::init_uinput_fallback(int32_t screen_w, int32_t screen_h) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    try {
        impl_->uinput = enigo::UinputDevice::create_keyboard_and_mouse(
            "CppDesk Virtual Input", std::max(1, screen_w), std::max(1, screen_h));
        return impl_->uinput->is_open();
    } catch (...) {
        impl_->uinput.reset();
        return false;
    }
}

bool WaylandPortalService::has_uinput() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->uinput.has_value() && impl_->uinput->is_open();
}

bool WaylandPortalService::inject_uinput_mouse(const hbb::MouseEvent& ev) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->uinput.has_value() || !impl_->uinput->is_open()) return false;
    const int32_t type = ev.mask() & 0x07;
    const int32_t btn_bits = (ev.mask() >> 3) & 0x1F;
    auto map_btn = [](int32_t b) {
        switch (b) {
            case 2: return enigo::MouseButton::Right;
            case 4: return enigo::MouseButton::Middle;
            case 8: return enigo::MouseButton::Back;
            case 16: return enigo::MouseButton::Forward;
            default: return enigo::MouseButton::Left;
        }
    };
    if (type == 0) impl_->uinput->mouse_move_absolute(ev.x(), ev.y());
    else if (type == 1) impl_->uinput->mouse_button(map_btn(btn_bits), true);
    else if (type == 2) impl_->uinput->mouse_button(map_btn(btn_bits), false);
    else if (type == 3) {
        if (ev.x() != 0) impl_->uinput->mouse_scroll_x(ev.x());
        if (ev.y() != 0) impl_->uinput->mouse_scroll_y(ev.y());
    }
    return true;
}

bool WaylandPortalService::inject_uinput_key(const hbb::KeyEvent& ev) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->uinput.has_value() || !impl_->uinput->is_open()) return false;
    uint16_t code = 0;
    if (ev.has_control_key()) {
        if (auto c = control_key_to_evdev(ev.control_key())) code = static_cast<uint16_t>(*c);
    } else if (ev.has_chr() && ev.chr() < 128) {
        code = enigo::key_to_linux_evdev(enigo::Key::layout(ev.chr()));
    }
    if (code == 0) return false;
    if (ev.press()) impl_->uinput->key_click(code);
    else if (ev.down()) impl_->uinput->key_down(code);
    else impl_->uinput->key_up(code);
    return true;
}

}  // namespace rustdesk::server
