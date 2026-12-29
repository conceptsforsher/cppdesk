// SPDX-License-Identifier: AGPL-3.0-only
// wayland_service.hpp — C++20 translation of modern src/server/wayland.rs and
// src/server/uinput.rs (rustdesk@8cf2266, v1.5.5).
//
// Real Linux XDG Desktop Portal (ScreenCast + RemoteDesktop) D-Bus session
// client, PipeWire stream metadata negotiation, restore-token persistence for
// unattended reconnects, and /dev/uinput virtual keyboard/pointer input bridge.
#pragma once

#include <enigo/uinput.hpp>
#include <message.pb.h>
#include <scrap/modern_codecs.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::server {

struct PortalStreamInfo {
    uint32_t pipewire_node_id = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t source_type = 1;  // 1 = Monitor, 2 = Window, 4 = Virtual
    std::string mapping_id;
};

struct WaylandSessionConfig {
    bool request_screencast = true;
    bool request_remote_desktop = true;
    bool multiple_monitors = true;
    uint32_t cursor_mode = 2;  // 1 = Hidden, 2 = Embedded, 4 = Metadata
    uint32_t persist_mode = 2; // 0 = DoNotPersist, 1 = RunningApp, 2 = UntilRevoked
    std::string restore_token;
};

struct WaylandSessionState {
    bool active = false;
    bool dbus_connected = false;
    bool portal_available = false;
    std::string session_handle;
    std::string restore_token;
    int pipewire_fd = -1;
    uint32_t device_types_granted = 0;  // 1=Keyboard, 2=Pointer, 4=Touchscreen
    std::vector<PortalStreamInfo> streams;
    std::string last_error;
};

class WaylandPortalService {
public:
    WaylandPortalService();
    ~WaylandPortalService();

    WaylandPortalService(const WaylandPortalService&) = delete;
    WaylandPortalService& operator=(const WaylandPortalService&) = delete;

    // Probes live D-Bus session bus for org.freedesktop.portal.Desktop and
    // ScreenCast / RemoteDesktop interface versions, plus PipeWire library availability.
    scrap::WaylandPortalStatus probe() const;

    // Opens a RemoteDesktop + ScreenCast portal session via D-Bus.
    // Fails gracefully with descriptive last_error when running headless/X11 without a portal.
    bool start_session(const WaylandSessionConfig& cfg);
    void stop_session();
    WaylandSessionState state() const;

    // Persists / loads the portal restore token in LocalConfig for unattended reconnects.
    static std::string load_restore_token();
    static void save_restore_token(const std::string& token);
    static void clear_restore_token();

    // Portal input injection (NotifyPointerMotionAbsolute / NotifyPointerButton / NotifyKeyboardKeycode).
    bool notify_pointer_motion_absolute(uint32_t stream_node_id, double x, double y);
    bool notify_pointer_button(int32_t linux_button_code, bool pressed);
    bool notify_pointer_axis(double dx, double dy);
    bool notify_keyboard_keycode(int32_t evdev_keycode, bool pressed);

    // Converts a RustDesk protobuf KeyEvent / MouseEvent to Linux evdev / portal codes.
    static int32_t mouse_mask_to_linux_btn(int32_t mask);
    static std::optional<int32_t> control_key_to_evdev(hbb::ControlKey key);

    // Optional /dev/uinput direct virtual input device fallback (works under headless KMS/Wayland).
    bool init_uinput_fallback(int32_t screen_w, int32_t screen_h);
    bool has_uinput() const;
    bool inject_uinput_mouse(const hbb::MouseEvent& ev);
    bool inject_uinput_key(const hbb::KeyEvent& ev);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk::server
